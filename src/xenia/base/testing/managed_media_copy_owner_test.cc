/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/managed_media_copy_owner.h"

#include <cstdlib>
#include <fstream>
#include <iterator>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/platform.h"

#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace xe::filesystem {
namespace {

void Write(const std::filesystem::path& path, std::string_view text) {
  std::ofstream file(path, std::ios::binary);
  REQUIRE(file);
  file.write(text.data(), text.size());
  REQUIRE(file);
}

std::string Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  REQUIRE(file);
  return {std::istreambuf_iterator<char>(file), {}};
}

struct CopyScratch {
  std::filesystem::path home, storage, originals;
  CopyScratch() {
    auto path =
        (std::filesystem::temp_directory_path() / "xenia-media-copy-XXXXXX")
            .string();
    REQUIRE(mkdtemp(path.data()));
    home = path;
    storage = home / "storage";
    originals = home / "source";
    REQUIRE(std::filesystem::create_directory(storage));
    REQUIRE(std::filesystem::create_directory(originals));
  }
  ~CopyScratch() {
    std::error_code error;
    std::filesystem::remove_all(home, error);
  }
};

struct CopyRuntime {
  std::shared_ptr<HostStorageRoot> parent;
  std::shared_ptr<const MediaReferenceStore::Metadata> catalog;
  std::shared_ptr<const SnapshotRecoveryOwner> recovery;

  explicit CopyRuntime(const CopyScratch& scratch) {
    std::error_code error;
    parent = HostStorageRoot::Open(scratch.storage, false, error);
    INFO(error.message());
    REQUIRE(parent);
    catalog = MediaReferenceStore::OpenMetadata(parent);
    INFO(catalog->error().message());
    REQUIRE(catalog->root());
    recovery = SnapshotRecoveryOwner::Open(parent);
    INFO(recovery->error().message());
    REQUIRE(recovery->root());
  }

  std::unique_ptr<ManagedMediaCopyOwner> PayloadOwner() const {
    std::error_code error;
    auto owner = ManagedMediaCopyOwner::Open(parent, catalog, recovery, error);
    INFO(error.message());
    REQUIRE(owner);
    return owner;
  }

  std::unique_ptr<MediaCopySource> Folder(
      const std::filesystem::path& original) const {
    std::error_code error;
    auto host = HostStorageRoot::Open(original, true, error);
    INFO(error.message());
    REQUIRE(host);
    auto source = MediaSelection::CaptureFolder(host, error);
    INFO(error.message());
    REQUIRE(source);
    auto inspected = MediaCopySource::Capture(source, error);
    INFO(error.message());
    REQUIRE(inspected);
    return inspected;
  }

  std::optional<managed_media_copy::Record> Record(std::string_view id) const {
    std::error_code error;
    const auto leaf = MediaReferenceStore::Leaf(id);
    auto token = catalog->root()->CaptureSnapshot(
        leaf, managed_media_copy::kMaximumWireBytes, error, true);
    INFO(error.message());
    REQUIRE(token);
    if (!token->exists()) {
      return {};
    }
    const auto row =
        MediaReferenceStore::DecodeCatalogRecord(leaf, token->bytes());
    REQUIRE(row);
    return std::get<managed_media_copy::Record>(*row);
  }
};

constexpr std::string_view kPrimaryId = "1234567890abcdef1234567890abcdef";

ManagedMediaCopyOwner::ImportRequest Request() {
  return {std::string(kPrimaryId), "Copied sample", 3, 0,
          managed_media_copy::InputKind::kFolder};
}

std::filesystem::path Payload(const CopyScratch& scratch) {
  return scratch.storage / ".xenia-media-copies-v1" /
         managed_media_copy::PayloadLeaf(kPrimaryId);
}

std::filesystem::path Stage(const CopyScratch& scratch) {
  return scratch.storage / ".xenia-media-copies-v1" /
         managed_media_copy::StageLeaf(kPrimaryId);
}

}  // namespace

TEST_CASE("Managed media copy publishes real private bytes and restarts",
          "[base][managed_media_destination]") {
  CopyScratch scratch;
  const auto data = std::string((1 << 20) + 137, 'X');
  REQUIRE(
      std::filesystem::create_directories(scratch.originals / "a" / "empty"));
  Write(scratch.originals / "a" / "picture.jpg", data);
  Write(scratch.originals / "zero", "");
  {
    CopyRuntime runtime(scratch);
    auto owner = runtime.PayloadOwner();
    auto source = runtime.Folder(scratch.originals);
    const auto imported = owner->Import(Request(), *source);
    INFO(imported.error.message());
    REQUIRE_FALSE(imported.error);
    CHECK(imported.payload_published);
    CHECK(imported.ready);
    CHECK_FALSE(std::filesystem::exists(Stage(scratch)));
    const auto persisted = runtime.Record(kPrimaryId);
    REQUIRE(persisted);
    CHECK(persisted->phase == managed_media_copy::Phase::kReady);
    CHECK(persisted->members.size() == 4);
    CHECK(Read(Payload(scratch) / "a" / "picture.jpg") == data);
    CHECK(std::filesystem::is_directory(Payload(scratch) / "a" / "empty"));
    CHECK(std::filesystem::file_size(Payload(scratch) / "zero") == 0);
    std::error_code error;
    CHECK_FALSE(ManagedMediaCopyOwner::Open(runtime.parent, runtime.catalog,
                                            runtime.recovery, error));
    CHECK(error == std::errc::device_or_resource_busy);
    auto raw = HostStorageRoot::Open(Payload(scratch), true, error);
    REQUIRE(raw);
    CHECK_FALSE(raw->GuestView(error));
    CHECK(error == std::errc::permission_denied);
    auto plain = HostStorageRoot::Open(scratch.originals, true, error);
    REQUIRE(plain);
    auto file =
        plain->OpenFile("a/picture.jpg", FileAccess::kGenericRead, error);
    REQUIRE(file);
    auto info = file->QueryInfo(error);
    REQUIRE(info);
    CHECK(HostStorageRoot::AdmitGuestMount(
        std::vector<GuestHostBacking>{
            {scratch.originals / "a" / "picture.jpg", false, *info}},
        error));
  }
  Write(scratch.originals / "a" / "picture.jpg", "edited");
  {
    CopyRuntime reopened(scratch);
    auto owner = reopened.PayloadOwner();
    const auto recovered = owner->Recover(kPrimaryId);
    INFO(recovered.error.message());
    REQUIRE_FALSE(recovered.error);
    CHECK(recovered.ready);
    CHECK(Read(Payload(scratch) / "a" / "picture.jpg") == data);

    std::error_code error;
    auto raw = HostStorageRoot::Open(Payload(scratch), true, error);
    REQUIRE(raw);
    auto file = raw->OpenFile("a/picture.jpg", FileAccess::kGenericRead, error);
    REQUIRE(file);
    const auto busy = owner->Remove(kPrimaryId);
    CHECK(busy.error == std::errc::device_or_resource_busy);
    CHECK_FALSE(busy.payload_removed);
    REQUIRE(reopened.Record(kPrimaryId));
    CHECK(reopened.Record(kPrimaryId)->phase ==
          managed_media_copy::Phase::kRemovalPending);
    CHECK(std::filesystem::exists(Payload(scratch)));
    file.reset();

    // A separate open file description with a shared native lease models a
    // competing emulator process independently of this process's VFS tables.
    const int lease = open(Payload(scratch).c_str(),
                           O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    REQUIRE(lease >= 0);
    REQUIRE(flock(lease, LOCK_SH | LOCK_NB) == 0);
    const auto external_reader = owner->Recover(kPrimaryId);
    CHECK(external_reader.error == std::errc::device_or_resource_busy);
    CHECK(std::filesystem::exists(Payload(scratch)));
    REQUIRE(close(lease) == 0);

    const auto removed = owner->Recover(kPrimaryId);
    INFO(removed.error.message());
    REQUIRE_FALSE(removed.error);
    CHECK(removed.payload_removed);
    CHECK_FALSE(std::filesystem::exists(Payload(scratch)));
    CHECK_FALSE(reopened.Record(kPrimaryId));
    CHECK(Read(scratch.originals / "a" / "picture.jpg") == "edited");
  }
}

TEST_CASE("Managed media recovery discards a recorded partial stage only",
          "[base][managed_media_destination]") {
  CopyScratch scratch;
  Write(scratch.originals / "a", "first");
  Write(scratch.originals / "b", "second");
  CopyRuntime runtime(scratch);
  auto owner = runtime.PayloadOwner();
  auto source = runtime.Folder(scratch.originals);
  Write(scratch.originals / "b", "edit");
  const auto partial = owner->Import(Request(), *source);
  REQUIRE(partial.error);
  CHECK_FALSE(partial.ready);
  CHECK(Read(Stage(scratch) / "a") == "first");
  CHECK(std::filesystem::file_size(Stage(scratch) / "b") == 0);
  REQUIRE(runtime.Record(kPrimaryId));
  CHECK(runtime.Record(kPrimaryId)->phase ==
        managed_media_copy::Phase::kPreparing);

  SECTION("recover the exact partially written tree") {
    owner.reset();
    auto replay = runtime.PayloadOwner();
    const auto discarded = replay->Recover(kPrimaryId);
    INFO(discarded.error.message());
    REQUIRE_FALSE(discarded.error);
    CHECK_FALSE(discarded.ready);
    CHECK_FALSE(std::filesystem::exists(Stage(scratch)));
    CHECK_FALSE(runtime.Record(kPrimaryId));
  }
  SECTION("preserve an injected unknown member") {
    Write(Stage(scratch) / "foreign", "original from outside the import");
    std::filesystem::permissions(Stage(scratch) / "foreign",
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write);
    const auto refused = owner->Recover(kPrimaryId);
    CHECK(refused.error == std::errc::state_not_recoverable);
    CHECK(Read(Stage(scratch) / "foreign") ==
          "original from outside the import");
    CHECK(runtime.Record(kPrimaryId));
  }
  CHECK_FALSE(std::filesystem::exists(Payload(scratch)));
  CHECK(Read(scratch.originals / "a") == "first");
  CHECK(Read(scratch.originals / "b") == "edit");
}

TEST_CASE(
    "Media catalog writer and exact removal marker have separate lifetimes",
    "[base][managed_media_destination][managed_media_producer]") {
  using managed_media_copy::Phase;
  CopyScratch scratch;
  Write(scratch.originals / "sample.jpg", "copy and reference");
  CopyRuntime runtime(scratch);
  std::error_code error;
  REQUIRE_FALSE(ManagedMediaCopyOwner::RegisterPayload(
      runtime.parent, runtime.catalog, runtime.recovery, error, false));
  REQUIRE(error == std::errc::no_such_file_or_directory);
  auto writer = MediaReferenceStore::AcquireWriter(runtime.catalog, error);
  REQUIRE(writer);
  REQUIRE_FALSE(MediaReferenceStore::AcquireWriter(runtime.catalog, error));
  REQUIRE(error == std::errc::device_or_resource_busy);
  auto raw = HostStorageRoot::Open(scratch.originals, true, error);
  REQUIRE(raw);
  auto selected = MediaSelection::CaptureFolder(raw, error);
  REQUIRE(selected);
  const auto saved =
      MediaReferenceStore::Save(*writer, *runtime.recovery, "only-a-reference",
                                4, "Reference", R"(\Device\Mass5)", *selected);
  REQUIRE_FALSE(saved.error);
  REQUIRE(saved.durable);
  CHECK_FALSE(
      std::filesystem::exists(scratch.storage / ".xenia-media-copies-v1"));

  const auto registration = ManagedMediaCopyOwner::RegisterPayload(
      runtime.parent, runtime.catalog, runtime.recovery, error);
  REQUIRE(registration);
  auto owner = ManagedMediaCopyOwner::Open(registration, writer, error);
  REQUIRE(owner);
  REQUIRE_FALSE(ManagedMediaCopyOwner::Open(registration, writer, error));
  CHECK(error == std::errc::device_or_resource_busy);
  auto source = runtime.Folder(scratch.originals);
  auto imported = owner->Import(Request(), *source);
  REQUIRE_FALSE(imported.error);
  REQUIRE(imported.ready);
  CHECK(imported.catalog.phase == Phase::kReady);
  CHECK(imported.catalog.published);
  CHECK(imported.catalog.durable);

  const auto ready = runtime.Record(kPrimaryId);
  REQUIRE(ready);
  auto stale = *ready;
  stale.name += " stale";
  CHECK(owner->BeginRemoval(stale).error == std::errc::state_not_recoverable);
  CHECK(owner->Recover(stale).error == std::errc::state_not_recoverable);
  const auto marked = owner->BeginRemoval(*ready);
  REQUIRE_FALSE(marked.error);
  CHECK(marked.catalog.phase == Phase::kRemovalPending);
  CHECK(marked.catalog.published);
  CHECK(marked.catalog.durable);
  CHECK_FALSE(marked.catalog.erased);
  CHECK_FALSE(marked.payload_removed);
  CHECK(std::filesystem::exists(Payload(scratch) / "sample.jpg"));
  const auto pending = runtime.Record(kPrimaryId);
  REQUIRE(pending);
  const auto again = owner->BeginRemoval(*pending);
  REQUIRE_FALSE(again.error);
  CHECK(again.catalog.durable);
  CHECK_FALSE(again.catalog.published);
  CHECK_FALSE(again.payload_removed);

  const auto removed = owner->Recover(*pending);
  REQUIRE_FALSE(removed.error);
  CHECK(removed.catalog.durable);
  CHECK(removed.catalog.erased);
  CHECK(removed.payload_removed);
  CHECK_FALSE(std::filesystem::exists(Payload(scratch)));
  owner.reset();
  const auto deleted = MediaReferenceStore::Remove(*writer, *runtime.recovery,
                                                   "only-a-reference");
  REQUIRE_FALSE(deleted.error);
  CHECK(deleted.durable);
  CHECK(Read(scratch.originals / "sample.jpg") == "copy and reference");
}

TEST_CASE("Managed media admission protects real floor and foreign targets",
          "[base][managed_media_destination]") {
  CopyScratch scratch;
  Write(scratch.originals / "p", "profile cats");
  CopyRuntime runtime(scratch);
  auto owner = runtime.PayloadOwner();
  SECTION("a foreign directory is preserved") {
    REQUIRE(std::filesystem::create_directory(Payload(scratch)));
    Write(Payload(scratch) / "p", "unrelated");
    const auto source = runtime.Folder(scratch.originals);
    const auto result = owner->Import(Request(), *source);
    CHECK(result.error == std::errc::file_exists);
    CHECK(Read(Payload(scratch) / "p") == "unrelated");
  }
  SECTION(
      "destination preflight uses physical logical growth and the reserve") {
    const auto available = std::filesystem::space(scratch.storage).available;
    REQUIRE(available > kHostStorageReserve);
    std::filesystem::resize_file(scratch.originals / "p", available);
    const auto source = runtime.Folder(scratch.originals);
    REQUIRE(source->logical_bytes() == available);
    const auto result = owner->Import(Request(), *source);
    CHECK(result.error == std::errc::no_space_on_device);
    CHECK_FALSE(std::filesystem::exists(Payload(scratch)));
  }
  CHECK_FALSE(std::filesystem::exists(Stage(scratch)));
  CHECK_FALSE(runtime.Record(kPrimaryId));
}

}  // namespace xe::filesystem
#endif
