/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/legacy_title_update_import.h"

#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"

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
    CHECK(receipt.retained_stage.empty());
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
    CHECK(duplicate.retained_stage.empty());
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
