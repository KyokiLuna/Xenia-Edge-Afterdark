/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include <cstdlib>
#include <filesystem>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/managed_volume_authority.h"
#include "xenia/kernel/console_data_owner.h"
#include "xenia/kernel/testing/fresh_profile_con_epoch_test_access.h"
#include "xenia/kernel/xam/initial_profile_con_header.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/stfs_metadata_proof.h"

#if XE_PLATFORM_LINUX
namespace xe::kernel::xam::test {
namespace {
class StageRoot {
 public:
  StageRoot() {
    auto pattern = (std::filesystem::temp_directory_path() / "xenia-profile-allocation-XXXXXX").string();
    const auto* name = mkdtemp(pattern.data());
    REQUIRE(name);
    path = name;
  }
  ~StageRoot() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  std::filesystem::path path;
};
}  // namespace

TEST_CASE("Fresh native profile map retains absent origin through signed commit and reopen",
          "[initial-profile-allocation][profile][storage][stfs]") {
  StageRoot scratch;
  std::error_code error;
  const auto parent = filesystem::HostStorageRoot::Open(scratch.path, false, error);
  REQUIRE(parent);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(parent->Create("content", true));
  const auto source = parent->Subroot("content", false, error);
  REQUIRE(source);
  REQUIRE_FALSE(error);
  auto console = ConsoleDataOwner::Open(parent);
  REQUIRE_FALSE(console->error());
  REQUIRE_FALSE(console->signing_error());
  const auto signer = console->signing_identity();
  REQUIRE(signer);

  filesystem::ManagedVolumeAuthority::Options options;
  options.content = source;
  options.source_id = "provisional-allocation";
  options.device_id = 3;
  options.state_parent_override = parent;
  auto volume = filesystem::ManagedVolumeAuthority::Open(options);
  REQUIRE(volume);
  REQUIRE_FALSE(volume->error());
  auto owner = volume->mutations();
  REQUIRE(owner);

  constexpr uint64_t xuid = 0xE000000000000123;
  const std::filesystem::path package = "E000000000000123/FFFE07D1/00010000/E000000000000123";
  const auto header_path = folder_content_detail::PackageHeaderPath(package);
  auto before = owner->CaptureMetadata(
      filesystem::ContentMutationOwner::Kind::kCreate, package, header_path, error);
  REQUIRE(before);
  CHECK_FALSE(before->exists());
  auto stage = owner->BeginInitialCreateStage(package, before, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  CHECK_FALSE(stage->SealAllocationMembers({}, error));
  CHECK(error == std::errc::operation_not_permitted);

  const auto console_id = signer->console_id();
  InitialProfileConHeader raw(xuid, console_id);
  vfs::XContentContainerHeader header{};
  header.content_header.magic = vfs::XContentPackageType::kCon;
  header.content_header.header_size = sizeof(header);
  header.content_header.licenses[0].licensee_id = UINT64_MAX;
  auto& meta = header.content_metadata;
  meta.metadata_version = 2;
  meta.content_type = XContentType::kProfile;
  meta.profile_id = xuid;
  meta.execution_info.title_id = 0xFFFE07D1;
  std::ranges::copy(console_id, meta.console_id);
  std::vector<uint8_t> bytes(InitialProfileConHeader::kAlignedBytes);
  std::memcpy(bytes.data(), &header, sizeof(header));
  const auto initial = std::span<const uint8_t>(bytes);
  for (const auto [offset, size] : std::array<std::pair<size_t, size_t>, 3>{
           std::pair{size_t(0), InitialProfileConHeader::kPrefixBytes},
           std::pair{InitialProfileConHeader::kPrefixBytes, InitialProfileConHeader::kMetadataBytes},
           std::pair{InitialProfileConHeader::kDeclaredBytes,
                     InitialProfileConHeader::kAlignedBytes - InitialProfileConHeader::kDeclaredBytes}}) {
    const auto write = raw.Write(offset, initial.subspan(offset, size));
    REQUIRE_FALSE(write.error);
    REQUIRE(write.bytes == size);
  }
  vfs::FolderContentPackage::MountRequest mount{};
  mount.signature_class = 2;
  mount.data_offset = InitialProfileConHeader::kAlignedBytes;
  mount.logical_geometry = 0x100000000;
  mount.context_bytes = 0xA192;
  REQUIRE(raw.PublishMount(mount));

  // These fixture bytes deliberately stand in for the guest Account envelope
  // and profile members. This is a physical storage and canonical layout test.
  const std::vector<uint8_t> account(0x194, 0x56);
  const std::vector<uint8_t> gpd(0x1200, 0xB1);
  auto writer = stage->OpenAccountWriter(error);
  REQUIRE(writer);
  CHECK_FALSE(stage->SealAllocationMembers({}, error));
  REQUIRE_FALSE(writer->Write(0, account).error);
  REQUIRE_FALSE(writer->Close());
  auto members = stage->SealAllocationMembers(
      {{"FFFE07D1.gpd", gpd}, {"AvatarAssets-old", {0x4D}},
       {"AvatarAssets", {}, true}, {"AvatarAssets/item", {0x57}}}, error);
  CAPTURE(error.message());
  REQUIRE(members);
  REQUIRE_FALSE(error);
  CHECK_FALSE(std::filesystem::exists(source->path() / package));
  CHECK_FALSE(std::filesystem::exists(source->path() / header_path));
  REQUIRE(members->members().size() == 5);
  REQUIRE(members->entries().size() == members->members().size());
  CHECK(members->members()[0].relative == "Account");
  CHECK(members->members()[1].relative == "AvatarAssets");
  CHECK(members->members()[1].size == 0);
  CHECK(members->members()[2].relative == "AvatarAssets/item");
  CHECK(members->members()[3].relative == "AvatarAssets-old");
  CHECK(members->members()[4].relative == "FFFE07D1.gpd");
  std::array<uint8_t, 3> subset{};
  CHECK_FALSE(members->Read(0, 1, subset).error);
  CHECK((subset == std::array<uint8_t, 3>{0x56, 0x56, 0x56}));
  CHECK(members->Read(0, account.size() - 1, subset).error == std::errc::invalid_argument);
  CHECK(members->Read(1, 0, subset).error == std::errc::invalid_argument);

  const auto member_count = members->members().size();
  constexpr uint64_t birth = 133485408000000000ull;
  REQUIRE(members->MatchesDestination(*volume->identity(), package));
  CHECK_FALSE(members->MatchesDestination(*volume->identity(), package.parent_path()));
  const auto allocation = FreshProfileConEpoch::PrepareInitialAllocation(
      std::move(members), *volume->identity(), package, birth, error);
  CAPTURE(error.message());
  REQUIRE(allocation);
  REQUIRE_FALSE(error);
  const auto& descriptor = allocation->descriptor();
  std::memcpy(&meta.volume_descriptor.stfs, descriptor.data(), descriptor.size());
  std::memcpy(bytes.data(), &header, sizeof(header));
  REQUIRE_FALSE(folder_content_detail::SignNativeHeader(bytes, *signer));
  auto wrong = bytes;
  constexpr size_t descriptor_at = offsetof(vfs::XContentContainerHeader, content_metadata) +
      offsetof(vfs::XContentMetadata, volume_descriptor);
  wrong[descriptor_at + 8] ^= 1;  // Root hash byte in the volume descriptor.
  REQUIRE_FALSE(folder_content_detail::SignNativeHeader(wrong, *signer));
  CHECK(allocation->BindSignedHeader(wrong, signer->certificate(), error).empty());
  CHECK(error == std::errc::bad_message);

  REQUIRE_FALSE(raw.Write(0, std::span(bytes).first(sizeof(header))).error);
  const auto signed_header = raw.CaptureSignedCheckpoint(
      0x6000, signer->certificate(), error);
  REQUIRE_FALSE(error);
  REQUIRE(signed_header == bytes);
  const auto stored = allocation->BindSignedHeader(signed_header, signer->certificate(), error);
  REQUIRE_FALSE(error);
  REQUIRE(stored.size() > signed_header.size());
  CHECK(std::memcmp(stored.data()+0xA000, "XEPCM003", 8) == 0);
  CHECK(std::ranges::equal(std::span(stored).first(signed_header.size()), signed_header));
  const auto proof = FreshProfileConEpochTestAccess::ReadProof(
      stored, *volume->identity(), package, error);
  REQUIRE(proof);
  REQUIRE_FALSE(error);
  std::array<uint8_t, 4096> block{};
  std::ranges::copy(account, block.begin());
  CHECK_FALSE(proof->VerifyMemberBlock("Account", 0, block));
  block[0] ^= 1;
  CHECK(proof->VerifyMemberBlock("Account", 0, block));
  auto corrupt_origin = stored;
  corrupt_origin[0xA007] = '2';
  const auto digest = filesystem::content_mutation_wire::Digest(
      std::span(corrupt_origin).subspan(0xA000, corrupt_origin.size()-0xA000-32),error);
  REQUIRE_FALSE(error);
  std::copy(digest.begin(), digest.end(), corrupt_origin.end()-32);
  CHECK_FALSE(FreshProfileConEpochTestAccess::ReadProof(
      corrupt_origin, *volume->identity(), package, error));
  CHECK(error == std::errc::bad_message);
  REQUIRE_FALSE(stage->PrepareHeaderForFlush(stored));
  CHECK_FALSE(std::filesystem::exists(source->path() / package));
  CHECK_FALSE(std::filesystem::exists(source->path() / header_path));
  REQUIRE_FALSE(stage->PrepareHeaderForFlush(stored));
  CHECK(stage->PrepareHeaderForFlush(corrupt_origin) == std::errc::bad_message);
  const auto committed = stage->Commit(stored);
  CAPTURE(committed.error.message());
  REQUIRE(committed.complete);
  CHECK(allocation->BindSignedHeader(signed_header, signer->certificate(), error).empty());
  CHECK(error == std::errc::operation_canceled);

  std::vector<uint8_t> persisted;
  REQUIRE_FALSE(source->ReadFile(package / "Account", account.size(), persisted));
  CHECK(persisted == account);
  REQUIRE_FALSE(source->ReadFile(package / "FFFE07D1.gpd", gpd.size(), persisted));
  CHECK(persisted == gpd);
  stage.reset();
  before.reset();
  owner.reset();
  volume.reset();
  volume = filesystem::ManagedVolumeAuthority::Open(std::move(options));
  REQUIRE(volume);
  REQUIRE_FALSE(volume->error());
  owner = volume->mutations();
  const auto observed = owner->CaptureMetadata(
      filesystem::ContentMutationOwner::Kind::kHeader, package, header_path, error);
  REQUIRE(observed);
  REQUIRE_FALSE(error);
  CHECK(std::ranges::equal(observed->bytes(), stored));
  const auto profile = volume->content()->Subroot(package, false, error);
  REQUIRE(profile);
  REQUIRE_FALSE(error);
  std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>> snapshots;
  // Reserve the explicit flat profile participants. Reopen captures the
  // actual full nested census under the managed member set.
  for (const auto* member : {"Account", "FFFE07D1.gpd"}) {
    auto token = profile->CaptureSnapshot(member,0x1200,error);
    REQUIRE(token);
    REQUIRE_FALSE(error);
    snapshots.push_back(std::move(token));
  }
  const auto set = filesystem::SnapshotPublicationSet::Reserve(profile,std::move(snapshots),error);
  REQUIRE(set);
  REQUIRE_FALSE(error);
  const auto reopened = FreshProfileConEpochTestAccess::Open(
      volume, set, package, header_path, signer->certificate(), error);
  CAPTURE(error.message());
  REQUIRE(reopened);
  REQUIRE_FALSE(error);
  CHECK(reopened->declared_creation == birth);
  CHECK(reopened->original_legacy_header.empty());
  CHECK(reopened->logical->descriptor() == descriptor);
  CHECK(reopened->proof->rows().size() == member_count);
}
}  // namespace xe::kernel::xam::test
#endif
