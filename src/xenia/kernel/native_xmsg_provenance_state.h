/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_XMSG_PROVENANCE_STATE_H_
#define XENIA_KERNEL_NATIVE_XMSG_PROVENANCE_STATE_H_
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_xmsg_provenance.h"
#include "xenia/xbox.h"
namespace xe { class Memory; }
namespace xe::kernel {
struct NativeXmsgProvenance::TerminalNotice {
  std::function<void()> notify;
  std::unique_ptr<TerminalNotice> next;
};
// Implementation-private scoped request observations. This contains no native
// Task registry/refcount/source authority. Runtime admission/code ownership is
// required separately; constructing the metadata state cannot publish a service.
struct NativeXmsgProvenance::Capture::Record {
 using Frame=NativeXmsgProvenance::FrameFact;
 std::weak_ptr<State> owner;
 ProducerFields producer;
 std::weak_ptr<NativeProfileIdentityOwner::IdentityServiceOrigin> identity_service;
 bool identity_service_metadata_only=false;
 const void* producer_thread=nullptr;
 uint64_t capture=0,copy_serial=0,version=0;
 // Identity values only. The importing family supplies retained code/backing
 // ownership for the actual HLE invocation before calling the original wrapper.
 struct ImportedStart {
   const void* context = nullptr;
   const void* cpu = nullptr;
   ModuleFact title;
   uint64_t foreground_generation = 0;
   Frame hle;
 };
 std::optional<ImportedStart> imported_start;
 struct MediaTitleStart {
  uint32_t ordinal_sp;
  NativeMediaTitleReadRequest request;
  struct Complete {
   Frame frame;
   std::array<uint32_t, 3> provider;
   bool close_entered = false;
   bool free_entered = false;
  };
  std::optional<Complete> complete;
  struct Cancel {
   Frame wrapper;
   std::optional<Frame> native;
   bool retry_observed_empty = false;
   bool cancel_entered = false;
   bool wait_entered = false;
   bool close_entered = false;
  };
  std::optional<Cancel> cancel;
  std::optional<uint32_t> allocation_failure, schedule_result, start_restore_result;
  uint32_t worker_create_argument = 0;
  std::optional<uint32_t> worker_create_failure;
  bool pending = false;
  bool no_packet = false;
  bool failed_free_entered = false;
 };
 std::optional<MediaTitleStart> media_title_start;
 struct MediaVideoStart {
  DashVideoStartBranch origin;
  std::optional<uint32_t> extended_after_wait;
  bool tls_returned = false;
 };
 std::optional<MediaVideoStart> media_video_start;
 struct MusicProcessCall {
  NativeMediaDashMusicTransport::Packet words;
  std::optional<uint32_t> process_status, schedule_status;
  bool envelope_free_entered = false;
 };
 std::optional<MusicProcessCall> music_process;
 bool UsesPrivateWait() const noexcept { return imported_start || media_video_start; }
 void CountDashLifetime() noexcept;
 ~Record();
 bool dash_lifetime_counted=false;
 // Independent terminal receipts. A real free ENTRY revokes provider facts,
 // but the exact issued caller and private Task may still be retiring.
 struct DashTerminal {
  Frame completion;
  uint32_t event=0, overlap=0, event_ref=0, backend_status=0, extended=0;
  uint32_t return_status=0;
  std::optional<uint32_t> allocator_failure;
  bool schedule_refused_before_birth=false;
  bool no_packet=false, event_result_known=false, create_seen=false, pending=false, schedule_returned=false, schedule_failed=false;
  bool wait_returned=false, handle_closed=false, failure_refs_released=false;
  bool start_restore=false, hle_returned=false;
  bool published=false, signalled=false, event_ref_released=false;
  bool task_close_entered=false, task_ref_closed=false, packet_freed=false, callback_returned=false, notified=false;
  bool Joined(bool scheduled, bool copied, bool callback_entered, bool birth) const noexcept {
    if (!start_restore || !hle_returned || (create_seen && !event_result_known) ||
        (event && !handle_closed)) return false;
    if (int32_t(return_status) < 0)
      return !birth && !callback_entered && (!scheduled ||
          (schedule_returned && schedule_failed && schedule_refused_before_birth)) &&
          (copied ? packet_freed : no_packet) &&
          (!event_ref || failure_refs_released);
    return schedule_returned && !schedule_failed && birth && wait_returned &&
        published && signalled && event_ref_released && task_ref_closed &&
        packet_freed && callback_returned;
  }
 };
 DashTerminal dash;

 // Flash Picture Viewer uses public eventless App FA requests. These facts
 // belong to this Capture even after its original envelope revokes dispatch.
 // Neither an overlap address nor a terminal guest Status owns a reference.
 struct MediaTerminal {
  using Submission = NativeMediaTitleReadTermination::Submission;
  using TaskExchange = NativeMediaTitleReadCancel::Exchange;
  using CancelContext = NativeMediaTitleReadCancel::Context;

  struct Completion {
    bool result_published = false;
    TaskExchange exchange = TaskExchange::kUnobserved;
    bool close_returned = false;
  };

  struct Cancellation {
    CancelContext context = CancelContext::kUnobserved;
    TaskExchange exchange = TaskExchange::kUnobserved;
    bool context_restored = false;
    bool cancel_returned = false;
    bool task_wait_returned = false;
    bool close_returned = false;
    bool status_wait_returned = false;
    bool original_returned = false;

    bool Settled() const noexcept {
      return NativeMediaTitleReadCancel::Settled(context, exchange, context_restored,
          cancel_returned, task_wait_returned, close_returned, status_wait_returned, original_returned);
    }
  };

  Submission submission = Submission::kUnobserved;
  std::optional<uint32_t> original_return;
  bool start_returned = false;
  bool failed_context_restored = false;
  bool failed_status_published = false;
  bool envelope_free_returned = false;
  bool worker_callback_returned = false;
  std::optional<Completion> completion;
  std::optional<Cancellation> cancellation;

  bool Joined(bool owns_envelope, bool task_born, bool task_retired) const noexcept {
    if (!original_return || !start_returned ||
        (cancellation && !cancellation->Settled())) return false;
    if (submission == Submission::kRefusedWithoutEnvelope) {
      return *original_return != X_ERROR_IO_PENDING && *original_return != 0 &&
             !owns_envelope && !task_born && !task_retired &&
             !envelope_free_returned && !worker_callback_returned && !completion &&
             !failed_context_restored && !failed_status_published;
    }
    if (submission == Submission::kRolledBackBeforeTaskBirth) {
      return *original_return != X_ERROR_IO_PENDING && *original_return != 0 &&
             owns_envelope && !task_born && !task_retired &&
             failed_context_restored && failed_status_published && envelope_free_returned &&
             !worker_callback_returned && !completion;
    }
    // A post-birth failure needs the exact queue-failure releases, not a
    // negative Start status or cleared public Context. Keep its owners held.
    if (submission != Submission::kQueued ||
        *original_return != X_ERROR_IO_PENDING || !owns_envelope || !task_born ||
        !task_retired || !envelope_free_returned || !worker_callback_returned ||
        failed_context_restored || failed_status_published || !completion ||
        !completion->result_published)
      return false;
    const auto cancel_used_reference =
        cancellation && cancellation->exchange == TaskExchange::kOwnReference;
    if (completion->exchange == TaskExchange::kOwnReference)
      return completion->close_returned && !cancel_used_reference;
    return completion->exchange == TaskExchange::kEmpty &&
           !completion->close_returned && cancel_used_reference;
  }
 };
 std::unique_ptr<MediaTerminal> media_terminal;
 // The guest destinations and retained native task have separate lifetimes.
 std::atomic<DashReadDestination> dash_read_destination{DashReadDestination::kInFlight};

 Frame wrapper,inner_wrapper,start,copier,schedule,callback,inprocess,shared,controls;
 bool wrapper_entered=false,wrapper_returned=false,inner_entered=false,inner_returned=false;
 bool start_entered=false,start_returned=false,copy_entered=false,copy_returned=false;
 bool inprocess_entered=false,inprocess_returned=false,shared_entered=false,shared_returned=false;
 bool controls_entered=false,controls_returned=false;uint32_t provider_object=0,next_control=0;
 bool schedule_entered=false,schedule_returned=false,callback_entered=false,callback_returned=false;
 std::atomic<bool> facts_available{true};
 // Initialized only by a genuine successful native metadata-only copy. A
 // separate positive CD588 handoff is required before any pump getter admits
 // it. Task free never changes this lane; actual envelope loss closes it and
 // no handoff can set it true again.
 std::atomic<bool> identity_envelope_available{false};
 std::optional<IdentityServiceEnvelope> accepted_identity_service;
 Frame identity_acceptance;
 bool terminal_subscribed=false;
 std::unique_ptr<TerminalNotice> terminal_notice;
 std::optional<uint32_t> copy_failure_status;
 bool released=false,revoked=false,unavailable=false;
 uint32_t copy_output=0,envelope=0,copied_argument=0,native_overlap=0,parameters=0;
 uint32_t task=0;uint64_t birth_generation=0,birth_origin=0;
 std::optional<uint32_t> indexed_allocator_failure;
 std::shared_ptr<const identity_detail::NativeTaskTerminalReceipt> terminal_receipt;
 Delivery delivery=Delivery::kDirectInProcess;
 std::shared_ptr<const std::vector<uint8_t>> copied_bytes;
 std::optional<NativeProfileIdentityOwner::TaskExecutionObservation> execution;
};

struct NativeXmsgProvenance::State {
 using Record=Capture::Record;
 using Frame=FrameFact;using Root=RootFact;
 struct Provider {
  Frame frame;const void* actual_thread=nullptr;
  std::weak_ptr<Record> record;
  uint64_t serial=0;
  uint32_t object=0,message=0,argument=0,bytes=0;
  std::shared_ptr<const DispatchFact> fact;
  bool returned=false,unavailable=false;
 };
 explicit State(Config value);
 ~State();
 explicit State(Root value):root(value){}
 Config config;
 KernelState* kernel=nullptr;
 const Root root;
 std::mutex mutex;
 std::mutex retirement_mutex;
 bool stopping=false,retired=false,provider_overflow=false;
 size_t hooks=0;
 std::condition_variable hooks_drained;
 // Caller holds mutex. Notify only when a stopping owner can make progress.
 void LeaveHookLocked() noexcept {
  if (--hooks == 0 && stopping) hooks_drained.notify_all();
 }
 bool AllCapturesReleasedLocked() const noexcept;
 uint64_t next_capture=1,next_copy=1,next_provider=1;
 std::vector<std::weak_ptr<Record>> records;
 std::vector<Provider> providers;

 bool CodeCurrent(uint32_t) const;
 // Native providers/producer code must belong to the installed domain. The
 // already-authenticated family's original caller may genuinely be TITLE;
 // its retained caller-code lease belongs to that family, not this metadata.
 std::optional<ModuleFact> ModuleAt(uint32_t,bool require_domain=true) const;
 void Prune();
 // Under mutex. Moving the preallocated node cannot fail while revoking an
 // original native capture. Only dispatch facts close on temporary Task free.
 using TerminalNotices = std::unique_ptr<TerminalNotice>;
 static void CloseDispatch(Record&, TerminalNotices&) noexcept;
 static void CloseAvailability(Record&, TerminalNotices&) noexcept;
 static void Invalidate(Record& record, TerminalNotices& notices) noexcept {
  record.unavailable=true;
  CloseAvailability(record, notices);
 }
 static void ObserveStartReturn(Record&, std::optional<uint32_t> status,
                                TerminalNotices&) noexcept;
 static void DeliverTerminalNotices(TerminalNotices) noexcept;
 struct TerminalHookExit {
  State& state;
  bool entered=false;
  TerminalNotices notices{};
  ~TerminalHookExit();
 };
 bool Live(const Record& r) const noexcept {return r.facts_available.load(std::memory_order_acquire) && !r.released && !r.revoked && !r.unavailable;}
 std::shared_ptr<Record> Unique(TerminalNotices& notices, const auto& predicate) {
  std::shared_ptr<Record> result;
  for(const auto& weak:records)if(const auto r=weak.lock();r && Live(*r) && predicate(*r)){
   if(result){Invalidate(*result, notices);Invalidate(*r, notices);return {};}
   result=r;
  }
  return result;
 }

 bool TransferIdentityServiceEnvelope(Record&,const IdentityServiceEnvelope&,Frame,
     uint32_t pending_request,uint32_t pending_overlap) noexcept;
 std::optional<IdentityServiceEnvelope> AcceptedIdentityServiceEnvelope(const Record&) const noexcept;
 Provider* Innermost(const Frame&,const void* actual_thread);
 Provider* CurrentProvider(const Record&,const Frame&,const void* actual_thread);
 bool PublicArguments(const Record&,cpu::ppc::PPCContext&,bool start_form) const;
 bool ImportedWrapperFrame(const Record&, const cpu::ppc::PPCContext&, Frame,
                           const void* thread) const noexcept;
 bool Execution(const Record&,const NativeProfileIdentityOwner::TaskExecutionObservation&) const;
 void Revoke(uint32_t pointer, TerminalNotices&) noexcept;
 static std::shared_ptr<const std::vector<uint8_t>> ReadCopiedPayload(
     Memory&,uint32_t address,uint32_t bytes);
 bool BindCopiedPayload(Record&,uint64_t expected_version,bool success,bool valid,
     uint32_t envelope,uint32_t copied_argument,
     std::shared_ptr<const std::vector<uint8_t>> payload, TerminalNotices&,
     std::optional<uint32_t> failure_status = std::nullopt) noexcept;
};
}  // namespace xe::kernel
#endif
