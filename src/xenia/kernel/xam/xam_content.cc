/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <string_view>
#include <optional>
#include <limits>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/native_system_ui_trace.h"
#include "xenia/base/string_util.h"
#include "xenia/base/utf8.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/native_avatar_service.h"
#include "xenia/kernel/native_content_resolve.h"
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_system_ui_service.h"
#include "xenia/kernel/xthread.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/kernel/smc.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xam/xam_content_device.h"
#include "xenia/kernel/xam/xam_module.h"
#include "xenia/kernel/xam/xam_private.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_module.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_threading.h"
#include "xenia/kernel/xenumerator.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/vfs/devices/stfs_xbox.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/xbox.h"

DEFINE_int32(
    license_mask, 0,
    "Set license mask for activated content.\n"
    " 0 = No licenses enabled.\n"
    " 1 = First license enabled. Generally the full version license in\n"
    "     Xbox Live Arcade titles.\n"
    " -1 or 0xFFFFFFFF = All possible licenses enabled. Generally a\n"
    "                    bad idea, could lead to undefined behavior.",
    "Content");

namespace xe {
namespace kernel {
namespace xam {

dword_result_t XamContentGetLicenseMask_entry(lpdword_t mask_ptr,
                                              lpvoid_t overlapped_ptr) {
  if (!mask_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  auto* const state = kernel_state();
  auto* const emulator = state->emulator();
  const uint64_t generation = emulator->title_execution_state().snapshot().generation;
  auto run = [state, emulator, generation, mask_ptr](uint32_t& extended_error,
                                                   uint32_t& length) {
    X_RESULT result = X_ERROR_FUNCTION_FAILED;
    // The admitted title supplies only its own verified unrestricted package
    // bits and destination config. A delayed request cannot use a replacement.
    if (const auto mask = emulator->TitleContentLicenseMask(state, generation)) {
      *mask_ptr = *mask;
      result = X_ERROR_SUCCESS;
    }
    extended_error = X_HRESULT_FROM_WIN32(result);
    length = 0;
    return result;
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  } else {
    kernel_state()->CompleteOverlappedDeferredEx(run, overlapped_ptr);
    return X_ERROR_IO_PENDING;
  }
}
DECLARE_XAM_EXPORT2(XamContentGetLicenseMask, kContent, kStub, kHighFrequency);

static void BindShortCatalogTitle(KernelState& state,
                                  XCONTENT_AGGREGATE_DATA& data) {
  const std::string_view name(data.file_name_raw,
      strnlen(data.file_name_raw, sizeof(data.file_name_raw)));
  if (IsCatalogVariantFileName(name)) {
    // The short ABI carries no Title ID. Resolve that implicit field from the
    // caller's executable while it is current, never from the XLIB name.
    if (const auto executable = state.GetExecutableModule()) {
      data.title_id = executable->title_id();
    }
  }
}

dword_result_t xeXamContentResolve(
    dword_t user_index, lpvoid_t content_data_ptr, dword_t content_data_size,
    lpstring_t path_ptr, dword_t path_size, dword_t create_directory,
    lpstring_t root_name_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  auto run = [user_index, content_data_ptr, content_data_size, path_ptr,
              path_size, create_directory, root_name_ptr](
                 uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    auto* state = kernel_state();
    auto finish = [&](X_RESULT result) {
      extended_error = X_HRESULT_FROM_WIN32(result);
      length = 0;
      return result;
    };
    if (!content_data_ptr || root_name_ptr ||
        (content_data_size != sizeof(XCONTENT_DATA) &&
         content_data_size != sizeof(XCONTENT_DATA_INTERNAL))) {
      return finish(X_ERROR_INVALID_PARAMETER);
    }
    const auto source_access = state->memory()->QueryRangeAccess(
        content_data_ptr.guest_address(), content_data_size);
    if (source_access != memory::PageAccess::kReadOnly &&
        source_access != memory::PageAccess::kReadWrite) {
      return finish(X_ERROR_INVALID_PARAMETER);
    }
    XCONTENT_AGGREGATE_DATA content_data{};
    if (content_data_size == sizeof(XCONTENT_DATA_INTERNAL)) {
      // Internal records put category before XUID. They are not an aggregate
      // record despite sharing the first XCONTENT_DATA fields.
      content_data = ProjectInternalContentIdentity(
          *content_data_ptr.as<XCONTENT_DATA_INTERNAL*>());
    } else {
      static_cast<XCONTENT_DATA&>(content_data) =
          *content_data_ptr.as<XCONTENT_DATA*>();
      content_data.title_id = kCurrentlyRunningTitleId;
      BindShortCatalogTitle(*state, content_data);
    }
    uint64_t xuid = 0;
    if (user_index < XUserMaxUserCount) {
      const auto profile =
          kernel_state()->xam_state()->profile_manager()->GetProfile(
              static_cast<uint8_t>(user_index));
      if (profile && content_data.content_type == XContentType::kSavedGame) {
        xuid = profile->xuid();
      }
    }

    std::string package_path;
    const auto resolved = state->content_manager()->ResolveGuestContentPath(
        xuid, content_data, create_directory != 0, package_path);
    if (resolved) {
      return finish(resolved);
    }
    if (!path_ptr || package_path.size() + 1 > path_size) {
      return finish(X_ERROR_INSUFFICIENT_BUFFER);
    }
    if (state->memory()->QueryRangeAccess(path_ptr.guest_address(),
                                          path_size) !=
        memory::PageAccess::kReadWrite) {
      return finish(X_ERROR_INVALID_PARAMETER);
    }
    // The caller creates the package file itself, so the directory must exist.
    if (create_directory) {
      const auto separator = package_path.find_last_of('\\');
      if (separator == std::string::npos ||
          !state->file_system()->CreatePath(package_path.substr(0, separator),
                                            vfs::kFileAttributeDirectory)) {
        return finish(X_ERROR_ACCESS_DENIED);
      }
    }
    string_util::copy_truncating(path_ptr, package_path, path_size);
    return finish(X_ERROR_SUCCESS);
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  } else {
    kernel_state()->CompleteOverlappedDeferredEx(run, overlapped_ptr);
    return X_ERROR_IO_PENDING;
  }
}

dword_result_t XamContentResolve_entry(
    dword_t user_index, lpvoid_t content_data_ptr, lpstring_t path_ptr,
    dword_t path_size, dword_t create_directory, lpstring_t root_name_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  return xeXamContentResolve(user_index, content_data_ptr,
                             sizeof(XCONTENT_DATA), path_ptr, path_size,
                             create_directory, root_name_ptr, overlapped_ptr);
}
DECLARE_XAM_EXPORT1(XamContentResolve, kContent, kSketchy);

dword_result_t XamContentResolveInternal_entry(
    lpvoid_t content_data_ptr, lpstring_t path_ptr, dword_t path_size,
    dword_t create_directory, lpstring_t root_name_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  return xeXamContentResolve(
      XUserIndexNone, content_data_ptr, sizeof(XCONTENT_DATA_INTERNAL),
      path_ptr, path_size, create_directory, root_name_ptr, overlapped_ptr);
}
DECLARE_XAM_EXPORT1(XamContentResolveInternal, kContent, kSketchy);

dword_result_t XamContentCopyInternal_entry(
    dword_t destination_xuid, dword_t destination_device, dword_t source,
    dword_t progress, dword_t context, dword_t options, dword_t overlap) {
  return NativeContentResolve::StartDashboardTransfer(
      kernel_state(), NativeContentTransferKind::kCopy,
      std::array<uint32_t, 7>{destination_xuid, destination_device, source, progress,
                              context, options, overlap});
}
DECLARE_XAM_EXPORT1(XamContentCopyInternal, kContent, kSketchy);

dword_result_t XamContentMoveInternal_entry(
    dword_t destination_xuid, dword_t destination_device, dword_t source,
    dword_t progress, dword_t context, dword_t options, dword_t overlap) {
  return NativeContentResolve::StartDashboardTransfer(
      kernel_state(), NativeContentTransferKind::kMove,
      std::array<uint32_t, 7>{destination_xuid, destination_device, source, progress,
                              context, options, overlap});
}
DECLARE_XAM_EXPORT1(XamContentMoveInternal, kContent, kSketchy);

// https://github.com/MrColdbird/gameservice/blob/master/ContentManager.cpp
dword_result_t XamContentCreateEnumeratorInternal_entry(
    qword_t xuid, dword_t device_id, dword_t content_type, dword_t title_id,
    dword_t content_flags, dword_t items_per_enumerate,
    lpdword_t buffer_size_ptr, lpdword_t handle_out) {
  auto device_info = device_id == 0
                         ? std::optional<StorageDeviceInfo>{}
                         : GetStorageDeviceInfo(kernel_state(), device_id);
  if ((device_id && !device_info) || !handle_out ||
      items_per_enumerate >
          std::numeric_limits<uint32_t>::max() / sizeof(XCONTENT_DATA)) {
    if (buffer_size_ptr) {
      *buffer_size_ptr = 0;
    }

    // TODO(benvanik): memset 0 the data?
    return X_E_INVALIDARG;
  }
  if (device_info && !device_info->available) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  if (buffer_size_ptr) {
    *buffer_size_ptr = sizeof(XCONTENT_DATA) * items_per_enumerate;
  }

  auto e = object_ref<ContentEnumerator>(
      new ContentEnumerator(kernel_state(), items_per_enumerate));

  auto result =
      e->Initialize(XUserIndexAny, 0xFE, 0x20005, 0x20007, 0, 0x98, nullptr);
  if (XFAILED(result)) {
    return result;
  }

  uint32_t title = title_id;
  if (!title) {
    title = kernel_state()->title_id();
  }

  std::vector<XCONTENT_AGGREGATE_DATA> enumerated_content =
      {};  // XCONTENT_DATA_INTERNAL

  auto content_manager = kernel_state()->content_manager();
  for (const auto& device : ListStorageDevices(kernel_state(), true)) {
    if ((device_id && device.device_id != device_id) ||
        device.device_type == DeviceType::ODD) {
      continue;
    }
    const auto type = static_cast<XContentType>(content_type.value());
    const size_t device_start = enumerated_content.size();
    if (xuid) {
      auto own =
          content_manager->ListContent(device.device_id, xuid, title, type);
      enumerated_content.insert(enumerated_content.end(), own.begin(),
                                own.end());
    }

    if (!xuid || !(content_flags & vfs::XContentFlag::kExcludeCommon)) {
      // A user gets common content under its file name with the shared bit
      // set, unless one of the user's own has that name. DLC is common
      // whatever its name so it keeps the name it's stored under.
      const size_t own_count = enumerated_content.size();
      for (auto& data :
           content_manager->ListContent(device.device_id, 0, title, type)) {
        if (xuid && type != XContentType::kMarketplaceContent) {
          if (std::any_of(enumerated_content.begin() + device_start,
                          enumerated_content.begin() + own_count,
                          [&](const XCONTENT_AGGREGATE_DATA& own) {
                            return own.file_name() == data.file_name();
                          })) {
            continue;
          }
          data.file_name_raw[0] =
              char(uint8_t(data.file_name_raw[0]) | kSharedContentFileNameBit);
        }
        enumerated_content.push_back(data);
      }
    }
  }

  const auto optical = GetStorageDeviceInfo(
      kernel_state(), static_cast<uint32_t>(DummyDeviceId::ODD));
  if ((!device_info || device_info->device_type == DeviceType::ODD) &&
      optical && optical->available) {
    auto disc_enumerated_data =
        kernel_state()->content_manager()->ListContentODD(
            static_cast<uint32_t>(DummyDeviceId::ODD), 0, title,
            XContentType(uint32_t(content_type)));

    enumerated_content.insert(enumerated_content.end(),
                              disc_enumerated_data.cbegin(),
                              disc_enumerated_data.cend());
  }

  for (const auto& content_data : enumerated_content) {
    e->AppendItem(content_data);
    XELOGI("{}: Adding: {} (Filename: {}) to enumerator result", __func__,
           xe::to_utf8(content_data.display_name()), content_data.file_name());
  }

  XELOGD("XamContentCreateEnumeratorInternal: added {} items to enumerator",
         e->item_count());

  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamContentCreateEnumeratorInternal, kContent, kImplemented);

dword_result_t XamContentCreateEnumerator_entry(
    dword_t user_index, dword_t device_id, dword_t content_type,
    dword_t content_flags, dword_t items_per_enumerate,
    lpdword_t buffer_size_ptr, lpdword_t handle_out) {
  uint64_t xuid = 0;
  if (user_index < XUserMaxUserCount) {
    const auto metadata = kernel_state()->xam_state()->profile_manager()->
        CaptureCurrentUserMetadata();
    if (!metadata || !metadata->slots()[user_index].xuid) {
      return X_ERROR_NO_SUCH_USER;
    }
    xuid = metadata->slots()[user_index].xuid;
  }

  return XamContentCreateEnumeratorInternal_entry(
      xuid, device_id, content_type, 0, content_flags, items_per_enumerate,
      buffer_size_ptr, handle_out);
}
DECLARE_XAM_EXPORT1(XamContentCreateEnumerator, kContent, kImplemented);

enum class kDispositionState : uint32_t { Unknown = 0, Create = 1, Open = 2 };

// xam refuses root names with these characters after an optional
// \??\ or \System??\ prefix in any case.
static bool ValidRootName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  for (std::string_view prefix : {"\\??\\", "\\System??\\"}) {
    if (xe::utf8::starts_with_case(name, prefix)) {
      name.remove_prefix(prefix.size());
      break;
    }
  }
  return name.find_first_of(":;<=>?@!\"#$%&'()*+,-./[\\]") ==
         std::string_view::npos;
}

// Retain original-call bytes rather than a translated guest C string across
// deferred work. The bound is the same as the common guest VFS path limit.
static std::optional<std::string> ReadOwnedContentString(
    uint32_t address,
    uint32_t max_bytes = vfs::VirtualFileSystem::kMaximumTranslatedPath) {
  if (!address) { return {}; }
  std::string value;
  for (uint32_t offset = 0; offset != max_bytes; ++offset) {
    if (uint64_t(address) + offset > UINT32_MAX) { return {}; }
    std::array<uint8_t, 1> byte{};
    if (XFAILED(util::ReadGuestIoBuffer(*kernel_state()->memory(),
                                      address + offset, byte))) { return {}; }
    if (!byte[0]) { return value; }
    value.push_back(char(byte[0]));
  }
  return {};
}

// The actual 17559 helper distinguishes SYSTEM and TITLE object directories.
// Do this on the original public caller, never from the later SYSTEM worker.
static std::string CaptureContentCallerPath(std::string_view path, bool root) {
  if (xe::utf8::starts_with_case(path, "\\System??\\") ||
      xe::utf8::starts_with_case(path, "\\??\\")) { return std::string(path); }
  if (!root && (path.empty() || path.front() == '\\' ||
                path.find(':') == std::string_view::npos)) {
    return std::string(path);
  }
  const auto* thread = XThread::GetCurrentThread();
  const bool system = thread && thread->thread_state() &&
      xboxkrnl::xeKeGetCurrentProcessType(thread->thread_state()->context()) ==
          X_PROCTYPE_SYSTEM;
  return std::string(system ? "\\System??\\" : "\\??\\") + std::string(path);
}

// xam takes an ASCII file name but lets its first byte have the top bit set.
static bool ValidFileName(const XCONTENT_DATA& content_data) {
  const auto& name = content_data.file_name_raw;
  if (!name[0]) {
    return false;
  }
  for (size_t i = (uint8_t(name[0]) & kSharedContentFileNameBit) ? 1 : 0;
       i < xe::countof(name) && name[i]; ++i) {
    if (uint8_t(name[i]) & 0x80) {
      return false;
    }
  }
  return true;
}

// Content requests look the user up as they run and use the user's XUID for the
// four user indices and XUID 0 for any other.
static X_RESULT ContentXuid(uint32_t user_index, uint64_t& xuid) {
  if (user_index >= XUserMaxUserCount) {
    return X_ERROR_SUCCESS;
  }
  const auto metadata = kernel_state()->xam_state()->profile_manager()->
      CaptureCurrentUserMetadata();
  if (!metadata || !metadata->slots()[user_index].xuid) {
    return X_ERROR_NO_SUCH_USER;
  }
  xuid = metadata->slots()[user_index].xuid;
  return X_ERROR_SUCCESS;
}

// A request with an overlapped completes it with ERROR_FUNCTION_FAILED and its
// error as an HRESULT, or with success.
static X_RESULT CompleteRequest(uint32_t overlap, X_RESULT result) {
  if (!overlap) {
    return result;
  }
  kernel_state()->CompleteOverlappedImmediateEx(
      overlap, result ? X_ERROR_FUNCTION_FAILED : X_ERROR_SUCCESS,
      X_HRESULT_FROM_WIN32(result), 0);
  return X_ERROR_IO_PENDING;
}

static X_RESULT CompleteRequest(pointer_t<XAM_OVERLAPPED> overlapped,
                                X_RESULT result) {
  return CompleteRequest(overlapped.guest_address(), result);
}

template <typename Source>
static std::optional<Source> ReadContentRecord(uint32_t address) {
  if (!address) {
    return std::nullopt;
  }
  Source source{};
  std::span<uint8_t> bytes(reinterpret_cast<uint8_t*>(&source), sizeof(source));
  if (XFAILED(util::ReadGuestIoBuffer(*kernel_state()->memory(), address, bytes))) {
    return std::nullopt;
  }
  return source;
}

dword_result_t xeXamContentCreate(dword_t user_index, lpstring_t root_name,
                                  lpvoid_t content_data_ptr,
                                  dword_t content_data_size, dword_t flags,
                                  lpdword_t disposition_ptr,
                                  lpdword_t license_mask_ptr,
                                  dword_t cache_size, qword_t content_size,
                                  pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  static std::atomic<uint64_t> diagnostic_requests{0};
  const uint64_t diagnostic_id = cvars::native_system_ui_trace
      ? diagnostic_requests.fetch_add(1, std::memory_order_relaxed) : UINT64_MAX;
  auto trace = [id = diagnostic_id, user = uint32_t(user_index), flags = uint32_t(flags),
                cache = uint32_t(cache_size), size = uint64_t(content_size),
                input = content_data_ptr.guest_address(), input_size = uint32_t(content_data_size),
                root_pointer = root_name.guest_address(), overlap = overlapped_ptr.guest_address(),
                disposition_output = disposition_ptr.guest_address(),
                license_output = license_mask_ptr.guest_address()](
      const char* stage, X_RESULT result, uint64_t xuid = 0,
      uint32_t disposition = UINT32_MAX, uint32_t extended = UINT32_MAX,
      uint32_t license = 0, const XCONTENT_AGGREGATE_DATA* data = nullptr,
      std::string_view root = {}) noexcept {
    if (id > 16) return;
    try {
      if (id == 16) {
        if (std::string_view(stage) == "entry")
          XELOGI("StorageDiagnostic create budget_exhausted limit=16 later_requests=unknown");
        return;
      }
      std::string_view filename;
      if (data) {
        const auto end = std::find(std::begin(data->file_name_raw), std::end(data->file_name_raw), '\0');
        filename = std::string_view(data->file_name_raw, size_t(end - data->file_name_raw));
      }
      XELOGI("StorageDiagnostic create id={} stage={} user={} flags={:08X} cache={} size={:016X} "
             "input={:08X} input_size={} root_pointer={:08X} root={:.64} overlap={:08X} "
             "disposition_output={:08X} license_output={:08X} device_known={} device={} type={} "
             "title={:08X} filename={:.64} xuid={:016X} disposition={} license={:08X} result={:08X} result_known={} extended={:08X}",
             id, stage, user, flags, cache, size, input, input_size, root_pointer, root,
             overlap, disposition_output, license_output, bool(data),
             data ? uint32_t(data->device_id) : UINT32_MAX,
             data ? uint32_t(data->content_type.get()) : UINT32_MAX,
             data ? uint32_t(data->title_id) : 0, filename, xuid, disposition, license, result, result != UINT32_MAX, extended);
    } catch (...) {}
  };
  trace("entry", UINT32_MAX);
  if (cache_size > 0xEF000) {
    trace("reject_cache_size", X_ERROR_INVALID_PARAMETER);
    return X_ERROR_INVALID_PARAMETER;
  }
  const auto owned_root = ReadOwnedContentString(root_name.guest_address());
  if (!owned_root || !ValidRootName(*owned_root)) {
    trace("reject_root", X_ERROR_INVALID_NAME);
    return X_ERROR_INVALID_NAME;
  }
  // xam clears them before looking anything up.
  if (disposition_ptr) {
    *disposition_ptr = 0;
  }
  if (license_mask_ptr) {
    *license_mask_ptr = 0;
  }

  XCONTENT_AGGREGATE_DATA content_data;
  if (content_data_size == sizeof(XCONTENT_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_DATA*>();
    BindShortCatalogTitle(*kernel_state(), content_data);
  } else if (content_data_size == sizeof(XCONTENT_AGGREGATE_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();
  } else {
    trace("reject_descriptor_size", X_ERROR_INVALID_PARAMETER);
    assert_always();
    return X_ERROR_INVALID_PARAMETER;
  }
  trace("owned_descriptor", UINT32_MAX, 0, UINT32_MAX, UINT32_MAX,
        0, &content_data, *owned_root);

  auto content_manager = kernel_state()->content_manager();

  auto run = [content_manager, user_index, root_name = CaptureContentCallerPath(*owned_root, true), flags,
              content_data, disposition_ptr, license_mask_ptr, overlapped_ptr, trace](
                 uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    uint64_t xuid = 0;
    X_RESULT result = ContentXuid(user_index, xuid);
    if (content_data.content_type == XContentType::kMarketplaceContent) {
      xuid = 0;
    }
    trace("owner_resolution", result, xuid, UINT32_MAX, UINT32_MAX,
          0, &content_data, root_name);
    if (!result) {
      result = content_manager->CheckPackageName(xuid, content_data);
    }
    // The root is mounted after the content is chosen and made. A create on a
    // root in use still makes the package and fails with ERROR_DUP_NAME, while
    // an open fails with ERROR_ALREADY_EXISTS.
    const bool root_in_use =
        kernel_state()->file_system()->IsSymbolicLinkRegistered(root_name + ':') ||
        content_manager->IsRootTaken(root_name);

    kDispositionState disposition = kDispositionState::Unknown;
    if (!result) {
      switch (flags & 0xF) {
        case vfs::XContentFlag::kCreateNew:
          // Fail if exists.
          if (content_manager->ContentExists(xuid, content_data)) {
            result = X_ERROR_ALREADY_EXISTS;
          } else {
            disposition = kDispositionState::Create;
          }
          break;
        case vfs::XContentFlag::kCreateAlways:
          // Overwrite existing unless the root is in use, failing if the
          // delete does.
          if (!root_in_use &&
              content_manager->ContentExists(xuid, content_data)) {
            result = content_manager->DeleteContent(xuid, content_data);
          }
          if (!result) {
            disposition = kDispositionState::Create;
          }
          break;
        case vfs::XContentFlag::kOpenExisting:
          // Open only if exists.
          if (!content_manager->ContentExists(xuid, content_data)) {
            result = X_ERROR_PATH_NOT_FOUND;
          } else {
            disposition = kDispositionState::Open;
          }
          break;
        case vfs::XContentFlag::kOpenAlways:
          // Create if needed.
          if (!content_manager->ContentExists(xuid, content_data)) {
            disposition = kDispositionState::Create;
          } else {
            disposition = kDispositionState::Open;
          }
          break;
        case vfs::XContentFlag::kTruncateExisting:
          // Fail if doesn't exist, if does exist empty and open it.
          if (!content_manager->ContentExists(xuid, content_data)) {
            result = X_ERROR_PATH_NOT_FOUND;
          } else if (root_in_use) {
            // It's opened before it's emptied.
            result = X_ERROR_ALREADY_EXISTS;
          } else {
            result = content_manager->TruncateContent(xuid, content_data);
            if (!result) {
              disposition = kDispositionState::Open;
            }
          }
          break;
        default:
          assert_unhandled_case(flags & 0xF);
          result = X_ERROR_INVALID_PARAMETER;
          break;
      }
    }
    trace(root_in_use ? "root_in_use" : "root_available", result, xuid,
          uint32_t(disposition), UINT32_MAX, 0, &content_data, root_name);
    if (root_in_use && disposition != kDispositionState::Unknown) {
      if (disposition == kDispositionState::Create) {
        if (!content_manager->ContentExists(xuid, content_data)) {
          result = content_manager->CreatePackage(xuid, content_data,
                                                  uint32_t(flags));
        }
        if (!result) { result = X_ERROR_DUP_NAME; }
      } else {
        result = X_ERROR_ALREADY_EXISTS;
      }
      disposition = kDispositionState::Unknown;
    }

    uint32_t content_license = 0;
    if (disposition == kDispositionState::Create) {
      result = content_manager->CreateContent(root_name, xuid, content_data,
                                              uint32_t(flags));
    } else if (disposition == kDispositionState::Open) {
      result = content_manager->OpenContent(root_name, xuid, content_data,
                                            content_license);
    }
    trace("open_create_result", result, xuid, uint32_t(disposition),
          UINT32_MAX, content_license, &content_data, root_name);
    // A request that failed reports no disposition.
    if (result) {
      disposition = kDispositionState::Unknown;
    }

    if (license_mask_ptr && !result) {
      *license_mask_ptr = content_license;
    }

    extended_error = X_HRESULT_FROM_WIN32(result);
    length = static_cast<uint32_t>(disposition);

    if (disposition_ptr) {
      *disposition_ptr = static_cast<uint32_t>(disposition);
    }

    if (result && overlapped_ptr) {
      result = X_ERROR_FUNCTION_FAILED;
    }
    trace("worker_return", result, xuid, uint32_t(disposition),
          extended_error, content_license, &content_data, root_name);
    return result;
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    const auto result = run(extended_error, length);
    trace("synchronous_return", result, 0, length, extended_error);
    return result;
  } else {
    kernel_state()->CompleteOverlappedDeferredEx(run, overlapped_ptr);
    trace("queued_pending", X_ERROR_IO_PENDING);
    return X_ERROR_IO_PENDING;
  }
}

dword_result_t XamContentCreateEx_entry(
    dword_t user_index, lpstring_t root_name, lpvoid_t content_data_ptr,
    dword_t flags, lpdword_t disposition_ptr, lpdword_t license_mask_ptr,
    dword_t cache_size, qword_t content_size,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // Raw public admission metadata precedes every guest descriptor read.
  static std::atomic<uint64_t> public_requests{0};
  const auto diagnostic_id = cvars::native_system_ui_trace
      ? public_requests.fetch_add(1, std::memory_order_relaxed) : UINT64_MAX;
  auto trace_public = [diagnostic_id, user_index, root_name, content_data_ptr,
                       flags, disposition_ptr, license_mask_ptr, cache_size,
                       content_size, overlapped_ptr](const char* stage, X_RESULT result) noexcept {
    if (diagnostic_id > 16) return;
    try {
      if (diagnostic_id == 16) {
        if (std::string_view(stage) == "entry")
          XELOGI("StorageDiagnostic create_public budget_exhausted limit=16 later_requests=unknown");
        return;
      }
      XELOGI("StorageDiagnostic create_public id={} stage={} user={} root={:08X} data={:08X} flags={:08X} "
             "disposition={:08X} license={:08X} cache={} size={:016X} overlap={:08X} result={:08X} result_known={}",
             diagnostic_id, stage, uint32_t(user_index), root_name.guest_address(),
             content_data_ptr.guest_address(), uint32_t(flags), disposition_ptr.guest_address(),
             license_mask_ptr.guest_address(), uint32_t(cache_size), uint64_t(content_size),
             overlapped_ptr.guest_address(), result, result != UINT32_MAX);
    } catch (...) {}
  };
  trace_public("entry", UINT32_MAX);
  if (!ValidFileName(*content_data_ptr.as<XCONTENT_DATA*>())) {
    trace_public("reject_filename", X_ERROR_INVALID_PARAMETER);
    return X_ERROR_INVALID_PARAMETER;
  }
  const auto result = xeXamContentCreate(user_index, root_name, content_data_ptr,
                            sizeof(XCONTENT_DATA), flags, disposition_ptr,
                            license_mask_ptr, cache_size, content_size,
                            overlapped_ptr);
  trace_public("return", result);
  return result;
}
DECLARE_XAM_EXPORT1(XamContentCreateEx, kContent, kImplemented);

dword_result_t XamContentCreate_entry(
    dword_t user_index, lpstring_t root_name, lpvoid_t content_data_ptr,
    dword_t flags, lpdword_t disposition_ptr, lpdword_t license_mask_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  return XamContentCreateEx_entry(user_index, root_name, content_data_ptr,
                                  flags, disposition_ptr, license_mask_ptr, 0,
                                  0, overlapped_ptr);
}
DECLARE_XAM_EXPORT1(XamContentCreate, kContent, kImplemented);

dword_result_t XamContentCreateInternal_entry(
    lpstring_t root_name, lpvoid_t content_data_ptr, dword_t flags,
    lpdword_t disposition_ptr, lpdword_t license_mask_ptr, dword_t cache_size,
    qword_t content_size, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if (!ValidFileName(*content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>())) {
    return X_ERROR_INVALID_PARAMETER;
  }
  return xeXamContentCreate(XUserIndexNone, root_name, content_data_ptr,
                            sizeof(XCONTENT_AGGREGATE_DATA), flags,
                            disposition_ptr, license_mask_ptr, cache_size,
                            content_size, overlapped_ptr);
}
DECLARE_XAM_EXPORT1(XamContentCreateInternal, kContent, kImplemented);

// Mounts the content package stored in a file, such as a Kinect speech
// database (GAME:\nuisp1033), under root_name. unknown is a value rather than
// an output. Only bits 12-19 of it are used and callers pass 0.
dword_result_t XamContentOpenFile_entry(
    dword_t user_index, lpstring_t root_name, lpstring_t path, dword_t flags,
    dword_t unknown, lpdword_t license_mask_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  const auto owned_root = ReadOwnedContentString(root_name.guest_address());
  const auto owned_path = ReadOwnedContentString(path.guest_address());
  if (!owned_root || !ValidRootName(*owned_root)) {
    return X_ERROR_INVALID_NAME;
  }
  if (!owned_path) { return X_ERROR_INVALID_PARAMETER; }
  if(const auto native=NativeAvatarService::TryOpenAssetPack(
         kernel_state(),user_index,CaptureContentCallerPath(*owned_root,true),
         CaptureContentCallerPath(*owned_path,false),flags,unknown,
         license_mask_ptr.guest_address(),overlapped_ptr.guest_address()))return *native;
  // Cleared before the request is queued.
  if (license_mask_ptr) {
    const std::array<uint8_t, 4> zero{};
    if (XFAILED(util::WriteGuestIoBuffer(*kernel_state()->memory(),
                                        license_mask_ptr.guest_address(), zero))) {
      return X_ERROR_INVALID_PARAMETER;
    }
  }
  return kernel_state()->content_manager()->OpenContentFile(
      CaptureContentCallerPath(*owned_root, true),
      CaptureContentCallerPath(*owned_path, false), nullptr,
      overlapped_ptr.guest_address());
}
DECLARE_XAM_EXPORT2(XamContentOpenFile, kContent, kImplemented, kSketchy);

dword_result_t XamPackageManagerFindPackageContainingIndexedXEX_entry(
    lpstring_t member, dword_t output, dword_t capacity, dword_t auxiliary) {
  const auto owned_member = ReadOwnedContentString(member.guest_address(), 0x104);
  if (!owned_member || !output || !capacity || !auxiliary)
    return X_E_INVALIDARG;
  return NativeSystemUiService::InvokeIndexedPackageLookup(
      kernel_state(), *owned_member, output, capacity, auxiliary);
}
DECLARE_XAM_EXPORT1(XamPackageManagerFindPackageContainingIndexedXEX, kContent, kImplemented);

dword_result_t XamPackageManagerGetExperienceMode_entry(lpdword_t mode_ptr) {
  auto* state = kernel_state();
  const uint32_t output = mode_ptr.guest_address();
  if (global_critical_region::is_held_by_current_thread()) {
    return X_HRESULT_FROM_WIN32(X_ERROR_NOT_READY);
  }
  if ((output & 3) ||
      !util::GuestIoRangeValid(*state->memory(), output, 4, true)) {
    return X_E_INVALIDARG;
  }
  const std::array<uint32_t, 1> arguments{output};
  const auto native = NativeSystemUiService::TryInvokePublicOnOriginalCaller(
      state, NativeSystemUiPublicCall::kGetPackageExperienceMode, arguments);
  if (native.disposition ==
      NativeSystemUiPublicCallResult::Disposition::kReturned) {
    return native.value;
  }
  return X_HRESULT_FROM_WIN32(native.handled() ? native.value
                                              : X_ERROR_NOT_READY);
}
DECLARE_XAM_EXPORT1(XamPackageManagerGetExperienceMode, kContent, kImplemented);


dword_result_t XamContentFlush_entry(lpstring_t root_name,
                                     pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  const auto owned_root = ReadOwnedContentString(root_name.guest_address());
  if (!owned_root || !ValidRootName(*owned_root)) {
    return X_ERROR_INVALID_NAME;
  }
  // Preserve the real caller's overlap/event/APC completion policy. The
  // host barrier owns its retained package, files and source outside GCRC.
  return CompleteRequest(overlapped_ptr,
      kernel_state()->content_manager()->FlushContent(CaptureContentCallerPath(*owned_root, true)));
}
DECLARE_XAM_EXPORT1(XamContentFlush, kContent, kImplemented);

std::optional<X_RESULT> TryCloseHostedContent(uint32_t root, uint32_t overlap) {
  const auto owned_root = ReadOwnedContentString(root);
  if (!owned_root || !ValidRootName(*owned_root)) {
    return X_ERROR_INVALID_NAME;
  }
  const auto path = CaptureContentCallerPath(*owned_root, true);
  if (const auto asset = NativeAvatarService::TryCloseAssetPack(
          kernel_state(), path, overlap)) {
    return asset;
  }
  const auto result = kernel_state()->content_manager()->TryCloseContent(path);
  if (!result) {
    return {};
  }
  return CompleteRequest(overlap, *result);
}

dword_result_t XamContentClose_entry(lpstring_t root_name,
                                     pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  const auto overlap = overlapped_ptr.guest_address();
  if (const auto result = TryCloseHostedContent(root_name.guest_address(),
                                                overlap)) {
    return *result;
  }
  return CompleteRequest(overlap, X_ERROR_FILE_NOT_FOUND);
}
DECLARE_XAM_EXPORT1(XamContentClose, kContent, kImplemented);

dword_result_t XamContentGetCreator_entry(
    dword_t user_index, lpvoid_t content_data_ptr, lpdword_t is_creator_ptr,
    lpqword_t creator_xuid_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if (!is_creator_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }
  // xam clears it before anything can fail.
  *is_creator_ptr = 0;

  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();
  BindShortCatalogTitle(*kernel_state(), content_data);

  auto run = [content_data, user_index, is_creator_ptr, creator_xuid_ptr,
              overlapped_ptr](uint32_t& extended_error,
                              uint32_t& length) -> X_RESULT {
    uint64_t xuid = 0;
    X_RESULT result = ContentXuid(user_index, xuid);
    if (!result) {
      uint64_t creator = 0;
      auto content_manager = kernel_state()->content_manager();
      result = content_manager->CheckPackageName(xuid, content_data);
      if (!result && !content_manager->ContentExists(xuid, content_data)) {
        result = X_ERROR_PATH_NOT_FOUND;
      }
      if (!result) {
        // User always creates saves and shared content is XUID 0's.
        if (content_data.content_type == XContentType::kSavedGame &&
            !(uint8_t(content_data.file_name_raw[0]) &
              kSharedContentFileNameBit)) {
          creator = xuid;
        }
        if (creator_xuid_ptr) {
          *creator_xuid_ptr = creator;
        }
      }
      // xam compares even when the content is missing.
      *is_creator_ptr = creator == xuid;
    }

    extended_error = X_HRESULT_FROM_WIN32(result);
    length = 0;

    if (result && overlapped_ptr) {
      result = X_ERROR_FUNCTION_FAILED;
    }

    return result;
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  } else {
    kernel_state()->CompleteOverlappedDeferredEx(run, overlapped_ptr);
    return X_ERROR_IO_PENDING;
  }
}
DECLARE_XAM_EXPORT1(XamContentGetCreator, kContent, kImplemented);

dword_result_t XamContentGetThumbnail_entry(
    dword_t user_index, lpvoid_t content_data_ptr, lpvoid_t buffer_ptr,
    lpdword_t buffer_size_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  assert_not_null(buffer_size_ptr);
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();
  BindShortCatalogTitle(*kernel_state(), content_data);

  uint64_t xuid = 0;
  X_RESULT result = ContentXuid(user_index, xuid);
  std::vector<uint8_t> buffer;
  if (!result) {
    result = kernel_state()->content_manager()->GetContentThumbnail(
        xuid, content_data, &buffer);
  }
  if (!result) {
    const uint32_t buffer_size = *buffer_size_ptr;
    if (!buffer_ptr) {
      // Only a query for the size gets it back.
      *buffer_size_ptr = uint32_t(buffer.size());
    } else if (buffer_size < buffer.size()) {
      result = X_ERROR_INSUFFICIENT_BUFFER;
    } else {
      std::memcpy((uint8_t*)buffer_ptr, buffer.data(), buffer.size());
    }
  }
  return CompleteRequest(overlapped_ptr, result);
}
DECLARE_XAM_EXPORT1(XamContentGetThumbnail, kContent, kImplemented);

dword_result_t XamContentSetThumbnail_entry(
    dword_t user_index, lpvoid_t content_data_ptr, lpvoid_t buffer_ptr,
    dword_t buffer_size, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  uint64_t xuid = 0;
  X_RESULT result = ContentXuid(user_index, xuid);
  if (!result) {
    // Buffer is PNG data.
    auto buffer = std::vector<uint8_t>((uint8_t*)buffer_ptr,
                                       (uint8_t*)buffer_ptr + buffer_size);
    result = kernel_state()->content_manager()->SetContentThumbnail(
        xuid, content_data, std::move(buffer));
  }
  return CompleteRequest(overlapped_ptr, result);
}
DECLARE_XAM_EXPORT1(XamContentSetThumbnail, kContent, kImplemented);

static X_RESULT DeleteContentRecord(
    uint32_t user_index, const std::optional<XCONTENT_AGGREGATE_DATA>& data,
    uint32_t overlap) {
  auto& state = *kernel_state();
  if (overlap && !util::GuestIoRangeValid(*state.memory(), overlap,
                                          sizeof(XAM_OVERLAPPED), true)) {
    return X_ERROR_INVALID_PARAMETER;
  }
  if (!data) {
    return CompleteRequest(overlap, X_ERROR_INVALID_PARAMETER);
  }

  uint64_t xuid = 0;
  X_RESULT result = ContentXuid(user_index, xuid);
  if (!result) {
    std::optional<XCONTENT_DATA_INTERNAL> removed;
    result = state.content_manager()->DeleteContent(xuid, *data, &removed);
    if (removed) {
      state.xam_state()->NotifyContentRemoved(*removed);
    }
  }
  return CompleteRequest(overlap, result);
}

dword_result_t XamContentDelete_entry(
    dword_t user_index, lpvoid_t content_data_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  const auto data = ReadContentRecord<XCONTENT_DATA>(
      content_data_ptr.guest_address());
  return DeleteContentRecord(user_index,
      data ? std::make_optional(XCONTENT_AGGREGATE_DATA(*data)) : std::nullopt,
      overlapped_ptr.guest_address());
}
DECLARE_XAM_EXPORT1(XamContentDelete, kContent, kImplemented);

dword_result_t XamContentDeleteInternal_entry(
    lpvoid_t content_data_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // Both legacy aggregate rows and the 0x200-byte native row share the
  // identity fields consumed by the deletion resolver.
  return DeleteContentRecord(XUserIndexNone,
      ReadContentRecord<XCONTENT_AGGREGATE_DATA>(content_data_ptr.guest_address()),
      overlapped_ptr.guest_address());
}
DECLARE_XAM_EXPORT1(XamContentDeleteInternal, kContent, kImplemented);

typedef struct {
  xe::be<uint32_t> stringTitlePtr;
  xe::be<uint32_t> stringTextPtr;
  xe::be<uint32_t> stringBtnMsgPtr;
} X_SWAPDISC_ERROR_MESSAGE;
static_assert_size(X_SWAPDISC_ERROR_MESSAGE, 12);

dword_result_t XamSwapDisc_entry(
    dword_t disc_number, pointer_t<X_KEVENT> completion_handle,
    pointer_t<X_SWAPDISC_ERROR_MESSAGE> error_message) {
  xex2_opt_execution_info* info = nullptr;
  kernel_state()->GetExecutableModule()->GetOptHeader(XEX_HEADER_EXECUTION_INFO,
                                                      &info);

  // Validate the requested disc number
  if (disc_number < 1 || disc_number > info->disc_count) {
    XELOGE("XamSwapDisc: Invalid disc number {} (valid range: 1-{})",
           uint32_t(disc_number), uint8_t(info->disc_count));
    return X_ERROR_INVALID_PARAMETER;
  }

  auto completion_event = [completion_handle]() -> void {
    auto kevent = xboxkrnl::xeKeSetEvent(completion_handle, 1, 0);

    // Release the completion handle
    auto object = XObject::GetNativeObject<XEvent>(
        kernel_state(), completion_handle, completion_handle->header.type);
    if (object) {
      object->Retain();
    }
  };

  if (kernel_state()->emulator()->current_disc_number() == disc_number) {
    completion_event();
    return X_ERROR_SUCCESS;
  }

  auto filesystem = kernel_state()->file_system();
  // Mount to Cdrom0 so the game: symlink points to the new disc
  auto mount_path = "\\Device\\Cdrom0";

  kernel_state()->emulator()->EjectDisc();

  std::u16string text_message = xe::load_and_swap<std::u16string>(
      kernel_state()->memory()->TranslateVirtual(error_message->stringTextPtr));

  std::string error_dialog_message;

  // Loop until user provides the correct disc
  while (true) {
    const std::filesystem::path new_disc_path =
        kernel_state()->emulator()->GetNewDiscPath(
            xe::to_utf8(text_message) + "\n\n" + error_dialog_message);
    XELOGI("XamSwapDisc: GetNewDiscPath returned path {}.",
           xe::strip_pii(xe::path_to_utf8(new_disc_path)));

    // Clear the error message for next iteration
    error_dialog_message.clear();

    // Check if user cancelled the disc selection - don't proceed with wrong
    // disc
    if (new_disc_path.empty()) {
      XELOGI("XamSwapDisc: User cancelled disc selection, prompting again...");
      error_dialog_message =
          "ERROR: Disc swap cancelled.\n\n"
          "The game requires the correct disc to continue.\n"
          "Please select the requested disc.";
      continue;  // Ask again
    }

    // Mount the new disc
    auto mount_result =
        kernel_state()->emulator()->MountPath(new_disc_path, mount_path);
    if (mount_result != X_ERROR_SUCCESS) {
      XELOGE("XamSwapDisc: Failed to mount disc at path: {}",
             xe::strip_pii(xe::path_to_utf8(new_disc_path)));
      error_dialog_message =
          "ERROR: Failed to mount the selected disc image.\n"
          "Please select a valid disc image file.";
      continue;  // Ask again
    }

    // Validate the mounted disc
    auto* device = filesystem->GetDevice(mount_path);
    if (!device) {
      XELOGE("XamSwapDisc: Failed to get mounted device");
      filesystem->UnregisterDevice(mount_path);
      error_dialog_message =
          "ERROR: Failed to access the mounted disc.\n"
          "Please try again with a different file.";
      continue;  // Ask again
    }

    // Try to cast to XContentContainerDevice to access disc metadata
    auto* container_device =
        dynamic_cast<vfs::XContentContainerDevice*>(device);
    if (container_device) {
      const auto* header = container_device->GetContainerHeader();
      if (header) {
        const auto& exec_info = header->content_metadata.execution_info;

        // Validate disc number matches what was requested
        if (exec_info.disc_number != disc_number) {
          XELOGE(
              "XamSwapDisc: Disc number mismatch! Requested disc {}, but "
              "mounted disc is disc {}.",
              uint32_t(disc_number), uint8_t(exec_info.disc_number));
          filesystem->UnregisterDevice(mount_path);
          error_dialog_message = fmt::format(
              "ERROR: Wrong Disc!\n\n"
              "Requested: Disc {}\n"
              "Inserted: Disc {}\n\n"
              "Please insert the correct disc.",
              uint32_t(disc_number), uint8_t(exec_info.disc_number));
          continue;  // Ask again
        }

        // Validate title ID matches
        if (exec_info.title_id != info->title_id) {
          XELOGE(
              "XamSwapDisc: Title ID mismatch! Expected {:08X}, but mounted "
              "disc has {:08X}.",
              uint32_t(info->title_id), uint32_t(exec_info.title_id));
          filesystem->UnregisterDevice(mount_path);
          error_dialog_message = fmt::format(
              "ERROR: Wrong Game!\n\n"
              "This disc does not belong to the current game.\n\n"
              "Expected Title ID: {:08X}\n"
              "Inserted Title ID: {:08X}\n\n"
              "Please insert the correct disc.",
              uint32_t(info->title_id), uint32_t(exec_info.title_id));
          continue;  // Ask again
        }

        // Validate disc count matches
        if (exec_info.disc_count != info->disc_count) {
          XELOGW(
              "XamSwapDisc: Disc count mismatch! Expected {} discs, but "
              "mounted disc indicates {} discs",
              uint8_t(info->disc_count), uint8_t(exec_info.disc_count));
        }

        XELOGI(
            "XamSwapDisc: Successfully validated and mounted disc {} of {} "
            "(Title ID: {:08X}, Media ID: {:08X})",
            uint8_t(exec_info.disc_number), uint8_t(exec_info.disc_count),
            uint32_t(exec_info.title_id), uint32_t(exec_info.media_id));

        kernel_state()->emulator()->set_current_disc_number(
            exec_info.disc_number);

        kernel_state()->emulator()->RecordDisc(info->title_id, new_disc_path);

        // Update the host_path in loader_data so title restarts use the new
        // disc
        auto xam = kernel_state()->GetKernelModule<XamModule>("xam.xex");
        if (xam) {
          xam->loader_data().host_path = xe::path_to_utf8(new_disc_path);
        }

        // Notify UI of disc swap for title bar update
        auto on_disc_swap = kernel_state()->emulator()->on_disc_swap();
        if (on_disc_swap) {
          on_disc_swap(exec_info.disc_number);
        }

        // Success - break out of the loop
        break;
      }
    } else {
      XELOGW(
          "XamSwapDisc: Mounted device is not an XContentContainerDevice, "
          "skipping validation");

      // Update the host_path in loader_data so title restarts use the new disc
      auto xam = kernel_state()->GetKernelModule<XamModule>("xam.xex");
      if (xam) {
        xam->loader_data().host_path = xe::path_to_utf8(new_disc_path);
      }

      kernel_state()->emulator()->set_current_disc_number(
          static_cast<uint8_t>(disc_number));

      // For non-container devices, accept them (backward compatibility)
      break;
    }
  }

  completion_event();
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamSwapDisc, kContent, kSketchy);

dword_result_t XamLoaderGetDvdTrayState_entry() {
  return static_cast<uint8_t>(kernel_state()->smc()->GetTrayState());
}
DECLARE_XAM_EXPORT1(XamLoaderGetDvdTrayState, kNone, kImplemented);

void XamLoaderGetMediaInfoEx_entry(lpdword_t media_type, lpdword_t title_id,
                                   lpdword_t unk3) {
  uint32_t disc_type = X_DVD_DISC_STATE::XBOX_360_GAME_DISC;
  uint32_t disc_title_id = 0;
  // A game is in its own drive.
  if (kernel_state()->emulator()->UsesEmulatedDrive()) {
    const auto disc = kernel_state()->emulator()->inserted_disc();
    disc_type = !disc                 ? X_DVD_DISC_STATE::NO_DISC
                : disc->xbox_original ? X_DVD_DISC_STATE::XBOX_GAME_DISC
                                      : X_DVD_DISC_STATE::XBOX_360_GAME_DISC;
    disc_title_id = disc ? disc->title_id : 0;
  }
  if (media_type) {
    *media_type = disc_type;
  }
  if (title_id) {
    *title_id = disc_title_id;
  }
  if (unk3) {
    *unk3 = 0;
  }
}
DECLARE_XAM_EXPORT1(XamLoaderGetMediaInfoEx, kNone, kStub);

void XamLoaderGetMediaInfo_entry(lpdword_t media_type, lpdword_t title_id) {
  XamLoaderGetMediaInfoEx_entry(media_type, title_id, 0);
}
DECLARE_XAM_EXPORT1(XamLoaderGetMediaInfo, kNone, kStub);

constexpr std::string_view kLaunchRootName = "XSYSLAUNCH";

// Launches |xex_name| in the package open at the launch root.
static void LaunchOpenedImage(const std::string& xex_name, bool on_disc,
                              uint32_t flags) {
  LaunchTitle(fmt::format("{}:\\{}", CaptureContentCallerPath(kLaunchRootName, true), xex_name), {},
              flags | (on_disc ? 0x80 : 0));
}

dword_result_t XamContentLaunchImageFromFileInternal_entry(
    lpstring_t image_location, lpstring_t xex_name, dword_t unknown) {
  const auto owned_location = ReadOwnedContentString(image_location.guest_address());
  if (!owned_location) { return X_ERROR_INVALID_PARAMETER; }
  const auto captured_path = CaptureContentCallerPath(*owned_location, false);
  bool on_disc = false;
  {
    auto lock = global_critical_region::AcquireDirect();
    const auto* entry = kernel_state()->file_system()->ResolvePath(captured_path);
    const auto* title = kernel_state()->file_system()->ResolvePath(kernel_state()->title_mount_path_);
    if (!entry) { return X_ERROR_FILE_NOT_FOUND; }
    on_disc = title && title->device() == entry->device();
  }

  const X_RESULT result = kernel_state()->content_manager()->OpenContentFile(
      CaptureContentCallerPath(kLaunchRootName, true),
      captured_path);
  if (result) {
    return result;
  }

  LaunchOpenedImage(xex_name ? xex_name.value() : std::string(), on_disc, 0);
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamContentLaunchImageFromFileInternal, kContent, kSketchy);

static X_RESULT LaunchContentImage(uint32_t user_index,
                                   const XCONTENT_AGGREGATE_DATA& content_data,
                                   const std::string& xex_name,
                                   uint32_t flags) {
  auto* const state = kernel_state();
  auto* const content_manager = state->content_manager();
  std::filesystem::path library_path;
  std::string library_module;
  {
    std::optional<TitleCatalogVariant> variant;
    if (const auto result = content_manager->ResolveLibraryContent(content_data, variant)) {
      return result;
    }
    if (variant) {
      if (state->title_id() != kDashboardID || user_index != XUserIndexNone) {
        return X_ERROR_ACCESS_DENIED;
      }
      const auto hdd = GetStorageDeviceInfo(state, uint32_t(DummyDeviceId::HDD));
      if (!hdd || !hdd->available) {
        return X_ERROR_DEVICE_NOT_CONNECTED;
      }
      const auto named = CatalogLaunchModule(xex_name);
      if (!named) {
        return X_ERROR_INVALID_PARAMETER;
      }
      library_module = *named;
      if (!library_module.empty()) {
        const auto signature = state->emulator()->GetFileSignature(variant->path);
        const auto relative =
            std::string_view(library_module).substr(kCatalogLaunchModuleRoot.size());
        using Signature = Emulator::FileSignatureType;
        if (signature == Signature::LIVE || signature == Signature::CON ||
            signature == Signature::PIRS || signature == Signature::XISO ||
            signature == Signature::ZAR) {
          // The Xbox Original loader enters through default.xbe for packaged
          // titles. A different named file would silently launch that default.
          if (variant->content_type == XContentType::kXboxTitle &&
              !xe::utf8::equal_case(relative, "default.xbe")) {
            return X_ERROR_NOT_SUPPORTED;
          }
          auto media = state->emulator()->CreateVfsDevice(
              variant->path, kDefaultGameSymbolicLink);
          if (!media || !media->Initialize()) {
            return X_ERROR_FILE_NOT_FOUND;
          }
          const auto* module = media->ResolvePath(relative);
          if (!module || (module->attributes() & vfs::kFileAttributeDirectory)) {
            return X_ERROR_FILE_NOT_FOUND;
          }
        } else {
          // A loose executable is the selected variant, not its host directory.
          if (!xe::utf8::equal_case(relative, xe::path_to_utf8(variant->path.filename()))) {
            return X_ERROR_FILE_NOT_FOUND;
          }
          library_module.clear();
        }
        if (!CatalogVariantMatchesPhysicalFile(*variant, variant->path)) {
          return X_ERROR_FILE_NOT_FOUND;
        }
      }
      library_path = std::move(variant->path);
    }
  }
  if (!library_path.empty()) {
    LaunchHostTitle(library_path, std::move(library_module), flags);
  }
  uint64_t xuid = 0;
  X_RESULT result = ContentXuid(user_index, xuid);
  if (!result) {
    result = content_manager->CheckPackageName(xuid, content_data);
  }
  if (!result && !content_manager->ContentExists(xuid, content_data)) {
    result = X_ERROR_PATH_NOT_FOUND;
  }
  uint32_t content_license = 0;
  if (!result) {
    result = content_manager->OpenContent(CaptureContentCallerPath(kLaunchRootName, true), xuid, content_data,
                                          content_license);
  }
  if (result) {
    return result;
  }

  LaunchOpenedImage(
      xex_name,
      content_data.device_id == static_cast<uint32_t>(DummyDeviceId::ODD),
      flags);
  return X_ERROR_SUCCESS;
}

static bool Is17559DashboardContentCall(uint32_t call, uint32_t instruction) {
  auto* thread = XThread::GetCurrentFiberThread();
  if (!thread && XThread::IsInThread()) {
    thread = XThread::GetCurrentThread();
  }
  auto* const state = kernel_state();
  if (!thread || thread->kernel_state() != state || !thread->thread_state()) {
    return false;
  }
  const auto* context = thread->thread_state()->context();
  const uint32_t return_address = call + 4;
  if (!context || context->kernel_state != state ||
      (context->lr != return_address &&
       context->lr != uint64_t(int64_t(int32_t(return_address)))) ||
      thread->native_frame_thread_identity().process_type != X_PROCTYPE_TITLE) {
    return false;
  }
  const auto executable = state->GetExecutableModule();
  if (!executable || executable->module_format() != UserModule::kModuleFormatXex ||
      state->GetUserModuleForAddress(call).get() != executable.get()) {
    return false;
  }
  const auto* info = executable->xex_module()->opt_execution_info();
  if (!info || info->title_id != kDashboardID || info->version().major != 2 ||
      info->version().minor != 0 || info->version().build != 17559) {
    return false;
  }
  be<uint32_t> branch{};
  return XSUCCEEDED(util::ReadGuestIoBuffer(*state->memory(), call,
      {reinterpret_cast<uint8_t*>(&branch), sizeof(branch)})) && branch == instruction;
}

static std::optional<XCONTENT_AGGREGATE_DATA> ReadDashboardInternalContentRecord(
    uint32_t address) {
  XCONTENT_DATA_INTERNAL row{};
  // The original 17559 wrapper carries 0x200 bytes. Identity ends after the
  // Title ID at 0x140. The host never grants authority from the trailing fields.
  constexpr size_t kIdentitySize = 0x144;
  if (!address || XFAILED(util::ReadGuestIoBuffer(*kernel_state()->memory(),
      address, {reinterpret_cast<uint8_t*>(&row), kIdentitySize}))) {
    return std::nullopt;
  }
  return ProjectInternalContentIdentity(row);
}

static X_RESULT LaunchContentImageInternal(uint32_t record, uint32_t module,
                                           uint32_t flags,
                                           bool dashboard_internal_record = false) {
  const auto data = dashboard_internal_record
      ? ReadDashboardInternalContentRecord(record)
      : ReadContentRecord<XCONTENT_AGGREGATE_DATA>(record);
  if (!data) {
    return X_ERROR_INVALID_PARAMETER;
  }
  const auto name = module ? ReadOwnedContentString(module, kTitleLaunchPathBytes)
                           : std::make_optional(std::string{});
  if (!name) {
    return X_ERROR_INVALID_PARAMETER;
  }
  return LaunchContentImage(XUserIndexNone, *data, *name, flags);
}

dword_result_t XamContentLaunchImage_entry(dword_t user_index,
                                           lpvoid_t content_data_ptr,
                                           lpstring_t xex_name) {
  const auto data = ReadContentRecord<XCONTENT_DATA>(
      content_data_ptr.guest_address());
  if (!data || IsCatalogVariantFileName(data->file_name())) {
    return X_ERROR_INVALID_PARAMETER;
  }
  const auto name = xex_name ? ReadOwnedContentString(xex_name.guest_address(),
                                                     kTitleLaunchPathBytes)
                             : std::make_optional(std::string{});
  if (!name) {
    return X_ERROR_INVALID_PARAMETER;
  }
  return LaunchContentImage(user_index, *data, *name, 0);
}
DECLARE_XAM_EXPORT1(XamContentLaunchImage, kContent, kSketchy);

dword_result_t XamContentLaunchImageInternal_entry(lpvoid_t content_data_ptr,
                                                   lpstring_t xex_name) {
  return LaunchContentImageInternal(content_data_ptr.guest_address(),
                                    xex_name.guest_address(), 0);
}
DECLARE_XAM_EXPORT1(XamContentLaunchImageInternal, kContent, kSketchy);

// Fills the XContentMetadata of the package's header.
dword_result_t XamContentGetMetaDataInternal_entry(
    lpvoid_t content_data_ptr, lpvoid_t metadata_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if (!content_data_ptr || !metadata_ptr) {
    return CompleteRequest(overlapped_ptr, X_ERROR_INVALID_PARAMETER);
  }
  const bool dashboard_internal_record =
      Is17559DashboardContentCall(0x922F5ACC, 0x486459B1);
  std::optional<XCONTENT_AGGREGATE_DATA> native_data;
  if (dashboard_internal_record) {
    native_data = ReadDashboardInternalContentRecord(content_data_ptr.guest_address());
    if (!native_data) {
      return CompleteRequest(overlapped_ptr, X_ERROR_INVALID_PARAMETER);
    }
  }
  std::vector<uint8_t> metadata;
  const auto& data = native_data ? *native_data
                                 : *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();
  X_RESULT result = kernel_state()->content_manager()->GetContentMetadata(
      0, data, &metadata);
  if (!result) {
    if (!dashboard_internal_record) {
      std::memcpy(metadata_ptr, metadata.data(), metadata.size());
    } else if (XFAILED(util::WriteGuestIoBuffer(*kernel_state()->memory(),
                   metadata_ptr.guest_address(), metadata))) {
      result = X_ERROR_INVALID_PARAMETER;
    }
  }
  return CompleteRequest(overlapped_ptr, result);
}
DECLARE_XAM_EXPORT1(XamContentGetMetaDataInternal, kContent, kImplemented);

#pragma pack(push, 4)
struct X_CONTENT_ATTRIBUTES {
  xe::be<uint32_t> file_attributes;
  xe::be<uint64_t> creation_time;
  xe::be<uint64_t> last_access_time;
  xe::be<uint64_t> last_write_time;
  xe::be<uint64_t> size;
};
#pragma pack(pop)
static_assert_size(X_CONTENT_ATTRIBUTES, 0x24);

// The package's file attributes, times and size with any data files.
static X_RESULT GetContentAttributes(uint64_t xuid,
                                     const XCONTENT_AGGREGATE_DATA& data,
                                     X_CONTENT_ATTRIBUTES* attributes_ptr) {
  ContentAttributes attributes;
  if (const X_RESULT result =
          kernel_state()->content_manager()->GetContentAttributes(
              xuid, data, &attributes)) {
    return result;
  }
  attributes_ptr->file_attributes = vfs::kFileAttributeNormal;
  attributes_ptr->creation_time = attributes.creation_time;
  attributes_ptr->last_access_time = attributes.last_access_time;
  attributes_ptr->last_write_time = attributes.last_write_time;
  attributes_ptr->size = attributes.size;
  return X_ERROR_SUCCESS;
}

dword_result_t XamContentGetAttributes_entry(
    dword_t user_index, lpvoid_t content_data_ptr,
    pointer_t<X_CONTENT_ATTRIBUTES> attributes_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if (!content_data_ptr || !attributes_ptr) {
    return CompleteRequest(overlapped_ptr, X_ERROR_INVALID_PARAMETER);
  }
  uint64_t xuid = 0;
  X_RESULT result = ContentXuid(user_index, xuid);
  if (!result) {
    result = GetContentAttributes(xuid, *content_data_ptr.as<XCONTENT_DATA*>(),
                                  attributes_ptr);
  }
  return CompleteRequest(overlapped_ptr, result);
}
DECLARE_XAM_EXPORT1(XamContentGetAttributes, kContent, kImplemented);

dword_result_t XamContentGetAttributesInternal_entry(
    lpvoid_t content_data_ptr, pointer_t<X_CONTENT_ATTRIBUTES> attributes_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if (!content_data_ptr || !attributes_ptr) {
    return CompleteRequest(overlapped_ptr, X_ERROR_INVALID_PARAMETER);
  }
  return CompleteRequest(
      overlapped_ptr,
      GetContentAttributes(0, *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>(),
                           attributes_ptr));
}
DECLARE_XAM_EXPORT1(XamContentGetAttributesInternal, kContent, kImplemented);

dword_result_t XamContentLaunchImageInternalEx_entry(lpvoid_t content_data_ptr,
                                                     lpstring_t xex_name,
                                                     dword_t flags) {
  return LaunchContentImageInternal(content_data_ptr.guest_address(),
      xex_name.guest_address(), flags,
      Is17559DashboardContentCall(0x9218997C, 0x487B13C1));
}
DECLARE_XAM_EXPORT1(XamContentLaunchImageInternalEx, kContent, kSketchy);

void XamContentRegisterChangeCallback_entry(dword_t callback) {
  kernel_state()->xam_state()->SetContentRegisterCallback(callback);
}
DECLARE_XAM_EXPORT1(XamContentRegisterChangeCallback, kContent, kImplemented);

dword_result_t XamContentGetDeviceVolumePath_entry(dword_t device_id,
                                                   lpvoid_t path_ptr,
                                                   dword_t path_size,
                                                   dword_t omit_backslash) {
  const auto device = GetStorageDeviceInfo(kernel_state(), device_id);
  if (!device || !device->available) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  const auto volume_path = GetStorageDeviceVolumePath(*device, omit_backslash);
  if (!volume_path) {
    return X_ERROR_NOT_SUPPORTED;
  }
  if (!path_ptr || !path_size ||
      kernel_memory()->QueryRangeAccess(path_ptr.guest_address(), path_size) !=
          memory::PageAccess::kReadWrite) {
    return X_ERROR_INVALID_PARAMETER;
  }
  // Native FE20024 returns a truncating, NUL-terminated volume path. The
  // explicit source metadata names the mount itself, never its Content root.
  string_util::copy_truncating(path_ptr.as<char*>(), *volume_path, path_size);
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamContentGetDeviceVolumePath, kContent, kImplemented);

// 17559 XAM cache descriptor. The 0x1000 lookup returns a path and retains a
// cache record for the caller, with an invalid file handle.
struct X_XAM_CACHE_FILE {
  xe::be<uint32_t> flags;
  xe::be<uint32_t> type;
  xe::be<uint32_t> id;
  xe::be<uint32_t> unused_C;
  xe::be<uint64_t> key;
  // Given for a create, found by an open.
  xe::be<uint64_t> version;
  xe::be<uint32_t> size;
  xe::be<uint32_t> handle;
  char path[0x10C];
  // Links the open file into the cache's list.
  uint8_t internal[0x114];
};
static_assert_size(X_XAM_CACHE_FILE, 0x248);
static_assert(offsetof(X_XAM_CACHE_FILE, version) == 0x18);
static_assert(offsetof(X_XAM_CACHE_FILE, path) == 0x28);

constexpr uint32_t kTitleUpdateCacheType = 0x0B;
constexpr uint32_t kCacheFileFlagCreate = 0x1;
constexpr uint32_t kCacheFileFlagPathOnly = 0x1000;
constexpr uint32_t kCacheFileFlagTitle = 0x4000;

dword_result_t XamCacheOpenFile_entry(pointer_t<X_XAM_CACHE_FILE> file) {
  auto* kernel = kernel_state();
  auto* thread = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
  const auto* kt = thread ? thread->guest_object<X_KTHREAD>() : nullptr;
  if (!file || !kt || !kt->process.m_ptr ||
      !util::GuestIoRangeValid(*kernel->memory(), file.guest_address(),
                               sizeof(X_XAM_CACHE_FILE), true)) {
    return X_ERROR_INVALID_PARAMETER;
  }
  X_XAM_CACHE_FILE request{};
  auto bytes = std::span(reinterpret_cast<uint8_t*>(&request), sizeof(request));
  if (XFAILED(util::ReadGuestIoBuffer(*kernel->memory(), file.guest_address(), bytes))) {
    return X_ERROR_INVALID_PARAMETER;
  }
  const auto flags = uint32_t(request.flags);
  const bool title_update = request.type == kTitleUpdateCacheType;
  if (title_update && (flags & ~kCacheFileFlagTitle) != kCacheFileFlagPathOnly) {
    return X_ERROR_NOT_SUPPORTED;
  }
  const uint32_t process = kt->process.m_ptr;
  const bool title_owner = kt->process_type != X_PROCTYPE_SYSTEM;
  const uint32_t address = file.guest_address();
  auto* content = kernel->content_manager();
  const bool create = flags & kCacheFileFlagCreate;
  ContentManager::CachedTitleUpdate update{};
  X_RESULT status = create ? X_ERROR_INVALID_DRIVE : X_ERROR_FILE_NOT_FOUND;
  if (title_update) {
    if (kernel->RunBlockingIo([&] {
          status = content->OpenCachedTitleUpdate(process, address, request.id,
                                                 request.key, update);
        }, GuestScheduler::BlockingCallClass::kConcurrent) !=
        HostCallOutcome::kReturned) {
      return X_ERROR_CANCELLED;
    }
  }
  // A second Open on a live descriptor must preserve its original result.
  if (status == X_ERROR_ALREADY_EXISTS) { return status; }
  if (title_owner) {
    request.flags = flags | kCacheFileFlagTitle;
  }
  if (!create) {
    request.version = update.revision;
    request.size = update.size;
  }
  request.handle = UINT32_MAX;
  string_util::copy_truncating(request.path, update.guest_path, sizeof(request.path));
  constexpr uint32_t kOutputs = offsetof(X_XAM_CACHE_FILE, version);
  constexpr size_t kOutputsLength = offsetof(X_XAM_CACHE_FILE, internal) - kOutputs;
  const std::array writes{
      util::GuestIoWrite{address, bytes.first(sizeof(request.flags))},
      util::GuestIoWrite{address + kOutputs, bytes.subspan(kOutputs, kOutputsLength)},
  };
  if (XFAILED(util::WriteGuestIoBuffers(*kernel->memory(), writes))) {
    if (!status) { content->CloseCachedTitleUpdate(process, address, false); }
    return X_ERROR_INVALID_PARAMETER;
  }
  return status;
}
DECLARE_XAM_EXPORT1(XamCacheOpenFile, kContent, kSketchy);

void XamCacheCloseFile_entry(pointer_t<X_XAM_CACHE_FILE> file, dword_t invalidate) {
  auto* kernel = kernel_state();
  auto* thread = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
  const auto* kt = thread ? thread->guest_object<X_KTHREAD>() : nullptr;
  if (!file || !kt || !kt->process.m_ptr) { return; }
  const uint32_t process = kt->process.m_ptr;
  const uint32_t address = file.guest_address();
  const bool invalidate_record = invalidate != 0;
  (void)kernel->RunBlockingIo([&] {
    kernel->content_manager()->CloseCachedTitleUpdate(process, address,
                                                     invalidate_record);
  }, GuestScheduler::BlockingCallClass::kConcurrent);
}
DECLARE_XAM_EXPORT1(XamCacheCloseFile, kContent, kSketchy);

dword_result_t XamCacheReset_entry(dword_t cache_type) {
  if (cache_type != 0 && cache_type != kTitleUpdateCacheType) { return 0; }
  const bool all_types = cache_type == 0;
  auto* kernel = kernel_state();
  bool complete = false;
  const auto invoked = kernel->RunBlockingIo([&] {
    complete = kernel->content_manager()->ResetCachedTitleUpdates(all_types);
  }, GuestScheduler::BlockingCallClass::kConcurrent);
  return invoked == HostCallOutcome::kReturned && complete ? 1 : 0;
}
DECLARE_XAM_EXPORT1(XamCacheReset, kContent, kSketchy);

// XamXlfs* run the queue that uploads files to Xbox LIVE file storage. Xenia
// has no upload queue. Starting one fails whether or not a profile is signed in
// to LIVE. Callers carry on without it. The first argument is unused.
dword_result_t XamXlfsInitializeUploadQueue_entry(dword_t unused,
                                                  lpdword_t queue_handle_ptr) {
  if (queue_handle_ptr) {
    *queue_handle_ptr = 0;
  }
  return X_E_FAIL;
}
DECLARE_XAM_EXPORT1(XamXlfsInitializeUploadQueue, kContent, kStub);

// XamBackgroundDownload* drive the dashboard's download queue. Its items are
// 0x380 bytes. There is no dashboard or marketplace to fill the queue.
constexpr uint32_t kBackgroundDownloadItemSize = 0x380;

dword_result_t XamBackgroundDownloadSetMode_entry(dword_t mode) {
  // Nothing downloads in the background for the mode to change.
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamBackgroundDownloadSetMode, kContent, kStub);

dword_result_t XamBackgroundDownloadGetActiveItem_entry(lpdword_t active_ptr,
                                                        lpvoid_t item_ptr) {
  // Nothing is downloading.
  if (active_ptr && item_ptr) {
    *active_ptr = 0;
    item_ptr.Zero(kBackgroundDownloadItemSize);
  }
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamBackgroundDownloadGetActiveItem, kContent, kImplemented);

}  // namespace xam
}  // namespace kernel
}  // namespace xe

DECLARE_XAM_EMPTY_REGISTER_EXPORTS(Content);
