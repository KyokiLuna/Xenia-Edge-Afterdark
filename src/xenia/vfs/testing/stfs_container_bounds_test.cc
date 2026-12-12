/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/vfs/devices/xcontent_container_device.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <iterator>
#include <map>
#include <random>
#include <string_view>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "third_party/mbedtls/include/mbedtls/sha1.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/filesystem_wildcard.h"
#include "xenia/base/math.h"
#include "xenia/base/mutex.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/snapshot_publication_set.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/host_path_file.h"
#include "xenia/vfs/devices/xcontent_container_entry.h"
#include "xenia/vfs/devices/xcontent_devices/stfs_container_device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/host_storage_errors.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/stfs_metadata_proof.h"
#include "xenia/vfs/virtual_file_system.h"

namespace xe::vfs {
class StfsCanonicalMetadataTestAccess final {
  // Wrap the actual retained descriptor, never a substitute payload/source.
  class OnRead final : public filesystem::FileHandle {
   public:
    OnRead(std::unique_ptr<filesystem::FileHandle> real,
           std::function<void()> after)
        : FileHandle(real->path()), real_(std::move(real)),
          after_(std::move(after)) {}
    intptr_t native_handle() const override { return real_->native_handle(); }
    std::shared_ptr<const filesystem::HostStorageFileLease> storage_lease()
        const override { return real_->storage_lease(); }
    std::optional<filesystem::FileHandleInfo> QueryInfo(
        std::error_code& error) const override { return real_->QueryInfo(error); }
    filesystem::FileIoResult ReadResult(size_t offset,
        std::span<uint8_t> output) override {
      const auto result = real_->ReadResult(offset, output);
      auto after = std::move(after_);
      if (after) after();
      return result;
    }
    bool Read(size_t offset, void* output, size_t length, size_t* count) override {
      const auto result = ReadResult(offset,
          std::span(static_cast<uint8_t*>(output), length));
      *count = result.bytes; return !result.error;
    }
    bool Write(size_t offset, const void* input, size_t length,
               size_t* count) override {
      return real_->Write(offset, input, length, count);
    }
    bool SetLength(size_t length) override { return real_->SetLength(length); }
    bool SetTimes(uint64_t created, uint64_t accessed, uint64_t written) override {
      return real_->SetTimes(created, accessed, written);
    }
    void Flush() override { real_->Flush(); }
   private:
    std::unique_ptr<filesystem::FileHandle> real_;
    std::function<void()> after_;
  };
 public:
  static std::unique_ptr<HostPathDevice> PrepareMount(
      std::shared_ptr<filesystem::HostStorageRoot> member,
      std::shared_ptr<const StfsCanonicalMetadataView> view,
      std::shared_ptr<HostPathDevice::AvatarCacheWorkspace> cache = {}) {
    auto device = std::make_unique<HostPathDevice>(
        "\\Device\\CanonicalTest", member->path(), false, false, "STFS", member);
    if (!device->InstallCanonicalMetadataForMount(std::move(view)) ||
        (cache && !device->InstallAvatarCacheWorkspace(std::move(cache))) ||
        !device->Initialize()) return {};
    return device;
  }
  static std::shared_ptr<HostPathDevice> Mount(
      std::shared_ptr<filesystem::HostStorageRoot> member,
      std::shared_ptr<const StfsCanonicalMetadataView> view) {
    return PrepareMount(std::move(member), std::move(view));
  }
  static std::shared_ptr<HostPathDevice::PreparedCanonicalMetadata> Prepare(
      HostPathDevice& device, std::shared_ptr<const StfsCanonicalMetadataView> next,
      std::error_code& error) {
    return device.PrepareCanonicalMetadata(std::move(next), error);
  }
  static size_t DetachedTrees(const HostPathDevice& device) {
    auto lock = global_critical_region::AcquireDirect();
    return device.canonical_namespace_->retired.size();
  }
  static X_STATUS Withdraw(HostPathDevice& device,
                            const HostPathDevice::AvatarCacheWorkspace& workspace,
                            const std::filesystem::path& asset) {
    return device.WithdrawAvatarCacheFile(workspace, asset);
  }
  static X_STATUS AddWorkingAsset(HostPathDevice& device,
                                  const HostPathDevice::AvatarCacheWorkspace& workspace,
                                  const std::filesystem::path& asset) {
    File::Information info{};
    info.attributes = kFileAttributeNormal;
    return device.PublishAvatarCacheEntry(workspace, asset, info);
  }
  static std::error_code Restore(HostPathDevice& device,
                                 const HostPathDevice::AvatarCacheWorkspace& workspace) {
    return device.RestoreAvatarCacheNamespace(workspace);
  }
  static void AfterRead(File& file, std::function<void()> after) {
    auto& host = static_cast<HostPathFile&>(file);
    host.file_handle_ = std::make_unique<OnRead>(std::move(host.file_handle_),
                                              std::move(after));
  }
  static std::unique_ptr<filesystem::HostStorageContentLayout::Guard> Guard(
      const filesystem::HostStorageContentLayout& layout,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,std::error_code& error){
    return layout.ValidateWithContentHeader(std::move(header),error);
  }
  static std::shared_ptr<const StfsCanonicalMetadataView> Bind(
      std::shared_ptr<const StfsCanonicalMetadataProof> proof,
      const filesystem::HostStorageContentLayout::Guard& guard,std::error_code& error){
    return StfsCanonicalMetadataView::Bind(std::move(proof),guard,error);
  }
};
}
namespace xe::vfs::test {
namespace {

struct StfsScratch {
  std::filesystem::path root;
  StfsScratch() {
    std::random_device rng;
    for (unsigned i = 0; i < 16; ++i) {
      auto candidate = std::filesystem::temp_directory_path() /
                       ("xenia_stfs_bounds_" + std::to_string(rng()) + "_" +
                        std::to_string(rng()));
      if (std::filesystem::create_directory(candidate)) {
        root = std::move(candidate);
        break;
      }
    }
    REQUIRE_FALSE(root.empty());
  }
  ~StfsScratch() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
};

void SetFile(StfsDirectoryEntry &entry, std::string_view name,
             uint32_t length = 16, uint16_t parent = 0xFFFF) {
  REQUIRE(name.size() <= sizeof(entry.name));
  entry = {};
  std::memcpy(entry.name, name.data(), name.size());
  entry.flags.name_length = uint8_t(name.size());
  entry.flags.contiguous = true;
  const uint32_t blocks = uint32_t((uint64_t(length) + 0xFFF) / 0x1000);
  entry.set_valid_data_blocks(blocks);
  entry.set_allocated_data_blocks(blocks);
  entry.set_start_block_number(1);
  entry.directory_index = parent;
  entry.length = length;
}

struct StfsFixture {
  static constexpr size_t kBlock = 0x1000;
  std::unique_ptr<XContentContainerHeader> header =
      std::make_unique<XContentContainerHeader>();
  StfsHashTable hash{};
  StfsDirectoryBlock directory{};
  bool read_only;

  explicit StfsFixture(bool readonly = true) : read_only(readonly) {
    header->content_header.magic =
        readonly ? XContentPackageType::kPirs : XContentPackageType::kCon;
    header->content_header.header_size = sizeof(*header);
    header->content_metadata.volume_type = XContentVolumeType::kStfs;
    header->content_metadata.content_type = XContentType::kXbox360Title;
    header->content_metadata.execution_info.title_id = 0x584111F7;
    auto &volume = header->content_metadata.volume_descriptor.stfs;
    volume.descriptor_length = sizeof(StfsVolumeDescriptor);
    volume.flags.bits.read_only_format = readonly;
    volume.file_table_block_count = 1;
    volume.set_file_table_block_number(0);
    volume.total_block_count = 2;
    hash.entries[0].set_level0_next_block(0xFFFFFF);
    hash.entries[1].set_level0_next_block(0xFFFFFF);
    SetFile(directory.entries[0], "payload");
  }

  std::vector<uint8_t> Bytes() const {
    const size_t base = xe::round_up(sizeof(*header), kBlock);
    const size_t hash_blocks = read_only ? 1 : 2;
    std::vector<uint8_t> bytes(base + (hash_blocks + 2) * kBlock);
    std::memcpy(bytes.data(), header.get(), sizeof(*header));
    std::memcpy(bytes.data() + base, &hash, sizeof(hash));
    std::memcpy(bytes.data() + base + hash_blocks * kBlock, &directory,
                sizeof(directory));
    const size_t payload = base + (hash_blocks + 1) * kBlock;
    for (size_t i = 0; i < 16; ++i) {
      bytes[payload + i] = uint8_t(i);
    }
    return bytes;
  }
};

void Write(const std::filesystem::path &path,
           const std::vector<uint8_t> &bytes) {
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  REQUIRE(file.good());
}

struct BackingReadState {
  size_t calls = 0;
  std::optional<uint64_t> short_at;
  std::optional<uint64_t> error_at;
  X_STATUS error_status = X_STATUS_ACCESS_DENIED;
  size_t error_prefix = 0;
};

// Faults wrap real package reads; no successful bytes or mount authority are
// invented. The public bounded Read must reject an invalid range before this.
class ObservedBacking final : public XContentReadBacking {
 public:
  ObservedBacking(std::unique_ptr<XContentReadBacking> inner,
                  std::shared_ptr<BackingReadState> state)
      : XContentReadBacking(inner->extent()), inner_(std::move(inner)),
        state_(std::move(state)) {}
  std::optional<std::vector<filesystem::GuestHostBacking>> GuestBackings()
      const override { return inner_->GuestBackings(); }

 protected:
  X_STATUS ReadPartial(size_t offset, std::span<uint8_t> output,
                       size_t* transferred) const override {
    ++state_->calls;
    *transferred = 0;
    size_t count = output.size();
    if (state_->short_at == offset && count) { --count; }
    if (state_->error_at == offset) {
      count = std::min(count, state_->error_prefix);
    }
    const auto status = inner_->ReadWithStatus(offset, output.first(count),
                                              transferred);
    if (status != X_STATUS_SUCCESS) { return status; }
    return state_->error_at == offset ? state_->error_status : X_STATUS_SUCCESS;
  }

 private:
  std::unique_ptr<XContentReadBacking> inner_;
  std::shared_ptr<BackingReadState> state_;
};

// A complete structural hash tree, with no extra table after an exact full
// level. These generated bytes exercise the actual host-file parser, not a
// replacement block reader. They do not claim a retail RSA signature.
std::vector<uint8_t> BoundaryPackage(uint32_t blocks) {
  constexpr size_t kBlock = 0x1000;
  constexpr uint32_t kCopies = 2;
  constexpr std::array<uint32_t, 3> kCovered{170, 28900, 4913000};
  const auto data_block = [&](uint32_t index) {
    uint64_t result = index;
    for (const auto covered : kCovered) {
      result += ((uint64_t(index) + covered) / covered) * kCopies;
      if (index < covered) { break; }
    }
    return result;
  };
  const auto hash_block = [](uint32_t index, unsigned level) -> uint64_t {
    if (level == 2) { return 28900 + 171 * kCopies; }
    if (level == 1) {
      return index < 28900 ? 170 + kCopies
                          : uint64_t(index / 28900) * (28900 + 171 * kCopies) + kCopies;
    }
    if (index < 170) { return 0; }
    uint64_t result = uint64_t(index / 170) * (170 + kCopies) +
                      uint64_t(index / 28900 + 1) * kCopies;
    if (index >= 28900) { result += kCopies; }
    return result;
  };
  REQUIRE(blocks > 1);
  REQUIRE(blocks < kCovered.back());
  const unsigned top = blocks <= 170 ? 0 : blocks <= 28900 ? 1 : 2;
  StfsFixture fixture(false);
  auto& metadata = fixture.header->content_metadata;
  auto& descriptor = metadata.volume_descriptor.stfs;
  descriptor.total_block_count = blocks;
  metadata.content_size = uint64_t(blocks - 1) * kBlock;
  SetFile(fixture.directory.entries[0], "payload", (blocks - 1) * kBlock);
  std::map<uint64_t, StfsHashTable> tables;
  std::array<uint8_t, 20> zero_hash{};
  std::array<uint8_t, kBlock> zero{}, last{};
  last.back() = 0xC1;
  REQUIRE(mbedtls_sha1(zero.data(), zero.size(), zero_hash.data()) == 0);
  for (uint32_t block = 0; block < blocks; ++block) {
    auto& entry = tables[hash_block(block, 0)].entries[block % 170];
    entry.set_level0_allocation_state(StfsHashState::kInUse);
    entry.set_level0_next_block(block == 0 || block + 1 == blocks ? 0xFFFFFF : block + 1);
    if (!block) {
      REQUIRE(mbedtls_sha1(reinterpret_cast<const uint8_t*>(&fixture.directory),
                           sizeof(fixture.directory), entry.sha1) == 0);
    } else if (block + 1 == blocks) {
      REQUIRE(mbedtls_sha1(last.data(), last.size(), entry.sha1) == 0);
    } else { std::copy(zero_hash.begin(), zero_hash.end(), entry.sha1); }
  }
  for (unsigned level = 1; level <= top; ++level) {
    const uint32_t child_coverage = kCovered[level - 1];
    for (uint32_t block = 0; block < blocks; block += child_coverage) {
      const auto& child = tables.at(hash_block(block, level - 1));
      auto& parent = tables[hash_block(block, level)];
      auto& entry = parent.entries[(block / child_coverage) % 170];
      entry.set_levelN_writeable(true);
      REQUIRE(mbedtls_sha1(reinterpret_cast<const uint8_t*>(&child), sizeof(child), entry.sha1) == 0);
      parent.num_blocks = std::min(kCovered[level], blocks - (block / kCovered[level]) * kCovered[level]);
    }
  }
  const auto& root = tables.at(hash_block(0, top));
  REQUIRE(mbedtls_sha1(reinterpret_cast<const uint8_t*>(&root), sizeof(root),
                       descriptor.top_hash_table_hash) == 0);
  const size_t base = xe::round_up(sizeof(XContentContainerHeader), kBlock);
  std::vector<uint8_t> bytes(base + (data_block(blocks - 1) + 1) * kBlock);
  std::memcpy(bytes.data(), fixture.header.get(), sizeof(*fixture.header));
  std::memcpy(bytes.data() + base + data_block(0) * kBlock,
              &fixture.directory, sizeof(fixture.directory));
  std::copy(last.begin(), last.end(), bytes.begin() + base + data_block(blocks - 1) * kBlock);
  for (const auto& [index, table] : tables) {
    for (size_t copy = 0; copy < kCopies; ++copy) {
      REQUIRE(base + (index + copy + 1) * kBlock <= bytes.size());
      std::memcpy(bytes.data() + base + (index + copy) * kBlock, &table, sizeof(table));
    }
  }
  return bytes;
}

} // namespace

TEST_CASE("STFS full hash levels do not require an extra parent table",
          "[stfs][container-bounds][hash-level-boundary]") {
  for (const uint32_t blocks : {169u, 170u, 171u, 28899u, 28900u, 28901u}) {
    DYNAMIC_SECTION("total data blocks " << blocks) {
      StfsScratch scratch;
      const auto path = scratch.root / "boundary";
      Write(path, BoundaryPackage(blocks));
      auto inner = XContentReadBacking::Open(path);
      REQUIRE(inner);
      auto observed = std::make_shared<BackingReadState>();
      auto backing = std::make_unique<ObservedBacking>(std::move(inner), observed);
      auto device = XContentContainerDevice::CreateContentDevice("", std::move(backing));
      REQUIRE(device);
      REQUIRE(device->Initialize());
      auto* entry = static_cast<Device&>(*device).ResolvePath("payload");
      REQUIRE(entry);
      REQUIRE(entry->size() == uint64_t(blocks - 1) * 0x1000);
      File* raw = nullptr;
      REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
      std::unique_ptr<File, void (*)(File*)> file(raw, [](File* f) { f->Destroy(); });
      std::array<uint8_t, 16> output{};
      size_t read = 0;
      REQUIRE(file->ReadSync(output, entry->size() - output.size(), &read) == X_STATUS_SUCCESS);
      REQUIRE(read == output.size());
      REQUIRE(output.back() == 0xC1);
      REQUIRE(std::all_of(output.begin(), output.end() - 1, [](uint8_t v) { return !v; }));
      REQUIRE(observed->calls > 0);
    }
  }
}

TEST_CASE("STFS keeps valid nested directories and payload reads",
          "[stfs][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture;
  auto &directory = fixture.directory.entries[0];
  SetFile(directory, "Assets", 0);
  directory.flags.directory = true;
  SetFile(fixture.directory.entries[1], "payload", 16, 0);
  const auto path = scratch.root / "valid";
  Write(path, fixture.Bytes());
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE(device->Initialize());
  auto *entry = static_cast<Device &>(*device).ResolvePath("Assets\\payload");
  REQUIRE(entry);
  REQUIRE(entry->size() == 16);
  File *raw = nullptr;
  REQUIRE(entry->Open(xe::filesystem::FileAccess::kFileReadData, &raw) ==
          X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File *)> file(raw,
                                               [](File *f) { f->Destroy(); });
  uint64_t allocation=0xABABABABABABABABull;
  REQUIRE(file->QueryAllocationSize(&allocation)==X_STATUS_NOT_SUPPORTED);
  REQUIRE(allocation==0xABABABABABABABABull);
  std::array<uint8_t, 16> bytes{};
  size_t read = 0;
  REQUIRE(file->ReadSync(bytes, 0, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == bytes.size());
  for (size_t i = 0; i < bytes.size(); ++i) {
    REQUIRE(bytes[i] == i);
  }
}

TEST_CASE(
    "STFS malformed directory metadata fails without an out-of-range access",
    "[stfs][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture;
  SECTION("First entry references itself") {
    fixture.directory.entries[0].directory_index = 0;
  }
  SECTION("Parent index is outside prior entries") {
    fixture.directory.entries[0].directory_index = 0xFFFE;
  }
  SECTION("A file cannot be a parent directory") {
    SetFile(fixture.directory.entries[1], "child", 16, 0);
  }
  SECTION("Name length exceeds its physical field") {
    fixture.directory.entries[0].flags.name_length = 41;
  }
  SECTION("A nonempty slot cannot have a zero name length") {
    fixture.directory.entries[0].flags.name_length = 0;
  }
  const auto path = scratch.root / "malformed-directory";
  Write(path, fixture.Bytes());
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE_FALSE(device->Initialize());
  const auto metadata = ExtractStfsMetadata(path, XLanguage::kEnglish, true);
  REQUIRE(metadata);
  REQUIRE(metadata->title_resources_status == TitleResourcesStatus::kInvalid);
}

TEST_CASE("STFS writable hash-linked data keeps valid block reads",
          "[stfs][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture(false);
  fixture.header->content_metadata.volume_descriptor.stfs.total_block_count = 3;
  SetFile(fixture.directory.entries[0], "payload", 0x1001);
  fixture.directory.entries[0].flags.contiguous = false;
  fixture.hash.entries[1].set_level0_next_block(2);
  fixture.hash.entries[2].set_level0_next_block(0xFFFFFF);
  auto bytes = fixture.Bytes();
  bytes.resize(bytes.size() + StfsFixture::kBlock);
  bytes[bytes.size() - StfsFixture::kBlock] = 0xA5;
  const auto path = scratch.root / "valid-writable";
  Write(path, bytes);
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE(device->Initialize());
  auto *entry = static_cast<Device &>(*device).ResolvePath("payload");
  REQUIRE(entry);
  File *raw = nullptr;
  REQUIRE(entry->Open(xe::filesystem::FileAccess::kFileReadData, &raw) ==
          X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File *)> file(raw,
                                               [](File *f) { f->Destroy(); });
  std::array<uint8_t, 2> output{};
  size_t read = 0;
  REQUIRE(file->ReadSync(output, 0xFFF, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == output.size());
  REQUIRE((output == std::array<uint8_t, 2>{0, 0xA5}));
}

TEST_CASE("STFS malformed table chains report failure instead of asserting",
          "[stfs][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture;
  auto &volume = fixture.header->content_metadata.volume_descriptor.stfs;
  SECTION("No file table") { volume.file_table_block_count = 0; }
  SECTION("File table count exceeds volume blocks") {
    volume.file_table_block_count = 3;
  }
  SECTION("File table starts beyond the volume") {
    volume.set_file_table_block_number(2);
  }
  SECTION("File table chain ends prematurely") {
    volume.file_table_block_count = 2;
  }
  SECTION("File table chain exceeds its declared count") {
    fixture.hash.entries[0].set_level0_next_block(1);
  }
  SECTION("Repeated table does not duplicate entries indefinitely") {
    volume.file_table_block_count = 2;
    fixture.hash.entries[0].set_level0_next_block(0);
  }
  const auto path = scratch.root / "malformed-table";
  Write(path, fixture.Bytes());
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE_FALSE(device->Initialize());
}

TEST_CASE("STFS malformed data blocks fail before publishing file extents",
          "[stfs][container-bounds]") {
  StfsScratch scratch;
  enum class Fault { kAllocation, kIndex, kExtent, kShortChain };
  Fault fault = Fault::kAllocation;
  SECTION("Allocated block count disagrees with length") {
    fault = Fault::kAllocation;
  }
  SECTION("Contiguous block number is outside the volume") {
    fault = Fault::kIndex;
  }
  SECTION("Contiguous bytes extend past the physical package") {
    fault = Fault::kExtent;
  }
  SECTION("A writable file chain ends before its data") {
    fault = Fault::kShortChain;
  }
  StfsFixture fixture(fault != Fault::kShortChain);
  auto &entry = fixture.directory.entries[0];
  switch (fault) {
  case Fault::kAllocation:
    entry.set_allocated_data_blocks(2);
    break;
  case Fault::kIndex:
    entry.set_start_block_number(2);
    break;
  case Fault::kExtent:
    break;
  case Fault::kShortChain:
    SetFile(entry, "payload", 0x1001);
    entry.flags.contiguous = false;
    break;
  }
  auto bytes = fixture.Bytes();
  if (fault == Fault::kExtent) {
    bytes.resize(bytes.size() - StfsFixture::kBlock + 8);
  }
  const auto path = scratch.root / "malformed-data";
  Write(path, bytes);
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE_FALSE(device->Initialize());
}

TEST_CASE("Detached STFS files retain the actual container and root tree",
          "[stfs][namespace][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto path = scratch.root / "detached";
  Write(path, fixture.Bytes());
  VirtualFileSystem fs;
  auto device =
      XContentContainerDevice::CreateContentDevice("\\Device\\Detached", path);
  REQUIRE(device);
  REQUIRE(device->Initialize());
  REQUIRE(fs.RegisterDevice(std::move(device)));
  auto* registered = fs.GetDevice("\\Device\\Detached");
  REQUIRE(registered);
  std::weak_ptr<Device> lifetime = registered->weak_from_this();
  auto* entry = registered->ResolvePath("payload");
  auto* root = registered->ResolvePath("");
  REQUIRE(entry);
  REQUIRE(root);
  File* file = nullptr;
  File* root_file = nullptr;
  REQUIRE(entry->Open(xe::filesystem::FileAccess::kFileReadData, &file) ==
          X_STATUS_SUCCESS);
  REQUIRE(root->Open(xe::filesystem::FileAccess::kFileReadData, &root_file) ==
          X_STATUS_SUCCESS);
  REQUIRE(file->retained_device());
  REQUIRE(root_file->retained_device());
  SECTION("Unregister can detach a container with live file handles") {
    REQUIRE(fs.UnregisterDevice("\\Device\\Detached"));
  }
  SECTION(
      "Clear detaches the same container without destroying its live tree") {
    fs.Clear();
  }
  CHECK(fs.GetDevice("\\Device\\Detached") == nullptr);
  CHECK_FALSE(lifetime.expired());
  CHECK((root_file->entry()->attributes() & kFileAttributeDirectory) != 0);
  CHECK(root_file->entry()->absolute_path() == "\\Device\\Detached");
  std::array<uint8_t, 16> bytes{};
  size_t read = 0;
  REQUIRE(file->ReadSync(bytes, 0, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == bytes.size());
  for (size_t i = 0; i < bytes.size(); ++i) {
    CHECK(bytes[i] == i);
  }
  file->Destroy();
  CHECK_FALSE(lifetime.expired());
  root_file->Destroy();
  CHECK(lifetime.expired());
}


TEST_CASE("STFS owned backing rejects extent overflow before provider reads",
          "[stfs][backing][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto wire = fixture.Bytes();
  const auto path = scratch.root / "bounded";
  Write(path, wire);
  auto real = XContentReadBacking::Open(path);
  REQUIRE(real);
  REQUIRE(real->extent() == wire.size());
  auto state = std::make_shared<BackingReadState>();
  ObservedBacking backing(std::move(real), state);
  std::array<uint8_t, 2> output{0xA5, 0xA5};
  size_t transferred = 99;
  REQUIRE(backing.ReadWithStatus(wire.size(), output, &transferred) ==
          X_STATUS_INVALID_PARAMETER);
  REQUIRE(transferred == 0);
  REQUIRE_FALSE(backing.Read(wire.size(), output));
  REQUIRE_FALSE(backing.Read(wire.size() - 1, output));
  REQUIRE_FALSE(backing.Read(UINT64_MAX, output));
  REQUIRE(state->calls == 0);
  REQUIRE((output == std::array<uint8_t, 2>{0xA5, 0xA5}));
  REQUIRE(backing.Read(wire.size(), {}));
  REQUIRE(state->calls == 1);
  REQUIRE(backing.Read(0, output));
  REQUIRE(state->calls == 2);
  REQUIRE(output[0] == uint8_t('P'));
  REQUIRE(output[1] == uint8_t('I'));
}

TEST_CASE("STFS owned backing rejects short header directory and hash reads",
          "[stfs][backing][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto path = scratch.root / "short";
  Write(path, fixture.Bytes());
  auto real = XContentReadBacking::Open(path);
  REQUIRE(real);
  auto state = std::make_shared<BackingReadState>();
  const uint64_t base = xe::round_up(sizeof(XContentContainerHeader),
                                    StfsFixture::kBlock);
  bool header = false;
  SECTION("Short header") { state->short_at = 0; header = true; }
  SECTION("Short directory block") {
    state->short_at = base + StfsFixture::kBlock;
  }
  SECTION("Short hash block") { state->short_at = base; }
  auto device = XContentContainerDevice::CreateContentDevice(
      "", std::make_unique<ObservedBacking>(std::move(real), state));
  REQUIRE(state->calls != 0);
  if (header) {
    REQUIRE_FALSE(device);
  } else {
    REQUIRE(device);
    REQUIRE_FALSE(device->Initialize());
  }
}

TEST_CASE("STFS host and owned backing use identical read-only and paired hashes",
          "[stfs][backing][container-bounds]") {
  StfsScratch scratch;
  const bool readonly_format = GENERATE(true, false);
  StfsFixture fixture(readonly_format);
  const auto path = scratch.root / "same-parser";
  Write(path, fixture.Bytes());
  std::unique_ptr<XContentContainerDevice> device;
  SECTION("Existing host path factory") {
    device = XContentContainerDevice::CreateContentDevice("", path);
    REQUIRE(device);
    REQUIRE(device->GetHostPath() == path);
  }
  SECTION("Already-open owned backing") {
    auto backing = XContentReadBacking::Open(path);
    REQUIRE(backing);
    device = XContentContainerDevice::CreateContentDevice("", std::move(backing));
  }
  REQUIRE(device);
  REQUIRE(device->Initialize());
  REQUIRE(device->title_id() == 0x584111F7);
  REQUIRE(device->GetContainerHeader()
              ->content_metadata.volume_descriptor.stfs.total_block_count == 2);
  auto* entry = static_cast<Device&>(*device).ResolvePath("payload");
  REQUIRE(entry);
  File* raw = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> file(raw,
                                             [](File* f) { f->Destroy(); });
  std::array<uint8_t, 16> bytes{};
  size_t read = 0;
  REQUIRE(file->ReadSync(bytes, 0, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == bytes.size());
  for (size_t i = 0; i != bytes.size(); ++i) { REQUIRE(bytes[i] == i); }
  size_t written = 0;
  REQUIRE(file->WriteSync(bytes, 0, &written) == X_STATUS_ACCESS_DENIED);
  REQUIRE(file->SetLength(0) == X_STATUS_ACCESS_DENIED);
}

TEST_CASE("STFS file reads preserve backing status partial bytes and logical EOF",
          "[stfs][backing][container-bounds]") {
  StfsScratch scratch;
  StfsFixture fixture(false);
  fixture.header->content_metadata.volume_descriptor.stfs.total_block_count = 4;
  SetFile(fixture.directory.entries[0], "payload", 0x1004);
  fixture.directory.entries[0].flags.contiguous = false;
  fixture.hash.entries[1].set_level0_next_block(3);
  fixture.hash.entries[3].set_level0_next_block(0xFFFFFF);
  const size_t base = xe::round_up(sizeof(XContentContainerHeader),
                                 StfsFixture::kBlock);
  const size_t first = base + 3 * StfsFixture::kBlock;
  const size_t second = base + 5 * StfsFixture::kBlock;
  auto wire = fixture.Bytes();
  wire.resize(base + 6 * StfsFixture::kBlock);
  for (size_t i = 0; i < StfsFixture::kBlock; ++i) {
    wire[first + i] = uint8_t(i);
  }
  const std::array<uint8_t, 4> tail{0xA1, 0xA2, 0xA3, 0xA4};
  std::copy(tail.begin(), tail.end(), wire.begin() + second);
  const auto path = scratch.root / "partial-records";
  Write(path, wire);
  auto real = XContentReadBacking::Open(path);
  REQUIRE(real);
  auto state = std::make_shared<BackingReadState>();
  auto device = XContentContainerDevice::CreateContentDevice(
      "", std::make_unique<ObservedBacking>(std::move(real), state));
  REQUIRE(device);
  REQUIRE(device->Initialize());
  auto* entry = static_cast<Device&>(*device).ResolvePath("payload");
  REQUIRE(entry);
  REQUIRE(static_cast<XContentContainerEntry*>(entry)->block_list().size() == 2);
  File* raw = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> file(raw,
                                             [](File* f) { f->Destroy(); });
  const std::array<uint8_t, 8> expected{0xFC, 0xFD, 0xFE, 0xFF,
                                       0xA1, 0xA2, 0xA3, 0xA4};
  std::array<uint8_t, 8> output{};
  size_t transferred = 0;
  REQUIRE(file->ReadSync(output, 0xFFC, &transferred) == X_STATUS_SUCCESS);
  REQUIRE(transferred == output.size());
  REQUIRE(output == expected);

  X_STATUS expected_status = X_STATUS_UNSUCCESSFUL;
  size_t expected_count = 7;
  SECTION("Unexpected physical short after an earlier record") {
    state->short_at = second;
  }
  SECTION("Provider failure after a copied prefix") {
    state->error_at = second;
    state->error_prefix = 2;
    state->error_status = X_STATUS_ACCESS_DENIED;
    expected_status = X_STATUS_ACCESS_DENIED;
    expected_count = 6;
  }
  SECTION("Provider failure before the second record") {
    state->error_at = second;
    state->error_status = X_STATUS(0xC000009D);
    expected_status = X_STATUS(0xC000009D);
    expected_count = 4;
  }
  output.fill(0xCC);
  transferred = 99;
  REQUIRE(file->ReadSync(output, 0xFFC, &transferred) == expected_status);
  REQUIRE(transferred == expected_count);
  REQUIRE(std::equal(output.begin(), output.begin() + expected_count,
                     expected.begin()));
  REQUIRE(std::all_of(output.begin() + expected_count, output.end(),
                      [](uint8_t b) { return b == 0xCC; }));

  // The same open child recovers when this test-only read fault is removed;
  // it is not remounted, manually refreshed or replaced by another source.
  state->short_at.reset();
  state->error_at.reset();
  REQUIRE(file->ReadSync(output, 0xFFC, &transferred) == X_STATUS_SUCCESS);
  REQUIRE(transferred == output.size());
  REQUIRE(output == expected);
  const auto calls = state->calls;
  transferred = 99;
  REQUIRE(file->ReadSync(output, entry->size(), &transferred) ==
          X_STATUS_END_OF_FILE);
  REQUIRE(transferred == 0);
  REQUIRE(state->calls == calls);
  REQUIRE(file->ReadSync(output, entry->size() + 1, &transferred) ==
          X_STATUS_END_OF_FILE);
  REQUIRE(transferred == 0);
  REQUIRE(state->calls == calls);
  REQUIRE(file->ReadSync({}, 0, &transferred) == X_STATUS_SUCCESS);
  REQUIRE(transferred == 0);
  REQUIRE(state->calls == calls);
  output.fill(0xCC);
  REQUIRE(file->ReadSync(output, entry->size() - 2, &transferred) ==
          X_STATUS_SUCCESS);
  REQUIRE(transferred == 2);
  REQUIRE(output[0] == 0xA3);
  REQUIRE(output[1] == 0xA4);
  REQUIRE(std::all_of(output.begin() + 2, output.end(),
                      [](uint8_t b) { return b == 0xCC; }));
}

#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
TEST_CASE("STFS owned handle avoids reopen and survives detached child reads",
          "[stfs][backing][namespace][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto path = scratch.root / "original";
  Write(path, fixture.Bytes());
  std::error_code error;
  auto source = filesystem::HostStorageRoot::Open(scratch.root, true, error);
  REQUIRE(source);
  REQUIRE_FALSE(error);
  std::weak_ptr<filesystem::HostStorageRoot> lifetime = source;
  auto backing = XContentReadBacking::FromFileHandle(
      source->OpenFile("original", FileAccess::kFileReadData, error),
      std::vector<filesystem::GuestHostBacking>{source->GuestBacking()});
  REQUIRE(backing);
  REQUIRE_FALSE(error);
  SECTION("Same owned source") {}
  SECTION("Host pathname replacement does not replace the opened object") {
    std::filesystem::rename(path, scratch.root / "retained-original");
    auto replacement = fixture.Bytes();
    replacement[replacement.size() - StfsFixture::kBlock] = 0xEE;
    Write(path, replacement);
  }
  source.reset();
  REQUIRE_FALSE(lifetime.expired());
  VirtualFileSystem fs;
  auto device = XContentContainerDevice::CreateContentDevice(
      "\\Device\\OwnedStfs", std::move(backing));
  REQUIRE(device);
  REQUIRE(device->Initialize());
  REQUIRE(fs.RegisterDevice(std::move(device)));
  auto* entry = fs.ResolvePath("\\Device\\OwnedStfs\\payload");
  REQUIRE(entry);
  File* file = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &file) == X_STATUS_SUCCESS);
  REQUIRE(fs.UnregisterDevice("\\Device\\OwnedStfs"));
  REQUIRE_FALSE(lifetime.expired());
  std::array<uint8_t, 16> bytes{};
  size_t read = 0;
  REQUIRE(file->ReadSync(bytes, 0, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == bytes.size());
  for (size_t i = 0; i != bytes.size(); ++i) { REQUIRE(bytes[i] == i); }
  file->Destroy();
  REQUIRE(lifetime.expired());
}

TEST_CASE("STFS late short or changed sources never invent payload bytes",
          "[stfs][backing][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  Write(scratch.root / "source", fixture.Bytes());
  std::error_code error;
  auto source = filesystem::HostStorageRoot::Open(scratch.root, true, error);
  REQUIRE(source);
  REQUIRE_FALSE(error);
  auto backing = XContentReadBacking::FromFileHandle(
      source->OpenFile("source", FileAccess::kFileReadData, error),
      std::vector<filesystem::GuestHostBacking>{source->GuestBacking()});
  REQUIRE(backing);
  REQUIRE_FALSE(backing->supports_concurrent_io());
  auto state = std::make_shared<BackingReadState>();
  auto device = XContentContainerDevice::CreateContentDevice(
      "", std::make_unique<ObservedBacking>(std::move(backing), state));
  REQUIRE(device);
  REQUIRE(device->Initialize());
  auto* entry = static_cast<Device&>(*device).ResolvePath("payload");
  REQUIRE(entry);
  File* raw = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> file(raw,
                                             [](File* f) { f->Destroy(); });
  const size_t payload = xe::round_up(sizeof(XContentContainerHeader),
                                     StfsFixture::kBlock) +
                         2 * StfsFixture::kBlock;
  bool short_read = false;
  X_STATUS expected = X_STATUS_UNSUCCESSFUL;
  SECTION("Retired source") {
    source->Retire();
    expected = X_STATUS(0xC000009D);  // Existing no_such_device mapping.
  }
  SECTION("Removed source namespace") {
    std::filesystem::rename(scratch.root, scratch.root.string() + "-removed");
    // Keep the bytes under the scratch owner's teardown path, not under the
    // old retained capability spelling. No file is removed by this control.
    scratch.root = scratch.root.string() + "-removed";
    expected = X_STATUS(0xC000009D);
  }
  SECTION("Shrunk backing") {
    std::filesystem::resize_file(scratch.root / "source", payload + 8);
  }
  SECTION("Grown backing") {
    std::filesystem::resize_file(scratch.root / "source",
                                  fixture.Bytes().size() + 1);
  }
  SECTION("Short payload after initialization") {
    state->short_at = payload;
    short_read = true;
  }
  std::array<uint8_t, 16> output;
  output.fill(0xA5);
  size_t transferred = 99;
  REQUIRE(file->ReadSync(output, 0, &transferred) == expected);
  REQUIRE(transferred == (short_read ? 15 : 0));
  REQUIRE(output.back() == 0xA5);
  if (short_read) {
    REQUIRE(output.front() == 0);
    REQUIRE(output[14] == 14);
  } else {
    REQUIRE(std::all_of(output.begin(), output.end(),
                        [](uint8_t b) { return b == 0xA5; }));
  }
}

TEST_CASE("STFS already-open VFS backing retains its retiring parent device",
          "[stfs][backing][namespace][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  Write(scratch.root / "source", fixture.Bytes());
  VirtualFileSystem parents;
  auto parent = std::make_unique<HostPathDevice>("Backing:", scratch.root, true);
  REQUIRE(parent->Initialize());
  REQUIRE(parents.RegisterDevice(std::move(parent)));
  auto held_parent = parents.AcquireDevice("Backing:");
  std::weak_ptr<Device> lifetime = held_parent;
  auto* package = parents.ResolvePath("Backing:\\source");
  REQUIRE(package);
  // A retained backing from another graph cannot publish a child here.
  VirtualFileSystem foreign;
  auto rejected = XContentContainerDevice::CreateContentDevice("Foreign:", package);
  REQUIRE(rejected); REQUIRE(rejected->Initialize());
  REQUIRE_FALSE(foreign.RegisterDevice(std::move(rejected)));
  REQUIRE(parents.AcquireDevice("Backing:") == held_parent);
  auto child = XContentContainerDevice::CreateContentDevice("Child:", package);
  REQUIRE(child);
  REQUIRE(child->package_entry() == package);
  REQUIRE(child->Initialize());
  REQUIRE(parents.RegisterDevice(std::move(child)));
  auto* entry = parents.ResolvePath("Child:\\payload");
  REQUIRE(entry);
  File* file = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &file) == X_STATUS_SUCCESS);
  held_parent.reset();
  parents.Clear();
  REQUIRE_FALSE(lifetime.expired());
  std::array<uint8_t, 16> output;
  output.fill(0xA5);
  size_t read = 0;
  REQUIRE(file->ReadSync(output, 0, &read) == X_STATUS(0xC000009D));
  REQUIRE(read == 0);
  REQUIRE(std::all_of(output.begin(), output.end(),
                      [](uint8_t b) { return b == 0xA5; }));
  file->Destroy();
  REQUIRE(lifetime.expired());
}


TEST_CASE("STFS read-only admission preserves rejected mutable file ownership",
          "[stfs][backing][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto wire = fixture.Bytes();
  const auto path = scratch.root / "source";
  Write(path, wire);
  VirtualFileSystem fs;
  auto parent = std::make_unique<HostPathDevice>("Backing:", scratch.root, false);
  REQUIRE(parent->Initialize());
  REQUIRE(fs.RegisterDevice(std::move(parent)));

  // A normal read on a writable source remains useful; no blanket readonly
  // source policy is used to make the rejection controls pass.
  File* reader = nullptr;
  FileAction action;
  REQUIRE(fs.OpenFile(nullptr, "Backing:\\source", FileDisposition::kOpen,
                      FileAccess::kFileReadData, false, true, &reader,
                      &action) == X_STATUS_SUCCESS);
  auto safe = XContentReadBacking::FromFile(reader);
  REQUIRE(safe);
  REQUIRE(reader == nullptr);
  std::array<uint8_t, 4> magic{};
  REQUIRE(safe->Read(0, magic));
  REQUIRE((magic == std::array<uint8_t, 4>{'P', 'I', 'R', 'S'}));
  safe.reset();

  enum class Mode { kReadWrite, kReadAppend, kGenericAll,
                    kReadOverwrite, kPendingEntry, kDeleteOnClose };
  const auto mode = GENERATE(Mode::kReadWrite, Mode::kReadAppend,
                             Mode::kGenericAll, Mode::kReadOverwrite,
                             Mode::kPendingEntry, Mode::kDeleteOnClose);
  uint32_t access = FileAccess::kFileReadData;
  if (mode == Mode::kReadWrite) { access |= FileAccess::kFileWriteData; }
  if (mode == Mode::kReadAppend) { access |= FileAccess::kFileAppendData; }
  if (mode == Mode::kGenericAll) { access = FileAccess::kGenericAll; }
  if (mode == Mode::kPendingEntry) {
    auto* pending = fs.ResolvePath("Backing:\\source");
    REQUIRE(pending);
    const auto reserved = pending->OverwriteInPlace();
    REQUIRE(reserved.supported);
    REQUIRE(reserved.status == X_STATUS_SUCCESS);
    REQUIRE_FALSE(XContentContainerDevice::CreateContentDevice("", pending));
    REQUIRE(std::filesystem::file_size(path) == wire.size());
  }
  File* file = nullptr;
  REQUIRE(fs.OpenFile(nullptr, "Backing:\\source",
                      mode == Mode::kReadOverwrite
                          ? FileDisposition::kOverwrite
                          : FileDisposition::kOpen,
                      access, false, true, &file, &action) == X_STATUS_SUCCESS);
  REQUIRE(file);
  if (mode == Mode::kDeleteOnClose) { file->entry()->SetForDeletion(true); }
  if (mode == Mode::kReadOverwrite || mode == Mode::kPendingEntry) {
    REQUIRE(file->file_access() == FileAccess::kFileReadData);
    REQUIRE(file->entry()->size() == 0);
    REQUIRE_FALSE(XContentContainerDevice::CreateContentDevice("", file->entry()));
  }
  File* const original = file;
  auto rejected = XContentReadBacking::FromFile(file);
  REQUIRE_FALSE(rejected);
  REQUIRE(file == original);
  REQUIRE(std::filesystem::file_size(path) == wire.size());
  {
    std::ifstream physical(path, std::ios::binary);
    const std::vector<uint8_t> actual{std::istreambuf_iterator<char>(physical),
                                      std::istreambuf_iterator<char>()};
    REQUIRE(actual == wire);
  }

  // Only the original owner closes it. The real pending overwrite/deletion
  // then commits, proving rejection neither closed nor prematurely repaired it.
  file->Destroy();
  file = nullptr;
  if (mode == Mode::kReadOverwrite || mode == Mode::kPendingEntry) {
    REQUIRE(std::filesystem::file_size(path) == 0);
  } else if (mode == Mode::kDeleteOnClose) {
    REQUIRE_FALSE(std::filesystem::exists(path));
  } else {
    REQUIRE(std::filesystem::file_size(path) == wire.size());
  }
}
#endif  // XE_PLATFORM_LINUX || XE_PLATFORM_MAC


TEST_CASE("STFS shared backing borrows owner and captures real opened extent",
          "[stfs][backing][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  auto bytes = fixture.Bytes();
  Write(scratch.root / "package", bytes);
  VirtualFileSystem fs;
  auto source = std::make_unique<HostPathDevice>(
      "\\Device\\SharedPackageSource", scratch.root, true);
  REQUIRE(source->Initialize()); REQUIRE(fs.RegisterDevice(std::move(source)));
  auto* entry = fs.ResolvePath("\\Device\\SharedPackageSource\\package");
  REQUIRE(entry);
  const auto cached_size = entry->size();
  // Capture actual opened EOF after a genuine host grow, not cached Entry size.
  bytes.resize(bytes.size() + 0x1000, 0xCC);
  Write(scratch.root / "package", bytes);
  File* raw = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
  auto owner = std::shared_ptr<File>(raw, [](File* file) { file->Destroy(); });
  std::weak_ptr<File> lifetime = owner;
  auto backing = XContentReadBacking::FromSharedFile(owner);
  REQUIRE(backing);
  CHECK(backing->extent() == bytes.size());
  CHECK(backing->extent() > cached_size);
  auto alias = owner;
  owner.reset();
  REQUIRE_FALSE(lifetime.expired());
  auto device = XContentContainerDevice::CreateContentDevice(
      "\\Device\\SharedPackage", std::move(backing));
  REQUIRE(device); REQUIRE(device->Initialize());
  REQUIRE(fs.RegisterDevice(std::move(device)));
  auto* member = fs.ResolvePath("\\Device\\SharedPackage\\payload");
  REQUIRE(member);
  File* child = nullptr;
  REQUIRE(member->Open(FileAccess::kFileReadData, &child) == X_STATUS_SUCCESS);
  alias.reset();
  REQUIRE(fs.UnregisterDevice("\\Device\\SharedPackage"));
  REQUIRE_FALSE(lifetime.expired());
  std::array<uint8_t, 16> out{};
  size_t read = 0;
  REQUIRE(child->ReadSync(out, 0, &read) == X_STATUS_SUCCESS);
  REQUIRE(read == out.size());
  for (size_t i = 0; i != out.size(); ++i) { CHECK(out[i] == i); }
  child->Destroy();
  CHECK(lifetime.expired());
}

TEST_CASE("STFS shared backing refusal leaves mutable ownership untouched",
          "[stfs][backing][ownership]") {
  StfsScratch scratch;
  StfsFixture fixture;
  const auto bytes = fixture.Bytes();
  Write(scratch.root / "package", bytes);
  VirtualFileSystem fs;
  auto source = std::make_unique<HostPathDevice>(
      "\\Device\\SharedMutable", scratch.root, false);
  REQUIRE(source->Initialize()); REQUIRE(fs.RegisterDevice(std::move(source)));
  auto* entry = fs.ResolvePath("\\Device\\SharedMutable\\package");
  REQUIRE(entry);
  File* raw = nullptr;
  REQUIRE(entry->Open(FileAccess::kFileReadData | FileAccess::kFileWriteData,
                       &raw) == X_STATUS_SUCCESS);
  auto owner = std::shared_ptr<File>(raw, [](File* file) { file->Destroy(); });
  const auto before = owner.use_count();
  CHECK_FALSE(XContentReadBacking::FromSharedFile(owner));
  CHECK(owner.get() == raw);
  CHECK(owner.use_count() == before);
  std::array<uint8_t, 4> out{};
  size_t read = 0;
  REQUIRE(raw->ReadSync(out, 0, &read) == X_STATUS_SUCCESS);
  CHECK((out == std::array<uint8_t, 4>{'P', 'I', 'R', 'S'}));
  CHECK(read == out.size());
  owner.reset();
  std::ifstream input(scratch.root / "package", std::ios::binary);
  std::vector<uint8_t> actual((std::istreambuf_iterator<char>(input)), {});
  CHECK(actual == bytes);
}


namespace {
// Detached synthetic bytes only. Real source/File/PIS authority remains with
// the production consumer; this fixture executes the actual format producer
// and the existing full STFS device/reader, not a shadow serializer.
class LogicalSnapshotSource final
    : public filesystem::ContentPackageStreamSource {
 public:
  void Add(std::filesystem::path path, std::vector<uint8_t> bytes,
           bool directory = false) {
    metadata.push_back({path, 0x54CA, 0x9DBD, 0x54CA, 0x9DBD});
    rows.push_back({std::move(path), bytes.size(), directory});
    data.push_back(std::move(bytes));
  }
  std::span<const filesystem::ContentPackageStreamMember> members()
      const override {
    return rows;
  }
  filesystem::FileIoResult Read(size_t member, uint64_t offset,
                                std::span<uint8_t> output) override {
    ++reads;
    if (member >= data.size() || offset > data[member].size() ||
        output.size() > data[member].size() - offset)
      return {std::make_error_code(std::errc::invalid_argument), 0};
    size_t count = output.size();
    if ((short_read || read_error) && count) --count;
    std::copy_n(data[member].data() + offset, count, output.data());
    return {read_error ? std::make_error_code(std::errc::io_error)
                       : std::error_code{},
            count};
  }
  std::error_code CheckCurrent() const override {
    ++current_checks;
    return stale_before_read || (change_after_read && reads)
               ? std::make_error_code(std::errc::state_not_recoverable)
               : std::error_code{};
  }
  std::vector<filesystem::ContentPackageStreamMember> rows;
  std::vector<std::vector<uint8_t>> data;
  std::vector<StfsSnapshotMetadata> metadata;
  size_t reads = 0;
  mutable size_t current_checks = 0;
  bool short_read = false, read_error = false, change_after_read = false;
  bool stale_before_read = false;
};
std::unique_ptr<XContentContainerDevice> OpenLogicalSnapshot(
    const std::filesystem::path& path, const StfsLogicalSnapshot& snapshot) {
  // Reuse the real package parser; zero signature bytes here make no retail
  // signing claim and are never used by the native signed-Header producer.
  StfsFixture header(false);
  std::memcpy(&header.header->content_metadata.volume_descriptor.stfs,
              snapshot.descriptor().data(), snapshot.descriptor().size());
  header.header->content_metadata.content_size = snapshot.payload_bytes();
  const size_t base =
      xe::round_up(sizeof(XContentContainerHeader), size_t(4096));
  std::vector<uint8_t> wire(base + snapshot.block_image().size());
  std::memcpy(wire.data(), header.header.get(),
              sizeof(XContentContainerHeader));
  std::copy(snapshot.block_image().begin(), snapshot.block_image().end(),
            wire.begin() + base);
  Write(path, wire);
  auto device = XContentContainerDevice::CreateContentDevice("", path);
  REQUIRE(device);
  REQUIRE(device->Initialize());
  return device;
}
std::vector<uint8_t> ReadLogicalMember(Device& device, const char* path) {
  auto* entry = device.ResolvePath(path);
  REQUIRE(entry);
  File* raw = nullptr;
  REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &raw) ==
          X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> file(
      raw, [](File* owned) { owned->Destroy(); });
  std::vector<uint8_t> bytes(entry->size());
  size_t count = 0;
  if (!bytes.empty()) {
    REQUIRE(file->ReadSync(bytes, 0, &count) == X_STATUS_SUCCESS);
    REQUIRE(count == bytes.size());
  }
  return bytes;
}
}  // namespace

TEST_CASE(
    "Logical STFS empty format has real directory allocation and a golden "
    "descriptor",
    "[stfs][logical_snapshot][empty]") {
  LogicalSnapshotSource source;
  std::error_code error;
  const auto snapshot =
      StfsLogicalSnapshot::Build(source, source.metadata, error);
  REQUIRE(snapshot);
  REQUIRE_FALSE(error);
  CHECK(snapshot->member_count() == 0);
  CHECK(snapshot->payload_bytes() == 0);
  CHECK(source.reads == 0);
  CHECK(source.current_checks <= 2);
  const std::array<uint8_t, 36> expected{
      0x24, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xDA, 0x4F, 0x6D, 0x76,
      0x0F, 0x4B, 0x80, 0x34, 0x5A, 0xFA, 0x45, 0xFF, 0xB8, 0x89, 0xC3, 0xD4,
      0xF3, 0x15, 0xC1, 0xB9, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
  // Independent SHA1 golden: zero4096 directory, L0 entry SHA1(directory),
  // allocation2 + nextFFFFFF; remaining table entries/padding zero.
  CHECK(snapshot->descriptor() == expected);
  REQUIRE(snapshot->block_image().size() == 3 * 4096);
  CHECK(std::equal(snapshot->block_image().begin(),
                   snapshot->block_image().begin() + 4096,
                   snapshot->block_image().begin() + 4096));
  CHECK(std::all_of(snapshot->block_image().begin() + 8192,
                    snapshot->block_image().end(),
                    [](uint8_t b) { return b == 0; }));
  StfsScratch scratch;
  auto device = OpenLogicalSnapshot(scratch.root / "empty", *snapshot);
  CHECK_FALSE(static_cast<Device&>(*device).ResolvePath("missing"));
}

TEST_CASE(
    "Logical STFS complete members preserve bytes metadata and deterministic "
    "restart layout",
    "[stfs][logical_snapshot][roundtrip]") {
  // Synthetic UTC FILETIME fixture with an explicit creation value. This is
  // not generic batch ctime or evidence of native filesystem acceptance.
  filesystem::FileInfo actual{};
  actual.create_timestamp = 132993639580000000ull;
  actual.write_timestamp = actual.create_timestamp + 10000000ull;  // odd second
  std::error_code metadata_error;
  const auto encoded =
      StfsSnapshotMetadata::FromFileInfo("payload", actual, metadata_error);
  REQUIRE(encoded);
  REQUIRE_FALSE(metadata_error);
  CHECK(encoded->create_date == 0x54CA);
  CHECK(encoded->create_time == 0x9DBD);
  CHECK(encoded->modified_date == 0x54CA);
  CHECK(encoded->modified_time == 0x9DBD);
  actual.write_timestamp = 0;
  CHECK_FALSE(
      StfsSnapshotMetadata::FromFileInfo("payload", actual, metadata_error));
  CHECK(metadata_error == std::errc::operation_not_supported);
  LogicalSnapshotSource source;
  std::vector<uint8_t> wanted(0x1001);
  for (size_t i = 0; i < wanted.size(); ++i) wanted[i] = uint8_t(i * 17);
  source.Add("Assets", {}, true);
  source.Add("Assets/payload", wanted);
  source.Add("empty", {});
  source.Add("other", {0x92, 0, 0xFB});
  std::error_code error;
  const auto original =
      StfsLogicalSnapshot::Build(source, source.metadata, error);
  REQUIRE(original);
  REQUIRE_FALSE(error);
  // The real adapter's currentness check validates every physical byte. Its
  // invocation count stays bounded independently of member count; repeated
  // row checks would turn this one complete immutable capture quadratic.
  CHECK(source.current_checks <= 2);
  StfsScratch scratch;
  auto device = OpenLogicalSnapshot(scratch.root / "nested", *original);
  CHECK(ReadLogicalMember(*device, "Assets\\payload") == wanted);
  CHECK(ReadLogicalMember(*device, "empty").empty());
  CHECK(ReadLogicalMember(*device, "other") ==
        (std::vector<uint8_t>{0x92, 0, 0xFB}));
  auto* entry = static_cast<Device&>(*device).ResolvePath("Assets\\payload");
  REQUIRE(entry);
  CHECK(entry->create_timestamp() == decode_fat_timestamp(0x54CA, 0x9DBD));
  CHECK(entry->write_timestamp() == decode_fat_timestamp(0x54CA, 0x9DBD));
  // A fresh producer and different enumeration order reconstruct the SAME
  // virtual map without rewriting or packing any source folder/library.
  LogicalSnapshotSource restarted;
  for (size_t i = source.rows.size(); i-- != 0;)
    restarted.Add(source.rows[i].relative, source.data[i],
                  source.rows[i].directory);
  const auto same =
      StfsLogicalSnapshot::Build(restarted, restarted.metadata, error);
  REQUIRE(same);
  REQUIRE_FALSE(error);
  CHECK(same->descriptor() == original->descriptor());
  CHECK(std::equal(same->block_image().begin(), same->block_image().end(),
                   original->block_image().begin(),
                   original->block_image().end()));
  const auto saved = original->descriptor();
  source.data[1][0] ^= 0x80;  // SAME length/name/date; actual bytes changed.
  const auto changed =
      StfsLogicalSnapshot::Build(source, source.metadata, error);
  REQUIRE(changed);
  REQUIRE_FALSE(error);
  CHECK(changed->descriptor() != saved);
  CHECK(original->descriptor() == saved);
  auto changed_device = OpenLogicalSnapshot(scratch.root / "changed", *changed);
  wanted[0] ^= 0x80;
  CHECK(ReadLogicalMember(*changed_device, "Assets\\payload") == wanted);
  // A real three-block directory chain also preserves parent ordinals across
  // table boundaries; zero-size entries never gain fabricated payload bytes.
  LogicalSnapshotSource many;
  many.Add("Assets", {}, true);
  for (unsigned i = 0; i < 129; ++i)
    many.Add("Assets/file_" + std::to_string(i), {});
  many.Add("Assets/last", {0xD2});
  const auto tables = StfsLogicalSnapshot::Build(many, many.metadata, error);
  REQUIRE(tables);
  REQUIRE_FALSE(error);
  StfsVolumeDescriptor table_descriptor{};
  std::memcpy(&table_descriptor, tables->descriptor().data(),
              sizeof(table_descriptor));
  CHECK(table_descriptor.file_table_block_count == 3);
  auto table_device = OpenLogicalSnapshot(scratch.root / "many", *tables);
  CHECK(ReadLogicalMember(*table_device, "Assets\\file_0").empty());
  CHECK(ReadLogicalMember(*table_device, "Assets\\file_128").empty());
  CHECK(ReadLogicalMember(*table_device, "Assets\\last") ==
        std::vector<uint8_t>{0xD2});
}

TEST_CASE(
    "Logical STFS hash trees round trip exact full levels and their successors",
    "[stfs][logical_snapshot][hash_boundary]") {
  for (const uint32_t blocks : {170u, 171u, 28900u, 28901u}) {
    DYNAMIC_SECTION("logical data blocks " << blocks) {
      LogicalSnapshotSource source;
      std::vector<uint8_t> wanted(size_t(blocks - 1) * 4096);
      wanted.back() = 0xC1;
      source.Add("payload", std::move(wanted));
      std::error_code error;
      const auto snapshot =
          StfsLogicalSnapshot::Build(source, source.metadata, error);
      REQUIRE(snapshot);
      REQUIRE_FALSE(error);
      StfsVolumeDescriptor descriptor{};
      std::memcpy(&descriptor, snapshot->descriptor().data(),
                  sizeof(descriptor));
      const auto proof_reads=source.reads;
      const auto metadata_proof=StfsCanonicalMetadataProof::Capture(*snapshot,error);
      REQUIRE(metadata_proof);REQUIRE_FALSE(error);CHECK(source.reads==proof_reads);
      const auto proof_wire=metadata_proof->Encode();
      CHECK(StfsCanonicalMetadataProof::Decode(proof_wire,snapshot->descriptor(),error));
      CHECK_FALSE(error);
      REQUIRE(descriptor.total_block_count == blocks);
      REQUIRE(descriptor.free_block_count == 0);
      REQUIRE(descriptor.file_table_block_count == 1);
      const uint64_t top = blocks <= 170 ? 0 : blocks <= 28900 ? 172 : 29242;
      REQUIRE((top + 2) * 4096 <= snapshot->block_image().size());
      std::array<uint8_t, 20> digest{};
      REQUIRE(mbedtls_sha1(snapshot->block_image().data() + top * 4096, 4096,
                           digest.data()) == 0);
      CHECK(std::equal(digest.begin(), digest.end(),
                       descriptor.top_hash_table_hash));
      // Scalar golden roots were independently derived from the native wire
      // fields, fixed zero/data hashes, and the exact 170/28900 tree geometry.
      // The host parser below is structural; this also checks real hash bytes,
      // rather than merely hashing the producer's own returned root again.
      const std::map<uint32_t, std::array<uint8_t, 20>> golden{
          {170, {0x3f, 0xcd, 0x3f, 0xa0, 0x8f, 0xa8, 0xa9, 0x58, 0x0c, 0x57,
                 0x88, 0xfb, 0xd5, 0x5d, 0x6c, 0x1c, 0xd1, 0x08, 0xfe, 0x59}},
          {171, {0x60, 0xef, 0x76, 0x06, 0x6f, 0x36, 0x46, 0x36, 0xcf, 0x5a,
                 0xe9, 0x14, 0x0a, 0x26, 0x0f, 0xb6, 0x14, 0xa9, 0x3e, 0x9f}},
          {28900, {0x47, 0x09, 0x62, 0x11, 0x2d, 0x74, 0x16, 0xb7, 0x6a, 0xea,
                   0xb6, 0x1e, 0xf2, 0xad, 0xcf, 0xed, 0xde, 0x06, 0x49, 0xd3}},
          {28901,
           {0xd7, 0xf3, 0x36, 0xf0, 0xec, 0x4b, 0x45, 0xcb, 0x2f, 0x83,
            0x0f, 0x66, 0xc6, 0xf2, 0xc5, 0xe0, 0xe2, 0x0b, 0xec, 0x72}}};
      CHECK(std::equal(golden.at(blocks).begin(), golden.at(blocks).end(),
                       descriptor.top_hash_table_hash));
      // Independent first data-block hash proves directory bytes participate,
      // and both physical resiliency copies contain the same real table.
      REQUIRE(mbedtls_sha1(snapshot->block_image().data() + 8192, 4096,
                           digest.data()) == 0);
      CHECK(std::equal(digest.begin(), digest.end(),
                       snapshot->block_image().begin()));
      CHECK(std::equal(snapshot->block_image().begin(),
                       snapshot->block_image().begin() + 4096,
                       snapshot->block_image().begin() + 4096));
      StfsScratch scratch;
      auto device = OpenLogicalSnapshot(scratch.root / "boundary", *snapshot);
      auto* entry = static_cast<Device&>(*device).ResolvePath("payload");
      REQUIRE(entry);
      File* raw = nullptr;
      REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &raw) ==
              X_STATUS_SUCCESS);
      std::unique_ptr<File, void (*)(File*)> file(
          raw, [](File* f) { f->Destroy(); });
      std::array<uint8_t, 16> last{};
      size_t count = 0;
      REQUIRE(file->ReadSync(last, entry->size() - last.size(), &count) ==
              X_STATUS_SUCCESS);
      CHECK(count == last.size());
      CHECK(last.back() == 0xC1);
      CHECK(std::all_of(last.begin(), last.end() - 1,
                        [](uint8_t b) { return b == 0; }));
    }
  }
}

TEST_CASE(
    "Logical STFS refuses incomplete sources and unsupported layouts without "
    "output",
    "[stfs][logical_snapshot][refusal]") {
  LogicalSnapshotSource source;
  source.Add("payload", {1, 0, 0xFF});
  std::error_code error;
  const auto old = StfsLogicalSnapshot::Build(source, source.metadata, error);
  REQUIRE(old);
  REQUIRE_FALSE(error);
  const auto unchanged = old->descriptor();
  std::errc expected = std::errc::operation_not_supported;
  SECTION("short real source read") {
    source.short_read = true;
    expected = std::errc::io_error;
  }
  SECTION("source error after copied prefix") {
    source.read_error = true;
    expected = std::errc::io_error;
  }
  SECTION("source is already stale before any member read") {
    source.stale_before_read = true;
    expected = std::errc::state_not_recoverable;
  }
  SECTION("source becomes stale during complete capture") {
    source.reads = 0;
    source.change_after_read = true;
    expected = std::errc::state_not_recoverable;
  }
  SECTION("missing parent is not fabricated") {
    source.rows[0].relative = "missing/child";
    source.metadata[0].relative = "missing/child";
    expected = std::errc::invalid_argument;
  }
  SECTION("case-colliding members are not collapsed") {
    source.Add("PAYLOAD", {9});
    expected = std::errc::file_exists;
  }
  SECTION("overlong native leaf is not truncated") {
    source.rows[0].relative = std::string(41, 'x');
    source.metadata[0].relative = source.rows[0].relative;
  }
  SECTION("POSIX UTF8 is not mislabeled as Win1252") {
    source.rows[0].relative = "name_\xC3\xA9";
    source.metadata[0].relative = source.rows[0].relative;
  }
  SECTION("directory payload is not silently discarded") {
    source.rows[0].directory = true;
  }
  SECTION("missing metadata is not manufactured") { source.metadata.clear(); }
  SECTION("member capacity refuses before source reads") {
    for (size_t i = 0; i < StfsLogicalSnapshot::kMaximumMembers; ++i)
      source.Add("file_" + std::to_string(i), {});
  }
  SECTION("metadata must belong to the actual same member") {
    source.metadata[0].relative = "other";
  }
  SECTION(
      "bounded host snapshot refuses larger content before allocation or "
      "reads") {
    source.rows[0].size = StfsLogicalSnapshot::kMaximumPayloadBytes + 1;
    expected = std::errc::file_too_large;
  }
  const auto reads_before_attempt = source.reads;
  const auto failed =
      StfsLogicalSnapshot::Build(source, source.metadata, error);
  if (source.stale_before_read) CHECK(source.reads == reads_before_attempt);
  CHECK_FALSE(failed);
  CHECK(error == expected);
  CHECK(old->descriptor() == unchanged);
}

TEST_CASE("Canonical metadata proof authenticates native tables without carrying member payloads",
          "[stfs][canonical_metadata_proof][metadata][integrity]") {
 LogicalSnapshotSource source;source.Add("Assets",{},true);
 std::vector<uint8_t> wanted(4099,0xA6);wanted.back()=0x43;
 source.Add("Assets/picture",wanted);source.Add("unknown",{});
 source.metadata[2]={"unknown",0,0,0,0};
 std::error_code error;const auto logical=StfsLogicalSnapshot::Build(source,source.metadata,error);
 REQUIRE(logical);REQUIRE_FALSE(error);const auto reads=source.reads,checks=source.current_checks;
 const auto proof=StfsCanonicalMetadataProof::Capture(*logical,error);
 REQUIRE(proof);REQUIRE_FALSE(error);CHECK(source.reads==reads);CHECK(source.current_checks==checks);
 const auto encoded=proof->Encode();CHECK(encoded.size()<logical->block_image().size());
 const auto restarted=StfsCanonicalMetadataProof::Decode(encoded,logical->descriptor(),error);
 REQUIRE(restarted);REQUIRE_FALSE(error);CHECK(restarted->Encode()==encoded);CHECK(restarted->rows().size()==3);
 const auto* row=restarted->Find("assets/PICTURE");REQUIRE(row);
 CHECK(row->relative=="Assets/picture");CHECK(row->size==4099);CHECK(row->entry_index==1);
 CHECK(row->start_block==1);CHECK(row->block_count==2);CHECK_FALSE(row->directory);
 const auto* unknown=restarted->Find("unknown");REQUIRE(unknown);
 const auto times=unknown->metadata.FileTimes(error);REQUIRE(times);CHECK((*times)[0]==0);CHECK((*times)[1]==0);
 CHECK_FALSE(restarted->Find("Assets/../unknown"));CHECK_FALSE(restarted->Find("/unknown"));
 std::array<uint8_t,4096> first{},last{};std::copy_n(wanted.data(),4096,first.data());
 std::copy(wanted.begin()+4096,wanted.end(),last.begin());
 CHECK_FALSE(restarted->VerifyMemberBlock("Assets/picture",0,first));
 CHECK_FALSE(restarted->VerifyMemberBlock("Assets/picture",1,last));
 last.back()=1;CHECK(restarted->VerifyMemberBlock("Assets/picture",1,last)==std::errc::bad_message);
 CHECK(restarted->VerifyMemberBlock("Assets",0,first)==std::errc::invalid_argument);
 CHECK(restarted->VerifyMemberBlock("unknown",0,first)==std::errc::invalid_argument);
 CHECK(restarted->VerifyMemberBlock("Assets/picture",2,first)==std::errc::invalid_argument);
 auto moved=source.metadata[1].WithCreationFileTime(0,error);REQUIRE(moved);
 CHECK(moved->create_date==0);CHECK(moved->create_time==0);
 CHECK(moved->modified_date==source.metadata[1].modified_date);CHECK(moved->modified_time==source.metadata[1].modified_time);
 CHECK_FALSE(moved->WithCreationFileTime(1,error));CHECK(error==std::errc::operation_not_supported);
}
TEST_CASE("Canonical metadata proof refuses damaged detached or noncanonical epochs",
          "[stfs][canonical_metadata_proof][refusal][restart]") {
 LogicalSnapshotSource source;source.Add("member",{1,2,3});std::error_code error;
 const auto logical=StfsLogicalSnapshot::Build(source,source.metadata,error);REQUIRE(logical);
 const auto proof=StfsCanonicalMetadataProof::Capture(*logical,error);REQUIRE(proof);
 auto bytes=proof->Encode();auto descriptor=logical->descriptor();
 SECTION("every selected native block participates in root proof") {
  for(size_t off=52;off<bytes.size();off+=4100){auto changed=bytes;changed[off+4]^=0x80;
   CHECK_FALSE(StfsCanonicalMetadataProof::Decode(changed,descriptor,error));CHECK(error==std::errc::bad_message);}
  return;
 }
 SECTION("truncated block") {bytes.pop_back();}
 SECTION("extra bytes") {bytes.push_back(0);}
 SECTION("unsupported schema") {bytes[11]=2;}
 SECTION("proof from another Header epoch") {descriptor[8]^=1;}
 SECTION("imported read-only native layout is not canonical authority") {descriptor[2]=1;bytes[14]=1;}
 SECTION("duplicate physical block") {REQUIRE(bytes.size()>=52+8200);std::copy_n(bytes.data()+52,4,bytes.data()+52+4100);}
 CHECK_FALSE(StfsCanonicalMetadataProof::Decode(bytes,descriptor,error));CHECK(error==std::errc::bad_message);
 CHECK(proof->Find("member")); // Old immutable epoch remains readable.
}
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
TEST_CASE("Canonical metadata view joins one real Header census and ordinary source lifetime",
          "[stfs][canonical_metadata_proof][source][lifetime]") {
 StfsScratch scratch;const std::filesystem::path package="E000000000000001/FFFE07D1/00010000/E000000000000001";
 const auto header_path=package.parent_path().parent_path()/"Headers"/package.parent_path().filename()/(package.filename().string()+".header");
 const auto content=scratch.root/"Content";std::filesystem::create_directories(content/package);
 std::filesystem::create_directories((content/header_path).parent_path());
 const std::vector<uint8_t> wanted{1,4,9,16};Write(content/package/"opaque",wanted);
 LogicalSnapshotSource source;source.Add("opaque",wanted);std::error_code error;
 const auto logical=StfsLogicalSnapshot::Build(source,source.metadata,error);REQUIRE(logical);
 const auto proof=StfsCanonicalMetadataProof::Capture(*logical,error);REQUIRE(proof);
 XContentContainerHeader header{};header.content_header.magic=XContentPackageType::kCon;
 header.content_header.header_size=sizeof(header);header.content_metadata.volume_type=XContentVolumeType::kStfs;
 std::memcpy(&header.content_metadata.volume_descriptor.stfs,logical->descriptor().data(),36);
 std::vector<uint8_t> header_bytes(sizeof(header));std::memcpy(header_bytes.data(),&header,sizeof(header));Write(content/header_path,header_bytes);
 auto root=filesystem::HostStorageRoot::Open(content,false,error);REQUIRE(root);REQUIRE_FALSE(error);
 auto member=root->Subroot(package,false,error);REQUIRE(member);
 auto layout=root->CaptureContentLayout(package,error);REQUIRE(layout);REQUIRE_FALSE(error);
 auto token=root->CaptureSnapshot(header_path,header_bytes.size(),error,true);REQUIRE(token);REQUIRE_FALSE(error);
 SECTION("actual source cancellation refuses admission without losing immutable proof") {
  root->Retire();CHECK_FALSE(StfsCanonicalMetadataTestAccess::Guard(*layout,token,error));
  CHECK(error==std::errc::no_such_device);CHECK(proof->Find("opaque"));return;
 }
 SECTION("metadata IO is refused under actual GCRC") {
  auto held=global_critical_region::AcquireDirect();
  CHECK_FALSE(StfsCanonicalMetadataTestAccess::Guard(*layout,token,error));
  CHECK(error==std::errc::permission_denied);return;
 }
 SECTION("complete member census change refuses") {
  Write(content/package/"added",{7});CHECK_FALSE(StfsCanonicalMetadataTestAccess::Guard(*layout,token,error));
  CHECK(error==std::errc::state_not_recoverable);return;
 }
 SECTION("same-byte foreign Header is not source authority") {
  const auto foreign=scratch.root/"other";std::filesystem::create_directories((foreign/header_path).parent_path());
  Write(foreign/header_path,header_bytes);auto other=filesystem::HostStorageRoot::Open(foreign,false,error);REQUIRE(other);
  auto foreign_header=other->CaptureSnapshot(header_path,header_bytes.size(),error,true);REQUIRE(foreign_header);
  CHECK_FALSE(StfsCanonicalMetadataTestAccess::Guard(*layout,foreign_header,error));CHECK(error==std::errc::permission_denied);return;
 }
 SECTION("actual Header replacement invalidates original token") {
  Write(content/"new-header",header_bytes);std::filesystem::rename(content/"new-header",content/header_path);
  CHECK_FALSE(StfsCanonicalMetadataTestAccess::Guard(*layout,token,error));CHECK(error==std::errc::state_not_recoverable);return;
 }
 SECTION("metadata proof and lazy payload integrity are distinct") {
  const auto stamp=std::filesystem::last_write_time(content/package/"opaque");
  Write(content/package/"opaque",{1,4,9,17});std::filesystem::last_write_time(content/package/"opaque",stamp);
  auto guard=StfsCanonicalMetadataTestAccess::Guard(*layout,token,error);REQUIRE(guard);REQUIRE_FALSE(error);
  auto view=StfsCanonicalMetadataTestAccess::Bind(proof,*guard,error);REQUIRE(view);REQUIRE_FALSE(error);
  std::array<uint8_t,4096> actual{};actual[0]=1;actual[1]=4;actual[2]=9;actual[3]=17;
  CHECK(proof->VerifyMemberBlock("opaque",0,actual)==std::errc::bad_message);return;
 }
 auto guard=StfsCanonicalMetadataTestAccess::Guard(*layout,token,error);REQUIRE(guard);REQUIRE_FALSE(error);
 auto view=StfsCanonicalMetadataTestAccess::Bind(proof,*guard,error);REQUIRE(view);REQUIRE_FALSE(error);
 CHECK(view->MatchesMemberSource(*member));CHECK(view->Find("opaque")->size==wanted.size());
 std::weak_ptr<const filesystem::HostStorageSnapshotToken> weak_header=token;
 guard.reset();token.reset();layout.reset();CHECK(weak_header.expired()); // No long Header token/reservation.
 auto same_path_foreign=filesystem::HostStorageRoot::Open(content,false,error);REQUIRE(same_path_foreign);
 auto foreign_member=same_path_foreign->Subroot(package,false,error);REQUIRE(foreign_member);
 CHECK_FALSE(view->MatchesMemberSource(*foreign_member)); // Equal path/inode is not source generation.
 auto parent=root->Subroot(header_path.parent_path(),false,error);REQUIRE(parent);
 auto before=parent->CaptureSnapshot(header_path.filename(),header_bytes.size(),error,true);REQUIRE(before);
 auto admitted=parent->ReserveSnapshotFile(before,error);REQUIRE(admitted);REQUIRE_FALSE(error);
 admitted.reset();before.reset();parent.reset(); // Retained view did not self-conflict with actual Header admission.
 root->Retire();CHECK_FALSE(view->MatchesMemberSource(*member));CHECK(view->Find("opaque"));
 auto next_layout=same_path_foreign->CaptureContentLayout(package,error);REQUIRE(next_layout);
 auto next_header=same_path_foreign->CaptureSnapshot(header_path,header_bytes.size(),error,true);REQUIRE(next_header);
 auto next_guard=StfsCanonicalMetadataTestAccess::Guard(*next_layout,next_header,error);REQUIRE(next_guard);
 auto next=StfsCanonicalMetadataTestAccess::Bind(proof,*next_guard,error);REQUIRE(next);
 CHECK(next->MatchesMemberSource(*foreign_member));CHECK_FALSE(next->MatchesMemberSource(*member));
}

static std::shared_ptr<const StfsCanonicalMetadataView> BindCanonicalFixtureTree(
    filesystem::HostStorageRoot& root, const std::filesystem::path& package,
    const std::filesystem::path& header_path, LogicalSnapshotSource& source,
    std::error_code& error) {
  const auto logical = StfsLogicalSnapshot::Build(source, source.metadata, error);
  REQUIRE(logical); REQUIRE_FALSE(error);
  const auto proof = StfsCanonicalMetadataProof::Capture(*logical, error);
  REQUIRE(proof); REQUIRE_FALSE(error);
  XContentContainerHeader header{};
  header.content_header.magic = XContentPackageType::kCon;
  header.content_header.header_size = sizeof(header);
  header.content_metadata.volume_type = XContentVolumeType::kStfs;
  std::memcpy(&header.content_metadata.volume_descriptor.stfs,
              logical->descriptor().data(), 36);
  std::vector<uint8_t> header_bytes(sizeof(header));
  std::memcpy(header_bytes.data(), &header, sizeof(header));
  Write(root.path() / header_path, header_bytes);
  auto layout = root.CaptureContentLayout(package, error);
  REQUIRE(layout); REQUIRE_FALSE(error);
  auto token = root.CaptureSnapshot(header_path, header_bytes.size(), error, true);
  REQUIRE(token); REQUIRE_FALSE(error);
  auto guard = StfsCanonicalMetadataTestAccess::Guard(*layout, token, error);
  REQUIRE(guard); REQUIRE_FALSE(error);
  auto view = StfsCanonicalMetadataTestAccess::Bind(proof, *guard, error);
  REQUIRE(view); REQUIRE_FALSE(error);
  return view;
}

// Detached bytes and the test-only format/source join exercise the actual
// mounted File/Entry/Device implementation. They grant no production native
// Header authentication or SAVE authority.
TEST_CASE("Mounted canonical files follow the same-device epoch without rebinding handles",
          "[stfs][canonical_metadata_proof][mounted_consumer][lifecycle]") {
  StfsScratch scratch;
  const std::filesystem::path package =
      "E000000000000001/FFFE07D1/00010000/E000000000000001";
  const auto header_path = package.parent_path().parent_path() / "Headers" /
      package.parent_path().filename() / (package.filename().string()+".header");
  const auto content = scratch.root / "Content";
  std::filesystem::create_directories(content / package);
  std::filesystem::create_directories((content / header_path).parent_path());
  std::vector<uint8_t> payload{1, 4, 9, 16};
  Write(content / package / "opaque", payload);
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(content, false, error);
  REQUIRE(root); REQUIRE_FALSE(error);
  auto member = root->Subroot(package, false, error);
  REQUIRE(member);
  bool added = false, changed_time = false;
  const auto make_view = [&]() {
    LogicalSnapshotSource source;
    source.Add("opaque", payload);
    if (changed_time) source.metadata[0].create_time = 0;
    if (added) source.Add("new-member", {7, 8});
    return BindCanonicalFixtureTree(*root, package, header_path, source, error);
  };
  auto first = make_view();
  auto device = StfsCanonicalMetadataTestAccess::Mount(member, first);
  REQUIRE(device);
  auto* entry = device->ResolvePath("opaque"); REQUIRE(entry);
  CHECK_FALSE(entry->can_map()); CHECK_FALSE(entry->allows_namespace_mutation());
  CHECK(entry->CreateEntry("invalid", kFileAttributeNormal) == nullptr);
  File* raw = nullptr;
  REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &raw) == X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> file(raw, [](File* f) { f->Destroy(); });
  File::Information information{};
  REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
  CHECK(information.end_of_file == payload.size());
  const auto original_time = information.create_timestamp;
  uint64_t allocation = 0;
  REQUIRE(file->QueryAllocationSize(&allocation) == X_STATUS_SUCCESS);
  CHECK(allocation == 4096);
  CHECK(file->Flush() == X_STATUS_ACCESS_DENIED);
  File* writer = nullptr;
  CHECK(entry->Open(filesystem::FileAccess::kFileWriteData, &writer) == X_STATUS_ACCESS_DENIED);
  CHECK(writer == nullptr);
  std::array<uint8_t, 8192> output{};
  size_t count = 0;
  REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
  CHECK(count == payload.size());
  CHECK(std::equal(payload.begin(), payload.end(), output.begin()));

  SECTION("ordinary cancellation leaves the old namespace and epoch") {
    auto next = make_view();
    auto prepared = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
    REQUIRE(prepared); REQUIRE_FALSE(error);
    prepared.reset();
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    CHECK(information.create_timestamp == original_time);
    CHECK(device->ResolvePath("opaque") == entry);
    return;
  }
  SECTION("namespace closure preserves retained readers and refuses new opens") {
    device->BeginNamespaceRetirement();
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
    File* denied = nullptr;
    CHECK(entry->Open(filesystem::FileAccess::kFileReadData, &denied) == X_STATUS(0xC000009D));
    CHECK(denied == nullptr);
    return;
  }
  SECTION("retirement invalidates existing and new canonical consumers") {
    device->BeginNamespaceRetirement(); device->Retire();
    CHECK(file->QueryInformation(&information) == X_STATUS(0xC000009D));
    CHECK(file->ReadSync(output, 0, &count) == X_STATUS(0xC000009D)); CHECK(count == 0);
    File* denied = nullptr;
    CHECK(entry->Open(filesystem::FileAccess::kFileReadData, &denied) == X_STATUS(0xC000009D));
    CHECK(denied == nullptr);
    return;
  }
  SECTION("malformed backing exposes no unverified byte") {
    auto corrupted = payload; corrupted.back() ^= 1;
    Write(content / package / "opaque", corrupted);
    CHECK(file->ReadSync(output, 0, &count) == X_STATUS(0xC000003E)); CHECK(count == 0);
    return;
  }
  SECTION("publication during IO preserves the admitted immutable read") {
    changed_time = true;
    auto next = make_view();
    auto prepared = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
    REQUIRE(prepared); REQUIRE_FALSE(error);
    REQUIRE(prepared->TryLock(error)); REQUIRE_FALSE(error);
    prepared->Apply(); prepared->ReleaseLocksAfterApply();
    // This File now follows a same-inode successor, not its immutable original.
    changed_time = false;
    auto second_next = make_view();
    auto second = StfsCanonicalMetadataTestAccess::Prepare(*device, second_next, error);
    REQUIRE(second); REQUIRE_FALSE(error);
    StfsCanonicalMetadataTestAccess::AfterRead(*file, [&, second]() {
      REQUIRE(second->TryLock(error)); REQUIRE_FALSE(error);
      second->Apply(); second->ReleaseLocksAfterApply();
    });
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    CHECK(information.create_timestamp == original_time);
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    return;
  }
  bool replaced = false;
  SECTION("same physical handle follows growth and created rows") {
    payload.resize(4099, 0xD2); payload.back() = 0x31;
    Write(content / package / "opaque", payload);
    added = true; changed_time = true;
    Write(content / package / "new-member", {7, 8});
  }
  SECTION("same-byte replacement never adopts the old descriptor") {
    changed_time = true;
    Write(content / "replacement", payload);
    std::filesystem::rename(content / "replacement", content / package / "opaque");
    replaced = true;
  }
  auto next = make_view();
  auto prepared = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
  REQUIRE(prepared); REQUIRE_FALSE(error);
  REQUIRE(prepared->TryLock(error)); REQUIRE_FALSE(error);
  prepared->Apply(); prepared->ReleaseLocksAfterApply();
  CHECK(device->ResolvePath("opaque") == entry);
  if (replaced) {
    // The original immutable reader remains valid after atomic replacement.
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    CHECK(information.end_of_file == payload.size());
    CHECK(information.create_timestamp == original_time);
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
  } else {
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    CHECK(information.end_of_file == payload.size());
    CHECK(information.create_timestamp != original_time);
    REQUIRE(file->QueryAllocationSize(&allocation) == X_STATUS_SUCCESS);
    CHECK(allocation == 8192);
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
    REQUIRE(device->ResolvePath("new-member"));
    const auto grown_time = information.create_timestamp;
    Write(content / "replacement", payload);
    std::filesystem::rename(content / "replacement", content / package / "opaque");
    changed_time = false;
    next = make_view();
    auto replacement = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
    REQUIRE(replacement); REQUIRE_FALSE(error);
    REQUIRE(replacement->TryLock(error)); REQUIRE_FALSE(error);
    replacement->Apply(); replacement->ReleaseLocksAfterApply();
    REQUIRE(file->QueryInformation(&information) == X_STATUS_SUCCESS);
    CHECK(information.create_timestamp == grown_time);
    REQUIRE(file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == payload.size());
    CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
  }
  // Restart/open uses the SAME admitted successor, not a guessed path view.
  auto reopened = StfsCanonicalMetadataTestAccess::Mount(member, next);
  REQUIRE(reopened);
  auto* reopened_entry = reopened->ResolvePath("opaque"); REQUIRE(reopened_entry);
  File* reopened_raw = nullptr;
  REQUIRE(reopened_entry->Open(filesystem::FileAccess::kFileReadData, &reopened_raw) == X_STATUS_SUCCESS);
  std::unique_ptr<File, void (*)(File*)> reopened_file(reopened_raw, [](File* f) { f->Destroy(); });
  REQUIRE(reopened_file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
  CHECK(count == payload.size());
  CHECK(std::equal(payload.begin(), payload.end(), output.begin()));
}
TEST_CASE("Canonical STFS publication installs a verified directory with its children",
          "[stfs][canonical_metadata_proof][canonical_subtree][lifecycle]") {
  StfsScratch scratch;
  const std::filesystem::path package =
      "E000000000000001/FFFE07D1/00010000/E000000000000001";
  const auto header_path = package.parent_path().parent_path() / "Headers" /
      package.parent_path().filename() / (package.filename().string()+".header");
  const auto content = scratch.root / "Content";
  const auto physical = content / package;
  std::filesystem::create_directories(physical);
  std::filesystem::create_directories((content / header_path).parent_path());
  const std::vector<uint8_t> old_bytes{1, 4, 9, 16}, cache_bytes{7, 8};
  Write(physical / "opaque", old_bytes);
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(content, false, error);
  REQUIRE(root); REQUIRE_FALSE(error);
  auto member = root->Subroot(package, false, error);
  REQUIRE(member); REQUIRE_FALSE(error);
  LogicalSnapshotSource source;
  source.Add("opaque", old_bytes);
  auto first = BindCanonicalFixtureTree(*root, package, header_path, source, error);
  auto device = StfsCanonicalMetadataTestAccess::Mount(member, first);
  REQUIRE(device);
  auto* old_entry = device->ResolvePath("opaque"); REQUIRE(old_entry);
  File* opened = nullptr;
  REQUIRE(old_entry->Open(filesystem::FileAccess::kFileReadData, &opened) ==
          X_STATUS_SUCCESS);
  const auto close = [](File* file) { file->Destroy(); };
  std::unique_ptr<File, decltype(close)> old_file(opened, close);

  std::filesystem::create_directories(physical / "AvatarAssets/Cache");
  Write(physical / "AvatarAssets/Cache/record", cache_bytes);
  source.Add("AvatarAssets", {}, true);
  source.Add("AvatarAssets/Cache", {}, true);
  source.Add("AvatarAssets/Cache/record", cache_bytes);
  auto next = BindCanonicalFixtureTree(*root, package, header_path, source, error);
  auto prepared = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
  REQUIRE(prepared); REQUIRE_FALSE(error);
  CHECK_FALSE(device->ResolvePath("AvatarAssets"));
  prepared.reset();
  CHECK_FALSE(device->ResolvePath("AvatarAssets"));
  CHECK(device->ResolvePath("opaque") == old_entry);

  prepared = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
  REQUIRE(prepared); REQUIRE_FALSE(error);
  REQUIRE(prepared->TryLock(error)); REQUIRE_FALSE(error);
  prepared->Apply(); prepared->ReleaseLocksAfterApply();

  auto reopened = StfsCanonicalMetadataTestAccess::Mount(member, next);
  REQUIRE(reopened);
  std::array<uint8_t, 16> output{};
  size_t count = 0;
  for (auto* mount : {device.get(), reopened.get()}) {
    auto* directory = mount->ResolvePath("AvatarAssets/Cache");
    REQUIRE(directory);
    CHECK(directory->attributes() & kFileAttributeDirectory);
    CHECK_FALSE(directory->allows_namespace_mutation());
    auto* child = mount->ResolvePath("AvatarAssets/Cache/record");
    REQUIRE(child);
    opened = nullptr;
    REQUIRE(child->Open(filesystem::FileAccess::kFileReadData, &opened) ==
            X_STATUS_SUCCESS);
    std::unique_ptr<File, decltype(close)> cached(opened, close);
    REQUIRE(cached->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
    CHECK(count == cache_bytes.size());
    CHECK(std::equal(cache_bytes.begin(), cache_bytes.end(), output.begin()));
  }
  CHECK(device->ResolvePath("opaque") == old_entry);
  REQUIRE(old_file->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
  CHECK(count == old_bytes.size());
  CHECK(std::equal(old_bytes.begin(), old_bytes.end(), output.begin()));

  bool remove_subtree = false;
  SECTION("prune one asset while retaining its directory") {}
  SECTION("detach the whole cache subtree") { remove_subtree = true; }
  auto* directory = device->ResolvePath("AvatarAssets/Cache");
  auto* cached_entry = device->ResolvePath("AvatarAssets/Cache/record");
  REQUIRE(directory); REQUIRE(cached_entry);
  REQUIRE(cached_entry->Open(filesystem::FileAccess::kFileReadData, &opened) ==
          X_STATUS_SUCCESS);
  std::unique_ptr<File, decltype(close)> retained(opened, close);
  // Model the storage owner's completed rename. The old reader still owns
  // the original inode while the new asset list omits it.
  const auto removed = remove_subtree ? "AvatarAssets" : "AvatarAssets/Cache/record";
  std::filesystem::rename(physical / removed, scratch.root / "detached");
  VirtualFileSystem fs;
  FileAction action{};
  File* denied = nullptr;
  const auto collision = fs.OpenFile(directory, "record", FileDisposition::kCreate,
                                    filesystem::FileAccess::kFileReadData,
                                    false, true, &denied, &action);
  CHECK(collision == X_STATUS_OBJECT_NAME_COLLISION);
  CHECK(action == FileAction::kExists);
  CHECK(denied == nullptr);
  LogicalSnapshotSource pruned;
  pruned.Add("opaque", old_bytes);
  if (!remove_subtree) {
    pruned.Add("AvatarAssets", {}, true);
    pruned.Add("AvatarAssets/Cache", {}, true);
  }
  auto after_prune = BindCanonicalFixtureTree(*root, package, header_path, pruned, error);
  auto prune = StfsCanonicalMetadataTestAccess::Prepare(*device, after_prune, error);
  REQUIRE(prune); REQUIRE_FALSE(error);
  CHECK(device->ResolvePath("AvatarAssets/Cache/record") == cached_entry);
  REQUIRE(prune->TryLock(error)); REQUIRE_FALSE(error);
  prune->Apply(); prune->ReleaseLocksAfterApply();

  CHECK_FALSE(device->ResolvePath(removed));
  if (!remove_subtree) CHECK(device->ResolvePath("AvatarAssets/Cache") == directory);
  CHECK(device->ResolvePath("opaque") == old_entry);
  CHECK(StfsCanonicalMetadataTestAccess::DetachedTrees(*device) == 1);
  REQUIRE(retained->ReadSync(output, 0, &count) == X_STATUS_SUCCESS);
  CHECK(count == cache_bytes.size());
  CHECK(std::equal(cache_bytes.begin(), cache_bytes.end(), output.begin()));
  CHECK(cached_entry->Open(filesystem::FileAccess::kFileReadData, &denied) ==
        X_STATUS(0xC000009D));
  CHECK(fs.OpenFile(directory, "record", FileDisposition::kOpen,
                    filesystem::FileAccess::kFileReadData, false, true,
                    &denied, &action) ==
        (remove_subtree ? X_STATUS(0xC000009D) : X_STATUS_OBJECT_NAME_NOT_FOUND));
  CHECK(denied == nullptr);
  retained.reset();
  CHECK(StfsCanonicalMetadataTestAccess::DetachedTrees(*device) == 0);
  reopened = StfsCanonicalMetadataTestAccess::Mount(member, after_prune);
  REQUIRE(reopened);
  CHECK_FALSE(reopened->ResolvePath(removed));
}

TEST_CASE("A signed profile cache alias retains its directory generation",
          "[stfs][canonical_cache_alias][source_alias][lifetime]") {
  StfsScratch scratch;
  const std::filesystem::path package =
      "E000000000000001/FFFE07D1/00010000/E000000000000001";
  const auto header = package.parent_path().parent_path() / "Headers" /
      package.parent_path().filename() / (package.filename().string() + ".header");
  const auto content = scratch.root / "Content";
  const auto tree = content / package;
  const auto cache = tree / "AvatarAssets";
  const std::vector<uint8_t> original{4, 8, 15, 16}, replacement{23, 42};
  std::filesystem::create_directories(cache);
  std::filesystem::create_directories((content / header).parent_path());
  Write(cache / "asset", original);
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(content, false, error);
  REQUIRE(root); REQUIRE_FALSE(error);
  auto member = root->Subroot(package, false, error);
  REQUIRE(member); REQUIRE_FALSE(error);
  LogicalSnapshotSource first;
  first.Add("AvatarAssets", {}, true);
  first.Add("AvatarAssets/asset", original);
  auto view = BindCanonicalFixtureTree(*root, package, header, first, error);
  auto reopened = BindCanonicalFixtureTree(*root, package, header, first, error);
  REQUIRE(view != reopened);
  CHECK(view->MatchesRevision(*reopened, *member));
  CHECK_FALSE(view->MatchesRevision(*reopened, *root));
  auto prepared = StfsCanonicalMetadataTestAccess::PrepareMount(member, view);
  VirtualFileSystem fs;
  REQUIRE(prepared); REQUIRE(fs.RegisterDevice(std::move(prepared)));
  const auto device = std::static_pointer_cast<HostPathDevice>(fs.AcquireDevice("\\Device\\CanonicalTest"));
  REQUIRE(device);
  const auto apply = [&](LogicalSnapshotSource& source) {
    auto next = BindCanonicalFixtureTree(*root, package, header, source, error);
    auto epoch = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
    REQUIRE(epoch); REQUIRE_FALSE(error);
    REQUIRE(epoch->TryLock(error)); REQUIRE_FALSE(error);
    epoch->Apply(); epoch->ReleaseLocksAfterApply();
    return next;
  };

  const std::string profile = "\\System??\\ProfileAssetCache0001_profile:";
  const std::string alias = "\\System??\\ProfileAssetCache0001:";
  const auto linked_file = alias + "\\asset";
  std::shared_ptr<const SymbolicLinkToken> profile_link;
  REQUIRE(fs.RegisterDeviceSymbolicLink(profile, device->mount_path(), device,
                                       profile_link) == X_STATUS_SUCCESS);
  const auto target = profile + "\\AvatarAssets";
  REQUIRE(fs.RegisterCanonicalDirectorySymbolicLink(alias, target) == X_STATUS_SUCCESS);
  REQUIRE(fs.RegisterSymbolicLink("Lexical:", "\\Device\\CanonicalTest\\AvatarAssets"));
  CHECK(fs.RegisterCanonicalDirectorySymbolicLink(alias, target) == X_STATUS_OBJECT_NAME_COLLISION);
  CHECK(fs.RegisterCanonicalDirectorySymbolicLink("Bad:", target + "\\absent") ==
        X_STATUS_OBJECT_NAME_NOT_FOUND);
  CHECK(fs.RegisterCanonicalDirectorySymbolicLink("Bad:", target + "\\asset") ==
        X_STATUS_NOT_A_DIRECTORY);
  REQUIRE(fs.UnregisterSymbolicLink(*profile_link));
  REQUIRE(fs.ResolvePath(linked_file) == device->ResolvePath("AvatarAssets/asset"));

  // Stock XAM splits the wildcard search into an open of the exact SYSTEM
  // alias (with its trailing separator), then a query on that directory handle.
  File* directory = nullptr;
  FileAction action{};
  const FileOpenContext cache_source{device};
  constexpr uint32_t kListDirectoryAndSynchronize = 0x00100001;
  REQUIRE(fs.OpenFile(nullptr, alias + "\\", FileDisposition::kOpen,
                      kListDirectoryAndSynchronize, true, false, &directory,
                      &action, cache_source) ==
          X_STATUS_SUCCESS);
  REQUIRE(directory);
  std::unique_ptr<File, void (*)(File*)> retained_directory(
      directory, [](File* file) { file->Destroy(); });
  CHECK(action == FileAction::kOpened);
  CHECK(directory->entry() == device->ResolvePath("AvatarAssets"));
  filesystem::WildcardEngine query;
  query.SetRule("*");
  size_t index = 0;
  REQUIRE(directory->entry()->IterateChildren(query, &index) ==
          device->ResolvePath("AvatarAssets/asset"));
  CHECK_FALSE(directory->entry()->IterateChildren(query, &index));

  Write(cache / "asset", replacement);
  LogicalSnapshotSource changed;
  changed.Add("AvatarAssets", {}, true);
  changed.Add("AvatarAssets/asset", replacement);
  const auto successor = apply(changed);
  CHECK_FALSE(view->MatchesRevision(*successor, *member));
  auto* asset = fs.ResolvePath(linked_file);
  REQUIRE(asset); REQUIRE(asset == device->ResolvePath("AvatarAssets/asset"));
  File* opened = nullptr;
  REQUIRE(fs.OpenFile(directory->entry(), "asset", FileDisposition::kOpen,
                      filesystem::FileAccess::kFileReadData, false, true,
                      &opened, &action, cache_source) == X_STATUS_SUCCESS);
  REQUIRE(opened->entry() == asset);
  std::unique_ptr<File, void (*)(File*)> retained(opened, [](File* f) { f->Destroy(); });

  std::filesystem::rename(cache, scratch.root / "retained-cache");
  LogicalSnapshotSource removed;
  apply(removed);
  CHECK_FALSE(fs.ResolvePath(linked_file));
  CHECK(StfsCanonicalMetadataTestAccess::DetachedTrees(*device) == 1);
  std::array<uint8_t, 2> result{};
  size_t read = 0;
  REQUIRE(retained->ReadSync(result, 0, &read) == X_STATUS_SUCCESS);
  CHECK(read == replacement.size());
  CHECK(std::ranges::equal(result, replacement));

  // The stock avatar cache opens a missing AvatarAssets directory with
  // FILE_CREATE and list/synchronize access. Reusing the profile mount
  // and retaining its readers cannot grant a workspace by themselves.
  std::shared_ptr<const SymbolicLinkToken> reused_profile_link;
  REQUIRE(fs.RegisterDeviceSymbolicLink(profile, device->mount_path(), device,
                                       reused_profile_link) == X_STATUS_SUCCESS);
  File* unowned = nullptr;
  CHECK(fs.OpenFile(nullptr, target, FileDisposition::kCreate,
                    kListDirectoryAndSynchronize, true, false, &unowned,
                    &action, cache_source) == X_STATUS_ACCESS_DENIED);
  CHECK_FALSE(unowned);
  CHECK_FALSE(fs.ResolvePath(target));
  CHECK_FALSE(std::filesystem::exists(cache));
  REQUIRE(fs.UnregisterSymbolicLink(*reused_profile_link));

  REQUIRE(std::filesystem::create_directory(cache));
  Write(cache / "asset", original);
  apply(first);
  REQUIRE(device->ResolvePath("AvatarAssets/asset"));
  CHECK(fs.ResolvePath("Lexical:\\asset") == device->ResolvePath("AvatarAssets/asset"));
  CHECK_FALSE(fs.ResolvePath(linked_file));
  const auto disconnected =
      HostStorageError(std::make_error_code(std::errc::no_such_device));
  File* refused = nullptr;
  CHECK(fs.OpenFile(nullptr, alias + "\\", FileDisposition::kOpen,
                    kListDirectoryAndSynchronize, true, false, &refused,
                    &action, cache_source) == disconnected);
  CHECK(fs.OpenFile(directory->entry(), "asset", FileDisposition::kOpen,
                    filesystem::FileAccess::kFileReadData, false, true,
                    &refused, &action, cache_source) == disconnected);
  CHECK_FALSE(refused);
  CHECK(fs.IsSymbolicLinkRegistered(alias));
  REQUIRE(fs.UnregisterSymbolicLink(alias));
  REQUIRE(fs.RegisterCanonicalDirectorySymbolicLink(alias, "\\Device\\CanonicalTest\\AvatarAssets") ==
          X_STATUS_SUCCESS);
  CHECK(fs.ResolvePath(linked_file) == device->ResolvePath("AvatarAssets/asset"));
}

TEST_CASE("A mounted cache withdrawal joins its signed successor or rolls back",
          "[stfs][canonical_cache_prune_join]") {
  const bool abort = GENERATE(false, true);
  class CacheWorkspace final : public HostPathDevice::AvatarCacheWorkspace {
   public:
    X_STATUS Open(const std::shared_ptr<HostPathDevice>&,
                  const std::filesystem::path&, FileDisposition, uint32_t,
                  bool, bool, File**, FileAction*) override {
      return X_STATUS_ACCESS_DENIED;
    }
    void Cancel() noexcept override { canceled = true; }
    bool AcceptsSuccessor(
        const StfsCanonicalMetadataView& view) const noexcept override {
      return !canceled && accepted == view.proof().get();
    }
    const StfsCanonicalMetadataProof* accepted = nullptr;
    bool canceled = false;
  };

  StfsScratch scratch;
  const std::filesystem::path package =
      "E000000000000001/FFFE07D1/00010000/E000000000000001";
  const auto header = package.parent_path().parent_path() / "Headers" /
      package.parent_path().filename() / (package.filename().string() + ".header");
  const auto content = scratch.root / "Content";
  const std::filesystem::path asset = "AvatarAssets/asset";
  const auto on_disk = content / package / asset;
  const std::vector<uint8_t> original{4, 8, 15, 16};
  std::filesystem::create_directories(on_disk.parent_path());
  std::filesystem::create_directories((content / header).parent_path());
  Write(on_disk, original);
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(content, false, error);
  REQUIRE(root);
  auto member = root->Subroot(package, false, error);
  REQUIRE(member);
  LogicalSnapshotSource first;
  first.Add("AvatarAssets", {}, true);
  first.Add(asset.generic_string(), original);
  auto view = BindCanonicalFixtureTree(*root, package, header, first, error);
  REQUIRE(view);
  auto workspace = std::make_shared<CacheWorkspace>();
  VirtualFileSystem fs;
  auto prepared =
      StfsCanonicalMetadataTestAccess::PrepareMount(member, view, workspace);
  REQUIRE(prepared);
  REQUIRE(fs.RegisterDevice(std::move(prepared)));
  const auto device = std::static_pointer_cast<HostPathDevice>(
      fs.AcquireDevice("\\Device\\CanonicalTest"));
  REQUIRE(device);
  auto* entry = device->ResolvePath(asset.generic_string());
  REQUIRE(entry);
  File* file = nullptr;
  REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &file) ==
          X_STATUS_SUCCESS);
  REQUIRE(file);
  std::unique_ptr<File, void (*)(File*)> retained(
      file, [](File* open) { open->Destroy(); });
  REQUIRE(StfsCanonicalMetadataTestAccess::Withdraw(*device, *workspace, asset) ==
          X_STATUS_SUCCESS);
  CHECK_FALSE(device->ResolvePath(asset.generic_string()));
  CHECK(std::filesystem::exists(on_disk));

  if (abort) {
    const std::filesystem::path staged = "AvatarAssets/pending";
    REQUIRE(StfsCanonicalMetadataTestAccess::AddWorkingAsset(*device, *workspace, staged) ==
            X_STATUS_SUCCESS);
    REQUIRE(device->ResolvePath(staged.generic_string()));
    CacheWorkspace unrelated;
    CHECK(StfsCanonicalMetadataTestAccess::Restore(*device, unrelated) ==
          std::errc::operation_canceled);
    REQUIRE_FALSE(StfsCanonicalMetadataTestAccess::Restore(*device, *workspace));
    CHECK(workspace->canceled);
    REQUIRE(device->ResolvePath(asset.generic_string()));
    CHECK_FALSE(device->ResolvePath(staged.generic_string()));
    CHECK_FALSE(std::filesystem::exists(content / package / staged));
    std::array<uint8_t, 4> result{};
    size_t bytes = 0;
    REQUIRE(retained->ReadSync(result, 0, &bytes) == X_STATUS_SUCCESS);
    CHECK(bytes == original.size());
    CHECK(std::ranges::equal(result, original));
    return;
  }

  workspace->accepted = view->proof().get();
  CHECK_FALSE(StfsCanonicalMetadataTestAccess::Prepare(*device, view, error));
  CHECK(error == std::errc::state_not_recoverable);

  // Simulate the durable transaction's physical step before binding its view.
  std::filesystem::rename(on_disk, scratch.root / "retained-asset");
  LogicalSnapshotSource pruned;
  pruned.Add("AvatarAssets", {}, true);
  auto next = BindCanonicalFixtureTree(*root, package, header, pruned, error);
  REQUIRE(next);
  CHECK_FALSE(StfsCanonicalMetadataTestAccess::Prepare(*device, next, error));
  CHECK(error == std::errc::device_or_resource_busy);

  workspace->accepted = next->proof().get();
  auto epoch = StfsCanonicalMetadataTestAccess::Prepare(*device, next, error);
  REQUIRE(epoch);
  REQUIRE(epoch->TryLock(error));
  epoch->Apply();
  epoch->ReleaseLocksAfterApply();
  CHECK(workspace->canceled);
  CHECK_FALSE(device->ResolvePath(asset.generic_string()));
  std::array<uint8_t, 4> result{};
  size_t bytes = 0;
  REQUIRE(retained->ReadSync(result, 0, &bytes) == X_STATUS_SUCCESS);
  CHECK(bytes == original.size());
  CHECK(std::ranges::equal(result, original));
}

TEST_CASE("A signed member reader survives actual durable replacement or deletion",
          "[stfs][canonical_retained_publication]") {
  const bool erase = GENERATE(false, true);
  StfsScratch scratch;
  const std::filesystem::path package =
      "E000000000000001/FFFE07D1/00010000/E000000000000001";
  const auto header = package.parent_path().parent_path() / "Headers" /
      package.parent_path().filename() / (package.filename().string() + ".header");
  const std::filesystem::path leaf = "00000000000000020000000000000022";
  const auto cache_path = std::filesystem::path("AvatarAssets") / leaf;
  const std::vector<uint8_t> original{4, 8, 15, 16}, replacement{23, 42};
  std::filesystem::create_directories(scratch.root / package / "AvatarAssets");
  std::filesystem::create_directories((scratch.root / header).parent_path());
  Write(scratch.root / package / cache_path, original);
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(scratch.root, false, error);
  REQUIRE(root);
  auto recovery = filesystem::SnapshotRecoveryOwner::Open(root);
  REQUIRE(recovery->root());
  REQUIRE_FALSE(recovery->error());
  auto member = root->Subroot(package, false, error);
  REQUIRE(member);
  auto cache = member->Subroot("AvatarAssets", false, error);
  REQUIRE(cache);
  LogicalSnapshotSource first;
  first.Add("AvatarAssets", {}, true);
  first.Add(cache_path.generic_string(), original);
  auto view = BindCanonicalFixtureTree(*root, package, header, first, error);
  REQUIRE(view);
  auto mount = StfsCanonicalMetadataTestAccess::Mount(member, view);
  REQUIRE(mount);
  auto* entry = mount->ResolvePath(cache_path.generic_string());
  REQUIRE(entry);
  File* file = nullptr;
  REQUIRE(entry->Open(filesystem::FileAccess::kFileReadData, &file) ==
          X_STATUS_SUCCESS);
  REQUIRE(file);
  const std::unique_ptr<File, void (*)(File*)> retained(
      file, [](File* open) { open->Destroy(); });

  auto before = cache->CaptureSnapshot(leaf, 64, error, true);
  REQUIRE(before);
  auto ordinary = cache->OpenFile(leaf, filesystem::FileAccess::kGenericRead,
                                   error);
  REQUIRE(ordinary);
  CHECK_FALSE(filesystem::SnapshotPublicationSet::Reserve(cache, {before}, error));
  CHECK(error == std::errc::device_or_resource_busy);
  ordinary.reset();
  // Ordinary namespace deletion still honors the signed reader's open handle.
  CHECK(cache->Remove(leaf, false) == std::errc::device_or_resource_busy);
  auto set = filesystem::SnapshotPublicationSet::Reserve(cache, {before}, error);
  REQUIRE(set);
  REQUIRE(set->Validate({before}, error));
  REQUIRE(set->ObserveDurability(before).durable);
  const auto receipt = erase ? set->Delete(*recovery, before)
                             : set->Publish(*recovery, before, replacement);
  INFO(receipt.error.message());
  REQUIRE(receipt.published);
  REQUIRE(receipt.durable);
  REQUIRE(receipt.recovery_durable);
  REQUIRE(receipt.current);
  CHECK(receipt.current->exists() == !erase);
  REQUIRE(set->Validate({receipt.current}, error));
  const auto retry = set->RetryDurability(receipt.current);
  REQUIRE_FALSE(retry.error);
  REQUIRE(retry.durable);
  REQUIRE(retry.current);
  REQUIRE(set->ObserveDurability(retry.current).durable);
  set.reset();

  LogicalSnapshotSource after;
  after.Add("AvatarAssets", {}, true);
  if (!erase) after.Add(cache_path.generic_string(), replacement);
  auto next = BindCanonicalFixtureTree(*root, package, header, after, error);
  REQUIRE(next);
  auto epoch = StfsCanonicalMetadataTestAccess::Prepare(*mount, next, error);
  REQUIRE(epoch);
  REQUIRE(epoch->TryLock(error));
  epoch->Apply();
  epoch->ReleaseLocksAfterApply();
  if (erase) {
    CHECK_FALSE(mount->ResolvePath(cache_path.generic_string()));
  } else {
    CHECK(ReadLogicalMember(*mount, cache_path.generic_string().c_str()) == replacement);
  }
  std::array<uint8_t, 4> actual{};
  size_t bytes = 0;
  REQUIRE(retained->ReadSync(actual, 0, &bytes) == X_STATUS_SUCCESS);
  CHECK(bytes == original.size());
  CHECK(std::ranges::equal(actual, original));
}

#endif

} // namespace xe::vfs::test
