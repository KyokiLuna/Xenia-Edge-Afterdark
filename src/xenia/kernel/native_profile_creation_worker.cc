/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_profile_creation_worker.h"

#include <array>
#include <cstring>

#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/clock.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/native_profile_identity_owner.h"
#include "xenia/kernel/native_profile_identity_wake_owner.h"
#include "xenia/kernel/native_system_ui_service.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/xam/initial_profile_stfs_mount.h"
#include "xenia/kernel/xam/local_profile_initial_recipe.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_error.h"
#include "xenia/kernel/xthread.h"
#include "xenia/vfs/host_storage_errors.h"

namespace xe::kernel {
namespace {
using Task = NativeProfileIdentityOwner::TaskExecutionObservation;
using identity_detail::DwordIs;
constexpr uint32_t kPacketBytes = 0xAC0;
constexpr uint32_t kPaymentInfoBytes = 0x8F0;
constexpr uint32_t kCallbackFrame = 0xA0;
constexpr uint32_t kAccountFrame = 0x790;
constexpr uint32_t kCreateFileWrapperFrame = 0xC0;
constexpr uint32_t kRawOpenReturn = 0x81686EE4;
constexpr uint32_t kRawConstructorFrame = 0x1640;
constexpr uint32_t kRawConstructorCallerReturn = 0x81687A78;
constexpr uint32_t kAccountOpenReturn = 0x8171C094;
constexpr uint32_t kAccountCallerReturn = 0x81686BE0;

std::optional<uint32_t> Address(uint64_t reg) {
  const auto address = uint32_t(reg);
  // Native lis/addi and lwz can leave the same address sign- or zero-extended.
  if (!address || !DwordIs(reg, address)) {
    return {};
  }
  return address;
}

XThread *ActualThread(const cpu::ppc::PPCContext &c) {
  if (!c.kernel_state || !XThread::IsInThread()) {
    return nullptr;
  }
  auto *thread = XThread::GetCurrentThread();
  if (!thread || thread->kernel_state() != c.kernel_state ||
      c.processor != c.kernel_state->processor() ||
      c.thread_state != thread->thread_state() ||
      c.thread_state->context() != &c || !DwordIs(c.r[13], thread->pcr_ptr()) ||
      !Address(c.r[1]) || (c.r[1] & 15)) {
    return nullptr;
  }
  return thread;
}

std::optional<uint32_t> ReadWord(Memory &memory, uint32_t address) {
  std::array<uint8_t, 4> bytes;
  if (XFAILED(util::ReadGuestIoBuffer(memory, address, bytes))) {
    return {};
  }
  return xe::load_and_swap<uint32_t>(bytes.data());
}

// Validate the bounded code family once at worker admission. Each later IO
// uses the owned module lease and the exact original stack/return boundary.
bool VerifiedWorkerCode(KernelState &kernel, const UserModule &module) {
  struct Body {
    uint32_t address, bytes;
    const char *hash;
  };
  static constexpr Body bodies[] = {
      {0x816DC2B0, 436,
       "3e3cb0b6655cb882632fd9c703a26349278f794ad1a763e2e41196c6fc2dc6f3"},
      {0x81686978, 1004,
       "ba4f86736464a0550eb26db5b102a81b1279cc8bee24cf31d245eefb3afbdf3c"},
      {0x81686DA0, 1660,
       "f5a132cac9711efc2f16f48fc3bcf30521b6105c5331ba5efd6e10f8b47edcaa"},
  };
  std::array<uint8_t, 1660> code;
  constexpr char hex[] = "0123456789abcdef";
  for (const auto &body : bodies) {
    if (kernel.GetUserModuleForAddress(body.address).get() != &module ||
        kernel.GetUserModuleForAddress(body.address + body.bytes - 1).get() !=
            &module ||
        XFAILED(util::ReadGuestIoBuffer(*kernel.memory(), body.address,
                                        std::span(code).first(body.bytes)))) {
      return false;
    }
    std::array<uint8_t, 32> digest;
    mbedtls_sha256(code.data(), body.bytes, digest.data(), 0);
    for (size_t i = 0; i < digest.size(); ++i) {
      if (body.hash[2 * i] != hex[digest[i] >> 4] ||
          body.hash[2 * i + 1] != hex[digest[i] & 15]) {
        return false;
      }
    }
  }
  return true;
}

// The original readiness leaf reads Task+0x10 three times. An invalid
// destination must leave the result alive even when the Task is terminal.
uint32_t StatusWithInvalidDestination(Memory &memory, uint32_t packet) {
  auto tagged = ReadWord(memory, packet + 0xAB8);
  if (!tagged || !(*tagged & 1)) {
    return X_E_INVALIDARG;
  }
  const auto task = *tagged & ~1u;
  if (task > UINT32_MAX - 0x10) {
    return X_E_INVALIDARG;
  }
  const auto state = ReadWord(memory, task + 0x10);
  if (!state || *state == 2 || *state == 0x40) {
    return X_E_INVALIDARG;
  }
  return *state ? 0x8000000Au : 1u;
}

bool MatchesTask(void *actual_context, const Task &expected) {
  const auto task = NativeProfileIdentityOwner::CurrentTaskExecution(
      actual_context, expected.task);
  return task && task->birth_generation == expected.birth_generation &&
         task->invocation == expected.invocation &&
         task->module_generation == expected.module_generation &&
         task->argument == expected.argument &&
         task->callback == expected.callback;
}
} // namespace

struct NativeProfileCreationWorker::Operation {
  uint64_t xuid = 0;
  uint32_t stack = 0;
  Task task;
  std::shared_ptr<Result> result;
  object_ref<UserModule> module;
  std::shared_ptr<KernelState::UserModuleExecutionLease> module_lease;
  std::shared_ptr<xam::ContentManager::NativeInitialProfileCreation> package;
  xam::ContentSourceState source;
  bool raw_admitted = false;
};

struct NativeProfileCreationWorker::Result {
  uint32_t device = 0, output = 0, packet = 0;
  XThread *consumer = nullptr;
  std::shared_ptr<const NativeServiceBackingLease> device_binding;
};

NativeProfileCreationWorker::~NativeProfileCreationWorker() = default;

NativeProfileCreationWorker *
NativeProfileCreationWorker::Get(KernelState *kernel) {
  const auto *xam = kernel ? kernel->xam_state() : nullptr;
  auto *owner = xam ? xam->profile_manager() : nullptr;
  return owner ? owner->native_profile_creation_worker_.get() : nullptr;
}

std::shared_ptr<NativeProfileCreationWorker::Operation>
NativeProfileCreationWorker::Find(XThread &thread) {
  std::lock_guard keep(mutex_);
  const auto found = active_.find(&thread);
  return found != active_.end() ? found->second : nullptr;
}

void NativeProfileCreationWorker::Drop(
    XThread *thread, const std::shared_ptr<Operation> &operation) {
  // The caller keeps the exact scope through release. No final filesystem or
  // code owner runs beneath either model lock.
  {
    std::lock_guard keep(mutex_);
    const auto found = active_.find(thread);
    if (found == active_.end() || found->second != operation) {
      return;
    }
    active_.erase(found);
  }
  std::lock_guard seen(profiles_.profile_mount_mutex_);
  profiles_.preparing_profiles_.erase(operation->xuid);
}

std::optional<uint32_t> NativeProfileCreationWorker::TryCreate(
    KernelState *kernel, std::span<const uint64_t> args) noexcept try {
  // The owned path is limited to the original local-profile request. Other
  // callers retain the existing provider and its provisioning policy.
  if (!kernel || args.size() != 8 || (args[0] & ~uint64_t{1}) || args[5] ||
      args[6] || !XThread::IsInThread() ||
      global_critical_region::is_held_by_current_thread()) {
    return {};
  }
  auto *owner = Get(kernel);
  auto *thread = XThread::GetCurrentThread();
  if (!owner || !thread || thread->kernel_state() != kernel ||
      !NativeSystemUiService::CaptureTaskExecutionOwner(kernel)) {
    return {};
  }
  const auto device = Address(args[1]);
  const auto account = Address(args[3]);
  const auto output = Address(args[7]);
  if (!device || !account || !output || *device == *output) {
    return {};
  }
  std::array<NativeServiceBackingRange, 3> short_ranges{
      {{*account, uint32_t(util::kAccountPayloadSize), false},
       {*output, 4, true},
       {}}};
  size_t range_count = 2;
  if (args[4]) {
    const auto payment_info = Address(args[4]);
    if (!payment_info) {
      return {};
    }
    // The stock local wizard passes its embedded payment-information buffer.
    // The original wrapper copies it before scheduling the background Task.
    short_ranges[range_count++] = {*payment_info, kPaymentInfoBytes, false};
  }
  auto short_binding = kernel->memory()->BorrowNativeServiceBacking(
      std::span(short_ranges).first(range_count));
  const NativeServiceBackingRange device_range{*device, 4, true};
  auto device_binding =
      kernel->memory()->BorrowNativeServiceBacking({&device_range, 1});
  if (!short_binding || !device_binding) {
    return {};
  }

  auto result = std::make_shared<Result>();
  result->device = *device;
  result->output = *output;
  result->device_binding = std::move(device_binding);
  {
    std::lock_guard keep(owner->mutex_);
    if (!owner->producers_.emplace(thread, result).second) {
      return X_HRESULT_FROM_WIN32(X_ERROR_BUSY);
    }
  }
  const auto invoked =
      NativeSystemUiService::TryInvokePublicRegistersOnOriginalCaller(
          kernel, NativeSystemUiPublicCall::kProfileCreate, args);
  std::lock_guard keep(owner->mutex_);
  owner->producers_.erase(thread);
  if (invoked.disposition ==
          NativeSystemUiPublicCallResult::Disposition::kReturned &&
      XFAILED(invoked.value)) {
    // The actual original Schedule failure frees its packet in the wrapper.
    const auto found = owner->results_.find(result->packet);
    if (found != owner->results_.end() && found->second == result) {
      owner->results_.erase(found);
    }
  }
  if (!invoked.handled()) {
    return {};
  }
  if (invoked.disposition !=
      NativeSystemUiPublicCallResult::Disposition::kReturned) {
    return X_HRESULT_FROM_WIN32(invoked.value ? invoked.value
                                              : X_ERROR_FUNCTION_FAILED);
  }
  return XSUCCEEDED(invoked.value) && !result->packet ? uint32_t(X_E_FAIL)
                                                      : invoked.value;
} catch (...) {
  return X_E_FAIL;
}

uint64_t
NativeProfileCreationWorker::GuardSchedule(void *actual_context) noexcept {
  if (!actual_context) {
    return 1;
  }
  auto &c = *static_cast<cpu::ppc::PPCContext *>(actual_context);
  if (!DwordIs(c.lr, kScheduleReturn) || !DwordIs(c.r[3], kCreateCallback)) {
    return 1;
  }
  const auto fail = [&](X_HRESULT hr) {
    c.r[3] = uint32_t(hr);
    return uint64_t(0);
  };
  try {
    auto *thread = ActualThread(c);
    auto *owner = Get(c.kernel_state);
    if (!thread || !owner) {
      return 1;
    }
    const auto packet = Address(c.r[4]);
    std::lock_guard keep(owner->mutex_);
    const auto found = owner->producers_.find(thread);
    if (found == owner->producers_.end()) {
      return 1;
    }
    auto &result = *found->second;
    if (!packet || *packet > UINT32_MAX - kPacketBytes || c.r[5] ||
        !DwordIs(c.r[6], *packet + 0xAB8) || !DwordIs(c.r[23], result.output) ||
        !DwordIs(c.r[28], result.device) || result.packet ||
        !result.device_binding->current()) {
      return fail(X_E_INVALIDARG);
    }
    if (!owner->results_.emplace(*packet, found->second).second) {
      return fail(X_HRESULT_FROM_WIN32(X_ERROR_BUSY));
    }
    result.packet = *packet;
    return 1;
  } catch (...) {
    return fail(X_E_FAIL);
  }
}

std::optional<uint32_t>
NativeProfileCreationWorker::TryConsume(KernelState *kernel, uint32_t packet,
                                        uint32_t output) noexcept try {
  auto *owner = Get(kernel);
  if (!owner) {
    return {};
  }
  std::shared_ptr<Result> record;
  auto *thread = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
  {
    std::lock_guard keep(owner->mutex_);
    const auto found = owner->results_.find(packet);
    if (found == owner->results_.end()) {
      return {};
    }
    if (!thread || thread->kernel_state() != kernel ||
        found->second->consumer ||
        global_critical_region::is_held_by_current_thread()) {
      return X_E_INVALIDARG;
    }
    record = found->second;
    record->consumer = thread;
  }
  uint32_t status = X_E_FAIL;
  try {
    const NativeServiceBackingRange destination{output, 8, true};
    const auto binding =
        kernel->memory()->BorrowNativeServiceBacking({&destination, 1});
    if (binding && !util::GuestIoRangesOverlap(*kernel->memory(), packet,
                                               kPacketBytes, output, 8)) {
      const std::array<uint64_t, 2> args{packet, output};
      const auto invoked =
          NativeSystemUiService::TryInvokePublicRegistersOnOriginalCaller(
              kernel, NativeSystemUiPublicCall::kProfileCreationStatus, args);
      if (invoked.disposition ==
          NativeSystemUiPublicCallResult::Disposition::kReturned) {
        status = invoked.value;
      }
    } else {
      status = StatusWithInvalidDestination(*kernel->memory(), packet);
    }
  } catch (...) {
    status = X_E_FAIL;
  }
  std::lock_guard keep(owner->mutex_);
  record->consumer = nullptr;
  return status;
} catch (...) {
  return X_E_FAIL;
}

void NativeProfileCreationWorker::BeforeStatusFree(
    void *actual_context) noexcept try {
  if (!actual_context) {
    return;
  }
  auto &c = *static_cast<cpu::ppc::PPCContext *>(actual_context);
  auto *thread = ActualThread(c);
  auto *owner = Get(c.kernel_state);
  const auto packet = Address(c.r[31]);
  if (!thread || !owner || !packet || !DwordIs(c.r[3], *packet)) {
    return;
  }
  std::shared_ptr<Result> release;
  std::shared_ptr<Operation> abandoned;
  XThread *abandoned_thread = nullptr;
  {
    std::lock_guard keep(owner->mutex_);
    const auto match = owner->results_.find(*packet);
    if (match != owner->results_.end() && match->second->consumer == thread) {
      release = std::move(match->second);
      owner->results_.erase(match);
      // A terminated Task that skipped its original close has no authority
      // to keep a private package claim after its own result retires.
      for (const auto &[worker, op] : owner->active_) {
        if (op->result == release) {
          abandoned = op;
          abandoned_thread = worker;
          break;
        }
      }
    }
  }
  if (abandoned) {
    const auto backing =
        abandoned->package ? abandoned->package->backing() : nullptr;
    if (backing) {
      backing->Cancel();
    }
    owner->Drop(abandoned_thread, abandoned);
  }
} catch (...) {
  // The real native free remains authoritative.
}

uint64_t
NativeProfileCreationWorker::GuardEntry(void *actual_context) noexcept {
  if (!actual_context) {
    return 1;
  }
  auto &c = *static_cast<cpu::ppc::PPCContext *>(actual_context);
  if (!DwordIs(c.lr, kStorageReturn)) {
    return 1;
  }
  const auto fail = [&](X_HRESULT hr) {
    c.r[3] = uint32_t(hr);
    return uint64_t(0);
  };
  try {
    auto *thread = ActualThread(c);
    auto *owner = Get(c.kernel_state);
    const auto packet = Address(c.r[31]);
    if (!thread || !owner || !packet) {
      return 1;
    }
    std::shared_ptr<Result> result;
    {
      std::lock_guard keep(owner->mutex_);
      const auto found = owner->results_.find(*packet);
      if (found == owner->results_.end()) {
        return 1;
      }
      result = found->second;
    }
    if (*packet > UINT32_MAX - kPacketBytes ||
        !result->device_binding->current() || !DwordIs(c.r[5], *packet + 8) ||
        global_critical_region::is_held_by_current_thread()) {
      return fail(X_E_INVALIDARG);
    }
    auto &kernel = *c.kernel_state;
    auto &memory = *kernel.memory();
    const auto tagged_task = ReadWord(memory, *packet + 0xAB8);
    if (!tagged_task || !(*tagged_task & 1)) {
      return fail(X_E_INVALIDARG);
    }
    const auto task = NativeProfileIdentityOwner::CurrentTaskExecution(
        &c, *tagged_task & ~1u);
    if (!task || task->callback != kCreateCallback ||
        task->argument != *packet || task->body_sp < kCallbackFrame ||
        !DwordIs(c.r[1], task->body_sp - kCallbackFrame)) {
      return fail(X_E_INVALIDARG);
    }
    auto module = kernel.GetUserModuleForAddress(kCreateCallback);
    auto code =
        module ? kernel.AcquireUserModuleExecutionLease(module) : nullptr;
    if (!code || module->hmodule_ptr() != task->module ||
        module->load_generation() != task->module_generation ||
        !VerifiedWorkerCode(kernel, *module)) {
      return fail(X_E_INVALIDARG);
    }

    const auto device_ptr = ReadWord(memory, *packet + 4);
    const auto device = device_ptr && *device_ptr
                            ? ReadWord(memory, *device_ptr)
                            : std::nullopt;
    std::array<uint8_t, 8> selected_xuid;
    util::AccountPayload bytes;
    if (device_ptr != result->device || !device || !*device ||
        c.r[3] != *device ||
        XFAILED(
            util::ReadGuestIoBuffer(memory, *packet + 0xA78, selected_xuid)) ||
        XFAILED(util::ReadGuestIoBuffer(memory, *packet + 8, bytes)) ||
        c.r[4] != xe::load_and_swap<uint64_t>(selected_xuid.data()) ||
        (c.r[4] >> 60) != 0xE) {
      return fail(X_E_INVALIDARG);
    }
    xam::X_XAMACCOUNTINFO account{};
    std::memcpy(&account, bytes.data(), sizeof(account));
    auto operation = std::make_shared<Operation>();
    operation->xuid = c.r[4];
    operation->task = *task;
    operation->result = std::move(result);
    operation->stack = uint32_t(c.r[1]);
    operation->module = std::move(module);
    operation->module_lease = std::move(code);

    auto gate = owner->profiles_.account_commit_gate_->Acquire();
    if (!gate) {
      return fail(X_HRESULT_FROM_WIN32(X_ERROR_CANCELLED));
    }
    {
      std::scoped_lock lock(owner->mutex_,
                            owner->profiles_.profile_mount_mutex_);
      if (owner->active_.contains(thread) ||
          owner->profiles_.preparing_profiles_.contains(operation->xuid) ||
          owner->profiles_.retiring_profiles_.contains(operation->xuid)) {
        return fail(X_HRESULT_FROM_WIN32(X_ERROR_BUSY));
      }
      if (owner->profiles_.accounts_.contains(operation->xuid)) {
        return fail(X_HRESULT_FROM_WIN32(X_ERROR_ALREADY_EXISTS));
      }
      owner->profiles_.preparing_profiles_.insert(operation->xuid);
      try {
        owner->active_.emplace(thread, operation);
      } catch (...) {
        owner->profiles_.preparing_profiles_.erase(operation->xuid);
        throw;
      }
    }

    X_STATUS status = X_STATUS_UNSUCCESSFUL;
    const auto creation_time = Clock::QueryGuestSystemTime();
    try {
      const auto invoked = kernel.RunBlockingIo(
          [&] {
            auto &content = owner->profiles_.content_manager_;
            const auto source = content.sources().WritableSource(*device);
            const auto &installed =
                kernel.emulator()->installed_system_source();
            if (!source || !installed) {
              status = X_STATUS_OBJECT_NAME_NOT_FOUND;
              return;
            }
            std::error_code error;
            auto recipe = xam::BuildInitialLocalProfile(
                account, operation->xuid, installed->snapshot(), 0, 0, error,
                xam::InitialProfileAccountProducer::kNative);
            if (!recipe) {
              status =
                  error ? vfs::HostStorageError(error) : X_STATUS_UNSUCCESSFUL;
              return;
            }
            operation->source = *source;
            operation->package = content.PrepareNativeInitialProfile(
                *source, operation->xuid, std::move(recipe->members),
                creation_time, status, bytes);
          },
          GuestScheduler::BlockingCallClass::kSerial);
      if (invoked != HostCallOutcome::kReturned) {
        status = HostCallFailureStatus(invoked);
      }
    } catch (...) {
      status = X_STATUS_UNSUCCESSFUL;
    }
    if (!operation->package || status != X_STATUS_SUCCESS) {
      owner->Drop(thread, operation);
      return fail(X_HRESULT_FROM_WIN32(xboxkrnl::xeRtlNtStatusToDosError(
          status == X_STATUS_SUCCESS ? X_STATUS_UNSUCCESSFUL : status)));
    }
    return 1;
  } catch (...) {
    return fail(X_E_FAIL);
  }
}

std::optional<X_STATUS> NativeProfileCreationWorker::CaptureOpen(
    KernelState *kernel, vfs::FileOpenContext &context) noexcept try {
  if (!kernel || !XThread::IsInThread()) {
    return {};
  }
  auto *owner = Get(kernel);
  if (!owner) {
    return {};
  }
  auto *thread = XThread::GetCurrentThread();
  auto &c = *thread->thread_state()->context();
  if (!DwordIs(c.lr, kRawOpenReturn) && !DwordIs(c.lr, kAccountOpenReturn)) {
    return {};
  }
  const auto op = owner->Find(*thread);
  if (!op) {
    return {};
  }
  if (!op->package || !op->module_lease || !ActualThread(c) ||
      !MatchesTask(&c, op->task)) {
    return X_STATUS_ACCESS_DENIED;
  }
  if (DwordIs(c.lr, kRawOpenReturn)) {
    // Only the original raw open receives the exact one-use backing. VFS
    // still verifies the resolved path, actual device and open disposition.
    const auto raw_stack = Address(c.r[1]);
    if (op->raw_admitted || !raw_stack ||
        op->stack < kRawConstructorFrame + kAccountFrame ||
        *raw_stack > op->stack - kRawConstructorFrame - kAccountFrame ||
        ReadWord(*kernel->memory(), *raw_stack + kRawConstructorFrame - 8) !=
            kRawConstructorCallerReturn) {
      return X_STATUS_ACCESS_DENIED;
    }
    auto gate = owner->profiles_.account_commit_gate_->Acquire();
    if (!gate) {
      return X_STATUS_CANCELLED;
    }
    X_STATUS status = X_STATUS_UNSUCCESSFUL;
    const auto invoked = kernel->RunBlockingIo(
        [&] {
          status = owner->profiles_.content_manager_.AdmitNativeInitialRawOpen(
              *op->package, context);
        },
        GuestScheduler::BlockingCallClass::kSerial);
    if (invoked != HostCallOutcome::kReturned) {
      return HostCallFailureStatus(invoked);
    }
    op->raw_admitted = status == X_STATUS_SUCCESS;
    return status;
  }
  // BDC's Win32 wrapper has a real 0xC0 frame. A separate Win32 file open
  // in the same Task cannot reuse the member loan from that caller.
  if (op->stack < kAccountFrame + kCreateFileWrapperFrame ||
      !DwordIs(c.r[1], op->stack - kAccountFrame - kCreateFileWrapperFrame) ||
      ReadWord(*kernel->memory(), op->stack - kAccountFrame - 8) !=
          kAccountCallerReturn) {
    return {};
  }
  const auto mount = op->package->backing();
  const auto parent =
      kernel->file_system()->AcquireDevice(op->source.source.guest_root);
  if (!mount || !parent || context.expected_device ||
      context.managed_authority) {
    return X_STATUS_ACCESS_DENIED;
  }
  context = {parent, mount->account_open()};
  return X_STATUS_SUCCESS;
} catch (...) {
  return X_STATUS_UNSUCCESSFUL;
}

void NativeProfileCreationWorker::FinishOriginalStorage(
    void *actual_context) noexcept {
  if (!actual_context) {
    return;
  }
  auto &c = *static_cast<cpu::ppc::PPCContext *>(actual_context);
  auto *thread = ActualThread(c);
  auto *owner = Get(c.kernel_state);
  if (!thread || !owner) {
    return;
  }
  std::shared_ptr<Operation> op;
  try {
    op = owner->Find(*thread);
    if (!op || !DwordIs(c.r[1], op->stack) ||
        !DwordIs(c.r[31], op->task.argument)) {
      return;
    }
    const bool certified_task = MatchesTask(&c, op->task);
    if (!certified_task || XFAILED(uint32_t(c.r[3]))) {
      if (const auto backing = op->package ? op->package->backing() : nullptr) {
        backing->Cancel();
      }
      owner->Drop(thread, op);
      if (!certified_task) {
        c.r[3] = uint32_t(X_E_FAIL);
      }
      return;
    }
    auto gate = owner->profiles_.account_commit_gate_->Acquire();
    if (!gate) {
      owner->Drop(thread, op);
      c.r[3] = uint32_t(X_HRESULT_FROM_WIN32(X_ERROR_CANCELLED));
      return;
    }
    X_STATUS status = X_STATUS_UNSUCCESSFUL;
    const auto invoked = c.kernel_state->RunBlockingIo(
        [&] {
          status =
              owner->profiles_.content_manager_.PublishNativeInitialProfile(
                  *op->package, nullptr);
        },
        GuestScheduler::BlockingCallClass::kSerial);
    if (invoked != HostCallOutcome::kReturned) {
      status = HostCallFailureStatus(invoked);
    }
    owner->Drop(thread, op);
    // The package write claim must leave before the ordinary authenticated
    // Account reader can take its own source-bound package read.
    op->package.reset();
    if (status == X_STATUS_SUCCESS) {
      const auto discovery = c.kernel_state->RunBlockingIo(
          [&] {
            if (!owner->profiles_.LoadAccountInternal(op->xuid, &op->source)) {
              status = X_STATUS_UNSUCCESSFUL;
            }
          },
          GuestScheduler::BlockingCallClass::kSerial);
      if (discovery != HostCallOutcome::kReturned) {
        status = HostCallFailureStatus(discovery);
      }
    }
    if (status != X_STATUS_SUCCESS) {
      c.r[3] = uint32_t(
          X_HRESULT_FROM_WIN32(xboxkrnl::xeRtlNtStatusToDosError(status)));
    }
  } catch (...) {
    // A side effect that could not be joined never grants native success.
    try {
      if (op) {
        owner->Drop(thread, op);
      }
    } catch (...) {
    }
    c.r[3] = uint32_t(X_E_FAIL);
  }
}
} // namespace xe::kernel
