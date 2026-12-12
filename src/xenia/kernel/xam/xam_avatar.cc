/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/xam_avatar.h"
#include "xenia/kernel/native_avatar_service.h"
#include "xenia/kernel/native_system_ui_service.h"
#include <array>
#include <algorithm>
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/xam/avatar_manifest.h"
#include "xenia/kernel/xam/profile_gpd_transaction.h"
#include "xenia/base/logging.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xam/xam_private.h"
#include "xenia/kernel/xam/xam_state.h"

DEFINE_bool(allow_avatar_initialization, false,
            "Legacy setting; avatar readiness requires the actual owned native service.",
            "Kernel");

namespace xe {
namespace kernel {
namespace xam {

// No host fallback after a native Editor attempt. The real SYSTEM caller
// returns request status; an accepted TITLE transfer parks only after the
// Service has released its public resources and awakened the owned worker.
dword_result_t XamLaunchAvatarEditor_entry(dword_t user_index, dword_t flags,
                                           lpu16string_t name) {
  const auto result = NativeSystemUiService::TryInvokePublicOnOriginalCaller(
      kernel_state(), NativeSystemUiPublicCall::kLaunchAvatarEditor,
      std::array<uint32_t,3>{user_index, flags, name.guest_address()});
  if (result.disposition ==
      NativeSystemUiPublicCallResult::Disposition::kTransferred) {
    ParkAfterTitleHandoff();
  }
  // Editor is HRESULT-returning. Preserve the actual native return verbatim;
  // inactive/denied host policy must not look like positive native success.
  if (result.disposition == NativeSystemUiPublicCallResult::Disposition::kReturned)
    return result.value;
  return X_HRESULT_FROM_WIN32(result.handled() ? result.value : X_ERROR_NOT_READY);
}
DECLARE_XAM_EXPORT2(XamLaunchAvatarEditor, kAvatars, kImplemented, kSketchy);

dword_result_t XamPngDecode_entry(dword_t input, dword_t input_size,
                                 dword_t output, dword_t output_size,
                                 dword_t surface, dword_t surface_target,
                                 dword_t overlap) {
  if (surface || surface_target || overlap) {
    return X_E_NOT_SUPPORTED;
  }
  const auto call = NativeSystemUiPublicCall::kPngDecode;
  const std::array<uint64_t, 7> arguments{
      input, input_size, output, output_size, 0, 0, 0};
  if (!NativeSystemUiPublicArgumentsValid(call, arguments)) {
    return X_E_INVALIDARG;
  }
  const auto result = NativeSystemUiService::TryInvokePublicRegistersOnOriginalCaller(
      kernel_state(), call, arguments);
  return result.disposition == NativeSystemUiPublicCallResult::Disposition::kReturned
             ? result.value
             : X_HRESULT_FROM_WIN32(result.handled() ? result.value
                                                    : X_ERROR_NOT_READY);
}
DECLARE_XAM_EXPORT1(XamPngDecode, kAvatars, kImplemented);

dword_result_t XamPngEncodeEx_entry(dword_t input, dword_t width, dword_t height,
                                   dword_t stride, dword_t output,
                                   dword_t count, dword_t flags,
                                   dword_t overlap) {
  if (overlap) {
    return X_E_NOT_SUPPORTED;
  }
  const auto call = NativeSystemUiPublicCall::kPngEncodeEx;
  const std::array<uint64_t, 8> arguments{
      input, width, height, stride, output, count, flags, 0};
  if (!NativeSystemUiPublicArgumentsValid(call, arguments)) {
    return X_E_INVALIDARG;
  }
  const auto result = NativeSystemUiService::TryInvokePublicRegistersOnOriginalCaller(
      kernel_state(), call, arguments);
  return result.disposition == NativeSystemUiPublicCallResult::Disposition::kReturned
             ? result.value
             : X_HRESULT_FROM_WIN32(result.handled() ? result.value
                                                    : X_ERROR_NOT_READY);
}
DECLARE_XAM_EXPORT1(XamPngEncodeEx, kAvatars, kImplemented);

dword_result_t XamPngEncode_entry(dword_t input, dword_t width, dword_t height,
                                 dword_t stride, dword_t output, dword_t count,
                                 dword_t overlap) {
  return XamPngEncodeEx_entry(input, width, height, stride, output, count, 0,
                            overlap);
}
DECLARE_XAM_EXPORT1(XamPngEncode, kAvatars, kImplemented);

// Start/End
dword_result_t XamAvatarInitialize_entry(
    dword_t coordinate_system,  // 1, 2, 4, etc
    dword_t unk2,               // 0 or 1
    dword_t processor_number,   // for thread creation?
    lpdword_t function_ptrs,    // 20b, 5 pointers
    lpdword_t unk5,             // data segment ptr
    dword_t unk6                // flags - 0x00300000, 0x30, etc
) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarInitialize,
         std::array<uint64_t,6>{coordinate_system,unk2,processor_number,function_ptrs.guest_address(),unk5.guest_address(),unk6});native.handled())return native.value;
  return X_E_FAIL;  // No native owner: no fabricated Editor/engine readiness.
}
DECLARE_XAM_EXPORT2(XamAvatarInitialize, kAvatars, kImplemented, kSketchy);

void XamAvatarShutdown_entry() {
  // 17559 original wrapper unloads F2 and waits its real native close Task.
  NativeAvatarService::TryInvokeOnOriginalCaller(
      kernel_state(),NativeSystemUiPublicCall::kAvatarShutdown,{});
}
DECLARE_XAM_EXPORT2(XamAvatarShutdown, kAvatars, kImplemented, kSketchy);

// Get & Set
dword_result_t XamAvatarGetManifestLocalUser_entry(
    dword_t user_index, pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetManifestLocalUser,
         std::array<uint64_t,3>{user_index,avatar_metadata_ptr.guest_address(),overlapped_ptr.guest_address()});native.handled())return native.value;
  auto* kernel = kernel_state();
  const uint32_t destination = avatar_metadata_ptr.guest_address();
  if (user_index >= XUserMaxUserCount || !destination ||
      !util::GuestIoRangeValid(*kernel->memory(), destination,
                              kAvatarManifestBytes, true)) {
    return X_E_INVALIDARG;
  }
  std::error_code error;
  auto writer = kernel->xam_state()->profile_manager()->CaptureGpdWriter(
      uint8_t(user_index), error);
  if (!writer.model) {
    return X_E_NO_SUCH_USER;
  }
  const auto read = writer.model->CaptureRead(error);
  if (!read || error) { return X_E_FAIL; }
  const auto setting = read->models->Setting(
      kDashboardID,
      uint32_t(UserSettingId::XPROFILE_GAMERCARD_AVATAR_INFO_1), error);
  if (error) { return X_E_FAIL; }
  const bool present = setting &&
      setting->get_type() == X_USER_DATA_TYPE::BINARY &&
      setting->get_extended_data().size() == kAvatarManifestBytes;
  std::vector<uint8_t> manifest(kAvatarManifestBytes, 0);
  if (present) {
    std::copy(setting->get_extended_data().begin(),
              setting->get_extended_data().end(), manifest.begin());
  }
  auto run = [kernel, destination, writer = std::move(writer),
              origin = read->origin, manifest = std::move(manifest), present](
                 uint32_t& extended_error, uint32_t& length) {
    extended_error = X_E_FAIL;
    length = 0;
    std::error_code identity_error;
    const auto current = writer.model->CaptureOrigin(identity_error);
    if (!current || current->xuid != origin.xuid ||
        current->user_slot != origin.user_slot || current->storage != origin.storage ||
        current->stamp.sign_in_generation != origin.stamp.sign_in_generation) {
      return X_ERROR_FUNCTION_FAILED;
    }
    // An unrelated durable setting/award may advance model_version. This read
    // owns its earlier bytes; only identity retirement invalidates delivery.
    if (XFAILED(util::WriteGuestIoBuffer(*kernel->memory(), destination,
                                        manifest))) {
      extended_error = X_E_INVALIDARG;
      return X_ERROR_INVALID_PARAMETER;
    }
    // Native17559 F3 reports missing appearance separately from storage or
    // parse failure, and still publishes its deterministic cleared output.
    extended_error = present ? X_E_SUCCESS : 0x80990001u;
    return present ? X_ERROR_SUCCESS : X_ERROR_FUNCTION_FAILED;
  };
  if (!overlapped_ptr) {
    uint32_t extended_error = 0, length = 0;
    const auto result = run(extended_error, length);
    return result == X_ERROR_SUCCESS ? result : extended_error;
  }
  kernel->CompleteOverlappedDeferredEx(std::move(run), overlapped_ptr);
  return X_ERROR_IO_PENDING;
}
DECLARE_XAM_EXPORT1(XamAvatarGetManifestLocalUser, kAvatars, kImplemented);

dword_result_t XamAvatarGetManifestsByXuid_entry(
    dword_t user_index, dword_t xuid_count, lpqword_t xuid, dword_t unk,
    dword_t avatar_info_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // set unk4 to 0 or 0x80990001 after

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediate(overlapped_ptr,
                                                X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }

  return X_STATUS_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamAvatarGetManifestsByXuid, kAvatars, kStub)

dword_result_t XamAvatarGetAssetsResultSize_entry(
    dword_t avatar_component_mask, lpdword_t result_buffer_size_ptr,
    lpdword_t gpu_resource_buffer_size_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetAssetsResultSize,
         std::array<uint64_t,3>{avatar_component_mask,result_buffer_size_ptr.guest_address(),gpu_resource_buffer_size_ptr.guest_address()});native.handled())return native.value;
  return X_E_FAIL;  // Unknown native sizes cannot become zero-size success.
}
DECLARE_XAM_EXPORT2(XamAvatarGetAssetsResultSize, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarGetAssets_entry(
    pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr,
    dword_t avatar_component_mask, dword_t flags, lpdword_t result_buffer_ptr,
    lpdword_t gpu_resource_buffer_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetAssets,
         std::array<uint64_t,6>{avatar_metadata_ptr.guest_address(),avatar_component_mask,flags,result_buffer_ptr.guest_address(),gpu_resource_buffer_ptr.guest_address(),overlapped_ptr.guest_address()});native.handled())return native.value;
  // 58410907 doesn't crash if we return failure.
  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediateEx(
        overlapped_ptr, X_ERROR_FUNCTION_FAILED, X_E_FAIL, 0);

    return X_ERROR_IO_PENDING;
  }

  return X_E_FAIL;
}
DECLARE_XAM_EXPORT2(XamAvatarGetAssets, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarSetCustomAsset_entry(
    dword_t buffer_size, lpdword_t asset_data_ptr, dword_t custom_color_count,
    lpdword_t custom_colors_ptr,
    pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr) {
  return X_STATUS_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamAvatarSetCustomAsset, kAvatars, kStub)

dword_result_t XamAvatarSetManifest_entry(
    dword_t user_index, dword_t avatar_info_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarSetManifest,
         std::array<uint64_t,3>{user_index,avatar_info_ptr,overlapped_ptr.guest_address()});native.handled())return native.value;
  auto* kernel = kernel_state();
  if (user_index >= XUserMaxUserCount || !avatar_info_ptr) {
    return X_E_INVALIDARG;
  }
  std::vector<uint8_t> manifest(kAvatarManifestBytes);
  if (XFAILED(util::ReadGuestIoBuffer(*kernel->memory(), avatar_info_ptr,
                                     manifest))) {
    return X_E_INVALIDARG;
  }
  std::error_code error;
  auto writer = kernel->xam_state()->profile_manager()->CaptureGpdWriter(
      uint8_t(user_index), error);
  if (!writer.model) {
    return X_E_NO_SUCH_USER;
  }
  // Retail17559 F3 stores the offline XUID and clears its five transient
  // bytes before writing INFO_1. INFO_2 and every other manifest byte survive.
  if (NormalizeAvatarManifest(manifest, writer.model->xuid())) {
    return X_E_INVALIDARG;
  }
  ProfileGpdMutation command;
  command.kind = ProfileGpdMutationKind::kSetSetting;
  command.title_id = kDashboardID;
  command.request_id = writer.model->AllocateRequestId(error);
  command.setting.emplace(UserSettingId::XPROFILE_GAMERCARD_AVATAR_INFO_1,
                           std::move(manifest));
  if (error) {
    return X_E_FAIL;
  }
  auto origin = writer.CaptureCurrentOrigin(command, error);
  if (!origin || error) {
    return X_E_FAIL;
  }
  auto run = [kernel, writer = std::move(writer), origin = std::move(*origin),
              command = std::move(command)](uint32_t& extended_error,
                                             uint32_t& length) {
    length = 0;
    const auto result = writer.Submit(command, origin.stamp);
    using State = ProfileGpdTransactionAttempt::State;
    const bool committed = !result.error &&
        (result.state == State::kCommitted ||
         result.state == State::kAlreadyCommitted);
    extended_error = committed ? X_E_SUCCESS : X_E_FAIL;
    if (committed && result.state == State::kCommitted) {
      std::error_code current_error;
      const auto current = writer.model->CaptureOrigin(current_error);
      if (current && current->stamp.sign_in_generation ==
                         origin.stamp.sign_in_generation) {
        const uint32_t bit = 1u << origin.user_slot;
        kernel->BroadcastNotification(kXNotificationSystemProfileSettingChanged,
                                       bit);
        kernel->BroadcastNotification(kXNotificationSystemAvatarChanged, bit);
      }
    }
    return committed ? X_ERROR_SUCCESS : X_ERROR_FUNCTION_FAILED;
  };
  if (!overlapped_ptr) {
    uint32_t extended_error = 0, length = 0;
    const auto result = run(extended_error, length);
    return result == X_ERROR_SUCCESS ? result : extended_error;
  }
  kernel->CompleteOverlappedDeferredEx(std::move(run), overlapped_ptr);
  return X_ERROR_IO_PENDING;
}
DECLARE_XAM_EXPORT1(XamAvatarSetManifest, kAvatars, kImplemented);

dword_result_t XamAvatarGetMetadataRandom_entry(
    dword_t body_type, dword_t avatars_count,
    pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetMetadataRandom,
         std::array<uint64_t,4>{body_type,avatars_count,avatar_metadata_ptr.guest_address(),overlapped_ptr.guest_address()});native.handled())return native.value;

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediateEx(overlapped_ptr,
        X_ERROR_FUNCTION_FAILED,X_E_FAIL,0);
    return X_ERROR_IO_PENDING;
  }

  return X_E_FAIL;
}
DECLARE_XAM_EXPORT2(XamAvatarGetMetadataRandom, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarGetMetadataSignedOutProfileCount_entry(
    lpdword_t profile_count_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetMetadataSignedOutProfileCount,
         std::array<uint64_t,2>{profile_count_ptr.guest_address(),overlapped_ptr.guest_address()});native.handled())return native.value;

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediateEx(overlapped_ptr,
        X_ERROR_FUNCTION_FAILED,X_E_FAIL,0);
    return X_ERROR_IO_PENDING;
  }

  return X_E_FAIL;
}
DECLARE_XAM_EXPORT2(XamAvatarGetMetadataSignedOutProfileCount, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarGetMetadataSignedOutProfile_entry(
    dword_t profile_index, pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarGetMetadataSignedOutProfile,
         std::array<uint64_t,3>{profile_index,avatar_metadata_ptr.guest_address(),overlapped_ptr.guest_address()});native.handled())return native.value;

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediateEx(overlapped_ptr,
        X_ERROR_FUNCTION_FAILED,X_E_FAIL,0);
    return X_ERROR_IO_PENDING;
  }

  return X_E_FAIL;
}
DECLARE_XAM_EXPORT2(XamAvatarGetMetadataSignedOutProfile, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarManifestGetBodyType_entry(
    pointer_t<X_AVATAR_METADATA> avatar_metadata_ptr) {
  std::array<uint8_t, kAvatarManifestBytes> manifest{};
  if (!avatar_metadata_ptr ||
      XFAILED(util::ReadGuestIoBuffer(*kernel_memory(),
                                      avatar_metadata_ptr.guest_address(),
                                      manifest))) {
    return uint32_t(AvatarBodyType::kUnknown);
  }
  return uint32_t(AvatarManifestBodyType(manifest));
}
DECLARE_XAM_EXPORT1(XamAvatarManifestGetBodyType, kAvatars, kImplemented);

dword_result_t XamAvatarGetInstrumentation_entry(qword_t unk1, lpdword_t unk2) {
  /* Notes:
     - unk1 not used?
     - unk1 recieves values of 1, 2, and 6
     - mark implemented once confirmed first param not used and params named
  */
  if (unk2) {
    *unk2 = 0;
  }
  return 1;
}
DECLARE_XAM_EXPORT1(XamAvatarGetInstrumentation, kAvatars, kStub);

dword_result_t XamAvatarGetAssetIcon_entry(
    lpvoid_t asset_id, dword_t flags, lpdword_t bytes, lpvoid_t data,
    pointer_t<XAM_OVERLAPPED> overlapped) {
  const auto native = NativeAvatarService::TryInvokeOnOriginalCaller(
      kernel_state(), NativeSystemUiPublicCall::kAvatarGetAssetIcon,
      std::array<uint64_t, 5>{asset_id.guest_address(), flags,
                              bytes.guest_address(), data.guest_address(),
                              overlapped.guest_address()});
  return native.handled() ? native.value : X_E_FAIL;
}
DECLARE_XAM_EXPORT1(XamAvatarGetAssetIcon, kAvatars, kImplemented);

dword_result_t XamAvatarGetAssetBinary_entry(
    lpvoid_t asset_id, dword_t flags, lpdword_t bytes, lpvoid_t data,
    pointer_t<XAM_OVERLAPPED> overlapped) {
  const auto native = NativeAvatarService::TryInvokeOnOriginalCaller(
      kernel_state(), NativeSystemUiPublicCall::kAvatarGetAssetBinary,
      std::array<uint64_t, 5>{asset_id.guest_address(), flags,
                              bytes.guest_address(), data.guest_address(),
                              overlapped.guest_address()});
  return native.handled() ? native.value : X_E_FAIL;
}
DECLARE_XAM_EXPORT1(XamAvatarGetAssetBinary, kAvatars, kImplemented);

void XamAvatarGetInstalledAssetPackageDescription_entry(
    pointer_t<X_ASSET_ID> asset_id_ptr,
    pointer_t<XCONTENT_AGGREGATE_DATA>
        content_data_ptr  // pointer_t<XCONTENT_DATA_INTERNAL>
) {
  XCONTENT_AGGREGATE_DATA content_data;
  content_data.content_type = XContentType::kAvatarItem;
  content_data.xuid = 0;
  content_data.title_id = asset_id_ptr->title_id;
  std::string file_name =
      fmt::format("{:016X}{:08X}{:08X}", asset_id_ptr->data,
                  asset_id_ptr->data2, asset_id_ptr->title_id);
  content_data.set_file_name(file_name);
  *content_data_ptr = content_data;
  XELOGD("Looking for avatar asset: {:X}", file_name);
}
DECLARE_XAM_EXPORT1(XamAvatarGetInstalledAssetPackageDescription, kAvatars,
                    kSketchy);

void XamAvatarSetMocks_entry() {
  // No-op.
}
DECLARE_XAM_EXPORT1(XamAvatarSetMocks, kAvatars, kStub);

// Animation
dword_result_t XamAvatarLoadAnimation_entry(
    lpqword_t asset_id_ptr, dword_t flags, lpvoid_t output,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  if(const auto native=NativeAvatarService::TryInvokeOnOriginalCaller(
         kernel_state(),NativeSystemUiPublicCall::kAvatarLoadAnimation,
         std::array<uint64_t,4>{asset_id_ptr.guest_address(),flags,output.guest_address(),
                                overlapped_ptr.guest_address()});native.handled())return native.value;
  // The original native worker must produce animation buffers; an absent
  // route cannot complete the overlap or return outputless success.
  return X_E_FAIL;
}
DECLARE_XAM_EXPORT2(XamAvatarLoadAnimation, kAvatars, kImplemented, kSketchy);

dword_result_t XamAvatarGenerateMipMaps_entry(
    lpdword_t avatar_assets_ptr, dword_t flags, dword_t buffer_size,
    lpdword_t mip_map_buffer_ptr, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  const auto native = NativeAvatarService::TryInvokeOnOriginalCaller(
      kernel_state(), NativeSystemUiPublicCall::kAvatarGenerateMipMaps,
      std::array<uint64_t, 5>{avatar_assets_ptr.guest_address(), flags, buffer_size,
                              mip_map_buffer_ptr.guest_address(), overlapped_ptr.guest_address()});
  return native.handled() ? native.value : X_E_FAIL;
}
DECLARE_XAM_EXPORT1(XamAvatarGenerateMipMaps, kAvatars, kImplemented);

// Enum
dword_result_t XamAvatarBeginEnumAssets_entry(
    dword_t unk1, dword_t unk2, dword_t unk3, word_t unk4, dword_t unk5,
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // unknown[4] & unknown[0] = 0x20080002
  // buffer_ptr[8]
  // XMsgStartIORequestEx(0xf3, 0x60000c, overlapped_ptr, buffer_ptr, 0x14,
  // unknown) 0xf2 12611

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediate(overlapped_ptr,
                                                X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }

  return X_STATUS_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamAvatarBeginEnumAssets, kAvatars, kStub);

dword_result_t XamAvatarEnumAssets_entry(
    lpvoid_t unk1, lpqword_t unk2, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // unk1 pointer to a struct of size 0x8a48
  // buffer_ptr = concat(unk1, unk2)
  // unknown = 0x20080002
  // XMsgStartIORequestEx(0xf3, 0x60000d, overlapped_ptr, &buffer_ptr, 8,
  // &unknown) 0xf2 12611

  return X_E_NO_MORE_FILES;  // Stop it from calling endlessly
}
DECLARE_XAM_EXPORT1(XamAvatarEnumAssets, kAvatars, kStub);

dword_result_t XamAvatarEndEnumAssets_entry(
    pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  // unknown[4]
  // unknown[0] = 0x20080002
  // XMsgStartIORequestEx(0xf2,0x60000e,overlapped_ptr,0,0,unknown); 12611

  if (overlapped_ptr) {
    kernel_state()->CompleteOverlappedImmediate(overlapped_ptr,
                                                X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  }

  return X_STATUS_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamAvatarEndEnumAssets, kAvatars, kStub);

// Other
dword_result_t XamAvatarWearNow_entry(
    qword_t unk1, lpdword_t unk2, pointer_t<XAM_OVERLAPPED> overlapped_ptr) {
  X_RESULT result = X_ERROR_SUCCESS;
  if (kernel_state()->title_id() == kAvatarEditorID) {
    /*
      - ops
    XamSendMessageToLoadedApps(0xffffffff8000000e,0xffffffff80050018,lVar5);
    XNotifyBroadcast(0xffffffff80050018,lVar5);
    if (overlapped_ptr) {
      XMsgCompleteIORequest(overlapped_ptr,0,0,0);
    }
    */
  } else {
    // buffer_ptr = concat(unk1, *unk2);
    //  XMsgStartIORequestEx(0xf3,0x600018,overlapped_ptr,&buffer_ptr,0x14,0);
    if (overlapped_ptr) {
      kernel_state()->CompleteOverlappedImmediate(overlapped_ptr, result);
      return X_ERROR_IO_PENDING;
    }
  }
  return result;
}
DECLARE_XAM_EXPORT1(XamAvatarWearNow, kAvatars, kStub);

dword_result_t XamAvatarReinstallAwardedAsset_entry(lpstring_t string_out_ptr,
                                                    dword_t string_size,
                                                    lpdword_t unk_ptr) {
  return X_ERROR_SUCCESS;
}
DECLARE_XAM_EXPORT1(XamAvatarReinstallAwardedAsset, kAvatars, kStub);

}  // namespace xam
}  // namespace kernel
}  // namespace xe

DECLARE_XAM_EMPTY_REGISTER_EXPORTS(Avatar);
