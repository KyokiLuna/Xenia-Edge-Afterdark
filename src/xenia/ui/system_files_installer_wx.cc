/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/system_files_installer_wx.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <wx/dialog.h>
#include <wx/file.h>
#include <wx/gauge.h>
#include <wx/intl.h>
#include <wx/log.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/webrequest.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>

#include "third_party/fmt/include/fmt/format.h"
#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "third_party/zlib-ng/zlib-ng.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#include "xenia/base/utf8.h"
#include "xenia/kernel/xam/system_font.h"
#include "xenia/kernel/xam/system_manifest.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/xbox.h"

#if !XE_PLATFORM_WIN32
#include <fcntl.h>
#endif

namespace xe {
namespace ui {

namespace {

constexpr std::string_view kUpdateFolder = "$SystemUpdate/";
constexpr std::string_view kFlashPrefix = "$flash_";
#if !XE_PLATFORM_WIN32
constexpr std::string_view kBaseFontName = "xenonjklatin.xtt";
#endif

#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
struct PinnedArchive {
  const char *url;
  size_t bytes;
  uint64_t workspace;
  std::array<uint8_t, 32> digest;
};

constexpr PinnedArchive kOfficialSystemUpdate{
    "https://download.microsoft.com/download/8/f/4/"
    "8f456817-e264-4207-9b95-6efc990fee98/SystemUpdate_17559_USB.zip",
    115992188,
    320ull << 20,
    {
        0x38, 0x88, 0x5a, 0x3a, 0xb6, 0xb9, 0x85, 0x4f, 0xb4, 0xfa, 0x31,
        0xd5, 0xdd, 0xf2, 0x1a, 0x4f, 0xdd, 0xfd, 0x4c, 0xfb, 0x25, 0xe2,
        0x19, 0x06, 0x0c, 0xfb, 0x0c, 0x2f, 0xb3, 0x1f, 0x20, 0x8f,
    }};

// The pinned mirror supplies the matching retail base for the 17559 patch.
constexpr PinnedArchive kSystemBaseFont{
    "https://raw.githubusercontent.com/dps-910/Original-Fonts-Xbox-360/"
    "3efc90aa65356c2f3c5a65c601785d98d754220c/xenonjklatin.xtt",
    1736704,
    4ull << 20,
    {
        0x9f, 0x20, 0x40, 0x9b, 0xbe, 0x22, 0xca, 0x92, 0xd4, 0x83, 0xc2,
        0x4a, 0xa0, 0x93, 0x0a, 0xc8, 0xec, 0x76, 0x17, 0x12, 0xc1, 0x6d,
        0x00, 0xc4, 0x77, 0xf1, 0x45, 0x07, 0x1e, 0x70, 0x74, 0x25,
    }};

struct PinnedContentUpdate {
  PinnedArchive archive;
  const char *member;
  size_t bytes;
  uint32_t title;
  XContentType type;
  uint32_t version;
};

// Third-party archives selected by the user. Sizes and hashes are from the
// exact verified responses; unchanged package bytes go to the host importer.
constexpr PinnedContentUpdate kContentUpdates[] = {
    {{"https://digiex.net/attachments/"
      "optional-media-update-12-12-2011-zip.7794/",
      381934,
      4ull << 20,
      {
          0x26, 0x8f, 0xa2, 0x47, 0x67, 0xb6, 0x4d, 0x0b, 0x32, 0x30, 0xf1,
          0x64, 0xf1, 0x1f, 0xe6, 0x00, 0xac, 0xbb, 0x54, 0xa4, 0xb4, 0x57,
          0xcd, 0x96, 0x76, 0x02, 0x67, 0x81, 0x65, 0x75, 0x34, 0x00,
      }},
     "FFFE07DF/00000002/532BBD19E5F023B68824854EEEB3F4C47A2A95F4FF",
     442368,
     0xFFFE07DF,
     XContentType::kMarketplaceContent,
     0x00000000},
    {{"https://download.digiex.net/Consoles/Xbox360/TitleUpdates/"
      "IndyGameTitleUpdate.zip",
      20497473,
      76ull << 20,
      {
          0xd6, 0x35, 0x52, 0xb6, 0xff, 0xe0, 0xb3, 0x6c, 0x2d, 0x18, 0x23,
          0x94, 0xe3, 0xc5, 0x16, 0x8b, 0x78, 0x7d, 0xf5, 0xb2, 0xd2, 0x13,
          0x9d, 0x40, 0xa1, 0xdc, 0x39, 0xc0, 0x36, 0xfd, 0x64, 0x4b,
      }},
     "584E07D2/000B0000/tu32000100_00000000",
     28303360,
     0x584E07D2,
     XContentType::kInstaller,
     0x32000100},
    {{"https://download.digiex.net/Consoles/Xbox360/TitleUpdates/"
      "XNACreatorsClub_TU2.zip",
      1754025,
      8ull << 20,
      {
          0xdc, 0x22, 0x4b, 0x64, 0x91, 0xfa, 0x57, 0x1c, 0xe6, 0x61, 0x8f,
          0x56, 0xbd, 0x1f, 0x46, 0x3d, 0xe0, 0x71, 0x00, 0xdb, 0x0f, 0xe3,
          0x88, 0x0c, 0x7f, 0x38, 0x77, 0x7b, 0x04, 0xed, 0x27, 0xbc,
      }},
     "TU_1C4S1UH_200000C000000.0000000G000G3",
     1814528,
     0x584E07D1,
     XContentType::kInstaller,
     0x20000003},
};

std::filesystem::path UpdateTemporaryName(std::string_view prefix) {
  std::random_device random;
  return xe::to_path(fmt::format("{}-{:08x}{:08x}{:08x}{:08x}", prefix,
                                 random(), random(), random(), random()));
}

struct TemporaryUpdate {
  std::shared_ptr<filesystem::HostStorageRoot> root;
  std::filesystem::path name;
  filesystem::RetainedFileInput input;

  ~TemporaryUpdate() {
    input.file.reset();
    if (const auto error = root->Remove(name, false)) {
      XELOGW("System update: could not remove the temporary download: {}",
             error.message());
    }
  }
};

bool VerifyDownloadedArchive(TemporaryUpdate& temporary,
                             const PinnedArchive& archive) {
  auto& file = *temporary.input.file;
  std::error_code error;
  const auto metadata = filesystem::QueryRetainedFileMetadata(file, error);
  if (!metadata || metadata->size != archive.bytes) {
    return false;
  }
  struct Sha256 {
    mbedtls_sha256_context context;
    Sha256() { mbedtls_sha256_init(&context); }
    ~Sha256() { mbedtls_sha256_free(&context); }
  } sha;
  if (mbedtls_sha256_starts(&sha.context, 0)) {
    return false;
  }
  std::vector<uint8_t> buffer(1u << 20);
  for (size_t offset = 0; offset != archive.bytes;) {
    const auto chunk = std::span(buffer).first(
        std::min(buffer.size(), archive.bytes - offset));
    const auto read = file.ReadResult(offset, chunk);
    if (read.error || read.bytes != chunk.size() ||
        mbedtls_sha256_update(&sha.context, chunk.data(), chunk.size())) {
      return false;
    }
    offset += chunk.size();
  }
  std::array<uint8_t, 32> digest{};
  if (mbedtls_sha256_finish(&sha.context, digest.data()) ||
      digest != archive.digest ||
      filesystem::CheckRetainedFileContents(file, *metadata)) {
    return false;
  }
  temporary.input.metadata = *metadata;
  return true;
}

class DownloadDialog final : public wxDialog {
 public:
  using wxDialog::wxDialog;

  void EndModal(int result) override {
    // The main-window lifecycle hook ends its owned modals via EndModal.
    // Keep the request's event handler alive until the backend has drained.
    if (result == wxID_CANCEL && request_cancel) {
      request_cancel();
      return;
    }
    wxDialog::EndModal(result);
  }

  std::function<void()> request_cancel;
};
#endif

#if !XE_PLATFORM_WIN32
// A complete owned read, not a path supplied as proof. The common root rejects
// symbolic links and inherits the destination filesystem's existing reserve.
struct FontRead {
  bool exists = false;
  std::filesystem::path leaf;
  std::vector<uint8_t> bytes;
};

bool ReadFont(const std::filesystem::path& folder, std::string_view name,
              FontRead& output) {
  std::error_code ec;
  if (!std::filesystem::exists(folder, ec)) {
    if (!ec) {
      output = {};
    }
    return !ec;
  }
  auto root = filesystem::HostStorageRoot::Open(folder, true, ec);
  if (!root) {
    return false;
  }
  FontRead value;
  // Match the single FATX spelling without accepting ambiguous host aliases.
  size_t entries = 0;
  for (std::filesystem::directory_iterator it(root->path(), ec), end;
       !ec && it != end; it.increment(ec)) {
    if (++entries > 4096) {
      return false;
    }
    if (utf8::equal_case(path_to_utf8(it->path().filename()), name)) {
      if (value.exists) {
        return false;
      }
      value.exists = true;
      value.leaf = it->path().filename();
    }
  }
  if (ec || (value.exists &&
             root->ReadFile(value.leaf, kernel::xam::kMaximumSystemFontBytes,
                            value.bytes))) {
    return false;
  }
  output = std::move(value);
  return true;
}

bool SameFont(const FontRead& a, const FontRead& b) {
  return a.exists == b.exists &&
         (!a.exists || (a.leaf == b.leaf && a.bytes == b.bytes));
}

// Content-addressed raw recovery copies are outside staging/previous. Failure
// (including uncertain partial creation/fsync) preserves that leaf and refuses
// publication. Never turn a backup directory into profile recovery authority.
bool BackUpFont(const std::filesystem::path& system, const FontRead& font) {
  const auto name = kernel::xam::SystemFontRecoveryBackupName(font.bytes);
  if (!font.exists || !name) {
    return false;
  }
  std::error_code ec;
  auto root = filesystem::HostStorageRoot::Open(system, false, ec);
  if (!root) {
    return false;
  }
  ec = root->Create("font-backups", true);
  if (ec && ec != std::errc::file_exists) {
    return false;
  }
  auto backups = root->Subroot("font-backups", false, ec);
  if (!backups || root->FlushDirectory()) {
    return false;
  }
  auto written = backups->WriteNewFile(*name, font.bytes, true);
  if (!written.error) {
    return written.bytes == font.bytes.size();
  }
  if (written.error != std::errc::file_exists) {
    return false;
  }
  std::vector<uint8_t> old;
  if (backups->ReadFile(*name, kernel::xam::kMaximumSystemFontBytes, old) ||
      old != font.bytes) {
    return false;
  }
  // Re-establish durability even for an identical file left by an earlier
  // interrupted repair; do not trust existence as a successful prior fsync.
  auto file =
      backups->OpenFile(*name, filesystem::FileAccess::kFileWriteData, ec);
  return file && !file->FlushResult() && !backups->FlushDirectory();
}

SystemFilesResult PrepareBaseFont(const std::filesystem::path& system,
                                  const std::filesystem::path& flash,
                                  const SystemFilesInstallOptions& options,
                                  FontRead& original) {
  using kernel::xam::SystemFontInfo;
  using kernel::xam::ValidateSystemFont;
  FontRead patch, staged;
  SystemFontInfo patch_info;
  if (!ReadFont(flash, "xenonjklatin.xttp1", patch) || !patch.exists ||
      !ValidateSystemFont(patch.bytes, patch_info) || patch_info.is_base ||
      !ReadFont(flash, kBaseFontName, staged) ||
      !ReadFont(system / "flash", kBaseFontName, original)) {
    return SystemFilesResult::kNotSystemUpdate;
  }
  const auto matches = [&](const std::vector<uint8_t>& bytes) {
    SystemFontInfo info;
    return ValidateSystemFont(bytes, info) && info.is_base &&
           info.signature == patch_info.base_signature;
  };
  std::vector<uint8_t> selected;
  if (original.exists) {
    SystemFontInfo info;
    if (ValidateSystemFont(original.bytes, info)) {
      // A valid installed base is never silently replaced by another version.
      if (!info.is_base || info.signature != patch_info.base_signature) {
        return SystemFilesResult::kBaseFontMismatch;
      }
      selected = original.bytes;
    } else if (!kernel::xam::IsGeneratedSystemFontSubstitute(original.bytes)) {
      return SystemFilesResult::kInvalidBaseFont;
    }
  }
  if (selected.empty() && !options.base_font.empty()) {
    FontRead supplied;
    if (!ReadFont(options.base_font.parent_path().empty()
                      ? std::filesystem::path(".")
                      : options.base_font.parent_path(),
                  path_to_utf8(options.base_font.filename()), supplied) ||
        !supplied.exists) {
      return SystemFilesResult::kInvalidBaseFont;
    }
    SystemFontInfo info;
    if (!ValidateSystemFont(supplied.bytes, info) || !info.is_base) {
      return SystemFilesResult::kInvalidBaseFont;
    }
    if (info.signature != patch_info.base_signature) {
      return SystemFilesResult::kBaseFontMismatch;
    }
    selected = std::move(supplied.bytes);
  }
  if (selected.empty() && staged.exists) {
    if (!matches(staged.bytes)) {
      return SystemFilesResult::kInvalidBaseFont;
    }
    selected = staged.bytes;
  }
  if (selected.empty() && !options.downloaded_base_font.empty()) {
    const auto downloaded = options.downloaded_base_font;
    SystemFontInfo info;
    if (!ValidateSystemFont(downloaded, info) || !info.is_base) {
      return SystemFilesResult::kInvalidBaseFont;
    }
    if (info.signature != patch_info.base_signature) {
      return SystemFilesResult::kBaseFontMismatch;
    }
    selected.assign(downloaded.begin(), downloaded.end());
  }
  if (selected.empty()) {
    return SystemFilesResult::kMissingBaseFont;
  }
  if (original.exists && !matches(original.bytes) &&
      !BackUpFont(system, original)) {
    return SystemFilesResult::kBackupFailed;
  }
  if (!staged.exists || staged.bytes != selected) {
    std::error_code ec;
    auto root = filesystem::HostStorageRoot::Open(flash, false, ec);
    if (!root || (staged.exists && root->Remove(staged.leaf, false))) {
      return SystemFilesResult::kWriteFailed;
    }
    const auto written = root->WriteNewFile(kBaseFontName, selected, true);
    if (written.error || written.bytes != selected.size()) {
      return SystemFilesResult::kWriteFailed;
    }
  }
  return SystemFilesResult::kSuccess;
}

#endif

// Whether |name| names a file in the folder it is written to.
bool IsPlainFileName(std::string_view name) {
  return !name.empty() && name != "." && name != ".." &&
         name.find_first_of("/\\:") == std::string_view::npos;
}

// Copies the flash files out of the update's own package under the names
// flash gives them, with patches in their first slot.
SystemFilesResult ExtractFlashFiles(const std::filesystem::path& package_path,
                                    const std::filesystem::path& flash_path) {
  auto device =
      vfs::XContentContainerDevice::CreateContentDevice("", package_path);
  if (!device || !device->Initialize()) {
    return SystemFilesResult::kReadFailed;
  }
#if !XE_PLATFORM_WIN32
  std::error_code error;
  auto flash = filesystem::HostStorageRoot::Open(flash_path, false, error);
  if (!flash) {
    return SystemFilesResult::kWriteFailed;
  }
#endif
  vfs::Device& package = *device;
  for (const auto& entry : package.ResolvePath("/")->children()) {
    std::string name = entry->name();
    // Only flash files go in, and not the drive firmware or the updater.
    if (!xe::utf8::starts_with_case(name, kFlashPrefix)) {
      continue;
    }
    name.erase(0, kFlashPrefix.size());
    if (xe::utf8::starts_with_case(name, "oddupd") ||
        xe::utf8::starts_with_case(name, "systemupdate")) {
      continue;
    }
    if (!IsPlainFileName(name)) {
      return SystemFilesResult::kNotSystemUpdate;
    }
    if (xe::utf8::ends_with_case(name, ".xexp") ||
        xe::utf8::ends_with_case(name, ".xttp")) {
      name += '1';
    }
    std::vector<uint8_t> data(entry->size());
    if (!data.empty()) {
      vfs::File* file = nullptr;
      if (XFAILED(entry->Open(vfs::FileAccess::kFileReadData, &file))) {
        return SystemFilesResult::kReadFailed;
      }
      size_t bytes_read = 0;
      const X_STATUS status = file->ReadSync(data, 0, &bytes_read);
      file->Destroy();
      if (XFAILED(status) || bytes_read != data.size()) {
        return SystemFilesResult::kReadFailed;
      }
    }
#if XE_PLATFORM_WIN32
    if (!filesystem::WriteAllBytes(flash_path / xe::to_path(name), data)) {
#else
    const auto written = flash->WriteNewFile(xe::to_path(name), data, false);
    if (written.error || written.bytes != data.size()) {
#endif
      return SystemFilesResult::kWriteFailed;
    }
  }
  return SystemFilesResult::kSuccess;
}

enum class SwapResult {
  kSwapped,
  kUndone,
  kUndoFailed,
};

// Puts the staged |folders| in place of the installed ones, which move into
// |previous_path|. It only renames, which lets a failure undo the moves and
// leave the previous install as it was.
SwapResult SwapInstalledFolders(const std::filesystem::path& system_path,
                                const std::filesystem::path& staging_path,
                                const std::filesystem::path& previous_path,
                                std::span<const std::string_view> folders) {
  std::error_code ec;
  std::filesystem::create_directories(previous_path, ec);
  if (ec) {
    return SwapResult::kUndone;
  }
  std::vector<std::string_view> moved_aside;
  std::vector<std::string_view> replaced;
  auto undo = [&]() {
    bool undone = true;
    std::error_code undo_ec;
    for (const auto folder : replaced) {
      std::filesystem::rename(system_path / folder, staging_path / folder,
                              undo_ec);
    }
    for (const auto folder : moved_aside) {
      std::filesystem::rename(previous_path / folder, system_path / folder,
                              undo_ec);
      if (undo_ec) {
        XELOGE("System files: failed to restore {}: {}", folder,
               undo_ec.message());
        undone = false;
      }
    }
    return undone ? SwapResult::kUndone : SwapResult::kUndoFailed;
  };
  for (const auto folder : folders) {
    const auto installed_path = system_path / folder;
    if (std::filesystem::exists(installed_path, ec)) {
      std::filesystem::rename(installed_path, previous_path / folder, ec);
      if (ec) {
        XELOGE("System files: failed to move {} aside: {}", folder,
               ec.message());
        return undo();
      }
      moved_aside.push_back(folder);
    }
    std::filesystem::rename(staging_path / folder, installed_path, ec);
    if (ec) {
      XELOGE("System files: failed to put {} in place: {}", folder,
             ec.message());
      return undo();
    }
    replaced.push_back(folder);
  }
  return SwapResult::kSwapped;
}

// Unzips the update folder from the supplied seekable ZIP stream.
SystemFilesResult UnzipUpdate(
    wxInputStream& input, const std::filesystem::path& update_path,
    const std::function<bool(size_t done, size_t total)>& progress) {
  wxLogNull no_wx_log;
  if (!input.IsOk() || input.SeekI(0) == wxInvalidOffset) {
    return SystemFilesResult::kReadFailed;
  }
  wxZipInputStream zip(input);
  const int total = zip.GetTotalEntries();
  if (total <= 0) {
    return SystemFilesResult::kNotSystemUpdate;
  }
#if !XE_PLATFORM_WIN32
  std::error_code error;
  auto output = filesystem::HostStorageRoot::Open(update_path, false, error);
  if (!output) {
    return SystemFilesResult::kWriteFailed;
  }
#endif
  size_t done = 0;
  for (std::unique_ptr<wxZipEntry> entry(zip.GetNextEntry()); entry;
       entry.reset(zip.GetNextEntry())) {
    if (!progress(done++, size_t(total))) {
      return SystemFilesResult::kCancelled;
    }
    const std::string name(entry->GetInternalName().utf8_str().data());
    if (entry->IsDir() || !xe::utf8::starts_with_case(name, kUpdateFolder)) {
      continue;
    }
    const std::string file_name = name.substr(kUpdateFolder.size());
    if (!IsPlainFileName(file_name)) {
      return SystemFilesResult::kNotSystemUpdate;
    }
    std::vector<uint8_t> data(size_t(entry->GetSize()));
    zip.Read(data.data(), data.size());
    // wx only checks the CRC once a read runs past the end of the entry.
    if (size_t(zip.LastRead()) != data.size() ||
        zng_crc32_z(0, data.data(), data.size()) != entry->GetCrc()) {
      return SystemFilesResult::kReadFailed;
    }
#if XE_PLATFORM_WIN32
    if (!filesystem::WriteAllBytes(update_path / xe::to_path(file_name), data)) {
#else
    const auto written =
        output->WriteNewFile(xe::to_path(file_name), data, false);
    if (written.error || written.bytes != data.size()) {
#endif
      return SystemFilesResult::kWriteFailed;
    }
  }
  // The entries end at the end of the central directory, or else at an error.
  if (zip.GetLastError() != wxSTREAM_EOF) {
    return SystemFilesResult::kReadFailed;
  }
  return SystemFilesResult::kSuccess;
}

}  // namespace

#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
namespace {
using DownloadResult = UpdateDownloadResult;

DownloadResult InstallerDownloadResult(SystemFilesResult result) {
  switch (result) {
    case SystemFilesResult::kSuccess:
      return DownloadResult::kSuccess;
    case SystemFilesResult::kCancelled:
      return DownloadResult::kCancelled;
    default:
      return DownloadResult::kInstallFailed;
  }
}

DownloadResult WithPinnedArchive(
    wxWindow *parent, const std::filesystem::path &workspace,
    const PinnedArchive &archive, const wxString &description,
    const std::function<DownloadResult(
        const TemporaryUpdate&, wxInputStream&)>& on_verified) {
  using Result = DownloadResult;
  // Use a private session for this explicit host setup operation.
  wxLogNull no_wx_log;
  auto session = wxWebSession::New();
  if (!session.IsOpened()) {
    return Result::kUnavailable;
  }
  std::error_code error;
  std::filesystem::create_directories(workspace, error);
  if (error) {
    return Result::kWriteFailed;
  }
  auto root = filesystem::HostStorageRoot::Open(workspace, false, error);
  if (!root) {
    return Result::kWriteFailed;
  }
  const auto space = root->Observe();
  if (!space.available || space.read_only) {
    return Result::kWriteFailed;
  }
  if (space.usable_bytes < archive.workspace) {
    return Result::kInsufficientSpace;
  }
  const auto name = UpdateTemporaryName("console-update");
  auto download_file = root->OpenFile(
      name, filesystem::FileAccess::kFileReadData |
                filesystem::FileAccess::kFileWriteData,
      error, true);
  if (!download_file) {
    return error == std::errc::no_space_on_device ? Result::kInsufficientSpace
                                                  : Result::kWriteFailed;
  }
  TemporaryUpdate temporary{
      std::move(root), name, {std::move(download_file), {}}};
  auto& file = *temporary.input.file;

  Result result = Result::kUnavailable;
  {
    DownloadDialog dialog(parent, wxID_ANY, _("Download Xbox 360 Update"));
    auto* box = new wxBoxSizer(wxVERTICAL);
    box->Add(new wxStaticText(&dialog, wxID_ANY, description), 0, wxALL, 12);
    auto* gauge = new wxGauge(&dialog, wxID_ANY, 100);
    box->Add(gauge, 0, wxEXPAND | wxLEFT | wxRIGHT, 12);
    box->Add(dialog.CreateStdDialogButtonSizer(wxCANCEL), 0, wxEXPAND | wxALL,
             12);
    dialog.SetSizerAndFit(box);

    auto request =
        session.CreateRequest(&dialog, wxString::FromUTF8(archive.url));
    if (!request.IsOk()) {
      return Result::kUnavailable;
    }
    request.SetStorage(wxWebRequest::Storage_None);
    constexpr int kDownloadTimeoutMs = 180000;
    request.SetTimeouts(15000, kDownloadTimeoutMs);
    wxTimer timeout(&dialog);

    size_t written_bytes = 0;
    bool stopping = false;
    const auto stop = [&](Result reason) {
      if (stopping) {
        return;
      }
      stopping = true;
      result = reason;
      if (request.GetState() == wxWebRequest::State_Active) {
        request.Cancel();
      }
    };
    dialog.request_cancel = [&] { stop(Result::kCancelled); };
    dialog.Bind(
        wxEVT_BUTTON, [&](wxCommandEvent&) { stop(Result::kCancelled); },
        wxID_CANCEL);
    dialog.Bind(wxEVT_CLOSE_WINDOW,
                [&](wxCloseEvent&) { stop(Result::kCancelled); });
    dialog.Bind(
        wxEVT_TIMER, [&](wxTimerEvent&) { stop(Result::kUnavailable); },
        timeout.GetId());
    dialog.Bind(wxEVT_WEBREQUEST_DATA, [&](wxWebRequestEvent& event) {
      if (stopping) {
        return;
      }
      const auto bytes =
          std::span(static_cast<const uint8_t*>(event.GetDataBuffer()),
                    event.GetDataSize());
      if (bytes.size() > archive.bytes - written_bytes) {
        stop(Result::kVerificationFailed);
        return;
      }
      const auto write = file.WriteAllResult(written_bytes, bytes);
      if (write.error || write.bytes != bytes.size()) {
        stop(write.error == std::errc::no_space_on_device
                 ? Result::kInsufficientSpace
                 : Result::kWriteFailed);
        return;
      }
      written_bytes += bytes.size();
      const int progress = int(written_bytes * 100ull / archive.bytes);
      if (progress != gauge->GetValue()) {
        gauge->SetValue(progress);
      }
    });
    dialog.Bind(wxEVT_WEBREQUEST_STATE, [&](wxWebRequestEvent& event) {
      if (event.GetState() == wxWebRequest::State_Active) {
        return;
      }
      timeout.Stop();
      if (!stopping && event.GetState() == wxWebRequest::State_Completed) {
        const auto& response = event.GetResponse();
        if (response.IsOk() && response.GetStatus() == 200 &&
            response.GetURL() == archive.url) {
          result = written_bytes == archive.bytes
                       ? Result::kSuccess
                       : Result::kVerificationFailed;
        }
      }
      dialog.EndModal(wxID_OK);
    });
    dialog.CallAfter([&] {
      if (stopping || !timeout.StartOnce(kDownloadTimeoutMs)) {
        dialog.EndModal(wxID_OK);
      } else {
        request.Start();
      }
    });
    if (dialog.ShowModal() == wxID_CANCEL) {
      result = Result::kCancelled;
    }
  }
  if (result != Result::kSuccess) {
    return result;
  }
  if (file.FlushResult()) {
    return Result::kWriteFailed;
  }
  if (!VerifyDownloadedArchive(temporary, archive)) {
    return Result::kVerificationFailed;
  }
  const auto fd = file.native_handle();
  if (fd < 0 || fd > std::numeric_limits<int>::max()) {
    return Result::kVerificationFailed;
  }
  wxFile archive_file(fcntl(int(fd), F_DUPFD_CLOEXEC, 0));
  if (!archive_file.IsOpened()) {
    return Result::kVerificationFailed;
  }
  wxFileInputStream input(archive_file);
  return on_verified(temporary, input);
}

// Stage exactly one fixed archive member. No path from ZIP metadata is used
// as a destination. The importer receives the original safe package basename.
DownloadResult WithPackedContent(
    const TemporaryUpdate& temporary, wxInputStream& input,
    const PinnedContentUpdate& update,
    const std::function<DownloadResult(
        const std::filesystem::path&, filesystem::RetainedFileInput,
        uint32_t, XContentType, uint32_t)>& install) {
  if (!input.IsOk() || input.SeekI(0) == wxInvalidOffset) {
    return DownloadResult::kVerificationFailed;
  }
  wxZipInputStream zip(input);
  std::unique_ptr<wxZipEntry> entry;
  do {
    entry.reset(zip.GetNextEntry());
  } while (entry && entry->IsDir());
  if (!entry || entry->GetInternalName() != update.member ||
      entry->GetSize() != static_cast<wxFileOffset>(update.bytes)) {
    return DownloadResult::kVerificationFailed;
  }
  const auto name = xe::to_path(update.member).filename();
  const auto directory = UpdateTemporaryName("content-update");
  if (const auto error = temporary.root->Create(directory, true)) {
    return error == std::errc::no_space_on_device
               ? DownloadResult::kInsufficientSpace
               : DownloadResult::kWriteFailed;
  }
  struct PackageCleanup {
    const filesystem::HostStorageRoot &root;
    const std::filesystem::path &directory;
    const std::filesystem::path &name;
    ~PackageCleanup() {
      root.Remove(directory / name, false);
      if (const auto error = root.Remove(directory, false)) {
        XELOGW("Content update: could not remove temporary staging: {}",
               error.message());
      }
    }
  } cleanup{*temporary.root, directory, name};
  std::error_code error;
  auto output = temporary.root->Subroot(directory, false, error);
  if (!output) {
    return DownloadResult::kWriteFailed;
  }
  auto file = output->OpenFile(
      name, filesystem::FileAccess::kFileReadData |
                filesystem::FileAccess::kFileWriteData,
      error, true);
  if (!file) {
    return error == std::errc::no_space_on_device
               ? DownloadResult::kInsufficientSpace
               : DownloadResult::kWriteFailed;
  }
  std::array<uint8_t, 64 * 1024> buffer;
  uint32_t crc = 0;
  for (size_t written = 0; written < update.bytes;) {
    const auto chunk = std::span(buffer).first(
        std::min(buffer.size(), update.bytes - written));
    zip.Read(chunk.data(), chunk.size());
    if (zip.LastRead() != chunk.size()) {
      return DownloadResult::kVerificationFailed;
    }
    crc = zng_crc32_z(crc, chunk.data(), chunk.size());
    const auto write = file->WriteAllResult(written, chunk);
    if (write.error || write.bytes != chunk.size()) {
      return write.error == std::errc::no_space_on_device
                 ? DownloadResult::kInsufficientSpace
                 : DownloadResult::kWriteFailed;
    }
    written += write.bytes;
  }
  if (crc != entry->GetCrc() ||
      filesystem::CheckRetainedFileContents(*temporary.input.file,
                                            temporary.input.metadata)) {
    return DownloadResult::kVerificationFailed;
  }
  if (file->FlushResult()) {
    return DownloadResult::kWriteFailed;
  }
  const auto metadata = filesystem::QueryRetainedFileMetadata(*file, error);
  if (!metadata || metadata->size != update.bytes) {
    return DownloadResult::kWriteFailed;
  }
  return install(output->path() / name, {std::move(file), *metadata},
                 update.title, update.type, update.version);
}
} // namespace
#endif

UpdateDownloadResult WithOfficialSystemUpdate(
    wxWindow *parent, const std::filesystem::path &system_path,
    const std::function<SystemFilesResult(
        wxInputStream&, const std::function<bool()>&)>& install) {
#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
  return WithPinnedArchive(parent, system_path, kOfficialSystemUpdate,
                           _("Downloading 2.0.17559.0 from Microsoft..."),
                           [&](const TemporaryUpdate& temporary,
                               wxInputStream& input) {
                             const auto result = install(input, [&] {
                               return !filesystem::CheckRetainedFileContents(
                                   *temporary.input.file,
                                   temporary.input.metadata);
                             });
                             return InstallerDownloadResult(result);
                           });
#else
  return UpdateDownloadResult::kUnavailable;
#endif
}

UpdateDownloadResult WithDownloadedSystemBaseFont(
    wxWindow* parent, const std::filesystem::path& system_path,
    const std::function<SystemFilesResult(std::span<const uint8_t>)>& install) {
#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
  return WithPinnedArchive(
      parent, system_path, kSystemBaseFont,
      _("Downloading the Xbox 360 base font..."),
      [&](const TemporaryUpdate& temporary, wxInputStream&) {
        std::vector<uint8_t> font(kSystemBaseFont.bytes);
        const auto& file = temporary.input.file;
        const auto read = file->ReadResult(0, font);
        if (read.error || read.bytes != font.size() ||
            filesystem::CheckRetainedFileContents(*file, temporary.input.metadata)) {
          return DownloadResult::kVerificationFailed;
        }
        return InstallerDownloadResult(install(font));
      });
#else
  return UpdateDownloadResult::kUnavailable;
#endif
}

UpdateDownloadResult WithContentUpdate(
    wxWindow *parent, const std::filesystem::path &workspace,
    ContentUpdate update,
    const std::function<UpdateDownloadResult(
        const std::filesystem::path&, filesystem::RetainedFileInput,
        uint32_t, XContentType, uint32_t)>& install) {
#if wxUSE_WEBREQUEST && !XE_PLATFORM_WIN32
  const size_t index = static_cast<size_t>(update);
  if (index >= std::size(kContentUpdates)) {
    return UpdateDownloadResult::kUnavailable;
  }
  const auto &known = kContentUpdates[index];
  return WithPinnedArchive(
      parent, workspace, known.archive, _("Downloading from Digiex..."),
      [&](const TemporaryUpdate& temporary, wxInputStream& input) {
        return WithPackedContent(temporary, input, known, install);
      });
#else
  return UpdateDownloadResult::kUnavailable;
#endif
}

std::filesystem::path
GetUnrestoredSystemFilesPath(const std::filesystem::path &system_path) {
  return system_path / "unrestored";
}

SystemFilesResult InstallSystemFiles(
    const std::filesystem::path& zip_path,
    const std::filesystem::path& system_path,
    const std::function<bool(size_t done, size_t total)>& progress,
    const SystemFilesInstallOptions& options) {
  wxLogNull no_wx_log;
  wxFFileInputStream input(wxString::FromUTF8(path_to_utf8(zip_path)));
  return InstallSystemFiles(input, system_path, progress, options);
}

SystemFilesResult InstallSystemFiles(
    wxInputStream& input, const std::filesystem::path& system_path,
    const std::function<bool(size_t done, size_t total)>& progress,
    const SystemFilesInstallOptions& options) {
  const std::array<std::string_view, 3> folders = {"flash", "sysext", "sysaux"};
  const auto staging_path = system_path / "staging";
  const auto unrestored_path = GetUnrestoredSystemFilesPath(system_path);
  const auto update_path = staging_path / "update";
  const auto previous_path = staging_path / "previous";
  const auto flash_path = staging_path / "flash";
  const auto sysext_path = staging_path / "sysext";

  std::error_code ec;
  // A previous install that couldn't be put back stays until it is dealt with.
  for (const auto& recovery : {unrestored_path, previous_path}) {
    if (std::filesystem::exists(recovery, ec)) {
      return SystemFilesResult::kRestoreFailed;
    }
    if (ec) {
      return SystemFilesResult::kReadFailed;
    }
  }
  // A failed rename to unrestored may leave previous in staging. The check
  // above keeps a later attempt from deleting those uncertain original bytes.
  std::filesystem::remove_all(staging_path, ec);
  if (ec) {
    return SystemFilesResult::kWriteFailed;
  }
  for (const auto folder : folders) {
    if (!std::filesystem::create_directories(staging_path / folder, ec)) {
      return SystemFilesResult::kWriteFailed;
    }
  }
  if (!std::filesystem::create_directories(update_path, ec)) {
    return SystemFilesResult::kWriteFailed;
  }
  auto fail = [&staging_path](SystemFilesResult result) {
    std::error_code remove_ec;
    std::filesystem::remove_all(staging_path, remove_ec);
    return result;
  };

  if (const auto result = UnzipUpdate(input, update_path, progress);
      result != SystemFilesResult::kSuccess) {
    return fail(result);
  }
  if (options.verify_archive && !options.verify_archive()) {
    return fail(SystemFilesResult::kReadFailed);
  }

  const auto manifest = xe::filesystem::ReadAllBytes(
      update_path / kernel::xam::kSystemManifestName);
  const auto system_version = kernel::xam::GetSystemManifestVersion(manifest);
  if (!system_version) {
    return fail(SystemFilesResult::kNotSystemUpdate);
  }

  std::vector<std::filesystem::path> files;
  for (std::filesystem::directory_iterator it(update_path, ec), end;
       !ec && it != end; it.increment(ec)) {
    files.push_back(it->path());
  }
  if (ec) {
    return fail(SystemFilesResult::kReadFailed);
  }
  bool has_flash = false;
  for (const auto& source : files) {
    const std::string name = xe::path_to_utf8(source.filename());
    std::filesystem::path target;
    const auto header =
        vfs::XContentContainerDevice::ReadContainerHeader(source);
    if (xe::utf8::equal_case(name, kernel::xam::kSystemManifestName)) {
      target = sysext_path / source.filename();
    } else if (header && header->content_header.is_magic_valid()) {
      const XContentType type = header->content_metadata.content_type;
      if (type == XContentType::kInstaller) {
        if (const auto result = ExtractFlashFiles(source, flash_path);
            result != SystemFilesResult::kSuccess) {
          return fail(result);
        }
        has_flash = true;
        continue;
      }
      // Shared content of the system, such as the avatar assets.
      const uint32_t title_id =
          header->content_metadata.execution_info.title_id;
      target = sysext_path / "Content" / "0000000000000000" /
               fmt::format("{:08X}", title_id) /
               fmt::format("{:08X}", uint32_t(type)) / source.filename();
    } else {
      const uint32_t version =
          kernel::xam::FindSystemManifestFile(manifest, name)
              .value_or(*system_version);
      target = sysext_path / kernel::xam::SystemExtFolderName(version) /
               source.filename();
    }
    std::filesystem::create_directories(target.parent_path(), ec);
    std::filesystem::rename(source, target, ec);
    if (ec) {
      return fail(SystemFilesResult::kWriteFailed);
    }
  }
  if (!has_flash) {
    return fail(SystemFilesResult::kNotSystemUpdate);
  }
#if !XE_PLATFORM_WIN32
  FontRead original_font;
  if (const auto result =
          PrepareBaseFont(system_path, flash_path, options, original_font);
      result != SystemFilesResult::kSuccess) {
    return fail(result);
  }
  FontRead current_font;
  if (!ReadFont(system_path / "flash", kBaseFontName, current_font) ||
      !SameFont(original_font, current_font)) {
    return fail(SystemFilesResult::kReadFailed);
  }
#endif
  if (!progress(1, 1)) {
    return fail(SystemFilesResult::kCancelled);
  }

  switch (
      SwapInstalledFolders(system_path, staging_path, previous_path, folders)) {
    case SwapResult::kSwapped:
      break;
    case SwapResult::kUndone:
      return fail(SystemFilesResult::kWriteFailed);
    case SwapResult::kUndoFailed:
      std::filesystem::rename(previous_path, unrestored_path, ec);
      XELOGE("System files: the previous install is left in {}",
             xe::strip_pii(
                 xe::path_to_utf8(ec ? previous_path : unrestored_path)));
      return SystemFilesResult::kRestoreFailed;
  }
#if !XE_PLATFORM_WIN32
  // Check the actual displaced file too. An external change between the last
  // read and rename must never be discarded as a successful repair. Retain
  // the whole previous installation outside temporary cleanup on uncertainty.
  FontRead displaced_font;
  if (!ReadFont(previous_path / "flash", kBaseFontName, displaced_font) ||
      !SameFont(original_font, displaced_font)) {
    std::filesystem::rename(previous_path, unrestored_path, ec);
    XELOGE("System files: previous installation changed; retained in {}",
           strip_pii(path_to_utf8(ec ? previous_path : unrestored_path)));
    return SystemFilesResult::kRestoreFailed;
  }
#endif
  // The verified previous install is in staging now.
  std::filesystem::remove_all(staging_path, ec);
  return SystemFilesResult::kSuccess;
}

}  // namespace ui
}  // namespace xe
