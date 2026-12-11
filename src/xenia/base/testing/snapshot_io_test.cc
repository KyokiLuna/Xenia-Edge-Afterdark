/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/snapshot_io.h"
#include "xenia/base/testing/snapshot_fixture.h"
#if XE_PLATFORM_LINUX
namespace xe::filesystem::test {
namespace {
struct StageFaultWriter {
  HostStorageSnapshotStage& real;
  size_t maximum = 1;
  bool fail = false, zero = false;
  std::atomic<bool>* cancel_after_write = nullptr;
  FileIoResult WriteResult(size_t offset, std::span<const uint8_t> bytes) {
    if (zero) { return {}; }
    auto result = real.WriteResult(offset, bytes.first(std::min(maximum, bytes.size())));
    if (!result.error && fail) { result.error = std::make_error_code(std::errc::io_error); }
    if (cancel_after_write) { cancel_after_write->store(true, std::memory_order_release); }
    return result;
  }
};
}
TEST_CASE("Snapshot transfer reports real partial bytes when the backend then fails",
          "[snapshot_publication][snapshot_transfer]") {
  SnapshotFixture f;
  bool created;
  std::error_code error;
  auto stage = f.profile->CreateSnapshotStage("stage.tmp", created, error);
  REQUIRE(stage);
  StageFaultWriter fault{*stage, 2, true, false, nullptr};
  const std::array<uint8_t, 4> next{4, 5, 6, 7};
  auto result = WriteSnapshotBytes(fault, next);
  REQUIRE(result.error == std::errc::io_error);
  REQUIRE(result.bytes == 2);
  stage.reset();
  REQUIRE(f.Bytes("stage.tmp") == std::vector<uint8_t>{4, 5});
}
TEST_CASE("Snapshot transfer loops actual short writes without assuming completion",
          "[snapshot_publication][snapshot_transfer]") {
  SnapshotFixture f;
  bool created;
  std::error_code error;
  auto stage = f.profile->CreateSnapshotStage("stage.tmp", created, error);
  REQUIRE(stage);
  StageFaultWriter fault{*stage};
  const std::array<uint8_t, 4> next{4, 5, 6, 7};
  auto result = WriteSnapshotBytes(fault, next);
  REQUIRE_FALSE(result.error);
  REQUIRE(result.bytes == 4);
  REQUIRE_FALSE(stage->FlushResult());
  stage.reset();
  REQUIRE(f.Bytes("stage.tmp") == std::vector<uint8_t>{4, 5, 6, 7});
}
TEST_CASE("Snapshot transfer zero progress returns an error with no invented bytes",
          "[snapshot_publication][snapshot_transfer]") {
  SnapshotFixture f;
  bool created;
  std::error_code error;
  auto stage = f.profile->CreateSnapshotStage("stage.tmp", created, error);
  REQUIRE(stage);
  StageFaultWriter fault{*stage, 1, false, true, nullptr};
  const std::array<uint8_t, 1> next{8};
  auto result = WriteSnapshotBytes(fault, next);
  REQUIRE(result.error == std::errc::io_error);
  REQUIRE(result.bytes == 0);
  stage.reset();
  REQUIRE(f.Bytes("stage.tmp").empty());
}
TEST_CASE("Snapshot transfer cancellation preserves real completed prefix",
          "[snapshot_publication][snapshot_transfer]") {
  SnapshotFixture f;
  bool created;
  std::error_code error;
  auto stage = f.profile->CreateSnapshotStage("stage.tmp", created, error);
  REQUIRE(stage);
  std::atomic<bool> canceled{false};
  StageFaultWriter fault{*stage, 2, false, false, &canceled};
  const std::array<uint8_t, 4> next{4, 5, 6, 7};
  auto result = WriteSnapshotBytes(fault, next, &canceled);
  REQUIRE(result.error == std::errc::operation_canceled);
  REQUIRE(result.bytes == 2);
  stage.reset();
  REQUIRE(f.Bytes("stage.tmp") == std::vector<uint8_t>{4, 5});
}

TEST_CASE("Snapshot stage verification preserves the explicit access time",
          "[snapshot_publication][snapshot_transfer][metadata]") {
  SnapshotFixture fixture;
  bool created = false;
  std::error_code error;
  auto stage = fixture.profile->CreateSnapshotStage("stage.tmp", created, error);
  REQUIRE(stage);
  REQUIRE(created);

  const std::array<uint8_t, 3> payload{4, 5, 6};
  const auto write = stage->WriteAllResult(0, payload);
  REQUIRE_FALSE(write.error);
  REQUIRE(write.bytes == payload.size());
  constexpr uint64_t access_time = 132537600040000000ull;
  REQUIRE_FALSE(stage->SetTimesResult(access_time, 0));

  std::array<uint8_t, payload.size()> observed{};
  const auto read = stage->ReadResult(0, observed);
  REQUIRE_FALSE(read.error);
  REQUIRE(read.bytes == payload.size());
  CHECK(observed == payload);
  REQUIRE_FALSE(stage->FlushResult());

  const auto metadata = stage->QueryMetadata(error);
  REQUIRE(metadata);
  REQUIRE_FALSE(error);
  CHECK(metadata->access_timestamp == access_time);
}
}  // namespace xe::filesystem::test
#endif
