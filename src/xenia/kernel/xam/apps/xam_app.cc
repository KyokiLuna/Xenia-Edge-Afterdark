/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/apps/xam_app.h"

#include "xenia/base/logging.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <span>
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/nui.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/xam_content_device.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_error.h"
#include "xenia/kernel/xenumerator.h"
#include "xenia/vfs/host_storage_errors.h"

/* Notes:
   - Messages ids that start with 0x00021xxx are UI calls
   - Messages ids that start with 0x00023xxx are used for the user profile
   - Messages ids that start with 0x0002Bxxx are used by the Kinect device
   usually for camera related functions
   - Messages ids that start with 0x0002Cxxx are used by the XamNuiIdentity
   functions
*/

namespace xe {
namespace kernel {
namespace xam {
namespace apps {

namespace {
X_HRESULT SetStorageDeviceName(KernelState& kernel, uint32_t request,
                               uint32_t size) {
  // The original FE/2000D packet is three big-endian DWORDs. Its name is
  // counted in UTF-16 code units, excluding the trailing null.
  std::array<uint8_t, 12> packet{};
  if (size != packet.size() || !request ||
      XFAILED(util::ReadGuestIoBuffer(*kernel.memory(), request, packet))) {
    return X_E_INVALIDARG;
  }
  const auto device = xe::load_and_swap<uint32_t>(packet.data());
  const auto name_address = xe::load_and_swap<uint32_t>(packet.data() + 4);
  constexpr size_t maximum = ContentSourceRegistry::kMaximumManagedVolumeLabel;
  const auto count = std::min<size_t>(
      xe::load_and_swap<uint32_t>(packet.data() + 8), maximum);
  std::array<uint8_t, maximum * 2> wire{};
  if (count && (!name_address || XFAILED(util::ReadGuestIoBuffer(
      *kernel.memory(), name_address, {wire.data(), count * 2})))) {
    return X_E_INVALIDARG;
  }
  std::array<char16_t, maximum> name{};
  for (size_t i = 0; i < count; ++i) {
    name[i] = xe::load_and_swap<uint16_t>(wire.data() + i * 2);
  }
  const auto error = kernel.content_manager()->RenameStorageDevice(
      device, {name.data(), count});
  if (!error) { return X_ERROR_SUCCESS; }
  if (error == std::errc::no_such_device) {
    return X_HRESULT_FROM_WIN32(X_ERROR_DEVICE_NOT_CONNECTED);
  }
  if (error == std::errc::operation_would_block ||
      error == std::errc::device_or_resource_busy) {
    return X_HRESULT_FROM_WIN32(X_ERROR_BUSY);
  }
  return X_HRESULT_FROM_WIN32(xboxkrnl::xeRtlNtStatusToDosError(
      vfs::HostStorageError(error)));
}
}  // namespace

XamApp::XamApp(KernelState* kernel_state) : App(kernel_state, 0xFE) {}

X_HRESULT XamApp::DispatchMessageSync(uint32_t message, uint32_t buffer_ptr,
                                      uint32_t buffer_length) {
  if (message == kSetStorageDeviceName) {
    return SetStorageDeviceName(*kernel_state_, buffer_ptr, buffer_length);
  }
  // NOTE: buffer_length may be zero or valid.
  auto buffer = memory_->TranslateVirtual(buffer_ptr);
  switch (message) {
    case 0x0002000E: {
      X_ENUMERATE_PARAM* data_ptr =
          reinterpret_cast<X_ENUMERATE_PARAM*>(buffer);

      XELOGD(
          "XEnumerateCrossTitle({:04X}, {:04X}, {:04X}, {:04X}, {}, {}, "
          "{:04X})",
          data_ptr->user_index.get(), data_ptr->flags.get(),
          data_ptr->private_enum_structure_ptr.get(),
          data_ptr->buffer_ptr.get(), data_ptr->buffer_size.get(),
          data_ptr->items_requested.get(), data_ptr->items_returned_ptr.get());

      if (!data_ptr->buffer_ptr || !data_ptr->private_enum_structure_ptr) {
        return X_E_INVALIDARG;
      }

      auto enum_struct =
          memory_->TranslateVirtual<X_KENUMERATOR_CONTENT_AGGREGATE*>(
              data_ptr->private_enum_structure_ptr);

      auto e = kernel_state_->object_table()->LookupObject<XEnumerator>(
          enum_struct->handle);

      if (!e) {
        return X_E_INVALIDARG;
      }

      assert_true(enum_struct->magic == kXObjSignature);

      // The enumerator writes the items as XCONTENT_DATA_INTERNAL.
      uint8_t* content_data_ptr =
          memory_->TranslateVirtual<uint8_t*>(data_ptr->buffer_ptr);

      assert_true(data_ptr->buffer_size == sizeof(XCONTENT_DATA_INTERNAL));

      std::memset(content_data_ptr, 0, data_ptr->buffer_size);

      uint32_t item_count = 0;
      X_RESULT result = e->WriteItems(content_data_ptr, data_ptr->buffer_size,
                                      &item_count, data_ptr->flags);

      result = X_HRESULT_FROM_WIN32(result);

      xe::be<uint32_t>* items_returned_ptr =
          memory_->TranslateVirtual<xe::be<uint32_t>*>(
              data_ptr->items_returned_ptr);

      *items_returned_ptr = item_count;

      return result;
    }
    case 0x00020021: {
      // Copy/validate the complete native request before dereferencing strings
      // or output. Failed resolution never zeroes or partially changes output.
      X_CONTENT_QUERY_VOLUME_DEVICE_TYPE data{};
      if (buffer_length!=sizeof(data) || XFAILED(util::ReadGuestIoBuffer(*memory_,buffer_ptr,
          {reinterpret_cast<uint8_t*>(&data),sizeof(data)}))) { return X_E_INVALIDARG; }
      const auto end=std::find(std::begin(data.root_name),std::end(data.root_name),'\0');
      if (end==std::end(data.root_name) || end==std::begin(data.root_name)) { return X_E_INVALIDARG; }
      const std::string root(data.root_name,end);
      const bool system_prefix=xe::utf8::starts_with_case(root,"\\System??\\");
      const bool title_prefix=xe::utf8::starts_with_case(root,"\\??\\");
      const size_t prefix=system_prefix ? 10 : title_prefix ? 4 : 0;
      const auto leaf=std::string_view(root).substr(prefix);
      if (leaf.empty() || leaf.find_first_of(":\\/")!=std::string_view::npos) { return X_E_INVALIDARG; }
      // Actual17559 preserves either explicit prefix. Bare names select
      // SYSTEM for0 and TITLE for any nonzero DWORD, not only boolean1.
      const auto query=prefix ? root+":" :
          std::string(uint32_t(data.is_title_process) ? "\\??\\" : "\\System??\\")+root+":";
      const uint32_t output=data.device_type_ptr;
      if (!output || (output&3) || !util::GuestIoRangeValid(*memory_,output,4,true)) { return X_E_INVALIDARG; }
      std::shared_ptr<vfs::Device> device;
      std::shared_ptr<const filesystem::ConsoleStorageVolume> volume;
      uint32_t type = 0;
      {
        // Presentation-only point-in-time snapshot. Retain this exact device,
        // never a later replacement, without observing any host/source I/O.
        auto lock = global_critical_region::AcquireDirect();
        device=kernel_state_->file_system()->AcquirePathDevice(query);
        volume=device ? device->storage_volume() : nullptr;
        if (!volume || device->namespace_retiring()) { return X_E_INVALIDARG; }
        if (!volume->available_cached()) { return X_HRESULT_FROM_WIN32(X_ERROR_DEVICE_NOT_CONNECTED); }
        type=uint32_t(volume->type());
      }
      xe::be<uint32_t> result{}; result=type;
      if (XFAILED(util::WriteGuestIoBuffer(*memory_,output,
          {reinterpret_cast<const uint8_t*>(&result),sizeof(result)}))) { return X_E_INVALIDARG; }
      XELOGD("XContentQueryVolumeDeviceType('{}') = {}",root,uint32_t(volume->type()));
      return X_E_SUCCESS;
    }
    case 0x00021012: {
      uint32_t enabled = xe::load_and_swap<uint32_t>(buffer);
      XELOGD("XEnableGuestSignin: {}", enabled ? "true" : "false");
      return X_E_SUCCESS;
    }
    case 0x00022005: {
      struct XTITLE_GET_DEPLOYMENT_TYPE {
        xe::be<uint32_t> deployment_type_ptr;
        xe::be<uint32_t> overlapped_ptr;
      }* data = reinterpret_cast<XTITLE_GET_DEPLOYMENT_TYPE*>(buffer);
      assert_true(!buffer_length ||
                  buffer_length == sizeof(XTITLE_GET_DEPLOYMENT_TYPE));
      auto deployment_type =
          memory_->TranslateVirtual<uint32_t*>(data->deployment_type_ptr);
      *deployment_type = static_cast<uint32_t>(kernel_state_->deployment_type_);
      XELOGD("XTitleGetDeploymentType({:08X}, {:08X}",
             data->deployment_type_ptr.get(), data->overlapped_ptr.get());
      return X_E_SUCCESS;
    }
    case 0x0002B001: {
      // Games used in:
      // 42560819, 373307D9
      uint32_t ms_delay = xe::load_and_swap<uint32_t>(buffer);

      XELOGD("XNuiDelayUI unimplemented({:08X})", ms_delay);
      return X_E_SUCCESS;
    }
    case 0x0002B003: {
      // Games used in:
      // 4D5309C9
      // It only receives buffer
      X_NUI_TITLE_INITIALIZE_DATA* args =
          reinterpret_cast<X_NUI_TITLE_INITIALIZE_DATA*>(buffer);
      XELOGD("XNuiTitleInitialize({:016X}, {:016X}, flags: 0x{:08X}), Stubbed",
             args->xam_version.get(), args->xtl_version.get(),
             args->flags.get());
      X_HRESULT result = X_E_FAIL;

      if (args->xam_version == 5) {
        kernel_state_->nui()->SetNUIVersion(uint64_t(args->xam_version), 0);
        kernel_state_->nui()->SetNUIVersion(uint64_t(args->xtl_version), 1);
        kernel_state_->nui()->SetInitFlags(uint32_t(args->flags));
        if ((args->flags & 0x80000000) == 0) {
          XELOGD("Todo: write data to two pointers");
          result = X_E_SUCCESS;
        }
      }
      if ((args->flags & 0x40000000) == 0) {
        XELOGD(
            "Todo: call XamNuiGetDeviceStatus and if status does not have flag "
            "1 set but has flags 4 and 0x40 call XamShowNuiTroubleshooterUI");
      }

      return result;
    }
    case 0x0002B004: {
      // Games used in:
      // Emerald Dashboard, Forza Horizon 2
      // Called with no buffer

      kernel_state_->nui()->SetNUIVersion(0, 0);
      kernel_state_->nui()->SetNUIVersion(0, 1);
      kernel_state_->nui()->SetInitFlags(0);
      kernel_state_->nui()->SetTiltCallback(0);

      XELOGD("XNuiTitleShutdown stubbed");
      return X_E_SUCCESS;
    }
    case 0x0002C009: {
      // Registers (non-zero) or removes (zero) a Kinect identity callback.
      // TODO(knuckleslee): Invoke the callback for identity notifications.
      if (!buffer_ptr) {
        return X_E_INVALIDARG;
      }
      XELOGD("XamApp: Kinect identity callback {:08X}",
             xe::load_and_swap<uint32_t>(buffer));
      return X_E_SUCCESS;
    }
    // Causes dashboard to correctly process language/region change. It does not
    // contain any buffer.
    case 0x8000000D: {
      const bool is_pc_enabled =
          (kernel_state_->xconfig()->ReadSetting<uint8_t>(
               XCONFIG_USER_CATEGORY, XCONFIG_USER_PC_FLAGS) &
           X_PC_FLAGS::PCEnabled) != 0;

      return is_pc_enabled ? X_E_ACCESS_DENIED : X_E_SUCCESS;
    }
  }
  XELOGE(
      "Unimplemented XAM message app={:08X}, msg={:08X}, arg1={:08X}, "
      "arg2={:08X}",
      app_id(), message, buffer_ptr, buffer_length);
  return X_E_FAIL;
}

}  // namespace apps
}  // namespace xam
}  // namespace kernel
}  // namespace xe
