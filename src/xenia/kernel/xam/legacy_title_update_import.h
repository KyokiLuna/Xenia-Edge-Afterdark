/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_IMPORT_H_
#define XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_IMPORT_H_

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace xe::filesystem {
class FileHandle;
class HostStorageRoot;
struct RetainedFileMetadata;
}  // namespace xe::filesystem

namespace xe::kernel::xam {

struct LegacyTitleUpdateImportReceipt {
  std::error_code error;
  std::filesystem::path retained_stage;
  uint64_t copied_bytes = 0;
  bool published = false;
  bool durable = false;
};

// The caller owns cache registration and has validated the STFS package,
// title and update metadata using the same retained input handle. Publish a
// single intact file, with no replace right in the guest's ASCII namespace.
// A failed or uncertain stage is returned so that only its actual owner can
// recover it. Its name cannot be matched by the stock title-update lookup.
LegacyTitleUpdateImportReceipt PublishLegacyTitleUpdateCacheFile(
    const filesystem::HostStorageRoot& cache, std::string_view filename,
    filesystem::FileHandle& input,
    const filesystem::RetainedFileMetadata& metadata,
    const std::atomic<bool>* canceled = nullptr,
    std::atomic<uint64_t>* progress = nullptr);

}  // namespace xe::kernel::xam

#endif  // XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_IMPORT_H_
