/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_SYSTEM_FILES_INSTALLER_WX_H_
#define XENIA_UI_SYSTEM_FILES_INSTALLER_WX_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>

#include "xenia/base/retained_file_metadata.h"

class wxInputStream;
class wxWindow;

namespace xe {
enum class XContentType : uint32_t;
namespace ui {

enum class SystemFilesResult {
  kSuccess,
  kCancelled,
  // The zip isn't a USB system update.
  kNotSystemUpdate,
  kReadFailed,
  kWriteFailed,
  kMissingBaseFont,
  kInvalidBaseFont,
  kBaseFontMismatch,
  kBackupFailed,
  // The install failed and the previous one couldn't be put back. Its folders
  // are left in unrestored (or staging/previous if that move failed). Further
  // installs refuse either recovery location until it is dealt with.
  kRestoreFailed,
};

struct SystemFilesInstallOptions {
  // Optional explicitly selected user-owned retail JK base. Never modified.
  std::filesystem::path base_font;
  // Present only when this stream is a retained, verified download.
  std::function<bool()> verify_archive;
  // Scoped bytes supplied by the verified downloader when setup lacks a base.
  std::span<const uint8_t> downloaded_base_font;
};

enum class UpdateDownloadResult {
  kSuccess,
  kCancelled,
  kUnavailable,
  kVerificationFailed,
  kInsufficientSpace,
  kWriteFailed,
  // The installer already presents the specific failure.
  kInstallFailed,
};

// Fetches the pinned public USB package on demand. The verified ZIP remains
// available to |install| only for the duration of the call.
UpdateDownloadResult WithOfficialSystemUpdate(
    wxWindow *parent, const std::filesystem::path &system_path,
    const std::function<SystemFilesResult(
        wxInputStream&, const std::function<bool()>&)>& install);

// Supplies a pinned retail JK base only for the duration of the install call.
UpdateDownloadResult WithDownloadedSystemBaseFont(
    wxWindow* parent, const std::filesystem::path& system_path,
    const std::function<SystemFilesResult(std::span<const uint8_t>)>& install);

enum class ContentUpdate { kOptionalMedia, kXnaLauncher, kXnaCreatorsClub };

// The known archive member keeps its Xbox filename until the managed importer
// returns. The callback receives the title and type from the fixed source spec.
UpdateDownloadResult WithContentUpdate(
    wxWindow *parent, const std::filesystem::path &workspace,
    ContentUpdate update,
    const std::function<UpdateDownloadResult(
        const std::filesystem::path&, filesystem::RetainedFileInput,
        uint32_t, XContentType, uint32_t)>& install);

// Stages a USB system update and a verified matching retail base before any
// installed-folder replacement. MissingBaseFont is a prepublication result;
// an update supplying only a patch cannot create its missing base. A valid
// existing installed base is reused. Known generated substitutes are backed
// up durably outside temporary staging before an explicit repair is published.
SystemFilesResult InstallSystemFiles(
    const std::filesystem::path& zip_path,
    const std::filesystem::path& system_path,
    const std::function<bool(size_t done, size_t total)>& progress,
    const SystemFilesInstallOptions& options = {});

SystemFilesResult InstallSystemFiles(
    wxInputStream& zip, const std::filesystem::path& system_path,
    const std::function<bool(size_t done, size_t total)>& progress,
    const SystemFilesInstallOptions& options = {});

// Where InstallSystemFiles leaves a previous install it couldn't put back.
std::filesystem::path GetUnrestoredSystemFilesPath(
    const std::filesystem::path& system_path);

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_SYSTEM_FILES_INSTALLER_WX_H_
