/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/legacy_title_update_import.h"

#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"

#if XE_PLATFORM_LINUX
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if !XE_PLATFORM_WIN32
namespace xe::kernel::xam {
namespace {

struct ScratchDirectory {
  std::filesystem::path path;

  ScratchDirectory() {
    std::random_device random;
    path = std::filesystem::temp_directory_path() /
           ("xenia-cache-import-" + std::to_string(random()) + "-" +
            std::to_string(random()));
    REQUIRE(std::filesystem::create_directory(path));
  }

  ~ScratchDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

class ObservedRead final : public filesystem::FileHandle {
 public:
  ObservedRead(FileHandle& input, std::function<void(size_t)> after_read)
      : FileHandle(input.path()), input_(input), after_read_(std::move(after_read)) {}

  intptr_t native_handle() const override { return input_.native_handle(); }

  std::optional<filesystem::FileHandleInfo> QueryInfo(
      std::error_code& error) const override {
    return input_.QueryInfo(error);
  }
  filesystem::FileIoResult ReadResult(size_t offset,
                                      std::span<uint8_t> bytes) override {
    const auto result = input_.ReadResult(offset, bytes);
    after_read_(offset);
    return result;
  }
  bool Read(size_t offset, void* bytes, size_t length, size_t* count) override {
    return input_.Read(offset, bytes, length, count);
  }
  bool Write(size_t, const void*, size_t, size_t*) override { return false; }
  bool SetLength(size_t) override { return false; }
  bool SetTimes(uint64_t, uint64_t, uint64_t) override { return false; }
  void Flush() override {}

 private:
  FileHandle& input_;
  std::function<void(size_t)> after_read_;
};

TEST_CASE("Legacy update cache publication retains the entire source",
          "[kernel][content][legacy_cache][cache_publication]") {
  constexpr std::string_view kName = "TU_1C4S1UH_200000C000000.0000000G000G3";
  ScratchDirectory scratch;
  const auto original = scratch.path / "packed-source";
  const auto destination = scratch.path / "managed-cache";
  REQUIRE(std::filesystem::create_directory(destination));

  std::vector<uint8_t> payload(500123);
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<uint8_t>(i >> 10) ^ static_cast<uint8_t>(i);
  }
  {
    std::ofstream stream(original, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(payload.data()), payload.size());
    REQUIRE(stream.good());
  }
  std::error_code error;
  auto input = filesystem::FileHandle::OpenExisting(
      original, filesystem::FileAccess::kFileReadData);
  REQUIRE(input);
  const auto metadata = filesystem::QueryRetainedFileMetadata(*input, error);
  REQUIRE_FALSE(error);
  REQUIRE(metadata);
  auto cache = filesystem::HostStorageRoot::Open(destination, false, error);
  REQUIRE_FALSE(error);
  REQUIRE(cache);

  SECTION("committed bytes reopen and a duplicate keeps the first file") {
    std::atomic<uint64_t> progress = 0;
    const auto receipt = PublishLegacyTitleUpdateCacheFile(
        *cache, kName, *input, *metadata, nullptr, &progress);
    REQUIRE_FALSE(receipt.error);
    REQUIRE(receipt.published);
    REQUIRE(receipt.durable);
    CHECK_FALSE(receipt.recovery_pending);
    CHECK(receipt.copied_bytes == payload.size());
    CHECK(progress == payload.size());

    cache.reset();
    cache = filesystem::HostStorageRoot::Open(destination, false, error);
    REQUIRE_FALSE(error);
    REQUIRE(cache);
    std::vector<uint8_t> installed;
    REQUIRE_FALSE(cache->ReadFile(kName, payload.size(), installed));
    CHECK(installed == payload);

    const auto duplicate =
        PublishLegacyTitleUpdateCacheFile(*cache, kName, *input, *metadata);
    CHECK(duplicate.error == std::errc::file_exists);
    CHECK_FALSE(duplicate.published);
    CHECK_FALSE(duplicate.recovery_pending);
    REQUIRE_FALSE(cache->ReadFile(kName, payload.size(), installed));
    CHECK(installed == payload);
    CHECK_FALSE(filesystem::CheckRetainedFileContents(*input, *metadata));
  }

  SECTION("cancellation stops before opening a cache entry") {
    std::atomic<bool> canceled = true;
    const auto receipt = PublishLegacyTitleUpdateCacheFile(
        *cache, kName, *input, *metadata, &canceled);
    CHECK(receipt.error == std::errc::operation_canceled);
    CHECK_FALSE(receipt.published);
    CHECK(std::filesystem::is_empty(destination));
  }

  SECTION("cancellation during copy removes only the owned stage") {
    std::atomic<bool> canceled = false;
    ObservedRead canceling_input(*input, [&](size_t) {
      canceled.store(true, std::memory_order_release);
    });
    const auto receipt = PublishLegacyTitleUpdateCacheFile(
        *cache, kName, canceling_input, *metadata, &canceled);
    CHECK(receipt.error == std::errc::operation_canceled);
    CHECK_FALSE(receipt.published);
    CHECK(receipt.copied_bytes == 256 * 1024);
    CHECK_FALSE(receipt.recovery_pending);
    CHECK(std::filesystem::is_empty(destination));
    CHECK_FALSE(filesystem::CheckRetainedFileContents(*input, *metadata));
  }

#if XE_PLATFORM_LINUX
  SECTION("a stopped writer leaves no published or partial entry and can retry") {
    auto probe = cache->OpenUnlinkedStage(kName, error);
    if (!probe && error == std::errc::operation_not_supported) {
      WARN("The test filesystem does not support unlinked stages");
      return;
    }
    REQUIRE_FALSE(error);
    REQUIRE(probe);
    probe.reset();
    int checkpoint[2];
    REQUIRE(pipe(checkpoint) == 0);
    const pid_t writer = fork();
    if (writer == 0) {
      close(checkpoint[0]);
      ObservedRead stopping_input(*input, [&](size_t offset) {
        // The first write completes before the second read enters the source.
        if (offset == 256 * 1024) {
          if (write(checkpoint[1], "W", 1) != 1) { _exit(3); }
          for (;;) { pause(); }
        }
      });
      (void)PublishLegacyTitleUpdateCacheFile(*cache, kName, stopping_input,
                                              *metadata);
      _exit(2);
    }
    close(checkpoint[1]);
    if (writer < 0) { close(checkpoint[0]); }
    REQUIRE(writer > 0);
    pollfd pending{checkpoint[0], POLLIN, 0};
    char reached = 0;
    const bool ready = poll(&pending, 1, 15000) == 1 &&
                       read(checkpoint[0], &reached, 1) == 1;
    close(checkpoint[0]);
    const bool absent_during_copy = std::filesystem::is_empty(destination, error);
    const auto terminated = kill(writer, SIGKILL);
    int status = 0;
    while (waitpid(writer, &status, 0) < 0 && errno == EINTR) {}
    REQUIRE(ready);
    REQUIRE(reached == 'W');
    REQUIRE(terminated == 0);
    REQUIRE(WIFSIGNALED(status));
    REQUIRE(WTERMSIG(status) == SIGKILL);
    REQUIRE_FALSE(error);
    CHECK(absent_during_copy);
    cache.reset();
    cache = filesystem::HostStorageRoot::Open(destination, false, error);
    REQUIRE_FALSE(error);
    REQUIRE(cache);
    CHECK(std::filesystem::is_empty(destination));
    const auto retry = PublishLegacyTitleUpdateCacheFile(*cache, kName, *input,
                                                         *metadata);
    REQUIRE_FALSE(retry.error);
    REQUIRE(retry.durable);
    std::vector<uint8_t> installed;
    REQUIRE_FALSE(cache->ReadFile(kName, payload.size(), installed));
    CHECK(installed == payload);
    CHECK_FALSE(filesystem::CheckRetainedFileContents(*input, *metadata));
  }
#endif

  SECTION("changed input is refused before publication") {
    {
      std::ofstream stream(original, std::ios::binary | std::ios::app);
      stream.put('x');
      REQUIRE(stream.good());
    }
    const auto receipt =
        PublishLegacyTitleUpdateCacheFile(*cache, kName, *input, *metadata);
    CHECK(receipt.error == std::errc::state_not_recoverable);
    CHECK_FALSE(receipt.published);
    CHECK(std::filesystem::is_empty(destination));
  }

  SECTION("insufficient allocatable space leaves the cache empty") {
    auto limited_space = filesystem::HostStorageSpace::ForPath(
        destination, 0, error, [](const auto&, auto&) {
          return std::filesystem::space_info{4096, 4096, 4096};
        });
    REQUIRE_FALSE(error);
    REQUIRE(limited_space);
    auto limited = filesystem::HostStorageRoot::Open(destination, false, error,
                                                     0, limited_space);
    REQUIRE_FALSE(error);
    REQUIRE(limited);
    const auto receipt =
        PublishLegacyTitleUpdateCacheFile(*limited, kName, *input, *metadata);
    CHECK(receipt.error == std::errc::no_space_on_device);
    CHECK_FALSE(receipt.published);
    CHECK(std::filesystem::is_empty(destination));
  }
}

}  // namespace
}  // namespace xe::kernel::xam
#endif
