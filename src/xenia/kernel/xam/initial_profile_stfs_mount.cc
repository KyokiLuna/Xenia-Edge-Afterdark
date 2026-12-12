/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/xam/initial_profile_stfs_mount.h"

#include <algorithm>

#include "third_party/mbedtls/include/mbedtls/platform_util.h"

#include "xenia/base/utf8.h"
#include "xenia/kernel/xam/folder_content_header.h"
#include "xenia/kernel/xam/profile_gpd_publication.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/host_storage_errors.h"

namespace xe::kernel::xam {
namespace {
using vfs::FileAccess;
std::error_code Error(std::errc value) { return std::make_error_code(value); }
constexpr uint32_t kWritable = FileAccess::kFileWriteData |
    FileAccess::kGenericWrite | FileAccess::kGenericAll;
}  // namespace

class InitialProfileStfsMount::StageEntry final : public vfs::Entry {
 public:
  StageEntry(vfs::Device* device, std::string_view path, uint32_t attributes)
      : Entry(device, nullptr, path) {
    attributes_ = attributes;
  }
  X_STATUS Open(uint32_t, vfs::File**) override { return X_STATUS_ACCESS_DENIED; }
  bool allows_namespace_mutation() const override { return false; }
  bool DeleteEntryInternal(vfs::Entry*) override { return false; }
};

class InitialProfileStfsMount::RawFile final : public vfs::File {
 public:
  RawFile(uint32_t access, std::unique_ptr<StageEntry> entry,
          std::shared_ptr<InitialProfileStfsMount> owner)
      : File(access, entry.get()), entry_(std::move(entry)), owner_(std::move(owner)) {}
  ~RawFile() override { owner_->RawFileDestroyed(*this); }
  void Destroy() override { delete this; }
  std::shared_ptr<vfs::FolderContentPackage> folder_content_package() const override {
    return owner_;
  }
  X_STATUS ReadSync(std::span<uint8_t>, size_t, size_t* transferred) override {
    if (transferred) { *transferred = 0; }
    return X_STATUS_NOT_SUPPORTED;
  }
  X_STATUS Flush() override {
    if (global_critical_region::is_held_by_current_thread()) {
      return X_STATUS_INVALID_DEVICE_REQUEST;
    }
    std::lock_guard lock(owner_->mutex_);
    if (owner_->retiring() || owner_->phase_.load(std::memory_order_acquire) != Phase::kMounted ||
        owner_->raw_file_ != this || owner_->control_scope_ != ControlScope::kAllocation ||
        owner_->checkpoint_.empty()) {
      return X_STATUS_INVALID_DEVICE_REQUEST;
    }
    const auto status = owner_->stage_->PrepareHeaderForFlush(owner_->checkpoint_);
    if (owner_->retiring()) { return X_STATUS_CANCELLED; }
    if (!status) { owner_->header_staged_ = true; }
    return vfs::HostStorageError(status);
  }
  X_STATUS WriteSync(std::span<const uint8_t> data, size_t offset, size_t* transferred) override {
    if (!transferred) { return X_STATUS_INVALID_PARAMETER; }
    *transferred = 0;
    if (global_critical_region::is_held_by_current_thread()) {
      return X_STATUS_INVALID_DEVICE_REQUEST;
    }
    std::lock_guard lock(owner_->mutex_);
    const auto phase = owner_->phase_.load(std::memory_order_acquire);
    if (owner_->retiring() || owner_->raw_file_ != this ||
        (phase != Phase::kRaw &&
         !(phase == Phase::kMounted && owner_->control_scope_ == ControlScope::kHeader &&
           owner_->descriptor_returned_ &&
           owner_->checkpoint_.empty()))) {
      return X_STATUS_ACCESS_DENIED;
    }
    const auto result = owner_->raw_header_.Write(offset, data);
    *transferred = result.bytes;
    return vfs::HostStorageError(result.error);
  }
 private:
  const std::unique_ptr<StageEntry> entry_;
  const std::shared_ptr<InitialProfileStfsMount> owner_;
};

class InitialProfileStfsMount::AccountFile final : public vfs::File {
 public:
  AccountFile(uint32_t access, std::unique_ptr<StageEntry> entry,
      std::unique_ptr<Stage::AccountWriter> writer,
      std::shared_ptr<InitialProfileStfsMount> owner)
      : File(access, entry.get()), entry_(std::move(entry)), writer_(std::move(writer)),
        owner_(std::move(owner)) {
    device_owner_->RetainManagedFile();
  }
  ~AccountFile() override {
    const auto result = writer_->Close();
    if (close_) { close_->data_status.store(vfs::HostStorageError(result)); }
    writer_.reset();
    device_owner_->ReleaseManagedFile();
  }
  void Destroy() override { delete this; }
  void ObserveCheckpointClose(std::shared_ptr<CheckpointCloseObservation> state) override {
    close_ = std::move(state);
  }
  X_STATUS ReadSync(std::span<uint8_t>, size_t, size_t* transferred) override {
    if (transferred) { *transferred = 0; }
    return X_STATUS_ACCESS_DENIED;
  }
  X_STATUS WriteSync(std::span<const uint8_t> bytes, size_t offset,
                     size_t* transferred) override {
    if (!transferred) { return X_STATUS_INVALID_PARAMETER; }
    *transferred = 0;
    if (device_owner_->namespace_retiring()) { return X_STATUS_CANCELLED; }
    if (const auto& expected = owner_->expected_account_; expected) {
      if (offset || bytes.size() != util::kAccountEnvelopeSize) {
        return X_STATUS_INVALID_PARAMETER;
      }
      util::AccountPayload decoded;
      const bool matches = util::DecodeAccount(
          bytes.first<util::kAccountEnvelopeSize>(), decoded, false) &&
          std::ranges::equal(decoded, *expected);
      mbedtls_platform_zeroize(decoded.data(), decoded.size());
      if (!matches) { return X_STATUS_ACCESS_DENIED; }
    }
    const auto result = writer_->Write(offset, bytes);
    *transferred = result.bytes;
    return vfs::HostStorageError(result.error);
  }
 private:
  const std::unique_ptr<StageEntry> entry_;
  std::unique_ptr<Stage::AccountWriter> writer_;
  const std::shared_ptr<InitialProfileStfsMount> owner_;
  std::shared_ptr<CheckpointCloseObservation> close_;
};

class InitialProfileStfsMount::Member final : public vfs::ScopedMemberDevice {
 public:
  Member(std::string_view name, std::shared_ptr<InitialProfileStfsMount> owner)
      : ScopedMemberDevice(name), owner_(std::move(owner)) {}
  bool Initialize() override {
    if (root_) { return false; }
    root_ = std::make_unique<StageEntry>(this, "", vfs::kFileAttributeDirectory);
    return true;
  }
  std::optional<std::vector<filesystem::GuestHostBacking>> GuestBackings() const override {
    // Only the actual granted parent backs this logical device. The private
    // mutation root is never mounted; only the scoped Account File uses it.
    return owner_->parent_->GuestBackings();
  }
  std::shared_ptr<vfs::Device> RetainedBackingParent() const override { return owner_->parent_; }
  vfs::Entry* ResolvePath(std::string_view path) override {
    return path.empty() && !namespace_retiring() ? root_.get() : nullptr;
  }
  void Dump(StringBuffer* out) override { if (root_) { root_->Dump(out, 0); } }
  bool has_open_files() const override { return has_managed_files(); }
  bool is_read_only() const override { return false; }
  const std::string& name() const override { return name_; }
  uint32_t attributes() const override { return owner_->parent_->attributes(); }
  uint32_t component_name_max_length() const override { return 40; }
  uint32_t total_allocation_units() const override { return owner_->parent_->total_allocation_units(); }
  uint32_t available_allocation_units() const override { return owner_->parent_->available_allocation_units(); }
  uint32_t bytes_per_sector() const override { return owner_->parent_->bytes_per_sector(); }
  uint32_t sectors_per_allocation_unit() const override {
    return owner_->parent_->sectors_per_allocation_unit();
  }
  filesystem::HostStorageSnapshot storage_space() const override {
    return owner_->parent_->storage_space();
  }
  X_STATUS OpenScopedMember(std::string_view relative, vfs::FileDisposition disposition,
      uint32_t access, bool directory, bool, vfs::File** output, vfs::FileAction* action,
      const vfs::FileOpenContext& open_context) override try {
    if (!output || !action) { return X_STATUS_INVALID_PARAMETER; }
    *output = nullptr;
    *action = vfs::FileAction::kDoesNotExist;
    if (open_context.managed_authority != owner_->account_open_ ||
        (open_context.expected_device != owner_->parent_ &&
         open_context.expected_device.get() != this) || directory ||
        !(access & kWritable) || disposition != vfs::FileDisposition::kOverwriteIf ||
        !xe::utf8::equal_case(relative, "Account") ||
        global_critical_region::is_held_by_current_thread()) {
      return X_STATUS_ACCESS_DENIED;
    }
    std::lock_guard lock(owner_->mutex_);
    if (!owner_->IsMounted(*this) || owner_->allocation_) { return X_STATUS_ACCESS_DENIED; }
    auto entry = std::make_unique<StageEntry>(this, "Account", vfs::kFileAttributeNormal);
    std::error_code error;
    auto writer = owner_->stage_->OpenAccountWriter(error);
    if (!writer) { return error ? vfs::HostStorageError(error) : X_STATUS_UNSUCCESSFUL; }
    auto file = std::make_unique<AccountFile>(access, std::move(entry), std::move(writer), owner_);
    *output = file.release();
    *action = vfs::FileAction::kCreated;
    return X_STATUS_SUCCESS;
  } catch (const std::bad_alloc&) {
    return X_STATUS_NO_MEMORY;
  }
 private:
  const std::shared_ptr<InitialProfileStfsMount> owner_;
  std::unique_ptr<StageEntry> root_;
  const std::string name_ = "STFS";
};

class InitialProfileStfsMount::MountRelease final : public MountAdmission {
 public:
  MountRelease(std::shared_ptr<InitialProfileStfsMount> owner, Member& member,
               uint32_t handle)
      : owner_(std::move(owner)), member_(member), handle_(handle) {}
  ~MountRelease() override {
    if (pending_) { owner_->AbandonUnpublishedMount(); }
  }
  void Arm() noexcept { pending_ = true; }
  X_STATUS Admit() noexcept override {
    return pending_ && !owner_->retiring() && !member_.namespace_retiring() &&
        owner_->phase_.load(std::memory_order_acquire) == Phase::kMountPending
        ? X_STATUS_SUCCESS : X_STATUS_CANCELLED;
  }
  void Release() noexcept override {
    owner_->member_ = &member_;
    owner_->raw_handle_ = handle_;
    owner_->phase_.store(Phase::kMounted, std::memory_order_release);
    pending_ = false;
  }
 private:
  const std::shared_ptr<InitialProfileStfsMount> owner_;
  Member& member_;
  const uint32_t handle_;
  bool pending_ = false;
};

InitialProfileStfsMount::InitialProfileStfsMount(std::shared_ptr<vfs::Device> parent,
    std::shared_ptr<const filesystem::ManagedDeviceIdentity> identity,
    std::filesystem::path package, uint64_t xuid, const ConsoleSigningIdentity& signer,
    std::unique_ptr<Stage> stage, std::vector<filesystem::ContentPackageInitialMember> recipe,
    uint64_t declared_creation, std::optional<util::AccountPayload> expected_account)
    : parent_(std::move(parent)), identity_(std::move(identity)), package_(std::move(package)),
      certificate_(signer.certificate()), declared_creation_(declared_creation),
      expected_account_(std::move(expected_account)),
      stage_(std::move(stage)), recipe_(std::move(recipe)), raw_header_(xuid, signer.console_id()) {}

std::shared_ptr<InitialProfileStfsMount> InitialProfileStfsMount::Prepare(
    std::shared_ptr<vfs::Device> parent, std::shared_ptr<const filesystem::ManagedDeviceIdentity> identity,
    std::filesystem::path package, uint64_t xuid, const ConsoleSigningIdentity& signer,
    std::unique_ptr<Stage> stage, std::vector<filesystem::ContentPackageInitialMember> recipe,
    uint64_t declared, std::error_code& error,
    std::optional<util::AccountPayload> expected_account) try {
  error.clear();
  const auto volume = parent ? parent->storage_volume() : nullptr;
  const auto parent_directory = parent ? parent->ManagedDirectoryIdentity() : nullptr;
  const auto stage_directory = identity ? identity->source()->directory_identity() : nullptr;
  const auto expected = ProfileStorageLease::ProfileRelative(xuid);
  if (!parent || parent->namespace_retiring() || parent->is_read_only() || !volume || !identity ||
      !stage || !xuid || package != expected || !parent_directory || !stage_directory ||
      !parent_directory->SameEntry({}, *stage_directory, {}) ||
      volume->source_id() != identity->source_id() ||
      volume->device_id() != identity->device_id() || !stage->MatchesDestination(*identity, package)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  return std::shared_ptr<InitialProfileStfsMount>(new InitialProfileStfsMount(
      std::move(parent), std::move(identity), std::move(package), xuid, signer,
      std::move(stage), std::move(recipe), declared, std::move(expected_account)));
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

bool InitialProfileStfsMount::retiring() const noexcept {
  return phase_.load(std::memory_order_acquire) == Phase::kCanceled ||
      parent_->namespace_retiring() || identity_->retiring();
}
bool InitialProfileStfsMount::raw_open_pending() const noexcept {
  return phase_.load(std::memory_order_acquire) == Phase::kRaw && !retiring();
}
bool InitialProfileStfsMount::IsMounted(const Member& member) const noexcept {
  return phase_.load(std::memory_order_acquire) == Phase::kMounted &&
      !retiring() && &member == member_ && !member.namespace_retiring() &&
      member.mount_parent() == parent_;
}
void InitialProfileStfsMount::AbandonUnpublishedMount() noexcept {
  std::lock_guard lock(mutex_);
  auto previous = Phase::kMountPending;
  if (phase_.compare_exchange_strong(previous, Phase::kRaw)) {
    raw_header_.AbandonUnpublishedMount();
  }
}
std::shared_ptr<InitialProfileStfsMount> InitialProfileStfsMount::FromRawFile(
    vfs::File& actual) {
  return std::dynamic_pointer_cast<InitialProfileStfsMount>(
      actual.folder_content_package());
}

void InitialProfileStfsMount::ObserveControlReturn(const vfs::Device& actual,
                                                    uint32_t code, X_STATUS status) {
  if (code != 3 || status != X_STATUS_SUCCESS) { return; }
  std::lock_guard lock(mutex_);
  if (phase_.load(std::memory_order_acquire) == Phase::kMounted &&
      &actual == member_ && control_scope_ == ControlScope::kAllocation &&
      allocation_ && !retiring()) {
    descriptor_returned_ = true;
  }
}

void InitialProfileStfsMount::ObserveFlushReturn(const vfs::File& actual,
                                                  uint32_t handle, X_STATUS status) {
  if (status != X_STATUS_SUCCESS) { return; }
  std::lock_guard lock(mutex_);
  if (phase_.load(std::memory_order_acquire) == Phase::kMounted &&
      &actual == raw_file_ && handle && handle == raw_handle_ &&
      header_staged_ && control_scope_ == ControlScope::kAllocation && !retiring()) {
    flush_returned_ = true;
  }
}

void InitialProfileStfsMount::ObserveDismountReturn(const vfs::Device& actual,
                                                    X_STATUS status) {
  if (status != X_STATUS_SUCCESS) { return; }
  std::lock_guard lock(mutex_);
  auto previous = Phase::kMounted;
  if (phase_.load(std::memory_order_acquire) == previous &&
      &actual == member_ && control_scope_ == ControlScope::kNone &&
      flush_returned_ && !retiring()) {
    phase_.compare_exchange_strong(previous, Phase::kDismounted);
  }
}

void InitialProfileStfsMount::ObserveRawHandleClose(const vfs::File& actual,
                                                   uint32_t handle) {
  std::lock_guard lock(mutex_);
  auto previous = Phase::kDismounted;
  if (phase_.load(std::memory_order_acquire) == previous &&
      &actual == raw_file_ && handle && handle == raw_handle_ && !retiring()) {
    phase_.compare_exchange_strong(previous, Phase::kClosed);
  }
}

InitialProfileStfsMount::ClosedPackage InitialProfileStfsMount::TakeClosedPackage(
    const filesystem::ManagedDeviceIdentity& identity,
    const std::filesystem::path& package) {
  if (global_critical_region::is_held_by_current_thread()) { return {}; }
  std::lock_guard lock(mutex_);
  auto previous = Phase::kClosed;
  if (phase_.load(std::memory_order_acquire) != previous || retiring() ||
      &identity != identity_.get() || package != package_ || !stage_ ||
      !stage_->MatchesDestination(identity, package) ||
      !phase_.compare_exchange_strong(previous, Phase::kConsumed)) {
    return {};
  }
  return {std::move(stage_), std::move(checkpoint_)};
}

void InitialProfileStfsMount::RawFileDestroyed(const vfs::File& actual) {
  {
    std::lock_guard lock(mutex_);
    if (raw_file_ != &actual) { return; }
    raw_file_ = nullptr;
    const auto phase = phase_.load(std::memory_order_acquire);
    // A proven closed slot can outlive destruction of the raw object. The
    // original creation owner still has to publish or abandon this stage.
    if (phase == Phase::kClosed || phase == Phase::kConsumed) { return; }
  }
  Cancel();
}

void InitialProfileStfsMount::Cancel() {
  // Mount output copies and cancellation share the existing guest-I/O
  // publication boundary. Stage cleanup must run with the region released.
  {
    auto namespace_lock = global_critical_region::AcquireDirect();
    phase_.store(Phase::kCanceled, std::memory_order_release);
  }
  std::unique_ptr<Stage> retired;
  {
    std::lock_guard lock(mutex_);
    raw_header_.Cancel();
    retired = std::move(stage_);
  }
}

std::unique_ptr<vfs::File> InitialProfileStfsMount::OpenRaw(
    uint32_t access, vfs::FileDisposition disposition, std::error_code& error) try {
  error.clear();
  std::lock_guard lock(mutex_);
  if (retiring() || raw_file_ || !(access & kWritable) ||
      (disposition != vfs::FileDisposition::kCreate &&
       disposition != vfs::FileDisposition::kOpenIf)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  auto entry = std::make_unique<StageEntry>(
      parent_.get(), xe::utf8::fix_guest_path_separators(package_.generic_string()),
      vfs::kFileAttributeNormal);
  auto raw = std::make_unique<RawFile>(access, std::move(entry), shared_from_this());
  raw_file_ = raw.get();
  return raw;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

X_STATUS InitialProfileStfsMount::PrepareMemberDevice(std::string_view name,
    const MountRequest& packet, std::shared_ptr<vfs::File> backing,
    std::unique_ptr<vfs::Device>& output, std::unique_ptr<MountAdmission>& admission) try {
  output.reset();
  admission.reset();
  std::lock_guard lock(mutex_);
  if (retiring() || phase_.load() != Phase::kRaw || !backing ||
      backing.get() != raw_file_ || backing->retained_device() != parent_ ||
      !raw_header_.CanMount(packet)) {
    return X_STATUS_ACCESS_DENIED;
  }
  auto member = std::make_unique<Member>(name, shared_from_this());
  auto scope = std::make_unique<MountRelease>(
      shared_from_this(), *member, packet.backing_handle);
  // The bytes cannot change while this lock is held. Guest I/O opens once the
  // common STFS mount writer commits the device and returns both outputs.
  if (!raw_header_.PublishMount(packet)) { return X_STATUS_INVALID_PARAMETER; }
  auto previous = Phase::kRaw;
  if (!phase_.compare_exchange_strong(previous, Phase::kMountPending)) {
    raw_header_.AbandonUnpublishedMount();
    return X_STATUS_CANCELLED;
  }
  scope->Arm();
  output = std::move(member);
  admission = std::move(scope);
  return X_STATUS_SUCCESS;
} catch (const std::bad_alloc&) {
  return X_STATUS_NO_MEMORY;
}

X_STATUS InitialProfileStfsMount::Control(uint32_t code, std::span<uint8_t> bytes,
                                          uint32_t* transferred) try {
  if (!transferred) { return X_STATUS_INVALID_PARAMETER; }
  *transferred = 0;
  if (global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  std::lock_guard lock(mutex_);
  if (retiring() || phase_.load() != Phase::kMounted) { return X_STATUS_CANCELLED; }
  if (bytes.size() != (code == 3 || code == 4 ? 36u : 0u)) {
    return X_STATUS_INVALID_PARAMETER;
  }
  if (code == 0) {
    if (control_scope_ == ControlScope::kNone) {
      control_scope_ = ControlScope::kAllocation;
      descriptor_returned_ = false;
    } else if (control_scope_ == ControlScope::kAllocation &&
               descriptor_returned_ && checkpoint_.empty()) {
      control_scope_ = ControlScope::kHeader;
    } else {
      return X_STATUS_INVALID_DEVICE_REQUEST;
    }
    return X_STATUS_SUCCESS;
  }
  if (control_scope_ == ControlScope::kNone) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  if (code == 1) {
    control_scope_ = control_scope_ == ControlScope::kHeader
                         ? ControlScope::kAllocation
                         : ControlScope::kNone;
    return X_STATUS_SUCCESS;
  }
  if (control_scope_ != ControlScope::kAllocation) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  if (code == 2) {
    if (allocation_) { return X_STATUS_SUCCESS; }
    std::error_code error;
    auto sealed = stage_->SealAllocationMembers(std::move(recipe_), error);
    if (!sealed) { return vfs::HostStorageError(error); }
    allocation_ = FreshProfileConEpoch::PrepareInitialAllocation(
        std::move(sealed), *identity_, package_, declared_creation_, error);
    return allocation_ ? X_STATUS_SUCCESS : vfs::HostStorageError(error);
  }
  if (code == 3 && allocation_) {
    std::ranges::copy(allocation_->descriptor(), bytes.begin());
    *transferred = uint32_t(bytes.size());
    return X_STATUS_SUCCESS;
  }
  if (code == 4 && descriptor_returned_ && allocation_ &&
      std::ranges::equal(bytes, allocation_->descriptor())) {
    std::error_code error;
    const auto raw = raw_header_.CheckpointBytes(error);
    if (raw.empty()) { return vfs::HostStorageError(error); }
    checkpoint_ = allocation_->BindSignedHeader(raw, certificate_, error);
    return checkpoint_.empty() ? vfs::HostStorageError(error) : X_STATUS_SUCCESS;
  }
  return X_STATUS_INVALID_DEVICE_REQUEST;
} catch (const std::bad_alloc&) {
  return X_STATUS_NO_MEMORY;
}
}  // namespace xe::kernel::xam
