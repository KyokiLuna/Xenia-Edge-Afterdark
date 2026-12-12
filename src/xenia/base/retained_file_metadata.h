/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_BASE_RETAINED_FILE_METADATA_H_
#define XENIA_BASE_RETAINED_FILE_METADATA_H_
#include <cstdint>
#include <optional>
#include <system_error>

#include "xenia/base/filesystem.h"

namespace xe::filesystem {
class FileHandle;
// One native open-file observation. Creation time is deliberately absent:
// POSIX ctime is not birth time. The VFS retains its existing creation value.
struct RetainedFileMetadata {
  uint64_t size = 0, allocated_bytes = 0;
  uint64_t access_timestamp = 0, write_timestamp = 0, change_timestamp = 0;
};
// The exact FileHandle remains owned throughout this call. Its existing
// QueryInfo validates backend authority; the native descriptor observation
// must match that open identity. No pathname is reopened or refreshed.
std::optional<RetainedFileMetadata> QueryRetainedFileMetadata(
    const FileHandle& file, std::error_code& error);
// Owns the original file and the write/change generation observed after its
// producer has finished. Access-time changes from readers are immaterial.
struct RetainedFileInput {
  std::unique_ptr<FileHandle> file;
  RetainedFileMetadata metadata;
};

inline std::error_code CheckRetainedFileContents(
    const FileHandle& file, const RetainedFileMetadata& expected) {
  std::error_code error;
  const auto current = QueryRetainedFileMetadata(file, error);
  if (!current) {
    return error ? error : std::make_error_code(std::errc::io_error);
  }
  if (current->size != expected.size ||
      current->write_timestamp != expected.write_timestamp ||
      current->change_timestamp != expected.change_timestamp) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }
  return {};
}
}  // namespace xe::filesystem
#endif  // XENIA_BASE_RETAINED_FILE_METADATA_H_
