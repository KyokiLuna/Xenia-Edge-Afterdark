/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include <array>
#include <cstring>
#include <string_view>

#include "third_party/catch/include/catch.hpp"
#include "xenia/kernel/native_content_storage_driver.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_module.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_private.h"
#include "xenia/memory.h"
#include "xenia/base/platform.h"

namespace xe::kernel::test {
TEST_CASE("Storage ordinals register their real one-argument trampolines",
          "[kernel][native_storage_exports][abi]") {
  Memory memory;
  REQUIRE(memory.Initialize());
  constexpr uint32_t output = 0x90022000;
  REQUIRE(memory.LookupHeap(output)->AllocFixed(
      output, 0x1000, 0x1000,
      kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  std::array<uint8_t, 24> original;
  original.fill(0xA5);
  std::memcpy(memory.TranslateVirtual(output), original.data(),
              original.size());
  cpu::ExportResolver resolver;
  xboxkrnl::RegisterStorageExports(&resolver, nullptr);
  xboxkrnl::XboxkrnlModule::RegisterExportTable(&resolver);
  const auto* registration = resolver.GetExportByOrdinal("xboxkrnl.exe", 0x20E);
  const auto* notification = resolver.GetExportByOrdinal("xboxkrnl.exe", 0x210);
  for (const auto* entry : {registration, notification}) {
    REQUIRE(entry);
    REQUIRE(entry->get_type() == cpu::Export::Type::kFunction);
    REQUIRE(entry->is_implemented());
    REQUIRE_FALSE(entry->tags & cpu::ExportTag::kStub);
    REQUIRE(entry->function_data.trampoline);
  }
  REQUIRE(std::string_view(registration->name) ==
          "DrvSetContentStorageCallback");
  REQUIRE(std::string_view(notification->name) ==
          "DrvGetContentStorageNotification");

  // An absent owned runtime must reject rather than register an arbitrary
  // callback or manufacture an empty success. Extra registers are not hidden
  // output arguments and must never be dereferenced or consumed.
  PPCContext context{};
  context.virtual_membase = memory.virtual_membase();
  context.r[3] = NativeContentStorageDriver::kNativeCallback;
  context.r[4] = 0xFEDCBA9876543210ull;
  context.r[5] = 0xFFFFFFFF;
  registration->function_data.trampoline(&context);
  REQUIRE(uint32_t(context.r[3]) == X_STATUS_NOT_SUPPORTED);
  REQUIRE(context.r[4] == 0xFEDCBA9876543210ull);

  for (const uint32_t pointer : {output, 0u, 0xFFFFFFFFu}) {
    context.r[3] = pointer;
    notification->function_data.trampoline(&context);
    REQUIRE(uint32_t(context.r[3]) == 0xC000009D);
    REQUIRE(context.r[4] == 0xFEDCBA9876543210ull);
    REQUIRE(std::memcmp(memory.TranslateVirtual(output), original.data(),
                        original.size()) == 0);
  }
}
}  // namespace xe::kernel::test

#if XE_PLATFORM_LINUX
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include "xenia/base/host_storage.h"
#include "xenia/base/mutex.h"
#include "xenia/base/platform.h"
#include "xenia/base/threading.h"
#include "xenia/emulator.h"
#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/testing/isolated_kernel_runtime_settings.h"
#include "xenia/kernel/xthread.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/virtual_file_system.h"

namespace xe::kernel {
namespace test {
class NativeContentStorageDriverTestAccess {
 public:
  static std::shared_ptr<void> StageOpaquePortableName(
      KernelState*, std::string_view root, X_HANDLE& handle, uint32_t& body,
      X_STATUS& result);
  static std::shared_ptr<NativeContentStorageDriver> HostOnlyOwner(
      KernelState*,std::shared_ptr<void>);
  static uint32_t AllocateHostPath(
      const std::shared_ptr<NativeContentStorageDriver>&,const std::string&);
  static std::shared_ptr<void> HoldConfigUse(
      const std::shared_ptr<NativeContentStorageDriver>&);
  static bool Retire(const std::shared_ptr<NativeContentStorageDriver>&,KernelState*);
  static std::shared_ptr<const NativeOpticalStorageProof> CaptureOptical(
      const std::shared_ptr<NativeContentStorageDriver>&,std::string_view);
  static bool OpticalCurrent(const std::shared_ptr<NativeContentStorageDriver>&,
      const NativeOpticalStorageProof&);
};
}  // namespace test
namespace test {
// Test-only access to the real producer on the actual nonconst Emulator.
// The public snapshot interface stays const; no generation/state is invented.
class NativeStorageTitleLifecycleTestAccess final {
 public:
  static uint64_t BeginPreparing(Emulator& emulator) {
    return emulator.title_execution_state_.BeginPreparing();
  }
  static bool CancelPreparing(Emulator& emulator,uint64_t generation) {
    return emulator.title_execution_state_.CancelPreparing(generation);
  }
};
namespace {
struct StorageLifetimeRoot {
  std::filesystem::path path;
  StorageLifetimeRoot(){
    static std::atomic<uint64_t> sequence{0};
    path=std::filesystem::temp_directory_path()/
        ("xenia-storage-stop-"+std::to_string(std::chrono::steady_clock::now()
          .time_since_epoch().count())+"-"+std::to_string(sequence.fetch_add(1)));
    REQUIRE(std::filesystem::create_directory(path));
  }
  ~StorageLifetimeRoot(){std::error_code error;std::filesystem::remove_all(path,error);}
};
}
TEST_CASE("Uninstalled storage host resources retire before an escaped owner outlives Kernel",
          "[kernel][native_storage_exports][storage_stop_lifetime][memory]") {
  // Real Kernel/Memory/native FD/host thread joins and production host path
  // allocation only. There is NO native Driver::Create/install/domain/Task,
  // no GPU object and no claim of SYSTEM or actual GPU-stop acceptance.
  IsolatedKernelRuntimeSettings settings;
  StorageLifetimeRoot root;
  for(const auto* leaf:{"content","cache","closure"})
    REQUIRE(std::filesystem::create_directory(root.path/leaf));
  auto make_runtime=[&]{
    auto value=std::make_unique<Emulator>("",root.path,root.path/"content",root.path/"cache");
    REQUIRE(value->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);
    return value;
  };
  auto emulator=make_runtime();
  auto* kernel=emulator->kernel_state();
  auto* memory=emulator->memory();
  REQUIRE(kernel);REQUIRE(memory);
  std::error_code error;
  auto native=filesystem::HostStorageRoot::Open(root.path/"closure",false,error);
  REQUIRE(native);REQUIRE_FALSE(error);
  std::weak_ptr<filesystem::HostStorageRoot> weak_native=native;
  auto owner=NativeContentStorageDriverTestAccess::HostOnlyOwner(kernel,native);
  native.reset();
  REQUIRE(owner);
  CHECK_FALSE(owner->AuthorizeCurrentCaller());
  CHECK_FALSE(NativeContentStorageDriver::Install(owner));
  const std::string path="\\Device\\StorageHostLifetime";
  const auto address=NativeContentStorageDriverTestAccess::AllocateHostPath(owner,path);
  REQUIRE(address);
  CHECK(NativeContentStorageDriverTestAccess::AllocateHostPath(owner,path)==address);
  CHECK(std::memcmp(memory->TranslateVirtual(address),path.c_str(),path.size()+1)==0);
  uint32_t allocation_size=0;
  REQUIRE(memory->LookupHeap(address)->QuerySize(address,&allocation_size));
  CHECK(allocation_size>0);
  const uint32_t output=memory->SystemHeapAlloc(24);REQUIRE(output);
  std::array<uint8_t,24> sentinel;sentinel.fill(0xA5);
  std::memcpy(memory->TranslateVirtual(output),sentinel.data(),sentinel.size());
  auto use=NativeContentStorageDriverTestAccess::HoldConfigUse(owner);REQUIRE(use);
  owner->BeginStop();REQUIRE(owner->Drain());
  // A real Kernel host dispatcher and scheduler CPU/IO stop, not a flag that
  // pretends native cleanup completed. Join actual OS tails after guest signals.
  std::shared_ptr<threading::Event> io_entered=
      threading::Event::CreateManualResetEvent(false);REQUIRE(io_entered);
  kernel->guest_scheduler()->PostHostCall([signal=io_entered]{signal->Set();},
      GuestScheduler::BlockingCallClass::kSerial);
  REQUIRE(threading::Wait(io_entered.get(),false,std::chrono::seconds(5))==
          threading::WaitResult::kSuccess);
  auto stopping_threads=kernel->object_table()->GetObjectsByType<XThread>(XObject::Type::Thread);
  kernel->ShutdownDispatchThread();
  kernel->guest_scheduler()->Shutdown();
  for(const auto& thread:stopping_threads){
    if(thread->thread())REQUIRE(threading::Wait(thread->thread(),false,
        std::chrono::seconds(5))==threading::WaitResult::kSuccess);
    REQUIRE_FALSE(thread->is_running());
  }
  CHECK_FALSE(NativeContentStorageDriverTestAccess::Retire(owner,kernel));
  CHECK_FALSE(weak_native.expired());
  REQUIRE(memory->LookupHeap(address)->QuerySize(address,&allocation_size));
  CHECK(allocation_size>0);
  use.reset(); // Actual Config-use tail must end outside metadata/GCRC locks.
  REQUIRE(NativeContentStorageDriverTestAccess::Retire(owner,kernel));
  CHECK(weak_native.expired());
  REQUIRE(memory->LookupHeap(address)->QuerySize(address,&allocation_size));
  CHECK(allocation_size==0);
  CHECK(NativeContentStorageDriverTestAccess::Retire(owner,kernel));
  CHECK_FALSE(owner->AuthorizeCurrentCaller());
  CHECK_FALSE(owner->SetCallback(NativeContentStorageDriver::kNativeCallback));
  CHECK(owner->GetNotification(output)==0xC000009D);
  CHECK(std::memcmp(memory->TranslateVirtual(output),sentinel.data(),sentinel.size())==0);
  CHECK_FALSE(NativeContentStorageDriver::Install(owner));
  memory->SystemHeapFree(output);
  stopping_threads.clear(); // Drop actual joined XThread/PCR holders while Kernel lives.
  emulator.reset();
  REQUIRE(KernelState::shared()==nullptr);
  // Keep the retired owner alive through actual same-data-root replacement.
  auto replacement=make_runtime();
  CHECK_FALSE(owner->AuthorizeCurrentCaller());
  CHECK(owner->GetNotification(output)==0xC000009D); // No old Memory lookup.
  owner->BeginStop();CHECK(owner->Drain());
  owner.reset(); // Late destructor cannot free old addresses or use old Kernel.
  CHECK(KernelState::shared()==replacement->kernel_state());
  replacement.reset();
}
TEST_CASE("Opaque named USB bodies keep exact name and reference rundown",
          "[kernel][native_storage_exports][portable_name][lifetime]") {
  IsolatedKernelRuntimeSettings settings;
  StorageLifetimeRoot root;
  for (const auto* leaf : {"content", "cache"}) {
    REQUIRE(std::filesystem::create_directory(root.path / leaf));
  }
  auto emulator = std::make_unique<Emulator>("", root.path, root.path / "content",
                                             root.path / "cache");
  REQUIRE(emulator->Setup(nullptr, nullptr, false, {}, {}, {}) == X_STATUS_SUCCESS);
  auto* kernel = emulator->kernel_state();
  auto* table = kernel->object_table();
  constexpr std::string_view name = R"(\Device\Mass0)";

  X_HANDLE old_handle = X_INVALID_HANDLE_VALUE;
  uint32_t old_body = 0;
  X_STATUS status = X_STATUS_UNSUCCESSFUL;
  auto original = NativeContentStorageDriverTestAccess::StageOpaquePortableName(
      kernel, name, old_handle, old_body, status);
  REQUIRE(original);
  CHECK(status == X_STATUS_SUCCESS);
  CHECK(table->IsNameMappedTo(name, old_handle));
  CHECK(XObject::is_handle_host_object(old_handle));

  X_HANDLE found = X_INVALID_HANDLE_VALUE;
  CHECK(table->GetObjectByName(name, &found) == X_STATUS_OBJECT_NAME_NOT_FOUND);
  CHECK(found == X_INVALID_HANDLE_VALUE);
  PPCContext host_context{};
  const auto refused = NativeContentStorageDriver::QueryPortableVolumeControl(
      *kernel, old_body, host_context);
  REQUIRE(refused);
  CHECK(*refused == X_STATUS_INVALID_DEVICE_REQUEST);
  CHECK_FALSE(NativeContentStorageDriver::QueryPortableVolumeControl(
      *kernel, 0, host_context));

  X_HANDLE unused_handle = X_INVALID_HANDLE_VALUE;
  uint32_t unused_body = 0;
  CHECK_FALSE(NativeContentStorageDriverTestAccess::StageOpaquePortableName(
      kernel, name, unused_handle, unused_body, status));
  CHECK(status == X_STATUS_OBJECT_NAME_COLLISION);
  CHECK(table->IsNameMappedTo(name, old_handle));

  // This is an actual ordinary counted reference, outside the private
  // native call path. It proves owner retirement and final reference release.
  REQUIRE(table->RetainHandle(old_handle) == X_STATUS_SUCCESS);
  original.reset();
  CHECK_FALSE(table->IsNameMappedTo(name, old_handle));
  REQUIRE(table->LookupAllocatedBody(old_body));

  X_HANDLE next_handle = X_INVALID_HANDLE_VALUE;
  uint32_t next_body = 0;
  auto replacement = NativeContentStorageDriverTestAccess::StageOpaquePortableName(
      kernel, name, next_handle, next_body, status);
  REQUIRE(replacement);
  REQUIRE(next_handle != old_handle);
  REQUIRE(next_body != old_body);
  CHECK(table->IsNameMappedTo(name, next_handle));
  REQUIRE(table->ReleaseHandle(old_handle) == X_STATUS_SUCCESS);
  CHECK_FALSE(table->LookupAllocatedBody(old_body));
  CHECK(table->IsNameMappedTo(name, next_handle));
  replacement.reset();
  CHECK_FALSE(table->LookupAllocatedBody(next_body));
  CHECK_FALSE(table->IsNameMappedTo(name, next_handle));
}

TEST_CASE("Native optical metadata follows the actual registered mount control block and live title generation without pinning backing",
          "[kernel][native_storage_exports][optical][generation][lifetime]") {
  // Real VFS/Kernel/Memory-backed folder fixture for the typed optical role.
  // Test access deliberately bypasses native producer admission: no native
  // driver install, EA08/E918 call, generated ID, DVD or playback is claimed.
  IsolatedKernelRuntimeSettings settings;
  StorageLifetimeRoot root;
  for(const auto* leaf:{"content","cache","optical"})
    REQUIRE(std::filesystem::create_directory(root.path/leaf));
  auto emulator=std::make_unique<Emulator>("",root.path,root.path/"content",root.path/"cache");
  REQUIRE(emulator->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);
  auto* kernel=emulator->kernel_state();REQUIRE(kernel);
  auto* fs=emulator->file_system();REQUIRE(fs);
  auto owner=NativeContentStorageDriverTestAccess::HostOnlyOwner(kernel,{});REQUIRE(owner);
  const auto generation=NativeStorageTitleLifecycleTestAccess::BeginPreparing(*emulator);REQUIRE(generation);
  kernel->title_mount_path_="\\Device\\Cdrom0";
  const auto volume=filesystem::ConsoleStorageVolume::OpticalMedia();
  const auto mount=[&]{
    std::error_code error;
    auto storage=filesystem::HostStorageRoot::Open(root.path/"optical",true,error);
    REQUIRE(storage);REQUIRE_FALSE(error);
    auto device=std::make_unique<vfs::HostPathDevice>("\\Device\\Cdrom0",storage->path(),true,
        false,"FATX",storage);
    REQUIRE(device->SetStorageVolume(volume));REQUIRE(device->Initialize());
    std::shared_ptr<vfs::Device> registered;
    REQUIRE(fs->RegisterDeviceExclusive(std::move(device),registered)==X_STATUS_SUCCESS);
    return registered;
  };
  auto original=mount();std::weak_ptr<vfs::Device> old_device=original;
  const auto proof=NativeContentStorageDriverTestAccess::CaptureOptical(owner,"\\Device\\CdRom0");
  REQUIRE(proof);CHECK(proof->volume()==volume);CHECK(proof->title_generation()==generation);
  CHECK(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*proof));
  REQUIRE(fs->UnregisterDevice(original->mount_path(),original.get()));original.reset();
  CHECK(old_device.expired()); // the proof owns no Device/root/FD
  CHECK_FALSE(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*proof));
  auto replacement=mount();
  // Deliberately reuse the SAME logical optical volume metadata and spelling:
  // a different actual Device/control block must still reject the old proof.
  CHECK_FALSE(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*proof));
  const auto current=NativeContentStorageDriverTestAccess::CaptureOptical(owner,"\\Device\\CdRom0");
  REQUIRE(current);CHECK(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*current));
  REQUIRE(NativeStorageTitleLifecycleTestAccess::CancelPreparing(*emulator,generation));
  CHECK_FALSE(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*current));
  CHECK_FALSE(NativeContentStorageDriverTestAccess::CaptureOptical(owner,"\\Device\\CdRom0"));
  const auto next=NativeStorageTitleLifecycleTestAccess::BeginPreparing(*emulator);REQUIRE(next>generation);
  CHECK_FALSE(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*current));
  REQUIRE(NativeStorageTitleLifecycleTestAccess::CancelPreparing(*emulator,next));
  REQUIRE(fs->UnregisterDevice(replacement->mount_path(),replacement.get()));replacement.reset();
  kernel->title_mount_path_.clear();
  owner->BeginStop();REQUIRE(owner->Drain());
  auto threads=kernel->object_table()->GetObjectsByType<XThread>(XObject::Type::Thread);
  kernel->ShutdownDispatchThread();kernel->guest_scheduler()->Shutdown();
  for(const auto& thread:threads) {
    if(thread->thread())REQUIRE(threading::Wait(thread->thread(),false,std::chrono::seconds(5))==threading::WaitResult::kSuccess);
    REQUIRE_FALSE(thread->is_running());
  }
  REQUIRE(NativeContentStorageDriverTestAccess::Retire(owner,kernel));threads.clear();
  emulator.reset();CHECK_FALSE(NativeContentStorageDriverTestAccess::OpticalCurrent(owner,*current));
}

}  // namespace test
}  // namespace xe::kernel
#endif
