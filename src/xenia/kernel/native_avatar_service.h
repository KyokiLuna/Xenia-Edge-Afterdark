/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_AVATAR_SERVICE_H_
#define XENIA_KERNEL_NATIVE_AVATAR_SERVICE_H_
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/kernel/guest_runtime.h"
#include "xenia/kernel/native_system_title_heap_data.h"
#include "xenia/kernel/native_system_ui_public_calls.h"
#include "xenia/kernel/xam/content_source.h"
#include "xenia/xbox.h"
namespace xe::vfs { struct FileOpenContext; }
namespace xe::kernel {
class GuestRuntimeCallExecutor;
class KernelState;
class NativeImportDomain;
class NativeProfileIdentityOwner;
class NativeSystemAllocationAuthority;
class NativeSystemContent;
class NativeSystemUiService;
class NativeSystemUiStartupRuntime;
class NativeSystemUiStartupCatalog;
class XThread;
namespace xam { class ProfileSettingsReadProvider; }
namespace test { class NativeAvatarServiceTestAccess; }
// The native 17559 engine owns geometry, allocators, jobs and callback ABI.
// This owner retains the actual caller/source/backing through its native
// protocol. One F2 engine per Kernel/root, with one exclusive title lease;
// resident F3 is independent. It never creates a Task/TLS or a renderer.
class NativeAvatarService final
    : public std::enable_shared_from_this<NativeAvatarService> {
 public:
  ~NativeAvatarService();
  // Inactive means no explicit owned avatar family. Once installed, a denied
  // or failed call cannot fall back to a fabricated HLE avatar result.
  static NativeSystemUiPublicCallResult TryInvokeOnOriginalCaller(
      KernelState*, NativeSystemUiPublicCall, std::span<const uint64_t>) noexcept;
  // Route a live avatar request through its original XMsg cancellation.
  static std::optional<uint32_t> TryCancelRequest(KernelState*, uint32_t overlap,
                                                  uint32_t wait) noexcept;
  // Fixed native-entry guard, used before ANY original PPC instruction, and
  // paired own normal-return observation. Default/absent plans are unchanged.
  // A false result has already supplied a truthful ABI error in guest r3.
  static uint64_t GuardEntry(void*, uint64_t address) noexcept;
  static void ObserveReturn(void*, uint64_t address) noexcept;
  // Fixed HIR builtin immediately before the source-pinned original Status
  // store. Retires caller backing only; no status-derived readiness or APC
  // delivery claim and no release of native job/Task/module drain ownership.
  static void BeforeCompletionPublication(void*) noexcept;
  struct CacheInstruction {
    uint32_t function, address, word;
  };
  static constexpr std::array<CacheInstruction, 7> kCacheInstructions{{
      {0x816EE270, 0x816EE3A0, 0x4BFB4E29}, // FE profile open producer
      {0x816EEB78, 0x816EEBE4, 0x4BFB45E5}, // FE profile close producer
      {0x816857F0, 0x816857F0, 0x7D8802A6}, // FE open worker entry
      {0x81682F20, 0x81682F20, 0x7D8802A6}, // FE close worker entry
      {0x81680128, 0x816802D8, 0x93DA0000}, // Original cached mount output
      {0x81680FC0, 0x81681148, 0x7FA3EB78}, // Logical close retains the context
      {0x81680FC0, 0x81681144, 0x48000010}, // Original raw NtClose returned
  }};
  static constexpr bool HooksCacheCloseFunction(uint32_t at) {
    return at == 0x81682F20 || at == 0x81680FC0 || at == 0x8167C628;
  }
  static void ObserveCacheInstruction(void*, uint32_t address) noexcept;
  enum class CacheIo { kOpen, kMount, kDismount };
  // Diagnostic only. Join real syscall returns to the active original
  // provider instead of inferring an open or close from its message.
  static void ObserveCacheIo(KernelState*, CacheIo, X_STATUS) noexcept;
  // Carries only the matched original open into its existing host-I/O call.
  class CacheOpen final {
   public:
    ~CacheOpen();
    X_STATUS PrepareOnOriginalIo(vfs::FileOpenContext&) noexcept;
    X_STATUS RefusedOnOriginalIo(vfs::FileOpenContext&, X_STATUS) noexcept;
   private:
    friend class NativeAvatarService;
    struct Data;
    explicit CacheOpen(std::unique_ptr<Data>);
    std::unique_ptr<Data> data_;
  };
  static std::shared_ptr<CacheOpen> CaptureCacheOpen(
      KernelState*, std::string_view, const vfs::FileOpenContext&) noexcept;
  static std::shared_ptr<CacheOpen> CaptureReusedCacheOpen(
      KernelState*, std::string_view, const vfs::FileOpenContext&) noexcept;
  struct MipJobSite { uint32_t address, word; };
  static constexpr std::array kMipJobSites{
      MipJobSite{0x92140F24, 0x817F0020}, MipJobSite{0x9213D458, 0x7D8802A6},
      MipJobSite{0x927588F4, 0x817F0020}, MipJobSite{0x92754E18, 0x7D8802A6}};
  static void ObserveMipJobInstruction(void*, uint32_t address) noexcept;
  static constexpr uint32_t kContentClose = 0x816EEB78;
  static constexpr bool HooksFunction(uint32_t at) {
    if (HooksCacheCloseFunction(at)) return true;
    switch (at) {
      case kContentClose:
      case 0x816755E8: case 0x81674940: case 0x81674A70:
      case 0x81674CC0: case 0x81964E20:
      case 0x81674AD8: case 0x81675258: case 0x81674950:
      case 0x81674DE0: case 0x816752F0: case 0x81675358:
      case 0x81674B70: case 0x81674C18: case 0x81964D80: case 0x81964DD0:
      case 0x81674D48: case 0x81964E70: case 0x81968390: case 0x81977310:
      case 0x816A2CF0: case 0x816A2A48: case 0x816A2C80:
      case 0x816A2588: case 0x819657E0: case 0x819659D0:
      case 0x81965AC0: case 0x81981740: case 0x81981560:
      case 0x819652F8: case 0x81965040: case 0x819650F8:
      case 0x816BD7A0: case 0x816BCC38: case 0x816BCD08:
      case 0x816BCF60: case 0x816BD6A0: case 0x8196B5F0:
      case 0x8197BEB0: case 0x816BD620: case 0x816BD4D8:
      case 0x816BD560: case 0x816BA440:
      case 0x816BDE90: case 0x816BD270: case 0x81982088: return true;
      default: return false;
    }
  }
  // Common content bridge joins only the real admitted F2 package-open call.
  // A null optional leaves unrelated native/HLE content behavior unchanged.
  static std::optional<uint32_t> TryOpenAssetPack(
      KernelState*, uint32_t user, std::string_view root,
      std::string_view package, uint32_t flags, uint32_t unknown,
      uint32_t license_output, uint32_t overlap) noexcept;
  static std::optional<uint32_t> TryCloseAssetPack(
      KernelState*, std::string_view root, uint32_t overlap) noexcept;
  void BeginStop() noexcept;
  // External host observer only; native close must have run while the actual
  // SYSTEM bootstrap, scheduler, callbacks and providers were still healthy.
  bool Drained() const noexcept;

 private:
  friend class GuestRuntimeCallExecutor;
  friend class NativeSystemUiService;
  // Advisory scalar receipts (including first uncertainty) only, at verified
  // Service host phases outside guest fibers and GCRC. No lifetime lookup.
  void ReportDiagnosticsOnHost(const char* boundary) const noexcept;
  friend class NativeProfileIdentityOwner;
  friend class NativeSystemUiStartupRuntime;
  friend class test::NativeAvatarServiceTestAccess;
  // Opaque source-observed creation admission for original load/unload Control
  // or Init Request Start→Schedule→B9A18. The legacy type name also covers
  // creation; it carries no profile/source/read authority.
  // Capture may validate owners; Matches is pure captured scalar metadata and
  // can be rechecked under identity's mutex. Destroy holders outside locks.
  class CleanupTaskCreationProof final {
   public:
    bool Matches(const cpu::ppc::PPCContext&) const noexcept;
    bool IsUnload() const noexcept;
   private:
    friend class NativeAvatarService;
    friend class NativeProfileIdentityOwner;
    // Only the primary's factual stopped-retirement lane, never native proof.
    // Revoke resource fields in place so escaped metadata aliases are inert.
    void RetireAfterActualKernelStop() const noexcept;
    struct Data;
    explicit CleanupTaskCreationProof(std::shared_ptr<Data>);
    std::shared_ptr<Data> data_;
  };
  static std::shared_ptr<const CleanupTaskCreationProof>
      CaptureOwnedTaskAllocation(KernelState*,const cpu::ppc::PPCContext&) noexcept;
  struct Config {
    KernelState* kernel = nullptr;
    std::shared_ptr<GuestRuntimeCallExecutor> calls;
    std::shared_ptr<NativeImportDomain> domain;
    std::shared_ptr<NativeSystemAllocationAuthority> allocation;
    std::shared_ptr<const NativeSystemContent> content;
    std::shared_ptr<const xam::ProfileSettingsReadProvider> profile_reader;
    NativeSystemPreparedTitle title;
  };
  static std::shared_ptr<NativeAvatarService> Create(Config, std::string*);
  bool InstallCacheCloseOwner(std::shared_ptr<const NativeSystemUiStartupCatalog>, std::string*);
  // The existing owned frontend Task retains its genuine reference throughout
  // this synchronous FE scope. Native entry/own-return observations prove the
  // resident builtin lifecycle; none of these methods supplies asset authority.
  bool PrepareFrontendResident(XThread&, uint32_t owned_task, uint32_t argument,
                               std::string*);
  bool ObserveFrontendResident(XThread&, uint32_t owned_task,
                               const GuestRuntime::ExecutionResult&,
                               std::string*);
  // Existing deferred plan roles adopt those once-only native receipts AFTER
  // the actual queued lookup/open proves the package source. No setup/init PPC.
  bool AdoptStartup(std::string_view identity, XThread&, std::string*);
  // Explicit failure path, still on the same healthy frontend Task and before
  // allocation admission closes. Real original unload or truthful retention.
  bool AbortFrontendResident(XThread&, uint32_t owned_task) noexcept;
  // After BeginStop and BEFORE this same actual SYSTEM bootstrap can return.
  // Original Shutdown schedules/waits its own real native close Task. There is
  // no destructor PPC or arbitrary reuse of startup/diagnostic continuations.
  bool ShutdownOnBootstrap(XThread&) noexcept;
  // Only an ALREADY strictly Drained owner, at Service's actual CPU/IO/GPU
  // boundary. Revoke native holders even if host metadata escaped; no PPC or
  // uncertain/session/request abandonment, Close/free or fake shutdown fact.
  bool RetireAfterActualKernelStop() noexcept;
  static bool OwnsOriginalCall(GuestRuntimeCallExecutor*, XThread&,
                               NativeSystemUiPublicCall,
                               std::span<const uint64_t>);
  static std::shared_ptr<NativeAvatarService> Lookup(KernelState*);
  struct State;
  explicit NativeAvatarService(std::shared_ptr<State>);
  std::shared_ptr<State> state_;
};
}  // namespace xe::kernel
#endif
