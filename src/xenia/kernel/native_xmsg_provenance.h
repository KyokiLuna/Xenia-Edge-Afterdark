/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_XMSG_PROVENANCE_H_
#define XENIA_KERNEL_NATIVE_XMSG_PROVENANCE_H_

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_media_video_start_contract.h"
#include "xenia/kernel/native_profile_identity_owner.h"

namespace xe::cpu { class GuestFunction; }

namespace xe::kernel {
class KernelState;
class NativeMediaService;
class NativeAvatarService;
class NativeMediaTitleReadRequest;
class NativeContentResolve;
class NativeProfileSaveOwner;
class NativeImportDomain;
class NativeSystemAllocationAuthority;
class NativeSystemUiService;
class NativeSystemUiStartupCatalog;
namespace test { class NativeXmsgProvenanceTestAccess; }

// Scoped observation of the genuine 17559 XMsg producer/copy/dispatch lifetime.
// This service never creates a guest packet/Task, owns native refs, substitutes
// a native outcome, writes completion/status/APC data, or grants family access.
class NativeXmsgProvenance final {
 public:
  struct RootFact {
    uint64_t kernel=0, domain=0, generation=0;
    bool operator==(const RootFact&) const=default;
  };
  struct FrameFact {
    uint32_t thread=0, pcr=0, sp=0, lr=0, function=0;
    bool operator==(const FrameFact&) const=default;
  };
  struct ModuleFact {
    uint32_t hmodule=0;
    uint64_t generation=0;
    bool operator==(const ModuleFact&) const=default;
  };
  // A family-correlated actual public invocation. Its number is NOT a native
  // allocation birth, dispatch invocation, or right to use another family.
  struct PublicInvocationFact {
    uint64_t invocation=0;
    ModuleFact module, caller_module;
    uint32_t function=0, instruction=0;
    FrameFact frame;
    bool operator==(const PublicInvocationFact&) const=default;
  };
  enum class ProducerForm {
    kRequestWrapper, kDirectStart, kImportedStart, kMediaTitleStartEx,
    kMediaVideoStartEx, kMediaMusicProcessCall
  };
  struct ProducerFields {
    RootFact root;
    PublicInvocationFact public_invocation;
    // Exact original pre-call cut. Request wrappers 816A3128/816A31C8
    // consume app/message/argument/bytes/overlap in r3..r7; the distinct genuine
    // Start wrapper816A2F80 consumes app/message/overlap/argument/bytes. It
    // tail-enters2CF0 and does not fabricate a request-wrapper invocation.
    FrameFact producer;
    uint32_t producer_instruction=0, wrapper=0;
    ProducerForm form=ProducerForm::kRequestWrapper;
    uint32_t app=0, message=0, argument=0, argument_bytes=0, overlap=0;
    // Bounded host observation budget, not a guest ABI validation or limit.
    // If copying cannot be observed, the original native call still executes.
    uint32_t copied_bytes_budget=0;
    bool indexed_package=false; // Exact additional private-overlap ownership.

  };
  class AuthenticatedProducer final {
   private:
    friend class NativeContentResolve;
    friend class NativeSystemContent;
    friend class NativeProfileIdentityOwner;
    friend class NativeProfileSaveOwner;
    friend class NativeAvatarService;
    friend class test::NativeXmsgProvenanceTestAccess;
    friend class NativeXmsgProvenance;
    explicit AuthenticatedProducer(ProducerFields fields)
        : fields_(fields) {}
    AuthenticatedProducer(ProducerFields fields,
        std::shared_ptr<NativeProfileIdentityOwner::IdentityServiceOrigin> origin)
        :fields_(fields),identity_service_(std::move(origin)){}
    std::shared_ptr<NativeProfileIdentityOwner::IdentityServiceOrigin> identity_service_;
    ProducerFields fields_;
  };
  class Capture final {
   public:
    Capture()=default;
    Capture(const Capture&)=default;
    Capture& operator=(const Capture&)=default;
    Capture(Capture&&) noexcept=default;
    Capture& operator=(Capture&&) noexcept=default;
    explicit operator bool() const noexcept { return bool(record_); }
   private:
    friend class NativeXmsgProvenance;
    friend class test::NativeXmsgProvenanceTestAccess;
    struct Record;
    explicit Capture(std::shared_ptr<Record> record)
        : record_(std::move(record)) {}
    std::shared_ptr<Record> record_;
  };
  enum class Delivery { kDirectInProcess, kQueuedTask, kInlineTask };
  // Immutable value observation at the real, currently active registered
  // provider callback. Addresses are opaque guest values, never raw pointers.
  // Families still validate their own handler/schema/current copied bytes,
  // source identity, user/caller, cancellation and publication boundaries.
  struct DispatchFact {
    RootFact root;
    PublicInvocationFact public_invocation;
    // Host observation correlations, never native allocation generations.
    uint64_t capture=0, copy=0, provider_invocation=0;
    Delivery delivery=Delivery::kDirectInProcess;
    FrameFact producer, wrapper, start, copier, callback, provider;
    ModuleFact provider_module;
    uint32_t app=0, message=0, original_argument=0, original_argument_bytes=0;
    uint32_t original_overlap=0;
    uint32_t envelope=0, copied_argument=0, copied_argument_bytes=0;
    uint32_t native_overlap=0;
    // Original copy helper's owned payload snapshot, before Start fills the
    // envelope header. Envelope+18 Task output is mutable and not a payload.
    std::shared_ptr<const std::vector<uint8_t>> copied_bytes;
    uint32_t provider_object=0, provider_message=0;
    uint32_t provider_argument=0, provider_argument2=0; // opaque actual callback arg2
    uint32_t provider_callback=0;
    std::optional<NativeProfileIdentityOwner::TaskExecutionObservation> task;
  };
  // Only already-authenticated families can construct admission. A metadata
  // refusal does not stop or change the original native operation. On success
  // the family retains Capture only while it has a real host provenance duty.
  static std::optional<Capture> Begin(void* actual_context,
                                    AuthenticatedProducer) noexcept;
  // Returns only the innermost exact current provider invocation belonging to
  // this capture. Copied routes also recheck the SAME common Task execution
  // birth/invocation; direct synchronous calls require no synthetic Task.
  static std::shared_ptr<const DispatchFact> CurrentDispatch(
      void* actual_context, const Capture&) noexcept;
  // Preissued scalar revocation check for existing nonwaiting VFS admission.
  // True supplies NO source/user/writer authority or native completion fact.
  // It performs no lookup/lock/allocation/refcount/final-owner release.
  static bool FactsAvailable(const Capture&) noexcept;
  struct ObservationState {
    bool released=false, authority_revoked=false, unavailable=false, kernel_stopped=false;
  };
  // Metadata-only host rundown query. Revocation records original free ENTRY
  // or factual stopped-kernel withdrawal, never completed native free, cancel,
  // request, callback or Task. Families must still join actual host IO duties.
  static std::optional<ObservationState> Observe(const Capture&) noexcept;
  // Ends this family's subscription; it is not native cancel/close/completion.
  // Already copied value facts may survive, but confer no current authority.
  static void Release(const Capture&) noexcept;

  // Host linker witness for the original Flash Dash source-list import.
  // The CALL return is recorded from codegen, not guessed from guest LR or
  // sampled source-map annotations. Only this actual extern gets the adapter.
  static constexpr uint32_t kDashImportCaller = 0x922497B0;
  static constexpr uint32_t kDashImportInstruction = 0x922497E8;
  static constexpr uint32_t kDashImportInstructionWord = 0x486F0AF5;
  static constexpr uint32_t kDashImportThunk = 0x9293A2DC;
  static constexpr uint32_t kDashQueryInitThunk = 0x92939F5C;
  struct DashQueryInitSite {
    uint32_t function, instruction, word, message, bytes;
    const char* sha256;
  };
  static constexpr DashQueryInitSite kDashQueryInitSites[] = {
      {0x92248198, 0x92248288, 0x486F1CD5, 0x7001C, 0x150,
       "30e6166873989822330e9390f4b48a289abd65f7dce4667e58d67c0f02d3213f"},
      {0x922482E8, 0x922483D0, 0x486F1B8D, 0x7001F, 0x148,
       "ae1946889b57104fbd07d43fcde914e20be8b966fe5482238a1d650785215ee9"}};
  static constexpr DashQueryInitSite kDashVideoInitSite{
      NativeMediaDashVideoQuery::kInitImport.function,
      NativeMediaDashVideoQuery::kInitImport.instruction,
      NativeMediaDashVideoQuery::kInitImport.word,
      NativeMediaDashVideoQuery::kInit, 0x140,
      "5cfc9ad3013e884d7f5cb8747e339af4531696b7cc89553dcfddc89bd9fffd23"};
  static constexpr DashQueryInitSite kDashSongInitSite{
      NativeMediaDashMusicQuery::kSongInitImport.function,
      NativeMediaDashMusicQuery::kSongInitImport.instruction,
      NativeMediaDashMusicQuery::kSongInitImport.word,
      NativeMediaDashMusicQuery::kSongInit, 0x144,
      "49ce3f9bf53eddec1f02d159192b9348fc4c685ca74de93004cde1589386cd15"};
  static constexpr uint32_t kDashTitleReadCaller = 0x92293810;
  static constexpr uint32_t kDashTitleReadCall = 0x92293A7C;
  static constexpr uint32_t kDashTitleReadCallWord = 0x4857E0BD;
  static constexpr uint32_t kDashTitleReadWrapper = 0x92811B38;
  static constexpr uint32_t kDashTitleReadTail = 0x92811B4C;
  static constexpr uint32_t kDashTitleReadTailWord = 0x48128650;
  static constexpr uint32_t kDashTitleReadThunk = 0x9293A19C;
  static constexpr uint32_t kDashTitleCancelCaller = 0x92293008;
  static constexpr uint32_t kDashTitleCancelCall = 0x92293058;
  static constexpr uint32_t kDashTitleCancelCallWord = 0x4857E011;
  static constexpr uint32_t kDashTitleCancelWrapper = 0x92811068;
  static constexpr uint32_t kDashTitleCancelLink = 0x92811078;
  static constexpr uint32_t kDashTitleCancelLinkWord = 0x48129005;
  static constexpr uint32_t kDashTitleCancelThunk = 0x9293A07C;
  static constexpr bool IsDashTitleCancelCall(uint32_t function, uint32_t address,
                                             uint32_t word, uint32_t target) noexcept {
    return (function == kDashTitleCancelCaller && address == kDashTitleCancelCall &&
            word == kDashTitleCancelCallWord && target == kDashTitleCancelWrapper) ||
           NativeMediaDashVideoQuery::kPublicCancel.Matches(function, address, word, target) ||
           NativeMediaDashMusicQuery::kPlaybackCancel.Matches(function, address, word, target) ||
           NativeMediaDashMusicQuery::kPlaybackClose.Matches(function, address, word, target);
  }
  static constexpr bool IsDashTitleCancelLink(uint32_t function, uint32_t address,
                                             uint32_t word, uint32_t target) noexcept {
    return function == kDashTitleCancelWrapper && address == kDashTitleCancelLink &&
           word == kDashTitleCancelLinkWord && target == kDashTitleCancelThunk;
  }
  static constexpr bool IsDashTitleReadLink(uint32_t function, uint32_t address,
                                           uint32_t word, uint32_t target) noexcept {
    return (function == kDashTitleReadCaller && address == kDashTitleReadCall &&
            word == kDashTitleReadCallWord && target == kDashTitleReadWrapper) ||
           NativeMediaDashVideoQuery::kPublicRead.Matches(function, address, word, target) ||
           NativeMediaDashMusicQuery::kPlaybackRead.Matches(function, address, word, target) ||
           NativeMediaDashMusicPlaylist::kReadCall.Matches(function, address, word, target);
  }
  static constexpr bool IsDashTitleReadTail(uint32_t function, uint32_t address,
                                           uint32_t word, uint32_t target) noexcept {
    return function == kDashTitleReadWrapper && address == kDashTitleReadTail &&
           word == kDashTitleReadTailWord && target == kDashTitleReadThunk;
  }
  static constexpr bool IsDashMusicLink(uint32_t function, uint32_t address,
                                       uint32_t word, uint32_t target) noexcept {
    using Music = NativeMediaDashMusicQuery;
    return Music::kFirstRead.Matches(function, address, word, target) ||
           Music::kNextRead.Matches(function, address, word, target) ||
           Music::kCancel.Matches(function, address, word, target);
  }

  // Enable the linked witness and selected-read preparation together only
  // when the same capture owns native completion, wait=1 cancel and rundown.
  // Until then, the original 1F4/1F7 paths and 250 fallback stay in effect.
  static constexpr bool kDashTitleReadOwnsRetirement = true;
  static constexpr bool IsDashImportThunk(uint32_t function) noexcept {
    return function == kDashImportThunk || function == kDashQueryInitThunk ||
           (kDashTitleReadOwnsRetirement &&
            (function == kDashTitleReadThunk || function == kDashTitleCancelThunk ||
             function == NativeMediaDashVideoStart::kThunk ||
             function == NativeMediaDashMusicTransport::kThunk));
  }
  static constexpr bool HooksDashTitleCancelEntry(uint32_t function) noexcept {
    return kDashTitleReadOwnsRetirement && function == kDashTitleCancelWrapper;
  }
  // Compiled wrapper prolog and own return. The incoming host PC is supplied
  // directly from this wrapper's host frame before the original PPC runs.
  static void ObserveDashTitleCancelEntry(void*, uint64_t host_return) noexcept;
  static void ClearDashTitleCancelEntry(void*) noexcept;
  static constexpr bool IsDashImportLink(uint32_t function, uint32_t address,
                                        uint32_t word, uint32_t target) noexcept {
    if (target == kDashImportThunk) {
      if (const auto* site = NativeMediaDashMusicControl::ForInstruction(address)) {
        return site->link.Matches(function, address, word, target);
      }
      return function == kDashImportCaller && address == kDashImportInstruction &&
             word == kDashImportInstructionWord;
    }
    if (kDashTitleReadOwnsRetirement &&
        (NativeMediaDashVideoQuery::kInitImport.Matches(function, address, word, target) ||
         NativeMediaDashMusicQuery::kSongInitImport.Matches(function, address, word, target) ||
         NativeMediaDashMusicPlaylist::kInitImport.Matches(function, address, word, target) ||
         NativeMediaDashMusicPlaylist::kStateImport.Matches(function, address, word, target) ||
         NativeMediaDashVideoStart::MatchesLink(function, address, word, target))) {
      return true;
    }
    if (target == NativeMediaDashMusicTransport::kThunk) {
      const auto* site = NativeMediaDashMusicTransport::ForInstruction(address);
      return site && site->link.Matches(function, address, word, target);
    }
    if (target == NativeMediaDashMusicSetup::kThunk) {
      const auto* site = NativeMediaDashMusicSetup::ForInstruction(address);
      return site && site->link.Matches(function, address, word, target);
    }
    if (target == kDashQueryInitThunk) {
      if (const auto* site = NativeMediaDashMusicStatus::ForInstruction(address))
        return site->link.Matches(function, address, word, target);
      for (const auto& site : kDashQueryInitSites) {
        if (function == site.function && address == site.instruction &&
            word == site.word) return true;
      }
    }
    return false;
  }
  static void DispatchDashImportExtern(void*, uint64_t actual_extern,
                                      uint64_t host_return);

  // Actual original function entry/own-return and narrowly fixed instruction
  // observations. They never deny entry, change registers or replace PPC.
  // The B9A18 own-return runs AFTER the common Task owner observer and consumes
  // that owner's private once-only exact-cut allocation fact. No reverse link
  // from the independently buildable Task owner to this component is needed.
  static bool HooksFunction(uint32_t) noexcept;
  static void ObserveEntry(void*, uint64_t function) noexcept;
  static void ObserveReturn(void*, uint64_t function) noexcept;
  struct InstructionSite { uint32_t function,address,word; };
  static std::span<const InstructionSite> InstructionSites() noexcept;
  static void ObserveInstruction(void*, uint32_t address) noexcept;
  // Also called at the already instrumented common Task post-callback cut.
  // This consumes no Task reference and never asserts destruction of a Task.
  static void ObserveDashCallbackReturn(void*) noexcept;
  static constexpr size_t kDashPrivateTerminalSiteCount = 16;
  static constexpr size_t kDashTerminalSiteCount = 36;
  static std::span<const InstructionSite> DashTerminalSites() noexcept;
  static void ObserveDashTerminalInstruction(void*, uint32_t address) noexcept;

  void BeginStop() noexcept;
  bool Drained() const noexcept;
  // Metadata may remain retained across a factual CPU stop. This only proves
  // that no observer hook currently borrows Kernel/config; it is not native
  // Task, request, callback, provider or IO drainage.
  bool RetainedForActualKernelStop() const noexcept;
 private:
  friend class NativeSystemUiService;
  friend class NativeSystemContent;
  static bool IndexedPackageTerminal(const Capture&, uint32_t original_result) noexcept;
  friend class NativeProfileIdentityOwner;
  friend class NativeProfileSaveOwner;
  friend class NativeMediaService;
  // Retirement-only match at the original callback return instruction.
  // Native Complete may already have ended ordinary dispatch authority.
  static bool MatchesProviderCallbackReturn(void*, const Capture&,
                                            const DispatchFact&) noexcept;
  // The first function requires the actual compiled
  // original BL cut. The second requires its actual extern-thunk invocation.
  // A caller's LR and a looked-up thunk alone cannot issue either proof.
  class DashImportBranch final {
   private:
    friend class NativeXmsgProvenance;
    DashImportBranch() = default;
    RootFact root;
    ModuleFact title;
    uint64_t foreground_generation = 0;
    FrameFact branch;
    void* context = nullptr;
    const void* thread = nullptr;
    const void* cpu = nullptr;
  };
  static std::unique_ptr<DashImportBranch> ObserveDashImportBranch(
      void*, const cpu::GuestFunction& actual_caller, uint32_t instruction,
      uint32_t word) noexcept;
  static std::optional<Capture> BindDashImportStart(
      void*, const cpu::GuestFunction& actual_extern,
      std::unique_ptr<DashImportBranch>) noexcept;
  // Only the exact witnessed 1F7 can enter the optional typed HLE adapter.
  // False is valid only before claiming or executing any guest operation.
  // Explicit scope means an ordinary 1F7 handler cannot borrow an old frame.
  using DashImportDispatch = bool (*)(void*, const cpu::GuestFunction&,
                                     std::unique_ptr<DashImportBranch>);
  using DashImportRetire = void (*)(KernelState*, const Capture&) noexcept;
  static bool SameCapture(const Capture& a, const Capture& b) noexcept {
    return a.record_ && a.record_ == b.record_;
  }
  static bool HasActiveDashImport() noexcept;
  static bool CurrentDashStart(void*, const Capture&) noexcept;
  static bool FinishDashImportCall(void*, const Capture&, bool executed, uint32_t result) noexcept;
  static void ObserveDashCompleteEntry(void*) noexcept;
  static void RetireDashIfJoined(const Capture&) noexcept;
  // Reads the already attached Task birth observation, even after copy/Task
  // revocation. No new Task lookup and no public overlap or source authority.
  static bool OriginalTaskRetired(const Capture&) noexcept;
  // Read joined native eventless request receipts on the exact original
  // Capture. This cannot revive dispatch or grant guest buffer access.
  static bool OriginalTitleMediaRetired(const Capture&, uint32_t overlap) noexcept;
  enum class DashReadDestination { kInFlight, kCompleting, kPublished };
  static DashReadDestination DashReadDestinationOf(const Capture&) noexcept;
  // An original mode-2 worker creation rejection permits retaining the
  // selected heap-owned failure until actual stop. This is not packet free,
  // Task retirement, a successful cancellation or a source capability.
  static bool OriginalTitleMediaPostBirthFailureRetainable(
      const Capture&, uint32_t overlap) noexcept;
  static bool MatchesDashHostCallReturn(uint64_t base, size_t bytes,
                                     uint32_t offset, uint64_t actual) noexcept;
  static bool TryDashQueryInit(void*, const cpu::GuestFunction&, uint64_t host_return) noexcept;
  static bool TryDashMusicControl(void*, const cpu::GuestFunction&,
                                  uint64_t host_return) noexcept;
  static bool TryDashMusicSetup(void*, const cpu::GuestFunction&,
                               uint64_t host_return) noexcept;
  static bool TryDashMusicPlaylist(void*, const cpu::GuestFunction&,
                                   uint64_t host_return) noexcept;
  static bool TryDashMusicPlayerCall(void*, const cpu::GuestFunction&,
                                     uint64_t host_return) noexcept;
  static std::optional<Capture> BeginDashMusicProcessCall(void*,
      const FrameFact&, const ModuleFact&, const NativeMediaDashMusicTransport::Site&,
      uint32_t payload, const NativeMediaDashMusicTransport::Packet&) noexcept;
  static void NotifyDashMusicProcessRetired(const Capture&) noexcept;
  static bool MatchesDashQueryFactory(void*, uint32_t output, uint32_t message) noexcept;
  static std::unique_ptr<DashImportBranch> DashImportFromJitReturn(
      void*, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept;
  struct DashTitleReadBranch {
    ModuleFact title;
    uint64_t foreground_generation;
    FrameFact frame;
    uint32_t browser, record_index, record_offset, record;
    uint32_t row_count_slot, rows_slot, row_bytes;
    std::array<uint32_t, 6> arguments;
    bool video_owner = false;
    uint32_t video_phase = 0, video_row_count = 0;
    bool consumes_folder_result = false;
    std::optional<NativeMediaDashMusicQuery::Phase> music_phase;
  };
  static std::optional<DashTitleReadBranch> DashTitleReadFromJitReturn(
      void*, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept;
  class DashVideoStartBranch {
   public:
    const ModuleFact& title() const noexcept { return title_; }
    uint64_t foreground_generation() const noexcept { return foreground_generation_; }
    const FrameFact& frame() const noexcept { return frame_; }
    const std::array<uint32_t, 6>& arguments() const noexcept { return arguments_; }
    const std::array<uint32_t, 5>& words() const noexcept { return words_; }
   private:
    friend class NativeXmsgProvenance;
    DashVideoStartBranch() = default;
    ModuleFact title_;
    uint64_t foreground_generation_ = 0;
    FrameFact frame_;
    std::array<uint32_t, 6> arguments_{};
    std::array<uint32_t, 5> words_{};
    const void* context_ = nullptr;
  };
  using DashVideoDispatchCallback = bool (*)(void*, const DashVideoStartBranch&);
  using DashVideoRetireCallback = void (*)(KernelState*, const Capture&) noexcept;
  static std::optional<DashVideoStartBranch> DashVideoStartFromJitReturn(
      void*, const cpu::GuestFunction&, uint64_t host_return) noexcept;
  static std::optional<Capture> BeginDashVideoStart(
      void*, const DashVideoStartBranch&) noexcept;
  static bool CurrentDashVideoStart(void*, const Capture&) noexcept;
  struct DashVideoDispatch {
    Capture capture;
    std::shared_ptr<const DispatchFact> fact;
  };
  static std::optional<DashVideoDispatch> CurrentDashVideoDispatch(void*) noexcept;
  enum class DashVideoStartDisposition { kNotEntered, kNativeReturned, kRetained };
  static DashVideoStartDisposition FinishDashVideoStart(
      void*, const Capture&, bool executed, uint32_t result) noexcept;
  static bool DashVideoStartRetired(const Capture&) noexcept;
  static void NotifyDashVideoIfRetired(const Capture&) noexcept;

  static std::optional<Capture> BeginDashTitleReadStart(
      void*, const DashTitleReadBranch&, FrameFact ordinal_entry,
      const NativeMediaTitleReadRequest&) noexcept;
  static void FinishDashTitleReadOrdinal(const Capture&, uint32_t result) noexcept;
  static void ObserveDashTitleCompleteEntry(void*) noexcept;
  static void ObserveDashTitleTerminalInstruction(void*, uint32_t address) noexcept;
  static void ObserveDashTitleWorkerCreate(void*, uint32_t address) noexcept;
  static void NotifyDashTitleReadIfRetired(const Capture&) noexcept;
  static void ObserveDashTitleTaskRetired(KernelState*,
      const std::shared_ptr<const identity_detail::NativeTaskTerminalReceipt>&) noexcept;
  static bool CurrentDashTitleReadStart(void*, const Capture&) noexcept;
  struct DashTitleReadDispatch {
    Capture capture;
    std::shared_ptr<const DispatchFact> fact;
  };
  // Return a claimed capture even if its expected provider fact became
  // unavailable. That scope cannot fall through to an unrelated FA route.
  static std::optional<DashTitleReadDispatch> CurrentDashTitleReadDispatch(void*) noexcept;
  struct DashTitleCancelBranch {
    ModuleFact title;
    uint64_t foreground_generation;
    FrameFact frame;
    uint32_t browser, record_offset, record, overlap;
    bool video_owner = false;
    bool music_owner = false;
    bool music_playback = false;
  };
  struct DashTitleCancelEntryFact {
    ModuleFact title;
    uint64_t foreground_generation;
    FrameFact frame;
    const void* context;
    const void* thread_state;
    const void* thread;
    uint32_t browser, record_offset, record, overlap;
    bool video_owner = false;
    bool music_playback = false;
  };
  static std::optional<DashTitleCancelEntryFact>& DashTitleCancelEntryCell() noexcept;
  static bool BindDashTitleReadCancel(void*, const Capture&, const DashTitleCancelBranch&) noexcept;
  // Pre-entry host rollback removes only the proposed cancel, not the
  // original read or any packet/Task reference.
  static bool WithdrawUnenteredDashTitleCancel(
      const Capture&, const DashTitleCancelBranch&) noexcept;
  static bool DashTitleCancelSettled(const Capture&, const DashTitleCancelBranch&) noexcept;
  static void ObserveDashTitleNativeCancelEntry(void*) noexcept;
  static void ObserveDashTitleNativeCancelReturn(void*) noexcept;
  static void ObserveDashTitleCancelInstruction(void*, uint32_t address) noexcept;
  // The nested BL overwrites the incoming host PC. Consume the exact entry
  // observation and the actual inner thunk's independent host return once.
  static std::optional<DashTitleCancelBranch> TakeDashTitleCancelFromJit(
      void*, const cpu::GuestFunction& actual_extern, uint64_t wrapper_host_return) noexcept;
  friend class test::NativeXmsgProvenanceTestAccess;
  // One observer of an exact admitted FB request. The notification may run
  // immediately when this capture has already lost its dispatch facts. It
  // reports metadata withdrawal only. The listener must carry weak ownership
  // and must not perform guest work or rely on an ambient thread/context.
  // Native hooks keep their rundown borrow through the handoff.
  static bool SubscribeToTerminal(const Capture&,
                                  std::function<void()> on_terminal) noexcept;
  struct TerminalNotice;
  // Optional diagnostic values from ONE existing retained-stop predicate.
  // Scalar-only, caller-owned; no native/Kernel/config lifetime or authority.
  struct RetainedStopObservation {
    bool available=false,stopping=false,retired=false,result=false;
    uint64_t hooks=0;
  };
  bool RetainedForActualKernelStop(RetainedStopObservation*) const noexcept;
  enum class StopDisposition { kBusy, kDrained, kRetained };
  StopDisposition JoinHookStackForStop(
      std::chrono::steady_clock::time_point deadline,
      RetainedStopObservation*) const noexcept;
  // One source-neutral original TITLE producer, observed before its real Task
  // call. The common Task owner still issues the sole allocation Birth and
  // independently authenticates code, output and all later native lifecycle.
  struct IdentityServiceEnvelope {
    RootFact root;uint64_t capture=0,copy=0;
    uint32_t envelope=0,argument=0,overlap=0,task=0;
    uint64_t birth=0,origin=0;
  };
  static std::optional<IdentityServiceEnvelope> IdentityServiceRequest(
      const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  // The real CD588 successful pending-pair handoff is distinct from the
  // temporary dispatch Task. These private methods never restore generic
  // Live/CurrentDispatch or permit a freed Task to execute again.
  static bool TransferIdentityServiceEnvelope(void*,
      const std::shared_ptr<NativeXmsgIdentityServiceLink>&,
      const std::shared_ptr<NativeProfileIdentityOwner::IdentityServiceOrigin>&,
      const IdentityServiceEnvelope&,FrameFact acceptance,
      uint32_t pending_request,uint32_t pending_overlap) noexcept;
  static std::optional<IdentityServiceEnvelope> AcceptedIdentityServiceEnvelope(
      const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  static std::shared_ptr<const DispatchFact> IdentityServiceDispatch(
      void*,const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  static void ReleaseIdentityService(const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  static std::atomic<bool>* IdentityServiceAvailability(
      const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  static std::atomic<bool>* IdentityServiceDispatchAvailability(
      const std::shared_ptr<NativeXmsgIdentityServiceLink>&) noexcept;
  struct TitleTaskProducerFact {
    RootFact root;
    FrameFact frame;
    uint64_t capture=0, copy=0;
    uint32_t actual_process=0, callback=0, argument=0, parameters=0, output=0;
    bool requires_terminal_receipt=false;
  };
  static std::optional<TitleTaskProducerFact> CaptureTitleTaskProducer(
      void* actual_context,uint32_t actual_function) noexcept;
  struct Config {
    std::shared_ptr<const NativeSystemUiStartupCatalog> catalog;
    std::shared_ptr<NativeImportDomain> domain;
    std::shared_ptr<NativeSystemAllocationAuthority> allocation;
    // Registered only when the family can own original provider, backing,
    // and terminal lifetime. Only the System content plan binds this pair.
    DashImportDispatch dash_import_dispatch = nullptr;
    DashImportRetire dash_import_retire = nullptr;
    DashVideoDispatchCallback dash_video_dispatch = nullptr;
    DashVideoRetireCallback dash_video_retire = nullptr;
  };
  static std::shared_ptr<NativeXmsgProvenance> CreateBeforeWorkers(
      Config, std::string* error);
  static std::shared_ptr<NativeXmsgProvenance> Lookup(KernelState*);
  // Metadata-only factual whole-kernel-stopped revocation, never guest cleanup.
  bool RetireAfterActualKernelStop() noexcept;
  struct State;
  explicit NativeXmsgProvenance(std::shared_ptr<State>);
  std::shared_ptr<State> state_;
};
// Strong typed handle for this existing copied-envelope observation only.
// The Record holds a weak origin, so no Record/capsule ownership cycle exists.
class NativeXmsgIdentityServiceLink final {
 private:
  friend class NativeXmsgProvenance;
  NativeXmsgProvenance::Capture capture_;
};
}  // namespace xe::kernel
#endif
