/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_MEDIA_SERVICE_H_
#define XENIA_KERNEL_NATIVE_MEDIA_SERVICE_H_
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include "xenia/kernel/guest_runtime.h"
#include "xenia/kernel/native_xmsg_provenance.h"
#include "xenia/xbox.h"
#include "xenia/cpu/ppc/ppc_context.h"
namespace xe { class Memory; class NativeAvatarBackingLease; namespace vfs { class File; struct FileOpenContext; } }
namespace xe::kernel {
namespace util { class GuestIoNativeMediaFactoryScope; }
namespace xam { class SelectedMediaSourceProof; class SelectedMediaUse; }
class KernelState;
class NativeContentStorageDriver;
class UserModule;
class XThread;
class XObject;
class XFile;
template <typename T> class object_ref;
namespace test { class NativeMediaDirectTestAccess; }
class NativeImportDomain;
class NativeSystemAllocationAuthority;
class NativeSystemUiStartupCatalog;
class NativeSystemUiService;
class NativeSystemTaskContinuation;
class NativeMediaObjectCreation;
class NativeMediaObjectInsertion;
class NativeMediaObjectFree;
struct NativeMediaQueryMessage;
class NativeMediaTitleReadRequest;
namespace xboxkrnl { class NativeMediaCountedBodyAccess; }
// One existing SYSTEM service owns the original FA/USB/cursor protocol. Native
// objects, headers, query rows, sync/async dispatch and codecs stay native.
// Source publication/processing, actual attachment/token creation, query init,
// handle admission, read completion, close and body free are separate facts.
class NativeMediaService final : public std::enable_shared_from_this<NativeMediaService> {
 public:
  ~NativeMediaService();
  // Null is unrelated; a selected exact family with an unavailable origin
  // returns a truthful error rather than manufacturing an empty host enum.
  static std::optional<uint32_t> TryEnumerationOnOriginalCaller(
      KernelState*,uint16_t ordinal,std::span<const uint32_t>) noexcept;
  static std::optional<uint32_t> TryMessageOnOriginalCaller(
      KernelState*,uint16_t ordinal,std::span<const uint32_t>) noexcept;
  // Used by the generic cancel export before it can return from an
  // event-only wait on the public overlap of an original FA worker.
  static void CheckFallbackCancel(KernelState*, uint32_t overlap) noexcept;
  // Authenticated fixed entry/own-return observations only. No fake PCR,
  // process, native Task, attachment counter, slot or service initialization.
  static constexpr bool HooksFunction(uint32_t address) {
    switch(address) {
      case 0x816F0F78: case 0x816F1040: case 0x816F1070:
      case 0x816F1200: case 0x816A2F88: case 0x816A2CF0: case 0x816A2FF8:
      case 0x81863628:
      case 0x81862240: return NativeXmsgProvenance::kDashTitleReadOwnsRetirement;
      case 0x81706478: case 0x81862318:
      case 0x8187AE98: case 0x818621F0: return true;
      default: return false;
    }
  }
  static uint64_t GuardEntry(void*,uint64_t) noexcept;
  static void ObserveReturn(void*,uint64_t) noexcept;
  static void ObserveImportedProviderReturn(void*,uint32_t cut) noexcept;
  static void ObserveDashTitleReadInstruction(void*, uint32_t cut) noexcept;
  static void BeforeCompletionPublication(void*) noexcept;
  // Enabled only after the selected Stock VideoScene and actual XMF worker
  // open and rundown have been observed in the same installed 17559 run.
  static constexpr bool kEnableStockDashVideoOpen = true;
  struct StockVideoSite {
    uint32_t function, address, word;
  };
  static constexpr StockVideoSite kStockVideoSites[] = {
      {0x922B0448, 0x922B0504, 0x7C7A1B79},  // Actual selected response copied.
      {0x9217FEA8, 0x9217FEC0, 0x914305F4},  // Before original pending publication.
      {0x921847F0, 0x92184814, 0x93DF05F4},  // Transfer pending borrow before native clear.
      {0x921847F0, 0x92184910, 0x481DB569},  // Actual XMF descriptor consumed.
      {0x921847F0, 0x92184914, 0x3880FFFF},  // Synchronous player call returned.
      {0x9235FE78, 0x9235FEB8, 0x4BFFFCD1},  // Real player and descriptor.
      {0x92355880, 0x92355960, 0x4E800421},  // Actual XMF wrapper and core.
      {0x9238FC80, 0x9238FECC, 0x817E0008},  // Original owned URI copy returned.
      {0x92390EB0, 0x92390F64, 0x807F0008},  // Actual worker handle before resume.
      {0x9238F2B0, 0x9238F428, 0x4E800421},  // Actual worker-owned core Open.
      {0x9238F2B0, 0x9238F42C, 0x7C7E1B79},  // That Open returned to its worker.
      {0x92434578, 0x924345BC, 0x480D5E1D},  // Plain local backend's exact caller.
      {0x922AFE80, 0x922AFE9C, 0x91430000},  // Original scene allocation reused.
      {0x922AFD78, 0x922AFD78, 0x7D8802A6},  // Original scene exit and cleanup.
      {0x9238D8B0, 0x9238DACC, 0x807F0208},  // Original core stop and URI free.
  };
  static void ObserveStockVideoInstruction(void*, uint32_t) noexcept;
  enum class DashVideoFileOpenDisposition { kUnrelated, kAdmitted, kKnownUnavailable };
  struct DashVideoFileOpenAdmission {
    std::string path;
    std::shared_ptr<xam::SelectedMediaUse> use;
  };
  static DashVideoFileOpenDisposition CaptureDashVideoFileOpen(
      KernelState*, vfs::FileOpenContext&, DashVideoFileOpenAdmission&) noexcept;
  // Receipts wrap actual existing object-manager calls; ordinary and all
  // other native CountedBody roles are untouched. Destructors execute no PPC.
  static std::unique_ptr<NativeMediaObjectCreation> CaptureObjectCreation(
      KernelState*,const cpu::ppc::PPCContext*,uint32_t type,uint32_t size,
      uint32_t output) noexcept;
  static std::shared_ptr<NativeMediaObjectInsertion> CaptureObjectInsertion(
      KernelState*,const cpu::ppc::PPCContext*,uint32_t body,uint32_t output) noexcept;
  static std::unique_ptr<NativeMediaObjectFree> CaptureObjectFree(
      KernelState*,const cpu::ppc::PPCContext*,uint32_t body,uint32_t type,
      uint32_t allocation,uint32_t free_procedure) noexcept;
  // Existing actual IO producer, before its new guest handle is published.
  // An unrelated open is unchanged. A claimed direct C open must retain the
  // exact previously admitted selected Device; no post-lookup adoption.
  static X_STATUS ValidateDirectFileOpen(KernelState*,const vfs::File&,
                                         uint32_t guest_output) noexcept;
  static void ObserveDirectFileOpen(KernelState*,const object_ref<XFile>&,
                                    uint32_t guest_output) noexcept;
  void BeginStop() noexcept;
  // Actual callbacks/entered calls/tasks drained. Unavailable-backend body
  // resources may remain for verified stopped-Kernel rundown; this is NOT a
  // successful native Close/free/readiness receipt.
  bool Drained() const noexcept;
  // Only classified, original mode-2 worker-creation failures may wait for
  // the existing joined CPU/GPU stop boundary without claiming native drain.
  bool RetainedForActualKernelStop() const noexcept;
 private:
  friend class NativeContentStorageDriver;
  static void CompleteStorageAttachment(
      KernelState*, NativeContentStorageDriver&, uint64_t cookie,
      uint32_t native_id,
      const std::shared_ptr<const xam::SelectedMediaSourceProof>& source) noexcept;
  friend class NativeSystemUiService;
  friend class NativeXmsgProvenance;
  // Kept inaccessible from the exported handlers until all original
  // Start/callback/cancel observations join the existing common ledger.
  struct DashTitleRead;
  static bool DispatchDashTitleRead(void*, const NativeXmsgProvenance::DashTitleReadBranch&) noexcept;
  static bool EnterDashTitleReadOrdinal(void*) noexcept;
  static bool ReturnDashTitleReadOrdinal(void*) noexcept;
  static bool ReturnDashTitleReadBackend(void*) noexcept;
  static std::optional<std::array<uint32_t, 3>> DashTitleReadCompletionInput(
      void*, const NativeXmsgProvenance::DashTitleReadDispatch&) noexcept;
  static void RetireDashTitleReadCapture(KernelState*, const NativeXmsgProvenance::Capture&) noexcept;
  static void ReleaseDashTitleReadClientBacking(
      KernelState*, const NativeXmsgProvenance::Capture&) noexcept;
  static std::shared_ptr<DashTitleRead> ReserveDashTitleRead(
      void*, const NativeXmsgProvenance::DashTitleReadBranch&) noexcept;
  enum class DashTitleCancelResult { kFallback, kNativeReturned, kUncertain };
  static DashTitleCancelResult DispatchDashTitleReadCancel(void*,
      const NativeXmsgProvenance::DashTitleCancelBranch&) noexcept;
  [[noreturn]] static void FailOwnedDashTitleCancel() noexcept;
  static std::shared_ptr<DashTitleRead> ReserveDashTitleReadCancel(
      void*, const NativeXmsgProvenance::DashTitleCancelBranch&) noexcept;
  bool RetireDashTitleRead(const std::shared_ptr<DashTitleRead>&) noexcept;
  static bool DispatchDashQueryInit(void*, uint32_t caller, uint64_t foreground_generation,
                                    uint64_t module_generation) noexcept;
  static bool DispatchDashMusicControl(void*, const NativeMediaDashMusicControl::Site&,
      uint32_t sp, const std::array<uint32_t, 5>&, const object_ref<UserModule>&) noexcept;
  static void DispatchDashMusicSetup(void*, const NativeMediaDashMusicSetup::Site&,
      uint32_t sp, const std::array<uint32_t, 6>&, const object_ref<UserModule>&) noexcept;
  static void DispatchDashMusicPlaylist(void*, uint32_t message, uint32_t payload,
      uint32_t handle, const object_ref<UserModule>&) noexcept;
  static void ReadDashMusicPlaylist(void*, const std::array<uint32_t, 6>&,
      const object_ref<UserModule>&) noexcept;
  static void DispatchDashMusicProcessCall(void*, const NativeXmsgProvenance::FrameFact&,
      const NativeMediaDashMusicTransport::Site&, const std::array<uint32_t, 4>&,
      const object_ref<UserModule>&) noexcept;
  static void DispatchDashMusicStatus(void*, const NativeMediaDashMusicStatus::Site&,
      uint32_t payload, const object_ref<UserModule>&) noexcept;
  static void RetireDashMusicProcessCall(KernelState*,
      const NativeXmsgProvenance::Capture&) noexcept;
  static bool DispatchDashSourceList(void*, const cpu::GuestFunction&,
      std::unique_ptr<NativeXmsgProvenance::DashImportBranch>) noexcept;
  static void RetireDashSourceList(KernelState*, const NativeXmsgProvenance::Capture&) noexcept;
  static bool DispatchDashVideoStart(void*, const NativeXmsgProvenance::DashVideoStartBranch&);
  static void RetireDashVideoStart(KernelState*, const NativeXmsgProvenance::Capture&) noexcept;
  friend class test::NativeMediaDirectTestAccess;
  friend class util::GuestIoNativeMediaFactoryScope;
  friend class NativeSystemTaskContinuation;
  friend class NativeMediaObjectCreation;
  friend class NativeMediaObjectInsertion;
  friend class NativeMediaObjectFree;
  friend class xboxkrnl::NativeMediaCountedBodyAccess;
  struct Config {
    std::shared_ptr<const NativeSystemUiStartupCatalog> catalog;
    std::shared_ptr<NativeImportDomain> domain;
    std::shared_ptr<NativeSystemAllocationAuthority> allocation;
  };
  static std::shared_ptr<NativeMediaService> CreateBeforeWorkers(Config,std::string*);
  static std::shared_ptr<NativeMediaService> Lookup(KernelState*);
  bool BindContinuation(std::shared_ptr<NativeSystemTaskContinuation>);
  bool ObserveFeReady(XThread&,std::string*);
  bool OwnsScheduledWork(uint64_t serial) const noexcept;
  bool FactoryPublicationCurrent(uint64_t serial,uint32_t handle,const Memory&) const noexcept;
  void FactoryPublicationCommitted(uint64_t serial,uint32_t value) noexcept;
  static std::shared_ptr<const NativeAvatarBackingLease> BorrowDirectBacking(
      Memory&,uint32_t message,uint32_t payload,std::span<const uint32_t>);
  static std::shared_ptr<const NativeAvatarBackingLease> BorrowQueryInitBacking(
      Memory&,const NativeMediaQueryMessage&,uint32_t payload,std::span<const uint32_t>);
  // Shared parent backing only. The original caller owns its suballocations,
  // and this lease cannot authorize native Start, publication or destruction.
  static std::shared_ptr<const NativeAvatarBackingLease> BorrowTitleReadBacking(
      Memory&, const NativeMediaTitleReadRequest&);
  bool StepOnBootstrap(XThread&) noexcept;
  bool StopOnBootstrap(XThread&) noexcept;
  // Same service's actual joined CPU/Kernel stop boundary, while Memory and
  // table still exist. Never selected by a stop-request bool or destructor.
  bool RetireAfterActualKernelStop() noexcept;
  struct State;
  explicit NativeMediaService(std::shared_ptr<State>);
  std::shared_ptr<State> state_;
};
} // namespace xe::kernel
#endif
