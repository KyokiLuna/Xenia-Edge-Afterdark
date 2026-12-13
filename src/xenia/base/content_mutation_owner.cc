/**
 * Xenia : Xbox 360 Emulator Research Project
 * Released under the BSD license - see LICENSE in the root for details.
 */
#include "xenia/base/snapshot_publication_set.h"
#include "xenia/base/content_mutation_owner.h"
#include <algorithm>
#include <array>
#include <new>
#include <random>
#include <set>
#include "xenia/base/mutex.h"
#include "xenia/base/utf8.h"
#include "xenia/base/managed_storage_bootstrap.h"
namespace xe::filesystem {
namespace {
namespace wire = content_mutation_wire;
namespace package_wire = content_package_mutation_wire;
std::string UuidText(const ManagedDeviceIdentity::Uuid& uuid) {
  constexpr char hex[] = "0123456789abcdef";
  std::string text;
  for (auto byte : uuid) { text += hex[byte >> 4]; text += hex[byte & 15]; }
  return text;
}
std::error_code Error(std::errc value) { return std::make_error_code(value); }
bool Equal(std::span<const uint8_t> a, std::span<const uint8_t> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}
std::string Nonce() {
  constexpr char hex[] = "0123456789abcdef";
  std::random_device random;
  std::string out;
  for (unsigned i = 0; i != 4; ++i) {
    const uint32_t value = random();
    for (unsigned j = 0; j != 8; ++j) { out += hex[(value >> (4*j)) & 15]; }
  }
  return out;
}
void Number(std::vector<uint8_t>& out, uint64_t n) {
  for (int shift = 56; shift >= 0; shift -= 8) { out.push_back(uint8_t(n >> shift)); }
}
std::filesystem::path Journal(std::string_view nonce, bool done = false) {
  return "content-" + std::string(nonce) + (done ? ".done" : ".intent");
}
std::filesystem::path PreparationJournal(std::string_view nonce) {
  return "content-" + std::string(nonce) + ".plan";
}
std::filesystem::path AbortJournal(std::string_view nonce) {
  return "content-" + std::string(nonce) + ".abort";
}
std::filesystem::path PreservationJournal(std::string_view nonce, bool header) {
  return "content-" + std::string(nonce) + (header ? ".keep1" : ".keep0");
}
bool HasPreparation(const wire::Record& r) {
  return std::any_of(r.preparation_digest.begin(),r.preparation_digest.end(),[](uint8_t b) { return b != 0; });
}
std::filesystem::path StreamJournal(std::string_view nonce) {
  return "content-" + std::string(nonce) + ".stream";
}
bool SameStreamAuthority(const wire::Record& admitted, const wire::Record& complete) {
  if (!admitted.streamed || !admitted.stream_pending || !complete.streamed ||
      complete.stream_pending || admitted.identity != complete.identity ||
      admitted.kind != complete.kind || admitted.nonce != complete.nonce ||
      admitted.package != complete.package ||
      admitted.target != complete.target ||
      admitted.preparation_digest != complete.preparation_digest ||
      admitted.stage != complete.stage ||
      admitted.stage_file != complete.stage_file ||
      admitted.directory_stage != complete.directory_stage ||
      admitted.intended != complete.intended ||
      admitted.initial_tree.size() != complete.initial_tree.size()) {
    return false;
  }
  std::map<std::filesystem::path, const ContentPackageInitialEntry*> rows;
  for (const auto& row : admitted.initial_tree) { rows.emplace(row.entry.relative, &row); }
  for (const auto& row : complete.initial_tree) {
    const auto found = rows.find(row.entry.relative);
    if (found == rows.end()) { return false; }
    const auto& expected = found->second->entry;
    if (row.entry.file != expected.file || row.entry.mode != expected.mode ||
        row.entry.directory != expected.directory ||
        (!row.entry.directory && row.entry.bytes != expected.bytes)) { return false; }
  }
  return true;
}
struct Active {
  std::atomic<uint64_t>& value;
  explicit Active(std::atomic<uint64_t>& v) : value(v) { value.fetch_add(1, std::memory_order_acq_rel); }
  ~Active() { value.fetch_sub(1, std::memory_order_acq_rel); }
};
}
std::vector<uint8_t> ContentMutationOwner::BootstrapMarker(
    const ManagedDeviceIdentity& identity, const HostStorageRoot& root,
    const HostStorageRoot& records, const HostStorageRoot& staging,
    std::error_code& error) {
  error.clear();
  if (xe::global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted); return {};
  }
  // Byte-for-byte XCMOWN1 producer, shared by the ordinary factory and the
  // native component initializer. Native IDs describe actual retained roots;
  // the resulting detached bytes confer no creation/publication authority.
  std::vector<uint8_t> marker{'X','C','M','O','W','N','1','\n'};
  marker.insert(marker.end(), identity.uuid().begin(), identity.uuid().end());
  Number(marker, identity.directory_file_id());
  Number(marker, identity.device_id());
  const auto& source = identity.source_id();
  Number(marker, source.size()); marker.insert(marker.end(), source.begin(), source.end());
  for (const auto* owned : {&root, &records, &staging}) {
    const auto id = owned->IntentRootIdentity(error);
    if (error) { return {}; } Number(marker, id.directory);
  }
  const auto digest = wire::Digest(marker, error);
  if (error) { return {}; }
  marker.insert(marker.end(), digest.begin(), digest.end());
  return marker;
}
struct ContentMutationOwner::PackageDeletionRecord final {
  std::weak_ptr<const ContentMutationOwner> owner;
  const std::string nonce;
  const std::filesystem::path package, header_target;
  uint64_t op_directory = 0, encoded_bytes = 0;
  std::array<uint8_t, 32> encoded_digest{};
  bool bound = false, absent = false, terminal_durable = false;
  // The SAME namespace views transfer at Done, before pending rows are erased.
  // No raw CM/PM pointer, callback or strong backlink to the issuing owner.
  std::shared_ptr<HostStorageRoot> package_view, header_view;
  PackageDeletionRecord(std::shared_ptr<const ContentMutationOwner> issuing,
      std::string value, std::filesystem::path path, std::filesystem::path header)
      : owner(std::move(issuing)), nonce(std::move(value)), package(std::move(path)),
        header_target(std::move(header)) {}
  ~PackageDeletionRecord() {
    if (header_view) { header_view->ReleaseContentNamespace(); }
    if (package_view) { package_view->ReleaseContentNamespace(); }
  }
};
std::error_code ContentMutationOwner::CheckCurrent() const {
  if (xe::global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  if (error_) { return error_; }
  if (!identity_ || !content_ || !records_ || !staging_ || !source_lease_ ||
      identity_->source().get() != content_.get() ||
      !content_->IntentLeaseMatches(*source_lease_)) {
    return Error(std::errc::permission_denied);
  }
  auto error = identity_->CheckCurrent();
  if (!error) { error = recovery_->CheckTarget(*content_); }
  return error;
}
std::shared_ptr<ContentMutationOwner> ContentMutationOwner::OpenInternal(
    std::shared_ptr<HostStorageRoot> content,
    std::shared_ptr<const ManagedDeviceIdentity> identity,
    std::shared_ptr<HostStorageRoot> parent,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::shared_ptr<const HostStorageIntentLease> source_lease,
    bool initialize, ManagedBootstrapCreationPermit* creation) {
  auto out = std::shared_ptr<ContentMutationOwner>(new ContentMutationOwner);
  out->content_ = std::move(content); out->identity_ = std::move(identity);
  out->parent_ = std::move(parent); out->recovery_ = std::move(recovery);
  out->source_lease_ = std::move(source_lease);
  auto& error = out->error_;
  if (xe::global_critical_region::is_held_by_current_thread() ||
      !out->content_ || !out->identity_ || !out->parent_ || !out->recovery_ ||
      out->identity_->source().get() != out->content_.get() ||
      !out->source_lease_ ||
      !out->content_->IntentLeaseMatches(*out->source_lease_)) {
    error = Error(std::errc::permission_denied); return out;
  }
  if (creation) {
    error = creation->Consume(ManagedBootstrapCreationPermit::Purpose::kContentMutation,
                              *out->identity_, *out->parent_, *out->source_lease_);
    if (!error) { error = out->identity_->CheckBootstrapCurrent(*creation); }
    // The capsule producer publishes both complete component and link before
    // opening this owner. A permit never enables this legacy staging path.
    initialize = false;
  } else {
    error = out->identity_->CheckCurrent();
    if (!error && out->identity_->binding_required()) {
      error = ManagedStorageBootstrap::ValidateOwnerParent(*out->identity_, *out->parent_);
      initialize = false;
    }
  }
  if (!error) { error = out->recovery_->CheckTarget(*out->content_); }
  if (error) { return out; }
  out->wire_identity_ = {out->identity_->uuid(), out->identity_->content_epoch(),
      out->identity_->directory_file_id(), out->identity_->device_id(),
      out->identity_->source_id()};
  const auto key = UuidText(out->identity_->uuid());
  const auto directory = ".xenia-content-mutations-v1-" + key;
  const auto link_name = "content-mutations-v1-" + key + ".owner";
  auto link = out->parent_->CaptureSnapshot(link_name, 4096, error);
  if (!link) { return out; }
  auto root = out->parent_->Subroot(directory, false, error);
  bool created = false;
  if (!root && error == std::errc::no_such_file_or_directory &&
      !link->exists() && initialize) {
    error = out->parent_->Create(directory, true);
    if (error) { return out; }
    created = true;
    root = out->parent_->Subroot(directory, false, error);
  }
  if (!root || (created == link->exists())) {
    if (!error) { error = Error(std::errc::state_not_recoverable); }
    return out;
  }
  // Never adopt a partial existing directory merely because its link is gone.
  if (!created && !link->exists()) {
    error = Error(std::errc::state_not_recoverable); return out;
  }
  if (creation) {
    // Preserve the producer's exact canonical native component capability;
    // the consumed permit proves it against this ordinary named resolution.
    root=creation->ComponentRoot(root,error);
    if (!root || error) { return out; }
  }
  error = root->PrivateDirectory();
  if (!error) { error = root->IntentDisjointFrom(*out->content_); }
  if (error) { return out; }
  for (const auto* leaf : {"records", "staging"}) {
    if (created) { error = root->Create(leaf, true); if (error) { return out; } }
    auto child = root->Subroot(leaf, false, error);
    if (!child) { return out; }
    error = child->PrivateDirectory();
    if (error) { return out; }
    if (std::string_view(leaf) == "records") {
      out->records_ = child->ProtectContentMutations(error);
    } else {
      // This actual private child is a native construction namespace, not a
      // guest-relative view of Content. Keep its exact retained dependency,
      // identity, readonly policy and retirement chain, while source guest
      // exclusions continue to protect it through the shared native registry.
      auto native_stage = child->IndependentNamespaceView(error);
      // Native staging remains private while its operation still depends on
      // the exact live content generation, including after physical anchoring.
      out->staging_ = native_stage ? native_stage->WithDependency(out->content_, error)
                                  : nullptr;
      if (!out->staging_ && !error) {
        error = Error(std::errc::state_not_recoverable);
      }
    }
    if (error) { return out; }
  }
  const auto marker = BootstrapMarker(*out->identity_, *root,
                                       *out->records_, *out->staging_, error);
  if (error) { return out; }
  if (created) {
    const auto written = out->records_->WriteNewFile("owner.v1", marker);
    error = written.error;
    if (!error && written.bytes != marker.size()) { error = Error(std::errc::io_error); }
    if (!error) { error = root->FlushDirectory(); }
    if (!error) { error = out->parent_->FlushDirectory(); }
    if (!error) {
      // External link is the final initialization commit. Missing committed
      // children refuse noncreating; failed creation stays private/uncertain.
      const auto linked = out->parent_->WriteNewFile(link_name, marker);
      error = linked.error;
      if (!error && linked.bytes != marker.size()) { error = Error(std::errc::io_error); }
    }
  } else if (!Equal(link->bytes(), marker)) {
    error = Error(std::errc::state_not_recoverable);
  }
  if (error) { return out; }
  const auto actual = out->records_->CaptureSnapshot("owner.v1", 4096, error);
  if (!error && (!actual || !actual->exists() || !Equal(actual->bytes(), marker))) {
    error = Error(std::errc::state_not_recoverable);
  }
  // A pending owner is a private retained initializer result, never a ready
  // catalog authority. The coordinator commits its durable binding under the
  // same source exclusion, then calls ordinary Recover before publication.
  // Operational CheckCurrent remains strict; no token is retained or replayed.
  if (!error && !creation) { error = out->RecoverLocked(); }
  out->blocked_.store(creation || bool(error), std::memory_order_release);
  return out;
}
bool ContentMutationOwner::Visible(const std::filesystem::path& package) const {
  return ready() && content_->ContentNamespaceReady(package);
}
std::unique_ptr<HostStorageContentTree> ContentMutationOwner::CapturePackage(
    const std::filesystem::path& package, std::error_code& error,
    std::shared_ptr<const HostStorageRoot> admission_root) const {
  if (admission_root && (admission_root->retiring() ||
      !content_ || admission_root->path() != content_->path())) {
    error = Error(std::errc::no_such_device); return {};
  }
  if (!wire::ValidPackage(package) || !Visible(package)) {
    error = Error(std::errc::permission_denied); return {};
  }
  error = CheckCurrent();
  if (error) { return {}; }
  auto captured = content_->CaptureContentTree(package, error);
  if (captured) { captured->BindIdentity(identity_, source_lease_, std::move(admission_root)); }
  return captured;
}
ContentMutationOwner::RawPackageInput::~RawPackageInput() {
  if (!owner_) {
    return;
  }
  file_.reset();
  tree_.reset();
  companion_view_->ReleaseContentNamespace();
  package_view_->ReleaseContentNamespace();
  owner_->active_.fetch_sub(1, std::memory_order_acq_rel);
}

uint64_t ContentMutationOwner::RawPackageInput::size() const {
  return before_.size;
}

const wire::Identity& ContentMutationOwner::RawPackageInput::source_identity()
    const {
  return owner_->wire_identity_;
}

const std::filesystem::path& ContentMutationOwner::RawPackageInput::package()
    const {
  return tree_->relative();
}

uint64_t ContentMutationOwner::RawPackageInput::primary_file() const {
  return tree_->top_info().file_id;
}

std::error_code ContentMutationOwner::RawPackageInput::CheckCurrent() const {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  if (!owner_->ready() || admission_root_->retiring()) {
    return Error(std::errc::no_such_device);
  }
  auto error = owner_->CheckCurrent();
  if (!error) {
    error =
        package_view_->CheckReservedRawPackage(package(), tree_->top_info());
  }
  if (error) {
    return error;
  }
  const auto current = QueryRetainedFileMetadata(*file_, error);
  if (!current || current->size != before_.size ||
      current->write_timestamp != before_.write_timestamp ||
      current->change_timestamp != before_.change_timestamp) {
    return error ? error : Error(std::errc::state_not_recoverable);
  }
  return admission_root_->retiring() ? Error(std::errc::no_such_device)
                                     : std::error_code{};
}

FileIoResult ContentMutationOwner::RawPackageInput::Read(
    uint64_t offset, std::span<uint8_t> output) const {
  if (global_critical_region::is_held_by_current_thread()) {
    return {Error(std::errc::operation_not_permitted), 0};
  }
  if (offset > before_.size || output.size() > before_.size - offset) {
    return {Error(std::errc::invalid_argument), 0};
  }
  if (admission_root_->retiring() || !owner_->ready()) {
    return {Error(std::errc::no_such_device), 0};
  }
  if (output.empty()) {
    return {};
  }
  auto result = file_->ReadResult(size_t(offset), output);
  if (!result.error && result.bytes != output.size()) {
    result.error = Error(std::errc::io_error);
  }
  if (!result.error && admission_root_->retiring()) {
    result.error = Error(std::errc::no_such_device);
  }
  return result;
}

std::unique_ptr<ContentMutationOwner::RawPackageInput>
ContentMutationOwner::CaptureRawPackageInput(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageRoot> admission_root,
    std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  if (!admission_root) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  std::lock_guard operation(operation_mutex_);
  if (!idle()) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  Active active(active_);
  if ((error = CheckStreamAdmissionRoot(*admission_root))) {
    return {};
  }
  auto tree = CapturePackage(package, error, admission_root);
  if (!tree) {
    return {};
  }
  const auto& expected = tree->top_info();
  if (!expected.regular || expected.directory || expected.links != 1) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  if (expected.size > std::min<uint64_t>(wire::kMaximumStreamBytes, SIZE_MAX)) {
    error = Error(std::errc::file_too_large);
    return {};
  }
  auto captured = std::unique_ptr<RawPackageInput>(new RawPackageInput);
  captured->package_view_ =
      content_->ReserveContentNamespace(package, expected, true, error);
  if (!captured->package_view_) {
    return {};
  }
  auto companion = package;
  companion += ".data";
  captured->companion_view_ = captured->package_view_->ReserveContentNamespace(
      companion, {}, true, error, true);
  if (!captured->companion_view_) {
    if (error == std::errc::file_exists) {
      error = Error(std::errc::operation_not_supported);
    }
    return {};
  }
  captured->file_ = captured->package_view_->OpenFile(
      package, FileAccess::kFileReadData, error);
  const auto info =
      captured->file_ ? captured->file_->QueryInfo(error) : std::nullopt;
  if (!info || !info->regular || info->links != 1 ||
      info->file_id != expected.file_id ||
      info->filesystem_id != expected.filesystem_id ||
      info->size != expected.size) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  const auto before = QueryRetainedFileMetadata(*captured->file_, error);
  if (!before || before->size != expected.size) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  captured->before_ = *before;
  captured->tree_ = std::move(tree);
  captured->admission_root_ = std::move(admission_root);
  captured->owner_ = shared_from_this();
  active_.fetch_add(1, std::memory_order_acq_rel);
  if ((error = captured->CheckCurrent())) {
    return {};
  }
  return captured;
}

std::shared_ptr<const HostStorageSnapshotToken> ContentMutationOwner::CaptureMetadata(
    Kind kind, const std::filesystem::path& package,
    const std::filesystem::path& exact, std::error_code& error,
    HeaderParents parents) const {
  wire::Record slot; slot.kind = kind; slot.package = package; slot.target = exact;
  if (!ready() || !wire::ValidPackage(package) || wire::Target(slot).empty()) {
    error = Error(std::errc::permission_denied); return {};
  }
  error = CheckCurrent();
  if (!error) { error = content_->CheckContentPathCase(package); }
  if (!error) { error = content_->CheckContentPathCase(exact); }
  if (error) { return {}; }
  auto token = content_->CaptureSnapshot(exact, wire::kMaximumMetadataBytes, error, true);
  if (parents == HeaderParents::kExistingOnly) {
    if (token && !token->exists()) {
      error = Error(std::errc::no_such_file_or_directory);
      return {};
    }
    return token;
  }
  if (!token && error == std::errc::no_such_file_or_directory &&
      (kind == Kind::kHeader || kind == Kind::kCreate)) {
    error = EnsureParents(exact.parent_path(), *content_);
    if (!error) {
      token = content_->CaptureSnapshot(exact, wire::kMaximumMetadataBytes, error, true);
    }
  }
  return token;
}
std::error_code ContentMutationOwner::RepairEmptyProfileHeader(
    const std::filesystem::path& package, const std::filesystem::path& target,
    std::shared_ptr<const HostStorageSnapshotToken> account,
    std::span<const uint8_t> descriptor, const std::atomic<bool>* canceled) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  // This is a single external sidecar publication. The mounted Account owns
  // its real leaf reservation, so the generic package-wide mutation authority
  // must remain excluded. Keep both admissions through the shared byte CAS.
  wire::Record slot;
  slot.kind = Kind::kHeader;
  slot.package = package;
  slot.target = target;
  if (wire::Target(slot).empty() || !account || !account->exists() || !content_ ||
      !content_->directory_identity() || !account->root() ||
      !account->root()->directory_identity() ||
      account->root()->path() != content_->path() / package ||
      !xe::utf8::equal_case(account->relative().generic_string(), "Account") ||
      descriptor.empty() || descriptor.size() > wire::kMaximumMetadataBytes) {
    return Error(std::errc::invalid_argument);
  }
  std::unique_lock operation(operation_mutex_, std::try_to_lock);
  if (!operation.owns_lock() || !idle()) {
    return Error(std::errc::device_or_resource_busy);
  }
  Active active(active_);
  auto error = CheckCurrent();
  if (error) { return error; }
  if (!content_->directory_identity()->SameEntry(
          package, *account->root()->directory_identity(), {})) {
    return Error(std::errc::state_not_recoverable);
  }
  auto source = content_->WithDependency(account->root(), error);
  if (!source) { return error; }
  error = source->CheckContentPathCase(target);
  if (error) { return error; }
  auto parent = source->Subroot(target.parent_path(), false, error);
  if (!parent && error == std::errc::no_such_file_or_directory) {
    // Creating the canonical metadata parents is lawful only while the exact
    // Account and its owned profile directory still exist. No parent of the
    // retained package, nor any actual package directory, is overwritten.
    if (!account->root()->ValidateSnapshotBatch({account}, error)) { return error; }
    error = EnsureParents(target.parent_path(), *source);
    if (error) { return error; }
    parent = source->Subroot(target.parent_path(), false, error);
  }
  if (!parent) { return error; }
  auto before = parent->CaptureSnapshot(target.filename(), descriptor.size(), error, true);
  // Packed/native headers and unknown sidecar layouts never admit this lane.
  if (error == std::errc::file_too_large) { return {}; }
  if (!before) { return error; }
  const auto eligible = [&](const HostStorageSnapshotToken& token) {
    return !token.exists() || (token.bytes().size() == descriptor.size() &&
        std::all_of(token.bytes().begin(), token.bytes().end(),
                    [](uint8_t byte) { return !byte; }));
  };
  if (!eligible(*before)) { return {}; }
  auto reserved = parent->ReserveSnapshotFile(before, error);
  if (!reserved) { return error; }
  auto exact = reserved->CaptureSnapshot(target.filename(), descriptor.size(), error, true);
  if (!exact) { return error; }
  if (!eligible(*exact)) { return Error(std::errc::state_not_recoverable); }
  auto prepared = SnapshotPublisher::Prepare(*recovery_, exact, descriptor, canceled);
  if (prepared->receipt().error) { return prepared->receipt().error; }
  // Reread the exact encrypted Account under the same filesystem guard used
  // for the real target replacement. A retired source/dependency also fails
  // inside the CAS. Release the guard before dropping either storage owner.
  auto batch = account->root()->ValidateSnapshotBatch({account}, error);
  if (!batch) { return error; }
  const auto receipt = SnapshotPublisher::CommitWithSnapshotGuard(*prepared, *batch, canceled);
  return receipt.error ? receipt.error : (receipt.durable ? std::error_code{}
                                                       : Error(std::errc::io_error));
}

std::error_code ContentMutationOwner::EnsureParents(
    const std::filesystem::path& relative, const HostStorageRoot& root) const {
  std::error_code error;
  std::filesystem::path current;
  for (const auto& part : relative) {
    current /= part;
    auto child = root.Subroot(current, false, error);
    if (!child && error == std::errc::no_such_file_or_directory) {
      error = root.Create(current, true);
      if (error && error != std::errc::file_exists) { return error; }
      child = root.Subroot(current, false, error);
      if (child) { error = root.FlushDirectory(current.parent_path()); }
    }
    if (!child || error) { return error; }
  }
  return {};
}
std::error_code ContentMutationOwner::AppendRecord(
    const std::filesystem::path& path, std::span<const uint8_t> bytes) {
  std::string temporary;
  for (unsigned i = 0; i != 8 && !wire::ValidNonce(temporary); ++i) { temporary = Nonce(); }
  if (!wire::ValidNonce(temporary)) { return Error(std::errc::io_error); }
  unsigned stop = 0;
  if (!record_stop_suffix_.empty() && path.string().ends_with(record_stop_suffix_)) {
    stop = record_stop_boundary_; record_stop_suffix_.clear(); record_stop_boundary_ = 0;
  }
  return records_->AppendContentRecord(path,bytes,temporary,stop);
}
void ContentMutationOwner::MutationNamespace::Release() const {
  if (metadata) { metadata->ReleaseContentNamespace(); }
  if (package) { package->ReleaseContentNamespace(); }
}
std::optional<ContentMutationOwner::MutationNamespace>
ContentMutationOwner::ReserveMutationNamespace(
    const wire::Record& record, const HostStorageSnapshotToken& expected,
    std::error_code& error) {
  MutationNamespace scope;
  if (record.kind != Kind::kCreate) {
    scope.package = content_->ReserveContentIo(record.package, error);
    if (!scope.package) { return {}; }
  }
  const auto& header_authority = scope.package ? scope.package : content_;
  std::optional<FileHandleInfo> before;
  if (expected.exists()) { before = expected.info(); }
  scope.metadata = header_authority->ReserveContentNamespace(
      record.target, before, false, error);
  if (!scope.metadata) { scope.Release(); return {}; }
  scope.before = scope.metadata->CaptureSnapshot(
      record.target, wire::kMaximumMetadataBytes, error, true);
  if (!scope.before || scope.before->exists() != expected.exists() ||
      (scope.before->exists() &&
       (scope.before->info().file_id != expected.info().file_id ||
        !Equal(scope.before->bytes(), expected.bytes())))) {
    if (!error) {
      const auto occupied = record.streamed && scope.before && scope.before->exists();
      error = Error(occupied ? std::errc::file_exists : std::errc::state_not_recoverable);
    }
    scope.Release();
    return {};
  }
  if (record.kind == Kind::kCreate) {
    error = EnsureParents(record.package.parent_path(), *content_);
    if (!error) {
      scope.package = content_->ReserveContentNamespace(record.package, {}, true, error);
    }
    if (!scope.package) { scope.Release(); return {}; }
  }
  return scope;
}
void ContentMutationOwner::RetainMutationNamespace(
    const wire::Record& record, const MutationNamespace& scope,
    std::shared_ptr<const HostStorageRoot> initial_stage) {
  blocked_.store(true, std::memory_order_release);
  const auto directory = initial_stage ? record.directory_stage : 0;
  pending_reservations_[record.target] = {
      record.nonce, scope.metadata, {}, directory, initial_stage};
  if (scope.package) {
    pending_reservations_[record.package] = {
        record.nonce, scope.package, {}, directory, std::move(initial_stage)};
  }
}
std::error_code ContentMutationOwner::BeginPreparation(wire::Record& record,
    const MutationNamespace& scope, std::span<const uint8_t> header,
    std::vector<uint8_t>& encoded, const InitialPreparationHandoff* private_stage) {
  const auto peer = content_->CheckContentPreparationPeer(*staging_);
  if (peer) { scope.Release(); return peer; }
  // Keep the same permits before appending the plan. A staged producer has
  // already written private members. Return ownership to recovery even if the
  // plan append fails, since its canonical rename may have already landed.
  RetainMutationNamespace(record, scope, private_stage ? private_stage->stage : nullptr);
  if (private_stage) {
    private_stage->retained = true;
  }
  wire::Preparation plan{record.identity,record.nonce,record.package,record.target,
                          uint64_t(header.size()),{}};
  std::error_code error;
  plan.header_digest = wire::Digest(header,error);
  const auto& before = *scope.before;
  if (!error && before.exists()) {
    plan.before_file = before.info().file_id; plan.before_bytes = before.bytes().size();
    plan.before_digest = wire::Digest(before.bytes(),error);
  }
  if (!error) { encoded = wire::EncodePreparation(plan,error); }
  if (!error) { error = AppendRecord(PreparationJournal(plan.nonce),encoded); }
  if (!error) {
    record.preparation_digest = wire::Digest(encoded,error);
    record.stage = wire::PreparationStage(plan);
  }
  // One-shot callers begin before any dependent artifacts exist. Their
  // original recovery path can start from a fresh claim.
  if (error && !private_stage) {
    scope.Release();
    pending_reservations_.erase(record.target);
    pending_reservations_.erase(record.package);
  }
  return error;
}
std::vector<std::filesystem::path> ContentMutationOwner::PreservedArtifacts() const {
  std::lock_guard operation(operation_mutex_);
  return preserved_artifacts_;
}
uint64_t ContentMutationOwner::RetainedInitialStageDirectory(
    std::string_view nonce) const {
  const auto claimant = std::find_if(
      pending_reservations_.begin(), pending_reservations_.end(),
      [nonce](const auto& entry) {
        return entry.second.initial_stage_pin && entry.second.nonce == nonce;
      });
  return claimant == pending_reservations_.end() ? 0
                                                 : claimant->second.initial_stage_directory;
}
std::error_code ContentMutationOwner::PreserveArtifact(wire::Preservation ticket,
    const std::shared_ptr<HostStorageRoot>& source, unsigned stop_boundary) {
  std::error_code error;
  const auto space = source->Observe();
  if (space.error || !space.available || space.read_only ||
      std::min(space.usable_bytes,preparation_space_ceiling_.value_or(UINT64_MAX)) < (1u << 16)) {
    return space.error ? space.error : Error(space.read_only ? std::errc::read_only_file_system : std::errc::no_space_on_device);
  }
  const auto leaf = PreservationJournal(ticket.nonce,ticket.header);
  const auto existing = records_->CaptureSnapshot(leaf,4096,error);
  if (!existing) { return error; }
  if (existing->exists()) {
    wire::Preservation prior;
    if (!wire::DecodePreservation(existing->bytes(),prior,error) ||
        prior.identity != ticket.identity || prior.nonce != ticket.nonce ||
        prior.header != ticket.header || prior.source != ticket.source ||
        prior.preparation_digest != ticket.preparation_digest ||
        (ticket.file && (prior.file != ticket.file || prior.directory != ticket.directory))) {
      return error ? error : Error(std::errc::state_not_recoverable);
    }
    ticket = std::move(prior);
  } else {
    const auto observed = source->ObservePreparationArtifact(ticket.source,error);
    if (error) { return error; }
    if (!observed) {
      return ticket.file ? Error(std::errc::state_not_recoverable) : std::error_code{};
    }
    if ((ticket.file && observed->file_id != ticket.file) ||
        observed->directory != !ticket.header ||
        (!observed->directory && !observed->regular)) {
      return Error(std::errc::state_not_recoverable);
    }
    ticket.file = observed->file_id; ticket.directory = observed->directory;
    const auto encoded = wire::EncodePreservation(ticket,error);
    if (!error) { error = AppendRecord(leaf,encoded); }
    if (error) { return error; }
  }
  if (stop_boundary == 1) { return Error(std::errc::operation_canceled); }
  const auto destination = wire::PreservationDestination(ticket);
  error = source->PreservePreparationArtifact(ticket.source,ticket.file,ticket.directory,
                                               *staging_,destination);
  if (!error) {
    const auto path = staging_->path()/destination;
    if (std::find(preserved_artifacts_.begin(),preserved_artifacts_.end(),path) == preserved_artifacts_.end()) {
      preserved_artifacts_.push_back(path);
    }
  }
  if (!error && stop_boundary == 2) { return Error(std::errc::operation_canceled); }
  return error;
}
std::error_code ContentMutationOwner::CheckPreparationBefore(const wire::Preparation& plan,
    const HostStorageSnapshotToken& before) const {
  if (before.exists() != bool(plan.before_file)) { return Error(std::errc::state_not_recoverable); }
  std::error_code error;
  if (before.exists() && (before.info().file_id != plan.before_file ||
      before.bytes().size() != plan.before_bytes || wire::Digest(before.bytes(),error) != plan.before_digest)) {
    return error ? error : Error(std::errc::state_not_recoverable);
  }
  return error;
}
std::error_code ContentMutationOwner::ObservePreparationBackup(const wire::Preparation& plan) {
  if (!plan.before_file) { return {}; }
  // SnapshotPublisher may have created an incomplete backup before the full
  // intent exists. Plan-only abort keeps the exact semantic Header untouched;
  // the named backup is only retained opaque evidence, never restore authority.
  const auto relative = "snapshot-"+plan.nonce+".bin";
  std::error_code error;
  const auto token = recovery_->root()->CaptureSnapshot(relative,wire::kMaximumMetadataBytes,error);
  if (!token) { return error; }
  if (!token->exists()) { return {}; }
  const auto observed = recovery_->root()->ObserveIntentSnapshot(*token);
  if (observed.error || !observed.durable) { return observed.error ? observed.error : Error(std::errc::io_error); }
  const auto path = recovery_->root()->path()/relative;
  if (std::find(preserved_artifacts_.begin(),preserved_artifacts_.end(),path) == preserved_artifacts_.end()) {
    preserved_artifacts_.push_back(path);
  }
  return {};
}
std::error_code ContentMutationOwner::AbortPreparation(const wire::Preparation& plan,
    std::span<const uint8_t> encoded, const std::shared_ptr<HostStorageRoot>& reserved,
    const std::shared_ptr<HostStorageRoot>& package_reserved, unsigned stop_boundary) {
  std::error_code error;
  if (plan.identity != wire_identity_) { return Error(std::errc::state_not_recoverable); }
  // A canonical promotion always wins, including a rename whose final barrier
  // failed. The preparation-only path cannot roll back a publication duty.
  for (const auto& leaf : {Journal(plan.nonce),StreamJournal(plan.nonce)}) {
    const auto record = records_->CaptureSnapshot(leaf,
        wire::kMaximumRecordBytes,error);
    if (!record) { return error; }
    if (record->exists()) { return Error(std::errc::operation_in_progress); }
  }
  auto target = reserved->CaptureSnapshot(plan.target,wire::kMaximumMetadataBytes,error,true);
  if (!target) { return error; }
  error = CheckPreparationBefore(plan,*target);
  if (error) { return error; }
  const auto package = package_reserved->ObservePreparationArtifact(plan.package,error);
  if (error || package) { return error ? error : Error(std::errc::state_not_recoverable); }
  const auto digest = wire::Digest(encoded,error);
  wire::Preservation directory{
      plan.identity, plan.nonce, false, RetainedInitialStageDirectory(plan.nonce),
      true, "package-" + plan.nonce + ".tmp", digest};
  if (!error) { error = PreserveArtifact(directory,staging_,stop_boundary); }
  wire::Preservation header{plan.identity,plan.nonce,true,0,false,
                            wire::PreparationStage(plan),digest};
  if (!error) { error = PreserveArtifact(header,reserved,stop_boundary); }
  if (!error) { error = ObservePreparationBackup(plan); }
  const auto terminal = error ? std::vector<uint8_t>{} : wire::Done(encoded,error);
  if (!error) { error = AppendRecord(AbortJournal(plan.nonce),terminal); }
  if (!error) {
    reserved->ReleaseContentNamespace(); package_reserved->ReleaseContentNamespace();
    pending_reservations_.erase(plan.target); pending_reservations_.erase(plan.package);
  }
  return error;
}
std::error_code ContentMutationOwner::RecoverPreparations(
    const std::vector<std::filesystem::path>& names,
    const std::set<std::filesystem::path>& present,
    std::map<std::filesystem::path,uint64_t>& known) {
  std::error_code error;
  std::map<std::string,std::pair<wire::Preparation,std::vector<uint8_t>>> plans;
  auto same_source = [&](const wire::Identity& identity) {
    return identity.uuid == wire_identity_.uuid && identity.source == wire_identity_.source &&
        identity.device == wire_identity_.device && identity.content_directory == wire_identity_.content_directory &&
        identity.epoch <= wire_identity_.epoch;
  };
  for (const auto& name : names) {
    const auto text = name.string();
    if (text.find(".partial-") != std::string::npos) {
      preserved_artifacts_.push_back(records_->path()/name); continue;
    }
    if (!text.ends_with(".plan")) { continue; }
    const auto token = records_->CaptureSnapshot(name,4096,error);
    wire::Preparation plan;
    if (!token || !wire::DecodePreparation(token->bytes(),plan,error)) { return error; }
    if (name != PreparationJournal(plan.nonce) || !same_source(plan.identity)) { return Error(std::errc::state_not_recoverable); }
    plans.emplace(plan.nonce,std::make_pair(plan,std::vector<uint8_t>(token->bytes().begin(),token->bytes().end())));
  }
  // Before any preparation-only preservation, verify an orphan semantic
  // Header still matches the exact before snapshot. Completed aborts may be
  // followed by a legitimate later package/update and must not freeze it.
  for (const auto& [nonce,pair] : plans) {
    if (present.contains(Journal(nonce)) || present.contains(StreamJournal(nonce)) ||
        present.contains(AbortJournal(nonce))) { continue; }
    const auto& plan = pair.first;
    auto view = content_;
    if (const auto old = pending_reservations_.find(plan.target);
        old != pending_reservations_.end() && old->second.nonce == nonce) { view = old->second.view; }
    const auto before = view->CaptureSnapshot(plan.target,wire::kMaximumMetadataBytes,error,true);
    if (!before) { return error; }
    error = CheckPreparationBefore(plan,*before);
    if (error) { return error; }
  }
  // Validate canonical promotions BEFORE any opaque orphan preservation.
  for (const auto& name : names) {
    const auto text = name.string();
    if (text.find(".partial-") != std::string::npos ||
        (!text.ends_with(".stream") && !text.ends_with(".intent"))) { continue; }
    const auto token = records_->CaptureSnapshot(name,
        std::max(wire::kMaximumRecordBytes,package_wire::kMaximumRecordBytes),error);
    if (!token) { return error; }
    constexpr std::string_view magic = "XCPKG03\n";
    if (token->bytes().size() >= magic.size() && std::equal(magic.begin(),magic.end(),token->bytes().begin())) { continue; }
    wire::Record record;
    if (!wire::Decode(token->bytes(),record,error)) { return error; }
    const auto found = plans.find(record.nonce);
    if (HasPreparation(record)) {
      if (found == plans.end() || !wire::MatchesPreparation(found->second.first,found->second.second,record,error)) {
        return error ? error : Error(std::errc::state_not_recoverable);
      }
    } else if (found != plans.end()) { return Error(std::errc::state_not_recoverable); }
  }
  // Every preserved destination has one exact durable ticket, even after an
  // abort. Replaying a rename/barrier is independent from publication success.
  for (const auto& name : names) {
    const auto text = name.string();
    if (!text.ends_with(".keep0") && !text.ends_with(".keep1")) { continue; }
    const auto token = records_->CaptureSnapshot(name,4096,error);
    wire::Preservation ticket;
    if (!token || !wire::DecodePreservation(token->bytes(),ticket,error)) { return error; }
    if (name != PreservationJournal(ticket.nonce,ticket.header) || !same_source(ticket.identity)) {
      return Error(std::errc::state_not_recoverable);
    }
    const auto found = plans.find(ticket.nonce);
    if (present.contains(Journal(ticket.nonce)) || present.contains(StreamJournal(ticket.nonce))) {
      return Error(std::errc::state_not_recoverable);
    }
    if (ticket.header || std::any_of(ticket.preparation_digest.begin(),ticket.preparation_digest.end(),[](uint8_t b){return b != 0;})) {
      if (found == plans.end() || ticket.identity != found->second.first.identity ||
          ticket.preparation_digest != wire::Digest(found->second.second,error) ||
          (ticket.header && ticket.source != wire::PreparationStage(found->second.first))) {
        return error ? error : Error(std::errc::state_not_recoverable);
      }
    }
    if (!ticket.header) {
      const auto claimed = RetainedInitialStageDirectory(ticket.nonce);
      if (claimed && claimed != ticket.file) {
        return Error(std::errc::state_not_recoverable);
      }
    }
    auto source = ticket.header ? content_ : staging_;
    // Header namespace permits from an in-process failed operation must be
    // reused, never transiently released to acquire another one.
    if (ticket.header && found != plans.end()) {
      const auto old = pending_reservations_.find(found->second.first.target);
      if (old != pending_reservations_.end() && old->second.nonce == ticket.nonce) { source = old->second.view; }
    }
    error = PreserveArtifact(ticket,source);
    if (error) { return error; }
    known.emplace(wire::PreservationDestination(ticket),ticket.file);
  }
  for (const auto& [nonce,pair] : plans) {
    const auto& plan = pair.first; const auto& encoded = pair.second;
    if (present.contains(AbortJournal(nonce))) {
      if (present.contains(Journal(nonce)) || present.contains(StreamJournal(nonce))) { return Error(std::errc::state_not_recoverable); }
      const auto terminal = records_->CaptureSnapshot(AbortJournal(nonce),256,error);
      if (!terminal || !wire::CheckDone(terminal->bytes(),encoded,error)) { return error; }
      const auto observed = records_->ObserveIntentSnapshot(*terminal);
      if (observed.error || !observed.durable) { return observed.error ? observed.error : Error(std::errc::io_error); }
      error = ObservePreparationBackup(plan);
      if (error) { return error; }
      for (const auto& slot : {plan.target,plan.package}) {
        const auto old = pending_reservations_.find(slot);
        if (old != pending_reservations_.end() && old->second.nonce == nonce) {
          old->second.view->ReleaseContentNamespace(); pending_reservations_.erase(old);
        }
      }
      continue;
    }
    if (present.contains(Journal(nonce)) || present.contains(StreamJournal(nonce))) { continue; }
    if (plan.identity != wire_identity_) { return Error(std::errc::state_not_recoverable); }
    std::shared_ptr<HostStorageRoot> reserved, package_reserved;
    for (const auto& slot : {plan.target,plan.package}) {
      const auto old = pending_reservations_.find(slot);
      auto& view = slot == plan.target ? reserved : package_reserved;
      if (old != pending_reservations_.end() && old->second.nonce == nonce &&
          old->second.view) {
        // The original row also owns private-stage evidence, when present.
        view = old->second.view;
        continue;
      }
      std::optional<FileHandleInfo> expected;
      if (slot == plan.target) {
        const auto before = content_->CaptureSnapshot(plan.target,wire::kMaximumMetadataBytes,error,true);
        if (!before) { return error; }
        error = CheckPreparationBefore(plan,*before);
        if (error) { return error; }
        if (before->exists()) { expected=before->info(); }
      }
      view = content_->ReserveContentNamespace(slot,expected,slot == plan.package,error);
      if (!view) { return error; }
      pending_reservations_[slot] = {nonce,view};
    }
    error = AbortPreparation(plan,encoded,reserved,package_reserved);
    if (error) { return error; }
    // Newly written tickets were not in the original inventory.
    for (const bool header : {false,true}) {
      const auto ticket = records_->CaptureSnapshot(PreservationJournal(nonce,header),4096,error);
      if (!ticket) { return error; }
      if (ticket->exists()) {
        wire::Preservation saved;
        if (!wire::DecodePreservation(ticket->bytes(),saved,error)) { return error; }
        known.emplace(wire::PreservationDestination(saved),saved.file);
      }
    }
  }
  for (const auto& name : names) {
    const auto text = name.string();
    if (text.ends_with(".abort") && !plans.contains(text.substr(8,32))) { return Error(std::errc::bad_message); }
  }
  return {};
}
struct ContentMutationOwner::ProfileThumbnailParticipant::Data {
  std::shared_ptr<ContentMutationOwner> owner;
  std::weak_ptr<SnapshotPublicationSet> members;
  std::shared_ptr<HostStorageRoot> reservation;
  std::shared_ptr<const HostStorageSnapshotToken> expected;
  bool active = false;
  ~Data() {
    if (reservation) {
      reservation->Retire();
      reservation->ReleaseRetiredSnapshotReservation();
    }
    if (active) { owner->active_.fetch_sub(1, std::memory_order_acq_rel); }
  }
};
ContentMutationOwner::ProfileThumbnailParticipant::ProfileThumbnailParticipant(
    std::shared_ptr<Data> data) : data_(std::move(data)) {}
ContentMutationOwner::ProfileThumbnailParticipant::~ProfileThumbnailParticipant() = default;
const std::shared_ptr<const HostStorageSnapshotToken>&
ContentMutationOwner::ProfileThumbnailParticipant::expected() const { return data_->expected; }
std::error_code ContentMutationOwner::ProfileThumbnailParticipant::CheckCurrent(
    const SnapshotPublicationSet& members) const {
  const auto held = data_->members.lock();
  if (!data_->active || !held || held.get() != &members || !data_->reservation ||
      data_->reservation->retiring()) { return Error(std::errc::operation_canceled); }
  return data_->owner->CheckCurrent();
}
std::shared_ptr<ContentMutationOwner::ProfileThumbnailParticipant>
ContentMutationOwner::PrepareProfileThumbnail(const std::filesystem::path& package,
    const std::shared_ptr<SnapshotPublicationSet>& members, std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !members) {
    error = Error(std::errc::operation_not_permitted); return {};
  }
  // This join is only for the actual canonical local profile package, never
  // arbitrary content metadata. The store separately authenticates its XUID,
  // managed source binding and complete intended record before journal IO.
  std::vector<std::string> parts;
  for (const auto& part : package) { parts.push_back(part.generic_string()); }
  const auto fold = [](std::string value) {
    for (auto& c : value) { if (c >= 'a' && c <= 'z') { c -= 'a' - 'A'; } }
    return value;
  };
  const auto xuid_leaf = [](std::string_view value) {
    return value.size() == 16 && value != "0000000000000000" &&
        std::all_of(value.begin(), value.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
  };
  if (!wire::ValidPackage(package) || parts.size() != 4 || !xuid_leaf(parts[0]) ||
      fold(parts[0]) != fold(parts[3]) || fold(parts[1]) != "FFFE07D1" ||
      parts[2] != "00010000") {
    error = Error(std::errc::invalid_argument); return {};
  }
  std::unique_lock operation(operation_mutex_, std::try_to_lock);
  if (!operation.owns_lock()) { error = Error(std::errc::device_or_resource_busy); return {}; }
  error = CheckCurrent();
  if (!error && (!ready() || active_.load(std::memory_order_acquire))) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (error) { return {}; }
  try {
    auto data = std::make_shared<ProfileThumbnailParticipant::Data>();
    data->owner = shared_from_this(); data->members = members;
    active_.fetch_add(1, std::memory_order_acq_rel); data->active = true;
    const auto exact = CaptureMetadata(Kind::kThumbnail, package,
                                        package / "__thumbnail.png", error);
    if (!exact) { return {}; }
    auto native_profile = content_->Subroot(package, false, error);
    if (!native_profile) { return {}; }
    auto before = native_profile->CaptureSnapshot("__thumbnail.png",
        wire::kMaximumMetadataBytes, error, true);
    if (!before) { return {}; }
    if (before->exists() != exact->exists() || before->bytes().size() != exact->bytes().size() ||
        !std::equal(before->bytes().begin(), before->bytes().end(), exact->bytes().begin()) ||
        (before->exists() && (before->info().filesystem_id != exact->info().filesystem_id ||
          before->info().file_id != exact->info().file_id || before->info().size != exact->info().size))) {
      error = Error(std::errc::state_not_recoverable); return {};
    }
    data->reservation = native_profile->ReserveSnapshotFile(before, error);
    if (!data->reservation) { return {}; }
    if (!data->reservation->IsSnapshotReservationOf(*native_profile)) {
      error = Error(std::errc::state_not_recoverable); return {};
    }
    auto actual = data->reservation->CaptureSnapshot("__thumbnail.png",
        wire::kMaximumMetadataBytes, error, true);
    if (!actual) { return {}; }
    // Allocate the public holder BEFORE attaching. A later allocation failure
    // must not strand an attached active admission with no returned holder.
    auto participant = std::shared_ptr<ProfileThumbnailParticipant>(new ProfileThumbnailParticipant(data));
    // Attach validates actual source ancestry + native directory identity,
    // retains this typed admission, and issues an original-view observation.
    data->expected = members->AttachThumbnail(content_, data->reservation,
                                                actual, data, error);
    if (!data->expected) { return {}; }
    return participant;
  } catch (const std::bad_alloc&) {
    error = Error(std::errc::not_enough_memory); return {};
  }
}
bool ContentMutationOwner::InstallNativeHeaderFormat(
    std::shared_ptr<const NativeHeaderFormat> format, std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !format) {
    error = Error(std::errc::operation_not_permitted); return false;
  }
  std::unique_lock lock(operation_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    error = Error(std::errc::device_or_resource_busy); return false;
  }
  error = CheckCurrent(); if (error) { return false; }
  if (!ready()) { error = Error(std::errc::operation_canceled); return false; }
  // A completed initial transaction can retain its fences while its raw
  // consumer confirms this same format. Never install a new format then.
  if (native_header_format_) {
    if (!native_header_format_->SameBinding(*format)) {
      error = Error(std::errc::permission_denied); return false;
    }
    return true;
  }
  if (active_.load(std::memory_order_acquire)) {
    error = Error(std::errc::device_or_resource_busy); return false;
  }
  native_header_format_ = std::move(format); return true;
}
// The external header stays in its ACTUAL Headers directory. It is never
// projected into a profile-flat token, admitted with ../, or committed by File
// Write/Flush/Destroy. The PIS is the sole later journal/publication caller.
struct ContentMutationOwner::ProfileHeaderPublication::Data {
  std::shared_ptr<ContentMutationOwner> owner;
  std::weak_ptr<SnapshotPublicationSet> members;
  std::filesystem::path package, target, artifact;
  std::shared_ptr<HostStorageRoot> parent, reservation;
  std::shared_ptr<const HostStorageSnapshotToken> before;
  std::shared_ptr<const NativeHeaderFormat> format;
  mutable std::mutex mutex;
  std::unique_ptr<HostStorageSnapshotStage> stage;
  std::unique_ptr<PreparedSnapshotPublication> prepared;
  std::shared_ptr<const std::vector<uint8_t>> sealed;
  // Independent payload owners only. The full map proof retains this Header
  // through its source owner, so storing that proof here would form a cycle.
  std::shared_ptr<const std::vector<CanonicalProfileMapChange::Member>>
      sealed_members;
  std::shared_ptr<HostStorageContentSnapshot> sealed_cache_before;
  std::optional<RetainedFileMetadata> sealed_metadata;
  std::error_code initialization_error, seal_error;
  std::atomic<bool> mutation_open{true};
  bool sealed_canonical_map = false;
  // Immutable parent-lifetime binding. Each E60 seal closes mutation_open for
  // that epoch only; genuine original parent close withdraws all epochs.
  std::shared_ptr<const std::atomic<bool>> original_mutation_open;
  std::atomic<bool> active{false};
  bool created = false,reservation_owned=true;
  // Retained when unlink succeeded but directory synchronization needs a
  // retry. The identified stage is never reopened as a writer.
  uint64_t discarded_stage_file = 0;
  ~Data() {
    // Stage destruction never removes its real/uncertain artifact. The outer
    // owner must retain this duty through native File/IO and journal rundown.
    prepared.reset(); stage.reset();
    if (reservation && reservation_owned) {
      reservation->Retire(); reservation->ReleaseRetiredSnapshotReservation();
    }
    if (active) { owner->active_.fetch_sub(1, std::memory_order_acq_rel); }
  }
  std::error_code Available() const {
    if (global_critical_region::is_held_by_current_thread()) {
      return Error(std::errc::operation_would_block);
    }
    if (initialization_error) { return initialization_error; }
    const auto held = members.lock();
    if (!active || !owner || !reservation || reservation->retiring() ||
        !held || !held->base() || held->base()->retiring()) {
      return Error(std::errc::operation_canceled);
    }
    const auto error = owner->CheckCurrent();
    // Validate includes the real WithDependency chain; retiring() is cached
    // parent/own metadata only. This also governs sealed cached stage reads.
    return error ? error : reservation->Validate();
  }
};
ContentMutationOwner::ProfileHeaderPublication::ProfileHeaderPublication(
    std::shared_ptr<Data> data) : data_(std::move(data)) {}
ContentMutationOwner::ProfileHeaderPublication::~ProfileHeaderPublication() = default;
const std::filesystem::path& ContentMutationOwner::ProfileHeaderPublication::package() const { return data_->package; }
const std::filesystem::path& ContentMutationOwner::ProfileHeaderPublication::target() const { return data_->target; }
const std::filesystem::path& ContentMutationOwner::ProfileHeaderPublication::stage_artifact() const { return data_->artifact; }
const std::shared_ptr<const HostStorageSnapshotToken>&
ContentMutationOwner::ProfileHeaderPublication::expected() const { return data_->before; }
void ContentMutationOwner::ProfileHeaderPublication::CloseMutation() noexcept {
  data_->mutation_open.store(false, std::memory_order_release);
}

std::error_code ContentMutationOwner::ProfileHeaderPublication::DiscardUnissuedBeforeImage() {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_would_block);
  }
  std::lock_guard lock(data_->mutex);
  if (!data_->original_mutation_open ||
      data_->original_mutation_open->load(std::memory_order_acquire) ||
      data_->prepared || data_->sealed || data_->seal_error) {
    return Error(std::errc::operation_not_permitted);
  }
  if (auto error = data_->Available()) {
    return error;
  }
  if (!data_->discarded_stage_file) {
    if (!data_->created || !data_->stage) {
      return Error(std::errc::state_not_recoverable);
    }
    std::error_code error;
    const auto info = data_->stage->QueryInfo(error);
    if (!info) {
      return error ? error : Error(std::errc::io_error);
    }
    if (!info->file_id || data_->artifact != data_->stage->relative()) {
      return Error(std::errc::state_not_recoverable);
    }
    data_->discarded_stage_file = info->file_id;
    data_->mutation_open.store(false, std::memory_order_release);
    data_->stage.reset();
  }
  return data_->reservation->DiscardStreamHeaderStage(
      data_->artifact, data_->discarded_stage_file, data_->before->bytes());
}

FileIoResult ContentMutationOwner::ProfileHeaderPublication::Read(
    size_t offset, std::span<uint8_t> bytes) {
  // Check BEFORE locking: no storage mutex wait is permitted under GCRC.
  if (global_critical_region::is_held_by_current_thread()) {
    return {Error(std::errc::operation_would_block), 0};
  }
  std::lock_guard lock(data_->mutex);
  if (auto error = data_->Available()) { return {error, 0}; }
  if (data_->sealed) {
    if (offset >= data_->sealed->size()) { return {}; }
    const auto count = std::min(bytes.size(), data_->sealed->size() - offset);
    std::copy_n(data_->sealed->data() + offset, count, bytes.data());
    return {{}, count};
  }
  if (!data_->stage) { return {Error(std::errc::operation_canceled), 0}; }
  return data_->stage->ReadResult(offset, bytes);
}
FileIoResult ContentMutationOwner::ProfileHeaderPublication::Write(
    size_t offset, std::span<const uint8_t> bytes) {
  if (global_critical_region::is_held_by_current_thread()) {
    return {Error(std::errc::operation_would_block), 0};
  }
  std::lock_guard lock(data_->mutex);
  if (auto error = data_->Available()) { return {error, 0}; }
  if (!data_->mutation_open.load(std::memory_order_acquire) ||
      (data_->original_mutation_open && !data_->original_mutation_open->load(std::memory_order_acquire)) ||
      !data_->stage) {
    return {Error(std::errc::device_or_resource_busy), 0};
  }
  // The raw package's owned extent is independent of Header size. This
  // participant supports in-place native metadata writes only; geometry and
  // unowned/payload ranges cannot be invented by length extension.
  const auto size = data_->before->bytes().size();
  if (offset > size || bytes.size() > size - offset) {
    return {Error(std::errc::operation_not_supported), 0};
  }
  return data_->stage->WriteAllResult(offset, bytes);
}
std::error_code ContentMutationOwner::ProfileHeaderPublication::Resize(size_t size) {
  if (global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_would_block); }
  std::lock_guard lock(data_->mutex);
  if (auto error = data_->Available()) { return error; }
  if (!data_->mutation_open.load(std::memory_order_acquire) ||
      (data_->original_mutation_open && !data_->original_mutation_open->load(std::memory_order_acquire)) ||
      !data_->stage) {
    return Error(std::errc::device_or_resource_busy);
  }
  return size == data_->before->bytes().size() ? std::error_code{}
      : Error(std::errc::operation_not_supported);
}
std::error_code ContentMutationOwner::ProfileHeaderPublication::Flush() {
  if (global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_would_block); }
  std::lock_guard lock(data_->mutex);
  if (auto error = data_->Available()) { return error; }
  if (data_->seal_error) { return data_->seal_error; }
  // Sealed data was already fsynced. Neither branch publishes public bytes.
  return data_->sealed ? std::error_code{} : data_->stage
      ? data_->stage->FlushResult() : Error(std::errc::operation_canceled);
}
std::optional<RetainedFileMetadata> ContentMutationOwner::ProfileHeaderPublication::Query(
    std::error_code& error) {
  if (global_critical_region::is_held_by_current_thread()) { error = Error(std::errc::operation_would_block); return {}; }
  std::lock_guard lock(data_->mutex);
  error = data_->Available(); if (error) { return {}; }
  if (data_->sealed_metadata) { return data_->sealed_metadata; }
  if (!data_->stage) { error = Error(std::errc::operation_canceled); return {}; }
  return data_->stage->QueryMetadata(error);
}
std::unique_ptr<HostStorageContentLayout>
ContentMutationOwner::ProfileHeaderPublication::CaptureMemberLayout(std::error_code& error) const {
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_would_block); return {};
  }
  error = data_->Available(); if (error) { return {}; }
  const auto members = data_->members.lock();
  if (!members) { error = Error(std::errc::operation_canceled); return {}; }
  return members->CaptureContentLayoutForCM(*data_->owner->content_, data_->package, error);
}
std::unique_ptr<HostStorageContentSnapshot>
ContentMutationOwner::ProfileHeaderPublication::CaptureMemberSnapshot(
    std::error_code &error) const {
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_would_block);
    return {};
  }
  error = data_->Available();
  if (error) {
    return {};
  }
  const auto members = data_->members.lock();
  if (!members) {
    error = Error(std::errc::operation_canceled);
    return {};
  }
  return members->CaptureContentSnapshotForCM(*data_->owner->content_,
                                              data_->package, error);
}
std::shared_ptr<const std::vector<uint8_t>>
ContentMutationOwner::ProfileHeaderPublication::Seal(std::error_code& error) {
  if (global_critical_region::is_held_by_current_thread()) { error = Error(std::errc::operation_would_block); return {}; }
  // Closing future admission precedes waiting for the real current byte IO.
  CloseMutation();
  std::lock_guard lock(data_->mutex);
  error = data_->Available(); if (error) { return {}; }
  if (data_->sealed) { return data_->sealed; }
  if (data_->seal_error) { error = data_->seal_error; return {}; }
  try {
    const auto before = data_->stage ? data_->stage->QueryInfo(error) : std::nullopt;
    if (!before || !before->regular || before->links != 1 ||
        before->size != data_->before->bytes().size()) {
      if (!error) { error = Error(std::errc::state_not_recoverable); }
    }
    std::shared_ptr<std::vector<uint8_t>> bytes;
    if (!error) {
      bytes = std::make_shared<std::vector<uint8_t>>(size_t(before->size));
      for (size_t done = 0; done < bytes->size();) {
        const auto part = std::span(*bytes).subspan(done,
            std::min(size_t(1 << 20), bytes->size() - done));
        const auto actual = data_->stage->ReadResult(done, part);
        if (actual.bytes > part.size()) { error = Error(std::errc::io_error); break; }
        done += actual.bytes;
        if (actual.error || !actual.bytes) { error = actual.error ? actual.error : Error(std::errc::io_error); break; }
      }
    }
    if (!error) {
      error = data_->format ? data_->format->ValidateNativeChange(
          data_->package, data_->before->bytes(), *bytes)
          : Error(std::errc::operation_not_supported);
    }
    if (!error) { error = data_->stage->FlushResult(); }
    if (!error) { error = data_->reservation->FlushDirectory(); }
    const auto after = error ? std::nullopt : data_->stage->QueryInfo(error);
    if (!error && (!after || after->filesystem_id != before->filesystem_id ||
        after->file_id != before->file_id || after->size != before->size ||
        !after->regular || after->links != 1)) { error = Error(std::errc::state_not_recoverable); }
    const auto metadata = error ? std::nullopt : data_->stage->QueryMetadata(error);
    if (!error && !metadata) { error = Error(std::errc::io_error); }
    if (!error) { data_->sealed_metadata = metadata; data_->sealed = std::move(bytes); }
  } catch (const std::bad_alloc&) { error = Error(std::errc::not_enough_memory); }
    catch (...) { error = Error(std::errc::io_error); }
  data_->seal_error = error;
  return error ? nullptr : data_->sealed;
}
std::shared_ptr<const std::vector<uint8_t>>
ContentMutationOwner::ProfileHeaderPublication::SealCanonicalMap(
    std::shared_ptr<const CanonicalProfileMapChange> map,std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=Error(std::errc::operation_would_block);return {};
  }
  if(!map || !map->source_ || !map->before_ || !map->intended_ || !map->members_ ||
      map->before_!=data_->before || map->actual_native_.size()!=0xA000 ||
      map->intended_->size()<map->actual_native_.size() ||
      map->intended_->size()>wire::kMaximumMetadataBytes ||
      !std::equal(map->actual_native_.begin(),map->actual_native_.end(),map->intended_->begin())) {
    error=Error(std::errc::permission_denied);return {};
  }
  CloseMutation();
  std::lock_guard lock(data_->mutex);
  error=data_->Available();if(error)return {};
  if(data_->sealed) {
    if(*data_->sealed==*map->intended_)return data_->sealed;
    error=Error(std::errc::operation_canceled);return {};
  }
  if(data_->seal_error){error=data_->seal_error;return {};}
  try {
    const auto before=data_->stage?data_->stage->QueryInfo(error):std::nullopt;
    if(!before || !before->regular || before->links!=1 ||
        before->size!=data_->before->bytes().size() || before->size<0xA000) {
      if(!error)error=Error(std::errc::state_not_recoverable);
    }
    std::vector<uint8_t> actual;
    if(!error) {
      actual.resize(size_t(before->size));
      for(size_t off=0;off<actual.size();) {
        const auto part=std::span(actual).subspan(off,std::min(size_t(1<<20),actual.size()-off));
        const auto io=data_->stage->ReadResult(off,part);
        if(io.error || io.bytes!=part.size()) {
          error=io.error?io.error:Error(std::errc::io_error);break;
        }
        off+=io.bytes;
      }
    }
    if(!error && (!std::equal(map->actual_native_.begin(),map->actual_native_.end(),actual.begin()) ||
        !std::equal(actual.begin()+0xA000,actual.end(),data_->before->bytes().begin()+0xA000))) {
      // Every native prefix byte is the REAL signed/count-checked output; guest
      // writes into the compact translation tail never become map authority.
      error=Error(std::errc::bad_message);
    }
    if (!error) {
      // The live stage already contains the actual native writer's prefix.
      const auto offset = actual == *map->intended_ ? std::nullopt
                                                   : std::optional<size_t>(0xA000);
      error = FinishSealingMap(*before, map->intended_, offset);
      if (!error) {
        data_->sealed_members = map->members_;
        if (std::ranges::any_of(*map->members_, [](const auto& edit) {
              return edit.directory || edit.relative.has_parent_path();
            })) {
          data_->sealed_cache_before = map->snapshot_;
        }
      }
    }
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);}
    catch(...) {error=Error(std::errc::io_error);}
  data_->seal_error=error;
  return error?nullptr:data_->sealed;
}
bool ContentMutationOwner::ProfileHeaderPublication::HasSealedCanonicalMap() const {
  std::lock_guard lock(data_->mutex);
  return data_->sealed_canonical_map;
}

std::error_code ContentMutationOwner::ProfileHeaderPublication::
    CheckSealedCanonicalMembers(
        std::span<const CanonicalMemberMutation> proposed) const {
  std::lock_guard lock(data_->mutex);
  const auto& members = data_->sealed_members;
  if (!members || proposed.size() != members->size()) {
    return Error(std::errc::state_not_recoverable);
  }
  for (const auto& member : *members) {
    const auto edit = std::ranges::find(proposed, member.relative,
                                        &CanonicalMemberMutation::relative);
    if (edit == proposed.end() || edit->existed != member.existed ||
        edit->directory != member.directory ||
        edit->output.has_value() != bool(member.output) ||
        (edit->output && !std::ranges::equal(*edit->output, *member.output))) {
      return Error(std::errc::state_not_recoverable);
    }
  }
  return {};
}

std::shared_ptr<HostStorageContentSnapshot>
ContentMutationOwner::ProfileHeaderPublication::GetSealedAvatarCacheEdits(
    std::vector<CanonicalMemberMutation>& edits) const {
  std::lock_guard lock(data_->mutex);
  if (!data_->sealed_cache_before) return {};
  for (const auto& edit : *data_->sealed_members) {
    if (!edit.directory && !edit.relative.has_parent_path()) continue;
    auto& result = edits.emplace_back(
        CanonicalMemberMutation{edit.relative, edit.existed, {}, edit.directory});
    if (edit.output) result.output = *edit.output;
  }
  return data_->sealed_cache_before;
}

std::error_code ContentMutationOwner::ProfileHeaderPublication::SealRecoveredCanonicalMap(
    std::span<const uint8_t> before, std::span<const uint8_t> intended,
    ContentPackageStreamSource& successor) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_would_block);
  }
  CloseMutation();
  std::lock_guard lock(data_->mutex);
  if (auto error = data_->Available()) return error;
  if (data_->sealed || data_->seal_error || !data_->stage || !data_->format) {
    return Error(std::errc::operation_not_permitted);
  }
  const bool already_published = Equal(data_->before->bytes(), intended);
  if (!already_published && !Equal(data_->before->bytes(), before)) {
    return Error(std::errc::state_not_recoverable);
  }
  try {
    if (auto error = data_->format->ValidateCanonicalReplay(*data_->owner->identity_,
                                                           data_->package, before, intended,
                                                           successor)) {
      return error;
    }
    std::error_code error;
    const auto stage = data_->stage->QueryInfo(error);
    if (!stage || !stage->regular || stage->links != 1 ||
        stage->size != data_->before->bytes().size()) {
      return error ? error : Error(std::errc::state_not_recoverable);
    }
    auto bytes = std::make_shared<const std::vector<uint8_t>>(intended.begin(), intended.end());
    return FinishSealingMap(*stage, std::move(bytes),
                           already_published ? std::nullopt : std::optional<size_t>(0));
  } catch (const std::bad_alloc&) {
    return Error(std::errc::not_enough_memory);
  }
}

std::error_code ContentMutationOwner::ProfileHeaderPublication::FinishSealingMap(
    const FileHandleInfo& before, std::shared_ptr<const std::vector<uint8_t>> bytes,
    std::optional<size_t> write_offset) {
  std::error_code error;
  if (write_offset) {
    if (before.size != bytes->size()) error = data_->stage->ResizeResult(bytes->size());
    if (!error) {
      const auto part = std::span(*bytes).subspan(*write_offset);
      const auto io = data_->stage->WriteAllResult(*write_offset, part);
      if (io.error || io.bytes != part.size()) error = io.error ? io.error : Error(std::errc::io_error);
    }
  }
  if (!error) error = data_->stage->FlushResult();
  if (!error) error = data_->reservation->FlushDirectory();
  const auto after = error ? std::nullopt : data_->stage->QueryInfo(error);
  if (!error && (!after || after->filesystem_id != before.filesystem_id ||
      after->file_id != before.file_id || after->size != bytes->size() ||
      !after->regular || after->links != 1)) {
    error = Error(std::errc::state_not_recoverable);
  }
  const auto metadata = error ? std::nullopt : data_->stage->QueryMetadata(error);
  if (!error && !metadata) error = Error(std::errc::io_error);
  if (!error) {
    data_->sealed_metadata = metadata;
    data_->sealed = std::move(bytes);
    data_->sealed_canonical_map = true;
  }
  data_->seal_error = error;
  return error;
}
std::error_code ContentMutationOwner::ProfileHeaderPublication::CheckCurrent(
    const SnapshotPublicationSet& members) const {
  if (global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_would_block); }
  const auto actual = data_->members.lock();
  if (!actual || actual.get() != &members) { return Error(std::errc::permission_denied); }
  return data_->Available();
}
std::error_code ContentMutationOwner::ProfileHeaderPublication::CheckWithSnapshotGuard(
    const SnapshotPublicationSet& members, const HostStorageSnapshotBatch& batch,
    const std::shared_ptr<const HostStorageSnapshotToken>& token) const {
  // The caller ALREADY owns the filesystem guard. Do not call the ordinary
  // CheckCurrent/CheckTarget path here: those would acquire it recursively.
  if (global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_would_block); }
  const auto held = data_->members.lock();
  if (!held || held.get() != &members || !data_->active || !data_->owner ||
      !data_->owner->ready() || !data_->reservation || data_->reservation->retiring() ||
      members.base()->retiring() || !data_->owner->source_lease_ || !data_->owner->content_->IntentLeaseMatches(*data_->owner->source_lease_)) {
    return Error(std::errc::operation_canceled);
  }
  // Never wait for an IO/session lock while retaining the profile batch.
  std::unique_lock lock(data_->mutex, std::try_to_lock);
  if (!lock.owns_lock()) { return Error(std::errc::device_or_resource_busy); }
  if (data_->initialization_error) { return data_->initialization_error; }
  // Only our actual before/published token may be joined; external record
  // text and a token from another root/operation never supply this authority.
  const bool before = token && token == data_->before;
  const bool published = token && data_->prepared &&
      token == data_->prepared->receipt().current;
  if (!before && !published) { return Error(std::errc::permission_denied); }
  return data_->reservation->ValidateExternalContentHeaderWithSnapshotGuard(
      batch, *data_->owner->content_, data_->package, data_->target, *token);
}
const PreparedSnapshotPublication*
ContentMutationOwner::ProfileHeaderPublication::PrepareCanonical(
    const SnapshotPublicationSet& members, std::error_code& error) {
  error = CheckCurrent(members); if (error) { return nullptr; }
  std::lock_guard lock(data_->mutex);
  if (!data_->sealed) { error = Error(std::errc::operation_in_progress); return nullptr; }
  if (!data_->prepared) {
    data_->prepared = SnapshotPublisher::PrepareInternal(*data_->owner->recovery_,
        data_->before, *data_->sealed, nullptr, {}, {},
        PrivateSnapshotPurpose::kOrdinary, std::move(data_->stage));
  }
  error = data_->prepared->receipt().error;
  return data_->prepared.get();
}
SnapshotPublicationReceipt
ContentMutationOwner::ProfileHeaderPublication::CommitCanonical(
    const SnapshotPublicationSet& members) {
  if (const auto error = CheckCurrent(members)) { SnapshotPublicationReceipt r; r.error = error; return r; }
  std::lock_guard lock(data_->mutex);
  if (!data_->prepared) { SnapshotPublicationReceipt r; r.error = Error(std::errc::operation_in_progress); return r; }
  auto receipt = SnapshotPublisher::Commit(*data_->prepared);
  if (receipt.published) {
    // The canonical namespace reservation stays owned through the SAME outer
    // journal/Done/cache cut. The renamed stage's exclusive File lease must
    // end now, or durability/final validation would conflict with our own
    // child lease. Publication is real even when its barrier is uncertain.
    data_->prepared->stage_.reset();
  }
  return receipt;
}
std::shared_ptr<const HostStorageSnapshotToken>
ContentMutationOwner::ProfileHeaderPublication::RetainedPublishedCacheToken(std::error_code& error) const {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=Error(std::errc::operation_would_block);return {};
  }
  std::unique_lock held(data_->mutex,std::try_to_lock);
  if(!held.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
  if(data_->initialization_error || data_->seal_error || !data_->sealed) {
    error=data_->initialization_error?data_->initialization_error:data_->seal_error?
        data_->seal_error:Error(std::errc::operation_in_progress);return {};
  }
  if(data_->prepared) {
    const auto& receipt=data_->prepared->receipt();
    if(!receipt.published || !receipt.current) {
      error=receipt.error?receipt.error:Error(std::errc::operation_in_progress);return {};
    }
    // A later genuine PIS retry can establish durability after this first CAS
    // receipt reported a failed barrier. Keep the actual token without turning
    // this scalar accessor into a durability/Done/cache-ready certificate.
    return receipt.current;
  }
  // The exact Observe branch performed no Header CAS. Its SAME retained
  // before token may serve only when the actual seal is byte-for-byte equal;
  // a changed uncommitted stage is never projected as a canonical cache token.
  if(data_->before && data_->sealed->size()==data_->before->bytes().size() &&
      std::equal(data_->sealed->begin(),data_->sealed->end(),data_->before->bytes().begin()))return data_->before;
  error=Error(std::errc::operation_in_progress);return {};
}
std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication>
ContentMutationOwner::ProfileHeaderPublication::PrepareSuccessorArtifacts(
    std::shared_ptr<const HostStorageSnapshotToken> current,std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=Error(std::errc::operation_would_block);return {};
  }
  std::unique_lock lock(data_->mutex,std::try_to_lock);
  if(!lock.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
  error=data_->Available();if(error)return {};
  const auto actual=data_->prepared?data_->prepared->receipt().current:data_->before;
  if(!data_->sealed || data_->seal_error || !current || current!=actual ||
      !current->exists() || current->root()!=data_->before->root() ||
      current->relative()!=data_->before->relative() ||
      current->bytes().size()!=data_->sealed->size() ||
      !std::equal(current->bytes().begin(),current->bytes().end(),data_->sealed->begin()) ||
      (data_->prepared && !data_->prepared->receipt().published)) {
    error=Error(std::errc::operation_in_progress);return {};
  }
  std::shared_ptr<ProfileHeaderPublication> issued;
  try {
    auto next=std::make_shared<Data>();
    next->owner=data_->owner;next->package=data_->package;next->target=data_->target;
    next->parent=data_->parent;next->reservation=data_->reservation;
    next->reservation_owned=false; // Not transferred until whole no-fail Apply.
    next->before=std::move(current);next->format=data_->format;
    next->original_mutation_open=data_->original_mutation_open;
    issued=std::shared_ptr<ProfileHeaderPublication>(new ProfileHeaderPublication(next));
    for(unsigned n=0;n<8;++n) {
      next->artifact=".xenia-stage-"+Nonce()+".tmp";
      next->stage=next->reservation->CreateSnapshotStage(next->artifact,next->created,error);
      if(next->stage || next->created || error!=std::errc::file_exists)break;
    }
    if(!next->stage && !error)error=Error(std::errc::io_error);
    if(!error) {
      const auto io=next->stage->WriteAllResult(0,next->before->bytes());
      if(io.error || io.bytes!=next->before->bytes().size())error=io.error?io.error:Error(std::errc::io_error);
    }
    next->initialization_error=error;
    return issued;
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);}
    catch(...) {error=Error(std::errc::io_error);}
  if(issued)issued->data_->initialization_error=error;
  return issued;
}
struct ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation::State {
  std::shared_ptr<Data> old,next;
  // Locks leave before actual stages/tokens/reservation owners.
  std::unique_lock<std::mutex> old_lock,next_lock;
  bool applied=false,released=false;
};
ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation::PreparedContinuation(
    std::unique_ptr<State> state):state_(std::move(state)) {}
ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation::~PreparedContinuation() {
  ReleaseLocksAfterApply();
}
void ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation::Apply() noexcept {
  if(state_->applied || state_->released)return;
  assert_true(state_->old_lock.owns_lock() && state_->next_lock.owns_lock() &&
      state_->old->active && state_->old->reservation_owned &&
      !state_->next->active && !state_->next->reservation_owned);
  // Transfer ONE counted/reserved participant, not a fresh CM writer. Old
  // tokens keep bytes but its closed session cannot validate or mutate next.
  state_->old->mutation_open.store(false,std::memory_order_release);
  state_->old->active=false;state_->old->reservation_owned=false;
  state_->next->active=true;state_->next->reservation_owned=true;
  state_->applied=true;
}
void ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation::ReleaseLocksAfterApply() noexcept {
  if(state_->released)return;
  if(state_->next_lock.owns_lock())state_->next_lock.unlock();
  if(state_->old_lock.owns_lock())state_->old_lock.unlock();
  state_->released=true;
}
std::unique_ptr<ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation>
ContentMutationOwner::ProfileHeaderPublication::PrepareContinuation(
    const SnapshotPublicationSet& old_members,std::shared_ptr<SnapshotPublicationSet> next_members,
    const HostStorageSnapshotBatch& batch,std::shared_ptr<ProfileHeaderPublication> next,
    std::error_code& error) {
  error.clear();
  if(!next || next.get()==this || !next_members || next_members.get()==&old_members ||
      next_members->base()!=old_members.base()) {
    error=Error(std::errc::invalid_argument);return {};
  }
  // This joins the actual current external Header under the same complete
  // member guard, before any model/namespace readiness becomes visible.
  error=CheckWithSnapshotGuard(old_members,batch,next->data_->before);
  if(error)return {};
  try {
    auto state=std::make_unique<PreparedContinuation::State>();
    state->old=data_;state->next=next->data_;
    state->old_lock=std::unique_lock(data_->mutex,std::try_to_lock);
    if(!state->old_lock.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
    state->next_lock=std::unique_lock(next->data_->mutex,std::try_to_lock);
    if(!state->next_lock.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
    const auto& n=*state->next;
    if(!data_->active || !data_->reservation_owned || data_->initialization_error || data_->seal_error ||
        !data_->sealed || n.active || n.reservation_owned || n.initialization_error ||
        !n.stage || n.prepared || n.sealed || n.owner!=data_->owner ||
        n.reservation!=data_->reservation || n.parent!=data_->parent ||
        n.target!=data_->target || n.package!=data_->package || n.format!=data_->format ||
        n.original_mutation_open!=data_->original_mutation_open ||
        n.before->bytes().size()!=data_->sealed->size() ||
        !std::equal(n.before->bytes().begin(),n.before->bytes().end(),data_->sealed->begin())) {
      error=Error(std::errc::operation_canceled);return {};
    }
    next->data_->members=std::move(next_members);
    return std::unique_ptr<PreparedContinuation>(new PreparedContinuation(std::move(state)));
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);return {};}
}
std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication>
ContentMutationOwner::PrepareProfileHeader(const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> actual_header,
    const std::shared_ptr<SnapshotPublicationSet>& members, std::error_code& error,
    std::shared_ptr<const std::atomic<bool>> original_mutation_open) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !members ||
      !members->base() || members->base()->read_only() || !actual_header ||
      actual_header->root() != content_ || !actual_header->ascii_folded_leaf()) {
    error = Error(std::errc::operation_not_permitted); return {};
  }
  std::vector<std::string> parts;
  for (const auto& p : package) { parts.push_back(p.generic_string()); }
  const auto fold = [](std::string value) {
    for (auto& c : value) { if (c >= 'a' && c <= 'z') { c -= 'a' - 'A'; } }
    return value;
  };
  if (!wire::ValidPackage(package) || parts.size() != 4 ||
      parts[0] == "0000000000000000" || fold(parts[0]) != fold(parts[3]) ||
      fold(parts[1]) != "FFFE07D1" || parts[2] != "00010000" ||
      !content_ || !content_->directory_identity() ||
      !members->base()->directory_identity() ||
      !content_->directory_identity()->SameEntry(package,
          *members->base()->directory_identity(), {})) {
    error = Error(std::errc::permission_denied); return {};
  }
  std::unique_lock operation(operation_mutex_, std::try_to_lock);
  if (!operation.owns_lock()) { error = Error(std::errc::device_or_resource_busy); return {}; }
  error = CheckCurrent();
  if (!error && (!ready() || active_.load(std::memory_order_acquire))) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (!error && !native_header_format_) { error = Error(std::errc::operation_not_supported); }
  if (!error) { error = native_header_format_->ValidateCurrent(package, actual_header->bytes()); }
  if (error) { return {}; }
  std::shared_ptr<ProfileHeaderPublication> result;
  try {
    auto data = std::make_shared<ProfileHeaderPublication::Data>();
    data->owner = shared_from_this(); data->members = members; data->package = package;
    data->format = native_header_format_;
    data->original_mutation_open=std::move(original_mutation_open);
    wire::Record slot; slot.kind = Kind::kHeader; slot.package = package;
    // Preserve the real spelling selected by the SAME source resolver. The
    // closed grammar must still derive Headers/Type/Package.header from this
    // canonical package; an arbitrary external token/path cannot join.
    slot.target = actual_header->relative(); data->target = wire::Target(slot);
    if (data->target.empty()) { error = Error(std::errc::invalid_argument); return {}; }
    active_.fetch_add(1, std::memory_order_acq_rel); data->active = true;
    const auto exact = CaptureMetadata(Kind::kHeader, package, data->target, error);
    if (!exact) { return {}; }
    if (exact->exists() != actual_header->exists() || !Equal(exact->bytes(), actual_header->bytes()) ||
        (exact->exists() && (exact->info().filesystem_id != actual_header->info().filesystem_id ||
          exact->info().file_id != actual_header->info().file_id || exact->info().size != actual_header->info().size))) {
      error = Error(std::errc::state_not_recoverable); return {};
    }
    // Cold projection/upgrade is a separate real CM producer. An absent or
    // legacy descriptor cannot become a writable native CON by this issuer.
    if (!exact->exists() || exact->bytes().size() < 0x971A) {
      error = Error(std::errc::operation_not_supported); return {};
    }
    auto header_parent = content_->Subroot(data->target.parent_path(), false, error);
    if (!header_parent) { return {}; }
    // Carry the actual admitted profile/source generation into physical CAS,
    // not merely a preparatory cached Current check. This existing dependency
    // also refuses a removed/retired source at the real HostStorage effect.
    data->parent = header_parent->WithDependency(members->base(), error);
    if (!data->parent) { return {}; }
    auto before = data->parent->CaptureSnapshot(data->target.filename(),
        wire::kMaximumMetadataBytes, error, true);
    if (!before) { return {}; }
    if (before->exists() != exact->exists() || !Equal(before->bytes(), exact->bytes()) ||
        before->info().filesystem_id != exact->info().filesystem_id ||
        before->info().file_id != exact->info().file_id || before->info().size != exact->info().size) {
      error = Error(std::errc::state_not_recoverable); return {};
    }
    data->reservation = data->parent->ReserveSnapshotFile(before, error);
    if (!data->reservation) { return {}; }
    data->before = data->reservation->CaptureSnapshot(data->target.filename(),
        wire::kMaximumMetadataBytes, error, true);
    if (!data->before) { return {}; }
    result = std::shared_ptr<ProfileHeaderPublication>(new ProfileHeaderPublication(data));
    // Return the actual created/uncertain session on a later IO failure. Its
    // path is retained; destruction never deletes or reports an abort/commit.
    for (unsigned n = 0; n < 8; ++n) {
      data->artifact = ".xenia-stage-" + Nonce() + ".tmp";
      data->stage = data->reservation->CreateSnapshotStage(data->artifact, data->created, error);
      if (data->stage || data->created || error != std::errc::file_exists) { break; }
    }
    if (!data->stage && !error) { error = Error(std::errc::io_error); }
    if (!error) {
      const auto write = data->stage->WriteAllResult(0, data->before->bytes());
      error = write.error;
      if (!error && write.bytes != data->before->bytes().size()) { error = Error(std::errc::io_error); }
    }
    data->initialization_error = error;
    return result;
  } catch (const std::bad_alloc&) { error = Error(std::errc::not_enough_memory); }
    catch (...) { error = Error(std::errc::io_error); }
  if (result) { result->data_->initialization_error = error; }
  return result;
}
ContentMutationOwner::Receipt ContentMutationOwner::WriteMetadata(
    Kind kind, const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> bytes, const std::atomic<bool>* cancel) {
  if (kind != Kind::kHeader && kind != Kind::kThumbnail) {
    return {Error(std::errc::invalid_argument)};
  }
  return Mutate(kind, package, std::move(expected), bytes, cancel);
}
ContentMutationOwner::Receipt ContentMutationOwner::Create(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> bytes, const std::atomic<bool>* cancel) {
  return Mutate(Kind::kCreate, package, std::move(expected), bytes, cancel);
}
ContentMutationOwner::Receipt ContentMutationOwner::CreateInitial(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> header,
    std::span<const ContentPackageInitialMember> members,
    const std::atomic<bool>* cancel) {
  Receipt refused;
  refused.error=wire::ValidateInitialMembers(members);
  if (!refused.error && (!expected || expected->exists())) {
    refused.error=Error(std::errc::file_exists);
  }
  if (refused.error) { return refused; }
  return Mutate(Kind::kCreate,package,std::move(expected),header,cancel,{},members);
}
namespace {
constexpr size_t kInitialAccountEnvelopeBytes = 0x194;
constexpr char kInitialAccountMember[] = "Account";
}  // namespace

struct ContentMutationOwner::InitialCreateStage::Data {
  std::shared_ptr<ContentMutationOwner> owner;
  wire::Record record;
  MutationNamespace scope;
  std::filesystem::path leaf;
  std::shared_ptr<HostStorageRoot> stage;
  enum class AccountPhase { kUnused, kOpen, kClosed, kAbandoned };
  std::atomic<AccountPhase> account{AccountPhase::kUnused};
  std::atomic<bool> closed{false};
  std::array<uint8_t, 32> account_digest{};
  std::array<uint8_t, kInitialAccountEnvelopeBytes> account_bytes{};
  uint64_t account_file = 0;
  bool live = false;
  bool members_started = false;
  bool handed_off = false;

  bool header_preparation_started = false;
  std::unique_ptr<PreparedSnapshotPublication> prepared_header;

  ~Data() { Retire(true); }
  void Retire(bool recover) {
    if (!live) {
      return;
    }
    closed.store(true, std::memory_order_release);
    // Before promotion, restart can preserve this private directory as an
    // opaque orphan. After promotion the existing journal owns both permits.
    if (recover) {
      owner->blocked_.store(true, std::memory_order_release);
    }
    if (!handed_off) {
      scope.Release();
    }
    scope = {};
    prepared_header.reset();
    stage.reset();
    owner->active_.fetch_sub(1, std::memory_order_acq_rel);
    owner->initial_create_live_.store(false, std::memory_order_release);
    live = false;
  }
};

ContentMutationOwner::InitialCreateStage::InitialCreateStage(
    std::shared_ptr<Data> data)
    : data_(std::move(data)) {}
ContentMutationOwner::InitialCreateStage::~InitialCreateStage() {
  // The File keeps Data alive until its native handle has closed. No late
  // writer may mutate data after the creation owner has been abandoned.
  data_->closed.store(true, std::memory_order_release);
}

std::unique_ptr<ContentMutationOwner::InitialCreateStage>
ContentMutationOwner::BeginInitialCreateStage(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::error_code& error) try {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  std::lock_guard lock(operation_mutex_);
  error = CheckCurrent();
  if (!error && !idle()) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (error) {
    return {};
  }

  auto data = std::make_shared<InitialCreateStage::Data>();
  auto& record = data->record;
  record.identity = wire_identity_;
  record.kind = Kind::kCreate;
  record.package = package;
  if (expected) {
    record.target = expected->relative();
  }
  if (!expected || expected->root().get() != content_.get() ||
      wire::Target(record).empty()) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  if (expected->exists()) {
    error = Error(std::errc::file_exists);
    return {};
  }
  for (unsigned attempt = 0; attempt != 8 && !wire::ValidNonce(record.nonce);
       ++attempt) {
    record.nonce = Nonce();
  }
  if (!wire::ValidNonce(record.nonce)) {
    error = Error(std::errc::io_error);
    return {};
  }

  const auto names = records_->ListContentMutationFiles(error);
  if (!error &&
      (maximum_records_ < 12 || names.size() > maximum_records_ - 12)) {
    error = Error(std::errc::no_space_on_device);
  }
  if (!error) {
    error = content_->CheckContentPreparationPeer(*staging_);
  }
  if (error) {
    return {};
  }

  data->owner = shared_from_this();
  data->leaf = "package-" + record.nonce + ".tmp";
  auto result = std::unique_ptr<InitialCreateStage>(
      new InitialCreateStage(std::move(data)));
  auto& state = *result->data_;
  auto scope = ReserveMutationNamespace(record, *expected, error);
  if (!scope) {
    return {};
  }
  state.scope = std::move(*scope);
  error = staging_->Create(state.leaf, true);
  if (error) {
    state.scope.Release();
    return {};
  }

  state.live = true;
  active_.fetch_add(1, std::memory_order_acq_rel);
  initial_create_live_.store(true, std::memory_order_release);
  state.stage = staging_->Subroot(state.leaf, false, error);
  if (!state.stage) {
    return {};
  }
  record.directory_stage = state.stage->IntentRootIdentity(error).directory;
  if (!error && !record.directory_stage) {
    error = Error(std::errc::state_not_recoverable);
  }
  if (!error) {
    error = staging_->FlushDirectory();
  }
  return error ? nullptr : std::move(result);
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

bool ContentMutationOwner::InitialCreateStage::MatchesDestination(
    const ManagedDeviceIdentity& identity, const std::filesystem::path& package) const {
  return !data_->closed.load(std::memory_order_acquire) &&
      data_->owner->identity_.get() == &identity && data_->record.package == package;
}

ContentMutationOwner::InitialCreateStage::AccountWriter::AccountWriter(
    std::shared_ptr<Data> stage)
    : stage_(stage), live_stage_(std::move(stage)) {}

ContentMutationOwner::InitialCreateStage::AccountWriter::~AccountWriter() {
  if (file_) {
    file_.reset();
    live_stage_->account.store(Data::AccountPhase::kAbandoned, std::memory_order_release);
  }
}

std::unique_ptr<ContentMutationOwner::InitialCreateStage::AccountWriter>
ContentMutationOwner::InitialCreateStage::OpenAccountWriter(std::error_code& error) try {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  auto& data = *data_;
  auto& owner = *data.owner;
  std::lock_guard lock(owner.operation_mutex_);
  if (!data.live || data.members_started ||
      data.account.load(std::memory_order_acquire) != Data::AccountPhase::kUnused) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  error = owner.CheckCurrent();
  if (error) { return {}; }
  auto writer = std::unique_ptr<AccountWriter>(new AccountWriter(data_));
  data.account.store(Data::AccountPhase::kAbandoned, std::memory_order_release);
  error = data.stage->Create(kInitialAccountMember, false);
  if (error) { return {}; }
  writer->file_ = data.stage->OpenFile(
      kInitialAccountMember, FileAccess::kFileWriteData, error);
  if (!writer->file_) { return {}; }
  data.account.store(Data::AccountPhase::kOpen, std::memory_order_release);
  return writer;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

FileIoResult ContentMutationOwner::InitialCreateStage::AccountWriter::Write(
    size_t offset, std::span<const uint8_t> bytes) {
  if (global_critical_region::is_held_by_current_thread()) {
    return {Error(std::errc::operation_not_permitted), 0};
  }
  if (offset || bytes.size() != kInitialAccountEnvelopeBytes) {
    return {Error(std::errc::invalid_argument), 0};
  }
  const auto stage = stage_.lock();
  if (!stage) { return {Error(std::errc::operation_canceled), 0}; }
  std::lock_guard lock(stage->owner->operation_mutex_);
  if (stage->closed.load(std::memory_order_acquire)) {
    return {Error(std::errc::operation_canceled), 0};
  }
  if (!file_ || wrote_ || stage->account.load(std::memory_order_acquire) != Data::AccountPhase::kOpen) {
    return {Error(std::errc::operation_not_permitted), 0};
  }
  auto error = stage->owner->CheckCurrent();
  if (error) { return {error, 0}; }
  const auto digest = wire::Digest(bytes, error);
  if (error) { return {error, 0}; }
  auto written = file_->WriteAllResult(0, bytes);
  if (written.error || written.bytes != bytes.size()) {
    stage->account.store(Data::AccountPhase::kAbandoned, std::memory_order_release);
    if (!written.error) { written.error = Error(std::errc::io_error); }
    return written;
  }
  wrote_ = true;
  stage->account_digest = digest;
  std::ranges::copy(bytes, stage->account_bytes.begin());
  return written;
}

std::error_code ContentMutationOwner::InitialCreateStage::AccountWriter::Close() {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  const auto stage = stage_.lock();
  if (!stage) { return Error(std::errc::bad_file_descriptor); }
  std::lock_guard lock(stage->owner->operation_mutex_);
  if (!file_) { return Error(std::errc::bad_file_descriptor); }
  std::error_code error;
  if (stage->closed.load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled);
  } else if (!wrote_) {
    error = Error(std::errc::bad_message);
  } else {
    error = stage->owner->CheckCurrent();
    if (!error) { error = file_->FlushResult(); }
    if (!error) {
      const auto info = file_->QueryInfo(error);
      if (info && info->regular && info->links == 1 &&
          info->size == kInitialAccountEnvelopeBytes) {
        stage->account_file = info->file_id;
      } else if (!error) {
        error = Error(std::errc::state_not_recoverable);
      }
    }
  }
  file_.reset();
  stage->account.store(error ? Data::AccountPhase::kAbandoned : Data::AccountPhase::kClosed,
                        std::memory_order_release);
  live_stage_.reset();
  return error;
}

std::error_code ContentMutationOwner::InitialCreateStage::PutMembers(
    std::span<const ContentPackageInitialMember> members,
    const std::atomic<bool>* canceled) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  auto& data = *data_;
  auto& owner = *data.owner;
  std::lock_guard lock(owner.operation_mutex_);
  return PutMembersLocked(members, canceled);
}

std::error_code ContentMutationOwner::InitialCreateStage::PutMembersLocked(
    std::span<const ContentPackageInitialMember> members,
    const std::atomic<bool>* canceled) try {
  auto& data = *data_;
  auto& owner = *data.owner;
  if (!data.live || data.members_started) {
    return Error(std::errc::operation_not_permitted);
  }
  const auto account = data.account.load(std::memory_order_acquire);
  if (account == Data::AccountPhase::kOpen) {
    return Error(std::errc::device_or_resource_busy);
  }
  if (account == Data::AccountPhase::kAbandoned) {
    return Error(std::errc::operation_canceled);
  }
  const bool staged_account = account == Data::AccountPhase::kClosed;
  if (staged_account && std::any_of(members.begin(), members.end(), [](const auto& member) {
        return xe::utf8::equal_case(member.relative.generic_string(), kInitialAccountMember);
      })) {
    return Error(std::errc::file_exists);
  }
  auto error = owner.CheckCurrent();
  if (!error) {
    error = wire::ValidateInitialMembers(members);
  }
  if (!error && canceled && canceled->load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled);
  }
  if (error) {
    return error;
  }
  uint64_t allocation = 16u << 16;
  for (const auto& member : members) {
    allocation += member.bytes.size() + 8192 + member.relative.native().size();
  }
  const auto space = owner.content_->Observe();
  if (space.error || !space.available || space.read_only ||
      space.usable_bytes < allocation) {
    return space.error
               ? space.error
               : Error(space.read_only ? std::errc::read_only_file_system
                                       : std::errc::no_space_on_device);
  }

  data.members_started = true;
  for (const auto& member : members) {
    if (canceled && canceled->load(std::memory_order_acquire)) {
      return Error(std::errc::operation_canceled);
    }
    if (member.directory) {
      error = data.stage->Create(member.relative, true);
    } else {
      const auto result = data.stage->WriteNewFile(
          member.relative, member.bytes, true, canceled);
      error = result.error;
      if (!error && result.bytes != member.bytes.size()) {
        error = Error(std::errc::io_error);
      }
    }
    if (error) {
      return error;
    }
  }
  auto tree = owner.staging_->CaptureInitialContentTree(data.leaf, error);
  if (error) {
    return error;
  }
  if (tree.size() != members.size() + 1 + size_t(staged_account) ||
      tree.front().entry.file != data.record.directory_stage) {
    return Error(std::errc::state_not_recoverable);
  }
  std::map<std::filesystem::path, const ContentPackageInitialMember*> expected;
  for (const auto& member : members) {
    expected.emplace(member.relative, &member);
  }
  for (const auto& row : std::span(tree).subspan(1)) {
    if (staged_account && row.entry.relative == kInitialAccountMember) {
      if (row.entry.directory || row.entry.file != data.account_file ||
          row.entry.bytes != kInitialAccountEnvelopeBytes || row.digest != data.account_digest) {
        return Error(std::errc::state_not_recoverable);
      }
      continue;
    }
    const auto found = expected.find(row.entry.relative);
    if (found == expected.end() ||
        found->second->directory != row.entry.directory) {
      return Error(std::errc::state_not_recoverable);
    }
    if (!row.entry.directory) {
      const auto expected_digest = wire::Digest(found->second->bytes, error);
      if (error) {
        return error;
      }
      if (row.entry.bytes != found->second->bytes.size() ||
          row.digest != expected_digest) {
        return Error(std::errc::state_not_recoverable);
      }
    }
  }
  data.record.initial_tree = std::move(tree);
  return {};
} catch (const std::bad_alloc&) {
  return Error(std::errc::not_enough_memory);
}

ContentMutationOwner::InitialCreateStage::MemberSource::MemberSource(
    const std::shared_ptr<Data>& data) : stage_(data) {}

std::span<const ContentPackageStreamMember>
ContentMutationOwner::InitialCreateStage::MemberSource::members() const {
  return members_;
}

FileIoResult ContentMutationOwner::InitialCreateStage::MemberSource::Read(
    size_t index, uint64_t offset, std::span<uint8_t> output) {
  const auto stage = stage_.lock();
  if (!stage || stage->closed.load(std::memory_order_acquire)) {
    return {Error(std::errc::operation_canceled), 0};
  }
  if (index >= members_.size() || members_[index].directory ||
      offset > bytes_[index].size() || output.size() > bytes_[index].size() - offset) {
    return {Error(std::errc::invalid_argument), 0};
  }
  std::ranges::copy(std::span(bytes_[index]).subspan(size_t(offset), output.size()), output.begin());
  return {{}, output.size()};
}

std::error_code ContentMutationOwner::InitialCreateStage::MemberSource::CheckCurrent() const {
  const auto stage = stage_.lock();
  return !stage || stage->closed.load(std::memory_order_acquire)
      ? Error(std::errc::operation_canceled) : stage->owner->CheckCurrent();
}

bool ContentMutationOwner::InitialCreateStage::MemberSource::MatchesDestination(
    const ManagedDeviceIdentity& identity, const std::filesystem::path& package) const {
  const auto stage = stage_.lock();
  return stage && !stage->closed.load(std::memory_order_acquire) &&
      stage->owner->identity_.get() == &identity && stage->record.package == package;
}

std::unique_ptr<ContentMutationOwner::InitialCreateStage::MemberSource>
ContentMutationOwner::InitialCreateStage::SealAllocationMembers(
    std::vector<ContentPackageInitialMember>&& input, std::error_code& error,
    const std::atomic<bool>* canceled) try {
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  auto& data = *data_;
  std::lock_guard lock(data.owner->operation_mutex_);
  if (data.account.load(std::memory_order_acquire) != Data::AccountPhase::kClosed) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  auto result = std::unique_ptr<MemberSource>(new MemberSource(data_));
  std::map<std::filesystem::path, std::vector<uint8_t>*> payloads;
  for (auto& member : input) {
    payloads.emplace(member.relative, &member.bytes);
  }
  error = PutMembersLocked(input, canceled);
  if (error) { return {}; }

  // This is the exact parent-first journal census. PutMembersLocked already
  // joined its staged digests to this recipe and the closed Account. Moving
  // the payloads avoids repeating disk reads just to build the STFS image.
  const auto staged = std::span(data.record.initial_tree).subspan(1);
  result->entries_.assign(staged.begin(), staged.end());
  result->members_.reserve(staged.size());
  result->bytes_.reserve(staged.size());
  for (const auto& item : staged) {
    const auto& entry = item.entry;
    result->members_.push_back({entry.relative, entry.directory ? 0 : entry.bytes,
                                entry.directory});
    if (entry.relative == kInitialAccountMember) {
      result->bytes_.emplace_back(data.account_bytes.begin(), data.account_bytes.end());
    } else {
      result->bytes_.push_back(std::move(*payloads.at(entry.relative)));
    }
  }
  return result;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

std::error_code ContentMutationOwner::InitialCreateStage::PrepareHeaderForFlush(
    std::span<const uint8_t> header, const std::atomic<bool>* canceled) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  auto& owner = *data_->owner;
  std::lock_guard lock(owner.operation_mutex_);
  return owner.PrepareInitialHeaderLocked(*data_, header, canceled);
}

std::error_code ContentMutationOwner::PrepareInitialHeaderLocked(
    InitialCreateStage::Data& data, std::span<const uint8_t> header,
    const std::atomic<bool>* canceled) try {
  if (data.owner.get() != this || !data.live || data.closed.load(std::memory_order_acquire) ||
      data.record.initial_tree.empty() || header.empty() ||
      header.size() > wire::kMaximumMetadataBytes) {
    return Error(std::errc::invalid_argument);
  }
  auto error = CheckCurrent();
  if (error) { return error; }
  if (canceled && canceled->load(std::memory_order_acquire)) {
    return Error(std::errc::operation_canceled);
  }
  if (data.prepared_header) {
    return Equal(data.prepared_header->intended(), header)
        ? std::error_code{} : Error(std::errc::bad_message);
  }
  if (data.header_preparation_started) {
    // An interrupted append can already be durable. Recovery owns the
    // exact stage and target from this point, so never issue a second plan.
    return Error(std::errc::state_not_recoverable);
  }
  const auto space = content_->Observe();
  if (space.error || !space.available || space.read_only ||
      space.usable_bytes < uint64_t(header.size()) * 4 + (16u << 16)) {
    return space.error ? space.error
        : Error(space.read_only ? std::errc::read_only_file_system
                                : std::errc::no_space_on_device);
  }
  // The native member writes already established the exact staged tree.
  // Retain the existing checked identities when preparing its Header.
  auto& record = data.record;
  const auto tree = staging_->ObserveInitialContentDirectory(
      data.leaf, record.directory_stage, record.initial_tree);
  if (tree.error || !tree.matched || !tree.durable) {
    return tree.error ? tree.error : Error(std::errc::state_not_recoverable);
  }
  data.header_preparation_started = true;
  std::vector<uint8_t> preparation;
  try {
    const InitialPreparationHandoff handoff{data.stage, data.handed_off};
    error = BeginPreparation(record, data.scope, header, preparation, &handoff);
  } catch (const std::bad_alloc&) {
    // Registration itself can allocate before both permits reach recovery.
    if (!data.handed_off) {
      pending_reservations_.erase(record.target);
      pending_reservations_.erase(record.package);
    }
    throw;
  }
  if (error) { return error; }
  auto prepared = SnapshotPublisher::PrepareInternal(
      *recovery_, data.scope.before, header, canceled, record.nonce, {});
  if (!prepared || prepared->receipt().error) {
    return prepared ? prepared->receipt().error : Error(std::errc::not_enough_memory);
  }
  record.intended.assign(prepared->intended().begin(), prepared->intended().end());
  record.stage = prepared->receipt().stage;
  record.stage_file = prepared->stage_info().file_id;
  data.prepared_header = std::move(prepared);
  return {};
} catch (const std::bad_alloc&) {
  return Error(std::errc::not_enough_memory);
}

ContentMutationOwner::Receipt ContentMutationOwner::InitialCreateStage::Commit(
    std::span<const uint8_t> header, const std::atomic<bool>* canceled) {
  return data_->owner->CommitInitial(*this, header, canceled, nullptr);
}

ContentMutationOwner::Receipt ContentMutationOwner::CommitInitial(
    InitialCreateStage& stage, std::span<const uint8_t> header,
    const std::atomic<bool>* canceled, StreamPublicationCustody* custody) {
  Receipt receipt;
  if (global_critical_region::is_held_by_current_thread()) {
    receipt.error = Error(std::errc::operation_not_permitted);
    return receipt;
  }
  auto& data = *stage.data_;
  if (data.owner.get() != this) {
    receipt.error = Error(std::errc::permission_denied);
    return receipt;
  }
  auto& owner = *this;
  auto& record = data.record;
  std::lock_guard lock(owner.operation_mutex_);
  auto& error = receipt.error;
  if (!data.live || record.initial_tree.empty() || header.empty() ||
      header.size() > wire::kMaximumMetadataBytes) {
    error = Error(std::errc::invalid_argument);
    return receipt;
  }
  if (custody) {
    error = CheckStreamAdmissionRoot(*custody->admission_root_);
    if (error) { return receipt; }
  }
  // Consume this stage on any terminal result. A caller cannot replay a
  // signed Header after a previous journal write may already have landed.
  bool complete = false;
  struct RetireAtExit {
    InitialCreateStage::Data& data;
    const bool& complete;
    ~RetireAtExit() { data.Retire(!complete); }
  } retire{data, complete};

  try {
    receipt.nonce = record.nonce;
    error = owner.PrepareInitialHeaderLocked(data, header, canceled);
    if (error) { return receipt; }
    // If Flush returned earlier, this is still that same owned stage. Advance
    // validates the journal's marked file and tree before either is visible.
    auto prepared = std::move(data.prepared_header);
    auto encoded = wire::Encode(record, error);
    if (!error && canceled && canceled->load(std::memory_order_acquire)) {
      error = Error(std::errc::operation_canceled);
    }
    if (!error && custody) {
      custody->key_ = {record.identity, record.package, record.nonce, {}};
      custody->initial_.emplace(StreamPublicationCustody::InitialPublication{
          record.target, record.directory_stage, record.stage_file, record.intended, {}});
      auto& members = custody->initial_->members;
      members.reserve(record.initial_tree.size());
      for (const auto& row : record.initial_tree) {
        members.push_back(row.entry);
      }
    }
    if (!error) {
      error = owner.AppendRecord(Journal(record.nonce), encoded);
    }
    if (error) {
      return receipt;
    }
    receipt = owner.Advance(record, encoded, data.scope.metadata,
                            data.scope.package, std::move(prepared), false, 0, custody);
    complete = receipt.complete;
    if (complete) {
      owner.blocked_.store(false, std::memory_order_release);
    }
  } catch (const std::bad_alloc&) {
    error = Error(std::errc::not_enough_memory);
  }
  return receipt;
}

ContentMutationOwner::FolderTransferSource::~FolderTransferSource() {
  file_.reset();
  header_.reset();
  tree_.reset();
  if (header_view_) { header_view_->ReleaseContentNamespace(); }
  if (package_view_) { package_view_->ReleaseContentNamespace(); }
  if (owner_) { owner_->active_.fetch_sub(1, std::memory_order_acq_rel); }
}

std::span<const ContentPackageStreamMember>
ContentMutationOwner::FolderTransferSource::members() const {
  return members_;
}

std::span<const uint8_t> ContentMutationOwner::FolderTransferSource::header() const {
  return header_->bytes();
}

std::error_code ContentMutationOwner::FolderTransferSource::CheckCurrent() const {
  return owner_->ready() ? package_view_->CheckTransferSourceAdmission(*tree_)
                         : Error(std::errc::no_such_device);
}

FileIoResult ContentMutationOwner::FolderTransferSource::Read(
    size_t member, uint64_t offset, std::span<uint8_t> buffer) {
  if (member >= members_.size() || members_[member].directory ||
      offset > SIZE_MAX || offset > members_[member].size ||
      buffer.size() > members_[member].size - offset) {
    return {Error(std::errc::invalid_argument), 0};
  }
  std::error_code error;
  if (!BorrowTransferMember(member, error)) { return {error, 0}; }
  return file_->ReadResult(size_t(offset), buffer);
}

FileHandle* ContentMutationOwner::FolderTransferSource::BorrowTransferMember(
    size_t member, std::error_code& error) {
  error = CheckCurrent();
  if (error) { return nullptr; }
  if (member >= members_.size() || members_[member].directory) {
    error = Error(std::errc::invalid_argument);
    return nullptr;
  }
  if (!file_ || open_member_ != member) {
    file_.reset();
    // The root of a folder is already implicit in the stream destination.
    file_ = package_view_->OpenTransferSourceFile(*tree_, member + 1, error);
    if (!file_) { return nullptr; }
    open_member_ = member;
  }
  return file_.get();
}

std::error_code ContentMutationOwner::FolderTransferSource::CheckCompleteRead() {
  file_.reset();
  auto error = CheckCurrent();
  if (!error) { error = package_view_->CheckTransferSource(*tree_); }
  if (error) { return error; }
  auto valid = header_view_->ValidateSnapshotBatch({header_}, error);
  return valid ? std::error_code{} : (error ? error : Error(std::errc::state_not_recoverable));
}

std::unique_ptr<ContentMutationOwner::FolderTransferSource>
ContentMutationOwner::BeginFolderTransfer(
    const std::filesystem::path& package, const std::filesystem::path& header,
    std::shared_ptr<const HostStorageRoot> admission, std::error_code& error,
    bool reserve_retirement) try {
  if (!admission || global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  std::lock_guard lock(operation_mutex_);
  if (!idle()) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  error = CheckStreamAdmissionRoot(*admission);
  if (error) { return {}; }
  auto tree = CapturePackage(package, error, std::move(admission));
  if (!tree) { return {}; }
  if (!tree->top_info().directory) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  auto before = CaptureMetadata(Kind::kHeader, package, header, error,
                                HeaderParents::kExistingOnly);
  if (!before) { return {}; }
  auto source = std::unique_ptr<FolderTransferSource>(new FolderTransferSource);
  if (reserve_retirement) {
    source->transfer_ = std::make_shared<const uint8_t>();
  }
  source->tree_ = std::move(tree);
  for (const auto& entry : std::span(source->tree_->entries()).subspan(1)) {
    source->members_.push_back({entry.relative, entry.directory ? 0 : entry.bytes, entry.directory});
  }
  error = wire::ValidateStreamMembers(source->members_);
  if (error) { return {}; }
  source->package_view_ = content_->ReserveContentNamespace(
      package, source->tree_->top_info(), true, error);
  if (!source->package_view_) { return {}; }
  source->header_view_ = source->package_view_->ReserveContentNamespace(
      header, before->info(), false, error, true);
  if (!source->header_view_) { return {}; }
  source->header_ = source->header_view_->CaptureSnapshot(
      header, wire::kMaximumMetadataBytes, error, true);
  if (!source->header_) { return {}; }
  if (!source->header_->exists() || source->header_->info().file_id != before->info().file_id ||
      !Equal(source->header_->bytes(), before->bytes())) {
    error = Error(std::errc::state_not_recoverable);
    return {};
  }
  source->owner_ = shared_from_this();
  active_.fetch_add(1, std::memory_order_acq_rel);
  // The per-file open verifies each captured member before reading. Do the
  // whole-tree and Header comparison once, at the publication boundary.
  error = source->CheckCurrent();
  return error ? nullptr : std::move(source);
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

ContentMutationOwner::Receipt ContentMutationOwner::CreateStream(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> header, ContentPackageStreamSource& source,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress) {
  return StreamInternal(package, std::move(expected), header, source, canceled, progress);
}
ContentMutationOwner::StreamPublicationCustody::~StreamPublicationCustody() {
  if (!owner_) {
    return;
  }
  header_view_->ReleaseContentNamespace();
  package_view_->ReleaseContentNamespace();
  owner_->active_.fetch_sub(1, std::memory_order_acq_rel);
}

std::error_code ContentMutationOwner::StreamPublicationCustody::CheckCurrent(
    const StreamPublicationKey& expected) const {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_not_permitted);
  }
  if (!owner_ || expected != key_) {
    return Error(std::errc::permission_denied);
  }
  if (!owner_->ready() || admission_root_->retiring()) {
    return Error(std::errc::no_such_device);
  }
  return owner_->CheckCurrent();
}

std::error_code ContentMutationOwner::StreamPublicationCustody::CheckRetirementPeer(
    const StreamPublicationKey& expected) const {
  auto error = CheckCurrent(expected);
  if (error) { return error; }
  if (!move_) { return Error(std::errc::permission_denied); }
  const auto& published = move_->published;
  const auto tree = package_view_->CaptureContentTree(expected.package, error);
  if (!tree) { return error; }
  if (tree->top_info().file_id != published.package_file ||
      tree->entries() != published.members ||
      tree->FileChangeTimes() != move_->change_times) {
    return Error(std::errc::state_not_recoverable);
  }
  const auto header = header_view_->CaptureSnapshot(
      published.header, wire::kMaximumMetadataBytes, error, true);
  if (!header) { return error; }
  if (!header->exists() || header->info().file_id != published.header_file ||
      !Equal(header->bytes(), published.header_bytes)) {
    return Error(std::errc::state_not_recoverable);
  }
  return CheckCurrent(expected);
}

std::optional<ContentMutationOwner::StreamPublicationCustody::InitialLayout>
ContentMutationOwner::StreamPublicationCustody::CaptureInitialLayout(
    const StreamPublicationKey& expected, std::error_code& error) const try {
  error = CheckCurrent(expected);
  if (error) { return {}; }
  if (!initial_) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  auto layout = package_view_->CaptureContentLayout(key_.package, error);
  if (!layout) { return {}; }
  auto header = header_view_->CaptureSnapshot(initial_->header,
      wire::kMaximumMetadataBytes, error, true);
  if (!header) { return {}; }
  if (!header->exists() || layout->top_info().file_id != initial_->package_file ||
      header->info().file_id != initial_->header_file ||
      layout->entries() != initial_->members ||
      !Equal(header->bytes(), initial_->header_bytes)) {
    error = Error(std::errc::state_not_recoverable);
    return {};
  }
  auto open = header_view_->OpenFile(initial_->header, FileAccess::kFileReadData, error);
  if (!open) { return {}; }
  const auto identity = open->QueryInfo(error);
  if (!identity) { return {}; }
  if (identity->filesystem_id != header->info().filesystem_id ||
      identity->file_id != header->info().file_id || identity->size != header->info().size) {
    error = Error(std::errc::state_not_recoverable);
    return {};
  }
  const auto metadata = QueryRetainedFileMetadata(*open, error);
  if (!metadata) { return {}; }
  open.reset();
  auto guard = layout->ValidateWithContentHeader(std::move(header), error, admission_root_);
  if (!guard) { return {}; }
  return InitialLayout{std::move(guard), *metadata};
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

bool ContentMutationOwner::StreamPublicationCustody::IsInitialDestination(
    const ContentMutationOwner& owner, const HostStorageRoot& root,
    const std::filesystem::path& package) const {
  return initial_ && owner_.get() == &owner && admission_root_.get() == &root &&
         key_.package == package;
}

std::error_code ContentMutationOwner::CheckStreamAdmissionRoot(
    const HostStorageRoot& root) const {
  if (root.read_only() || root.retiring() || root.path() != content_->path()) {
    return Error(std::errc::no_such_device);
  }
  std::error_code error;
  const auto retained = content_->IntentRootIdentity(error);
  if (error) {
    return error;
  }
  const auto selected = root.IntentRootIdentity(error);
  if (!error && (selected != retained || root.retiring())) {
    error = Error(std::errc::no_such_device);
  }
  return error;
}

void ContentMutationOwner::HoldStreamPublication(
    StreamPublicationCustody& custody, std::shared_ptr<HostStorageRoot> package,
    std::shared_ptr<HostStorageRoot> header) {
  custody.package_view_ = std::move(package);
  custody.header_view_ = std::move(header);
  custody.owner_ = shared_from_this();
  active_.fetch_add(1, std::memory_order_acq_rel);
}

ContentMutationOwner::HeldStreamPublication
ContentMutationOwner::CommitInitialWithCustody(
    InitialCreateStage& stage, std::span<const uint8_t> header,
    std::shared_ptr<const HostStorageRoot> admission_root,
    const std::atomic<bool>* canceled) {
  HeldStreamPublication result;
  if (!admission_root) {
    result.receipt.error = Error(std::errc::invalid_argument);
    return result;
  }
  auto custody = std::unique_ptr<StreamPublicationCustody>(new StreamPublicationCustody);
  custody->admission_root_ = std::move(admission_root);
  result.receipt = CommitInitial(stage, header, canceled, custody.get());
  if (result.receipt.complete) { result.custody = std::move(custody); }
  return result;
}

ContentMutationOwner::HeldStreamPublication
ContentMutationOwner::CreateStreamWithCustody(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> header_before,
    std::span<const uint8_t> header, ContentPackageStreamSource& source,
    std::shared_ptr<const HostStorageRoot> admission_root,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress,
    ContentPackageTransferObserver* observer) {
  HeldStreamPublication result;
  if (!admission_root) {
    result.receipt.error = Error(std::errc::invalid_argument);
    return result;
  }
  auto custody =
      std::unique_ptr<StreamPublicationCustody>(new StreamPublicationCustody);
  custody->admission_root_ = std::move(admission_root);
  if (const auto* folder = dynamic_cast<const FolderTransferSource*>(&source)) {
    if (folder->transfer_) {
      custody->transfer_ = folder->transfer_;
      custody->move_.emplace();
    }
  }
  result.receipt = StreamInternal(package, std::move(header_before), header,
                                  source, canceled, progress, UINT64_MAX, {},
                                  nullptr, 0, custody.get(), false, 0, observer);
  if (result.receipt.complete) {
    result.custody = std::move(custody);
  }
  return result;
}

std::unique_ptr<ContentMutationOwner::StreamPublicationCustody>
ContentMutationOwner::ReobserveStreamPublication(
    const StreamPublicationKey& key,
    std::shared_ptr<const HostStorageRoot> admission_root,
    std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  if (!admission_root || key.identity != wire_identity_ ||
      !wire::ValidNonce(key.nonce) || !wire::ValidPackage(key.package)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  std::lock_guard lock(operation_mutex_);
  if (!idle()) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  Active active(active_);
  error = CheckCurrent();
  if (!error) {
    error = CheckStreamAdmissionRoot(*admission_root);
  }
  if (error) {
    return {};
  }
  const auto done =
      records_->CaptureSnapshot(Journal(key.nonce, true), 256, error);
  if (!done || !done->exists()) {
    if (!error) {
      error = Error(std::errc::operation_in_progress);
    }
    return {};
  }
  if (wire::Digest(done->bytes(), error) != key.done_digest || error) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  const auto intent = records_->CaptureSnapshot(
      Journal(key.nonce), wire::kMaximumRecordBytes, error);
  wire::Record record;
  if (!intent || !intent->exists() ||
      !wire::Decode(intent->bytes(), record, error) ||
      !wire::CheckDone(done->bytes(), intent->bytes(), error) ||
      record.identity != key.identity || record.package != key.package ||
      record.nonce != key.nonce ||
      (record.kind != Kind::kCreate && record.kind != Kind::kCreatePacked) ||
      !record.streamed || record.stream_pending ||
      record.initial_tree.empty()) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  const auto terminal = records_->ObserveIntentSnapshot(*done);
  if (terminal.error || !terminal.matched || !terminal.durable) {
    error = terminal.error ? terminal.error : Error(std::errc::io_error);
    return {};
  }

  // An existing Done is historical evidence. The live destinations must
  // each match the original published physical identity before we take them.
  const auto root = content_->IntentRootIdentity(error);
  if (error) {
    return {};
  }
  auto custody =
      std::unique_ptr<StreamPublicationCustody>(new StreamPublicationCustody);
  custody->admission_root_ = std::move(admission_root);
  custody->key_ = key;
  const bool packed = record.kind == Kind::kCreatePacked;
  const auto& primary = record.initial_tree.back().entry;
  const FileHandleInfo expected_package{
      packed ? primary.bytes : 0,
      1,
      !packed,
      packed,
      root.filesystem,
      packed ? primary.file : record.directory_stage};
  auto package = content_->ReserveContentNamespace(
      record.package, expected_package, true, error);
  if (!package) {
    return {};
  }
  if (packed) {
    auto secondary =
        package->ReserveContentNamespace(record.target, {}, true, error, true);
    auto staged = secondary
                      ? staging_->Subroot("package-" + record.nonce + ".tmp",
                                          false, error)
                      : nullptr;
    if (staged) {
      bool published = false;
      const auto observed =
          package->CommitPackedContent(*secondary, *staged, record.package,
                                       record.initial_tree, false, published);
      error = observed.error;
      if (!error && (!observed.durable || !observed.matched || published)) {
        error = Error(std::errc::state_not_recoverable);
      }
    }
    if (!error &&
        (!secondary || !staged || custody->admission_root_->retiring())) {
      error = Error(std::errc::no_such_device);
    }
    if (!error) {
      error = CheckCurrent();
    }
    if (error) {
      if (secondary) {
        secondary->ReleaseContentNamespace();
      }
      package->ReleaseContentNamespace();
      return {};
    }
    HoldStreamPublication(*custody, std::move(package), std::move(secondary));
    return custody;
  }
  const FileHandleInfo expected_header{
      record.intended.size(), 1, false, true, root.filesystem,
      record.stage_file};
  auto header = package->ReserveContentNamespace(record.target, expected_header,
                                                 false, error);
  if (header) {
    const auto current = header->CaptureSnapshot(
        record.target, wire::kMaximumMetadataBytes, error, true);
    if (!current || !current->exists() ||
        !Equal(current->bytes(), record.intended)) {
      if (!error) {
        error = Error(std::errc::state_not_recoverable);
      }
    } else {
      const auto observed = header->ObserveIntentSnapshot(*current);
      if (observed.error || !observed.matched || !observed.durable) {
        error = observed.error ? observed.error : Error(std::errc::io_error);
      }
    }
  }
  if (!error && header) {
    auto& proof = custody->move_.emplace();
    const auto observed = package->ObserveInitialContentDirectory(
        record.package, record.directory_stage, record.initial_tree,
        &proof.change_times);
    if (observed.error || !observed.matched || !observed.durable) {
      error = observed.error ? observed.error : Error(std::errc::io_error);
    } else {
      proof.published = {record.target, record.directory_stage,
                         record.stage_file, std::move(record.intended), {}};
      for (auto& member : record.initial_tree) {
        proof.published.members.push_back(std::move(member.entry));
      }
    }
  }
  if (!error && (!header || custody->admission_root_->retiring())) {
    error = Error(std::errc::no_such_device);
  }
  if (!error) {
    error = CheckCurrent();
  }
  if (error) {
    if (header) {
      header->ReleaseContentNamespace();
    }
    package->ReleaseContentNamespace();
    return {};
  }
  HoldStreamPublication(*custody, std::move(package), std::move(header));
  return custody;
}

ContentMutationOwner::HeldStreamPublication
ContentMutationOwner::CreatePackedStreamWithCustody(
    const std::filesystem::path& package, ContentPackageStreamSource& source,
    std::shared_ptr<const HostStorageRoot> admission_root,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress,
    uint64_t stop_after_bytes, unsigned stop_publication,
    ContentPackageTransferObserver* observer) {
  HeldStreamPublication result;
  if (!admission_root) {
    result.receipt.error = Error(std::errc::invalid_argument);
    return result;
  }
  auto custody =
      std::unique_ptr<StreamPublicationCustody>(new StreamPublicationCustody);
  custody->admission_root_ = std::move(admission_root);
  result.receipt = StreamInternal(package, {}, {}, source, canceled, progress,
                                  stop_after_bytes, {}, nullptr, 0,
                                  custody.get(), true, stop_publication, observer);
  if (result.receipt.complete) {
    result.custody = std::move(custody);
  }
  return result;
}

ContentMutationOwner::Receipt ContentMutationOwner::StreamInternal(
    const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> header, ContentPackageStreamSource& source,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress,
    uint64_t stop_after_bytes, std::optional<uint64_t> space_ceiling,
    std::atomic<bool>* cancel_after_authentication,
    unsigned preparation_boundary, StreamPublicationCustody* custody,
    bool packed, unsigned stop_publication,
    ContentPackageTransferObserver* observer) {
  Receipt receipt;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    receipt.error = Error(std::errc::operation_not_permitted); return receipt;
  }
  std::unique_lock operation(operation_mutex_); Active active(active_);
  auto& error = receipt.error;
  error = CheckCurrent();
  if (!error && (!ready() || active_.load(std::memory_order_acquire) != 1)) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (!error && custody) {
    error = CheckStreamAdmissionRoot(*custody->admission_root_);
  }
  wire::Record record;
  record.identity = wire_identity_;
  record.kind = packed ? Kind::kCreatePacked : Kind::kCreate;
  record.package = package; record.streamed = record.stream_pending = true;
  if (packed) {
    record.target = package;
    record.target += ".data";
  } else if (expected) {
    record.target = expected->relative();
  }
  if (!error &&
      (wire::Target(record).empty() ||
       (!packed &&
        (!expected || expected->root().get() != content_.get() ||
         header.empty() || header.size() > wire::kMaximumMetadataBytes)))) {
    error = Error(std::errc::invalid_argument);
  }
  if (!error && expected && expected->exists()) {
    error = Error(std::errc::file_exists);
  }
  if (!error && canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); }
  if (error) { return receipt; }
  auto* transfer_reader = observer
      ? dynamic_cast<ContentPackageTransferReader*>(&source) : nullptr;
  if (observer && !transfer_reader) {
    error = Error(std::errc::operation_not_supported);
    return receipt;
  }
  // A bounded metadata snapshot, never a detached aggregate payload.
  const auto supplied = source.members();
  if (packed && (supplied.size() != 1 || supplied.front().directory ||
                 supplied.front().relative != wire::kPackedStageMember ||
                 !supplied.front().size)) {
    error = Error(std::errc::invalid_argument);
    return receipt;
  }
  if (supplied.size() >= package_wire::kMaximumEntries) {
    error = Error(std::errc::value_too_large); return receipt;
  }
  const std::vector<ContentPackageStreamMember> members(supplied.begin(), supplied.end());
  error = wire::ValidateStreamMembers(members);
  if (!error) { error = source.CheckCurrent(); }
  if (error) { return receipt; }
  uint64_t allocation = uint64_t(header.size()) * 4 + (16u << 16);
  for (const auto& member : members) { allocation += member.size + 8192 + member.relative.native().size(); }
  const auto space = content_->Observe();
  if (space.error || !space.available || space.read_only ||
      std::min(space.usable_bytes, space_ceiling.value_or(UINT64_MAX)) < allocation) {
    error = space.error ? space.error : Error(space.read_only ? std::errc::read_only_file_system : std::errc::no_space_on_device);
    return receipt;
  }
  const auto names = records_->ListContentMutationFiles(error);
  if (!error && (maximum_records_ < 12 || names.size() > maximum_records_ - 12)) {
    error = Error(std::errc::no_space_on_device);
  }
  if (error) { return receipt; }
  std::optional<MutationNamespace> scope;
  if (packed) {
    error = EnsureParents(package.parent_path(), *content_);
    if (error) { return receipt; }
    scope.emplace();
    scope->metadata = content_->ReserveContentNamespace(
        record.target, {}, true, error, /*ascii_folded_leaf=*/true);
    if (!scope->metadata) { return receipt; }
    scope->package = content_->ReserveContentNamespace(package, {}, true, error);
    if (!scope->package) { scope->Release(); return receipt; }
  } else {
    scope = ReserveMutationNamespace(record, *expected, error);
    if (!scope) { return receipt; }
  }
  const auto& reserved = scope->metadata;
  const auto& package_reserved = scope->package;
  const auto& current = scope->before;
  for (unsigned i = 0; i != 8 && !wire::ValidNonce(record.nonce); ++i) { record.nonce = Nonce(); }
  if (!wire::ValidNonce(record.nonce)) {
    error = Error(std::errc::io_error); scope->Release(); return receipt;
  }
  receipt.nonce = record.nonce;
  const auto leaf = "package-" + record.nonce + ".tmp";
  std::vector<uint8_t> preparation;
  if (packed) {
    error = content_->CheckContentPreparationPeer(*staging_);
    if (error) { scope->Release(); return receipt; }
    // Without a Header stage, keep both real permits for recovery until the
    // packed stream record can authenticate the private payload.
    RetainMutationNamespace(record, *scope);
  } else {
    error = BeginPreparation(record, *scope, header, preparation);
    if (error) { return receipt; }
  }
  auto abort_preparation = [&](unsigned boundary = 0) {
    if (packed) {
      // Until a complete Stream record exists, recovery preserves opaque
      // private setup. There is no owned Header stage or public payload.
      return;
    }
    wire::Preparation plan;
    std::error_code parse;
    if (!wire::DecodePreparation(preparation,plan,parse)) { error = parse; RetainMutationNamespace(record, *scope); return; }
    const auto original = error;
    const auto aborted = AbortPreparation(plan,preparation,reserved,package_reserved,boundary);
    if (aborted) { error = aborted; RetainMutationNamespace(record, *scope); }
    else {
      error = original; receipt.aborted_before_publication = true;
      receipt.preserved_artifacts = preserved_artifacts_;
      blocked_.store(false,std::memory_order_release);
    }
  };
  if (preparation_boundary == 5) { error = Error(std::errc::operation_canceled); return receipt; }
  error = staging_->Create(leaf, true);
  if (error) { abort_preparation(); return receipt; }
  if (preparation_boundary == 8) { error = Error(std::errc::operation_canceled); return receipt; }
  auto staged = staging_->Subroot(leaf, false, error);
  if (staged) {
    record.directory_stage = staged->IntentRootIdentity(error).directory;
    for (const auto& member : members) {
      if (error) { break; }
      if (member.directory) { error = staged->Create(member.relative, true); }
      else { error = staged->WriteNewFile(member.relative, {}, false).error; }
      if (!error && preparation_boundary == 4) {
        error = Error(std::errc::operation_canceled); return receipt;
      }
    }
  }
  if (!error) { record.initial_tree = staging_->CaptureInitialContentTree(leaf, error); }
  if (!error && record.initial_tree.size() != members.size() + 1) { error = Error(std::errc::state_not_recoverable); }
  std::map<std::filesystem::path, uint64_t> declared;
  for (const auto& member : members) { declared.emplace(member.relative, member.size); }
  for (auto& row : record.initial_tree) {
    if (row.entry.directory) { continue; }
    const auto found = declared.find(row.entry.relative);
    if (found == declared.end() || row.entry.bytes) { error = Error(std::errc::state_not_recoverable); break; }
    row.entry.bytes = found->second; row.digest = {};
  }
  // The durable plan authenticates only these slots. Ordinary failure moves
  // observed data intact to preservation; a stream record is still required
  // before any input payload write or authenticated cleanup.
  if (error || !staged) { staged.reset(); abort_preparation(); return receipt; }
  std::unique_ptr<PreparedSnapshotPublication> prepared;
  if (!packed) {
    prepared = SnapshotPublisher::PrepareInternal(*recovery_, current, header,
                                                  nullptr, record.nonce, {});
    if (prepared->receipt().error) {
      error = prepared->receipt().error;
      prepared.reset();
      staged.reset();
      abort_preparation();
      return receipt;
    }
    if (preparation_boundary == 6) {
      error = Error(std::errc::operation_canceled);
      return receipt;
    }
    record.intended.assign(header.begin(), header.end());
    record.stage = prepared->receipt().stage;
    record.stage_file = prepared->stage_info().file_id;
  }
  const auto admission = wire::Encode(record, error);
  if (!error) {
    error = AppendRecord(StreamJournal(record.nonce), admission);
  }
  if (error) { RetainMutationNamespace(record, *scope); return receipt; }
  receipt.stream_admitted_durable = true;
  if (progress) { progress->store(0, std::memory_order_release); }
  uint64_t transferred = 0;
  std::vector<uint8_t> buffer(observer ? 64u << 10 : 1u << 20);
  const auto with_observer = [&](auto&& notify) {
    transfer_callback_live_ = true;
    operation.unlock();
    notify();
    operation.lock();
    transfer_callback_live_ = false;
  };
  for (size_t index = 0; index != members.size() && !error; ++index) {
    const auto& member = members[index];
    if (member.directory) { continue; }
    auto file = staged->OpenFile(member.relative, FileAccess::kFileWriteData, error);
    if (!file) { break; }
    const auto opened = file->QueryInfo(error);
    const auto admitted = std::find_if(record.initial_tree.begin(), record.initial_tree.end(),
        [&](const auto& row) { return row.entry.relative == member.relative; });
    if (!opened || error || admitted == record.initial_tree.end() || !opened->regular ||
        opened->links != 1 || opened->size || opened->file_id != admitted->entry.file) {
      if (!error) { error = Error(std::errc::state_not_recoverable); } break;
    }
    FileHandle* input = transfer_reader
        ? transfer_reader->BorrowTransferMember(index, error) : nullptr;
    if (transfer_reader && !input) {
      if (!error) { error = Error(std::errc::io_error); }
      break;
    }
    using Decision = ContentPackageTransferObserver::Decision;
    bool quiet = false;
    bool interrupted = false;
    // Native descriptor handles can have no pathname at all. Preserve the
    // member's actual package-relative name, including for private raw stages.
    std::filesystem::path callback_path;
    if (input) {
      callback_path = packed ? record.package : record.package / member.relative;
    }
    const auto report = [&](uint64_t offset) {
      if (!input || quiet) { return; }
      Decision decision = Decision::kAbort;
      with_observer([&] {
        decision = observer->Report(
            {index, member.size, offset, callback_path, *input, *file});
      });
      if (decision == Decision::kAbort) {
        error = Error(std::errc::operation_canceled);
      } else if (custody && custody->admission_root_->retiring()) {
        error = Error(std::errc::no_such_device);
      }
      quiet = decision == Decision::kQuietCurrentFile;
    };
    report(0);
    for (uint64_t offset = 0; offset != member.size && !error;) {
      if (canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); break; }
      // A retained packed reader checks its actual root on each read. Its
      // complete source-coordinate check runs at admission and before intent.
      if (!packed) {
        error = source.CheckCurrent();
        if (error) {
          break;
        }
      }
      const auto count = size_t(std::min<uint64_t>(buffer.size(), member.size - offset));
      auto part = std::span(buffer).first(count);
      const auto read = source.Read(index, offset, part);
      if (read.error || read.bytes != count) { error = read.error ? read.error : Error(std::errc::io_error); break; }
      if (canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); break; }
      const auto written = file->WriteAllResult(size_t(offset), part);
      transferred += written.bytes;
      if (progress) { progress->fetch_add(written.bytes, std::memory_order_release); }
      if (written.error || written.bytes != count) { error = written.error ? written.error : Error(std::errc::io_error); break; }
      offset += count;
      report(offset);
      if (error) { break; }
      if (transferred >= stop_after_bytes) {
        error = Error(std::errc::operation_canceled);
        interrupted = true;
        break;
      }
    }
    if (!error) { error = file->FlushResult(); }
    if (input) { with_observer([&] { observer->CloseFile(); }); }
    if (interrupted) {
      RetainMutationNamespace(record, *scope);
      return receipt;
    }
  }
  if (!error && canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); }
  if (!error) { error = source.CheckCurrent(); }
  if (error) {
    const auto original = error; prepared.reset(); staged.reset();
    const auto rollback = RollbackStream(record, admission, reserved, package_reserved);
    if (rollback) { error = rollback; RetainMutationNamespace(record, *scope); }
    else { error = original; blocked_.store(false, std::memory_order_release); }
    return receipt;
  }
  auto complete = record; complete.stream_pending = false;
  auto* move = custody && custody->move_ ? &*custody->move_ : nullptr;
  complete.initial_tree = staging_->CaptureInitialContentTree(
      leaf, error, move ? &move->change_times : nullptr);
  if (!error && !SameStreamAuthority(record, complete)) { error = Error(std::errc::state_not_recoverable); }
  if (!error && move) {
    move->published = {complete.target, complete.directory_stage,
                       complete.stage_file, complete.intended, {}};
    for (const auto& member : complete.initial_tree) {
      move->published.members.push_back(member.entry);
    }
  }
  // Private deny-only seam: the complete native tree authentication above ran
  // normally. Tests can only raise cancellation in its completion window.
  if (cancel_after_authentication) { cancel_after_authentication->store(true, std::memory_order_release); }
  const auto encoded = error ? std::vector<uint8_t>{} : wire::Encode(complete, error);
  // Hashing and encoding can be long. They do not constitute durable complete
  // preparation; cancellation must roll back, and source withdrawal must
  // prevent publication.
  if (!error && canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); }
  bool source_refused = false;
  if (!error) {
    error = source.CheckCompleteRead();
    source_refused = bool(error);
  }
  if (!error && canceled && canceled->load(std::memory_order_acquire)) { error = Error(std::errc::operation_canceled); }
  const bool destination_withdrawn =
      !error && custody && custody->admission_root_->retiring();
  if (destination_withdrawn) {
    error = Error(std::errc::no_such_device);
  }
  if (error) {
    const auto original = error; prepared.reset(); staged.reset();
    // A canceled or refused transfer can discard only its authenticated
    // private stage. Destination authentication conflicts remain preserved.
    if (original == std::errc::operation_canceled || destination_withdrawn || source_refused) {
      const auto rollback = RollbackStream(record, admission, reserved, package_reserved);
      if (rollback) { error = rollback; RetainMutationNamespace(record, *scope); }
      else { error = original; blocked_.store(false, std::memory_order_release); }
    } else {
      RetainMutationNamespace(record, *scope);
    }
    return receipt;
  }
  if (custody) {
    custody->key_ = {complete.identity, complete.package, complete.nonce, {}};
  }
  error = AppendRecord(Journal(record.nonce),encoded);
  if (error) { RetainMutationNamespace(record, *scope); return receipt; }
  // Durable complete-tree intent is now the normal publication obligation.
  // Cancellation after this point cannot discard an already prepared commit.
  auto result = Advance(complete, encoded, reserved, package_reserved,
                        std::move(prepared), false, stop_publication, custody);
  result.stream_admitted_durable = true;
  if (result.complete) { blocked_.store(false, std::memory_order_release); }
  return result;
}
std::error_code ContentMutationOwner::RollbackStream(const wire::Record& record,
    std::span<const uint8_t> encoded, const std::shared_ptr<HostStorageRoot>& reserved,
    const std::shared_ptr<HostStorageRoot>& package_reserved) {
  if (!record.streamed || !record.stream_pending || record.identity != wire_identity_) {
    return Error(std::errc::state_not_recoverable);
  }
  std::error_code error;
  const auto current = reserved->CaptureSnapshot(
      record.target,
      record.kind == Kind::kCreatePacked ? 0 : wire::kMaximumMetadataBytes,
      error, true);
  if (!current || current->exists()) { return error ? error : Error(std::errc::state_not_recoverable); }
  error = staging_->DiscardStreamContentDirectory("package-" + record.nonce + ".tmp",
                                                 record.directory_stage, record.initial_tree);
  if (!error && record.kind != Kind::kCreatePacked) {
    error = reserved->DiscardStreamHeaderStage(record.stage, record.stage_file,
                                               record.intended);
  }
  if (!error) {
    const auto done = wire::Done(encoded, error);
    if (!error) {
      error = AppendRecord(Journal(record.nonce, true), done);
    }
  }
  if (!error) {
    reserved->ReleaseContentNamespace(); package_reserved->ReleaseContentNamespace();
    pending_reservations_.erase(record.target); pending_reservations_.erase(record.package);
  }
  return error;
}
ContentMutationOwner::Receipt ContentMutationOwner::Mutate(
    Kind kind, const std::filesystem::path& package,
    std::shared_ptr<const HostStorageSnapshotToken> expected,
    std::span<const uint8_t> bytes, const std::atomic<bool>* cancel,
    std::error_code post_stage_parent_error,
    std::span<const ContentPackageInitialMember> initial,
    unsigned stop_boundary, std::optional<uint64_t> initial_space_ceiling) {
  Receipt receipt;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    receipt.error = Error(std::errc::operation_not_permitted); return receipt;
  }
  std::lock_guard operation(operation_mutex_); Active active(active_);
  auto& error = receipt.error;
  error = CheckCurrent();
  if (!error && active_.load(std::memory_order_acquire) != 1) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (!error && !ready()) { error = Error(std::errc::operation_in_progress); }
  wire::Record record;
  record.identity = wire_identity_; record.kind = kind; record.package = package;
  if (expected) { record.target = expected->relative(); }
  if (error || !expected || expected->root().get() != content_.get() ||
      wire::Target(record).empty() || bytes.size() > wire::kMaximumMetadataBytes ||
      (kind != Kind::kThumbnail && bytes.empty())) {
    if (!error) { error = Error(std::errc::invalid_argument); } return receipt;
  }
  if (cancel && cancel->load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled); return receipt;
  }
  if (!initial.empty()) {
    error=wire::ValidateInitialMembers(initial);
    if (!error && (kind!=Kind::kCreate || expected->exists())) { error=Error(std::errc::invalid_argument); }
    if (error) { return receipt; }
  }
  if (kind == Kind::kCreate) {
    uint64_t bound=uint64_t(bytes.size())*4+uint64_t(expected->bytes().size())*2+(16u << 16);
    for (const auto& member:initial) { bound+=member.bytes.size()+8192+member.relative.native().size(); }
    const auto space=content_->Observe();
    const auto usable=std::min(space.usable_bytes,
        initial_space_ceiling.value_or(UINT64_MAX));
    if (space.error || !space.available || space.read_only || usable<bound) {
      error=space.error ? space.error : Error(space.read_only ? std::errc::read_only_file_system : std::errc::no_space_on_device);
      return receipt;
    }
  }
  const auto records = records_->ListContentMutationFiles(error);
  if (error) { return receipt; }
  const size_t required_records = kind == Kind::kCreate ? 12 : 4;
  if (maximum_records_ < required_records || records.size() > maximum_records_ - required_records) {
    // Refuse finite exhaustion before any stage or Prepared; never admit an
    // intent into the last free slot and strand its required Done marker.
    error = Error(std::errc::no_space_on_device); return receipt;
  }
  for (unsigned attempt = 0; attempt != 8 && !wire::ValidNonce(record.nonce); ++attempt) {
    record.nonce = Nonce();
  }
  if (!wire::ValidNonce(record.nonce)) {
    error = Error(std::errc::io_error);
    return receipt;
  }
  auto scope = ReserveMutationNamespace(record, *expected, error);
  if (!scope) { return receipt; }
  const auto& current = scope->before;
  auto& reserved = scope->metadata;
  auto& package_reservation = scope->package;
  std::shared_ptr<HostStorageRoot> staged_directory;
  receipt.nonce = record.nonce;
  std::vector<uint8_t> preparation;
  auto abort_preparation = [&] {
    wire::Preparation plan; std::error_code parse;
    if (preparation.empty() || !wire::DecodePreparation(preparation,plan,parse)) {
      if (parse) { error = parse; } RetainMutationNamespace(record, *scope); return;
    }
    const auto original = error;
    const auto aborted = AbortPreparation(plan,preparation,reserved,package_reservation);
    if (aborted) { error = aborted; RetainMutationNamespace(record, *scope); }
    else {
      error = original; receipt.aborted_before_publication = true;
      receipt.preserved_artifacts = preserved_artifacts_;
      blocked_.store(false,std::memory_order_release);
    }
  };
  if (kind == Kind::kCreate) {
    error = BeginPreparation(record, *scope, bytes, preparation);
    if (error) { return receipt; }
    if (stop_boundary == 5) { error = Error(std::errc::operation_canceled); return receipt; }
    const auto leaf = "package-" + record.nonce + ".tmp";
    error = staging_->Create(leaf, true);
    if (!error && stop_boundary == 8) { error = Error(std::errc::operation_canceled); return receipt; }
    if (!error) { staged_directory = staging_->Subroot(leaf, false, error); }
    if (staged_directory) {
      record.directory_stage = staged_directory->IntentRootIdentity(error).directory;
      for (const auto& member:initial) {
        if (error) { break; }
        if (cancel && cancel->load(std::memory_order_acquire)) {
          error=Error(std::errc::operation_canceled); break;
        }
        if (member.directory) { error=staged_directory->Create(member.relative,true); }
        else {
          const auto written=staged_directory->WriteNewFile(member.relative,member.bytes,true,cancel);
          error=written.error;
          if (!error && written.bytes!=member.bytes.size()) { error=Error(std::errc::io_error); }
        }
        // A stop seam follows real filesystem creation/write, with only the
        // durable preparation plan available on restart.
        if (!error && stop_boundary==4) { error=Error(std::errc::operation_canceled); return receipt; }
        if (!error && stop_boundary==7) { error=Error(std::errc::operation_canceled); }
      }
      if (!error && !initial.empty()) {
        record.initial_tree=staging_->CaptureInitialContentTree(leaf,error);
        if (!error && record.initial_tree.size()!=initial.size()+1) { error=Error(std::errc::state_not_recoverable); }
        std::map<std::filesystem::path,const ContentPackageInitialMember*> intended;
        for (const auto& member:initial) { intended.emplace(member.relative,&member); }
        for (const auto& row:record.initial_tree) {
          if (error || row.entry.relative.empty()) { continue; }
          const auto found=intended.find(row.entry.relative);
          if (found==intended.end() || row.entry.directory!=found->second->directory) {
            error=Error(std::errc::state_not_recoverable); break;
          }
          if (!row.entry.directory && (row.entry.bytes!=found->second->bytes.size() ||
              row.digest!=wire::Digest(found->second->bytes,error))) {
            if (!error) { error=Error(std::errc::state_not_recoverable); } break;
          }
        }
      }
      if (!error) { error = staging_->FlushDirectory(); }
    }
    if (error || !staged_directory) {
      staged_directory.reset(); abort_preparation(); return receipt;
    }
  } else {
    // The package I/O reservation is already active. Reopen through its
    // retained view so only this actual permit is inherited; the unreserved
    // root correctly refuses the same path, as it must for foreign callers.
    auto directory = package_reservation->Subroot(package, false, error);
    if (!directory) { scope->Release(); return receipt; }
  }
  auto prepared = SnapshotPublisher::PrepareInternal(
      *recovery_, current, bytes, cancel, record.nonce, post_stage_parent_error);
  if (prepared->receipt().error) {
    receipt.metadata = prepared->receipt(); error = receipt.metadata.error;
    if (kind == Kind::kCreate) {
      prepared.reset(); staged_directory.reset(); abort_preparation(); return receipt;
    }
    if (staged_directory || receipt.metadata.stage_created || receipt.metadata.recovery_created) {
      // Retain uncertain, unrecorded staging. It is not a completed operation
      // and cannot be recovered by guessing intended bytes after the fact.
      RetainMutationNamespace(record, *scope);
    } else { scope->Release(); }
    return receipt;
  }
  if (kind == Kind::kCreate && stop_boundary == 6) { error = Error(std::errc::operation_canceled); return receipt; }
  record.before_exists = current->exists();
  record.before_file = current->exists() ? current->info().file_id : 0;
  record.before.assign(current->bytes().begin(), current->bytes().end());
  record.intended.assign(prepared->intended().begin(), prepared->intended().end());
  record.stage = prepared->receipt().stage;
  record.stage_file = prepared->stage_info().file_id;
  record.recovery = prepared->receipt().recovery;
  if (record.before_exists) { record.recovery_file = prepared->recovery_->info().file_id; }
  const auto encoded = wire::Encode(record, error);
  if (!error && kind == Kind::kCreate && cancel && cancel->load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled);
    prepared.reset(); staged_directory.reset(); abort_preparation(); return receipt;
  }
  if (!error) {
    error = AppendRecord(Journal(record.nonce), encoded);
  }
  if (error) {
    // A short journal may exist. Never release a namespace with uncertain
    // durable multi-file obligations or delete the only exact raw backup.
    RetainMutationNamespace(record, *scope);
    return receipt;
  }
  // Cancellation after durable Prepared cannot erase its recovery obligation.
  // Finish this transaction; subsequent admission observes cancellation normally.
  // The private stop seam follows genuine durable preparation, never invents IO.
  if (stop_boundary==1) {
    receipt.prepared_durable=true;
    receipt.error=Error(std::errc::operation_canceled);
    RetainMutationNamespace(record, *scope);
    return receipt;
  }
  auto result = Advance(record, encoded, std::move(reserved), std::move(package_reservation),
                        std::move(prepared), false,stop_boundary);
  if (result.complete) { blocked_.store(false,std::memory_order_release); }
  return result;
}
ContentMutationOwner::Receipt ContentMutationOwner::Advance(
    const wire::Record& record, std::span<const uint8_t> encoded,
    std::shared_ptr<HostStorageRoot> reserved,
    std::shared_ptr<HostStorageRoot> package_reserved,
    std::unique_ptr<PreparedSnapshotPublication> prepared, bool recovery,
    unsigned stop_boundary, StreamPublicationCustody* custody) {
  Receipt receipt;
  receipt.nonce = record.nonce; receipt.prepared_durable = true;
  receipt.observed = recovery;
  auto& error = receipt.error;
  if (record.kind == Kind::kCreatePacked) {
    auto staged =
        staging_->Subroot("package-" + record.nonce + ".tmp", false, error);
    if (staged && stop_boundary == 2) {
      error = Error(std::errc::operation_canceled);
    }
    if (staged && !error) {
      const auto result = package_reserved->CommitPackedContent(
          *reserved, *staged, record.package, record.initial_tree, true,
          receipt.packed_file_published);
      error = result.error;
      receipt.durable = result.durable;
    }
  } else {
    if (!record.initial_tree.empty()) {
      auto final = package_reserved->Subroot(record.package, false, error);
      HostStorageDurableObservation observed;
      if (final) {
        observed = package_reserved->ObserveInitialContentDirectory(
            record.package, record.directory_stage, record.initial_tree);
      } else if (error == std::errc::no_such_file_or_directory) {
        error.clear();
        observed = staging_->ObserveInitialContentDirectory(
            "package-" + record.nonce + ".tmp", record.directory_stage,
            record.initial_tree);
      }
      if (!error) {
        error = observed.error;
      }
      if (!error && (!observed.matched || !observed.durable)) {
        error = Error(std::errc::io_error);
      }
    }
    // The exact retained backup remains part of the completed transaction even
    // when the target already contains the intended inode after a restart.
    if (!error && record.before_exists) {
      const auto backup = recovery_->root()->CaptureSnapshot(
          record.recovery, wire::kMaximumMetadataBytes, error);
      if (!error && (!backup || !backup->exists() ||
                     backup->info().file_id != record.recovery_file ||
                     !Equal(backup->bytes(), record.before))) {
        error = Error(std::errc::state_not_recoverable);
      }
    }
    auto current =
        error ? nullptr
              : reserved->CaptureSnapshot(
                    record.target, wire::kMaximumMetadataBytes, error, true);
    const bool after = current && current->exists() &&
                       current->info().file_id == record.stage_file &&
                       Equal(current->bytes(), record.intended);
    if (!error && after) {
      const auto observed = reserved->ObserveIntentSnapshot(*current);
      error = observed.error;
      receipt.durable = observed.durable;
    } else if (!error && current && current->exists() == record.before_exists &&
               (!record.before_exists ||
                (current->info().file_id == record.before_file &&
                 Equal(current->bytes(), record.before)))) {
      if (!prepared) {
        prepared = std::make_unique<PreparedSnapshotPublication>();
        prepared->receipt_.expected = current;
        prepared->receipt_.stage = record.stage;
        prepared->receipt_.recovery = record.recovery;
        prepared->intended_ = record.intended;
        prepared->stage_ = reserved->RecoverContentSnapshotStage(
            record.stage, record.stage_file, record.intended, error);
        if (!error && record.before_exists) {
          prepared->recovery_ = recovery_->root()->CaptureSnapshot(
              record.recovery, wire::kMaximumMetadataBytes, error);
          if (!error &&
              (!prepared->recovery_->exists() ||
               prepared->recovery_->info().file_id != record.recovery_file ||
               !Equal(prepared->recovery_->bytes(), record.before))) {
            error = Error(std::errc::state_not_recoverable);
          }
        }
      }
      if (!error) {
        receipt.metadata = SnapshotPublisher::Commit(*prepared);
        error = receipt.metadata.error;
        receipt.metadata_published = receipt.metadata.published;
        receipt.durable = receipt.metadata.durable;
      }
    } else if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    if (!error && stop_boundary == 2) {
      error = Error(std::errc::operation_canceled);
    }
    if (!error && record.kind == Kind::kCreate) {
      auto final = package_reserved->Subroot(record.package, false, error);
      if (final) {
        const auto observed =
            record.initial_tree.empty()
                ? package_reserved->ObserveContentDirectory(
                      record.package, record.directory_stage)
                : package_reserved->ObserveInitialContentDirectory(
                      record.package, record.directory_stage,
                      record.initial_tree);
        error = observed.error;
        receipt.durable = receipt.durable && observed.durable;
      } else if (error == std::errc::no_such_file_or_directory) {
        auto staged =
            staging_->Subroot("package-" + record.nonce + ".tmp", false, error);
        if (staged) {
          error = record.initial_tree.empty()
                      ? package_reserved->PublishContentDirectory(
                            *staged, record.directory_stage, record.package,
                            receipt.directory_published)
                      : package_reserved->PublishInitialContentDirectory(
                            *staged, record.directory_stage, record.package,
                            receipt.directory_published, record.initial_tree);
        }
      }
    }
  }
  if (!error && stop_boundary==3) { error=Error(std::errc::operation_canceled); }
  if (!error && receipt.durable) {
    const auto done = wire::Done(encoded, error);
    if (!error && custody) {
      custody->key_.done_digest = wire::Digest(done, error);
    }
    if (!error) {
      error = AppendRecord(Journal(record.nonce, true), done);
    }
  }
  receipt.complete = !error && receipt.durable;
  if (receipt.complete) {
    if (custody) {
      HoldStreamPublication(*custody, std::move(package_reserved),
                            std::move(reserved));
    } else {
      reserved->ReleaseContentNamespace();
      if (package_reserved) {
        package_reserved->ReleaseContentNamespace();
      }
    }
    pending_reservations_.erase(record.target);
    pending_reservations_.erase(record.package);
  } else {
    blocked_.store(true, std::memory_order_release);
    pending_reservations_[record.target] = {record.nonce, std::move(reserved)};
    if (package_reserved) { pending_reservations_[record.package] = {record.nonce, std::move(package_reserved)}; }
  }
  return receipt;
}
std::vector<uint8_t> ContentMutationOwner::CacheImportMarker(uint64_t file) const {
  std::vector<uint8_t> marker{'X', 'C', 'M', 'C', 'A', 'C', 'H', '1'};
  marker.insert(marker.end(), wire_identity_.uuid.begin(), wire_identity_.uuid.end());
  Number(marker, wire_identity_.epoch);
  Number(marker, wire_identity_.content_directory);
  Number(marker, wire_identity_.device);
  Number(marker, file);
  return marker;
}

HostStorageRoot::ReplaceResult ContentMutationOwner::PublishNamedCacheImport(
    const HostStorageRoot& cache, const std::filesystem::path& leaf,
    const FileHandle& input, const RetainedFileMetadata& metadata,
    const std::function<std::error_code(FileHandle&)>& write,
    const std::atomic<bool>* canceled, bool& recovery_pending) {
  HostStorageRoot::ReplaceResult result;
  recovery_pending = false;
  if (global_critical_region::is_held_by_current_thread()) {
    result.error = Error(std::errc::operation_not_permitted);
    return result;
  }
  std::unique_lock operation(operation_mutex_, std::try_to_lock);
  if (!operation.owns_lock() || !idle()) {
    result.error = Error(std::errc::device_or_resource_busy);
    return result;
  }
  Active active(active_);
  result.error = CheckCurrent();
  if (!result.error) { result.error = staging_->CheckContentPreparationPeer(cache); }
  if (result.error) { return result; }
  if (leaf.empty() || leaf.has_parent_path() || leaf == "." || leaf == ".." ||
      !write) {
    result.error = Error(std::errc::invalid_argument);
    return result;
  }
  const auto name = "cache-import-" + Nonce() + ".stage";
  auto stage = staging_->OpenFile(name, FileAccess::kFileWriteData,
                                  result.error, true);
  if (!stage) { return result; }
  const auto info = stage->QueryInfo(result.error);
  if (info) {
    result.error = staging_->MarkCacheImportStage(*stage, CacheImportMarker(info->file_id));
  } else if (!result.error) {
    result.error = Error(std::errc::io_error);
  }
  if (!result.error) { result.error = write(*stage); }
  if (!result.error) { result.error = stage->FlushResult(); }
  if (!result.error) { result.error = CheckRetainedFileContents(input, metadata); }
  if (!result.error && canceled && canceled->load(std::memory_order_acquire)) {
    result.error = Error(std::errc::operation_canceled);
  }
  if (!result.error) {
    result.error = staging_->RenameTo(cache, name, leaf, false,
        stage->storage_lease(), nullptr,
        HostStorageRoot::RenameDestinationPolicy::kGuestAsciiFolded);
  }
  if (result.error) {
    const auto removed = staging_->RemoveRetainedFile(name, stage->storage_lease());
    recovery_pending = bool(removed ? removed : staging_->FlushDirectory());
    return result;
  }
  result.published = true;
  result.error = cache.FlushDirectory();
  if (!result.error) { result.error = staging_->FlushDirectory(); }
  result.durable = !result.error;
  recovery_pending = !result.durable;
  return result;
}

std::error_code ContentMutationOwner::RecoverLocked() {
  auto error = CheckCurrent();
  if (error) { return error; }
  // Existing in-process permits stay active across recovery. A failed read or
  // malformed journal never creates a window for raw VFS/package admission.
  const auto names = records_->ListContentMutationFiles(error);
  if (error) { return error; }
  std::set<std::filesystem::path> present(names.begin(), names.end());
  std::map<std::filesystem::path, uint64_t> known_directories;
  preserved_artifacts_.clear();
  error = RecoverPreparations(names,present,known_directories);
  if (error) { return error; }
  for (const auto& name : names) {
    if (!name.string().ends_with(".stream")) { continue; }
    const auto token = records_->CaptureSnapshot(name, wire::kMaximumRecordBytes, error);
    wire::Record record;
    if (!token || !wire::Decode(token->bytes(), record, error)) { return error; }
    if (!record.streamed || !record.stream_pending || name != StreamJournal(record.nonce) ||
        record.identity.uuid != wire_identity_.uuid || record.identity.source != wire_identity_.source ||
        record.identity.device != wire_identity_.device ||
        record.identity.content_directory != wire_identity_.content_directory ||
        record.identity.epoch > wire_identity_.epoch) { return Error(std::errc::state_not_recoverable); }
    if (present.contains(Journal(record.nonce))) { continue; }
    if (present.contains(Journal(record.nonce, true))) {
      const auto done = records_->CaptureSnapshot(Journal(record.nonce, true), 256, error);
      if (!done || !wire::CheckDone(done->bytes(), token->bytes(), error)) { return error; }
      const auto observed = records_->ObserveIntentSnapshot(*done);
      if (observed.error || !observed.durable) { return observed.error ? observed.error : Error(std::errc::io_error); }
      for (const auto& slot : {record.target, record.package}) {
        const auto old = pending_reservations_.find(slot);
        if (old != pending_reservations_.end() && old->second.nonce == record.nonce) {
          old->second.view->ReleaseContentNamespace(); pending_reservations_.erase(old);
        }
      }
      continue;
    }
    if (record.identity != wire_identity_) { return Error(std::errc::state_not_recoverable); }
    std::shared_ptr<HostStorageRoot> reserved, package_reserved;
    if (const auto old = pending_reservations_.find(record.target);
        old != pending_reservations_.end() && old->second.nonce == record.nonce) { reserved = old->second.view; }
    if (const auto old = pending_reservations_.find(record.package);
        old != pending_reservations_.end() && old->second.nonce == record.nonce) { package_reserved = old->second.view; }
    if (!reserved) {
      const bool packed = record.kind == Kind::kCreatePacked;
      reserved = content_->ReserveContentNamespace(record.target, {}, packed,
                                                   error, packed);
    }
    if (!reserved) { return error; }
    if (!package_reserved) { package_reserved = content_->ReserveContentNamespace(record.package, {}, true, error); }
    if (!package_reserved) { pending_reservations_[record.target] = {record.nonce, reserved}; return error; }
    pending_reservations_[record.target] = {record.nonce, reserved};
    pending_reservations_[record.package] = {record.nonce, package_reserved};
    error = RollbackStream(record, token->bytes(), reserved, package_reserved);
    if (error) { return error; }
  }
  for (const auto& name : names) {
    const auto text = name.string();
    if (text == "owner.v1" || text.ends_with(".stream") || text.ends_with(".plan") ||
        text.ends_with(".abort") || text.ends_with(".keep0") || text.ends_with(".keep1") ||
        text.find(".partial-") != std::string::npos) { continue; }
    if (text.ends_with(".done") || text.ends_with(".retire")) {
      if (!present.contains(Journal(text.substr(8, 32))) &&
          !(text.ends_with(".done") && present.contains(StreamJournal(text.substr(8, 32))))) {
        return Error(std::errc::bad_message);
      }
      continue;
    }
    const auto intent = records_->CaptureSnapshot(name,
        std::max(wire::kMaximumRecordBytes, package_wire::kMaximumRecordBytes), error);
    if (!intent) { return error; }
    constexpr std::string_view package_magic = "XCPKG03\n";
    if (intent->bytes().size() >= package_magic.size() &&
        std::equal(package_magic.begin(), package_magic.end(), intent->bytes().begin())) {
      package_wire::Record package;
      if (!package_wire::Decode(intent->bytes(), package, error)) { return error; }
      if (name != Journal(package.nonce)) { return Error(std::errc::bad_message); }
      error = RecoverPackageIntent(package, intent->bytes(), present, known_directories);
      if (error) { return error; }
      continue;
    }
    if (present.contains("content-" + text.substr(8, 32) + ".retire")) {
      return Error(std::errc::bad_message);
    }
    wire::Record record;
    if (!intent || !wire::Decode(intent->bytes(), record, error)) { return error; }
    if (name != Journal(record.nonce) || record.identity.uuid != wire_identity_.uuid ||
        record.identity.source != wire_identity_.source || record.identity.device != wire_identity_.device ||
        record.identity.content_directory != wire_identity_.content_directory ||
        record.identity.epoch > wire_identity_.epoch) { return Error(std::errc::state_not_recoverable); }
    if (record.stream_pending) { return Error(std::errc::bad_message); }
    if (record.streamed) {
      const auto admitted = records_->CaptureSnapshot(StreamJournal(record.nonce), wire::kMaximumRecordBytes, error);
      wire::Record admission;
      if (!admitted || !admitted->exists() || !wire::Decode(admitted->bytes(), admission, error) ||
          !SameStreamAuthority(admission, record)) {
        return error ? error : Error(std::errc::state_not_recoverable);
      }
    }
    if (record.kind == Kind::kCreate || record.kind == Kind::kCreatePacked) {
      known_directories.emplace("package-" + record.nonce + ".tmp", record.directory_stage);
    }
    const auto done_name = Journal(record.nonce, true);
    if (present.contains(done_name)) {
      const auto done = records_->CaptureSnapshot(done_name, 256, error);
      if (!done || !wire::CheckDone(done->bytes(), intent->bytes(), error)) { return error; }
      const auto observed = records_->ObserveIntentSnapshot(*done);
      if (observed.error || !observed.durable) {
        return observed.error ? observed.error : Error(std::errc::io_error);
      }
      for (const auto& slot : {record.target, record.package}) {
        const auto pending = pending_reservations_.find(slot);
        if (pending != pending_reservations_.end()) {
          if (pending->second.nonce != record.nonce) { continue; }
          pending->second.view->ReleaseContentNamespace();
          pending_reservations_.erase(pending);
        }
      }
      continue;
    }
    if (record.identity.epoch != wire_identity_.epoch) { return Error(std::errc::state_not_recoverable); }
    std::shared_ptr<HostStorageRoot> package_reserved, reserved;
    if (const auto old = pending_reservations_.find(record.package);
        old != pending_reservations_.end() && old->second.nonce == record.nonce) {
      package_reserved = old->second.view;
    }
    if (const auto old = pending_reservations_.find(record.target);
        old != pending_reservations_.end() && old->second.nonce == record.nonce) {
      reserved = old->second.view;
    }
    if (record.kind == Kind::kCreatePacked) {
      if (!reserved) {
        reserved = content_->ReserveContentNamespace(record.target, {}, true,
                                                     error, true);
        if (!reserved) {
          return error;
        }
      }
      if (!package_reserved) {
        auto current = content_->CaptureContentTree(record.package, error);
        std::optional<FileHandleInfo> info;
        if (current && !error && current->top_info().regular) {
          info = current->top_info();
        } else if (error == std::errc::no_such_file_or_directory) {
          error.clear();
        } else if (!error) {
          error = Error(std::errc::state_not_recoverable);
        }
        if (!error) {
          package_reserved = content_->ReserveContentNamespace(
              record.package, info, true, error);
        }
        if (!package_reserved) {
          pending_reservations_[record.target] = {record.nonce, reserved};
          return error;
        }
      }
      const auto result = Advance(record, intent->bytes(), std::move(reserved),
                                  std::move(package_reserved), {}, true);
      if (result.error) {
        return result.error;
      }
      continue;
    }
    if (record.kind != Kind::kCreate && !package_reserved) {
      package_reserved = content_->ReserveContentIo(record.package, error);
      if (!package_reserved) { return error; }
    }
    auto current = (reserved ? reserved : package_reserved ? package_reserved : content_)->CaptureSnapshot(
        record.target, wire::kMaximumMetadataBytes, error, true);
    if (!current) {
      if (package_reserved) { pending_reservations_[record.package] = {record.nonce, package_reserved}; }
      return error;
    }
    if (!reserved) {
      std::optional<FileHandleInfo> info;
      if (current->exists()) { info = current->info(); }
      reserved = (package_reserved ? package_reserved : content_)->ReserveContentNamespace(
          record.target, info, false, error);
    }
    if (!reserved) {
      if (package_reserved) { pending_reservations_[record.package] = {record.nonce, package_reserved}; }
      return error;
    }
    if (record.kind == Kind::kCreate && !package_reserved) {
      std::optional<FileHandleInfo> directory_info;
      auto final = content_->Subroot(record.package, false, error);
      if (final) {
        const auto id = final->IntentRootIdentity(error);
        directory_info = FileHandleInfo{0, 1, true, false, id.filesystem, id.directory};
      } else if (error == std::errc::no_such_file_or_directory) { error.clear(); }
      if (!error) {
        package_reserved = content_->ReserveContentNamespace(record.package, directory_info, true, error);
      }
      if (!package_reserved) {
        pending_reservations_[record.target] = {record.nonce, std::move(reserved)};
        return error;
      }
    }
    const auto result = Advance(record, intent->bytes(), std::move(reserved),
                                std::move(package_reserved), {}, true);
    if (result.error) { return result.error; }
  }
  const auto staged = staging_->ListContentStageDirectories(error);
  if (error) { return error; }
  for (const auto& [leaf, directory] : staged) {
    if (HostStorageRoot::IsCacheImportStage(leaf.string())) {
      error = staging_->RecoverCacheImportStage(leaf, directory, CacheImportMarker(directory));
      if (error) { return error; }
      continue;
    }
    const auto found = known_directories.find(leaf);
    if (found == known_directories.end() || found->second != directory) {
      // Legacy private setup has no payload ownership proof. Record an exact
      // observation and preserve it opaquely; it may never become a package.
      const auto text = leaf.string();
      if (!text.starts_with("package-") || text.size() != 44) { return Error(std::errc::state_not_recoverable); }
      const auto nonce = text.substr(8,32);
      if (present.contains(Journal(nonce)) || present.contains(StreamJournal(nonce)) ||
          present.contains(PreparationJournal(nonce))) { return Error(std::errc::state_not_recoverable); }
      const auto claimed = RetainedInitialStageDirectory(nonce);
      if (claimed && claimed != directory) {
        return Error(std::errc::state_not_recoverable);
      }
      wire::Preservation ticket{wire_identity_,nonce,false,directory,true,leaf,{}};
      error = PreserveArtifact(ticket,staging_);
      if (error) { return error; }
      known_directories.emplace(wire::PreservationDestination(ticket), directory);
    }
  }
  // A failed append can leave no canonical plan. Once the exact private
  // inode is durably preserved, only that aborted claimant's permits retire.
  // The canonical plan and intent paths above reconcile their own permits.
  for (auto entry = pending_reservations_.begin();
       entry != pending_reservations_.end();) {
    const auto& pending = entry->second;
    if (!pending.initial_stage_directory ||
        present.contains(PreparationJournal(pending.nonce)) ||
        present.contains(Journal(pending.nonce)) ||
        present.contains(StreamJournal(pending.nonce))) {
      ++entry;
      continue;
    }
    wire::Preservation ticket{wire_identity_, pending.nonce, false,
                              pending.initial_stage_directory, true, {}, {}};
    const auto artifact = known_directories.find(
        wire::PreservationDestination(ticket));
    if (artifact == known_directories.end() ||
        artifact->second != pending.initial_stage_directory) {
      ++entry;
      continue;
    }
    pending.view->ReleaseContentNamespace();
    entry = pending_reservations_.erase(entry);
  }
  if (std::ranges::any_of(pending_reservations_, [&](const auto& row) {
        return !deferred_moves_.contains(row.second.nonce);
      })) {
    return Error(std::errc::state_not_recoverable);
  }
  return {};
}
std::error_code ContentMutationOwner::Recover() {
  if (xe::global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_not_permitted); }
  std::lock_guard operation(operation_mutex_);
  if (initial_create_live_.load(std::memory_order_acquire) ||
      transfer_callback_live_) {
    return Error(std::errc::device_or_resource_busy);
  }
  Active active(active_);
  blocked_.store(true, std::memory_order_release);
  const auto error = RecoverLocked();
  blocked_.store(bool(error), std::memory_order_release);
  return error;
}

void ContentMutationOwner::ForgetMoveRetirement(const std::string& nonce) {
  if (deferred_moves_.erase(nonce)) {
    pending_move_.store(!deferred_moves_.empty(), std::memory_order_release);
  }
}

std::error_code ContentMutationOwner::ResumeMoveRetirements(
    ContentMutationOwner& destination,
    const std::shared_ptr<const HostStorageRoot>& destination_root) try {
  if (global_critical_region::is_held_by_current_thread() ||
      &destination == this || !destination_root) {
    return Error(std::errc::invalid_argument);
  }
  std::vector<std::pair<std::string, StreamPublicationKey>> matching;
  {
    std::lock_guard lock(operation_mutex_);
    if (transfer_callback_live_) {
      return Error(std::errc::device_or_resource_busy);
    }
    for (const auto& [nonce, key] : deferred_moves_) {
      if (key.identity == destination.wire_identity_) {
        matching.emplace_back(nonce, key);
      }
    }
  }
  std::error_code first_error;
  for (const auto& [nonce, key] : matching) {
    std::error_code error;
    // The destination may independently be a source for another Move.
    // Reacquire its durable custody without holding the source mutex.
    const auto peer = destination.ReobserveStreamPublication(
        key, destination_root, error);
    if (!peer) {
      if (!first_error) {
        first_error = error ? error : Error(std::errc::state_not_recoverable);
      }
      continue;
    }
    std::lock_guard lock(operation_mutex_);
    if (transfer_callback_live_) {
      return Error(std::errc::device_or_resource_busy);
    }
    if (const auto found = deferred_moves_.find(nonce);
        found == deferred_moves_.end() || found->second != key) {
      continue;
    }
    Active active(active_);
    error = CheckCurrent();
    if (error) { return error; }
    const auto intent = records_->CaptureSnapshot(
        Journal(nonce), package_wire::kMaximumRecordBytes, error);
    package_wire::Record record;
    if (!intent || !intent->exists() ||
        !package_wire::Decode(intent->bytes(), record, error) ||
        record.nonce != nonce || record.identity != wire_identity_ ||
        record.package != key.package || !record.move_destination ||
        record.move_destination->identity != key.identity ||
        record.move_destination->nonce != key.nonce ||
        record.move_destination->done_digest != key.done_digest) {
      return error ? error : Error(std::errc::state_not_recoverable);
    }
    const auto names = records_->ListContentMutationFiles(error);
    if (error) { return error; }
    const std::set<std::filesystem::path> present(names.begin(), names.end());
    std::map<std::filesystem::path, uint64_t> known_directories;
    error = RecoverPackageIntent(record, intent->bytes(), present,
                                 known_directories, peer.get());
    if (error && !first_error) { first_error = error; }
  }
  return first_error;
} catch (const std::bad_alloc&) {
  return Error(std::errc::not_enough_memory);
}

ContentMutationOwner::FlushReservation::~FlushReservation() {
  view_->ReleaseContentNamespace();
  owner_->active_.fetch_sub(1, std::memory_order_acq_rel);
}
std::unique_ptr<ContentMutationOwner::FlushReservation> ContentMutationOwner::BeginFlush(
    const std::filesystem::path& package, std::error_code& error) {
  if (xe::global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted); return {};
  }
  std::lock_guard operation(operation_mutex_);
  if (!wire::ValidPackage(package) || !idle()) {
    error = Error(std::errc::device_or_resource_busy); return {};
  }
  error = CheckCurrent();
  if (error) { return {}; }
  auto view = content_->ReserveContentIo(package, error);
  if (!view) { return {}; }
  active_.fetch_add(1, std::memory_order_acq_rel);
  return std::unique_ptr<FlushReservation>(new FlushReservation(
      shared_from_this(), std::move(view), package));
}
std::error_code ContentMutationOwner::Flush(
    FlushReservation& reservation, const std::filesystem::path& header) {
  if (xe::global_critical_region::is_held_by_current_thread()) { return Error(std::errc::operation_not_permitted); }
  std::lock_guard operation(operation_mutex_);
  if (!ready() || reservation.owner_.get() != this) {
    return Error(std::errc::operation_in_progress);
  }
  auto error = CheckCurrent();
  wire::Record slot; slot.kind = Kind::kHeader;
  slot.package = reservation.package_; slot.target = header;
  if (!error && wire::Target(slot).empty()) { error = Error(std::errc::invalid_argument); }
  if (!error) { error = reservation.view_->FlushTree(reservation.package_); }
  if (!error) {
    const auto metadata = content_->CaptureSnapshot(header, wire::kMaximumMetadataBytes, error, true);
    if (!metadata && error == std::errc::no_such_file_or_directory) {
      error.clear();
    } else if (!error && metadata->exists()) {
      const auto observed = content_->ObserveIntentSnapshot(*metadata);
      error = observed.error;
      if (!error && !observed.durable) { error = Error(std::errc::io_error); }
    }
  }
  if (!error) {
    error = content_->FlushDirectory(header.parent_path());
    if (error == std::errc::no_such_file_or_directory) { error.clear(); }
  }
  if (!error) { error = CheckCurrent(); }
  return error;
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::Delete(
    std::unique_ptr<HostStorageContentTree> expected,
    std::shared_ptr<const HostStorageSnapshotToken> header,
    const std::atomic<bool>* canceled) {
  return DeleteInternal(std::move(expected), std::move(header), canceled, false);
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::RetireTransferredFolder(
    FolderTransferSource& source, const StreamPublicationCustody& destination,
    const std::atomic<bool>* canceled, bool stop_after_prepared,
    bool stop_after_retire) {
  PackageReceipt receipt;
  if (source.owner_.get() != this || !source.tree_ || !source.transfer_ ||
      destination.transfer_.lock() != source.transfer_) {
    receipt.error = Error(std::errc::permission_denied);
    return receipt;
  }
  if ((receipt.error = source.CheckCompleteRead())) { return receipt; }
  return DeleteRetainedInternal(source.tree_, source.header_, canceled,
      stop_after_prepared, stop_after_retire, package_wire::Kind::kDelete,
      PackageBoundary::kNone, false, nullptr, &destination, &source);
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::Truncate(
    std::unique_ptr<HostStorageContentTree> expected,
    std::shared_ptr<const HostStorageSnapshotToken> header,
    const std::atomic<bool>* canceled) {
  return DeleteInternal(std::move(expected), std::move(header), canceled,
                        false, false, package_wire::Kind::kTruncate);
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::DeleteInternal(
    std::unique_ptr<HostStorageContentTree> expected,
    std::shared_ptr<const HostStorageSnapshotToken> header,
    const std::atomic<bool>* canceled, bool stop_after_prepared,
    bool stop_after_retire, package_wire::Kind kind, PackageBoundary boundary) {
  return DeleteRetainedInternal(expected, std::move(header), canceled,
      stop_after_prepared, stop_after_retire, kind, boundary, false);
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::DeleteRetainedInternal(
    std::unique_ptr<HostStorageContentTree>& expected,
    std::shared_ptr<const HostStorageSnapshotToken> header,
    const std::atomic<bool>* canceled, bool stop_after_prepared,
    bool stop_after_retire, package_wire::Kind kind, PackageBoundary boundary, bool retain_outcome,
    PackageReceipt* retained_progress,
    const StreamPublicationCustody* move_destination,
    FolderTransferSource* move_source) {
  PackageReceipt receipt;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    receipt.error = Error(std::errc::operation_not_permitted); return receipt;
  }
  std::lock_guard lock(operation_mutex_); Active active(active_);
  auto& error = receipt.error;
  error = CheckCurrent();
  const uint64_t expected_active = move_source ? 2 : 1;
  if (!error && (!ready() ||
                 active_.load(std::memory_order_acquire) != expected_active)) {
    error = Error(std::errc::device_or_resource_busy);
  }
  package_wire::Record record;
  record.identity = wire_identity_; record.kind = kind;
  if (kind != package_wire::Kind::kDelete && kind != package_wire::Kind::kTruncate) {
    error = Error(std::errc::operation_not_supported);
  }
  if (!error && (!expected || expected->identity().get() != identity_.get() ||
      !header || header->root().get() !=
                     (move_source ? move_source->header_view_.get()
                                  : content_.get()))) {
    error = Error(std::errc::permission_denied);
  }
  if (!error && expected->admission_retired()) { error = Error(std::errc::no_such_device); }
  if (error) { return receipt; }
  record.package = expected->relative(); record.before = expected->entries();
  if (move_destination) {
    const auto& peer = move_destination->key();
    if (kind != package_wire::Kind::kDelete || peer.package != record.package ||
        peer.identity.uuid == wire_identity_.uuid ||
        peer.identity.source == wire_identity_.source ||
        peer.identity.device == wire_identity_.device) {
      error = Error(std::errc::invalid_argument);
      return receipt;
    }
    if ((error = move_destination->CheckCurrent(peer))) { return receipt; }
    record.move_destination = {peer.identity, peer.nonce, peer.done_digest,
                               expected->FileChangeTimes()};
  }
  if (kind == package_wire::Kind::kTruncate) {
    if (record.before.empty() || !record.before.front().directory) {
      error = Error(std::errc::operation_not_supported); return receipt;
    }
    for (const auto& entry : record.before) {
      if (entry.relative.empty() || entry.relative.has_parent_path()) { continue; }
      auto name = entry.relative.string();
      for (auto& c : name) { if (c >= 'A' && c <= 'Z') { c += 'a' - 'A'; } }
      if (name != "__thumbnail.png") { continue; }
      if (entry.directory) { error = Error(std::errc::operation_not_supported); return receipt; }
      record.preserved_leaf = entry.relative;
    }
  }
  record.header_target = header->relative();
  record.header_exists = header->exists();
  record.header_file = header->exists() ? header->info().file_id : 0;
  record.header.assign(header->bytes().begin(), header->bytes().end());
  // Validate package/semantic Header before any private staging or public IO.
  wire::Record semantic;
  semantic.package = record.package; semantic.target = record.header_target;
  semantic.kind = wire::Kind::kHeader;
  if (wire::Target(semantic).empty()) {
    error = Error(std::errc::invalid_argument); return receipt;
  }
  if (canceled && canceled->load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled); return receipt;
  }
  const auto names = records_->ListContentMutationFiles(error);
  if (!error && (maximum_records_ < 6 || names.size() > maximum_records_ - 6)) {
    error = Error(std::errc::no_space_on_device);
  }
  if (error) { return receipt; }
  auto package_view = move_source ? move_source->package_view_
      : content_->ReserveContentNamespace(
            record.package, expected->top_info(), true, error);
  if (!package_view) { return receipt; }
  std::optional<FileHandleInfo> header_info;
  if (header->exists()) { header_info = header->info(); }
  auto header_view = move_source ? move_source->header_view_
      : package_view->ReserveContentNamespace(record.header_target, header_info,
                                             false, error);
  auto release = [&] {
    if (move_source) { return; }
    if (header_view) { header_view->ReleaseContentNamespace(); }
    package_view->ReleaseContentNamespace();
  };
  if (!header_view) { release(); return receipt; }
  auto current = header_view->CaptureSnapshot(record.header_target,
      wire::kMaximumMetadataBytes, error, true);
  if (!current || current->exists() != record.header_exists ||
      (current->exists() && (current->info().file_id != record.header_file ||
                            !Equal(current->bytes(), record.header)))) {
    if (!error) { error = Error(std::errc::state_not_recoverable); }
    release(); return receipt;
  }
  // A consumed opaque proof pins real native descriptors/source lease, but
  // cannot leave those unlinked files allocated after completed retirement.
  auto fresh = package_view->CaptureContentTree(record.package, error);
  if (!fresh || fresh->entries() != record.before ||
      (record.move_destination &&
       fresh->FileChangeTimes() != record.move_destination->source_change_times)) {
    if (!error) { error = Error(std::errc::state_not_recoverable); }
    release(); return receipt;
  }
  fresh.reset();
  if (expected->admission_retired()) {
    error = Error(std::errc::no_such_device); release(); return receipt;
  }
  if (canceled && canceled->load(std::memory_order_acquire)) {
    error = Error(std::errc::operation_canceled); release(); return receipt;
  }
  record.nonce = Nonce(); receipt.nonce = record.nonce;
  if (!wire::ValidNonce(record.nonce)) {
    error = Error(std::errc::io_error); release(); return receipt;
  }
  if (kind == package_wire::Kind::kDelete && retain_outcome) {
    receipt.deletion_ = std::make_shared<PackageDeletionRecord>(
        shared_from_this(), record.nonce, record.package, record.header_target);
  }
  const auto operation_leaf = "package-" + record.nonce + ".tmp";
  // Publishing the progress holder may allocate; do it before private setup.
  if (retained_progress) { *retained_progress = receipt; }
  if (receipt.deletion_ || move_source) {
    // Until real Done, only the pending rows own namespace release duty.
    // A dropped caller proof must not withdraw a partial operation's claims.
    // Allocate both existing pending-row slots before the first setup IO.
    // Failure here has no physical effects and cannot lose a later duty.
    try {
      const auto package_row = pending_reservations_.emplace(record.package,
          PendingReservation{record.nonce, package_view, receipt.deletion_});
      if (!package_row.second) { error = Error(std::errc::device_or_resource_busy); }
      if (!error) {
        const auto header_row = pending_reservations_.emplace(record.header_target,
            PendingReservation{record.nonce, header_view, receipt.deletion_});
        if (!header_row.second) { error = Error(std::errc::device_or_resource_busy); }
      }
    } catch (...) {
      for (const auto& slot : {record.package, record.header_target}) {
        const auto row = pending_reservations_.find(slot);
        if (row != pending_reservations_.end() && row->second.nonce == record.nonce) { pending_reservations_.erase(row); }
      }
      release();
      if (retained_progress) { *retained_progress = {}; }
      receipt.deletion_.reset();
      throw;
    }
    if (error) {
      for (const auto& slot : {record.package, record.header_target}) {
        const auto row = pending_reservations_.find(slot);
        if (row != pending_reservations_.end() && row->second.nonce == record.nonce) { pending_reservations_.erase(row); }
      }
      release();
      if (retained_progress) { *retained_progress = {}; }
      receipt.deletion_.reset(); return receipt;
    }
  }
  // Existing pending rows retain both claims before the first setup IO;
  // the progress holder binds their record, including exceptional tails.
  error = staging_->Create(operation_leaf, true);
  const bool created = !error;
  if (created && move_source) {
    // The retirement owner now holds the same two namespace reservations.
    // Strong references to a view alone do not transfer its release duty.
    move_source->header_view_.reset();
    move_source->package_view_.reset();
  }
  auto operation = !error ? staging_->Subroot(operation_leaf, false, error) : nullptr;
  if (operation) {
    record.op_directory = operation->IntentRootIdentity(error).directory;
    if (!error) { error = staging_->FlushDirectory(); }
  }
  std::vector<uint8_t> encoded;
  if (!error) { encoded = package_wire::Encode(record, error); }
  if (!error && receipt.deletion_) {
    const auto digest = wire::Digest(encoded, error);
    if (!error) {
      receipt.deletion_->op_directory = record.op_directory;
      receipt.deletion_->encoded_bytes = encoded.size();
      receipt.deletion_->encoded_digest = digest;
      receipt.deletion_->bound = true;
    }
  }
  // Cached original guest-generation cancellation is the final pre-Prepared
  // admission boundary. Afterwards the durable obligation owns forward drain;
  // it never recaptures a replacement device by numeric/string ID.
  if (!error && expected->admission_retired()) { error = Error(std::errc::no_such_device); }
  if (!retain_outcome || !error || created) {
    expected.reset(); // Drop all captured payload FDs before actual retirement.
  }
  if (!error) {
    error = AppendRecord(Journal(record.nonce), encoded);
  }
  if (error || stop_after_prepared) {
    if (created) {
      // Retain incomplete private setup/intent and close public admission.
      // A restart must validate the actual typed journal, never adopt by name.
      blocked_.store(true, std::memory_order_release);
      pending_reservations_[record.package] = {record.nonce, package_view, receipt.deletion_};
      pending_reservations_[record.header_target] = {record.nonce, header_view, receipt.deletion_};
    } else {
      for (const auto& slot : {record.package, record.header_target}) {
        const auto row = pending_reservations_.find(slot);
        if (row != pending_reservations_.end() && row->second.nonce == record.nonce) { pending_reservations_.erase(row); }
      }
      release(); receipt.deletion_.reset();
    }
    receipt.prepared_durable = !error;
    if (!error) { error = Error(std::errc::operation_in_progress); }
    return receipt;
  }
  // Prepared is irrevocable. Cancellation now joins actual retirement; it
  // cannot manufacture rollback while files may already be quarantined.
  auto advanced = AdvancePackage(record, encoded, std::move(package_view),
      std::move(header_view), false, stop_after_retire, boundary,
      receipt.deletion_, move_destination);
  advanced.deletion_ = std::move(receipt.deletion_);
  return advanced;
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::AdvancePackage(
    const package_wire::Record& record, std::span<const uint8_t> encoded,
    std::shared_ptr<HostStorageRoot> package_view,
    std::shared_ptr<HostStorageRoot> header_view, bool recovering,
    bool stop_after_retire, PackageBoundary boundary,
    std::shared_ptr<PackageDeletionRecord> retained_delete,
    const StreamPublicationCustody* move_destination) {
  PackageReceipt receipt;
  receipt.nonce = record.nonce; receipt.prepared_durable = true;
  receipt.deletion_ = retained_delete;
  auto& error = receipt.error;
  const auto retire_leaf = "content-" + record.nonce + ".retire";
  auto retire = records_->CaptureSnapshot(retire_leaf, 256, error);
  auto operation = !error ? staging_->Subroot("package-" + record.nonce + ".tmp", false, error) : nullptr;
  if (!retire || !operation) { if (!error) { error = Error(std::errc::io_error); } }
  if (!error && operation->IntentRootIdentity(error).directory != record.op_directory) {
    if (!error) { error = Error(std::errc::state_not_recoverable); }
  }
  if (!error && retire->exists() &&
      !package_wire::CheckRetire(retire->bytes(), encoded, error)) {
    if (!error) { error = Error(std::errc::bad_message); }
  }
  if (!error && !retire->exists() && record.move_destination) {
    const auto& peer = *record.move_destination;
    const StreamPublicationKey key{peer.identity, record.package, peer.nonce,
                                   peer.done_digest};
    error = move_destination ? move_destination->CheckRetirementPeer(key)
                             : Error(std::errc::operation_in_progress);
  }
  if (!error && !retire->exists()) {
    error = record.kind == package_wire::Kind::kDelete
        ? package_view->QuarantineContentPackage(record, *operation)
        : package_view->QuarantineContentTruncate(record, *operation);
    receipt.quarantined = !error;
  } else if (!error) {
    const auto observed = records_->ObserveIntentSnapshot(*retire);
    error = observed.error;
    if (!error && !observed.durable) { error = Error(std::errc::io_error); }
    receipt.retirement_durable = !error;
  }
  if (!error && !retire->exists() && boundary == PackageBoundary::kQuarantined) {
    error = Error(std::errc::operation_in_progress);
  }
  if (!error && record.kind == package_wire::Kind::kTruncate) {
    auto header = header_view->CaptureSnapshot(record.header_target,
        wire::kMaximumMetadataBytes, error, true);
    if (!header || header->exists() != record.header_exists ||
        (header->exists() && (header->info().file_id != record.header_file ||
                             !Equal(header->bytes(), record.header)))) {
      if (!error) { error = Error(std::errc::state_not_recoverable); }
    } else if (header->exists()) {
      const auto observed = header_view->ObserveIntentSnapshot(*header);
      error = observed.error;
      if (!error && !observed.durable) { error = Error(std::errc::io_error); }
    } else { error = header_view->FlushDirectory(record.header_target.parent_path()); }
  } else if (!error) {
    auto header = header_view->CaptureSnapshot(record.header_target,
        wire::kMaximumMetadataBytes, error, true);
    if (!header) { if (!error) { error = Error(std::errc::io_error); } }
    else if (header->exists()) {
      if (!record.header_exists || header->info().file_id != record.header_file ||
          !Equal(header->bytes(), record.header)) {
        error = Error(std::errc::state_not_recoverable);
      } else {
        // The common Delete ABI deliberately accepts a flat token. Retain a
        // genuine subroot of the reserved Header parent, then reload that same
        // exact inode/raw bytes; never relax its flat-file authority contract.
        auto parent = header_view->Subroot(record.header_target.parent_path(), false, error);
        auto flat = parent ? parent->CaptureSnapshot(record.header_target.filename(),
            wire::kMaximumMetadataBytes, error, true) : nullptr;
        if (!flat || !flat->exists() || flat->info().file_id != record.header_file ||
            !Equal(flat->bytes(), record.header)) {
          if (!error) { error = Error(std::errc::state_not_recoverable); }
        }
        if (!error) {
          const auto deleted = SnapshotPublisher::Delete(*recovery_, flat);
          error = deleted.error;
          if (!error && (!deleted.published || !deleted.durable)) { error = Error(std::errc::io_error); }
          receipt.header_removed = deleted.published;
        }
      }
    } else {
      // Journal authority, not an ordinary absent token, authenticates this
      // requested absent end state. This is observing, never fresh CAS success.
      error = header_view->FlushDirectory(record.header_target.parent_path());
      receipt.observed = !error;
    }
  }
  if (!error && !retire->exists() && boundary == PackageBoundary::kHeaderCommitted) {
    error = Error(std::errc::operation_in_progress);
  }
  if (!error && !retire->exists()) {
    const auto bytes = package_wire::Retire(encoded, error);
    if (!error) {
      error = AppendRecord(retire_leaf, bytes);
    }
    if (!error) { retire = records_->CaptureSnapshot(retire_leaf, 256, error); }
    if (!error && (!retire || !retire->exists() ||
        !package_wire::CheckRetire(retire->bytes(), encoded, error))) {
      if (!error) { error = Error(std::errc::bad_message); }
    }
    receipt.retirement_durable = !error;
  }
  // Existing test friend may stop at this REAL durable boundary. The same
  // native quarantine, Header CAS and Retire write/verification ran above;
  // this never fabricates a marker, partial unlink or successful completion.
  if (!error && stop_after_retire) { error = Error(std::errc::operation_in_progress); }
  if (!error) {
    error = record.kind == package_wire::Kind::kDelete
        ? package_view->RetireContentPackage(record, *operation)
        : package_view->RetireContentTruncate(record, *operation);
    receipt.space_retired = !error;
  }
  if (!error) {
    const auto observed = staging_->ObserveContentDirectory(
        "package-" + record.nonce + ".tmp", record.op_directory);
    error = observed.error;
    if (!error && !observed.durable) { error = Error(std::errc::io_error); }
  }
  if (!error) {
    const auto bytes = package_wire::Done(encoded, retire->bytes(), error);
    if (!error) {
      error = AppendRecord(Journal(record.nonce, true), bytes);
    }
  }
  if (!error) { error = CheckCurrent(); }
  receipt.observed = receipt.observed || recovering;
  receipt.complete = !error;
  if (receipt.complete) {
    if (retained_delete) {
      retained_delete->package_view = std::move(package_view);
      retained_delete->header_view = std::move(header_view);
      // Seal under the actual Done transition, before returning complete.
      // Source retirement may precede a caller's following observation.
      retained_delete->terminal_durable = true;
    } else {
      package_view->ReleaseContentNamespace(); header_view->ReleaseContentNamespace();
    }
    pending_reservations_.erase(record.package);
    pending_reservations_.erase(record.header_target);
    ForgetMoveRetirement(record.nonce);
  } else {
    blocked_.store(true, std::memory_order_release);
    pending_reservations_[record.package] = {record.nonce, std::move(package_view), retained_delete};
    pending_reservations_[record.header_target] = {record.nonce, std::move(header_view), retained_delete};
  }
  return receipt;
}

ContentMutationOwner::PackageReceipt ContentMutationOwner::CaptureAbsentPackageDeletion(
    const std::filesystem::path& package, std::shared_ptr<const HostStorageSnapshotToken> header) {
  PackageReceipt result;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    result.error = Error(std::errc::operation_not_permitted); return result;
  }
  std::lock_guard lock(operation_mutex_); Active active(active_);
  auto& error = result.error; error = CheckCurrent();
  wire::Record semantic; semantic.kind = Kind::kHeader; semantic.package = package;
  if (header) { semantic.target = header->relative(); }
  if (!error && (!ready() || active_.load(std::memory_order_acquire) != 1 || !header ||
      header->root().get() != content_.get() || header->exists() || wire::Target(semantic).empty())) {
    error = Error(std::errc::permission_denied);
  }
  if (error) { return result; }
  auto proof = std::make_shared<PackageDeletionRecord>(shared_from_this(), "", package, header->relative());
  proof->package_view = content_->ReserveContentNamespace(package, {}, true, error);
  if (!proof->package_view) { return result; }
  proof->header_view = proof->package_view->ReserveContentNamespace(header->relative(), {}, false, error);
  if (!proof->header_view) { return result; }
  const auto tree = proof->package_view->CaptureContentTree(package, error);
  if (tree) { error = Error(std::errc::state_not_recoverable); }
  else if (error == std::errc::no_such_file_or_directory) { error.clear(); }
  else if (!error) { error = Error(std::errc::io_error); }
  const auto current = !error ? proof->header_view->CaptureSnapshot(header->relative(),
      wire::kMaximumMetadataBytes, error, true) : nullptr;
  if (!error && (!current || current->exists())) { error = Error(std::errc::state_not_recoverable); }
  if (!error) { error = CheckCurrent(); }
  if (!error) { proof->bound = proof->absent = true; result.deletion_ = std::move(proof); }
  return result;
}
ContentMutationOwner::PackageReceipt ContentMutationOwner::ObservePackageDeletion(
    const PackageReceipt& original) {
  PackageReceipt result;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    result.error = Error(std::errc::operation_not_permitted); return result;
  }
  const auto proof = original.deletion_;
  if (!proof || proof->owner.lock().get() != this || original.nonce != proof->nonce) {
    result.error = Error(std::errc::permission_denied); return result;
  }
  result.nonce = original.nonce; result.deletion_ = proof;
  std::lock_guard lock(operation_mutex_); Active active(active_);
  auto& error = result.error; error = CheckCurrent();
  if (!error && (!ready() || active_.load(std::memory_order_acquire) != 1 ||
      !proof->bound || !proof->package_view || !proof->header_view)) {
    error = Error(std::errc::operation_in_progress);
  }
  if (!error && !proof->absent) {
    const auto intent = records_->CaptureSnapshot(Journal(proof->nonce), package_wire::kMaximumRecordBytes, error);
    if (!error && (!intent || !intent->exists() || intent->bytes().size() != proof->encoded_bytes ||
        wire::Digest(intent->bytes(), error) != proof->encoded_digest)) {
      error = Error(std::errc::state_not_recoverable);
    }
    const auto retire = !error ? records_->CaptureSnapshot("content-" + proof->nonce + ".retire", 256, error) : nullptr;
    const auto done = !error ? records_->CaptureSnapshot(Journal(proof->nonce, true), 256, error) : nullptr;
    if (!error && (!retire || !done || !retire->exists() || !done->exists() ||
        !package_wire::CheckRetire(retire->bytes(), intent->bytes(), error) ||
        !package_wire::CheckDone(done->bytes(), intent->bytes(), retire->bytes(), error))) {
      if (!error) { error = Error(std::errc::operation_in_progress); }
    }
    if (!error) {
      for (const auto& token : {intent, retire, done}) {
        const auto observed = records_->ObserveIntentSnapshot(*token);
        if (observed.error || !observed.durable) {
          error = observed.error ? observed.error : Error(std::errc::io_error); break;
        }
      }
    }
    if (!error) {
      const auto stage = staging_->ObserveContentDirectory("package-" + proof->nonce + ".tmp", proof->op_directory);
      error = stage.error;
      if (!error && !stage.durable) { error = Error(std::errc::io_error); }
    }
  }
  if (!error) {
    const auto tree = proof->package_view->CaptureContentTree(proof->package, error);
    if (tree) { error = Error(std::errc::state_not_recoverable); }
    else if (error == std::errc::no_such_file_or_directory) { error.clear(); }
    else if (!error) { error = Error(std::errc::io_error); }
  }
  if (!error) {
    const auto header = proof->header_view->CaptureSnapshot(proof->header_target, wire::kMaximumMetadataBytes, error, true);
    if (!error && (!header || header->exists())) { error = Error(std::errc::state_not_recoverable); }
  }
  if (!error) { error = CheckCurrent(); }
  result.observed = result.complete = !error;
  result.prepared_durable = result.retirement_durable = result.space_retired = result.header_removed = !error && !proof->absent;
  if (!error && !proof->absent) { proof->terminal_durable = true; }
  return result;
}
bool ContentMutationOwner::IsSealedPackageDeletion(const PackageReceipt& original) const {
  if (xe::global_critical_region::is_held_by_current_thread()) { return false; }
  const auto& proof = original.deletion_;
  if (!proof || proof->owner.lock().get() != this || original.nonce != proof->nonce) { return false; }
  std::lock_guard lock(operation_mutex_);
  // A private completed record and its SAME still-owned namespace pair prove
  // the old operation's terminal outcome without IO against a retired source.
  // Public receipt flags, a bare absent path, or an uncompleted intent cannot.
  return proof->bound && !proof->absent && proof->terminal_durable &&
      !proof->nonce.empty() && proof->package_view && proof->header_view;
}
std::error_code ContentMutationOwner::RecoverPackageIntent(
    const package_wire::Record& record, std::span<const uint8_t> encoded,
    const std::set<std::filesystem::path>& present,
    std::map<std::filesystem::path, uint64_t>& known_directories,
    const StreamPublicationCustody* move_destination) {
  if (record.identity.uuid != wire_identity_.uuid ||
      record.identity.source != wire_identity_.source ||
      record.identity.device != wire_identity_.device ||
      record.identity.content_directory != wire_identity_.content_directory ||
      record.identity.epoch > wire_identity_.epoch ||
      (record.kind != package_wire::Kind::kDelete &&
       (record.kind != package_wire::Kind::kTruncate || record.before.empty() ||
        !record.before.front().directory))) {
    return Error(std::errc::state_not_recoverable);
  }
  known_directories.emplace("package-" + record.nonce + ".tmp", record.op_directory);
  std::shared_ptr<PackageDeletionRecord> retained_delete;
  if (const auto pending = pending_reservations_.find(record.package);
      pending != pending_reservations_.end() && pending->second.nonce == record.nonce) {
    retained_delete = pending->second.deletion.lock();
    if (retained_delete && (!retained_delete->bound || retained_delete->owner.lock().get() != this ||
        retained_delete->nonce != record.nonce || retained_delete->encoded_bytes != encoded.size() ||
        retained_delete->package != record.package || retained_delete->header_target != record.header_target ||
        retained_delete->op_directory != record.op_directory)) {
      return Error(std::errc::state_not_recoverable);
    }
  }
  if (retained_delete) {
    std::error_code digest_error;
    if (wire::Digest(encoded, digest_error) != retained_delete->encoded_digest || digest_error) {
      return digest_error ? digest_error : Error(std::errc::state_not_recoverable);
    }
  }
  const auto retire_name = "content-" + record.nonce + ".retire";
  if (present.contains(Journal(record.nonce, true))) {
    if (!present.contains(retire_name)) { return Error(std::errc::bad_message); }
    std::error_code error;
    auto retire = records_->CaptureSnapshot(retire_name, 256, error);
    auto done = !error ? records_->CaptureSnapshot(Journal(record.nonce, true), 256, error) : nullptr;
    if (!retire || !done || !package_wire::CheckDone(done->bytes(), encoded, retire->bytes(), error)) {
      return error ? error : Error(std::errc::bad_message);
    }
    const auto observed = records_->ObserveIntentSnapshot(*done);
    if (observed.error || !observed.durable) { return observed.error ? observed.error : Error(std::errc::io_error); }
    const auto empty_operation = staging_->ObserveContentDirectory(
        "package-" + record.nonce + ".tmp", record.op_directory);
    if (empty_operation.error || !empty_operation.durable) {
      return empty_operation.error ? empty_operation.error : Error(std::errc::io_error);
    }
    for (const auto& slot : {record.package, record.header_target}) {
      auto pending = pending_reservations_.find(slot);
      if (pending != pending_reservations_.end() && pending->second.nonce == record.nonce) {
        if (retained_delete) {
          if (slot == record.package) { retained_delete->package_view = pending->second.view; }
          else { retained_delete->header_view = pending->second.view; }
        } else { pending->second.view->ReleaseContentNamespace(); }
        pending_reservations_.erase(pending);
      }
    }
    ForgetMoveRetirement(record.nonce);
    return {};
  }
  if (record.identity.epoch != wire_identity_.epoch) { return Error(std::errc::state_not_recoverable); }
  std::error_code error;
  std::shared_ptr<HostStorageRoot> package_view, header_view;
  for (const auto& [slot, pending] : pending_reservations_) {
    if (pending.nonce != record.nonce) { continue; }
    if (slot == record.package) { package_view = pending.view; }
    if (slot == record.header_target) { header_view = pending.view; }
  }
  if (!package_view) {
    std::optional<FileHandleInfo> info;
    auto tree = content_->CaptureContentTree(record.package, error);
    if (tree) { info = tree->top_info(); }
    else if (error == std::errc::no_such_file_or_directory) { error.clear(); }
    tree.reset();
    if (!error) { package_view = content_->ReserveContentNamespace(record.package, info, true, error); }
    if (!package_view) { return error; }
  }
  if (!header_view) {
    auto current = package_view->CaptureSnapshot(record.header_target,
        wire::kMaximumMetadataBytes, error, true);
    std::optional<FileHandleInfo> info;
    if (!current && !error) { error = Error(std::errc::io_error); }
    if (current && current->exists()) { info = current->info(); }
    if (!error) { header_view = package_view->ReserveContentNamespace(record.header_target, info, false, error); }
    if (!header_view) {
      pending_reservations_[record.package] = {record.nonce, package_view}; return error;
    }
  }
  if (record.move_destination && !present.contains(retire_name) &&
      !move_destination) {
    const auto& peer = *record.move_destination;
    const StreamPublicationKey key{peer.identity, record.package, peer.nonce,
                                   peer.done_digest};
    const auto [where, inserted] = deferred_moves_.try_emplace(record.nonce, key);
    if (!inserted && where->second != key) {
      return Error(std::errc::state_not_recoverable);
    }
    pending_reservations_[record.package] = {record.nonce, std::move(package_view)};
    pending_reservations_[record.header_target] = {record.nonce, std::move(header_view)};
    pending_move_.store(true, std::memory_order_release);
    return {};
  }
  return AdvancePackage(record, encoded, std::move(package_view), std::move(header_view), true,
      false, PackageBoundary::kNone, std::move(retained_delete), move_destination).error;
}

}  // namespace xe::filesystem
