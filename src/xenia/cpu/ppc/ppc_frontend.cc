/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/ppc/ppc_frontend.h"

#include <iterator>
#include <type_traits>
#include "xenia/kernel/native_avatar_service.h"
#include "xenia/kernel/native_profile_identity_owner.h"
#include "xenia/kernel/native_profile_creation_worker.h"
#include "xenia/kernel/native_system_graphics_transport.h"
#include "xenia/kernel/xthread.h"
#include "xenia/kernel/native_profile_save_owner.h"
#include "xenia/kernel/native_profile_settings_hooks.h"
#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_xmsg_provenance.h"
#include "xenia/kernel/native_media_service.h"
#include "xenia/kernel/native_content_resolve.h"

#include "xenia/base/atomic.h"
#include "xenia/base/logging.h"
#include "xenia/base/mutex.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_emit.h"
#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/ppc/ppc_translator.h"
#include "xenia/cpu/processor.h"

namespace xe {
namespace cpu {
namespace ppc {

void InitializeIfNeeded();
void CleanupOnShutdown();

void InitializeIfNeeded() {
  static bool has_initialized = false;
  if (has_initialized) {
    return;
  }
  has_initialized = true;

  RegisterEmitCategoryAltivec();
  RegisterEmitCategoryALU();
  RegisterEmitCategoryControl();
  RegisterEmitCategoryFPU();
  RegisterEmitCategoryMemory();

  atexit(CleanupOnShutdown);
}

void CleanupOnShutdown() {}

PPCFrontend::PPCFrontend(Processor* processor) : processor_(processor) {
  InitializeIfNeeded();
}

PPCFrontend::~PPCFrontend() {
  // Force cleanup now before we deinit.
  translator_pool_.Reset();
}

// Checks the state of the global lock and sets scratch to the current MSR
// value.
void CheckGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  std::lock_guard<global_mutex_type> lock(*global_mutex);
  ppc_context->scratch = *global_lock_count ? 0 : 0x8000;
}

// Enters the global lock. Safe to recursion.
void EnterGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  global_mutex->lock();
  xe::atomic_inc(global_lock_count);
}

// Leaves the global lock. Safe to recursion.
void LeaveGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  auto new_lock_count = xe::atomic_dec(global_lock_count);
  assert_true(new_lock_count >= 0);
  global_mutex->unlock();
}

// Each frame stores the caller's sp at [sp] and its return address 8 bytes
// below that.
static std::string GuestBacktrace(PPCContext* ppc_context) {
  auto readable = [&](uint32_t address) {
    if (address < 0x1000 || address >= 0xFFFFF000 || (address & 3)) {
      return false;
    }
    auto* heap = ppc_context->processor->memory()->LookupHeap(address);
    uint32_t protect = 0;
    return heap && heap->QueryProtect(address, &protect) &&
           (protect & kMemoryProtectRead);
  };
  auto load = [&](uint32_t address) {
    return xe::load_and_swap<uint32_t>(
        ppc_context->TranslateVirtual<uint8_t*>(address));
  };

  std::string out;
  uint32_t sp = uint32_t(ppc_context->r[1]);
  for (int depth = 0; depth < 16; ++depth) {
    if (!readable(sp)) {
      break;
    }
    const uint32_t next_sp = load(sp);
    if (next_sp <= sp || !readable(next_sp - 8)) {
      break;
    }
    out += fmt::format(" {:08X}", load(next_sp - 8));
    sp = next_sp;
  }
  return out;
}

void LogLrHandler(PPCContext* ppc_context, void* arg0, void* arg1) {
  const int32_t gpr = cvars::log_lr_condition_gpr;
  if (gpr >= 0 &&
      (gpr > 31 || ppc_context->r[gpr] != cvars::log_lr_condition_value)) {
    return;
  }
  XELOGI(
      "log_lr_at_instruction: lr={:08X} r3={:X} r4={:X} r5={:X} r6={:X} "
      "r7={:X} r8={:X} backtrace:{}",
      uint32_t(ppc_context->lr), ppc_context->r[3], ppc_context->r[4],
      ppc_context->r[5], ppc_context->r[6], ppc_context->r[7],
      ppc_context->r[8], GuestBacktrace(ppc_context));
}

void SyscallHandler(PPCContext* ppc_context, void* arg0, void* arg1) {
  if (auto hook = ppc_context->processor->syscall_hook();
      hook && hook(ppc_context)) {
    return;
  }
  uint64_t syscall_number = ppc_context->r[0];
  switch (syscall_number) {
    default:
      assert_unhandled_case(syscall_number);
      XELOGE("Unhandled syscall {}!", syscall_number);
      break;
#pragma warning(suppress : 4065)
  }
}

static void NativeAvatarCompletionPublication(PPCContext* c,void*,void*){
  xe::kernel::NativeAvatarService::BeforeCompletionPublication(c);
  xe::kernel::NativeProfileIdentityOwner::BeforeCompletionPublication(c);
}
static void NativeIdentityRenderIterationEnd(PPCContext* c,void*,void*){
  xe::kernel::NativeProfileIdentityOwner::ObserveRenderIterationEnd(c);
  if (xe::kernel::XThread::IsInThread()) {
    auto* thread = xe::kernel::XThread::GetCurrentThread();
    if (thread && thread->thread_state()->context() == c) {
      if (const auto transport =
              xe::kernel::NativeSystemGraphicsTransport::Lookup(c->kernel_state)) {
        transport->EndDrawIteration(*thread);
      }
    }
  }
}
static void NativeIdentityTaskDiagnostic(PPCContext* c,void* site,void*) {
  xe::kernel::NativeProfileIdentityOwner::ObserveTaskDiagnosticInstruction(
      c,static_cast<uint32_t>(reinterpret_cast<uintptr_t>(site)));
}
static void NativeIdentityTaskExecution(PPCContext* c,void* site,void*) {
  const auto index = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(site));
  if (index == 3) xe::kernel::NativeXmsgProvenance::ObserveDashCallbackReturn(c);
  xe::kernel::NativeProfileIdentityOwner::ObserveTaskExecutionInstruction(c,index);
}
static void NativeIdentityImageObservation(PPCContext* c,void* site,void*) {
  xe::kernel::NativeProfileIdentityOwner::ObserveImageInstruction(
      c,static_cast<uint32_t>(reinterpret_cast<uintptr_t>(site)));
}
static void NativeXmsgInstruction(PPCContext* c,void*,void*) {
  xe::kernel::NativeXmsgProvenance::ObserveInstruction(c,0x816A2A1C);
}
static void NativeAvatarMipJob(PPCContext* c, void* address, void*) {
  xe::kernel::NativeAvatarService::ObserveMipJobInstruction(
      c, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(address)));
}
static void NativeAvatarCacheInstruction(PPCContext* c, void* address, void*) {
  xe::kernel::NativeAvatarService::ObserveCacheInstruction(
      c, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(address)));
}
static void SelectNativeAvatarSettings(PPCContext* c, void*, void*) {
  c->scratch = kernel::NativeProfileSaveOwner::SelectNativeAvatarSettings(c);
}
static void NativeProfileSettingsInstruction(PPCContext* c, void*, void*) {
  const auto address = static_cast<uint32_t>(c->scratch);
  if (address == kernel::kNativeSettingsProducer) {
    kernel::NativeProfileSaveOwner::ObserveSettingsProducer(c);
  } else {
    kernel::NativeProfileSaveOwner::ObserveSettingsInstruction(c, address);
  }
}
static void NativeDashXmsgTerminal(PPCContext* c,void* address,void*) {
  xe::kernel::NativeXmsgProvenance::ObserveDashTerminalInstruction(
      c,static_cast<uint32_t>(reinterpret_cast<uintptr_t>(address)));
}
static void NativeMediaDashRead(PPCContext* c, void* cut, void*) {
  xe::kernel::NativeMediaService::ObserveDashTitleReadInstruction(
      c, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cut)));
}
static void NativeMediaStockVideo(PPCContext* c, void* cut, void*) {
  xe::kernel::NativeMediaService::ObserveStockVideoInstruction(
      c, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cut)));
}
static void NativeMediaDashReturn(PPCContext* c,void* cut,void*) {
  xe::kernel::NativeMediaService::ObserveImportedProviderReturn(
      c,static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cut)));
}
static void NativeMediaProviderReturn(PPCContext* c, void*, void*) {
  xe::kernel::NativeMediaService::ObserveImportedProviderReturn(
      c, static_cast<uint32_t>(c->scratch));
}
static void NativeContentResolveProducer(PPCContext* c,void*,void*) {
  using Content = xe::kernel::NativeContentResolve;
  switch (c->scratch) {
    case Content::kProducerInstruction:
      Content::ObserveProducerInstruction(c, Content::kProducerInstruction);
      break;
    case Content::kTransferRequestEx:
      Content::ObserveTransferProducer(c);
      break;
    case Content::kTransferMetadataCall:
      c->scratch = Content::ReadFolderTransferMetadata(c);
      break;
    case Content::kTransferExpansionReturn:
      Content::ObserveTransferExpansionReturn(c);
      break;
    case Content::kTransferPolicy:
      c->scratch = Content::ExecuteTransferAtPolicy(c);
      break;
    case Content::kTransferWorkerLink:
      Content::ObserveTransferWorkerReturn(c);
      break;
  }
}
static void NativeProfileStorageReturn(PPCContext* c, void*, void*) {
  xe::kernel::NativeProfileCreationWorker::FinishOriginalStorage(c);
}
static void NativeProfileStatusFree(PPCContext* c, void*, void*) {
  xe::kernel::NativeProfileCreationWorker::BeforeStatusFree(c);
}
bool PPCFrontend::Initialize() {
  void* arg0 = reinterpret_cast<void*>(&xe::global_critical_region::mutex());
  void* arg1 = reinterpret_cast<void*>(&builtins_.global_lock_count);
  builtins_.check_global_lock =
      processor_->DefineBuiltin("CheckGlobalLock", CheckGlobalLock, arg0, arg1);
  builtins_.enter_global_lock =
      processor_->DefineBuiltin("EnterGlobalLock", EnterGlobalLock, arg0, arg1);
  builtins_.leave_global_lock =
      processor_->DefineBuiltin("LeaveGlobalLock", LeaveGlobalLock, arg0, arg1);
  builtins_.syscall_handler = processor_->DefineBuiltin(
      "SyscallHandler", SyscallHandler, nullptr, nullptr);
  builtins_.log_lr_handler =
      processor_->DefineBuiltin("LogLr", LogLrHandler, nullptr, nullptr);
  builtins_.native_avatar_completion_publication=processor_->DefineBuiltin(
      "NativeAvatarCompletionPublication",NativeAvatarCompletionPublication,nullptr,nullptr);
  builtins_.native_identity_render_iteration_end=processor_->DefineBuiltin(
      "NativeIdentityRenderIterationEnd",NativeIdentityRenderIterationEnd,nullptr,nullptr);
  constexpr const char* names[12]={
    "NativeTaskOperand0","NativeTaskOperand1","NativeTaskOperand2","NativeTaskOperand3",
    "NativeTaskOperand4","NativeTaskOperand5","NativeTaskOperand6","NativeTaskOperand7",
    "NativeTaskOperand8","NativeTaskOperand9","NativeTaskOperand10","NativeTaskOperand11"};
  for(uintptr_t i=0;i<12;++i)builtins_.native_identity_task_diagnostic[i]=processor_->DefineBuiltin(
      names[i],NativeIdentityTaskDiagnostic,reinterpret_cast<void*>(i),nullptr);
  constexpr const char* execution_names[]={
    "NativeTaskExecution0","NativeTaskExecution1","NativeTaskExecution2",
    "NativeTaskExecution3","NativeTaskExecution4","NativeTaskExecution5",
    "NativeTaskExecution6","NativeTaskExecution7","NativeTaskExecution8",
    "NativeTaskExecution9"};
  static_assert(std::size(execution_names)==
      xe::kernel::NativeProfileIdentityOwner::kTaskExecutionSites.size());
  static_assert(std::size(execution_names)==
      std::extent_v<decltype(PPCBuiltins::native_identity_task_execution)>);
  for(uintptr_t i=0;i<std::size(execution_names);++i)builtins_.native_identity_task_execution[i]=processor_->DefineBuiltin(
      execution_names[i],NativeIdentityTaskExecution,reinterpret_cast<void*>(i),nullptr);
  constexpr const char* image_names[] = {
    "NativeImageOperand0",
    "NativeImageOperand1",
    "NativeImageOperand2",
    "NativeImageOperand3",
    "NativeImageOperand4",
    "NativeImageOperand5",
    "NativeImageOperand6",
    "NativeImageOperand7",
    "NativeImageOperand8",
    "NativeImageOperand9",
    "NativeImageOperand10",
    "NativeImageOperand11",
    "NativeImageOperand12",
    "NativeImageOperand13",
    "NativeImageOperand14",
    "NativeImageOperand15",
    "NativeImageOperand16",
    "NativeTileRequest",
    "NativeTileRead",
    "NativeTileReadReturn"};
  static_assert(std::size(image_names) ==
                xe::kernel::NativeProfileIdentityOwner::kImageObservationSites.size());
  static_assert(std::size(image_names) ==
                std::extent_v<decltype(PPCBuiltins::native_identity_image_observation)>);
  for(uintptr_t i=0;i<std::size(image_names);++i)builtins_.native_identity_image_observation[i]=processor_->DefineBuiltin(
      image_names[i],NativeIdentityImageObservation,reinterpret_cast<void*>(i),nullptr);
  builtins_.native_xmsg_instruction=processor_->DefineBuiltin(
      "NativeXmsgProviderOperands",NativeXmsgInstruction,nullptr,nullptr);
  constexpr const char* cache_names[]{"NativeAvatarCacheOpen", "NativeAvatarCacheClose",
      "NativeAvatarCacheOpenDispatch", "NativeAvatarCacheCloseDispatch",
      "NativeAvatarCacheMountReused", "NativeAvatarCacheContextRetained",
      "NativeAvatarCacheRawCloseReturned"};
  constexpr auto cache_sites = xe::kernel::NativeAvatarService::kCacheInstructions;
  static_assert(std::size(cache_names) == cache_sites.size());
  static_assert(std::size(cache_names) ==
                std::extent_v<decltype(PPCBuiltins::native_avatar_cache)>);
  for (size_t i = 0; i < cache_sites.size(); ++i) {
    builtins_.native_avatar_cache[i] = processor_->DefineBuiltin(cache_names[i],
        NativeAvatarCacheInstruction, reinterpret_cast<void*>(uintptr_t(cache_sites[i].address)), nullptr);
  }
  constexpr auto mip_sites = xe::kernel::NativeAvatarService::kMipJobSites;
  static_assert(mip_sites.size() == std::extent_v<decltype(PPCBuiltins::native_avatar_mip_job)>);
  for (size_t i = 0; i < mip_sites.size(); ++i) {
    builtins_.native_avatar_mip_job[i] = processor_->DefineBuiltin(
        "NativeAvatarMipJob", NativeAvatarMipJob,
        reinterpret_cast<void*>(uintptr_t(mip_sites[i].address)), nullptr);
  }
  const auto dash_terminal=xe::kernel::NativeXmsgProvenance::DashTerminalSites();
  static_assert(std::extent_v<decltype(builtins_.native_xmsg_dash_terminal)> ==
      xe::kernel::NativeXmsgProvenance::kDashTerminalSiteCount);
  for(size_t i=0;i<dash_terminal.size();++i)
    builtins_.native_xmsg_dash_terminal[i]=processor_->DefineBuiltin(
        "NativeDashXmsgTerminal",NativeDashXmsgTerminal,
        reinterpret_cast<void*>(uintptr_t(dash_terminal[i].address)),nullptr);
  builtins_.native_media_dash_return[0]=processor_->DefineBuiltin(
      "NativeMediaDashRowReturn",NativeMediaDashReturn,reinterpret_cast<void*>(0x818631C4),nullptr);
  builtins_.native_media_dash_return[1]=processor_->DefineBuiltin(
      "NativeMediaProviderReturn", NativeMediaProviderReturn, nullptr, nullptr);
  const auto& dash_read = xe::kernel::NativeMediaTitleReadOrdinal::kCuts;
  static_assert(std::size(dash_read) == std::extent_v<decltype(builtins_.native_media_dash_read)>);
  if (xe::kernel::NativeXmsgProvenance::kDashTitleReadOwnsRetirement) {
    for (size_t i = 0; i < std::size(dash_read); ++i) {
      builtins_.native_media_dash_read[i] = processor_->DefineBuiltin(
          "NativeMediaDashReadObservation", NativeMediaDashRead,
          reinterpret_cast<void*>(uintptr_t(dash_read[i].address)), nullptr);
    }
  }
  using Media = xe::kernel::NativeMediaService;
  static_assert(std::size(Media::kStockVideoSites) ==
                std::extent_v<decltype(builtins_.native_media_stock_video)>);
  if constexpr (Media::kEnableStockDashVideoOpen) {
    for (size_t i = 0; i < std::size(Media::kStockVideoSites); ++i) {
      builtins_.native_media_stock_video[i] = processor_->DefineBuiltin(
          "NativeMediaStockVideo", NativeMediaStockVideo,
          reinterpret_cast<void*>(uintptr_t(Media::kStockVideoSites[i].address)), nullptr);
    }
  }
  builtins_.native_profile_storage_return = processor_->DefineBuiltin(
      "NativeProfileStorageReturn", NativeProfileStorageReturn, nullptr, nullptr);
  builtins_.native_profile_status_free = processor_->DefineBuiltin(
      "NativeProfileStatusFree", NativeProfileStatusFree, nullptr, nullptr);
  builtins_.native_content_resolve_producer=processor_->DefineBuiltin(
      "NativeContentResolveProducer",NativeContentResolveProducer,nullptr,nullptr);
  builtins_.select_native_avatar_settings = processor_->DefineBuiltin(
      "SelectNativeAvatarSettings", SelectNativeAvatarSettings, nullptr,
      nullptr);
  builtins_.native_profile_settings_instruction = processor_->DefineBuiltin(
      "NativeProfileSettingsInstruction", NativeProfileSettingsInstruction,
      nullptr, nullptr);
  return true;
}

bool PPCFrontend::DeclareFunction(GuestFunction* function) {
  // chrispy: make sure we aren't declaring a function that is actually padding
  // data, this will mess up PPCScanner and is hard to debug wow, this halo
  // reach actually has branches into 0 opcodes, look into further
  // xenia_assert(*reinterpret_cast<const uint32_t*>(
  //                  this->memory()->TranslateVirtual(function->address())) !=
  //                  0);
  //  Could scan or something here.
  //  Could also check to see if it's a well-known function type and classify
  //  for later.
  //  Could also kick off a precompiler, since we know it's likely the function
  //  will be demanded soon.
  return true;
}

bool PPCFrontend::DefineFunction(GuestFunction* function,
                                 uint32_t debug_info_flags) {
  auto translator = translator_pool_.Allocate(this);
  bool result = translator->Translate(function, debug_info_flags);
  translator->Reset();
  translator_pool_.Release(translator);
  return result;
}

}  // namespace ppc
}  // namespace cpu
}  // namespace xe
