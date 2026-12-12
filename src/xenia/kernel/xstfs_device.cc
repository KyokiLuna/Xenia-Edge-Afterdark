/**
 * Xenia : Xbox 360 Emulator Research Project
 * Released under the BSD license - see LICENSE in the root for details.
 */
#include "xenia/kernel/xstfs_device.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "xenia/base/mutex.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/kernel/xthread.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/native_profile_save_owner.h"
#include "xenia/kernel/xam/initial_profile_stfs_mount.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/devices/xcontent_devices/stfs_container_device.h"
#include "xenia/vfs/host_storage_errors.h"
#include "xenia/vfs/folder_content_package.h"

namespace xe::kernel {
namespace {
struct CreatePacket {
  X_ANSI_STRING name;
  xe::be<uint64_t> data_offset;
  xe::be<uint64_t> logical_geometry;
  xe::be<uint32_t> backing_handle;
  std::array<uint8_t, 36> descriptor;
  xe::be<uint32_t> work;
  xe::be<uint32_t> context_bytes;
  xe::be<uint32_t> device_output;
  xe::be<uint32_t> context_output;
  uint8_t pages, owner_option, content_nonzero, signature_class;
  xe::be<uint32_t> reserved;
};
static_assert(sizeof(CreatePacket) == 0x58);
static_assert(offsetof(CreatePacket, device_output) == 0x48);
static_assert(offsetof(CreatePacket, context_output) == 0x4C);

// Preserve physical reader errors through the existing bool parser API. A
// malformed parse with no provider failure remains an ordinary failed mount.
class StatusBacking final : public vfs::XContentReadBacking {
 public:
  StatusBacking(std::unique_ptr<vfs::XContentReadBacking> inner,
                std::shared_ptr<std::atomic<X_STATUS>> error)
      : XContentReadBacking(inner->extent()), inner_(std::move(inner)),
        error_(std::move(error)) {}
  auto GuestBackings() const ->
      std::optional<std::vector<filesystem::GuestHostBacking>> override {
    return inner_->GuestBackings();
  }
  bool supports_concurrent_io() const override {
    return inner_->supports_concurrent_io();
  }
  const vfs::Entry* package_entry() const override {
    return inner_->package_entry();
  }
 protected:
  X_STATUS ReadPartial(size_t offset, std::span<uint8_t> out,
                       size_t* count) const override {
    const auto status = inner_->ReadWithStatus(offset, out, count);
    if (status != X_STATUS_SUCCESS) { error_->store(status); }
    return status;
  }
 private:
  std::unique_ptr<vfs::XContentReadBacking> inner_;
  std::shared_ptr<std::atomic<X_STATUS>> error_;
};

bool ValidName(const std::string& name) {
  constexpr std::string_view prefix = "\\Device\\";
  if (!name.starts_with(prefix) || name.size() == prefix.size() ||
      name.size() > 255) { return false; }
  // One bounded device component. No aliases, nested mounts or host paths.
  return std::all_of(name.begin() + prefix.size(), name.end(), [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}
}  // namespace

XStfsDevice::XStfsDevice(KernelState& kernel, uint32_t context_size,
                         std::string name, std::array<uint8_t, 36> descriptor)
    : XObject(&kernel, Type::Device, true), context_size_(context_size),
      mount_name_(std::move(name)), descriptor_(descriptor) {
  // No handle is published or stashed into this opaque body. The initial host
  // object_ref remains alive while its temporary host-only table entry leaves.
  ReleaseHandle();
}

XStfsDevice::~XStfsDevice() {
  Dismount();
  if (context_) { memory()->SystemHeapFree(context_); }
}

bool XStfsDevice::AllocateBodyAndContext() {
  const uint32_t type = kernel_state()->GetKernelGuestGlobals() +
      offsetof(KernelGuestGlobals, IoDeviceObjectType);
  // Only opaque identity is needed by the recovered Ob/Io callers. No guessed
  // DEVICE_OBJECT driver fields or dispatcher signature are exposed.
  if (!CreateNativeNonDispatch(sizeof(uint32_t), type)) { return false; }
  context_ = memory()->SystemHeapAlloc(context_size_);
  if (!context_) { return false; }
  memory()->Zero(context_, context_size_);
  return true;
}

object_ref<XStfsDevice> XStfsDevice::Lookup(KernelState& kernel,
                                            uint32_t body) {
  auto object = kernel.object_table()->LookupAllocatedBody(body);
  auto* stfs = object ? dynamic_cast<XStfsDevice*>(object.get()) : nullptr;
  if (!stfs) { return {}; }
  stfs->Retain();
  return object_ref<XStfsDevice>(stfs);
}

void XStfsDevice::ReferencePointer() {
  std::lock_guard lock(state_mutex_);
  if (pointer_references_ != UINT64_MAX) { ++pointer_references_; }
}
void XStfsDevice::DereferencePointer() {
  std::lock_guard lock(state_mutex_);
  // The pre-publication rollback has no matching visible ObReference. Do not
  // invent an initial count or let an unmatched release free an opaque body.
  if (pointer_references_) { --pointer_references_; }
}
uint64_t XStfsDevice::pointer_references() const {
  std::lock_guard lock(state_mutex_);
  return pointer_references_;
}
bool XStfsDevice::retired() const {
  std::shared_ptr<vfs::Device> active; bool retired;
  {
    std::lock_guard lock(state_mutex_);
    retired = retired_ || dismounting_; active = active_device_.lock();
  }
  return retired || !active || active->namespace_retiring();
}
bool XStfsDevice::MatchesFolderBacking(const XFile& actual,
    const vfs::FolderContentPackage& package) const {
  std::shared_ptr<vfs::Device> active;
  std::shared_ptr<vfs::File> backing;
  std::shared_ptr<vfs::FolderContentPackage> folder;
  {
    std::lock_guard lock(state_mutex_);
    if (retired_ || dismounting_) { return false; }
    active = active_device_.lock(); backing = folder_backing_file_.lock();
    folder = folder_backend_.lock();
  }
  // Each retained value leaves outside the object metadata lock. Existing
  // active mount ownership prevents pointer ABA; paths and device numbers
  // alone cannot substitute for the original Create backing.
  return active && !active->namespace_retiring() && backing &&
      backing.get() == actual.file() && folder.get() == &package &&
      !package.retiring() && backing->folder_content_package() == folder &&
      backing->retained_device() && !backing->retained_device()->namespace_retiring();
}
std::shared_ptr<vfs::Device> XStfsDevice::CaptureMemberForOriginalUse(const XFile& file,
    const vfs::FolderContentPackage& package) const {
  if(!MatchesFolderBacking(file,package))return {};
  std::lock_guard held(state_mutex_);
  return !retired_ && !dismounting_?active_device_.lock():nullptr;
}
X_STATUS XStfsDevice::Control(uint32_t code, uint32_t output_address) const {
  if (global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  std::shared_ptr<vfs::Device> active;
  std::shared_ptr<vfs::FolderContentPackage> folder;
  bool retired;
  {
    std::lock_guard lock(state_mutex_);
    retired = retired_ || dismounting_; active = active_device_.lock();
    folder = folder_backend_.lock();
  }
  if (retired || !active || active->namespace_retiring()) { return kDisconnected; }
  if (!folder) {
    const auto* packed = dynamic_cast<const vfs::StfsContainerDevice*>(active.get());
    return !packed || packed->retired() ? kDisconnected : X_STATUS_INVALID_DEVICE_REQUEST;
  }
  if (folder->retiring()) { return kDisconnected; }
  // Only the real recovered output shape is admitted. Unknown sector/control
  // operations stay unsupported; ignored Control0/1 are not canned success.
  if (code > 4) { return X_STATUS_INVALID_DEVICE_REQUEST; }
  const uint32_t output_size=code==3?36:0;
  const uint32_t input_size=code==4?36:0;
  const uint32_t size=output_size+input_size;
  if (size && !util::GuestIoRangeValid(*memory(), output_address, size,output_size!=0)) {
    return X_STATUS_ACCESS_VIOLATION;
  }
  std::array<uint8_t, 36> owned{};
  if(input_size) {
    // Matching E60 passes its SAME36-byte descriptor as Control4 input after
    // the real native signer/write tail. Own it before waiting; never retain
    // a guest address or copy this input back as output.
    const auto copied=util::ReadGuestIoBuffer(*memory(),output_address,std::span(owned).first(input_size));
    if(XFAILED(copied))return copied;
  }
  uint32_t transferred = 0;
  X_STATUS status = X_STATUS_UNSUCCESSFUL;
  NativeProfileSaveOwner::ObserveControlEntry(kernel_state(),*this,code);
  const auto checkpoint=NativeProfileSaveOwner::CaptureControlCheckpoint(kernel_state(),*this,code);
  const auto invoked = kernel_state()->RunBlockingIo([&] {
    // Exact native canonical operations supply their source-issued backend
    // bracket on THIS carrier. Generic calls still execute the ordinary
    // backend and retain its real unsupported/failure outcome.
    status=checkpoint?checkpoint->RunOnOriginalIo(*folder,code,std::span(owned).first(size),&transferred):
        folder->Control(code,std::span(owned).first(size),&transferred);
  }, active->supports_concurrent_io() ? GuestScheduler::BlockingCallClass::kConcurrent
                                     : GuestScheduler::BlockingCallClass::kSerial);
  if (invoked != HostCallOutcome::kReturned) {
    status=HostCallFailureStatus(invoked);
    if(checkpoint)checkpoint->OriginalCarrierDidNotReturn(status);
  } else if (status==X_STATUS_SUCCESS) {
    if(transferred!=output_size)status=vfs::HostStorageError(std::make_error_code(std::errc::io_error));
    // This host copy owns detached bytes; no guest pointer survived the wait.
    else if(output_size)status=util::WriteGuestIoBuffer(*memory(),output_address,
        std::span<const uint8_t>(owned).first(output_size));
  }
  // Observe the ACTUAL returned kernel outcome, including short backend
  // control output, failed caller copy and unreturned IO. A backend-success
  // scalar before those duties is not a successful native descriptor receipt.
  if (code == 3 && status == X_STATUS_SUCCESS) {
    if (auto initial = std::dynamic_pointer_cast<xam::InitialProfileStfsMount>(folder)) {
      initial->ObserveControlReturn(*active, code, status);
    }
  }
  NativeProfileSaveOwner::ObserveControlReturn(kernel_state(),*this,code,status);
  return status;
}

X_STATUS XStfsDevice::SynchronousDeviceControl(uint32_t code,
    std::span<const uint8_t> input) const {
  if (global_critical_region::is_held_by_current_thread() ||
      !XThread::IsInThread()) { return X_STATUS_INVALID_DEVICE_REQUEST; }
  // Matching17559 PEC BEF8 supplies this original driver request. Other
  // device protocols are not known STFS callbacks and stay unsupported.
  if (code != 0x00092000) { return X_STATUS_INVALID_DEVICE_REQUEST; }
  if (input.size() != 8) { return X_STATUS_INVALID_PARAMETER; }
  const uint32_t callback = xe::load_and_swap<uint32_t>(input.data());
  const uint32_t callback_context = xe::load_and_swap<uint32_t>(input.data() + 4);
  if (!callback || (callback & 3) ||
      !util::GuestIoRangeValid(*memory(), callback, 4, false)) {
    return X_STATUS_ACCESS_VIOLATION;
  }
  auto* thread = XThread::GetCurrentThread();
  if (!thread || thread->kernel_state() != kernel_state() ||
      !thread->thread_state()) { return X_STATUS_INVALID_DEVICE_REQUEST; }
  std::shared_ptr<vfs::Device> active;
  {
    std::lock_guard held(state_mutex_);
    if (retired_ || dismounting_) { return kDisconnected; }
    active = active_device_.lock();
  }
  if (!active || active->namespace_retiring()) { return kDisconnected; }
  // The exact active mount owns the original backing/source for the entire
  // entered callback. No device/namespace mutex or GCRC spans guest code.
  // The existing same-thread Execute boundary supplies its real transport
  // return; inner Stfs controls and WriteFile still execute their own native
  // code and existing host IO carriers, with their actual statuses/counts.
  auto* context = thread->thread_state()->context();
  context->r[3] = callback_context;
  const bool returned = kernel_state()->processor()->Execute(
      thread->thread_state(), callback);
  return returned ? X_STATUS(uint32_t(context->r[3])) : X_STATUS_UNSUCCESSFUL;
}

X_STATUS XStfsDevice::Dismount() { return DismountImpl(false); }
X_STATUS XStfsDevice::DismountFromGuest() { return DismountImpl(true); }
X_STATUS XStfsDevice::DismountImpl(bool guest_requested) {
  std::shared_ptr<vfs::Device> active;
  std::shared_ptr<xam::InitialProfileStfsMount> initial;
  {
    std::lock_guard lock(state_mutex_);
    if (retired_ || dismounting_) { return kDisconnected; }
    dismounting_ = true;
    active = active_device_.lock();
    if (guest_requested && active) {
      initial = std::dynamic_pointer_cast<xam::InitialProfileStfsMount>(folder_backend_.lock());
    }
  }
  // The same closure handles native/HLE descendants. No raw Kernel callback
  // lives in a File/Device destructor, and no state mutex spans actual rundown.
  const auto status = active ? kernel_state()->RetireMountedDeviceTree(active)
                             : X_STATUS_SUCCESS;
  {
    std::lock_guard lock(state_mutex_);
    dismounting_ = false;
    if (XSUCCEEDED(status)) { retired_ = true; active_device_.reset(); }
  }
  if (initial) {
    initial->ObserveDismountReturn(*active, status);
  }
  // The first explicit dismount still acknowledges a body whose old mount
  // was already withdrawn/replaced. It never chooses the replacement by name.
  return status;
}

X_STATUS XStfsDevice::Create(KernelState& kernel, uint32_t address,
                              uint32_t size) {
  return CreateInternal(kernel, address, size, false);
}
X_STATUS XStfsDevice::CreateInternal(KernelState& kernel, uint32_t address,
    uint32_t size, bool retire_parent_before_commit,
    std::unique_ptr<vfs::Device>* replacement_before_commit) {
  if (size != sizeof(CreatePacket)) { return X_STATUS_INVALID_PARAMETER; }
  if (global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  auto& memory = *kernel.memory();
  CreatePacket packet{};
  auto status = util::ReadGuestIoBuffer(memory, address,
      {reinterpret_cast<uint8_t*>(&packet), sizeof(packet)});
  if (status != X_STATUS_SUCCESS) { return status; }
  const uint32_t output = address + offsetof(CreatePacket, device_output);
  if (!util::GuestIoRangeValid(memory, output, 8, true)) {
    return X_STATUS_ACCESS_VIOLATION;
  }
  if ((packet.signature_class != 1 && packet.signature_class != 2 &&
       packet.signature_class != 4) || packet.reserved ||
      packet.owner_option > 1 || packet.content_nonzero > 1 ||
      packet.pages < 5 || packet.pages > 64 ||
      !packet.context_bytes || packet.context_bytes > kMaximumContext ||
      packet.name.length > packet.name.maximum_length ||
      !packet.name.length || packet.name.length > 255) {
    return X_STATUS_INVALID_PARAMETER;
  }
  const uint32_t work_bytes = uint32_t(packet.pages) << 12;
  if (!util::GuestIoRangeValid(memory, packet.work, work_bytes, true)) {
    return X_STATUS_ACCESS_VIOLATION;
  }
  if (util::GuestIoRangesOverlap(memory, address, sizeof(packet),
                                  packet.work, work_bytes)) {
    return X_STATUS_INVALID_PARAMETER;
  }
  std::string name(packet.name.length, '\0');
  status = util::ReadGuestIoBuffer(memory, packet.name.pointer,
      {reinterpret_cast<uint8_t*>(name.data()), name.size()});
  if (status != X_STATUS_SUCCESS) { return status; }
  if (!ValidName(name)) { return X_STATUS_INVALID_PARAMETER; }

  auto file = kernel.object_table()->LookupObject<XFile>(packet.backing_handle);
  if (!file) { return X_STATUS_INVALID_HANDLE; }
  // An alias owner retains the exact XFile while exposing only its existing
  // public File getter. It never invokes File::Destroy independently.
  auto owner = std::make_shared<object_ref<XFile>>(std::move(file));
  std::shared_ptr<vfs::File> shared(owner, (*owner)->file());
  if (!shared) { return X_STATUS_INVALID_HANDLE; }
  auto parent = shared->retained_device();
  {
    auto lock = global_critical_region::AcquireDirect();
    if (!parent || parent.get() != (*owner)->device() || parent->namespace_retiring() ||
        kernel.file_system()->AcquireDevice(parent->mount_path()) != parent) {
      return kDisconnected;
    }
  }
  std::unique_ptr<vfs::Device> device;
  // This bounded source/header lease ends at function exit, outside GCRC and
  // before original PPC resumes. It is not retained by the mounted Device.
  std::unique_ptr<vfs::FolderContentPackage::MountAdmission> folder_admission;
  const auto folder = shared->folder_content_package();
  const auto read_error = std::make_shared<std::atomic<X_STATUS>>(X_STATUS_SUCCESS);
  const bool concurrent = shared->retained_device() &&
                          shared->retained_device()->supports_concurrent_io();
  const auto invoked = kernel.RunBlockingIo([&] {
    if (folder) {
      vfs::FolderContentPackage::MountRequest request;
      request.backing_handle = packet.backing_handle;
      request.data_offset = packet.data_offset;
      request.logical_geometry = packet.logical_geometry;
      request.context_bytes = packet.context_bytes;
      request.descriptor = packet.descriptor;
      request.owner_option = packet.owner_option;
      request.content_nonzero = packet.content_nonzero;
      request.signature_class = packet.signature_class;
      status = folder->PrepareMemberDevice(name, request, shared, device, folder_admission);
      if (status != X_STATUS_SUCCESS) { return; }
      const auto volume = parent->storage_volume();
      if (!device || !folder_admission || folder->retiring() || !volume ||
          !volume->available_cached() || !device->SetStorageVolume(volume) ||
          !device->RetainMountResource(owner) ||
          !kernel.file_system()->BindManagedFileRegistryForPreparation(*device) ||
          !device->Initialize()) {
        device.reset(); status = X_STATUS_UNSUCCESSFUL;
      }
      return;
    }
    if (packet.signature_class != 4) { status = X_STATUS_INVALID_PARAMETER; return; }
    auto backing = vfs::XContentReadBacking::FromSharedFile(shared, &status);
    if (!backing) { return; }
    auto checked = std::make_unique<StatusBacking>(std::move(backing), read_error);
    auto header = vfs::XContentContainerDevice::ReadContainerHeader(*checked);
    if (!header) {
      status = read_error->load() != X_STATUS_SUCCESS ? read_error->load()
                                               : X_STATUS_UNSUCCESSFUL;
      return;
    }
    const uint64_t header_size = header->content_header.header_size;
    const uint64_t rounded = (header_size + 0xFFF) & ~uint64_t(0xFFF);
    const uint64_t content = header->content_metadata.content_size;
    if (content > UINT64_MAX - 0xFFFFF) {
      status = X_STATUS_INVALID_PARAMETER;
      return;
    }
    const uint64_t logical = ((content ? content : 0xFFFFF000ull) +
                             0xFFFFFull) & ~uint64_t(0xFFFFF);
    if (header->content_header.magic != vfs::XContentPackageType::kPirs ||
        header->content_metadata.volume_type != vfs::XContentVolumeType::kStfs ||
        header_size < sizeof(vfs::XContentContainerHeader) ||
        rounded > checked->extent() || packet.data_offset != rounded ||
        packet.logical_geometry != logical ||
        packet.context_bytes != rounded + 0x192 ||
        packet.content_nonzero != (content != 0) ||
        std::memcmp(packet.descriptor.data(),
            &header->content_metadata.volume_descriptor.stfs, 36)) {
      status = X_STATUS_INVALID_PARAMETER;
      return;
    }
    auto packed = vfs::XContentContainerDevice::CreateContentDevice(name,
                                                              std::move(checked));
    if (packed) {
      static_cast<vfs::StfsContainerDevice*>(packed.get())->SetReadOnlyView();
    }
    if (!packed || !packed->Initialize()) {
      device.reset();
      status = read_error->load() != X_STATUS_SUCCESS ? read_error->load()
                                               : X_STATUS_UNSUCCESSFUL;
      return;
    }
    device = std::move(packed);
    status = X_STATUS_SUCCESS;
  }, concurrent ? GuestScheduler::BlockingCallClass::kConcurrent
                : GuestScheduler::BlockingCallClass::kSerial);
  if(invoked!=HostCallOutcome::kReturned)return HostCallFailureStatus(invoked);
  if (status != X_STATUS_SUCCESS) { return status; }

  auto stfs = object_ref<XStfsDevice>(new XStfsDevice(
      kernel, packet.context_bytes, name, packet.descriptor));
  stfs->backing_lifetime_ = owner;
  if (folder) { stfs->folder_backing_file_ = shared; }
  if (!stfs->AllocateBodyAndContext()) { return X_STATUS_NO_MEMORY; }
  std::unique_ptr<vfs::Device> prepared_device = std::move(device);
  std::error_code preparation_error;
  auto prepared = kernel.file_system()->PrepareDeviceRegistration(
      prepared_device, preparation_error, parent);
  if (!prepared) { return preparation_error ? vfs::HostStorageError(preparation_error) : kDisconnected; }
  if (retire_parent_before_commit) {
    status = kernel.RetireMountedDeviceTree(parent);
    if (XFAILED(status)) { return status; }
    if (replacement_before_commit) {
      if (!*replacement_before_commit) { return X_STATUS_INVALID_PARAMETER; }
      std::shared_ptr<vfs::Device> replacement;
      status = kernel.file_system()->RegisterDeviceExclusive(
          std::move(*replacement_before_commit), replacement);
      if (XFAILED(status)) { return status; }
    }
  }
  if (!kernel.KeepNativeStfsDevice(stfs)) {
    return X_STATUS_INSUFFICIENT_RESOURCES;
  }
  std::shared_ptr<vfs::Device> registered;
  status = kernel.file_system()->RegisterPreparedDeviceExclusive(*prepared, registered);
  if (status != X_STATUS_SUCCESS) {
    kernel.DiscardUnpublishedNativeStfsDevice(*stfs);
    return status;
  }
  {
    std::lock_guard lock(stfs->state_mutex_);
    stfs->active_device_ = registered;
    stfs->folder_backend_ = folder;
    stfs->retired_ = false;
  }
  const auto rollback_unpublished = [&] {
    // If retirement could not finish, the Kernel still owes rundown of this
    // backing. Keep its owner for the normal Kernel stop path.
    if (XSUCCEEDED(stfs->Dismount())) {
      kernel.DiscardUnpublishedNativeStfsDevice(*stfs);
    }
  };
  const auto* packed = dynamic_cast<const vfs::StfsContainerDevice*>(registered.get());
  if (registered->namespace_retiring() || (folder ? folder->retiring()
      : !packed || packed->retired())) {
    rollback_unpublished();
    return kDisconnected;
  }
  const std::array<xe::be<uint32_t>, 2> outputs{
      stfs->guest_object(), stfs->context_};
  const auto output_bytes = std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(outputs.data()), sizeof(outputs));
  status = folder_admission
      ? util::WriteGuestIoBuffer(memory, output, output_bytes, *folder_admission)
      : util::WriteGuestIoBuffer(memory, output, output_bytes);
  if (status != X_STATUS_SUCCESS) rollback_unpublished();
  return status;
}
}  // namespace xe::kernel
