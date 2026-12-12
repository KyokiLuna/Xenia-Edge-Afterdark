/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include <cstdlib>
#include <filesystem>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/managed_volume_authority.h"
#include "xenia/kernel/console_data_owner.h"
#include "xenia/kernel/xam/content_source.h"
#include "xenia/kernel/xam/initial_profile_stfs_mount.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/virtual_file_system.h"

#if XE_PLATFORM_LINUX
namespace xe::kernel::xam::test {
namespace {
struct Scratch {
  Scratch() {
    auto name = (std::filesystem::temp_directory_path() / "profile-mount-XXXXXX").string();
    REQUIRE(mkdtemp(name.data()));
    path = name;
  }
  ~Scratch() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  std::filesystem::path path;
};
constexpr uint64_t kXuid = 0xE000000000000123;
constexpr uint64_t kCreation = 133485408000000000ull;
constexpr auto kAccess = vfs::FileAccess::kFileReadData | vfs::FileAccess::kFileWriteData;
constexpr std::string_view kParent = "\\Device\\ProfileParent";
constexpr std::string_view kMember = "\\Device\\PrivateProfile";
constexpr std::string_view kAccount = "\\Device\\PrivateProfile\\Account";
const std::filesystem::path kPackage = "E000000000000123/FFFE07D1/00010000/E000000000000123";
}  // namespace

TEST_CASE("Fresh profile raw backing grants one provisional VFS Account mount",
          "[initial-profile-mount][profile][storage][stfs]") {
  Scratch scratch;
  std::error_code error;
  const auto root = filesystem::HostStorageRoot::Open(scratch.path, false, error);
  REQUIRE(root);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(root->Create("content", true));
  const auto source = root->Subroot("content", false, error);
  REQUIRE(source);
  auto console = ConsoleDataOwner::Open(root);
  REQUIRE_FALSE(console->error());
  REQUIRE_FALSE(console->signing_error());
  const auto signer = console->signing_identity();
  REQUIRE(signer);

  filesystem::ManagedVolumeAuthority::Options options;
  options.content = source;
  options.source_id = "initial-profile-mount-test";
  options.device_id = 3;
  options.state_parent_override = root;
  const auto volume = filesystem::ManagedVolumeAuthority::Open(options);
  REQUIRE(volume);
  REQUIRE_FALSE(volume->error());
  auto owner = volume->mutations();
  REQUIRE(owner);

  ContentSourceRegistry registry;
  REQUIRE(registry.RegisterManaged(
      {options.source_id, options.device_id, DeviceType::HDD,
       ContentSourceKind::kManaged, source->path(), std::string(kParent), u"Test HDD",
       false, 0, "\\Device\\ProfileVolume", scratch.path},
      volume->identity(), volume));
  const auto registered_source = registry.Source(options.source_id);
  REQUIRE(registered_source);
  REQUIRE(registered_source->available);
  REQUIRE(registered_source->storage_volume);
  REQUIRE(registered_source->storage);

  vfs::VirtualFileSystem vfs;
  auto parent = std::make_unique<vfs::HostPathDevice>(
      kParent, registered_source->storage->path(), false, false, "FATX",
      registered_source->storage);
  REQUIRE(parent->SetStorageVolume(registered_source->storage_volume));
  REQUIRE(parent->Initialize());
  REQUIRE(vfs.RegisterDevice(std::move(parent)));
  const auto selected = vfs.AcquireDevice(kParent);
  REQUIRE(selected);

  const auto header_path = folder_content_detail::PackageHeaderPath(kPackage);
  auto absent = owner->CaptureMetadata(filesystem::ContentMutationOwner::Kind::kCreate,
                                       kPackage, header_path, error);
  REQUIRE(absent);
  REQUIRE_FALSE(absent->exists());
  auto stage = owner->BeginInitialCreateStage(kPackage, absent, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  util::AccountPayload expected_account;
  expected_account.fill(0x56);
  const util::AccountConfounder confounder{};
  const auto provisional = InitialProfileStfsMount::Prepare(
      selected, volume->identity(), kPackage, kXuid, *signer, std::move(stage),
      {{"FFFE07D1.gpd", std::vector<uint8_t>(0x1200, 0xB1)}}, kCreation, error, expected_account);
  CAPTURE(error.message());
  REQUIRE(provisional);
  REQUIRE_FALSE(error);

  auto private_raw = provisional->OpenRaw(kAccess, vfs::FileDisposition::kCreate, error);
  REQUIRE(private_raw);
  CHECK_FALSE(provisional->OpenRaw(kAccess, vfs::FileDisposition::kCreate, error));
  CHECK(error == std::errc::permission_denied);
  std::shared_ptr<vfs::File> raw(std::move(private_raw));
  REQUIRE(raw->retained_device() == selected);
  REQUIRE(raw->folder_content_package() == provisional);

  vfs::XContentContainerHeader header{};
  header.content_header.magic = vfs::XContentPackageType::kCon;
  header.content_header.header_size = sizeof(header);
  header.content_header.licenses[0].licensee_id = UINT64_MAX;
  auto& metadata = header.content_metadata;
  metadata.metadata_version = 2;
  metadata.content_type = XContentType::kProfile;
  metadata.profile_id = kXuid;
  metadata.execution_info.title_id = 0xFFFE07D1;
  std::ranges::copy(signer->console_id(), metadata.console_id);
  std::vector<uint8_t> wire(InitialProfileConHeader::kAlignedBytes);
  std::memcpy(wire.data(), &header, sizeof(header));
  const auto write_raw = [&](size_t offset, size_t count) {
    size_t written = 0;
    REQUIRE(raw->WriteSync(std::span(wire).subspan(offset, count), offset, &written) ==
            X_STATUS_SUCCESS);
    REQUIRE(written == count);
  };
  write_raw(0, InitialProfileConHeader::kPrefixBytes);
  write_raw(InitialProfileConHeader::kPrefixBytes, InitialProfileConHeader::kMetadataBytes);

  vfs::FolderContentPackage::MountRequest packet{};
  packet.signature_class = 2;
  packet.data_offset = InitialProfileConHeader::kAlignedBytes;
  packet.logical_geometry = 0x100000000;
  packet.context_bytes = packet.data_offset + 0x192;
  std::unique_ptr<vfs::Device> member;
  std::unique_ptr<vfs::FolderMountAdmission> admission;
  CHECK(provisional->PrepareMemberDevice(kMember, packet, raw, member, admission) ==
        X_STATUS_ACCESS_DENIED);
  write_raw(sizeof(header), wire.size() - sizeof(header));
  auto corrupt_packet = packet;
  corrupt_packet.signature_class = 4;
  CHECK(provisional->PrepareMemberDevice(kMember, corrupt_packet, raw, member, admission) ==
        X_STATUS_ACCESS_DENIED);

  REQUIRE(provisional->PrepareMemberDevice(kMember, packet, raw, member, admission) ==
          X_STATUS_SUCCESS);
  member.reset();
  admission.reset();  // The guest output writer never published this attempt.
  REQUIRE(provisional->PrepareMemberDevice(kMember, packet, raw, member, admission) ==
          X_STATUS_SUCCESS);
  REQUIRE(member->Initialize());
  REQUIRE(member->SetStorageVolume(selected->storage_volume()));
  std::shared_ptr<vfs::Device> mounted;
  REQUIRE(vfs.RegisterDeviceExclusive(std::move(member), mounted) == X_STATUS_SUCCESS);
  REQUIRE(mounted->mount_parent() == selected);

  vfs::File* account = nullptr;
  vfs::FileAction action{};
  const vfs::FileOpenContext authorized{selected, provisional->account_open()};
  const auto open_account = [&](const vfs::FileOpenContext& context) {
    return vfs.OpenFile(nullptr, kAccount, vfs::FileDisposition::kOverwriteIf, kAccess,
                        false, true, &account, &action, context);
  };
  CHECK(open_account(authorized) == X_STATUS_ACCESS_DENIED);
  {
    // Exercise the same admission and release under the same region as the
    // kernel guest output copier. This fixture does not run guest PPC.
    auto guard = global_critical_region::AcquireDirect();
    REQUIRE(admission->Admit() == X_STATUS_SUCCESS);
    admission->Release();
  }
  admission.reset();

  class ForeignAuthority final : public vfs::ManagedFileOpenAuthority {};
  CHECK(open_account({selected, std::make_shared<ForeignAuthority>()}) == X_STATUS_ACCESS_DENIED);
  CHECK(open_account({selected, {}}) == X_STATUS_ACCESS_DENIED);
  CHECK(open_account({{}, provisional->account_open()}) == X_STATUS_ACCESS_DENIED);
  REQUIRE(open_account(authorized) == X_STATUS_SUCCESS);
  REQUIRE(account);
  CHECK(action == vfs::FileAction::kCreated);
  auto retained_account =
      std::unique_ptr<vfs::File, void (*)(vfs::File*)>(account, [](auto* file) { file->Destroy(); });
  CHECK(mounted->has_open_files());
  CHECK_FALSE(vfs.UnregisterDevice(kMember, mounted.get()));

  uint32_t transferred = 0;
  REQUIRE(provisional->Control(0, {}, &transferred) == X_STATUS_SUCCESS);
  CHECK(provisional->Control(0, {}, &transferred) == X_STATUS_INVALID_DEVICE_REQUEST);
  CHECK(XFAILED(provisional->Control(2, {}, &transferred)));
  util::AccountEnvelope account_wire;
  util::EncodeAccount(expected_account, account_wire, confounder, false);
  size_t written = 0;
  CHECK(account->WriteSync(std::span(account_wire).first(8), 0, &written) ==
        X_STATUS_INVALID_PARAMETER);
  CHECK(written == 0);
  auto other_account = expected_account;
  other_account.back() ^= 1;
  util::AccountEnvelope other_wire;
  util::EncodeAccount(other_account, other_wire, confounder, false);
  CHECK(account->WriteSync(other_wire, 0, &written) == X_STATUS_ACCESS_DENIED);
  CHECK(written == 0);
  REQUIRE(account->WriteSync(account_wire, 0, &written) == X_STATUS_SUCCESS);
  REQUIRE(written == account_wire.size());
  retained_account.reset();
  CHECK_FALSE(mounted->has_open_files());
  REQUIRE(provisional->Control(2, {}, &transferred) == X_STATUS_SUCCESS);

  std::array<uint8_t, 36> descriptor{};
  REQUIRE(provisional->Control(3, descriptor, &transferred) == X_STATUS_SUCCESS);
  REQUIRE(transferred == descriptor.size());
  provisional->ObserveControlReturn(*mounted, 3, X_STATUS_SUCCESS);
  CHECK(XFAILED(provisional->Control(4, descriptor, &transferred)));
  CHECK(raw->Flush() == X_STATUS_INVALID_DEVICE_REQUEST);
  std::memcpy(&metadata.volume_descriptor.stfs, descriptor.data(), descriptor.size());
  std::memcpy(wire.data(), &header, sizeof(header));
  REQUIRE_FALSE(folder_content_detail::SignNativeHeader(wire, *signer));
  size_t raw_written = 0;
  CHECK(raw->WriteSync(std::span(wire).first(sizeof(header)), 0, &raw_written) ==
        X_STATUS_ACCESS_DENIED);
  CHECK(raw_written == 0);
  REQUIRE(provisional->Control(0, {}, &transferred) == X_STATUS_SUCCESS);
  CHECK(provisional->Control(0, {}, &transferred) == X_STATUS_INVALID_DEVICE_REQUEST);
  CHECK(provisional->Control(2, {}, &transferred) == X_STATUS_INVALID_DEVICE_REQUEST);
  const auto signed_prefix = std::span(wire).first(
      InitialProfileConHeader::kDescriptorPrefixBytes);
  CHECK(raw->WriteSync(signed_prefix.first(signed_prefix.size() - 1), 0, &raw_written) ==
        X_STATUS_INVALID_PARAMETER);
  CHECK(raw_written == 0);
  CHECK(raw->WriteSync(signed_prefix, 1, &raw_written) == X_STATUS_INVALID_PARAMETER);
  CHECK(raw_written == 0);
  size_t checkpoint_bytes = signed_prefix.size();
  SECTION("the creator signs only through the volume descriptor") {}
  SECTION("the creator signs the full declared Header") {
    checkpoint_bytes = sizeof(header);
  }
  write_raw(0, checkpoint_bytes);
  CHECK(provisional->Control(4, descriptor, &transferred) == X_STATUS_INVALID_DEVICE_REQUEST);
  CHECK(raw->Flush() == X_STATUS_INVALID_DEVICE_REQUEST);
  REQUIRE(provisional->Control(1, {}, &transferred) == X_STATUS_SUCCESS);
  auto foreign_descriptor = descriptor;
  foreign_descriptor[8] ^= 1;
  CHECK(XFAILED(provisional->Control(4, foreign_descriptor, &transferred)));
  REQUIRE(provisional->Control(4, descriptor, &transferred) == X_STATUS_SUCCESS);
  CHECK_FALSE(std::filesystem::exists(source->path() / kPackage));
  CHECK_FALSE(std::filesystem::exists(source->path() / header_path));
  REQUIRE(raw->Flush() == X_STATUS_SUCCESS);
  CHECK(raw->Flush() == X_STATUS_SUCCESS);
  CHECK_FALSE(std::filesystem::exists(source->path() / kPackage));
  CHECK_FALSE(std::filesystem::exists(source->path() / header_path));
  REQUIRE(provisional->Control(1, {}, &transferred) == X_STATUS_SUCCESS);
  CHECK(raw->Flush() == X_STATUS_INVALID_DEVICE_REQUEST);
  REQUIRE(vfs.UnregisterDevice(kMember, mounted.get()));
  CHECK(XFAILED(open_account(authorized)));
  raw.reset();
  CHECK(provisional->retiring());
  REQUIRE_FALSE(owner->Recover());
  stage = owner->BeginInitialCreateStage(kPackage, absent, error);
  CHECK(stage);
  CHECK_FALSE(error);
}
}  // namespace xe::kernel::xam::test
#endif
