/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/legacy_title_update_import.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "xenia/base/content_mutation_owner.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/mutex.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/util/xex2_info.h"
#include "xenia/kernel/xam/legacy_title_update_name.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

namespace xe::kernel::xam {
namespace {

bool IsCanceled(const std::atomic<bool>* canceled) {
  return canceled && canceled->load(std::memory_order_acquire);
}

}  // namespace

bool LegacyTitleUpdateMemberMatches(const LegacyTitleUpdateName& name,
                                    vfs::Entry& member) {
  constexpr size_t kHeaderBytes = offsetof(xex2_header, headers);
  constexpr size_t kDeltaPrefixBytes =
      offsetof(xex2_opt_delta_patch_descriptor, digest_source);
  if (member.size() < kHeaderBytes) {
    return false;
  }

  vfs::File* opened = nullptr;
  if (XFAILED(member.Open(vfs::FileAccess::kFileReadData, &opened)) ||
      !opened) {
    return false;
  }
  const auto close = [](vfs::File* file) { file->Destroy(); };
  std::unique_ptr<vfs::File, decltype(close)> file(opened, close);
  const auto read = [&](size_t offset, std::span<uint8_t> bytes) {
    size_t transferred = 0;
    return file->ReadSync(bytes, offset, &transferred) == X_STATUS_SUCCESS &&
           transferred == bytes.size();
  };
  const auto word = [](const uint8_t* bytes) {
    xe::be<uint32_t> value;
    std::memcpy(&value, bytes, sizeof(value));
    return uint32_t(value);
  };

  std::array<uint8_t, kHeaderBytes> header;
  if (!read(0, header) || word(header.data()) != cpu::kXEX2Signature ||
      !(word(header.data() + offsetof(xex2_header, module_flags)) &
        (XEX_MODULE_MODULE_PATCH | XEX_MODULE_PATCH_FULL |
         XEX_MODULE_PATCH_DELTA))) {
    return false;
  }
  const size_t header_size =
      word(header.data() + offsetof(xex2_header, header_size));
  const size_t count = word(header.data() + offsetof(xex2_header, header_count));
  if (header_size < kHeaderBytes || header_size > member.size() ||
      count > (header_size - kHeaderBytes) / sizeof(xex2_opt_header)) {
    return false;
  }
  const size_t table_end = kHeaderBytes + count * sizeof(xex2_opt_header);
  std::optional<size_t> delta_offset;
  std::array<uint8_t, 32 * sizeof(xex2_opt_header)> options;
  for (size_t pos = kHeaderBytes; pos < table_end;) {
    const auto block =
        std::span(options).first(std::min(options.size(), table_end - pos));
    if (!read(pos, block)) {
      return false;
    }
    for (size_t at = 0; at < block.size(); at += sizeof(xex2_opt_header)) {
      if (word(block.data() + at) == XEX_HEADER_DELTA_PATCH_DESCRIPTOR) {
        if (delta_offset) {
          return false;
        }
        delta_offset =
            word(block.data() + at + offsetof(xex2_opt_header, offset));
      }
    }
    pos += block.size();
  }
  constexpr size_t kMinimumDeltaBytes =
      offsetof(xex2_opt_delta_patch_descriptor, info);
  if (!delta_offset || *delta_offset < table_end || *delta_offset > header_size ||
      header_size - *delta_offset < kMinimumDeltaBytes) {
    return false;
  }

  std::array<uint8_t, kDeltaPrefixBytes> delta;
  if (!read(*delta_offset, delta)) {
    return false;
  }
  const size_t delta_size = word(delta.data());
  return delta_size >= kMinimumDeltaBytes &&
         delta_size <= header_size - *delta_offset &&
         name.MatchesDelta(
             word(delta.data() + offsetof(xex2_opt_delta_patch_descriptor,
                                         source_version_value)),
             word(delta.data() + offsetof(xex2_opt_delta_patch_descriptor,
                                         target_version_value)));
}

LegacyTitleUpdateImportReceipt PublishLegacyTitleUpdateCacheFile(
    const filesystem::HostStorageRoot& cache, std::string_view filename,
    filesystem::FileHandle& input,
    const filesystem::RetainedFileMetadata& metadata,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress, filesystem::ContentMutationOwner* owner) {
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
  // Every write still passes through the destination volume's allocation
  // authority. The buffer remains bounded regardless of the package size.
  const auto copy = [&](filesystem::FileHandle& stage) -> std::error_code {
    while (result.copied_bytes < metadata.size) {
      if (IsCanceled(canceled)) {
        return std::make_error_code(std::errc::operation_canceled);
      }
      const auto offset = static_cast<std::size_t>(result.copied_bytes);
      const auto length = std::min<uint64_t>(buffer.size(), metadata.size - offset);
      const auto chunk = std::span(buffer).first(static_cast<std::size_t>(length));
      const auto read = input.ReadResult(offset, chunk);
      if (read.error || read.bytes != length) {
        return read.error ? read.error : std::make_error_code(std::errc::io_error);
      }
      const auto written = stage.WriteAllResult(offset, chunk);
      result.copied_bytes += written.bytes;
      if (progress) {
        progress->store(result.copied_bytes, std::memory_order_release);
      }
      if (written.error || written.bytes != length) {
        return written.error ? written.error
                             : std::make_error_code(std::errc::io_error);
      }
    }
    return {};
  };

  auto stage = cache.OpenUnlinkedStage(final_path, result.error);
  if (result.error == std::errc::operation_not_supported && owner) {
    const auto named = owner->PublishNamedCacheImport(
        cache, final_path, input, metadata, copy, canceled, result.recovery_pending);
    result.error = named.error;
    result.published = named.published;
    result.durable = named.durable;
    return result;
  }
  if (!stage || (result.error = copy(*stage)) ||
      (result.error = stage->FlushResult()) ||
      (result.error = CheckRetainedFileContents(input, metadata))) {
    return result;
  }
  if (IsCanceled(canceled)) {
    result.error = std::make_error_code(std::errc::operation_canceled);
    return result;
  }
  result.error = cache.PublishUnlinkedStage(final_path, stage);
  if (result.error) {
    return result;
  }
  result.published = true;
  result.error = cache.FlushDirectory();
  result.durable = !result.error;
  return result;
}

}  // namespace xe::kernel::xam
