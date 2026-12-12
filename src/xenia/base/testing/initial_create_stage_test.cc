/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/content_mutation_owner.h"
#include "xenia/base/managed_volume_authority.h"

#include <array>
#include <fstream>
#include <iterator>

#include "third_party/catch/include/catch.hpp"

#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
#include <cstdlib>

namespace xe::filesystem {
class InitialCreateStageTestAccess final {
 public:
  static auto CommitWithCustody(ContentMutationOwner& owner,
      ContentMutationOwner::InitialCreateStage& stage, std::span<const uint8_t> header,
      std::shared_ptr<const HostStorageRoot> root,
      const std::atomic<bool>* canceled = nullptr) {
    return owner.CommitInitialWithCustody(stage, header, std::move(root), canceled);
  }

  static auto Binding(const HostStorageContentLayout::Guard& layout) {
    return layout.binding();
  }

  static void StopRecord(ContentMutationOwner& owner, std::string suffix,
                         unsigned boundary) {
    owner.record_stop_suffix_ = std::move(suffix);
    owner.record_stop_boundary_ = boundary;
  }

  static std::filesystem::path Records(const ContentMutationOwner& owner) {
    return owner.records_->path();
  }

  static std::filesystem::path Staging(const ContentMutationOwner& owner) {
    return owner.staging_->path();
  }
};
}  // namespace xe::filesystem

namespace xe::filesystem::test {
namespace {
class InitialCreateScratch {
 public:
  InitialCreateScratch() {
    auto pattern =
        (std::filesystem::temp_directory_path() / "xenia-initial-create-XXXXXX")
            .string();
    const char* created = mkdtemp(pattern.data());
    REQUIRE(created);
    path = created;
    std::error_code error;
    content = HostStorageRoot::Open(path, false, error, 0);
    REQUIRE(content);
    REQUIRE_FALSE(error);
  }
  ~InitialCreateScratch() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  std::shared_ptr<const ManagedVolumeAuthority> Open() const {
    ManagedVolumeAuthority::Options options;
    options.content = content;
    options.source_id = "test-device";
    options.device_id = 3;
    options.state_parent_override = content;
    auto volume = ManagedVolumeAuthority::Open(std::move(options));
    REQUIRE(volume);
    REQUIRE_FALSE(volume->error());
    REQUIRE(volume->profile_writable());
    return volume;
  }

  std::filesystem::path path;
  std::shared_ptr<HostStorageRoot> content;
};
}  // namespace

TEST_CASE("A private Account File joins its exact closed bytes to initial content",
          "[base][storage][content_package][initial_create_stage][initial_account]") {
  InitialCreateScratch scratch;
  auto volume = scratch.Open();
  const auto owner = volume->mutations();
  const std::filesystem::path package =
      "E000000000000123/FFFE07D1/00010000/E000000000000123";
  const std::filesystem::path header =
      "E000000000000123/FFFE07D1/Headers/00010000/E000000000000123.header";
  const std::vector<uint8_t> envelope(0x194, 0x6D);
  const std::array additional{ContentPackageInitialMember{"FFFE07D1.gpd", {0x47}}};
  const std::array duplicate{ContentPackageInitialMember{"aCcoUnt", {0x41}}};
  const std::array<uint8_t, 3> signed_fixture{0x36, 0x30, 0x01};

  std::error_code error;
  auto expected = owner->CaptureMetadata(
      ContentMutationOwner::Kind::kCreate, package, header, error);
  REQUIRE(expected);
  REQUIRE_FALSE(error);
  auto stage = owner->BeginInitialCreateStage(package, expected, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  auto writer = stage->OpenAccountWriter(error);
  REQUIRE(writer);
  REQUIRE_FALSE(error);
  CHECK_FALSE(stage->OpenAccountWriter(error));
  CHECK(error == std::errc::operation_not_permitted);
  CHECK(stage->PutMembers(additional) == std::errc::device_or_resource_busy);
  CHECK_FALSE(stage->Commit(signed_fixture).complete);
  CHECK_FALSE(std::filesystem::exists(scratch.path / package));
  CHECK_FALSE(std::filesystem::exists(scratch.path / header));
  CHECK(writer->Write(1, envelope).error == std::errc::invalid_argument);
  CHECK(writer->Write(0, std::span(envelope).first(0x193)).error == std::errc::invalid_argument);

  SECTION("Mounted creation commits only the writer's successful complete envelope") {
    const auto wrote = writer->Write(0, envelope);
    REQUIRE_FALSE(wrote.error);
    CHECK(wrote.bytes == envelope.size());
    CHECK(writer->Write(0, envelope).error == std::errc::operation_not_permitted);
    REQUIRE_FALSE(writer->Close());
    CHECK(writer->Close() == std::errc::bad_file_descriptor);
    CHECK(stage->PutMembers(duplicate) == std::errc::file_exists);
    REQUIRE_FALSE(stage->PutMembers(additional));
    const auto receipt = stage->Commit(signed_fixture);
    CAPTURE(receipt.error.message());
    REQUIRE(receipt.complete);
    REQUIRE(owner->idle());
    std::vector<uint8_t> restored;
    REQUIRE_FALSE(volume->content()->ReadFile(package / "Account", 0x194, restored));
    CHECK(restored == envelope);
    CHECK(std::filesystem::exists(scratch.path / header));
  }
  SECTION("An incomplete close cannot be filled by the fallback recipe") {
    CHECK(writer->Close() == std::errc::bad_message);
    CHECK(stage->PutMembers(additional) == std::errc::operation_canceled);
    CHECK_FALSE(stage->Commit(signed_fixture).complete);
    CHECK_FALSE(std::filesystem::exists(scratch.path / package));
    CHECK_FALSE(std::filesystem::exists(scratch.path / header));
  }
  SECTION("Abandoning the owner revokes writes and retains fences until file close") {
    stage.reset();
    CHECK_FALSE(owner->idle());
    CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
    CHECK(writer->Write(0, envelope).error == std::errc::operation_canceled);
    CHECK(writer->Close() == std::errc::operation_canceled);
    CHECK(volume->content()->ContentNamespaceReady(header));
    CHECK_FALSE(std::filesystem::exists(scratch.path / package));
    CHECK_FALSE(std::filesystem::exists(scratch.path / header));
  }
  SECTION("A file destroyed without close cannot publish its bytes") {
    REQUIRE_FALSE(writer->Write(0, envelope).error);
    writer.reset();
    CHECK(stage->PutMembers(additional) == std::errc::operation_canceled);
    CHECK_FALSE(stage->Commit(signed_fixture).complete);
    CHECK_FALSE(std::filesystem::exists(scratch.path / package));
    CHECK_FALSE(std::filesystem::exists(scratch.path / header));
  }
}

TEST_CASE(
    "Private initial content keeps both public leaves absent until V5 Done",
    "[base][storage][content_package][initial_create_stage]") {
  InitialCreateScratch scratch;
  auto volume = scratch.Open();
  auto owner = volume->mutations();
  const std::filesystem::path package =
      "E000000000000123/FFFE07D1/00010000/E000000000000123";
  const std::filesystem::path header =
      "E000000000000123/FFFE07D1/Headers/00010000/E000000000000123.header";
  const std::vector<uint8_t> account{0x7a, 0x51, 0, 0x18};
  const std::array members{
      ContentPackageInitialMember{"Account", account, false},
      ContentPackageInitialMember{"sub", {}, true},
      ContentPackageInitialMember{"sub/settings", {0x42}, false},
  };
  // Opaque exact bytes, exercising format-neutral storage. These are not
  // console CON or Account fixtures and cannot prove native authentication.
  const std::vector<uint8_t> header_bytes{0x36, 0x30, 0x01};

  std::error_code error;
  auto token = owner->CaptureMetadata(ContentMutationOwner::Kind::kCreate,
                                      package, header, error);
  REQUIRE(token);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(token->exists());
  auto stage = owner->BeginInitialCreateStage(package, token, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  CHECK_FALSE(owner->idle());
  CHECK_FALSE(owner->Visible(package));
  CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
  CHECK(volume->content()->Create(package, true) ==
        std::errc::device_or_resource_busy);
  CHECK(owner->Recover() == std::errc::device_or_resource_busy);
  REQUIRE_FALSE(stage->PutMembers(members));
  CHECK_FALSE(std::filesystem::exists(scratch.path / package));
  CHECK_FALSE(std::filesystem::exists(scratch.path / header));

  bool committed = false;
  bool recover_after_reopen = false;
  SECTION(
      "Commit binds the exact late Header and private files across reopen") {
    committed = true;
    const auto receipt = stage->Commit(header_bytes);
    REQUIRE_FALSE(receipt.error);
    REQUIRE(receipt.complete);
    REQUIRE(receipt.durable);
    REQUIRE(owner->idle());
    REQUIRE(owner->Visible(package));

    stage.reset();
    token.reset();
    owner.reset();
    volume.reset();
    volume = scratch.Open();
    owner = volume->mutations();
    REQUIRE(owner->Visible(package));
    token = owner->CaptureMetadata(ContentMutationOwner::Kind::kHeader, package,
                                   header, error);
    REQUIRE(token);
    REQUIRE_FALSE(error);
    CHECK(std::vector<uint8_t>(token->bytes().begin(), token->bytes().end()) ==
          header_bytes);
    std::vector<uint8_t> loaded;
    REQUIRE_FALSE(
        volume->content()->ReadFile(package / "Account", 1024, loaded));
    CHECK(loaded == account);
    REQUIRE_FALSE(
        volume->content()->ReadFile(package / "sub/settings", 1024, loaded));
    CHECK(loaded == std::vector<uint8_t>{0x42});

    auto occupied = owner->BeginInitialCreateStage(package, token, error);
    CHECK_FALSE(occupied);
    CHECK(error == std::errc::file_exists);
  }
  SECTION("Durable stage retains both reservations through the consumer handoff") {
    InitialCreateScratch foreign;
    auto refused = InitialCreateStageTestAccess::CommitWithCustody(
        *owner, *stage, header_bytes, foreign.content);
    CHECK(refused.receipt.error == std::errc::no_such_device);
    CHECK_FALSE(refused.custody);
    CHECK_FALSE(std::filesystem::exists(scratch.path / package));
    const auto admission = volume->content()->GuestView(error);
    REQUIRE(admission);
    REQUIRE_FALSE(error);
    auto result = InitialCreateStageTestAccess::CommitWithCustody(
        *owner, *stage, header_bytes, admission);
    REQUIRE_FALSE(result.receipt.error);
    REQUIRE(result.receipt.complete);
    REQUIRE(result.receipt.durable);
    REQUIRE(result.custody);
    CHECK_FALSE(result.custody->CheckCurrent(result.custody->key()));
    CHECK_FALSE(owner->idle());
    CHECK_FALSE(owner->Visible(package));
    CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
    stage.reset();
    CHECK_FALSE(owner->idle());
    CHECK_FALSE(volume->content()->OpenFile(package / "Account", FileAccess::kFileWriteData, error));
    CHECK(error == std::errc::device_or_resource_busy);
    CHECK_FALSE(volume->content()->OpenFile(header, FileAccess::kFileWriteData, error));
    CHECK(error == std::errc::device_or_resource_busy);
    auto wrong = result.custody->key();
    wrong.package.replace_filename("wrong");
    CHECK(result.custody->CheckCurrent(wrong) == std::errc::permission_denied);
    CHECK_FALSE(result.custody->CaptureInitialLayout(wrong, error));
    CHECK(error == std::errc::permission_denied);
    CHECK_FALSE(admission->CaptureContentLayout(package, error));
    CHECK(error == std::errc::device_or_resource_busy);
    auto observed = result.custody->CaptureInitialLayout(result.custody->key(), error);
    REQUIRE(observed);
    REQUIRE_FALSE(error);
    CHECK(observed->header.size == header_bytes.size());
    CHECK(observed->layout->layout().entries().size() == members.size() + 1);
    const auto binding = InitialCreateStageTestAccess::Binding(*observed->layout);
    REQUIRE(binding);
    CHECK(std::ranges::equal(binding->header_bytes(), header_bytes));
    CHECK(binding->header_info().file_id == observed->layout->header()->info().file_id);
    // The temporary guard dies before consuming the durable owner. Its
    // immutable metadata points at the active ordinary guest source.
    observed.reset();
    CHECK_FALSE(owner->idle());
    result.custody.reset();
    const auto ordinary_member = admission->Subroot(package, false, error);
    REQUIRE(ordinary_member);
    REQUIRE_FALSE(error);
    CHECK(binding->MatchesMemberSource(*ordinary_member));
    const auto foreign_member = HostStorageRoot::Open(scratch.path / package, true, error, 0);
    REQUIRE(foreign_member);
    CHECK_FALSE(binding->MatchesMemberSource(*foreign_member));
    CHECK(owner->idle());
    CHECK(owner->Visible(package));
    CHECK(volume->content()->ContentNamespaceReady(header));
    const auto actual = owner->CaptureMetadata(ContentMutationOwner::Kind::kHeader,
        package, header, error);
    REQUIRE(actual);
    REQUIRE_FALSE(error);
    CHECK(std::ranges::equal(actual->bytes(), header_bytes));
    committed = true;
  }
  SECTION("Abandonment leaves recoverable bytes and no public package") {
    stage.reset();
  }
  SECTION("Restart recovers opaque stage independently of the old owner") {
    recover_after_reopen = true;
    stage.reset();
  }
  SECTION("Cancellation consumes the stage before canonical preparation") {
    const std::atomic<bool> canceled{true};
    const auto receipt = stage->Commit(header_bytes, &canceled);
    CHECK(receipt.error == std::errc::operation_canceled);
    CHECK_FALSE(receipt.complete);
    CHECK_FALSE(receipt.prepared_durable);
  }
  if (committed) {
    return;
  }
  REQUIRE_FALSE(owner->ready());
  if (recover_after_reopen) {
    token.reset();
    owner.reset();
    volume.reset();
    volume = scratch.Open();
    owner = volume->mutations();
  } else {
    REQUIRE_FALSE(owner->Recover());
  }
  REQUIRE(owner->idle());
  CHECK_FALSE(std::filesystem::exists(scratch.path / package));
  CHECK_FALSE(std::filesystem::exists(scratch.path / header));
  const auto preserved = owner->PreservedArtifacts();
  REQUIRE(preserved.size() == 1);
  std::ifstream saved(preserved.front() / "Account", std::ios::binary);
  REQUIRE(saved.is_open());
  CHECK(std::vector<uint8_t>(std::istreambuf_iterator<char>(saved), {}) ==
        account);
}
TEST_CASE("Private stage retains real namespace through promotion faults",
          "[base][storage][content_package][initial_create_stage]") {
  const bool restart = GENERATE(false, true);
  const char* interrupted_phase = ".plan";
  unsigned stop = 3;
  SECTION("Torn plan control bytes") {}
  SECTION("Plan renamed before parent durability") { stop = 2; }
  SECTION("Torn complete intent control bytes") {
    interrupted_phase = ".intent";
  }
  SECTION("Complete intent renamed before parent durability") {
    interrupted_phase = ".intent";
    stop = 2;
  }

  const bool canonical_plan =
      stop == 2 || interrupted_phase == std::string_view(".intent");
  const bool canonical_intent =
      stop == 2 && interrupted_phase == std::string_view(".intent");
  InitialCreateScratch scratch;
  auto volume = scratch.Open();
  auto owner = volume->mutations();
  const std::filesystem::path package =
      "E000000000000123/FFFE07D1/00010000/E000000000000123";
  const std::filesystem::path header =
      "E000000000000123/FFFE07D1/Headers/00010000/E000000000000123.header";
  const std::array members{
      ContentPackageInitialMember{"Account", {0x7a, 0x51, 0, 0x18}, false},
  };
  const std::vector<uint8_t> header_bytes{0x36, 0x30, 0x01};
  std::error_code error;
  auto expected = owner->CaptureMetadata(ContentMutationOwner::Kind::kCreate,
                                         package, header, error);
  REQUIRE(expected);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(expected->exists());
  auto stage = owner->BeginInitialCreateStage(package, expected, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(stage->PutMembers(members));

  InitialCreateStageTestAccess::StopRecord(*owner, interrupted_phase, stop);
  const auto receipt = stage->Commit(header_bytes);
  REQUIRE(receipt.error == std::errc::operation_canceled);
  REQUIRE_FALSE(receipt.complete);
  REQUIRE_FALSE(receipt.nonce.empty());
  stage.reset();
  REQUIRE_FALSE(owner->ready());
  CHECK_FALSE(volume->content()->ContentNamespaceReady(package));
  CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
  CHECK(volume->content()->Create(package, true) ==
        std::errc::device_or_resource_busy);
  const auto header_writer = volume->content()->OpenFile(
      header, FileAccess::kFileWriteData, error, true);
  CHECK_FALSE(header_writer);
  CHECK(error == std::errc::device_or_resource_busy);
  CHECK_FALSE(std::filesystem::exists(scratch.path / package));
  CHECK_FALSE(std::filesystem::exists(scratch.path / header));

  const auto records = InitialCreateStageTestAccess::Records(*owner);
  auto record = [&](const char* suffix) {
    return std::filesystem::exists(records /
                                   ("content-" + receipt.nonce + suffix));
  };
  CHECK(record(".plan") == canonical_plan);
  CHECK(record(".intent") == canonical_intent);
  if (restart) {
    expected.reset();
    owner.reset();
    volume.reset();
    volume = scratch.Open();
    owner = volume->mutations();
  } else {
    if (!canonical_plan) {
      InitialCreateStageTestAccess::StopRecord(*owner, ".keep0", 2);
      REQUIRE(owner->Recover() == std::errc::operation_canceled);
      CHECK_FALSE(volume->content()->ContentNamespaceReady(package));
      CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
    }
    REQUIRE_FALSE(owner->Recover());
  }
  REQUIRE(owner->ready());
  CHECK(volume->content()->ContentNamespaceReady(package));
  CHECK(volume->content()->ContentNamespaceReady(header));
  CHECK(record(".done") == canonical_intent);
  CHECK(record(".abort") == (canonical_plan && !canonical_intent));
  CHECK(record(".keep0") == !canonical_intent);

  if (canonical_intent) {
    std::vector<uint8_t> loaded;
    REQUIRE_FALSE(volume->content()->ReadFile(header, 1024, loaded));
    CHECK(loaded == header_bytes);
    REQUIRE_FALSE(
        volume->content()->ReadFile(package / "Account", 1024, loaded));
    CHECK(loaded == members.front().bytes);
  } else {
    CHECK_FALSE(std::filesystem::exists(scratch.path / package));
    CHECK_FALSE(std::filesystem::exists(scratch.path / header));
    const auto preserved = owner->PreservedArtifacts();
    const auto directory = std::find_if(
        preserved.begin(), preserved.end(), [&](const auto& artifact) {
          return artifact.filename() == ("preserved-" + receipt.nonce + "-d");
        });
    REQUIRE(directory != preserved.end());
    std::ifstream saved(*directory / "Account", std::ios::binary);
    REQUIRE(saved.is_open());
    CHECK(std::vector<uint8_t>(std::istreambuf_iterator<char>(saved), {}) ==
          members.front().bytes);
  }
  REQUIRE_FALSE(owner->Recover());
}

TEST_CASE("Aborted recovery refuses a replacement for its retained stage inode",
          "[base][storage][content_package][initial_create_stage]") {
  const unsigned boundary = GENERATE(2, 3);
  InitialCreateScratch scratch;
  const auto volume = scratch.Open();
  const auto owner = volume->mutations();
  const std::filesystem::path package =
      "E000000000000123/FFFE07D1/00010000/E000000000000123";
  const std::filesystem::path header =
      "E000000000000123/FFFE07D1/Headers/00010000/E000000000000123.header";
  const std::array members{
      ContentPackageInitialMember{"Account", {0x7a, 0x51}, false},
  };
  const std::vector<uint8_t> header_bytes{0x36, 0x30};
  std::error_code error;
  const auto expected = owner->CaptureMetadata(
      ContentMutationOwner::Kind::kCreate, package, header, error);
  REQUIRE(expected);
  REQUIRE_FALSE(error);
  auto stage = owner->BeginInitialCreateStage(package, expected, error);
  REQUIRE(stage);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(stage->PutMembers(members));
  InitialCreateStageTestAccess::StopRecord(*owner, ".plan", boundary);
  const auto receipt = stage->Commit(header_bytes);
  REQUIRE(receipt.error == std::errc::operation_canceled);
  stage.reset();

  const auto staging = InitialCreateStageTestAccess::Staging(*owner);
  const auto claimed = staging / ("package-" + receipt.nonce + ".tmp");
  const auto displaced = scratch.path / "displaced-stage";
  std::filesystem::rename(claimed, displaced);
  REQUIRE(std::filesystem::create_directory(claimed));
  std::filesystem::permissions(claimed, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace);
  CHECK(owner->Recover() == std::errc::state_not_recoverable);
  CHECK_FALSE(volume->content()->ContentNamespaceReady(package));
  CHECK_FALSE(volume->content()->ContentNamespaceReady(header));
  CHECK(std::filesystem::is_directory(claimed));
  CHECK(std::filesystem::is_regular_file(displaced / "Account"));

  std::filesystem::rename(claimed, scratch.path / "unused-replacement");
  std::filesystem::rename(displaced, claimed);
  REQUIRE_FALSE(owner->Recover());
  REQUIRE(owner->ready());
  CHECK(volume->content()->ContentNamespaceReady(package));
  CHECK(volume->content()->ContentNamespaceReady(header));
  CHECK(std::filesystem::is_regular_file(
      staging / ("preserved-" + receipt.nonce + "-d") / "Account"));
}

}  // namespace xe::filesystem::test
#endif
