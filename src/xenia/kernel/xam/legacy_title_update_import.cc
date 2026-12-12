/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/legacy_title_update_import.h"

#include <algorithm>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/mutex.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/kernel/xam/legacy_title_update_name.h"

namespace xe::kernel::xam {
namespace {

std::filesystem::path MakeStageName() {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::random_device random;
  std::string name = ".afterdark-cache-import-";
  for (int i = 0; i < 4; ++i) {
    auto value = uint32_t(random());
    for (int digit = 0; digit < 8; ++digit) {
      name += kHex[value & 0xF];
      value >>= 4;
    }
  }
  return name + ".partial";
}

bool IsCanceled(const std::atomic<bool>* canceled) {
  return canceled && canceled->load(std::memory_order_acquire);
}

}  // namespace

LegacyTitleUpdateImportReceipt PublishLegacyTitleUpdateCacheFile(
    const filesystem::HostStorageRoot& cache, std::string_view filename,
    filesystem::FileHandle& input,
    const filesystem::RetainedFileMetadata& metadata,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress) {
  using filesystem::CheckRetainedFileContents;
  LegacyTitleUpdateImportReceipt result;
  if (global_critical_region::is_held_by_current_thread()) {
    result.error = std::make_error_code(std::errc::operation_not_permitted);
    return result;
  }
  if (!LegacyTitleUpdateName::Parse(filename) || !metadata.size ||
      metadata.size > std::numeric_limits<uint32_t>::max()) {
    result.error = std::make_error_code(std::errc::invalid_argument);
    return result;
  }
  if (IsCanceled(canceled)) {
    result.error = std::make_error_code(std::errc::operation_canceled);
    return result;
  }
  if ((result.error = CheckRetainedFileContents(input, metadata))) {
    return result;
  }
  const std::filesystem::path final_path(filename);
  const auto slot = cache.CaptureSnapshot(final_path, 0, result.error, true);
  if ((slot && slot->exists()) || result.error == std::errc::file_too_large) {
    result.error = std::make_error_code(std::errc::file_exists);
    return result;
  }
  if (!slot) {
    return result;
  }

  const auto space = cache.Observe();
  if (space.error || space.read_only || !space.available) {
    result.error = space.error
                       ? space.error
                       : std::make_error_code(
                             space.read_only ? std::errc::read_only_file_system
                                             : std::errc::no_such_device);
    return result;
  }
  if (space.usable_bytes < metadata.size) {
    result.error = std::make_error_code(std::errc::no_space_on_device);
    return result;
  }

  constexpr std::size_t kChunkBytes = 256 * 1024;
  std::vector<uint8_t> buffer(std::min<uint64_t>(metadata.size, kChunkBytes));
  const auto stage_path = MakeStageName();
  const auto stage = cache.OpenFile(
      stage_path, filesystem::FileAccess::kFileWriteData, result.error, true);
  if (!stage) {
    return result;
  }
  result.retained_stage = stage_path;

  // Each real write uses the volume's shared allocation guard. The first
  // observation is an early refusal for known insufficient capacity.
  while (result.copied_bytes < metadata.size) {
    if (IsCanceled(canceled)) {
      result.error = std::make_error_code(std::errc::operation_canceled);
      return result;
    }
    const auto offset = static_cast<std::size_t>(result.copied_bytes);
    const auto length =
        std::min<uint64_t>(buffer.size(), metadata.size - offset);
    const auto chunk =
        std::span(buffer).first(static_cast<std::size_t>(length));
    const auto read = input.ReadResult(offset, chunk);
    if (read.error || read.bytes != length) {
      result.error =
          read.error ? read.error : std::make_error_code(std::errc::io_error);
      return result;
    }
    const auto written = stage->WriteAllResult(offset, chunk);
    result.copied_bytes += written.bytes;
    if (progress) {
      progress->store(result.copied_bytes, std::memory_order_release);
    }
    if (written.error || written.bytes != length) {
      result.error = written.error ? written.error
                                   : std::make_error_code(std::errc::io_error);
      return result;
    }
  }

  // Keep the actual stage handle through rename. A stage replaced at the
  // same spelling cannot satisfy its stored lease identity.
  if ((result.error = stage->FlushResult()) ||
      (result.error = CheckRetainedFileContents(input, metadata))) {
    return result;
  }
  if (IsCanceled(canceled)) {
    result.error = std::make_error_code(std::errc::operation_canceled);
    return result;
  }
  result.error = cache.Rename(
      stage_path, final_path, false, stage->storage_lease(), nullptr,
      filesystem::HostStorageRoot::RenameDestinationPolicy::kGuestAsciiFolded);
  if (result.error) {
    return result;
  }
  result.published = true;
  result.retained_stage.clear();
  result.error = cache.FlushDirectory();
  result.durable = !result.error;
  return result;
}

}  // namespace xe::kernel::xam
