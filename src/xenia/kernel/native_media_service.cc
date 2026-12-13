/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_media_service.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <limits>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>
#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/logging.h"
#include "xenia/base/mutex.h"
#include "xenia/base/native_system_ui_trace.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/guest_call_abi.h"
#include "xenia/emulator.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/guest_runtime_call_executor.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/native_content_storage_driver.h"
#include "xenia/kernel/native_import_domain.h"
#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_media_video_start_contract.h"
#include "xenia/kernel/native_media_counted_object.h"
#include "xenia/kernel/native_system_allocation_authority.h"
#include "xenia/kernel/native_system_task_continuation.h"
#include "xenia/kernel/native_system_ui_service.h"
#include "xenia/kernel/native_system_ui_startup.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/util/native_wait_snapshot.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xam/content_source.h"
#include "xenia/kernel/xam/selected_media_source_proof.h"
#include "xenia/kernel/xthread.h"
#include "xenia/kernel/xfile.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/file_open_context.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_ob.h"
#include "xenia/memory.h"
namespace xe::kernel {
namespace {
constexpr uint32_t kNotReady=0x8007139F,kAbort=0x80004004;
constexpr uint32_t kNativeFaDescriptor=0x81AA0E90,kNativeFaCallback=0x816FF868;
constexpr uint32_t kUsbVtable=0x816196D0,kMediaIndexVtable=0x81618930;
std::optional<uint32_t> Pointer(uint64_t value) {
  const auto low=uint32_t(value);
  return value==low || value==uint64_t(int64_t(int32_t(low)))?std::optional(low):std::nullopt;
}
std::optional<uint32_t> Word(Memory& memory,uint32_t at) {
  std::array<uint8_t,4> bytes;
  return internal::ReadNativeWaitSnapshot(memory,at,bytes)?
      std::optional(xe::load_and_swap<uint32_t>(bytes.data())):std::nullopt;
}
bool HashMatches(std::span<const uint8_t> bytes,std::string_view expected) {
  if(expected.size()!=64)return false;std::array<uint8_t,32> digest;
  mbedtls_sha256(bytes.data(),bytes.size(),digest.data(),0);
  constexpr char hex[]="0123456789abcdef";
  for(size_t n=0;n<digest.size();++n)
    if(expected[n*2]!=hex[digest[n]>>4] || expected[n*2+1]!=hex[digest[n]&15])return false;
  return true;
}
[[noreturn]] void FailUnsettledMedia(std::string_view reason) noexcept {
  XELOGE("{}", reason);
  xe::FlushLog();
  std::quick_exit(EXIT_FAILURE);
}
struct Frame {
  uint32_t thread=0,pcr=0,sp=0,lr=0,process=0,function=0;
  bool operator==(const Frame&) const=default;
  auto Key() const {return std::tuple(thread,pcr,sp,lr,function);}
};
std::optional<Frame> ActualFrame(KernelState& kernel,const cpu::ppc::PPCContext& context,uint32_t at) {
  if(!XThread::IsInThread())return {};
  auto* thread=XThread::GetCurrentThread();const auto sp=Pointer(context.r[1]),pcr=Pointer(context.r[13]),lr=Pointer(context.lr);
  if(!thread || !XThread::IsInThread(thread) || thread->kernel_state()!=&kernel ||
      context.kernel_state!=&kernel || context.processor!=kernel.processor() ||
      context.thread_state!=thread->thread_state() || thread->thread_state()->context()!=&context ||
      !sp || (*sp&15) || !pcr || *pcr!=thread->pcr_ptr() || !lr)return {};
  const auto process=thread->native_frame_thread_identity().process_type;
  if(process!=X_PROCTYPE_SYSTEM && process!=X_PROCTYPE_TITLE)return {};
  return Frame{thread->thread_id(),*pcr,*sp,*lr,uint32_t(process),at};
}
std::optional<std::string> NativeMassPath(Memory& memory,uint32_t pointer,bool separator) {
  std::array<uint8_t,15> bytes;
  const size_t size=separator?14:13;
  if(!pointer || !internal::ReadNativeWaitSnapshot(memory,pointer,std::span(bytes).first(size+1)))return {};
  if(bytes[size] || (separator && bytes[13]!='\\'))return {};
  std::string path(bytes.begin(),bytes.begin()+13);
  if(!path.starts_with(R"(\Device\Mass)") || path.back()<'0' || path.back()>'9')return {};
  return path;
}
struct NativeUsbSourceRow {
  std::array<uint8_t,15> path{};
  std::array<uint8_t,36> identity{};
  uint8_t kind=0;
  bool operator==(const NativeUsbSourceRow&) const=default;
  bool SelectableMass() const {
    constexpr std::string_view prefix=R"(\Device\Mass)";
    return std::equal(prefix.begin(),prefix.end(),path.begin()) &&
        path[12]>='0' && path[12]<='9' && path[13]=='\\' && !path[14];
  }
};
std::optional<NativeUsbSourceRow> ReadUsbSourceRow(Memory& memory,uint32_t object) {
  if(object>UINT32_MAX-0x1E4)return {};
  NativeUsbSourceRow row;
  if(!internal::ReadNativeWaitSnapshot(memory,object+0xC,row.identity) ||
     !internal::ReadNativeWaitSnapshot(memory,object+0x1D4,std::span(&row.kind,1)) ||
     !internal::ReadNativeWaitSnapshot(memory,object+0x1D5,row.path))return {};
  return row;
}
} // namespace

struct NativeMediaService::State {
  explicit State(Config value):config(std::move(value)),
      kernel(config.catalog->calls()->kernel()),root(config.domain->root()) {
    scopes.reserve(256);tokens.reserve(256);attachment_calls.reserve(64);token_calls.reserve(64);direct_calls.reserve(64);
    imported_calls.reserve(64);
  }
  Config config;
  KernelState* kernel=nullptr;
  const NativeImportDomain::Member root;
  const std::shared_ptr<const uint8_t> issuer=std::make_shared<const uint8_t>(0);
  std::shared_ptr<KernelState::UserModuleExecutionLease> root_code;
  NativeImportDomain::Operation resident_domain;
  std::shared_ptr<NativeContentStorageDriver> storage;
  // Service owns the transport strongly. Captured operations own this owner;
  // weak here avoids Owner->Continuation->Invocation->Owner cycles.
  std::weak_ptr<NativeSystemTaskContinuation> continuation;
  mutable std::mutex mutex;
  std::atomic<bool> ingress_closed{false},fe_observed{false},retired{false},uncertain{false};
  uint64_t next_serial=1;
  std::weak_ptr<NativeMediaService> service;
  struct Attachment;
  struct DashReadInitializer {
    Frame frame;
    uint32_t message, parent_lr;
    uint64_t foreground_generation, module_generation;
  };
  struct Cursor {
    explicit Cursor(const NativeMediaQueryFamily& query_family) : family(query_family) {}

    const NativeMediaQueryFamily& family;
    uint64_t serial=0;
    Frame factory;
    std::array<uint32_t,8> factory_arguments{};
    uint32_t original_output=0,scratch=0,body=0;
    bool allocation_observed=false,allocation_succeeded=false;
    bool factory_returned=false,factory_succeeded=false,delivered=false;
    bool selected=false,initialized=false,retire_ordinary=false;
    bool close_requested=false,close_in_flight=false,close_returned=false;
    bool close_message_entered=false,close_message_returned=false;
    bool cleanup_running=false,body_free_entered=false,body_free_returned=false;
    bool deferred_until_stopped=false,uncertain=false;
    uint32_t close_result=0x8007139F;
    uint32_t active=0;
    std::optional<Frame> cleanup_frame;
    std::optional<Frame> cleanup_caller;
    uint32_t cleanup_task=0;
    std::shared_ptr<NativeMediaObjectAdmission> admission;
    std::shared_ptr<NativeMediaObjectInsertion> insertion;
    std::shared_ptr<const NativeServiceBackingLease> output_backing;
    std::shared_ptr<xam::SelectedMediaUse> source_use;
    std::shared_ptr<const Attachment> selected_attachment;
    std::optional<DashReadInitializer> dash_read_initializer;
    uint32_t music_playlist = 0;
    uint64_t music_generation = 0;
  };

  struct Attachment {
    uint32_t object=0,kind=0;
    uint64_t serial=0;
    std::array<uint8_t,36> native_identity{};
    NativeContentStorageDriver::SelectedMediaProcessingReceipt processing;
    bool transitioning=false;
  };
  struct AttachmentCall {
    Frame frame;
    uint32_t object=0,remove=0;
    std::optional<std::string> input;
    std::optional<std::string> old_path;
    std::array<uint8_t,36> before_identity{};
    std::optional<NativeContentStorageDriver::SelectedMediaProcessingReceipt> processing;
    std::optional<NativeContentStorageDriver::SelectedMediaInsertionWitness> insertion;
  };
  struct Token {
    std::array<uint8_t,kNativeMediaSourceBytes> bytes{};
    std::weak_ptr<const Attachment> attachment;
    uint64_t attachment_serial=0;
  };
  struct TokenCall {
    Frame frame;
    uint32_t index=0,object=0,slot=0,output=0;
    std::shared_ptr<const Attachment> attachment;
  };
  // Direct original1F4 only. Caller output is staged until the actual new
  // File is paired with the prior source/device; native stream/File ownership
  // then survives this call through its genuine handle and I/O references.
  struct DirectCall {
    Memory* memory=nullptr;
    Frame frame;
    std::optional<Frame> backend;
    uint64_t serial=0;
    uint32_t message=0,original_payload=0,original_output=0,scratch=0;
    uint32_t stream=0,file_handle=0;
    std::optional<uint32_t> backend_result;
    bool publication_ready=false,delivered=false;
    bool uncertain=false;
    std::array<uint32_t,5> words{};
    std::shared_ptr<const NativeServiceBackingLease> backing;
    std::shared_ptr<const Attachment> attachment;
    std::shared_ptr<vfs::Device> device;
    std::vector<std::shared_ptr<xam::SelectedMediaUse>> source_uses;
    vfs::File* pending_file=nullptr;
    object_ref<XFile> file;
    ~DirectCall() { if(scratch && memory)memory->SystemHeapFree(scratch); }
  };
  std::vector<std::shared_ptr<DirectCall>> direct_calls;
  // The public import waits on a private event. The original stack request
  // and provider output ranges can outlive that wait from the host's point
  // of view. Their lease and the selected sources join both native paths.
  struct ImportedRow {
    uint32_t object=0,output=0;
    std::shared_ptr<const Attachment> attachment;
    std::shared_ptr<xam::SelectedMediaUse> source_use;
    bool transitioning=false;
  };
  struct ImportedCall {
    NativeXmsgProvenance::Capture capture;
    Frame caller;
    std::shared_ptr<const NativeServiceBackingLease> backing;
    std::shared_ptr<KernelState::UserModuleExecutionLease> title_code;
    std::array<uint32_t,5> words{};
    std::optional<Frame> backend;
    std::shared_ptr<const NativeXmsgProvenance::DispatchFact> dispatch;
    uint32_t manager=0;
    std::array<ImportedRow,kNativeMediaSourceMetadataCapacity> rows;
    std::optional<uint32_t> active_row;
    bool backend_returned=false;
  };
  std::vector<std::shared_ptr<ImportedCall>> imported_calls;
  struct StockVideoScene {
    NativeImportDomain::Member title;
    uint64_t foreground;
    Frame setup;
    NativeMediaDashVideoPath path;
    std::shared_ptr<const xam::SelectedMediaSourceProof> source;
    uint32_t address, scene_frame_sp;
    Frame manager;
    uint32_t descriptor = 0;
    uint32_t descriptor_uri = 0;
    uint32_t player = 0;
    uint32_t core = 0;
    uint32_t uri = 0;
    struct Worker {
      const XThread* identity = nullptr;
      uint32_t id = 0;
      uint32_t pcr = 0;
      uint32_t guest_object = 0;
      bool Matches(XThread& thread) const {
        return identity == &thread && id == thread.thread_id() &&
               pcr == thread.pcr_ptr() && guest_object == thread.guest_object();
      }
    } thread;
    uint32_t core_open_frame = 0;
    uint32_t backend_open_frame = 0;
    uint32_t backend_handle_out = 0;
    bool provider_succeeded = false;
    bool copied = false;
    bool submitted = false;
    bool claimed = false;
    bool valid = true;
    bool closed = false;
  };
  // These hold only selected proof metadata and guest values. Real File and
  // native worker lifetimes remain in the ordinary kernel/VFS owners.
  std::vector<std::shared_ptr<StockVideoScene>> stock_video_scenes;
  std::shared_ptr<StockVideoScene> stock_video_pending, stock_video_player;
  struct DashVideoCall {
    Frame caller;
    NativeXmsgProvenance::Capture capture;
    std::array<uint32_t, 6> arguments;
    std::array<uint32_t, 5> words;
    std::array<uint8_t, NativeMediaDashVideoPath::kDescriptorBytes> descriptor;
    std::optional<NativeMediaDashVideoPath> path;
    std::shared_ptr<const NativeServiceBackingLease> backing;
    std::shared_ptr<const Attachment> attachment;
    std::shared_ptr<xam::SelectedMediaUse> source_use;
    std::shared_ptr<KernelState::UserModuleExecutionLease> title_code;
    std::optional<Frame> provider, lookup;
    std::shared_ptr<const NativeXmsgProvenance::DispatchFact> dispatch;
    bool lookup_returned = false;
    bool provider_returned = false;
    bool start_returned = false;
    std::shared_ptr<StockVideoScene> stock_scene;
  };
  std::vector<std::shared_ptr<DashVideoCall>> dash_video_calls;
  bool VideoPathCodeCurrent(uint8_t subtype) const;
  bool StockVideoTitleCurrent(const StockVideoScene&, uint32_t address) const;
  bool ReserveStockVideoScene(cpu::ppc::PPCContext&, DashVideoCall&,
                             NativeImportDomain::Member title, uint64_t foreground) noexcept;
  void ObserveStockVideo(cpu::ppc::PPCContext&, uint32_t cut);
  void PruneStockVideoScenes();
  bool VideoSourceCurrentLocked(const DashVideoCall&) const;
  std::optional<bool> CheckDashVideoStart(cpu::ppc::PPCContext&);
  std::optional<bool> AdmitDashVideoProvider(cpu::ppc::PPCContext&);
  void ReturnDashVideoProvider(cpu::ppc::PPCContext&);
  std::optional<bool> ObserveDashVideoSourceLookup(cpu::ppc::PPCContext&, bool returning);
  // The one native media owner reserves both destination ranges and the
  // cursor's existing CountedBody lease. No second Task or source owner.
  std::vector<std::shared_ptr<DashTitleRead>> dash_title_reads;
  std::optional<bool> AdmitImportedBackend(const cpu::ppc::PPCContext&, const Frame&);
  bool EnterImportedStart(cpu::ppc::PPCContext&);
  std::optional<bool> EnterDashTitleReadStart(cpu::ppc::PPCContext&, const Frame&);
  std::optional<bool> AdmitDashTitleReadBackend(const cpu::ppc::PPCContext&, const Frame&);
  bool DashTitleReadSourceCurrent(const DashTitleRead&) const;
  std::optional<bool> ObserveDashTitleReadSourceLookup(cpu::ppc::PPCContext&, bool returning);
  bool DashTitleReadBackendCodeCurrent(uint32_t message) const;
  bool DashTitleFaRouteCurrent(uint32_t message, uint32_t branch) const;
  bool DashMusicControlCodeCurrent(const NativeMediaDashMusicControl::Site&) const;
  bool DashMusicRouteCurrent(uint32_t message, uint32_t fa_slot,
                             uint32_t state_slot, uint32_t provider) const;
  std::optional<uint32_t> DashMusicManager() const;
  bool RetireDashMusicOnBootstrap(XThread&);
  std::shared_ptr<ImportedCall> ImportedRowScope(const Frame&);
  bool ImportedRowMapping(const ImportedCall&, const Frame&, uint32_t slot,
                          uint32_t object, uint32_t output, uint32_t published) const;
  std::optional<bool> AdmitImportedRow(cpu::ppc::PPCContext&, const Frame&);
  void ReturnImportedRow(cpu::ppc::PPCContext&, const Frame&);
  void ReturnImportedBackend(cpu::ppc::PPCContext&, const Frame&);
  bool DirectClaim(const cpu::ppc::PPCContext&,uint32_t);
  bool EnterDirect(cpu::ppc::PPCContext&,const Frame&,bool& claimed);
  bool AdmitDirect(const cpu::ppc::PPCContext&,const Frame&,bool& claimed);
  void ObserveDirectBackendReturn(const cpu::ppc::PPCContext&);
  bool ReturnDirect(cpu::ppc::PPCContext&,const Frame&);
  bool DirectCodeCurrent() const {
    constexpr uint32_t code[]={0x816A2F88,0x81703738,0x818613D0,0x81861750,
      0x81862240,0x81862318,0x81863130,0x81863508,0x8187A5D8,0x8187F310,
      0x8187F3C0,0x81880538,0x81885DD0,0x81860E98,0x818610E8,0x818611A8,
      0x819CF4A0,0x819CF4D8,0x819D69B0,0x819CF630,0x819CF7E8,0x819CF4C0,
      0x819CF900,0x819CFB80,0x819D6A30};
    for(auto at:code)if(!RootCurrent(at))return false;
    if(!RootData(kUsbVtable,0x60) || !RootData(0x81619A10,0x64))return false;
    auto global=global_critical_region::AcquireDirect();
    return HashMatches({kernel->memory()->TranslateVirtual<const uint8_t*>(kUsbVtable),0x60},
        "5c9818db380352b02334ed82949462a635a1d080725643e89f5b73c1e0449ed1") &&
      HashMatches({kernel->memory()->TranslateVirtual<const uint8_t*>(0x81619A10),0x64},
        "8c7e3eada76d55f5de92e1230c535a3837a38d7c3ba72f283080e034477e8be6");
  }
  std::optional<Frame> DirectFileFrame(uint32_t output) const {
    auto* thread=XThread::IsInThread()?XThread::GetCurrentThread():nullptr;
    if(!thread || thread->kernel_state()!=kernel)return {};
    const auto* c=thread->thread_state()->context();
    const auto frame=ActualFrame(*kernel,*c,0x818610E8);
    if(!frame || frame->lr!=0x81861158 || frame->sp>UINT32_MAX-0x50 ||
        output!=frame->sp+0x50 || !Pointer(c->r[3]) || uint32_t(c->r[3])!=output)return {};
    return frame;
  }
  std::shared_ptr<DirectCall> DirectFileCaller(const Frame& frame) const {
    for(auto i=direct_calls.rbegin();i!=direct_calls.rend();++i) {
      const auto& call=*i;
      if(call->message==kNativeMediaSourceStream && call->backend &&
          !call->backend_result && call->frame.thread==frame.thread &&
          call->frame.pcr==frame.pcr && call->frame.process==frame.process &&
          frame.sp<call->backend->sp)return call;
    }
    return {};
  }
  // Weak source metadata only: no file/device/registry owner is cached here.
  std::map<uint32_t,std::shared_ptr<Attachment>> attachments;
  std::map<uint32_t,std::shared_ptr<Attachment>> pending_storage_attachments;
  std::vector<Token> tokens;
  std::vector<AttachmentCall> attachment_calls;
  std::vector<TokenCall> token_calls;
  enum class ScopeKind { kFactory,kGetPrivate,kRead,kInit,kReadMessage,kCloseMessage,kClose };
  struct Scope {
    Frame frame;
    ScopeKind kind;
    std::shared_ptr<Cursor> cursor;
    std::shared_ptr<const NativeServiceBackingLease> backing;
    uint32_t message=0,payload=0,native_task=0;
    std::array<uint32_t,8> query_words{};
    bool provider_entered=false;
  };
  std::vector<Scope> scopes;
  struct DashQueryInitialization {
    Frame caller;
    uint32_t message, payload;
    std::shared_ptr<KernelState::UserModuleExecutionLease> title_code;
  };
  // One original caller borrow per exact counted cursor. This keeps the
  // title module and cursor live across guest fiber switches and until the
  // actual caller and initialization scope have both returned.
  std::map<uint64_t, DashQueryInitialization> dash_initializations;
  struct DashMusicBuffer {
    uint32_t address = 0;
    uint32_t bytes = 0;
    std::shared_ptr<const NativeServiceBackingLease> backing;
  };
  struct DashMusicSession {
    uint64_t module_generation = 0;
    DashMusicBuffer playlist, rows, source;
  };
  DashMusicSession dash_music;
  bool active_music_setup = false;
  uint32_t active_music_controls = 0;
  struct DashMusicProcessCall {
    NativeXmsgProvenance::Capture capture;
    std::shared_ptr<KernelState::UserModuleExecutionLease> title_code;
    DashMusicBuffer playlist;
  };
  std::vector<std::shared_ptr<DashMusicProcessCall>> dash_music_process_calls;
  struct ScopedDashMusicAccess {
    State& state;
    std::shared_ptr<Cursor> cursor;
    uint32_t packet = 0;
    bool counted = false;
    ~ScopedDashMusicAccess() {
      if (packet) state.kernel->memory()->SystemHeapFree(packet);
      if (!counted) return;
      std::lock_guard lock(state.mutex);
      if (cursor) --cursor->active;
      --state.active_music_controls;
    }
  };
  std::map<uint64_t,std::shared_ptr<Cursor>> cursors;
  std::optional<uint64_t> scheduled_cleanup;

  std::shared_ptr<Cursor> ByBody(uint32_t body) const {
    for(const auto& [serial,cursor]:cursors)if(cursor->body==body && body && !cursor->body_free_entered && !cursor->admission->body_detached_.load())return cursor;
    return {};
  }
  std::shared_ptr<Cursor> ByWorkspace(uint32_t workspace) const {
    return workspace>=kNativeMediaEnumHeaderBytes?ByBody(workspace-kNativeMediaEnumHeaderBytes):nullptr;
  }
  std::shared_ptr<Cursor> ByHandle(uint32_t handle) const {
    for(const auto& [serial,cursor]:cursors)
      if(cursor->insertion && xboxkrnl::NativeMediaCountedBodyAccess::MatchesHandle(*cursor->insertion,handle))return cursor;
    return {};
  }
  std::shared_ptr<const Attachment> TokenAttachment(std::span<const uint8_t> token) const {
    if(token.size()!=kNativeMediaSourceBytes)return {};
    for(const auto& observed:tokens) {
      if(!std::equal(token.begin(),token.end(),observed.bytes.begin()))continue;
      const auto attachment=observed.attachment.lock();
      if(!attachment || attachment->serial!=observed.attachment_serial || attachment->transitioning)continue;
      const auto found=attachments.find(attachment->object);
      if(found!=attachments.end() && found->second==attachment)return attachment;
    }
    return {};
  }
  std::optional<uint32_t> CurrentTask(XThread& thread) const {
    const auto slot=Word(*kernel->memory(),0x81A82570);uint32_t tls=0;
    if(!slot || !thread.GetTLSValue(*slot,&tls))return {};
    const auto context=tls?Word(*kernel->memory(),tls):std::nullopt;
    return context && *context && *context<=UINT32_MAX-0xC?Word(*kernel->memory(),*context+0xC):std::nullopt;
  }
  cpu::GuestCallResult Call(XThread& thread,uint32_t at,std::span<const uint32_t> args) {
    if(!RootCurrent(at) || !XThread::IsInThread(&thread) || thread.kernel_state()!=kernel ||
       global_critical_region::is_held_by_current_thread())return {};
    std::vector<cpu::GuestCallArgument> packed;
    for(auto value:args)packed.push_back(cpu::GuestCallArgument::UInt32(value));
    return cpu::ExecuteGuestCall(kernel->processor(),thread.thread_state(),at,packed);
  }
  struct QueryRequest {
    NativeMediaQueryMessage binding;
    uint32_t payload;
    std::array<uint32_t,8> words{};
    std::span<const uint32_t> Input() const {
      return std::span(words).first(binding.input_words());
    }
    uint32_t Workspace() const { return binding.Workspace(payload,Input()); }
  };
  std::optional<QueryRequest> ReadQuery(uint32_t message,uint32_t payload) const;
  std::shared_ptr<const Attachment> QueryAttachment(const QueryRequest&) const;
  bool EnterFactory(cpu::ppc::PPCContext&,const Frame&);
  bool EnterPrivate(cpu::ppc::PPCContext&,const Frame&,const std::shared_ptr<Cursor>&);
  bool EnterRead(cpu::ppc::PPCContext&,const Frame&,const std::shared_ptr<Cursor>&);
  bool EnterMessage(cpu::ppc::PPCContext&,const Frame&,bool& claimed);
  bool EnterClose(cpu::ppc::PPCContext&,const Frame&,const std::shared_ptr<Cursor>&);
  bool AdmitBackend(const cpu::ppc::PPCContext&,const Frame&,bool& claimed);
  bool Claimed(const cpu::ppc::PPCContext&,uint32_t address);
  void ReturnScope(cpu::ppc::PPCContext&,const Frame&);
  bool CleanupOnTask(XThread&,const std::shared_ptr<Cursor>&);


  bool RootCurrent(uint32_t at) const {
    if(retired || !config.catalog || !config.domain || !config.allocation)return false;
    const auto& calls=config.catalog->calls();auto module=calls->module();
    const auto* code=NativeMediaCode(at);
    if(!code || !kernel || retired || !root_code || !resident_domain || !config.domain->active() || !config.allocation->IsAccepting() ||
        !config.allocation->MatchesDomain(config.domain) || !module ||
        module->hmodule_ptr()!=root.hmodule || module->load_generation()!=root.generation ||
        calls->load_generation()!=root.generation || !module->native_import_ready())return false;
    auto global=global_critical_region::AcquireDirect();
    auto& memory=*kernel->memory();
    for(uint32_t offset=0;offset<code->bytes;offset+=4) {
      xex2_section_type section;
      if(kernel->GetUserModuleForAddress(at+offset).get()!=module.get() ||
          !module->xex_module()->GetPageSectionType(at+offset,&section) || section!=XEX_SECTION_CODE ||
          module->xex_module()->TranslateCode(at+offset)!=memory.TranslateVirtual<const uint8_t*>(at+offset))return false;
    }
    if(memory.QueryRangeAccess(at,code->bytes)==memory::PageAccess::kNoAccess)return false;
    return HashMatches({memory.TranslateVirtual<const uint8_t*>(at),code->bytes},code->sha256);
  }
  bool RootData(uint32_t address,uint32_t bytes) const {
    if(retired || !config.catalog || !kernel || !bytes || uint64_t(address)+bytes>(uint64_t(1)<<32))return false;
    const auto module=config.catalog->calls()->module();if(!module)return false;
    auto global=global_critical_region::AcquireDirect();
    if(kernel->memory()->QueryRangeAccess(address,bytes)==memory::PageAccess::kNoAccess)return false;
    for(uint64_t cursor=address;cursor<uint64_t(address)+bytes;cursor=(cursor&~uint64_t(0xFFF))+0x1000) {
      xex2_section_type type;
      if(kernel->GetUserModuleForAddress(uint32_t(cursor)).get()!=module.get() ||
         !module->xex_module()->GetPageSectionType(uint32_t(cursor),&type) ||
         (type!=XEX_SECTION_DATA && type!=XEX_SECTION_READONLY_DATA))return false;
    }
    return true;
  }
  bool TypeCurrent() const {
    constexpr std::array<uint32_t,7> actual_type{0x816E6CE0,0x816E6B10,0x816F1200,0,0,0x81A85484,6};
    if(!RootData(kNativeMediaEnumType,uint32_t(actual_type.size()*4)))return false;
    for(size_t n=0;n<actual_type.size();++n)
      if(Word(*kernel->memory(),kNativeMediaEnumType+uint32_t(n)*4)!=actual_type[n])return false;
    return true;
  }
  bool FaCurrent() const {
    return fe_observed && kernel && !retired && RootCurrent(kNativeFaCallback) &&
        Word(*kernel->memory(),kNativeFaDescriptor+4)==kNativeMediaApp &&
        Word(*kernel->memory(),kNativeFaDescriptor+0xC)==kNativeFaCallback &&
        Word(*kernel->memory(),kNativeFaDescriptor+0x10)==1;
  }
  void EnterAttachment(const cpu::ppc::PPCContext&,const Frame&);
  void ReturnAttachment(const cpu::ppc::PPCContext&,const Frame&);
  void EnterToken(const cpu::ppc::PPCContext&,const Frame&);
  void ReturnToken(const cpu::ppc::PPCContext&,const Frame&);
};

void NativeMediaService::State::EnterAttachment(const cpu::ppc::PPCContext& c,const Frame& frame) {
  if(frame.process!=X_PROCTYPE_SYSTEM)return;
  const auto object=Pointer(c.r[3]),path=Pointer(c.r[4]),remove=Pointer(c.r[5]);
  if(!object || !path || !remove || *object>UINT32_MAX-0x1EC ||
      Word(*kernel->memory(),*object)!=kUsbVtable)return;
  AttachmentCall call;call.frame=frame;call.object=*object;call.remove=*remove;
  call.input=NativeMassPath(*kernel->memory(),*path,false);
  call.old_path=NativeMassPath(*kernel->memory(),*object+0x1D5,true);
  if(!internal::ReadNativeWaitSnapshot(*kernel->memory(),*object+0xC,call.before_identity))return;
  if (call.input && !*remove && !call.old_path) {
    call.processing=storage->CaptureSelectedMediaProcessing(*call.input);
    // Hotplug dispatches the USB attachment synchronously inside insertion.
    // Observe only actual USB slots for that exact pending storage delivery.
    auto& memory = *kernel->memory();
    if (!call.processing &&
        Word(memory, kNativeMediaSourceListIndex) == kMediaIndexVtable) {
      for (uint32_t slot = kNativeMediaSourceListFirstUsbSlot;
           slot < kNativeMediaSourceMetadataCapacity; ++slot) {
        if (Word(memory, kNativeMediaSourceListIndex +
                             kNativeMediaSourceListSlotOffset + slot * 4) ==
            object) {
          call.insertion = storage->CaptureSelectedMediaInsertion(*call.input);
          break;
        }
      }
    }
  }
  std::lock_guard lock(mutex);
  if(retired || attachment_calls.size()>=64){uncertain=true;return;}
  pending_storage_attachments.erase(*object);
  if(const auto found=attachments.find(*object);found!=attachments.end())found->second->transitioning=true;
  for(const auto& request:imported_calls)if(request->active_row) {
    auto& row=request->rows[*request->active_row];
    if(row.object==*object)row.transitioning=true;
  }
  attachment_calls.push_back(std::move(call));
}
void NativeMediaService::State::ReturnAttachment(const cpu::ppc::PPCContext& c,const Frame& frame) {
  AttachmentCall call;
  {
    std::lock_guard lock(mutex);
    const auto found=std::find_if(attachment_calls.begin(),attachment_calls.end(),[&](const auto& value){return value.frame==frame;});
    if(found==attachment_calls.end())return;call=std::move(*found);attachment_calls.erase(found);
  }
  std::array<uint8_t,36> identity;
  const auto path=NativeMassPath(*kernel->memory(),call.object+0x1D5,true);
  std::array<uint8_t,1> kind{};
  const bool observed=internal::ReadNativeWaitSnapshot(*kernel->memory(),call.object+0xC,identity) &&
      internal::ReadNativeWaitSnapshot(*kernel->memory(),call.object+0x1D4,kind);
  const bool attached = observed && !call.remove && call.input &&
      path == call.input && uint32_t(c.r[3]) == 1 &&
      (kind[0] == 1 || kind[0] == 2) && identity != call.before_identity;
  std::shared_ptr<Attachment> fresh;
  if (attached) {
    auto processing = call.processing;
    if (processing && !storage->SelectedMediaProcessingCurrent(*processing)) {
      processing.reset();
    }
    if (!processing && call.insertion) {
      const auto current = storage->CaptureSelectedMediaInsertion(*call.input);
      if (current && current->cookie == call.insertion->cookie &&
          current->source == call.insertion->source) {
        processing = NativeContentStorageDriver::SelectedMediaProcessingReceipt{
            storage.get(), storage->generation(), current->cookie, 0,
            current->source};
      }
    }
    if (processing) {
      fresh = std::make_shared<Attachment>();
      fresh->object = call.object;
      fresh->kind = kind[0];
      fresh->native_identity = identity;
      fresh->processing = std::move(*processing);
    }
  }
  std::lock_guard lock(mutex);
  const auto old=attachments.find(call.object);
  if(!observed){if(old!=attachments.end())old->second->transitioning=true;uncertain=true;return;}
  if (fresh && next_serial && next_serial != UINT64_MAX) {
    fresh->serial = next_serial++;
    if (fresh->processing.native_id) {
      attachments.insert_or_assign(call.object, std::move(fresh));
    } else {
      if (old != attachments.end()) attachments.erase(old);
      pending_storage_attachments.insert_or_assign(call.object, std::move(fresh));
    }
  } else if (old != attachments.end()) {
    if(path && path==call.old_path && identity==call.before_identity)old->second->transitioning=false;
    else attachments.erase(old);
  }
  tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token){return token.attachment.expired();}),tokens.end());
}

void NativeMediaService::CompleteStorageAttachment(
    KernelState* kernel, NativeContentStorageDriver& storage, uint64_t cookie,
    uint32_t native_id,
    const std::shared_ptr<const xam::SelectedMediaSourceProof>& source) noexcept try {
  const auto owner = Lookup(kernel);
  if (!owner || !cookie || !source) return;
  auto& state = *owner->state_;
  const NativeContentStorageDriver::SelectedMediaProcessingReceipt receipt{
      &storage, storage.generation(), cookie, native_id, source};
  const auto binding =
      native_id ? storage.CaptureContentProcessing(native_id) : std::nullopt;
  const bool correlated = binding && binding->cookie_ == cookie &&
      binding->driver_generation_ == receipt.driver_generation &&
      binding->device_.selected_media_proof == source;
  auto namespace_lock = global_critical_region::AcquireDirect();
  std::error_code admission_error;
  const auto processed = correlated
      ? storage.TryAdmitContentProcessing(*binding, admission_error)
      : std::nullopt;
  std::lock_guard lock(state.mutex);
  if (state.storage.get() != &storage || state.retired) return;
  auto& pending = state.pending_storage_attachments;
  auto match = pending.end();
  bool ambiguous = false;
  for (auto row = pending.begin(); row != pending.end();) {
    const auto& observed = row->second->processing;
    if (observed.cookie != cookie || observed.source != source ||
        observed.driver_generation != receipt.driver_generation) {
      ++row;
    } else if (match == pending.end()) {
      match = row++;
    } else {
      ambiguous = true;
      row = pending.erase(row);
    }
  }
  if (match == pending.end()) return;
  auto candidate = pending.extract(match);
  if (ambiguous || !processed || admission_error || state.ingress_closed ||
      state.uncertain || !source->SourceCurrentCached() ||
      state.attachments.contains(candidate.key())) return;
  const auto object = candidate.key();
  if (std::any_of(state.attachment_calls.begin(), state.attachment_calls.end(),
                  [object](const auto& call) { return call.object == object; })) return;
  auto& memory = *kernel->memory();
  const auto native = ReadUsbSourceRow(memory, object);
  if (Word(memory, object) != kUsbVtable || !native || !native->SelectableMass() ||
      std::string_view(reinterpret_cast<const char*>(native->path.data()), 13) !=
          source->guest_volume_root_ ||
      native->identity != candidate.mapped()->native_identity ||
      native->kind != candidate.mapped()->kind) return;
  candidate.mapped()->processing = receipt;
  state.attachments.insert(std::move(candidate));
} catch (...) {
  // Incomplete publication leaves the selected attachment without authority.
}

void NativeMediaService::State::EnterToken(const cpu::ppc::PPCContext& c,const Frame& frame) {
  const auto index=Pointer(c.r[3]),object=Pointer(c.r[4]),slot=Pointer(c.r[5]),output=Pointer(c.r[6]);
  if(!index || !object || !slot || !output || *slot<7 || *slot>9 ||
      *index>UINT32_MAX-0x848C || Word(*kernel->memory(),*index)!=kMediaIndexVtable ||
      Word(*kernel->memory(),*index+0x8464+*slot*4)!=*object)return;
  std::lock_guard lock(mutex);const auto attachment=attachments.find(*object);
  if(retired || attachment==attachments.end() || attachment->second->transitioning || token_calls.size()>=64)return;
  token_calls.push_back({frame,*index,*object,*slot,*output,attachment->second});
}
void NativeMediaService::State::ReturnToken(const cpu::ppc::PPCContext& c,const Frame& frame) {
  TokenCall call;
  {
    std::lock_guard lock(mutex);const auto found=std::find_if(token_calls.begin(),token_calls.end(),[&](const auto& value){return value.frame==frame;});
    if(found==token_calls.end())return;call=std::move(*found);token_calls.erase(found);
  }
  Token actual;actual.attachment=call.attachment;actual.attachment_serial=call.attachment->serial;
  if(uint32_t(c.r[3]) || !storage->SelectedMediaProcessingCurrent(call.attachment->processing) ||
      !internal::ReadNativeWaitSnapshot(*kernel->memory(),call.output,actual.bytes) ||
      xe::load_and_swap<uint32_t>(actual.bytes.data())!=call.slot ||
      !std::equal(call.attachment->native_identity.begin(),call.attachment->native_identity.end(),actual.bytes.begin()+4))return;
  std::lock_guard lock(mutex);const auto current=attachments.find(call.object);
  if(retired || current==attachments.end() || current->second!=call.attachment || current->second->transitioning)return;
  const auto previous=std::find_if(tokens.begin(),tokens.end(),[&](const auto& token){return token.bytes==actual.bytes;});
  if(previous!=tokens.end())*previous=std::move(actual);
  else if(tokens.size()<256)tokens.push_back(std::move(actual));
  else uncertain=true;
}


namespace {
bool ReadWords(Memory& memory,uint32_t address,std::span<uint32_t> words) {
  constexpr size_t kMaxWords = NativeMediaDashMusicSetup::kMaxPacketWords;
  if(words.size()>kMaxWords)return false;
  std::array<uint8_t,kMaxWords * 4> raw{};
  if(!internal::ReadNativeWaitSnapshot(memory,address,std::span(raw).first(words.size()*4)))return false;
  for(size_t n=0;n<words.size();++n)words[n]=xe::load_and_swap<uint32_t>(raw.data()+n*4);
  return true;
}
bool ReadDirectWords(Memory& memory,uint32_t address,std::span<uint32_t> words) {
  if(words.size()!=5)return false;
  std::array<uint8_t,kNativeMediaDirectPayloadBytes> raw{};
  if(XFAILED(util::ReadGuestIoBuffer(memory,address,raw)))return false;
  for(size_t n=0;n<words.size();++n)words[n]=xe::load_and_swap<uint32_t>(raw.data()+n*4);
  return true;
}
bool Succeeded(uint32_t result) {return int32_t(result)>=0;}
}

std::shared_ptr<const NativeAvatarBackingLease> NativeMediaService::BorrowDirectBacking(
    Memory& memory,uint32_t message,uint32_t payload,std::span<const uint32_t> words) {
  if(global_critical_region::is_held_by_current_thread() ||
      !NativeMediaDirectPayloadValid(message,words))return {};
  std::vector<NativeServiceBackingRange> ranges{{payload,kNativeMediaDirectPayloadBytes,false}};
  if(message==kNativeMediaSourceMetadata) {
    // The native capacity error precedes every array access; keep that real
    // error/count behavior without pretending an undersized array was used.
    if(words[2] && words[3]>=kNativeMediaSourceMetadataCapacity)
      ranges.push_back({words[2],kNativeMediaSourceMetadataCapacity*kNativeMediaSourceMetadataBytes,true});
  } else ranges.push_back({words[1],kNativeMediaFileIdentityBytes,false});
  ranges.push_back({words[4],4,true});
  for(size_t i=0;i<ranges.size();++i) {
    const auto& a=ranges[i];
    if(!util::GuestIoRangeValid(memory,a.address,a.length,a.writable))return {};
    for(size_t j=0;j<i;++j)if(util::GuestIoRangesOverlap(memory,a.address,a.length,
        ranges[j].address,ranges[j].length))return {};
  }
  return memory.BorrowNativeServiceBacking(ranges);
}
std::shared_ptr<const NativeAvatarBackingLease> NativeMediaService::BorrowQueryInitBacking(
    Memory& memory,const NativeMediaQueryMessage& binding,uint32_t payload,
    std::span<const uint32_t> words) {
  const auto descriptor_bytes=binding.InitDescriptorBytes(words);
  if(!descriptor_bytes)return {};
  // Both original initializers copy their primary or nested source identity
  // into the counted workspace. The original descriptor is borrowed only
  // through that synchronous copy, including its tail on a second guest page.
  const std::array<NativeServiceBackingRange,2> ranges{{
      {payload,uint32_t(words.size_bytes()),false},
      {words[1]?words[1]:words[2],descriptor_bytes,false}}};
  return memory.BorrowNativeServiceBacking(ranges);
}
std::shared_ptr<const NativeAvatarBackingLease>
NativeMediaService::BorrowTitleReadBacking(
    Memory& memory, const NativeMediaTitleReadRequest& request) {
  constexpr uint32_t overlap_bytes = sizeof(XAM_OVERLAPPED);
  static_assert(overlap_bytes == NativeMediaDashReadRecord::kOverlapBytes);
  // These two caller-owned destinations must be disjoint from each other and
  // from the retained counted body, including aliased physical mappings.
  if (!util::GuestIoRangeValid(memory, request.rows(), request.capacity(), true) ||
      !util::GuestIoRangeValid(memory, request.overlap(), overlap_bytes, true) ||
      util::GuestIoRangesOverlap(memory, request.rows(), request.capacity(),
                                 request.overlap(), overlap_bytes) ||
      util::GuestIoRangesOverlap(memory, request.rows(), request.capacity(),
                                 request.body(), request.body_bytes()) ||
      util::GuestIoRangesOverlap(memory, request.overlap(), overlap_bytes,
                                 request.body(), request.body_bytes())) {
    return {};
  }
  const std::array<NativeServiceBackingRange, 2> ranges{{
      {request.rows(), request.capacity(), true},
      {request.overlap(), overlap_bytes, true},
  }};
  return memory.BorrowNativeServiceBacking(ranges);
}

std::optional<NativeMediaService::State::QueryRequest>
NativeMediaService::State::ReadQuery(uint32_t message,uint32_t payload) const {
  auto binding = NativeMediaQueryForMessage(message);
  if (!binding && NativeXmsgProvenance::kDashTitleReadOwnsRetirement) {
    binding = NativeMediaDashVideoQuery::ForMessage(message);
    if (!binding) binding = NativeMediaDashMusicQuery::ForMessage(message);
  }
  if (!binding || !payload) return {};
  QueryRequest request{*binding,payload};
  if(binding->input_words() && !ReadWords(*kernel->memory(),payload,
      std::span(request.words).first(binding->input_words())))return {};
  return request;
}
std::shared_ptr<const NativeMediaService::State::Attachment>
NativeMediaService::State::QueryAttachment(const QueryRequest& request) const {
  if(!request.binding.InitDescriptorBytes(request.Input()))return {};
  std::array<uint8_t,kNativeMediaSourceBytes> identity{};
  const auto source=request.words[1]?request.words[1]:request.words[2];
  if(!internal::ReadNativeWaitSnapshot(*kernel->memory(),source,identity))return {};
  std::lock_guard lock(mutex);
  return TokenAttachment(identity);
}

bool NativeMediaService::State::VideoPathCodeCurrent(uint8_t subtype) const {
  const auto layout = NativeMediaDashVideoPath::LocalLayout(subtype);
  if (!layout || !FaCurrent() || !RootData(kUsbVtable + 0x38, 4)) return false;
  const uint32_t code[] = {0x816A2CF0, 0x81703738, 0x818617B0,
      NativeMediaDashVideoPath::kProvider, 0x81862240, 0x8187A6A0,
      layout->provider, 0x81860E98};
  for (const auto address : code) {
    if (!RootCurrent(address)) return false;
  }
  auto& memory = *kernel->memory();
  return Word(memory, kUsbVtable + 0x38) == 0x8187A6A0 &&
         Word(memory, kNativeMediaSourceListIndex) == kMediaIndexVtable;
}

bool NativeMediaService::State::VideoSourceCurrentLocked(const DashVideoCall& call) const {
  const auto found = attachments.find(call.attachment->object);
  return !retired && !uncertain && found != attachments.end() &&
         found->second == call.attachment && !call.attachment->transitioning &&
         call.source_use->current() && call.backing->current();
}

std::optional<bool> NativeMediaService::State::CheckDashVideoStart(cpu::ppc::PPCContext& c) {
  const auto frame = ActualFrame(*kernel, c, 0x816A2CF0);
  if (!frame) return {};
  std::shared_ptr<DashVideoCall> call;
  {
    std::lock_guard lock(mutex);
    for (const auto& active : dash_video_calls) {
      if (!active->start_returned && frame->thread == active->caller.thread &&
          frame->pcr == active->caller.pcr && Pointer(c.r[6]) == active->arguments[3]) {
        if (call) return false;
        call = active;
      }
    }
    if (call && (ingress_closed || !VideoSourceCurrentLocked(*call))) return false;
  }
  if (!call) return {};
  return NativeXmsgProvenance::CurrentDashVideoStart(&c, call->capture);
}

std::optional<bool> NativeMediaService::State::AdmitDashVideoProvider(cpu::ppc::PPCContext& c) {
  using Video = NativeMediaDashVideoPath;
  const auto dispatch = NativeXmsgProvenance::CurrentDashVideoDispatch(&c);
  const auto descriptor = Pointer(c.r[4]);
  const auto output = Pointer(c.r[7]);
  std::shared_ptr<DashVideoCall> call;
  {
    std::lock_guard lock(mutex);
    for (const auto& active : dash_video_calls) {
      if (dispatch && NativeXmsgProvenance::SameCapture(active->capture, dispatch->capture)) {
        call = active;
        break;
      }
      if (descriptor == active->words[1] && output == active->words[4]) {
        // A recognized reservation cannot lend its buffers to a foreign FA call.
        call = active;
      }
    }
  }
  if (!call) return {};
  const auto frame = ActualFrame(*kernel, c, Video::kProvider);
  if (!dispatch || !dispatch->fact || !frame || frame->lr != Video::kProviderReturnAddress ||
      !NativeXmsgProvenance::SameCapture(call->capture, dispatch->capture) ||
      Pointer(c.r[3]) != kNativeMediaSourceListIndex || descriptor != call->words[1] ||
      Pointer(c.r[5]) != call->words[2] || Pointer(c.r[6]) != 0u || output != call->words[4] ||
      !VideoPathCodeCurrent(call->descriptor[Video::kFileSubtypeOffset])) return false;

  std::array<uint8_t, Video::kDescriptorBytes> current{};
  if (!internal::ReadNativeWaitSnapshot<Video::kDescriptorBytes>(
          *kernel->memory(), *descriptor, current) ||
      current != call->descriptor) return false;
  std::lock_guard lock(mutex);
  if (call->provider || call->start_returned || ingress_closed ||
      !VideoSourceCurrentLocked(*call)) return false;
  call->provider = frame;
  call->dispatch = dispatch->fact;
  return true;
}

std::optional<bool> NativeMediaService::State::ObserveDashVideoSourceLookup(
    cpu::ppc::PPCContext& c, bool returning) {
  using Video = NativeMediaDashVideoPath;
  if (Pointer(c.lr) != Video::kSourceLookupReturnAddress) return {};
  const auto frame = ActualFrame(*kernel, c, NativeMediaTitleReadProvider::kSourceLookup);
  if (!frame) return false;
  const auto dispatch = NativeXmsgProvenance::CurrentDashVideoDispatch(&c);
  std::lock_guard lock(mutex);
  for (const auto& active : dash_video_calls) {
    const auto& provider = active->provider;
    if (!provider || provider->thread != frame->thread || provider->pcr != frame->pcr ||
        provider->process != frame->process ||
        uint64_t(frame->sp) + Video::kProviderStackBytes != provider->sp) continue;
    if (!dispatch || !dispatch->fact || active->dispatch != dispatch->fact ||
        !NativeXmsgProvenance::SameCapture(active->capture, dispatch->capture) ||
        active->provider_returned || !VideoSourceCurrentLocked(*active)) return false;
    if (returning) {
      if (active->lookup != frame || active->lookup_returned ||
          Pointer(c.r[3]) != active->attachment->object) return false;
      active->lookup_returned = true;
    } else {
      if (active->lookup || Pointer(c.r[3]) != kNativeMediaSourceListIndex ||
          Pointer(c.r[4]) != active->words[1] || Pointer(c.r[5]) != 0u) return false;
      active->lookup = frame;
    }
    return true;
  }
  return {};
}

void NativeMediaService::State::ReturnDashVideoProvider(cpu::ppc::PPCContext& c) {
  using Video = NativeMediaDashVideoPath;
  const auto frame = ActualFrame(*kernel, c, Video::kProvider);
  if (!frame || frame->lr != Video::kProviderReturnAddress) return;
  std::shared_ptr<DashVideoCall> call;
  bool lookup_returned = false;
  {
    std::lock_guard lock(mutex);
    for (const auto& active : dash_video_calls) {
      if (active->provider == frame && !active->provider_returned) {
        call = active;
        lookup_returned = active->lookup_returned;
        break;
      }
    }
  }
  if (!call) return;
  if (Succeeded(uint32_t(c.r[3]))) {
    std::array<uint8_t, Video::kLocalReplyBytes> reply{};
    const auto dispatch = NativeXmsgProvenance::CurrentDashVideoDispatch(&c);
    const bool local_path = lookup_returned && dispatch && dispatch->fact == call->dispatch &&
        NativeXmsgProvenance::SameCapture(dispatch->capture, call->capture) &&
        internal::ReadNativeWaitSnapshot<Video::kLocalReplyBytes>(
            *kernel->memory(), call->words[4], reply) &&
        call->path->MatchesLocalReply(reply);
    std::lock_guard lock(mutex);
    if (!local_path || !VideoSourceCurrentLocked(*call)) {
      c.r[3] = uint64_t(int64_t(int32_t(kNotReady)));
    } else if (call->stock_scene) {
      call->stock_scene->provider_succeeded = true;
    }
    call->provider_returned = true;
  } else {
    std::lock_guard lock(mutex);
    call->provider_returned = true;
  }
}

namespace {
constexpr uint32_t kStockSceneVtable = 0x92026DC4;
constexpr uint32_t kStockPlayerContext = 0x9296D990;
constexpr uint32_t kStockPlayerGlobal = 0x92A5A0E4;
constexpr uint32_t kStockWrapperVtable = 0x92039630;
constexpr uint32_t kStockCoreVtable = 0x9203A2C8;
constexpr uint32_t kStockWorkerVtable = 0x9203A29C;
constexpr uint32_t kStockBackendVtable = 0x920440A8;
constexpr uint32_t kStockThreadEntry = 0x928C7598;
constexpr uint32_t kStockFileReturn = 0x9250A4E8;
constexpr uint32_t kStockBackendReturn = 0x924345C0;
constexpr uint32_t kStockSavedBackendLr = 0xD8;

bool SameNativeThread(const Frame& first, const Frame& second) {
  return first.thread == second.thread && first.pcr == second.pcr &&
         first.process == second.process;
}

bool ActualCalleeFrame(Memory& memory, uint32_t sp, uint32_t depth,
                       uint32_t caller_return) {
  return NativeMediaDashVideoStart::Fits(sp, depth + 4) &&
         Word(memory, sp) == std::optional(sp + depth) &&
         Word(memory, sp + depth - 8) == std::optional(caller_return);
}

bool StockVideoPathAt(Memory& memory, uint32_t address, std::string_view path) {
  std::array<uint8_t, NativeMediaDashVideoPath::kPathBytes> actual;
  if (!address || path.empty() || path.size() >= actual.size() ||
      uint64_t(address) + path.size() + 1 > (uint64_t{1} << 32) ||
      !internal::ReadNativeWaitSnapshot<NativeMediaDashVideoPath::kPathBytes>(
          memory, address, std::span(actual).first(path.size() + 1))) {
    return false;
  }
  return !actual[path.size()] && std::memcmp(actual.data(), path.data(), path.size()) == 0;
}
}  // namespace

bool NativeMediaService::State::StockVideoTitleCurrent(
    const StockVideoScene& scene, uint32_t address) const {
  auto title = kernel->GetExecutableModule();
  auto* emulator = kernel->emulator();
  if (!title || !emulator || !emulator->OwnsTitleExecution(kernel) ||
      title->title_id() != 0xFFFE07D1 || title->module_format() != UserModule::kModuleFormatXex ||
      title->hmodule_ptr() != scene.title.hmodule || title->load_generation() != scene.title.generation ||
      kernel->GetUserModuleForAddress(address).get() != title.get()) {
    return false;
  }
  const auto foreground = emulator->title_execution_state().snapshot();
  if (foreground.phase != TitleExecutionState::Phase::kRunning ||
      foreground.hmodule != scene.title.hmodule || foreground.generation != scene.foreground) {
    return false;
  }
  auto* module = title->xex_module();
  xex2_section_type type;
  return module && kernel->processor()->LookupModule(address) == module &&
         module->GetPageSectionType(address, &type) && type == XEX_SECTION_CODE &&
         module->TranslateCode(address) == kernel->memory()->TranslateVirtual<const uint8_t*>(address);
}

bool NativeMediaService::State::ReserveStockVideoScene(
    cpu::ppc::PPCContext& context, DashVideoCall& call,
    NativeImportDomain::Member title, uint64_t foreground) noexcept try {
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  using Start = NativeMediaDashVideoStart;
  const uint32_t setup_sp = call.caller.sp + Start::kCallerDepth;
  if (!Start::Fits(setup_sp, 0xCA0)) return false;
  const auto outer_return = Word(memory, setup_sp + 0xC98);
  if (!outer_return) return false;
  if (*outer_return != 0x922B0504) return true;

  const auto output = Pointer(context.r[29]);
  const auto capacity = Pointer(context.r[28]);
  if (!call.path || !output || *output < 0x28 || capacity != std::optional(0x1000u) ||
      !ActualCalleeFrame(memory, call.caller.sp, Start::kCallerDepth, Start::kParentReturn) ||
      !ActualCalleeFrame(memory, setup_sp, 0xCA0, 0x922B0504)) {
    return false;
  }
  const auto scene_address = *output - 0x28;
  if (!Start::Fits(scene_address, 0x16F0) ||
      Word(memory, scene_address) != std::optional(kStockSceneVtable)) {
    return false;
  }

  auto scene = std::make_shared<StockVideoScene>(StockVideoScene{
      title, foreground, call.caller, *call.path, call.attachment->processing.source,
      scene_address, setup_sp + 0xCA0});
  // Validate the whole observation set once at the selected producer. The
  // authenticated 70057 origin already pins the owning Dash image/epoch.
  for (const auto& site : kStockVideoSites) {
    if (!StockVideoTitleCurrent(*scene, site.address) ||
        Word(memory, site.address) != std::optional(site.word)) return false;
  }
  std::lock_guard lock(mutex);
  if (ingress_closed || retired || uncertain) return false;
  for (const auto& prior : stock_video_scenes) {
    if (prior->address == scene_address) {
      prior->valid = false;
      prior->closed = true;
    }
  }
  PruneStockVideoScenes();
  if (stock_video_scenes.size() == 64) return false;
  stock_video_scenes.push_back(scene);
  call.stock_scene = std::move(scene);
  return true;
} catch (...) {
  return false;
}

void NativeMediaService::State::PruneStockVideoScenes() {
  std::erase_if(stock_video_scenes, [&](const auto& scene) {
    return scene->closed && scene != stock_video_pending && scene != stock_video_player &&
           !scene->thread.identity;
  });
}

void NativeMediaService::State::ObserveStockVideo(
    cpu::ppc::PPCContext& context, uint32_t cut) {
  const auto frame = ActualFrame(*kernel, context, cut);
  if (!frame || frame->process != X_PROCTYPE_TITLE) return;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  auto* current_thread = XThread::GetCurrentThread();
  const auto r = [&](size_t index) { return Pointer(context.r[index]).value_or(0); };
  const auto find_scene = [&](uint32_t address) -> std::shared_ptr<StockVideoScene> {
    for (auto it = stock_video_scenes.rbegin(); it != stock_video_scenes.rend(); ++it) {
      if ((*it)->address == address && !(*it)->closed) return *it;
    }
    return {};
  };
  const auto find_worker = [&]() -> std::shared_ptr<StockVideoScene> {
    for (const auto& scene : stock_video_scenes) {
      if (scene->thread.Matches(*current_thread)) return scene;
    }
    return {};
  };

  std::lock_guard lock(mutex);
  if (retired) return;
  switch (cut) {
    case 0x922B0504: {
      const auto scene = find_scene(r(31));
      if (!scene || !SameNativeThread(scene->setup, *frame) ||
          frame->sp != scene->scene_frame_sp || frame->lr != cut ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->copied = Succeeded(r(3));
      scene->valid = scene->valid && scene->provider_succeeded && scene->copied &&
          StockVideoPathAt(memory, scene->address + 0x28, scene->path.bare_path());
      if (!scene->copied) {
        scene->valid = false;
        scene->closed = true;
        PruneStockVideoScenes();
      }
      break;
    }
    case 0x9217FEC0: {
      if (r(3) != kStockPlayerContext || r(4) < 0x28) return;
      const auto scene = find_scene(r(4) - 0x28);
      // This setter has multiple other native producers. Their real overwrite
      // withdraws the old pending borrow without changing native visibility.
      if (stock_video_pending && !StockVideoTitleCurrent(*stock_video_pending, cut)) return;
      stock_video_pending.reset();
      if (scene && scene->copied && frame->lr == 0x922B01C0 &&
          r(5) == scene->address + 0x1400 && r(6) == scene->address + 0xC && !r(7) &&
          Word(memory, kStockPlayerContext + 0x5FC) == std::optional(r(4)) &&
          Word(memory, kStockPlayerContext + 0x604) == std::optional(r(5)) &&
          Word(memory, kStockPlayerContext + 0x608) == std::optional(r(6)) &&
          StockVideoTitleCurrent(*scene, cut)) {
        if (scene->submitted) scene->valid = false;
        scene->submitted = true;
        stock_video_pending = scene;
      }
      PruneStockVideoScenes();
      break;
    }
    case 0x92184814: {
      const auto scene = stock_video_pending;
      if (!scene || stock_video_player || r(31) != kStockPlayerContext ||
          (!ActualCalleeFrame(memory, frame->sp, 0xD0, 0x92185824) &&
           !ActualCalleeFrame(memory, frame->sp, 0xD0, 0x92185840))) return;
      if (r(29) != scene->address + 0x1400 ||
          Word(memory, kStockPlayerContext + 0x5FC) != std::optional(scene->address + 0x28) ||
          Word(memory, kStockPlayerContext + 0x608) != std::optional(scene->address + 0xC) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->manager = *frame;
      stock_video_player = std::exchange(stock_video_pending, {});
      break;
    }
    case 0x92184910: {
      const auto scene = stock_video_player;
      if (!scene || !SameNativeThread(scene->manager, *frame) || scene->manager.sp != frame->sp ||
          r(31) != kStockPlayerContext || !NativeMediaDashVideoStart::Fits(frame->sp, 0x90) ||
          r(3) != frame->sp + 0x50 || Word(memory, r(3)) != std::optional(0x584D4600u) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->descriptor = r(3);
      scene->descriptor_uri = Word(memory, r(3) + 8).value_or(0);
      if (scene->descriptor_uri != scene->address + 0x28 ||
          Word(memory, r(3) + 0x1C) != std::optional(scene->address + 0x1400) ||
          Word(memory, kStockPlayerContext + 0x608) != std::optional(scene->address + 0xC)) {
        scene->valid = false;
      }
      break;
    }
    case 0x92184914: {
      const auto scene = stock_video_player;
      if (!scene || !SameNativeThread(scene->manager, *frame) ||
          scene->manager.sp != frame->sp || frame->lr != cut ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      stock_video_player.reset();
      if (!scene->thread.identity) {
        scene->closed = true;
        scene->valid = false;
      }
      PruneStockVideoScenes();
      break;
    }
    case 0x9235FEB8: {
      const auto scene = stock_video_player;
      if (!scene || !scene->descriptor ||
          !SameNativeThread(scene->manager, *frame) || r(4) != scene->descriptor ||
          !ActualCalleeFrame(memory, frame->sp, 0x70, 0x92184914) ||
          frame->sp + 0x70 != scene->manager.sp || !r(3) ||
          Word(memory, kStockPlayerGlobal) != std::optional(r(3)) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->player = r(3);
      break;
    }
    case 0x92355960: {
      const auto scene = stock_video_player;
      if (!scene || !scene->player || !SameNativeThread(scene->manager, *frame) ||
          r(31) != scene->player || frame->sp >= scene->manager.sp ||
          Word(memory, kStockPlayerGlobal) != std::optional(scene->player) ||
          Word(memory, scene->player + 0x118) != std::optional(scene->descriptor_uri) ||
          Word(memory, scene->player + 0x14C) != std::optional(r(3)) ||
          !NativeMediaDashVideoStart::Fits(r(3), 0x64) ||
          Word(memory, r(3)) != std::optional(kStockWrapperVtable) ||
          !NativeMediaDashVideoStart::Fits(r(4), 0x74) || r(4) != frame->sp + 0x50 ||
          Word(memory, r(4) + 4) != std::optional(scene->descriptor_uri) ||
          Word(memory, r(4) + 8) != std::optional(0u) ||
          Pointer(context.ctr) != std::optional(0x92377528u) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      const auto core = Word(memory, r(3) + 0x40).value_or(0);
      if (NativeMediaDashVideoStart::Fits(core, 0x538) &&
          Word(memory, core) == std::optional(kStockCoreVtable)) {
        scene->core = core;
      }
      break;
    }
    case 0x9238FECC: {
      const auto scene = stock_video_player;
      if (!scene || !scene->core || scene->core != r(31) ||
          !SameNativeThread(scene->manager, *frame) ||
          !ActualCalleeFrame(memory, frame->sp, 0xA0, 0x923776E4) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->uri = Word(memory, scene->core + 0x228).value_or(0);
      if (!NativeMediaDashVideoStart::Fits(r(30), 0x24) ||
          Word(memory, r(30) + 4) != std::optional(scene->descriptor_uri) ||
          Word(memory, r(30) + 0x20) != std::optional(2u) ||
          frame->lr != cut || r(3) || r(29) != scene->path.bare_path().size() + 1 ||
          !StockVideoPathAt(memory, scene->uri, scene->path.bare_path())) {
        scene->valid = false;
      }
      break;
    }
    case 0x92390F64: {
      const auto scene = stock_video_player;
      if (!scene || !scene->core || !SameNativeThread(scene->manager, *frame) ||
          !ActualCalleeFrame(memory, frame->sp, 0x80, 0x92390108) ||
          r(31) != scene->core + 0x34 ||
          Word(memory, r(31)) != std::optional(kStockWorkerVtable) ||
          Word(memory, r(31) + 4) != std::optional(scene->core + 8) ||
          Word(memory, scene->core + 0x19C) != std::optional(2u) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      const auto handle = Word(memory, r(31) + 8).value_or(0);
      const auto worker = kernel->object_table()->LookupObject<XThread>(handle, true);
      if (!worker || worker->kernel_state() != kernel ||
          Word(memory, r(31) + 0xC) != std::optional(worker->thread_id())) return;
      const auto& params = *worker->creation_params();
      if (params.start_address != kStockThreadEntry || params.start_context != r(31) ||
          !(params.creation_flags & 1) || params.guest_process != kernel->GetTitleProcess() ||
          scene->thread.identity) return;
      scene->thread = {worker.get(), worker->thread_id(), worker->pcr_ptr(), worker->guest_object()};
      break;
    }
    case 0x9238F428: {
      const auto scene = find_worker();
      if (!scene || !scene->core || r(3) != scene->core || r(31) != scene->core ||
          !ActualCalleeFrame(memory, frame->sp, 0x90, 0x92390A84) ||
          Pointer(context.ctr) != std::optional(0x9238DE68u) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->core_open_frame = frame->sp;
      scene->backend_open_frame = 0;
      scene->backend_handle_out = 0;
      scene->claimed = false;
      break;
    }
    case 0x9238F42C: {
      const auto scene = find_worker();
      if (scene && scene->core_open_frame == frame->sp && scene->core == r(31) &&
          StockVideoTitleCurrent(*scene, cut)) {
        scene->core_open_frame = 0;
        scene->backend_open_frame = 0;
        scene->backend_handle_out = 0;
      }
      break;
    }
    case 0x924345BC: {
      const auto scene = find_worker();
      if (!scene || !scene->core_open_frame || r(3) < 0x30 || frame->sp < 0xE0 ||
          frame->sp >= scene->core_open_frame ||
          !NativeMediaDashVideoStart::Fits(r(3) - 0x30, 0xA0) ||
          Word(memory, r(3) - 0x30) != std::optional(kStockBackendVtable) ||
          !ActualCalleeFrame(memory, frame->sp, 0x70, 0x923AD020) ||
          !StockVideoTitleCurrent(*scene, cut)) return;
      scene->backend_open_frame = frame->sp - 0xE0;
      scene->backend_handle_out = r(3) + 8;
      if (r(4) != scene->uri || !scene->uri) scene->valid = false;
      break;
    }
    case 0x922AFE9C: {
      const auto scene = find_scene(r(3));
      if (scene && frame->lr == 0x922AE690 && StockVideoTitleCurrent(*scene, cut)) {
        scene->valid = false;
        scene->closed = true;
        PruneStockVideoScenes();
      }
      break;
    }
    case 0x922AFD78: {
      const auto scene = find_scene(r(3));
      if (scene && (frame->lr == 0x922B00CC || frame->lr == 0x922B02DC) &&
          StockVideoTitleCurrent(*scene, cut)) {
        scene->valid = false;
        scene->closed = true;
        PruneStockVideoScenes();
      }
      break;
    }
    case 0x9238DACC: {
      for (const auto& scene : stock_video_scenes) {
        if (!scene->core || scene->core != r(31) ||
            Word(memory, scene->core + 0x228) != std::optional(0u) ||
            !StockVideoTitleCurrent(*scene, cut)) continue;
        scene->valid = false;
        scene->closed = true;
        const auto live = kernel->GetThreadByID(scene->thread.id);
        if (!live || !scene->thread.Matches(*live) || !live->is_running()) scene->thread = {};
      }
      PruneStockVideoScenes();
      break;
    }
    default: break;
  }
}

void NativeMediaService::ObserveStockVideoInstruction(void* raw, uint32_t cut) noexcept try {
  if (!kEnableStockDashVideoOpen || !raw) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  if (const auto owner = Lookup(context.kernel_state)) owner->state_->ObserveStockVideo(context, cut);
} catch (...) {
  // Observation has no guest side effects. The original open still requires
  // the complete witnessed frame and current source to claim our VFS backing.
}

NativeMediaService::DashVideoFileOpenDisposition NativeMediaService::CaptureDashVideoFileOpen(
    KernelState* kernel, vfs::FileOpenContext& open_context,
    DashVideoFileOpenAdmission& admission) noexcept {
  using Outcome = DashVideoFileOpenDisposition;
  auto failure = Outcome::kUnrelated;
  try {
    if (!kEnableStockDashVideoOpen || !kernel || !XThread::IsInThread()) return failure;
    auto* thread = XThread::GetCurrentThread();
    auto* context = thread->thread_state()->context();
    if (!context || thread->kernel_state() != kernel || context->lr != kStockFileReturn) {
      return failure;
    }
    const auto owner = Lookup(kernel);
    if (!owner) return failure;
    auto& state = *owner->state_;
    std::shared_ptr<State::StockVideoScene> scene;
    {
      auto global = global_critical_region::AcquireDirect();
      std::lock_guard lock(state.mutex);
      for (const auto& entry : state.stock_video_scenes) {
        if (entry->thread.Matches(*thread)) {
          scene = entry;
          break;
        }
      }
      if (!scene) return failure;
      // Sharing the low-level open routine does not make the other native
      // backend caller a selected-file operation.
      const auto frame = ActualFrame(*kernel, *context, kStockFileReturn - 4);
      auto& memory = *kernel->memory();
      if (frame && NativeMediaDashVideoStart::Fits(frame->sp, 0xE0)) {
        const auto back = Word(memory, frame->sp + kStockSavedBackendLr);
        if (back && *back == 0x924353A8) return failure;
      }
      failure = Outcome::kKnownUnavailable;
      if (!frame || state.ingress_closed || state.uncertain || !scene->valid ||
          !scene->core_open_frame || !scene->backend_open_frame ||
          scene->backend_open_frame != frame->sp ||
          scene->claimed || !scene->uri || !scene->source->SourceCurrentCached() ||
          !state.StockVideoTitleCurrent(*scene, kStockFileReturn - 4) ||
          Word(memory, scene->core + 0x228) != std::optional(scene->uri)) {
        return failure;
      }
      scene->claimed = true;
      std::array<uint32_t, 8> words{};
      for (size_t i = 0; i < words.size(); ++i) {
        const auto value = Pointer(context->r[i + 3]);
        if (!value) return failure;
        words[i] = *value;
      }
      std::array<uint8_t, 0xE0> stack;
      std::array<uint8_t, NativeMediaDashVideoPath::kPathBytes> raw_name;
      const auto name_size = scene->path.bare_path().size() + 1;
      if (name_size > raw_name.size() ||
          !internal::ReadNativeWaitSnapshot(memory, frame->sp, stack) ||
          !internal::ReadNativeWaitSnapshot<NativeMediaDashVideoPath::kPathBytes>(
              memory, scene->uri, std::span(raw_name).first(name_size)) ||
          !scene->path.MatchesLocalOpen(frame->sp, scene->backend_handle_out, scene->uri, words,
                                       stack, std::span(raw_name).first(name_size))) {
        return failure;
      }
    }

    // Exact-device admission uses the existing source registry. The completed
    // open owns its backing separately. No counted use is held during UI idle.
    std::error_code error;
    auto selected_context = open_context;
    auto use = kernel->xam_state()->content_manager()->sources().CaptureSelectedMediaUse(
        scene->source, error, &selected_context);
    if (!use || error || !selected_context.expected_device) return failure;
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.uncertain || !scene->valid ||
          !scene->source->SourceCurrentCached() || !scene->thread.Matches(*thread)) {
        return failure;
      }
    }
    admission.path = scene->path.bare_path();
    admission.use = std::move(use);
    open_context = std::move(selected_context);
    return Outcome::kAdmitted;
  } catch (...) {
    return failure;
  }
}

bool NativeMediaService::State::DirectClaim(const cpu::ppc::PPCContext& c,uint32_t at) {
  if(at!=0x81706478 && uint32_t(c.r[3])!=kNativeMediaApp)return false;
  const uint32_t message=uint32_t(c.r[4]);
  if(message!=kNativeMediaSourceMetadata && message!=kNativeMediaSourceStream)return false;
  const uint32_t payload=uint32_t(c.r[at==0x816A2CF0?6:5]);
  {
    std::lock_guard lock(mutex);
    for(const auto& call:direct_calls)if(call->message==message && call->scratch==payload)return true;
    if(message==kNativeMediaSourceMetadata)return fe_observed && !attachments.empty();
  }
  std::array<uint32_t,5> words{};
  std::array<uint8_t,kNativeMediaSourceBytes> token{};
  if(at==0x81706478 || global_critical_region::is_held_by_current_thread()) {
    if(!ReadWords(*kernel->memory(),payload,words) || !words[1] ||
        !internal::ReadNativeWaitSnapshot(*kernel->memory(),words[1],token))return false;
  } else {
    if(!RootCurrent(at) || !ReadDirectWords(*kernel->memory(),payload,words) || !words[1] ||
        XFAILED(util::ReadGuestIoBuffer(*kernel->memory(),words[1],token)))return false;
  }
  std::lock_guard lock(mutex);return bool(TokenAttachment(token));
}
bool NativeMediaService::State::EnterDirect(cpu::ppc::PPCContext& c,const Frame& frame,bool& claimed) {
  claimed=DirectClaim(c,frame.function);
  // Exact direct B is the normal source inventory interface even when the
  // current selected set is empty. Unrelated native async B remains native.
  if(uint32_t(c.r[4])==kNativeMediaSourceMetadata && frame.function==0x816A2F88 && fe_observed)claimed=true;
  if(!claimed)return true;
  if(frame.function!=0x816A2F88 || ingress_closed || uncertain ||
      global_critical_region::is_held_by_current_thread() || !FaCurrent() || !DirectCodeCurrent())return false;
  const auto payload=Pointer(c.r[5]);
  if(!payload)return false;
  auto call=std::make_shared<DirectCall>();call->memory=kernel->memory();call->frame=frame;
  call->message=uint32_t(c.r[4]);call->original_payload=*payload;
  if(!ReadDirectWords(*call->memory,*payload,call->words) ||
      !NativeMediaDirectPayloadValid(call->message,call->words))return false;
  call->original_output=call->words[4];
  call->backing=NativeMediaService::BorrowDirectBacking(*call->memory,call->message,*payload,call->words);
  if(!call->backing)return false;
  std::array<uint32_t,5> repeated{};
  if(!ReadDirectWords(*call->memory,*payload,repeated) || repeated!=call->words)return false;
  std::array<uint8_t,kNativeMediaFileIdentityBytes> identity{};
  std::vector<std::shared_ptr<const Attachment>> selected;
  if(call->message==kNativeMediaSourceStream) {
    if(XFAILED(util::ReadGuestIoBuffer(*call->memory,call->words[1],identity)) ||
        !NativeMediaFileIdentityValid(identity))return false;
    std::lock_guard lock(mutex);
    call->attachment=TokenAttachment(std::span(identity).first(kNativeMediaSourceBytes));
    if(!call->attachment)return false;
    selected.push_back(call->attachment);
  } else {
    std::lock_guard lock(mutex);
    for(const auto& [object,attachment]:attachments)if(!attachment->transitioning)selected.push_back(attachment);
  }
  for(const auto& attachment:selected) {
    if(!storage->SelectedMediaProcessingCurrent(attachment->processing))return false;
    std::error_code error;
    auto use=kernel->xam_state()->content_manager()->sources().CaptureSelectedMediaUse(
        attachment->processing.source,error);
    if(error || !use)return false;
    call->source_uses.push_back(std::move(use));
  }
  if(call->attachment) {
    call->device=call->attachment->processing.source->device_.lock();
    if(!call->device)return false;
  }
  const uint32_t scratch_bytes=call->message==kNativeMediaSourceStream?
      24+kNativeMediaFileIdentityBytes:kNativeMediaDirectPayloadBytes;
  call->scratch=call->memory->SystemHeapAlloc(scratch_bytes);
  if(!call->scratch)return false;
  // Capture C's exact nested value into this actual owned request. The native
  // stream stores its File, not this temporary identity/path pointer.
  auto native=call->words;
  if(call->message==kNativeMediaSourceStream) {
    native[1]=call->scratch+24;native[4]=call->scratch+20;
    std::memcpy(call->memory->TranslateVirtual(call->scratch+24),identity.data(),identity.size());
    xe::store_and_swap<uint32_t>(call->memory->TranslateVirtual(call->scratch+20),0);
  }
  for(size_t i=0;i<native.size();++i)
    xe::store_and_swap<uint32_t>(call->memory->TranslateVirtual(call->scratch+uint32_t(i)*4),native[i]);
  {
    std::lock_guard lock(mutex);
    if(ingress_closed || retired || uncertain || !next_serial || next_serial==UINT64_MAX || direct_calls.size()>=64)return false;
    for(const auto& attachment:selected) {
      const auto actual=attachments.find(attachment->object);
      if(actual==attachments.end() || actual->second!=attachment || attachment->transitioning ||
          !attachment->processing.source->SourceCurrentCached())return false;
    }
    call->serial=next_serial++;direct_calls.push_back(call);
  }
  c.r[5]=call->scratch;
  return true;
}
bool NativeMediaService::State::AdmitDirect(const cpu::ppc::PPCContext& c,const Frame& frame,bool& claimed) {
  using Provider = NativeMediaSyncProvider;
  claimed=DirectClaim(c,frame.function);
  if(!claimed)return true;
  const auto manager=Word(*kernel->memory(),0x81AAD7A8);
  if(!manager || *manager!=uint32_t(c.r[3]) ||
     !RootCurrent(Provider::kWrapper) || !DirectCodeCurrent())return false;
  std::lock_guard lock(mutex);
  for(auto i=direct_calls.rbegin();i!=direct_calls.rend();++i) {
    const auto& call=*i;
    if(call->message!=uint32_t(c.r[4]) || call->scratch!=uint32_t(c.r[5]) ||
        call->frame.thread!=frame.thread || call->frame.pcr!=frame.pcr ||
        call->frame.process!=frame.process)continue;
    if(call->backend || retired || uncertain || ingress_closed || !call->backing->current() ||
       !Provider::MatchesFrame(call->frame.sp, frame.sp, frame.lr,
                               Pointer(c.r[6]).value_or(0),
                               Pointer(c.r[7]).value_or(0)))return false;
    if(call->attachment && !call->attachment->processing.source->SourceCurrentCached())return false;
    call->backend=frame;return true;
  }
  return false; // Selected async/unobserved ingresses have no direct owner.
}

void NativeMediaService::State::ObserveDirectBackendReturn(
    const cpu::ppc::PPCContext& c) {
  using Provider = NativeMediaSyncProvider;
  const auto frame = ActualFrame(*kernel, c, Provider::kBackend);
  if (!frame || frame->lr != Provider::kBackendReturn ||
      frame->sp > UINT32_MAX - Provider::kResultOffset) return;

  std::shared_ptr<DirectCall> active;
  {
    std::lock_guard lock(mutex);
    for (const auto& call : direct_calls) {
      if (call->backend == frame && !call->backend_result) {
        active = call;
        break;
      }
    }
  }
  if (!active) return;
  // At the synchronous caller's first instruction after the branch, the
  // shared restore tail has completed and the private result is still live.
  const auto result = Word(*active->memory, frame->sp + Provider::kResultOffset);
  if (!result || result != Pointer(c.r[3])) return;

  std::lock_guard lock(mutex);
  active->backend_result = result;
}

bool NativeMediaService::State::ReturnDirect(cpu::ppc::PPCContext& c,const Frame& frame) {
  std::shared_ptr<DirectCall> call;
  {
    std::lock_guard lock(mutex);
    for(const auto& candidate:direct_calls) {
      if(candidate->frame==frame)call=candidate;
    }
  }
  if(!call)return false;
  bool healthy=true;
  if(call->backend && (!call->backend_result || call->backend_result!=Pointer(c.r[3])))healthy=false;
  if(call->message==kNativeMediaSourceStream && call->backend_result && healthy) {
    const auto output=Word(*call->memory,call->scratch+20);
    if(!output)healthy=false;
    else if(Succeeded(uint32_t(c.r[3]))) {
      const auto vtable=*output?Word(*call->memory,*output):std::nullopt;
      const auto refs=*output && *output<=UINT32_MAX-0x68?Word(*call->memory,*output+0x0C):std::nullopt;
      const auto file=*output && *output<=UINT32_MAX-0x68?Word(*call->memory,*output+0x2C):std::nullopt;
      const auto flags=*output && *output<=UINT32_MAX-0x68?Word(*call->memory,*output+0x50):std::nullopt;
      if(!vtable || *vtable!=0x81619A10 || !refs || *refs!=1 || !file || !flags || !(*flags&1) ||
          !call->file || call->file_handle!=*file || !DirectCodeCurrent())healthy=false;
      else {std::lock_guard lock(mutex);call->stream=*output;call->publication_ready=true;}
    } else if(*output)healthy=false;
    else {std::lock_guard lock(mutex);call->publication_ready=true;}
    if(healthy) {
      std::array<uint8_t,4> bytes{};xe::store_and_swap<uint32_t>(bytes.data(),*output);
      const util::GuestIoWrite write{call->original_output,bytes};
      util::GuestIoNativeMediaFactoryScope admission(service.lock(),call->serial,*output,*call->memory);
      const auto published=util::WriteGuestIoBuffers(*call->memory,std::span(&write,1),admission);
      if(XFAILED(published) && Succeeded(uint32_t(c.r[3])))
        c.r[3]=uint64_t(int64_t(int32_t(kAbort)));
    }
    // A real new stream was not exposed if final host publication refused.
    // Release that exact owned native ref on this original healthy caller.
    if(healthy && call->stream && !call->delivered) {
      const std::array<uint32_t,1> args{call->stream};
      const auto released=Call(*XThread::GetCurrentThread(),0x819D6A30,args);
      if(!released.executed || uint32_t(released.value)!=0)healthy=false;
    }
  }
  if(!healthy) {
    std::lock_guard lock(mutex);call->uncertain=true;uncertain=true;
    c.r[3]=uint64_t(int64_t(int32_t(kAbort)));return true;
  }
  // Local call retains all resources through removal. Final File/source/FD
  // holders and owned scratch die outside the owner metadata mutex.
  {std::lock_guard lock(mutex);std::erase(direct_calls,call);}
  return true;
}

bool NativeMediaService::State::EnterFactory(cpu::ppc::PPCContext& c,const Frame& frame) {
  std::array<uint32_t,8> args;
  for(size_t n=0;n<args.size();++n) {
    const auto value=Pointer(c.r[n+3]);if(!value)return false;args[n]=*value;
  }
  const auto* family = NativeMediaQueryForCreate(args);
  if (!family && NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
      frame.process == X_PROCTYPE_TITLE && frame.lr == 0xBCBCBCBC) {
    if (NativeMediaDashVideoQuery::MatchesCreate(args))
      family = &NativeMediaDashVideoQuery::Family();
    if (NativeMediaDashMusicQuery::MatchesSongCreate(args))
      family = &NativeMediaDashMusicQuery::SongFamily();
    if (NativeMediaDashMusicPlaylist::MatchesCreate(args))
      family = &NativeMediaDashMusicPlaylist::Family();
  }
  if(!family || ingress_closed || uncertain || !FaCurrent() || !TypeCurrent() ||
     !util::GuestIoRangeValid(*kernel->memory(),args[7],4,true))return false;
  const NativeServiceBackingRange output{args[7],4,true};
  auto backing=kernel->memory()->BorrowNativeServiceBacking(std::span(&output,1));
  if(!backing)return false;
  const auto scratch=kernel->memory()->SystemHeapAlloc(4);
  if(!scratch)return false;
  std::shared_ptr<Cursor> cursor;
  try {
    cursor=std::make_shared<Cursor>(*family);cursor->factory=frame;cursor->factory_arguments=args;
    cursor->original_output=args[7];cursor->scratch=scratch;cursor->output_backing=std::move(backing);
    bool admitted=false;
    {
      std::lock_guard lock(mutex);
      if(!ingress_closed && !retired && next_serial && next_serial!=UINT64_MAX && cursors.size()<256 && scopes.size()<256) {
        cursor->serial=next_serial++;
        cursor->admission=std::shared_ptr<NativeMediaObjectAdmission>(
            new NativeMediaObjectAdmission(issuer,kernel,cursor->serial));
        cursors.emplace(cursor->serial,cursor);
        scopes.push_back({frame,ScopeKind::kFactory,cursor,{}});
        admitted=true;
      }
    }
    if(!admitted){kernel->memory()->SystemHeapFree(scratch);return false;}
  } catch(...) {kernel->memory()->SystemHeapFree(scratch);throw;}
  // This stages only the API out-DWORD. Actual ObjectTable insertion is not
  // hidden; its observed identity is adopted before this caller gets a handle.
  c.r[10]=scratch;
  return true;
}
bool NativeMediaService::State::EnterPrivate(cpu::ppc::PPCContext& c,
    const Frame& frame,const std::shared_ptr<Cursor>& cursor) {
  const auto output=Pointer(c.r[4]);
  if(!output || !*output || ingress_closed ||
      !util::GuestIoRangeValid(*kernel->memory(),*output,4,true))return false;
  const NativeServiceBackingRange range{*output,4,true};
  auto backing=kernel->memory()->BorrowNativeServiceBacking(std::span(&range,1));
  if(!backing)return false;
  std::lock_guard lock(mutex);
  if(retired || ingress_closed || cursor->close_requested || cursor->retire_ordinary ||
     cursor->cleanup_running || !cursor->factory_succeeded || !cursor->delivered ||
      !cursor->insertion || !cursor->insertion->actual_reference_held_ || scopes.size()>=256)return false;
  ++cursor->active;scopes.push_back({frame,ScopeKind::kGetPrivate,cursor,std::move(backing)});
  return true;
}
bool NativeMediaService::State::EnterRead(cpu::ppc::PPCContext& c,
    const Frame& frame,const std::shared_ptr<Cursor>& cursor) {
  const auto flags=Pointer(c.r[4]);
  const auto buffer=Pointer(c.r[5]),length=Pointer(c.r[6]),count=Pointer(c.r[7]),overlap=Pointer(c.r[8]);
  // First cohort owns the genuine SYSTEM synchronous route only. In
  // particular native250 on TITLE may schedule even when overlap is null.
  if(frame.process!=X_PROCTYPE_SYSTEM || !flags || !overlap || *overlap || !buffer || !length || !count ||
     !*buffer || !*length || !*count || ingress_closed ||
     !util::GuestIoRangeValid(*kernel->memory(),*buffer,*length,true) ||
     !util::GuestIoRangeValid(*kernel->memory(),*count,4,true) ||
     util::GuestIoRangesOverlap(*kernel->memory(),*buffer,*length,*count,4) ||
     util::GuestIoRangesOverlap(*kernel->memory(),*buffer,*length,cursor->body,cursor->family.body_bytes()) ||
     util::GuestIoRangesOverlap(*kernel->memory(),*count,4,cursor->body,cursor->family.body_bytes()))return false;
  const std::array<NativeServiceBackingRange,2> ranges{{{*buffer,*length,true},{*count,4,true}}};
  auto backing=kernel->memory()->BorrowNativeServiceBacking(ranges);
  if(!backing)return false;
  std::lock_guard lock(mutex);
  if(retired || !cursor->selected || !cursor->initialized || cursor->close_requested ||
     cursor->active || !cursor->source_use || !cursor->selected_attachment ||
     !cursor->selected_attachment->processing.source->SourceCurrentCached() || scopes.size()>=256)return false;
  ++cursor->active;
  Scope scope{frame,ScopeKind::kRead,cursor,std::move(backing)};
  scope.query_words={cursor->factory_arguments[0],*flags|0x80000000,
      cursor->body+kNativeMediaEnumHeaderBytes,*buffer,*length,cursor->factory_arguments[5],
      *count,0};
  scopes.push_back(std::move(scope));
  return true;
}
bool NativeMediaService::State::EnterMessage(cpu::ppc::PPCContext& c,
    const Frame& frame,bool& claimed) {
  claimed=false;
  if(uint32_t(c.r[3])!=kNativeMediaApp)return true;
  if (NativeXmsgProvenance::kDashTitleReadOwnsRetirement) {
    if (const auto selected = EnterDashTitleReadStart(c, frame)) {
      claimed = true;
      return *selected;
    }
  }
  if(frame.function==0x816A2CF0 && uint32_t(c.r[4])==kNativeMediaSourceMetadata &&
      EnterImportedStart(c)) {claimed=true;return true;}
  if(uint32_t(c.r[4])==kNativeMediaSourceMetadata || uint32_t(c.r[4])==kNativeMediaSourceStream)
    return EnterDirect(c,frame,claimed);
  const uint32_t message=uint32_t(c.r[4]);
  const uint32_t payload=uint32_t(c.r[frame.function==0x816A2CF0?6:5]);
  const auto request=ReadQuery(message,payload);
  if(!request)return true;
  const auto attachment=QueryAttachment(*request);
  std::shared_ptr<Cursor> cursor;
  const auto operation = request->binding.operation;
  bool admitted_title = false;
  {
    std::lock_guard lock(mutex);
    cursor = ByWorkspace(request->Workspace());
    claimed = attachment || (cursor && cursor->selected);
    if (cursor && frame.process == X_PROCTYPE_TITLE && operation == NativeMediaQueryOperation::kInit) {
      const auto found = dash_initializations.find(cursor->serial);
      if (found != dash_initializations.end()) {
        const auto& init = found->second;
        admitted_title = frame.thread == init.caller.thread && frame.pcr == init.caller.pcr &&
            frame.sp == init.caller.sp - cpu::kGuestCallExecuteStackPadding &&
            frame.lr == 0xBCBCBCBC && message == init.message && payload == init.payload;
      }
    }
  }
  if (!claimed) return true;
  if (!cursor || !request->binding.Matches(cursor->family)) return false;

  const auto task = frame.process == X_PROCTYPE_SYSTEM ?
      CurrentTask(*XThread::GetCurrentThread()).value_or(0) : 0;
  // Only the exact synchronous TITLE initializer can join this scope. The
  // public-overlap read keeps its own original start/copy/terminal contract.
  if (frame.function != 0x816A2F88 ||
      (!admitted_title && (frame.process != X_PROCTYPE_SYSTEM || !task))) return false;
  if(operation==NativeMediaQueryOperation::kClose) {
    std::lock_guard lock(mutex);
    if(!cursor->cleanup_running || !cursor->close_in_flight || cursor->active ||
       !cursor->cleanup_caller || cursor->cleanup_caller->thread!=frame.thread ||
       cursor->cleanup_caller->pcr!=frame.pcr || cursor->cleanup_task!=task ||
       frame.lr!=0x816F12A0 || scopes.size()>=256)return false;
    cursor->close_message_entered=true;
    scopes.push_back({frame,ScopeKind::kCloseMessage,cursor,{},message,payload,task});
    return true;
  }
  if(ingress_closed)return false;
  std::shared_ptr<xam::SelectedMediaUse> source_use;
  std::shared_ptr<const NativeAvatarBackingLease> backing;
  if(operation==NativeMediaQueryOperation::kInit) {
    const auto original_length = admitted_title ? 0u : uint32_t(request->Input().size_bytes());
    if(Pointer(c.r[6])!=original_length ||
        !attachment || !storage->SelectedMediaProcessingCurrent(attachment->processing))return false;
    std::error_code error;
    source_use=kernel->xam_state()->content_manager()->sources().CaptureSelectedMediaUse(
        attachment->processing.source,error);
    if(error || !source_use)return false;
    backing=NativeMediaService::BorrowQueryInitBacking(
        *kernel->memory(),request->binding,payload,request->Input());
  } else {
    const auto& words=request->words;
    const auto row_extent=request->binding.ReadRowExtent(words[5]);
    if(frame.lr!=0x816F1124 || words[7] || !row_extent)return false;
    // The original enumerator holds the entire caller output via its admit
    // scope. Record the native stack packet through synchronous provider return.
    // An undersized buffer still reaches the real native size-error path.
    const NativeServiceBackingRange input{payload,uint32_t(request->Input().size_bytes()),false};
    backing=kernel->memory()->BorrowNativeServiceBacking(std::span(&input,1));
  }
  if(!backing)return false;

  std::lock_guard lock(mutex);
  if(retired || cursor->close_requested || !cursor->factory_succeeded || !cursor->insertion ||
      !cursor->insertion->actual_reference_held_ || scopes.size()>=256)return false;
  if(operation==NativeMediaQueryOperation::kInit) {
    if (cursor->selected || cursor->initialized || cursor->active != (admitted_title ? 1u : 0u) ||
        cursor->retire_ordinary || cursor->cleanup_running) return false;
    const auto actual=attachments.find(attachment->object);
    if(actual==attachments.end() || actual->second!=attachment || attachment->transitioning)return false;
    if(!xboxkrnl::NativeMediaCountedBodyAccess::BindSelected(*cursor->insertion))return false;
    cursor->selected=true;
    cursor->source_use=std::move(source_use);
    cursor->selected_attachment=attachment;
  } else {
    if(!cursor->initialized || !cursor->selected_attachment ||
        !cursor->selected_attachment->processing.source->SourceCurrentCached())return false;
    const auto read=std::find_if(scopes.rbegin(),scopes.rend(),[&](const auto& scope) {
      return scope.kind==ScopeKind::kRead && scope.cursor==cursor &&
          scope.frame.thread==frame.thread && scope.frame.pcr==frame.pcr &&
          scope.frame.process==frame.process && scope.frame.sp>=0xC0 &&
          scope.frame.sp-0xC0==frame.sp && payload==frame.sp+0x60 &&
          scope.query_words==request->words && scope.backing->current();
    });
    if(read==scopes.rend())return false;
  }
  ++cursor->active;
  const auto kind=operation==NativeMediaQueryOperation::kInit?ScopeKind::kInit:ScopeKind::kReadMessage;
  Scope scope{frame,kind,cursor,std::move(backing),message,payload,task};
  scope.query_words=request->words;
  scopes.push_back(std::move(scope));
  return true;
}
bool NativeMediaService::State::Claimed(const cpu::ppc::PPCContext& c,uint32_t address) {
  if(address==0x816F0F78) {
    std::array<uint32_t,8> args{};
    for(size_t n=0;n<args.size();++n){const auto value=Pointer(c.r[n+3]);if(!value)return false;args[n]=*value;}
    const bool dash = NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
        (NativeMediaDashVideoQuery::MatchesCreate(args) ||
         NativeMediaDashMusicQuery::MatchesSongCreate(args) ||
         NativeMediaDashMusicPlaylist::MatchesCreate(args));
    return fe_observed.load() && (NativeMediaCreateArgumentsValid(args) || dash);
  }
  if(address==0x816F1040 || address==0x816F1070 || address==0x816F1200) {
    std::lock_guard lock(mutex);
    const auto cursor=address==0x816F1200?ByBody(uint32_t(c.r[3])):ByHandle(uint32_t(c.r[3]));
    return cursor && (cursor->selected || address==0x816F1040);
  }
  if(address!=0x816A2F88 && address!=0x816A2CF0 && address!=0x816A2FF8 && address!=0x81706478)return false;
  if(DirectClaim(c,address))return true;
  if(address!=0x81706478 && uint32_t(c.r[3])!=kNativeMediaApp)return false;
  const auto request=ReadQuery(uint32_t(c.r[4]),uint32_t(c.r[address==0x816A2CF0?6:5]));
  if(!request)return false;
  if(QueryAttachment(*request))return true;
  std::lock_guard lock(mutex);
  const auto cursor=ByWorkspace(request->Workspace());
  return cursor && cursor->selected;
}
bool NativeMediaService::State::AdmitBackend(const cpu::ppc::PPCContext& c,
    const Frame& frame,bool& claimed) {
  claimed=false;
  const uint32_t message=uint32_t(c.r[4]),payload=uint32_t(c.r[5]);
  if (NativeXmsgProvenance::kDashTitleReadOwnsRetirement) {
    if (const auto selected = AdmitDashTitleReadBackend(c, frame)) {
      claimed = true;
      return *selected;
    }
  }
  if(message==kNativeMediaSourceMetadata)
    if(auto imported=AdmitImportedBackend(c,frame)){claimed=true;return *imported;}
  if(message==kNativeMediaSourceMetadata || message==kNativeMediaSourceStream)
    return AdmitDirect(c,frame,claimed);
  const auto request=ReadQuery(message,payload);
  if(!request)return true;
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const bool video_route_current = request->binding.family != &Video::Family() ||
      (message == Video::kInit && DashTitleFaRouteCurrent(message, 0x1F8) &&
       RootCurrent(0x817003B0) && RootCurrent(0x81861630) &&
       RootCurrent(0x818633E0) && RootCurrent(0x81862B18)) ||
      (message == Video::kClose && DashTitleFaRouteCurrent(message, 0x224) &&
       RootCurrent(0x81861680) && RootCurrent(0x81863428) && RootCurrent(0x81862BB0));
  const bool song_route_current = request->binding.family != &Music::SongFamily() ||
      (message == Music::kSongInit && DashTitleFaRouteCurrent(message, 0x68) &&
       RootCurrent(0x816FFCF8) && RootCurrent(0x81861570) &&
       RootCurrent(0x81863330) && RootCurrent(0x81862B18)) ||
      (message == Music::kSongClose && DashTitleFaRouteCurrent(message, 0x94) &&
       RootCurrent(0x818615C0) && RootCurrent(0x81863378) && RootCurrent(0x81862BB0));
  const auto attachment=QueryAttachment(*request);
  const auto manager=Word(*kernel->memory(),0x81AAD7A8);
  const auto task = frame.process == X_PROCTYPE_SYSTEM ?
      CurrentTask(*XThread::GetCurrentThread()).value_or(0) : 0;
  const bool title = frame.process == X_PROCTYPE_TITLE;
  const bool original_manager = !title || (manager &&
      Word(*kernel->memory(), *manager) == std::optional(0x815FC954u));
  std::lock_guard lock(mutex);
  const auto cursor=ByWorkspace(request->Workspace());
  claimed=attachment || (cursor && cursor->selected);
  if(!claimed)return true;
  if(!cursor || !cursor->selected || !request->binding.Matches(cursor->family) ||
      !video_route_current || !song_route_current || !manager || *manager!=uint32_t(c.r[3]) ||
      (frame.process != X_PROCTYPE_SYSTEM && !title) || !original_manager) return false;
  // The FA dispatcher consumes one exact original1F4 receipt. In particular a
  // different callback family or rewritten payload cannot acquire the original
  // counted body or borrow the active synchronous output.
  for(auto& scope:scopes) {
    if(scope.cursor!=cursor || scope.frame.thread!=frame.thread || scope.frame.pcr!=frame.pcr ||
       scope.frame.process!=frame.process || scope.frame.function!=0x816A2F88 ||
       scope.message!=message || scope.payload!=payload ||
       scope.query_words!=request->words)continue;
    if (title) {
      const auto found = dash_initializations.find(cursor->serial);
      if (scope.kind != ScopeKind::kInit || scope.native_task || ingress_closed ||
          found == dash_initializations.end() || found->second.message != message ||
          found->second.payload != payload ||
          !NativeMediaDashInitProviderFrameMatches(scope.frame.sp, frame.sp, frame.lr,
               Pointer(c.r[6]).value_or(0), Pointer(c.r[7]).value_or(0))) return false;
    } else if (!task || scope.native_task != task) {
      continue;
    }
    if(scope.provider_entered || (scope.backing && !scope.backing->current()))return false;
    if(scope.kind==ScopeKind::kInit && attachment!=cursor->selected_attachment)return false;
    if(scope.kind==ScopeKind::kReadMessage && (!cursor->source_use ||
        !cursor->selected_attachment ||
        !cursor->selected_attachment->processing.source->SourceCurrentCached()))return false;
    if(scope.kind!=ScopeKind::kInit && scope.kind!=ScopeKind::kReadMessage &&
        scope.kind!=ScopeKind::kCloseMessage)return false;
    scope.provider_entered=true;
    return true;
  }
  return false;
}
bool NativeMediaService::State::EnterClose(cpu::ppc::PPCContext&,
    const Frame& frame,const std::shared_ptr<Cursor>& cursor) {
  const auto task=CurrentTask(*XThread::GetCurrentThread()).value_or(0);
  std::lock_guard lock(mutex);
  // Native close_proc is called per alias, and DUPLICATE_CLOSE_SOURCE invokes
  // it while the SAME slot survives. Neither is the cursor's final close.
  // The actual table's last-slot detach is the only logical close admission.
  if(!cursor->admission->handles_closed_.load(std::memory_order_acquire))return false;
  cursor->close_requested=true;
  cursor->admission->ingress_closed_.store(true,std::memory_order_release);
  if(!cursor->cleanup_running || frame.process!=X_PROCTYPE_SYSTEM || cursor->active ||
      !cursor->cleanup_caller || cursor->cleanup_caller->thread!=frame.thread ||
      cursor->cleanup_caller->pcr!=frame.pcr || cursor->cleanup_task!=task || !task ||
      cursor->cleanup_caller->sp<cpu::kGuestCallExecuteStackPadding ||
      frame.sp!=cursor->cleanup_caller->sp-cpu::kGuestCallExecuteStackPadding ||
      cursor->close_in_flight || scopes.size()>=256)return false;
  cursor->close_in_flight=true;cursor->cleanup_frame=frame;
  scopes.push_back({frame,ScopeKind::kClose,cursor,{}});return true;
}
void NativeMediaService::State::ReturnScope(cpu::ppc::PPCContext& c,const Frame& frame) {
  Scope scope;
  {
    std::lock_guard lock(mutex);
    const auto found=std::find_if(scopes.rbegin(),scopes.rend(),[&](const auto& entry){return entry.frame==frame;});
    if(found==scopes.rend())return;
    scope=std::move(*found);scopes.erase(std::next(found).base());
    if(scope.kind!=ScopeKind::kFactory && scope.kind!=ScopeKind::kClose &&
       scope.kind!=ScopeKind::kCloseMessage && scope.kind!=ScopeKind::kInit) {
      if(!scope.cursor->active){uncertain=true;scope.cursor->uncertain=true;return;}
      --scope.cursor->active;
    }
  }
  auto& cursor=*scope.cursor;
  if(scope.kind==ScopeKind::kFactory) {
    const auto actual_handle=Word(*kernel->memory(),cursor.scratch);
    // Native 24E converts NTSTATUS to a DWORD error before returning.
    const bool native_success = uint32_t(c.r[3]) == X_ERROR_SUCCESS;
    const bool successful = native_success && actual_handle && cursor.insertion &&
        cursor.insertion->actual_insert_observed_ && cursor.insertion->actual_reference_held_ &&
        cursor.insertion->actual_handle_==*actual_handle &&
        xboxkrnl::NativeMediaCountedBodyAccess::MatchesHandle(*cursor.insertion,*actual_handle);
    std::array<uint8_t,4> bytes{};
    if(successful)xe::store_and_swap<uint32_t>(bytes.data(),*actual_handle);
    bool delivered=false;
    if(successful && cursor.output_backing && cursor.output_backing->current()) {
      const auto actual_owner=service.lock();
      util::GuestIoNativeMediaFactoryScope admission(actual_owner,cursor.serial,*actual_handle,*kernel->memory());
      const util::GuestIoWrite output{cursor.original_output,bytes};
      delivered=XSUCCEEDED(util::WriteGuestIoBuffers(*kernel->memory(),std::span(&output,1),admission));
    }
    std::shared_ptr<const NativeServiceBackingLease> output_backing;
    {
      std::lock_guard lock(mutex);cursor.factory_returned=true;cursor.factory_succeeded=successful;
      cursor.delivered=delivered;
      if(!delivered)cursor.close_requested=true;
      if(cursor.insertion && cursor.insertion->actual_insert_observed_ &&
          !cursor.insertion->actual_reference_held_)cursor.deferred_until_stopped=true;
      output_backing=std::move(cursor.output_backing);
    }
    output_backing.reset(); // committed backing release outside metadata locks
    // The original output register is restored; no altered formal pointer
    // escapes the public export. A refused delivery does not expose the handle.
    c.r[10]=cursor.original_output;
    if (native_success && !delivered) c.r[3] = X_ERROR_CANCELLED;
    const uint32_t scratch=std::exchange(cursor.scratch,0u);
    if(scratch)kernel->memory()->SystemHeapFree(scratch);
  } else if(scope.kind==ScopeKind::kInit) {
    bool initialized=scope.provider_entered && Succeeded(uint32_t(c.r[3]));
    const uint32_t workspace=cursor.body+kNativeMediaEnumHeaderBytes;
    const auto source=Word(*kernel->memory(),workspace+0x23C);
    std::array<uint8_t,kNativeMediaSourceBytes> actual{};
    const auto nested=Word(*kernel->memory(),workspace+0x240);
    const bool primary=scope.query_words[1]!=0;
    initialized=initialized && source==workspace && nested==(primary?0:workspace) &&
        internal::ReadNativeWaitSnapshot(*kernel->memory(),workspace,actual);
    std::lock_guard lock(mutex);
    const auto attachment=initialized?TokenAttachment(actual):nullptr;
    initialized = initialized && attachment && attachment == cursor.selected_attachment &&
                  !ingress_closed && !cursor.close_requested && !retired &&
                  attachment->processing.source->SourceCurrentCached();
    cursor.initialized = initialized;
    if (!initialized) cursor.close_requested = true;
    if (cursor.active) {
      --cursor.active;
    } else {
      cursor.uncertain = true;
      uncertain = true;
    }
  } else if(scope.kind==ScopeKind::kCloseMessage) {
    std::lock_guard lock(mutex);cursor.close_message_returned=scope.provider_entered;cursor.close_result=uint32_t(c.r[3]);
  } else if(scope.kind==ScopeKind::kClose) {
    std::lock_guard lock(mutex);cursor.close_returned=true;cursor.close_in_flight=false;
  }
  // Backing tokens are released only after this actual synchronous own-return.
  // No return/status value is interpreted as APC delivery or worker drainage.
}

struct NativeMediaObjectCreation::State {
  std::weak_ptr<NativeMediaService> owner;
  uint64_t serial=0;
  bool completed=false;
};
NativeMediaObjectCreation::NativeMediaObjectCreation(std::unique_ptr<State> state):state_(std::move(state)) {}
NativeMediaObjectCreation::~NativeMediaObjectCreation()=default;
void NativeMediaObjectCreation::Complete(uint32_t status,uint32_t actual_body) noexcept try {
  if(!state_ || state_->completed)return;
  state_->completed=true;
  const auto owner=state_->owner.lock();if(!owner)return;
  auto& s=*owner->state_;
  std::lock_guard lock(s.mutex);
  const auto found=s.cursors.find(state_->serial);
  if(found==s.cursors.end())return;
  auto& cursor=*found->second;
  if(cursor.allocation_observed || cursor.factory_returned){cursor.uncertain=true;s.uncertain=true;return;}
  cursor.allocation_observed=true;
  cursor.allocation_succeeded=Succeeded(status) && actual_body>=sizeof(X_OBJECT_HEADER) &&
      uint64_t(actual_body)+cursor.family.body_bytes()<=uint64_t(1)<<32;
  if(cursor.allocation_succeeded)cursor.body=actual_body;
} catch(...) {}
NativeMediaObjectInsertion::NativeMediaObjectInsertion(std::weak_ptr<NativeMediaService> owner,
    KernelState* kernel,uint64_t creation,uint32_t body,uint32_t bytes,
    std::shared_ptr<NativeMediaObjectAdmission> admission,const XThread* insertion_thread,
    const void* insertion_context,uint32_t insertion_sp,uint32_t insertion_lr)
    :owner_(std::move(owner)),kernel_(kernel),creation_(creation),body_(body),bytes_(bytes),
     admission_(std::move(admission)),insertion_thread_(insertion_thread),
     insertion_context_(insertion_context),insertion_sp_(insertion_sp),insertion_lr_(insertion_lr) {}
NativeMediaObjectInsertion::~NativeMediaObjectInsertion()=default;
bool NativeMediaObjectInsertion::AdoptActual(XObject& actual,uint32_t handle,bool actual_new_wrapper) noexcept {
  return xboxkrnl::NativeMediaCountedBodyAccess::Adopt(*this,actual,handle,actual_new_wrapper);
}
bool NativeMediaObjectInsertion::ObserveNoInsertionActual(uint32_t actual_body,
    uint32_t failed_status) noexcept try {
  // Leaf metadata observer inside the actual OpenCounted GCRC. The private
  // capture already proved this exact factory/allocation/context; do not look
  // up the service, lock State, inspect the table, or remint that authority.
  if(!global_critical_region::is_held_by_current_thread() || !XThread::IsInThread() ||
     !kernel_ || actual_body!=body_ || !creation_ || !admission_ || !XFAILED(failed_status) ||
     actual_insert_observed_ || actual_reference_held_ || actual_object_ ||
     actual_outcome_.load(std::memory_order_acquire)!=ActualOutcome::kPending || owner_.expired())return false;
  const auto* actual=XThread::GetCurrentThread();
  if(actual!=insertion_thread_ || actual->kernel_state()!=kernel_ ||
     actual->thread_state()->context()!=insertion_context_)return false;
  const auto* context=actual->thread_state()->context();
  if(context->kernel_state!=kernel_ || Pointer(context->r[1])!=insertion_sp_ ||
     Pointer(context->lr)!=insertion_lr_)return false;
  actual_refusal_status_=failed_status;
  actual_outcome_.store(ActualOutcome::kNeverInserted,std::memory_order_release);
  return true;
} catch(...) {return false;}
struct NativeMediaObjectFree::State {
  std::weak_ptr<NativeMediaService> owner;
  uint64_t serial=0;
  uint32_t body=0;
  bool began=false,completed=false;
};
NativeMediaObjectFree::NativeMediaObjectFree(std::unique_ptr<State> state):state_(std::move(state)) {}
NativeMediaObjectFree::~NativeMediaObjectFree()=default;
void NativeMediaObjectFree::BeforeActualFree() noexcept try {
  if(!state_ || state_->began)return;
  state_->began=true;
  const auto owner=state_->owner.lock();if(!owner)return;
  auto& s=*owner->state_;std::shared_ptr<NativeMediaObjectInsertion> insertion;
  {
    std::lock_guard lock(s.mutex);const auto found=s.cursors.find(state_->serial);
    if(found==s.cursors.end() || found->second->body!=state_->body)return;
    found->second->body_free_entered=true;insertion=found->second->insertion;
  }
  if(insertion && !insertion->NeverInserted() &&
     !xboxkrnl::NativeMediaCountedBodyAccess::WithdrawExactWrapper(*insertion)) {
    std::lock_guard lock(s.mutex);s.uncertain=true;
    if(const auto found=s.cursors.find(state_->serial);found!=s.cursors.end())found->second->uncertain=true;
  }
} catch(...) {}
void NativeMediaObjectFree::Complete(bool executed) noexcept try {
  if(!state_ || !state_->began || state_->completed)return;
  state_->completed=true;
  const auto owner=state_->owner.lock();if(!owner)return;
  auto& s=*owner->state_;std::shared_ptr<NativeMediaObjectInsertion> insertion;
  {
    std::lock_guard lock(s.mutex);const auto found=s.cursors.find(state_->serial);
    if(found==s.cursors.end() || found->second->body!=state_->body)return;
    found->second->body_free_returned=executed;
    if(!executed){found->second->uncertain=true;s.uncertain=true;}
    insertion=found->second->insertion;
  }
  if(executed && insertion && !insertion->NeverInserted())
    xboxkrnl::NativeMediaCountedBodyAccess::DetachKernelAfterBodyGone(*insertion);
} catch(...) {}

std::unique_ptr<NativeMediaObjectCreation> NativeMediaService::CaptureObjectCreation(
    KernelState* kernel,const cpu::ppc::PPCContext* c,uint32_t type,uint32_t bytes,uint32_t output) noexcept try {
  if(!kernel || !c || type!=kNativeMediaEnumType)return {};
  const auto service=Lookup(kernel);if(!service)return {};
  const auto frame=ActualFrame(*kernel,*c,0x816F0F78);
  if(!frame || frame->lr!=0x816F0FBC || output!=frame->sp+0x50 || !service->state_->RootCurrent(0x816F0F78))return {};
  auto receipt=std::make_unique<NativeMediaObjectCreation::State>();receipt->owner=service;
  {
    auto& s=*service->state_;std::lock_guard lock(s.mutex);
    for(const auto& scope:s.scopes)if(scope.kind==State::ScopeKind::kFactory &&
        scope.frame.thread==frame->thread && scope.frame.pcr==frame->pcr &&
        scope.frame.process==frame->process && scope.frame.sp>=0xB0 && scope.frame.sp-0xB0==frame->sp &&
        bytes==scope.cursor->family.body_bytes()) {
      if(receipt->serial || scope.cursor->allocation_observed)return {};
      receipt->serial=scope.cursor->serial;
    }
  }
  if(!receipt->serial)return {};
  return std::unique_ptr<NativeMediaObjectCreation>(new NativeMediaObjectCreation(std::move(receipt)));
} catch(...) {return {};}
std::shared_ptr<NativeMediaObjectInsertion> NativeMediaService::CaptureObjectInsertion(
    KernelState* kernel,const cpu::ppc::PPCContext* c,uint32_t body,uint32_t output) noexcept try {
  if(!kernel || !c || !body)return {};
  const auto service=Lookup(kernel);if(!service)return {};
  const auto frame=ActualFrame(*kernel,*c,0x816F0F78);
  if(!frame || frame->lr!=0x816F1008 || !service->state_->RootCurrent(0x816F0F78) || !service->state_->TypeCurrent())return {};
  auto& s=*service->state_;std::lock_guard lock(s.mutex);
  std::shared_ptr<State::Cursor> matched;
  for(const auto& scope:s.scopes)if(scope.kind==State::ScopeKind::kFactory &&
      scope.frame.thread==frame->thread && scope.frame.pcr==frame->pcr &&
      scope.frame.process==frame->process && scope.frame.sp>=0xB0 && scope.frame.sp-0xB0==frame->sp &&
      scope.cursor->allocation_succeeded && scope.cursor->body==body && scope.cursor->scratch==output) {
    if(matched || scope.cursor->insertion)return {};
    matched=scope.cursor;
  }
  if(!matched)return {};
  auto insertion=std::shared_ptr<NativeMediaObjectInsertion>(new NativeMediaObjectInsertion(
      service,kernel,matched->serial,body,matched->family.body_bytes(),matched->admission,
      XThread::GetCurrentThread(),c,frame->sp,frame->lr));
  matched->insertion=insertion;return insertion;
} catch(...) {return {};}
std::unique_ptr<NativeMediaObjectFree> NativeMediaService::CaptureObjectFree(
    KernelState* kernel,const cpu::ppc::PPCContext* c,uint32_t body,uint32_t type,
    uint32_t allocation,uint32_t free_procedure) noexcept try {
  if(!kernel || !c || type!=kNativeMediaEnumType || body<sizeof(X_OBJECT_HEADER) ||
      allocation!=body-sizeof(X_OBJECT_HEADER) || free_procedure!=0x816E6B10)return {};
  const auto service=Lookup(kernel);if(!service || !ActualFrame(*kernel,*c,0) || !service->state_->RootCurrent(0x816E6B10))return {};
  auto receipt=std::make_unique<NativeMediaObjectFree::State>();receipt->owner=service;receipt->body=body;
  {auto& s=*service->state_;std::lock_guard lock(s.mutex);
    const auto cursor=s.ByBody(body);
    if(!cursor || !cursor->allocation_succeeded || cursor->body_free_entered)return {};
    receipt->serial=cursor->serial;
  }
  return std::unique_ptr<NativeMediaObjectFree>(new NativeMediaObjectFree(std::move(receipt)));
} catch(...) {return {};}

NativeMediaService::NativeMediaService(std::shared_ptr<State> state):state_(std::move(state)) {}
NativeMediaService::~NativeMediaService()=default;
std::shared_ptr<NativeMediaService> NativeMediaService::Lookup(KernelState* kernel) {
  return NativeSystemUiService::CaptureMediaService(kernel);
}
std::shared_ptr<NativeMediaService> NativeMediaService::CreateBeforeWorkers(Config config,std::string* error) {
  const auto fail=[&](const char* why)->std::shared_ptr<NativeMediaService>{if(error)*error=why;return {};};
  if(!config.catalog || !config.domain || !config.allocation || !config.catalog->calls() ||
     !config.catalog->calls()->kernel() || !config.catalog->calls()->module() ||
     !config.allocation->MatchesDomain(config.domain))return fail("Media actual root/driver/domain prerequisites missing");
  auto state=std::make_shared<State>(std::move(config));
  state->root_code=state->kernel->AcquireUserModuleExecutionLease(state->config.catalog->calls()->module());
  state->resident_domain=state->config.domain->Acquire();
  state->storage=NativeContentStorageDriver::Lookup(state->kernel);
  if(!state->root_code || !state->resident_domain || !state->storage)return fail("Media actual root/driver lifetime unavailable");
  for(const auto& code:NativeMediaCodeProfiles())if(!state->RootCurrent(code.address))
    return fail("Original media closure code/load changed");
  if(!state->RootData(0x815F9220,16) || !state->RootData(kNativeFaDescriptor,0xBC) || !state->TypeCurrent())
    return fail("Actual media builtin/type/data ownership unavailable");
  constexpr std::array<uint32_t,4> builtin{0x815F91BC,kNativeMediaApp,kNativeFaCallback,0};
  for(size_t n=0;n<builtin.size();++n)if(Word(*state->kernel->memory(),0x815F9220+uint32_t(n)*4)!=builtin[n])
    return fail("Original FA builtin identity changed");
  // Observe the already-owned FE initialization later. No FA initializer or
  // app table/globals are written by this component.
  auto result=std::shared_ptr<NativeMediaService>(new NativeMediaService(std::move(state)));
  result->state_->service=result;
  if(error)error->clear();return result;
}
bool NativeMediaService::BindContinuation(std::shared_ptr<NativeSystemTaskContinuation> continuation) {
  if(!continuation)return false;
  std::lock_guard lock(state_->mutex);
  if(!state_->continuation.expired() || state_->retired)return false;
  state_->continuation=std::move(continuation);return true;
}
bool NativeMediaService::ObserveFeReady(XThread& actual,std::string* error) {
  auto& s=*state_;
  const auto fail=[&](const char* why){if(error)*error=why;return false;};
  if(!XThread::IsInThread(&actual) || actual.kernel_state()!=s.kernel ||
     actual.native_frame_thread_identity().process_type!=X_PROCTYPE_SYSTEM || !s.RootCurrent(kNativeFaCallback))
    return fail("FA observation has no actual SYSTEM/bootstrap root");
  if(Word(*s.kernel->memory(),kNativeFaDescriptor+4)!=kNativeMediaApp ||
     Word(*s.kernel->memory(),kNativeFaDescriptor+0xC)!=kNativeFaCallback ||
     Word(*s.kernel->memory(),kNativeFaDescriptor+0x10)!=1)
    return fail("Existing FE did not establish the genuine FA callback");
  s.fe_observed.store(true,std::memory_order_release);
  if(error)error->clear();return true;
}

uint64_t NativeMediaService::GuardEntry(void* raw,uint64_t address) noexcept {
  auto* c=static_cast<cpu::ppc::PPCContext*>(raw);
  if(!c || !c->kernel_state || !HooksFunction(uint32_t(address)))return 1;
  if(address==0x81862318 && !NativeXmsgProvenance::HasActiveDashImport())return 1;
  bool exact_claim=false;
  try {
    const auto owner=Lookup(c->kernel_state);if(!owner)return 1;
    auto& s=*owner->state_;
    if (address == 0x816A2CF0 && Pointer(c->r[3]) == kNativeMediaApp &&
        Pointer(c->r[4]) == NativeMediaDashVideoPath::kMessage) {
      if (const auto video = s.CheckDashVideoStart(*c); video && !*video) {
        c->r[3] = uint64_t(int64_t(int32_t(kNotReady)));
        return 0;
      }
      return 1;
    }
    if (address == NativeMediaDashVideoPath::kProvider) {
      const auto admitted = s.AdmitDashVideoProvider(*c);
      if (admitted && !*admitted) {
        c->r[3] = uint64_t(int64_t(int32_t(kNotReady)));
        return 0;
      }
      return 1;
    }
    if (address == NativeMediaTitleReadProvider::kSourceLookup) {
      if (const auto video = s.ObserveDashVideoSourceLookup(*c, false)) {
        if (*video) return 1;
        c->r[3] = 0;
        return 0;
      }
      if (const auto selected = s.ObserveDashTitleReadSourceLookup(*c, false); selected && !*selected) {
        // This native helper returns the source object or null, not HRESULT.
        c->r[3] = 0;
        return 0;
      }
      return 1;
    }
    if(address==0x81862318) {
      if(const auto frame=ActualFrame(*s.kernel,*c,0x81862318))
        if(const auto row=s.AdmitImportedRow(*c,*frame);row && !*row) {
          c->r[3]=uint64_t(int64_t(int32_t(kNotReady)));return 0;
        }
      return 1;
    }
    exact_claim=s.Claimed(*c,uint32_t(address));
    const auto frame=ActualFrame(*s.kernel,*c,uint32_t(address));
    if(!frame || !s.RootCurrent(uint32_t(address)) || (exact_claim && s.uncertain)) {
      if(!exact_claim)return 1;
      s.uncertain=true;c->r[3]=uint64_t(int64_t(int32_t(kNotReady)));return 0;
    }
    if(address==0x8187AE98){s.EnterAttachment(*c,*frame);return 1;}
    if(address==0x818621F0){s.EnterToken(*c,*frame);return 1;}
    bool claimed=false,admitted=true;
    if(address==0x81706478) {
      admitted=s.AdmitBackend(*c,*frame,claimed);
      if(claimed && !admitted){c->r[3]=uint64_t(int64_t(int32_t(kNotReady)));return 0;}
      return 1;
    }
    if(address==0x816F0F78) {
      if (exact_claim) {
        // Every exact FA factory is provisional. No source, initialized query,
        // rows or activation are inferred from this real object allocation.
        claimed=true;admitted=s.EnterFactory(*c,*frame);
      }
    } else if(address==0x816A2F88 || address==0x816A2CF0 || address==0x816A2FF8) {
      admitted=s.EnterMessage(*c,*frame,claimed);
    } else {
      std::shared_ptr<State::Cursor> cursor;
      {std::lock_guard lock(s.mutex);
        cursor=address==0x816F1200?s.ByBody(uint32_t(c->r[3])):s.ByHandle(uint32_t(c->r[3]));
        // Cursor classification shares the same mutex as selected promotion,
        // ordinary retirement and BeginStop. The Enter methods revalidate the
        // actual admission after any intervening backing/provider work.
        if(cursor)claimed=address==0x816F1040?
            cursor->selected || !cursor->retire_ordinary:cursor->selected;
      }
      if(!cursor)return 1;
      if(address==0x816F1040) {
        if(claimed)admitted=s.EnterPrivate(*c,*frame,cursor);
      } else if(address==0x816F1070) {
        if(claimed) {
          admitted = NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
                         frame->process == X_PROCTYPE_TITLE
                     ? EnterDashTitleReadOrdinal(c) : s.EnterRead(*c,*frame,cursor);
        }
      } else if(address==0x816F1200) {
        if(claimed)admitted=s.EnterClose(*c,*frame,cursor);
      }
    }
    if(claimed && !admitted) {
      c->r[3]=uint64_t(int64_t(int32_t(kNotReady)));return 0;
    }
    return 1;
  } catch(...) {
    if(const auto owner=Lookup(c->kernel_state))owner->state_->uncertain=true;
    if(!exact_claim)return 1;
    c->r[3]=uint64_t(int64_t(int32_t(kAbort)));return 0;
  }
}
void NativeMediaService::ObserveReturn(void* raw,uint64_t address) noexcept {
  auto* c=static_cast<cpu::ppc::PPCContext*>(raw);
  if(!c || !c->kernel_state || address==0x81862318 ||
     address==NativeMediaSyncProvider::kBackend)return;
  try {
    const auto owner=Lookup(c->kernel_state);if(!owner)return;
    auto& s=*owner->state_;
    if (address == NativeMediaDashVideoPath::kProvider) {
      s.ReturnDashVideoProvider(*c);
      return;
    }
    if (address == NativeMediaTitleReadProvider::kSourceLookup) {
      if (const auto video = s.ObserveDashVideoSourceLookup(*c, true)) {
        if (!*video) c->r[3] = 0;
        return;
      }
      if (const auto selected = s.ObserveDashTitleReadSourceLookup(*c, true); selected && !*selected)
        c->r[3] = 0;
      return;
    }
    const auto frame=ActualFrame(*s.kernel,*c,uint32_t(address));
    if(!frame)return;
    if(address==0x8187AE98)s.ReturnAttachment(*c,*frame);
    else if(address==0x818621F0)s.ReturnToken(*c,*frame);
    else if (NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
             address == NativeMediaTitleReadOrdinal::kEntry && ReturnDashTitleReadOrdinal(c)) return;
    else if(!s.ReturnDirect(*c,*frame))s.ReturnScope(*c,*frame);
  } catch(...) {if(const auto owner=Lookup(c->kernel_state))owner->state_->uncertain=true;}
}
void NativeMediaService::BeforeCompletionPublication(void*) noexcept {
  // No selected asynchronous request is admitted by this finite cohort.
  // No Status write/APC completion is treated as native worker drainage.
}
std::optional<uint32_t> NativeMediaService::TryEnumerationOnOriginalCaller(
    KernelState* kernel,uint16_t ordinal,std::span<const uint32_t> args) noexcept try {
  if(!kernel)return {};
  const auto owner=Lookup(kernel);
  if(ordinal==0x24E) {
    if (!NativeMediaCreateArgumentsValid(args)) {
      if (!NativeXmsgProvenance::kDashTitleReadOwnsRetirement || args.size() != 8 ||
          !(NativeMediaDashVideoQuery::MatchesCreate(args.first<8>()) ||
            NativeMediaDashMusicQuery::MatchesSongCreate(args.first<8>()) ||
            NativeMediaDashMusicPlaylist::MatchesCreate(args.first<8>())) ||
          !XThread::IsInThread()) return {};
      auto* thread = XThread::GetCurrentThread();
      if (!thread || thread->kernel_state() != kernel || !thread->thread_state() ||
          !NativeXmsgProvenance::MatchesDashQueryFactory(
              thread->thread_state()->context(), args[7], args[2])) return {};
    }
    if(!owner || !owner->state_->FaCurrent())return kNotReady;
  } else {
    if((ordinal!=0x24F && ordinal!=0x250) || args.empty() || !owner)return {};
    std::lock_guard lock(owner->state_->mutex);
    const auto cursor=owner->state_->ByHandle(args[0]);
    if(!cursor)return {};
    // This family only admits the exact stock synchronous reader. The
    // general shim must not start a queued read with the same handle.
    if (ordinal == 0x250 && &cursor->family == &NativeMediaDashMusicPlaylist::Family())
      return kNotReady;
  }
  const auto& profile=NativeMediaOriginal(ordinal==0x24E?NativeMediaOriginalCall::kCreate:
      ordinal==0x24F?NativeMediaOriginalCall::kGetPrivate:NativeMediaOriginalCall::kEnumerate);
  if(args.size()!=profile.arguments)return kNotReady;
  if(!XThread::IsInThread())return kNotReady;
  auto* caller=XThread::GetCurrentThread();
  if(!caller || !XThread::IsInThread(caller) || caller->kernel_state()!=kernel ||
      global_critical_region::is_held_by_current_thread())return kNotReady;
  const auto result=owner->state_->Call(*caller,profile.address,args);
  return result.executed?uint32_t(result.value):kAbort;
} catch(...) {return kAbort;}
bool NativeMediaService::State::EnterImportedStart(cpu::ppc::PPCContext& c) {
  std::shared_ptr<ImportedCall> selected;
  const auto frame=ActualFrame(*kernel,c,0x816A2CF0);
  if(!frame || frame->process!=X_PROCTYPE_TITLE || frame->lr!=0xBCBCBCBC)return false;
  {
    std::lock_guard lock(mutex);
    for(const auto& call:imported_calls)
      if(call->caller.thread==frame->thread && call->caller.pcr==frame->pcr &&
         call->caller.sp>=cpu::kGuestCallExecuteStackPadding &&
         call->caller.sp-cpu::kGuestCallExecuteStackPadding==frame->sp) {
        if(selected)return false;
        selected=call;
      }
  }
  return selected && NativeXmsgProvenance::CurrentDashStart(&c,selected->capture);
}

std::optional<bool> NativeMediaService::State::AdmitImportedBackend(
    const cpu::ppc::PPCContext& c, const Frame& frame) {
  if(frame.process!=X_PROCTYPE_SYSTEM || frame.lr!=0x8170676C ||
     frame.sp>UINT32_MAX-0x54 ||
     Pointer(c.r[6])!=std::optional(frame.sp+0x50) ||
     Pointer(c.r[7])!=std::optional(frame.sp+0x54))return {};
  std::vector<std::shared_ptr<ImportedCall>> calls;
  {
    std::lock_guard lock(mutex);
    calls=imported_calls;
  }
  for(const auto& call:calls) {
    const auto fact=NativeXmsgProvenance::CurrentDispatch(
        const_cast<cpu::ppc::PPCContext*>(&c),call->capture);
    if(!fact || fact->app!=kNativeMediaApp ||
       fact->message!=kNativeMediaSourceMetadata || fact->delivery!=NativeXmsgProvenance::Delivery::kQueuedTask ||
       fact->provider_callback!=kNativeFaCallback || fact->provider_message!=0x80000007 ||
       fact->provider_argument!=fact->envelope || !fact->task)continue;
    // Use the common ledger's original publication fact. A genuinely selected
    // worker in another mode still receives its ordinary native failure and
    // cleanup, but does not receive source/backing authority from this lane.
    if(fact->task->original_queued_flags!=std::optional(kNativeMediaDashTitleQueueFlags))return false;
    const auto manager=Word(*kernel->memory(),0x81AAD7A8);
    std::array<uint32_t,5> words{};
    const auto& bytes=fact->copied_bytes;
    if(!manager || *manager!=uint32_t(c.r[3]) || Word(*kernel->memory(),*manager)!=std::optional(0x815FC954u) ||
       !FaCurrent() || !RootCurrent(0x81706738) || !RootCurrent(0x81703738) ||
       !RootCurrent(0x818613D0) || !RootCurrent(0x81863130) || !RootCurrent(0x81862318) ||
       !RootData(0x815FC96C,4) || Word(*kernel->memory(),0x815FC96C)!=std::optional(0x81706738u) ||
       Pointer(c.r[5])!=std::optional(fact->copied_argument) || !bytes ||
       bytes->size()!=kNativeMediaDirectPayloadBytes ||
       !ReadDirectWords(*kernel->memory(),fact->copied_argument,words) || words!=call->words)
      return false;
    for(size_t i=0;i<words.size();++i)
      if(words[i]!=xe::load_and_swap<uint32_t>(bytes->data()+i*4))return false;
    std::lock_guard lock(mutex);
    if(retired || uncertain || call->backend || call->backend_returned || !call->backing->current())return false;
    // This is exactly the FA wrapper's original dispatcher call. Returning
    // admitted executes its real native switch and writes the real outputs
    // into the caller's borrowed ranges. No host list or JPEG decoder runs.
    call->backend=frame;
    call->manager=*manager;
    call->dispatch=fact;
    return true;
  }
  return {};
}

std::shared_ptr<NativeMediaService::State::ImportedCall>
NativeMediaService::State::ImportedRowScope(const Frame& frame) {
  if(frame.lr!=kNativeMediaSourceListRowReturn || frame.process!=X_PROCTYPE_SYSTEM ||
     frame.sp>UINT32_MAX-kNativeMediaSourceListRowDepth)return {};
  std::lock_guard lock(mutex);
  for(const auto& call:imported_calls) {
    const auto& backend=call->backend;
    if(backend && backend->thread==frame.thread && backend->pcr==frame.pcr &&
       backend->sp==frame.sp+kNativeMediaSourceListRowDepth)return call;
  }
  return {};
}

bool NativeMediaService::State::ImportedRowMapping(const ImportedCall& call,
    const Frame& frame,uint32_t slot,uint32_t object,uint32_t output,uint32_t published) const {
  if(!object || (object&3) || !call.manager || call.manager>UINT32_MAX-0x1E08 ||
     !call.backing->current() ||
     !NativeMediaSourceListRowMatches(call.words[2],call.words[3],slot,published,output))return false;
  auto& memory=*kernel->memory();
  auto snapshot=global_critical_region::AcquireDirect();
  // The outer media mutex is the original FA manager's RTL critical section.
  // Its ownership word is the actual guest KTHREAD, rather than Task TLS.
  const auto* thread=XThread::GetCurrentThread();
  const auto recursion=Word(memory,call.manager+0x1E04);
  if(!recursion || !*recursion ||
     Word(memory,call.manager+0x1E08)!=std::optional(thread->guest_object()))return false;
  // Authenticate original non-tail caller frames. The 613D0 trampoline
  // transfers to 63130 without changing its caller's LR or adding a frame.
  return Word(memory,frame.sp+0xA0-8)==std::optional(0x81703A30u) &&
      Word(memory,frame.sp+0x130-8)==std::optional(0x8170661Cu) &&
      Word(memory,frame.sp+kNativeMediaSourceListRowDepth-8)==std::optional(0x8170676Cu) &&
      Word(memory,kNativeMediaSourceListIndex)==std::optional(kMediaIndexVtable) &&
      Word(memory,kNativeMediaSourceListIndex+kNativeMediaSourceListSlotOffset+slot*4)==std::optional(object);
}


std::optional<bool> NativeMediaService::State::AdmitImportedRow(
    cpu::ppc::PPCContext& c,const Frame& frame) {
  const auto call=ImportedRowScope(frame);
  if(!call)return {};
  try {
    if(NativeXmsgProvenance::CurrentDispatch(&c,call->capture)!=call->dispatch)return false;
    const auto index=Pointer(c.r[3]),object=Pointer(c.r[4]),slot=Pointer(c.r[5]),
        output=Pointer(c.r[6]),published=Pointer(c.r[26]);
    if(index!=std::optional(kNativeMediaSourceListIndex) || !object || !slot || !output || !published ||
       !ImportedRowMapping(*call,frame,*slot,*object,*output,*published))return false;
    auto& memory=*kernel->memory();
    const auto vtable=Word(memory,*object);
    if(!vtable || !*vtable)return false;
    if(*vtable!=kUsbVtable)return true;
    if(*slot<kNativeMediaSourceListFirstUsbSlot)return false;

    std::shared_ptr<const Attachment> attachment;
    {
      std::lock_guard lock(mutex);
      if(retired || uncertain || call->active_row || call->rows[*slot].object)return false;
      const auto found=attachments.find(*object);
      if(found!=attachments.end())attachment=found->second;
      if((attachment && attachment->transitioning) ||
         std::any_of(attachment_calls.begin(),attachment_calls.end(),
             [object](const auto& active){return active.object==*object;}))return false;
    }
    const auto native=ReadUsbSourceRow(memory,*object);
    if(!native)return false;
    std::shared_ptr<xam::SelectedMediaUse> source_use;
    if(attachment) {
      const auto& source=attachment->processing.source;
      if(!source || !native->SelectableMass() || native->kind!=attachment->kind ||
         native->identity!=attachment->native_identity ||
         source->guest_volume_root_!=std::string_view(
           reinterpret_cast<const char*>(native->path.data()),13))return false;
      std::error_code error;
      // The private proof form is try-only and obtains the counted use from
      // the exact current registry generation. No observing host IO or wait
      // for storage mutation occurs inside the original native manager lock.
      source_use=kernel->xam_state()->content_manager()->sources().CaptureSelectedMediaUse(source,error);
      if(error || !source_use)return false;
    } else if(native->SelectableMass()) {
      return false; // Native name equality without an actual attach receipt.
    }
    {
      // Revalidate under GCRC -> Media State. An actual pending attachment
      // transition announces itself before its original USB body changes bytes.
      auto snapshot=global_critical_region::AcquireDirect();
      const auto repeated=ReadUsbSourceRow(memory,*object);
      std::lock_guard lock(mutex);
      const auto actual=attachments.find(*object);
      if(retired || uncertain || call->active_row || call->rows[*slot].object ||
         !repeated || *repeated!=*native ||
         std::any_of(attachment_calls.begin(),attachment_calls.end(),
             [object](const auto& active){return active.object==*object;}) ||
         (attachment ? actual==attachments.end() || actual->second!=attachment ||
            attachment->transitioning || !source_use->current() :
            actual!=attachments.end()))return false;
      auto& row=call->rows[*slot];
      row.object=*object;row.output=*output;
      row.attachment=std::move(attachment);row.source_use=std::move(source_use);
      call->active_row=*slot;
    }
    return true;
  } catch(...) {return false;}
}

void NativeMediaService::State::ReturnImportedRow(cpu::ppc::PPCContext& c,const Frame& frame) {
  const auto call=ImportedRowScope(frame);
  if(!call)return;
  uint32_t slot=0,object=0,output=0;
  std::shared_ptr<const Attachment> attachment;
  {
    std::lock_guard lock(mutex);
    if(!call->active_row)return;
    slot=*call->active_row;
    const auto& row=call->rows[slot];
    object=row.object;output=row.output;attachment=row.attachment;
  }
  // Both the original row and surrounding provider must still be the same
  // frame. A genuine native failure has no published row prefix to suppress.
  const auto published=Pointer(c.r[26]);
  auto& memory=*kernel->memory();
  const bool same_return=NativeXmsgProvenance::CurrentDispatch(&c,call->capture)==call->dispatch &&
      Pointer(c.r[28])==std::optional(kNativeMediaSourceListIndex) &&
      Pointer(c.r[29])==std::optional(output) && Pointer(c.r[31])==std::optional(slot);
  if(!same_return) {
    uncertain=true;
    if(Succeeded(uint32_t(c.r[3])))c.r[3]=uint64_t(int64_t(int32_t(kNotReady)));
    return; // A different row cannot retire the active receipt.
  }
  const bool mapped=published && ImportedRowMapping(*call,frame,slot,object,output,*published);
  auto snapshot=global_critical_region::AcquireDirect();
  const auto native=ReadUsbSourceRow(memory,object);
  std::array<uint8_t,kNativeMediaSourceBytes> token;
  const bool token_matches=!attachment ||
      (internal::ReadNativeWaitSnapshot(memory,output,token) &&
       xe::load_and_swap<uint32_t>(token.data())==slot &&
       std::equal(attachment->native_identity.begin(),attachment->native_identity.end(),token.begin()+4));
  std::lock_guard lock(mutex);
  if(call->active_row!=std::optional(slot))return;
  auto& row=call->rows[slot];
  const auto current=attachments.find(object);
  const bool valid=mapped && !row.transitioning && native && token_matches &&
      Word(memory,object)==std::optional(kUsbVtable) &&
      (attachment ? current!=attachments.end() && current->second==attachment &&
         !attachment->transitioning && row.source_use->current() &&
         native->SelectableMass() && native->kind==attachment->kind &&
         native->identity==attachment->native_identity :
         current==attachments.end() && !native->SelectableMass());
  call->active_row.reset();
  // Original 818631C4 tests r3 and publishes only its already-written prefix.
  // Keep every admitted use in the request, including a refused row, through
  // the independent actual caller/Task/event/packet retirement join.
  if(!valid && Succeeded(uint32_t(c.r[3])))c.r[3]=uint64_t(int64_t(int32_t(kNotReady)));
}

void NativeMediaService::State::ReturnImportedBackend(cpu::ppc::PPCContext& c,const Frame& frame) {
  if(frame.lr!=0x8170676C || frame.process!=X_PROCTYPE_SYSTEM)return;
  std::shared_ptr<ImportedCall> call;
  {
    std::lock_guard lock(mutex);
    for(const auto& candidate:imported_calls) {
      const auto& backend=candidate->backend;
      if(backend && backend->thread==frame.thread && backend->pcr==frame.pcr &&
         backend->sp==frame.sp) {call=candidate;break;}
    }
  }
  if(!call)return;
  if(NativeXmsgProvenance::CurrentDispatch(&c,call->capture)!=call->dispatch)return;
  std::lock_guard lock(mutex);
  if(call->active_row) {
    uncertain=true;
    if(Succeeded(uint32_t(c.r[3])))c.r[3]=uint64_t(int64_t(int32_t(kNotReady)));
    return;
  }
  // Worker reuse may give the next invocation the same native stack. Stop
  // matching this frame now while retaining this call's source uses.
  call->backend.reset();
  call->backend_returned=true;
}

void NativeMediaService::ObserveImportedProviderReturn(void* raw,uint32_t cut) noexcept {
  if (cut == NativeMediaSyncProvider::kBackendReturn) {
    auto* context = static_cast<cpu::ppc::PPCContext*>(raw);
    if (!context || !context->kernel_state) return;
    const auto owner = Lookup(context->kernel_state);
    if (!owner) return;
    try {
      owner->state_->ObserveDirectBackendReturn(*context);
    } catch (...) {
      owner->state_->uncertain = true;
    }
    return;
  }
  if (NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
      cut == NativeMediaTitleReadProvider::kBackendReturn && ReturnDashTitleReadBackend(raw)) return;
  if(!NativeXmsgProvenance::HasActiveDashImport())return;
  auto* c=static_cast<cpu::ppc::PPCContext*>(raw);
  if(!c || !c->kernel_state)return;
  try {
    const auto owner=Lookup(c->kernel_state);if(!owner)return;
    auto& s=*owner->state_;
    if(cut==kNativeMediaSourceListRowReturn) {
      if(const auto frame=ActualFrame(*s.kernel,*c,0x81863130))s.ReturnImportedRow(*c,*frame);
    } else if(cut==0x8170676C) {
      if(const auto frame=ActualFrame(*s.kernel,*c,0x81706738))s.ReturnImportedBackend(*c,*frame);
    }
  } catch(...) {
    if(const auto owner=Lookup(c->kernel_state))owner->state_->uncertain=true;
  }
}

struct NativeMediaService::DashTitleRead {
  NativeXmsgProvenance::DashTitleReadBranch origin;
  NativeMediaTitleReadRequest request;
  std::shared_ptr<State::Cursor> cursor;
  std::shared_ptr<NativeMediaObjectInsertion> insertion;
  std::shared_ptr<const State::Attachment> attachment;
  std::shared_ptr<xam::SelectedMediaUse> source_use;
  std::shared_ptr<const NativeAvatarBackingLease> backing;
  std::shared_ptr<KernelState::UserModuleExecutionLease> title_code;
  NativeMediaTitleReadOrdinal ordinal;
  Frame ordinal_frame;
  NativeXmsgProvenance::Capture capture;
  std::optional<NativeXmsgProvenance::FrameFact> cancel_frame;
  bool cancel_returned = false;
  bool client_destination_reused = false;
  bool OwnsClientDestination() const noexcept {
    return cancel_frame || (!client_destination_reused &&
        NativeXmsgProvenance::DashReadDestinationOf(capture) !=
            NativeXmsgProvenance::DashReadDestination::kPublished);
  }
  bool start_admitted = false;
  bool original_bridge_returned = false;
  bool post_birth_failure_retained_only = false;
  struct Backend {
    Frame frame;
    std::shared_ptr<const NativeXmsgProvenance::DispatchFact> dispatch;
    bool admitted = false;
    std::optional<Frame> lookup;
    std::optional<NativeMediaTitleReadProvider::Result> result;
  };
  std::optional<Backend> backend;
};

bool NativeMediaService::State::DashTitleReadSourceCurrent(const DashTitleRead& read) const {
  const auto& cursor = read.cursor;
  const auto& attachment = read.attachment;
  const auto current = attachments.find(attachment->object);
  return cursor->selected && cursor->initialized && cursor->active &&
         cursor->insertion == read.insertion && read.insertion->actual_reference_held_ &&
         cursor->selected_attachment == attachment && current != attachments.end() &&
         current->second == attachment && !attachment->transitioning &&
         cursor->source_use == read.source_use && read.source_use->current() &&
         attachment->processing.source && attachment->processing.source->SourceCurrentCached() &&
         read.backing && read.backing->current();
}

std::optional<bool> NativeMediaService::State::EnterDashTitleReadStart(
    cpu::ppc::PPCContext& context, const Frame& frame) {
  using Ordinal = NativeMediaTitleReadOrdinal;
  if (frame.function != 0x816A2CF0 || frame.lr != Ordinal::kStart + 4 ||
      frame.process != X_PROCTYPE_TITLE) return {};
  std::shared_ptr<DashTitleRead> read;
  NativeXmsgProvenance::Capture capture;
  {
    std::lock_guard lock(mutex);
    for (const auto& active : dash_title_reads) {
      const auto& ordinal = active->ordinal_frame;
      if (active->ordinal.entered && !active->ordinal.ordinal_returned &&
          ordinal.thread == frame.thread && ordinal.pcr == frame.pcr &&
          ordinal.sp >= Ordinal::kDepth && frame.sp == ordinal.sp - Ordinal::kDepth) {
        if (read) return false;
        read = active;
        capture = read->capture;
      }
    }
  }
  if (!read) return {};
  if (!NativeXmsgProvenance::CurrentDashTitleReadStart(&context, capture)) return false;
  std::lock_guard lock(mutex);
  if (retired || ingress_closed || uncertain || read->start_admitted ||
      !read->ordinal.reference_acquired || read->ordinal.release_entered ||
      read->cursor->close_requested || !DashTitleReadSourceCurrent(*read) ||
      !NativeXmsgProvenance::SameCapture(read->capture, capture)) return false;
  read->start_admitted = true;
  return true;
}

bool NativeMediaService::State::DashTitleReadBackendCodeCurrent(uint32_t message) const {
  using Provider = NativeMediaTitleReadProvider;
  const auto family_branch = Provider::FamilyBranch(message);
  if (!family_branch || !FaCurrent() || !RootCurrent(Provider::kWrapper) ||
      !RootCurrent(Provider::kBackend) || !RootCurrent(Provider::kSourceLookup) ||
      !RootData(0x815FC96C, 4) || !RootData(0x81AAD7A8, 4)) return false;
  std::array<uint32_t, 4> family_code{};
  switch (message) {
    case kNativeMediaQueryRead:
      family_code = {0x81702370, 0x81861538, 0x81867BC0, 0x81866A58};
      break;
    case kNativeMediaPictureQueryRead:
      family_code = {0x81702448, 0x818615F8, 0x81867C00, 0x81866BD8};
      break;
    case NativeMediaDashVideoQuery::kRead:
      family_code = {0x81702520, 0x81861658, 0x81867C20, 0x81866C98};
      break;
    case NativeMediaDashMusicQuery::kSongRead:
      family_code = {0x81701E80, 0x81861598, 0x81867BE0, 0x81866B18};
      break;
    default:
      return false;
  }
  for (const uint32_t address : family_code)
    if (!RootCurrent(address)) return false;
  if (message == NativeMediaDashVideoQuery::kRead && !RootCurrent(0x81862CC0)) return false;
  if (message == NativeMediaDashMusicQuery::kSongRead && !RootCurrent(0x81862C20)) return false;
  if (!DashTitleFaRouteCurrent(message, family_branch)) return false;
  auto global = global_critical_region::AcquireDirect();
  return Word(*kernel->memory(), 0x815FC96C) == std::optional(Provider::kWrapper);
}

bool NativeMediaService::State::DashTitleFaRouteCurrent(uint32_t message,
                                                        uint32_t branch) const {
  if (!RootCurrent(0x81703738)) return false;
  const uint32_t first_entry = 0x815FC878 + message - 0x70008;
  const uint32_t second_entry = 0x815FC730 + (message - 0x70014) * 2;
  if (!RootData(first_entry, 1) || !RootData(second_entry, 2)) return false;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  std::array<uint8_t, 1> first{};
  std::array<uint8_t, 2> second{};
  return internal::ReadNativeWaitSnapshot(memory, first_entry, first) && first[0] == 74 &&
         internal::ReadNativeWaitSnapshot(memory, second_entry, second) &&
         xe::load_and_swap<uint16_t>(second.data()) == branch;
}

bool NativeMediaService::State::DashMusicControlCodeCurrent(
    const NativeMediaDashMusicControl::Site& site) const {
  if (site.message == NativeMediaDashMusicControl::kSetVolume ||
      site.message == NativeMediaDashMusicControl::kCurrentSong)
    return DashMusicRouteCurrent(site.message, 61, 0, site.provider);
  if (!FaCurrent() || !RootCurrent(0x81706478) || !RootCurrent(site.provider)) return false;
  if (site.message == 0x70046) {
    return DashTitleFaRouteCurrent(site.message, 0x2E0) && RootCurrent(0x81863080) &&
           RootCurrent(0x81862318);
  }
  const uint32_t fa_entry = 0x815FC878 + site.message - 0x70008;
  const uint32_t state_entry = 0x815FC7F8 + site.message - 0x70001;
  if (!RootCurrent(0x81705168) || !RootData(fa_entry, 1) || !RootData(state_entry, 1))
    return false;
  auto read = global_critical_region::AcquireDirect();
  std::array<uint8_t, 1> fa{}, control{};
  auto& memory = *kernel->memory();
  // FA slot 92 branches to the player-state dispatcher. Its second table
  // selects the handler under the original player-state critical section.
  return internal::ReadNativeWaitSnapshot(memory, fa_entry, fa) && fa[0] == 92 &&
         internal::ReadNativeWaitSnapshot(memory, state_entry, control) &&
         0x817051CC + uint32_t(control[0]) * 4 == site.state_branch;
}

bool NativeMediaService::State::DashMusicRouteCurrent(
    uint32_t message, uint32_t fa_slot, uint32_t state_slot, uint32_t provider) const {
  if (message < 0x70001 || message > 0x70057 ||
      !FaCurrent() || !RootCurrent(0x81706478) || !RootCurrent(provider)) return false;
  // Commands below 70008 take the original dispatcher default branch.
  const bool first_table = message >= 0x70008;
  if (!first_table && fa_slot != 92) return false;
  const uint32_t fa_entry = first_table ? 0x815FC878 + message - 0x70008 : 0;
  const uint32_t state_entry = 0x815FC7F8 + message - 0x70001;
  if ((first_table && !RootData(fa_entry, 1)) ||
      (fa_slot == 92 && (!RootCurrent(0x81705168) || !RootData(state_entry, 1))) ||
      (fa_slot == 61 && !RootCurrent(0x81706090))) return false;
  auto read = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  std::array<uint8_t, 1> fa{}, control{};
  return (!first_table || (internal::ReadNativeWaitSnapshot(memory, fa_entry, fa) && fa[0] == fa_slot)) &&
         (fa_slot != 92 || (internal::ReadNativeWaitSnapshot(memory, state_entry, control) &&
                            control[0] == state_slot));
}

std::optional<uint32_t> NativeMediaService::State::DashMusicManager() const {
  using Setup = NativeMediaDashMusicSetup;
  if (!RootData(Setup::kManagerCell, 4)) return {};
  auto& memory = *kernel->memory();
  const auto manager = Word(memory, Setup::kManagerCell);
  if (!manager || !Setup::Fits(*manager, Setup::kPendingLoad + 4) ||
      Word(memory, *manager) != 0x815FC954u) return {};
  return manager;
}

std::optional<bool> NativeMediaService::State::AdmitDashTitleReadBackend(
    const cpu::ppc::PPCContext& context, const Frame& frame) {
  using Provider = NativeMediaTitleReadProvider;
  if (frame.lr != Provider::kBackendReturn || frame.process != X_PROCTYPE_SYSTEM) return {};
  const auto selected = NativeXmsgProvenance::CurrentDashTitleReadDispatch(
      const_cast<cpu::ppc::PPCContext*>(&context));
  if (!selected) return {};
  const auto& fact = selected->fact;
  if (!fact || fact->app != kNativeMediaApp || !fact->task ||
      fact->delivery != NativeXmsgProvenance::Delivery::kQueuedTask ||
      fact->provider_callback != kNativeFaCallback ||
      fact->provider_message != Provider::kQueuedControl || fact->provider_argument2 ||
      fact->provider_argument != fact->envelope || fact->copied_argument_bytes != 0x20 ||
      fact->task->thread != frame.thread || fact->task->pcr != frame.pcr ||
      !fact->task->original_queued_flags ||
      !NativeMediaTitleReadOrdinal::MatchesDedicatedWorker(*fact->task->original_queued_flags) ||
      !Provider::MatchesFrame(frame.sp, frame.lr, Pointer(context.r[6]).value_or(0),
                             Pointer(context.r[7]).value_or(0)) ||
      Pointer(context.r[4]) != std::optional(fact->message) ||
      Pointer(context.r[5]) != std::optional(fact->copied_argument) ||
      !fact->copied_bytes || !DashTitleReadBackendCodeCurrent(fact->message)) return false;

  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  const auto manager = Word(memory, 0x81AAD7A8);
  std::array<uint8_t, 0x20> live_packet{};
  if (!manager || !*manager || Pointer(context.r[3]) != manager ||
      Word(memory, *manager) != std::optional(0x815FC954u) ||
      !internal::ReadNativeWaitSnapshot(memory, fact->copied_argument, live_packet)) return false;

  std::lock_guard lock(mutex);
  if (retired || uncertain) return false;
  for (const auto& read : dash_title_reads) {
    if (!NativeXmsgProvenance::SameCapture(read->capture, selected->capture)) continue;
    const auto& request = read->request;
    if (read->backend || !read->start_admitted || request.message() != fact->message ||
        request.overlap() != fact->original_overlap || request.overlap() != fact->native_overlap ||
        !request.MatchesCopiedRequest(fact->envelope, fact->copied_argument, *fact->copied_bytes) ||
        !request.MatchesCopiedRequest(fact->envelope, fact->copied_argument, live_packet)) return false;

    const auto workspace = request.body() + kNativeMediaEnumHeaderBytes;
    std::array<uint8_t, kNativeMediaSourceBytes> token{};
    const bool same_source = DashTitleReadSourceCurrent(*read) &&
        internal::ReadNativeWaitSnapshot(memory, workspace, token) &&
        TokenAttachment(token) == read->attachment &&
        Word(memory, workspace + 0x23C) == std::optional(workspace);
    // A withdrawn source yields the existing bounded backend refusal. The
    // original FA wrapper still owns this result and native Complete, so its
    // real caller return must be observed for both allowed and refused lanes.
    read->backend = DashTitleRead::Backend{frame, fact, same_source, {}, {}};
    return same_source;
  }
  return false;
}

std::optional<bool> NativeMediaService::State::ObserveDashTitleReadSourceLookup(
    cpu::ppc::PPCContext& context, bool returning) {
  using Provider = NativeMediaTitleReadProvider;
  const auto frame = ActualFrame(*kernel, context, Provider::kSourceLookup);
  if (!frame || frame->process != X_PROCTYPE_SYSTEM ||
      (frame->lr != Provider::SourceLookupReturn(kNativeMediaQueryRead) &&
       frame->lr != Provider::SourceLookupReturn(kNativeMediaPictureQueryRead) &&
       frame->lr != Provider::SourceLookupReturn(NativeMediaDashVideoQuery::kRead) &&
       frame->lr != Provider::SourceLookupReturn(NativeMediaDashMusicQuery::kSongRead))) return {};
  // An already bound native backend frame remains claimed if the common
  // dispatch proof disappears before the native source lookup.
  const auto claimed = [&] {
    std::lock_guard lock(mutex);
    return std::any_of(dash_title_reads.begin(), dash_title_reads.end(),
        [&](const auto& read) {
          const auto& backend = read->backend;
          return backend && backend->admitted && !backend->result &&
                 frame->lr == Provider::SourceLookupReturn(read->request.message()) &&
                 backend->frame.sp >= Provider::kSourceLookupDepth &&
                 frame->sp == backend->frame.sp - Provider::kSourceLookupDepth &&
                 backend->frame.thread == frame->thread && backend->frame.pcr == frame->pcr;
        });
  }();
  const auto selected = NativeXmsgProvenance::CurrentDashTitleReadDispatch(&context);
  if (!selected) return claimed ? std::optional(false) : std::nullopt;
  const auto& fact = selected->fact;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel->memory();
  const auto manager = Word(memory, 0x81AAD7A8);
  std::lock_guard lock(mutex);
  for (const auto& read : dash_title_reads) {
    if (!NativeXmsgProvenance::SameCapture(read->capture, selected->capture)) continue;
    auto& backend = read->backend;
    if (!backend || !backend->admitted || backend->result || !fact ||
        backend->dispatch != fact || frame->lr != Provider::SourceLookupReturn(read->request.message()) ||
        backend->frame.sp < Provider::kSourceLookupDepth ||
        frame->sp != backend->frame.sp - Provider::kSourceLookupDepth ||
        backend->frame.thread != frame->thread || backend->frame.pcr != frame->pcr) return false;
    const auto workspace = read->request.body() + kNativeMediaEnumHeaderBytes;
    std::array<uint8_t, kNativeMediaSourceBytes> token{};
    const auto* thread = XThread::GetCurrentThread();
    // This is the actual manager critical section that encloses the source
    // lookup and native enumeration. Validate its owner before trusting slot
    // coordinates or a source object that could be reused by a new attachment.
    const bool source_current = !retired && !uncertain && manager && *manager &&
        *manager <= UINT32_MAX - 0x1E08 && thread &&
        Word(memory, *manager + 0x1E04).value_or(0) &&
        Word(memory, *manager + 0x1E08) == std::optional(thread->guest_object()) &&
        DashTitleReadSourceCurrent(*read) &&
        internal::ReadNativeWaitSnapshot(memory, workspace, token) &&
        TokenAttachment(token) == read->attachment;
    if (returning) {
      // The return hook also runs on a deliberately denied entry. Its null
      // preserves the original query's unavailable-source branch.
      const auto result = Pointer(context.r[3]);
      if (!backend->lookup || *backend->lookup != *frame) return result == std::optional(0u);
      backend->lookup.reset();
      return result == std::optional(0u) ||
             (source_current && result == std::optional(read->attachment->object));
    }
    if (!source_current || backend->lookup ||
        Pointer(context.r[3]) != std::optional(kNativeMediaSourceListIndex) ||
        Pointer(context.r[4]) != std::optional(workspace) ||
        Pointer(context.r[5]) != std::optional(0u)) return false;
    const auto slot = xe::load_and_swap<uint32_t>(token.data());
    if (slot < kNativeMediaSourceListFirstUsbSlot || slot >= kNativeMediaSourceMetadataCapacity ||
        Word(memory, kNativeMediaSourceListIndex + kNativeMediaSourceListSlotOffset + slot * 4) !=
            std::optional(read->attachment->object) ||
        Word(memory, read->attachment->object) != std::optional(kUsbVtable)) return false;
    backend->lookup = *frame;
    return true;
  }
  return false;
}

bool NativeMediaService::ReturnDashTitleReadBackend(void* raw) noexcept try {
  using Provider = NativeMediaTitleReadProvider;
  if (!raw) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return false;
  auto& state = *owner->state_;
  const auto frame = ActualFrame(*state.kernel, context, Provider::kBackend);
  if (!frame || frame->process != X_PROCTYPE_SYSTEM || frame->lr != Provider::kBackendReturn) return false;
  const auto selected = NativeXmsgProvenance::CurrentDashTitleReadDispatch(raw);
  if (!selected) return false;
  const auto& fact = selected->fact;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *state.kernel->memory();
  const auto status = Pointer(context.r[3]);
  const auto items = Word(memory, frame->sp + Provider::kItemsOffset);
  const auto extended = Word(memory, frame->sp + Provider::kExtendedOffset);
  std::lock_guard lock(state.mutex);
  for (const auto& read : state.dash_title_reads) {
    if (!NativeXmsgProvenance::SameCapture(read->capture, selected->capture)) continue;
    auto& backend = read->backend;
    if (!backend || !fact || backend->frame != *frame || fact != backend->dispatch ||
        Pointer(context.r[31]) != std::optional(fact->envelope) || backend->result ||
        backend->lookup ||
        !status || !items || !extended || !read->request.MatchesProviderItems(*items) ||
        (!backend->admitted && (*status != kNotReady || *items || *extended))) {
      state.uncertain = true;
      return true;
    }
    backend->result = Provider::Result{*status, *items, *extended};
    return true;
  }
  return true;
} catch (...) { return false; }

std::optional<std::array<uint32_t, 3>> NativeMediaService::DashTitleReadCompletionInput(
    void* raw, const NativeXmsgProvenance::DashTitleReadDispatch& selected) noexcept try {
  if (!raw || !selected.fact) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& state = *owner->state_;
  const auto frame = ActualFrame(*state.kernel, context, 0x816A2588);
  if (!frame || frame->process != X_PROCTYPE_SYSTEM ||
      frame->lr != NativeMediaTitleReadProvider::kCompleteCall + 4) return {};
  std::lock_guard lock(state.mutex);
  if (state.retired) return {};
  for (const auto& read : state.dash_title_reads) {
    if (!NativeXmsgProvenance::SameCapture(read->capture, selected.capture)) continue;
    const auto& backend = read->backend;
    if (!backend || !backend->result || backend->lookup || backend->dispatch != selected.fact ||
        backend->frame.sp != frame->sp || backend->frame.thread != frame->thread ||
        backend->frame.pcr != frame->pcr || !read->backing || !read->backing->current()) return {};
    const auto& result = *backend->result;
    return std::array<uint32_t, 3>{result.status, result.items, result.extended};
  }
  return {};
} catch (...) { return {}; }

void NativeMediaService::ReleaseDashTitleReadClientBacking(KernelState* kernel,
    const NativeXmsgProvenance::Capture& capture) noexcept try {
  if (global_critical_region::is_held_by_current_thread()) return;
  if (NativeXmsgProvenance::DashReadDestinationOf(capture) !=
      NativeXmsgProvenance::DashReadDestination::kPublished) return;
  const auto owner = Lookup(kernel);
  if (!owner) return;
  auto& state = *owner->state_;
  std::shared_ptr<const NativeAvatarBackingLease> backing;
  {
    std::lock_guard lock(state.mutex);
    for (const auto& read : state.dash_title_reads) {
      if (!NativeXmsgProvenance::SameCapture(read->capture, capture)) continue;
      // A native wait=1 cancel already entered before publication can still
      // read Status. Keep its original backing through the matching return.
      if (!read->cancel_frame) backing = std::move(read->backing);
      break;
    }
  }
  backing.reset();
} catch (...) {}

void NativeMediaService::RetireDashTitleReadCapture(KernelState* kernel,
    const NativeXmsgProvenance::Capture& capture) noexcept try {
  const auto owner = Lookup(kernel);
  if (!owner) return;
  const auto& state = *owner->state_;
  std::shared_ptr<DashTitleRead> read;
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find_if(state.dash_title_reads.begin(), state.dash_title_reads.end(),
        [&](const auto& active) { return NativeXmsgProvenance::SameCapture(active->capture, capture); });
    if (found == state.dash_title_reads.end()) return;
    read = *found;
  }
  owner->RetireDashTitleRead(read);
} catch (...) {}

bool NativeMediaService::DispatchDashTitleRead(void* raw,
    const NativeXmsgProvenance::DashTitleReadBranch& origin) noexcept {
  if (!raw) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  std::shared_ptr<NativeMediaService> owner;
  std::shared_ptr<DashTitleRead> read;
  try {
    owner = Lookup(context.kernel_state);
    if (!owner) return false;
    read = ReserveDashTitleRead(raw, origin);
    if (!read) return false;
    bool issued = false;
    {
      std::lock_guard lock(owner->state_->mutex);
      issued = !owner->state_->ingress_closed && !owner->state_->retired;
      read->ordinal.issued = issued;
    }
    if (!issued) {
      owner->RetireDashTitleRead(read);
      context.r[3] = kNotReady;
      return true;
    }
    const auto result = owner->state_->Call(*XThread::GetCurrentThread(),
        NativeMediaTitleReadOrdinal::kEntry, origin.arguments);
    context.r[3] = result.executed ? uint32_t(result.value) : kAbort;
    const bool stopped_only = result.executed &&
        NativeXmsgProvenance::OriginalTitleMediaPostBirthFailureRetainable(
            read->capture, read->request.overlap());
    {
      std::lock_guard lock(owner->state_->mutex);
      read->original_bridge_returned = result.executed;
      read->post_birth_failure_retained_only = stopped_only;
    }
    // If the original branch never supplies terminal proof, the exact
    // reservation remains. A host result is not authority to drop it.
    owner->RetireDashTitleRead(read);
    return true;
  } catch (...) {
    if (!read) return false;
    if (owner) owner->state_->uncertain = true;
    context.r[3] = kAbort;
    return true;
  }
}

bool NativeMediaService::EnterDashTitleReadOrdinal(void* raw) noexcept try {
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return false;
  auto& state = *owner->state_;
  const auto frame = ActualFrame(*state.kernel, context, NativeMediaTitleReadOrdinal::kEntry);
  if (!frame || frame->process != X_PROCTYPE_TITLE || frame->lr != 0xBCBCBCBC) return false;
  std::lock_guard lock(state.mutex);
  for (const auto& read : state.dash_title_reads) {
    const auto& origin = read->origin;
    if (!read->ordinal.issued || read->ordinal.entered || frame->thread != origin.frame.thread ||
        frame->pcr != origin.frame.pcr || origin.frame.sp < cpu::kGuestCallExecuteStackPadding ||
        frame->sp != origin.frame.sp - cpu::kGuestCallExecuteStackPadding) continue;
    for (size_t i = 0; i < origin.arguments.size(); ++i)
      if (Pointer(context.r[i + 3]) != std::optional(origin.arguments[i])) return false;
    if (!read->cursor->active || read->cursor->close_requested || state.ingress_closed ||
        state.retired || state.uncertain || !read->backing->current() ||
        !read->source_use->current()) return false;
    read->ordinal_frame = *frame;
    read->ordinal.entered = true;
    return true;
  }
  return false;
} catch (...) { return false; }

void NativeMediaService::ObserveDashTitleReadInstruction(void* raw, uint32_t cut) noexcept try {
  using Ordinal = NativeMediaTitleReadOrdinal;
  if (!raw) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& state = *owner->state_;
  const auto frame = ActualFrame(*state.kernel, context, Ordinal::kEntry);
  if (!frame || frame->process != X_PROCTYPE_TITLE) return;
  std::shared_ptr<DashTitleRead> read;
  {
    auto global = global_critical_region::AcquireDirect();
    std::lock_guard lock(state.mutex);
    for (const auto& entry : state.dash_title_reads) {
      const auto& ordinal = entry->ordinal_frame;
      if (entry->ordinal.entered && !entry->ordinal.ordinal_returned &&
          ordinal.thread == frame->thread && ordinal.pcr == frame->pcr &&
          ordinal.sp >= Ordinal::kDepth && frame->sp == ordinal.sp - Ordinal::kDepth) {
        read = entry;
        break;
      }
    }
    if (!read || state.retired || state.uncertain) return;
    auto& ordinal = read->ordinal;
    if (cut == Ordinal::kReference) {
      const auto output = Pointer(context.r[5]);
      if (!ordinal.reference_entered && output &&
          Pointer(context.r[3]) == std::optional(read->origin.arguments[0]) &&
          Pointer(context.r[4]) == std::optional(kNativeMediaEnumType) &&
          Ordinal::MatchesReferenceOutput(read->ordinal_frame.sp, frame->sp, *output)) {
        ordinal.reference_entered = true;
      } else state.uncertain = true;
      return;
    }
    if (cut == Ordinal::kReferenceReturn) {
      const auto status = Pointer(context.r[3]);
      if (!ordinal.reference_entered || ordinal.reference_returned ||
          frame->lr != Ordinal::kReferenceReturn || !status) {
        state.uncertain = true;
        return;
      }
      if (int32_t(*status) >= 0 && Word(*state.kernel->memory(),
              frame->sp + Ordinal::kReferenceOutput) != std::optional(read->request.body())) {
        state.uncertain = true;
        return;
      }
      ordinal.reference_returned = true;
      ordinal.reference_acquired = int32_t(*status) >= 0;
      return;
    }
    if (cut == Ordinal::kRelease) {
      if (ordinal.reference_acquired && !ordinal.release_entered &&
          Pointer(context.r[3]) == std::optional(read->request.body())) {
        ordinal.release_entered = true;
      } else state.uncertain = true;
      return;
    }
    if (cut == Ordinal::kReleaseReturn) {
      if (ordinal.release_entered && !ordinal.reference_released && frame->lr == Ordinal::kReleaseReturn) {
        ordinal.reference_released = true;
      } else state.uncertain = true;
      return;
    }
    if (cut != Ordinal::kStart || !ordinal.reference_acquired || ordinal.release_entered ||
        read->capture || !read->backing->current()) return;
  }
  const auto& entry = read->ordinal_frame;
  const NativeXmsgProvenance::FrameFact original{
      entry.thread, entry.pcr, entry.sp, entry.lr, entry.function};
  const auto capture = NativeXmsgProvenance::BeginDashTitleReadStart(
      raw, read->origin, original, read->request);
  std::lock_guard lock(state.mutex);
  if (!capture || read->capture || read->ordinal.release_entered || read->ordinal.ordinal_returned) {
    state.uncertain = true;
    return;
  }
  read->capture = *capture;
} catch (...) {}

bool NativeMediaService::ReturnDashTitleReadOrdinal(void* raw) noexcept try {
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return false;
  auto& state = *owner->state_;
  const auto frame = ActualFrame(*state.kernel, context, NativeMediaTitleReadOrdinal::kEntry);
  const auto result = Pointer(context.r[3]);
  if (!frame || !result) return false;
  NativeXmsgProvenance::Capture capture;
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find_if(state.dash_title_reads.begin(), state.dash_title_reads.end(),
        [&](const auto& read) {
          return read->ordinal.entered && !read->ordinal.ordinal_returned && read->ordinal_frame == *frame;
        });
    if (found == state.dash_title_reads.end()) return false;
    const auto& read = *found;
    auto& ordinal = read->ordinal;
    if (ordinal.ordinal_returned || !ordinal.reference_returned ||
        ordinal.reference_acquired != ordinal.reference_released) {
      state.uncertain = true;
      return true;
    }
    ordinal.ordinal_returned = true;
    capture = read->capture;
  }
  NativeXmsgProvenance::FinishDashTitleReadOrdinal(capture, *result);
  return true;
} catch (...) { return false; }

std::shared_ptr<NativeMediaService::DashTitleRead>
NativeMediaService::ReserveDashTitleRead(void* raw,
    const NativeXmsgProvenance::DashTitleReadBranch& origin) noexcept try {
  if (!raw || global_critical_region::is_held_by_current_thread()) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& state = *owner->state_;
  auto& kernel = *state.kernel;
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const auto frame = ActualFrame(kernel, context, origin.frame.function);
  if (!frame || frame->process != X_PROCTYPE_TITLE || frame->thread != origin.frame.thread ||
      frame->pcr != origin.frame.pcr || frame->sp != origin.frame.sp ||
      frame->lr != origin.frame.lr || origin.browser > UINT32_MAX - 4 ||
      !state.FaCurrent() || !state.TypeCurrent() || !state.RootCurrent(0x816F1070)) return {};
  const auto title = kernel.GetExecutableModule();
  if (!title || title->hmodule_ptr() != origin.title.hmodule ||
      title->load_generation() != origin.title.generation) return {};
  const auto title_code = kernel.AcquireUserModuleExecutionLease(title);
  auto* emulator = kernel.emulator();
  if (!title_code || !emulator || !emulator->OwnsTitleExecution(&kernel)) return {};
  const auto foreground = emulator->title_execution_state().snapshot();
  if (foreground.phase != TitleExecutionState::Phase::kRunning ||
      foreground.hmodule != origin.title.hmodule ||
      foreground.generation != origin.foreground_generation) return {};

  // Use the common allocator/object-table lock order. This reserves only
  // host metadata and existing leases, without guest calls or writes.
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel.memory();
  using Setup = NativeMediaDashMusicSetup;
  const bool music_playback = origin.music_phase == Music::Phase::kPlaybackSongs;
  const auto handle_address = origin.record + (music_playback ? Music::kPlaybackHandle :
      origin.music_phase ? Music::kHandle :
      origin.video_owner ? Video::kQueryHandle : NativeMediaDashReadRecord::kHandle);
  const auto owner_bytes = music_playback ? Music::kPlaybackOwnerBytes :
      origin.music_phase ? Music::kOwnerBytes :
      origin.video_owner ? Video::kOwnerBytes : NativeMediaDashReadRecord::kBytes;
  if (music_playback) {
    if (origin.browser != origin.record ||
        !Music::MatchesPlaybackOwner(origin.record, origin.arguments[5]) ||
        !util::GuestIoRangeValid(memory, origin.record, owner_bytes, false) ||
        Word(memory, Setup::kRowsCell) != origin.arguments[2] ||
        Word(memory, Setup::kRowsCapacityCell) != origin.arguments[3]) return {};
  } else if (origin.music_phase) {
    if (origin.browser != origin.record ||
        !Music::MatchesOwner(origin.record, origin.arguments[5]) ||
        !util::GuestIoRangeValid(memory, origin.record, owner_bytes, false)) return {};
    const auto buffer = Word(memory, origin.record + Music::kBuffer);
    const auto capacity = Word(memory, origin.record + Music::kCapacity);
    const auto first_rows = Word(memory, origin.record + Music::kFirstRows);
    const auto phase = *origin.music_phase;
    const bool songs = phase == Music::Phase::kSongs;
    uint32_t first_count = 0, folder_count = 0;
    if (phase != Music::Phase::kFirstFolders) {
      const auto count = Word(memory, origin.record + Music::kFirstCount);
      const auto folders = Word(memory, origin.record + Music::kFolderCount);
      const auto stored_phase = Word(memory, origin.record + Music::kPhase);
      const auto rows_slot = songs ? Music::kSongRows : Music::kFolderRows;
      if (!count || !folders || Music::ContinuationPhase(stored_phase.value_or(0)) != phase ||
          Word(memory, origin.record + rows_slot) != origin.arguments[2]) return {};
      first_count = *count;
      if (songs) folder_count = *folders;
    }
    if (!buffer || !capacity || first_rows != buffer ||
        !Music::MatchesWindow(phase, *buffer, *capacity, first_count, folder_count,
                              origin.arguments[2], origin.arguments[3])) return {};
  } else if (origin.video_owner) {
    if (!Video::MatchesOwner(origin.record, handle_address, origin.arguments[5]) ||
        origin.browser != origin.record ||
        !util::GuestIoRangeValid(memory, origin.record, Video::kOwnerBytes, false) ||
        Video::RowBytesForPhase(origin.video_phase) != origin.row_bytes) return {};
    const auto buffer = Word(memory, origin.record + Video::kBuffer);
    const auto bytes = Word(memory, origin.record + Video::kBufferBytes);
    const auto folder_rows = Word(memory, origin.record + Video::kFolderRows);
    if (!buffer || !bytes || !folder_rows ||
        !Video::MatchesReadWindow(origin.video_phase, *buffer, *bytes, *folder_rows,
                                  origin.arguments[2], origin.video_row_count,
                                  origin.arguments[3])) return {};
  } else {
    const auto base = Word(memory, origin.browser + 4);
    const auto row_count = Word(memory, origin.row_count_slot);
    if (!base || !NativeMediaDashReadRecord::Matches(*base, origin.record_index,
            origin.record_offset, origin.record, origin.arguments[5]) ||
        !row_count || !*row_count ||
        uint64_t(*row_count) * origin.row_bytes != origin.arguments[3] ||
        Word(memory, origin.rows_slot) != std::optional(origin.arguments[2])) return {};
  }
  const auto handle = Word(memory, handle_address);
  if (!handle || *handle != origin.arguments[0] ||
      util::GuestIoRangesOverlap(memory, origin.arguments[2], origin.arguments[3],
                                 origin.record, owner_bytes)) return {};

  std::lock_guard lock(state.mutex);
  const auto cursor = state.ByHandle(*handle);
  if (state.ingress_closed || state.retired || state.uncertain || !cursor ||
      !cursor->selected || !cursor->initialized || !cursor->delivered ||
      !cursor->factory_succeeded || cursor->original_output != handle_address ||
      cursor->active || cursor->close_requested || cursor->retire_ordinary ||
      cursor->cleanup_running || cursor->body_free_entered || cursor->uncertain ||
      !cursor->insertion || !cursor->insertion->actual_reference_held_ ||
      cursor->insertion->actual_handle_ != *handle ||
      !cursor->source_use || !cursor->source_use->current() ||
      cursor->family.row_bytes != origin.row_bytes || !cursor->dash_read_initializer) return {};
  if (music_playback &&
      (state.active_music_setup || state.dash_music.module_generation != origin.title.generation ||
       state.dash_music.rows.address != origin.arguments[2] ||
       state.dash_music.rows.bytes != origin.arguments[3] ||
       !state.dash_music.rows.backing || !state.dash_music.rows.backing->current())) return {};

  const auto& init = *cursor->dash_read_initializer;
  if (init.foreground_generation != origin.foreground_generation ||
      init.module_generation != origin.title.generation ||
      init.frame.thread != frame->thread || init.frame.pcr != frame->pcr ||
      init.message != cursor->family.init) return {};
  if (origin.music_phase) {
    if (!Music::MatchesInitializer(*origin.music_phase, init.message,
          init.frame.function, init.frame.sp, init.parent_lr, frame->sp)) return {};
    if (Music::IsSongPhase(*origin.music_phase) &&
        cursor->factory_arguments[5] != origin.arguments[3] / Music::kSongRowBytes) return {};
  } else if (origin.video_owner) {
    const auto expected = origin.video_phase == Video::kFilePhase ? Video::kInit
                                                                   : kNativeMediaQueryInit;
    if (init.message != expected || !Video::MatchesInitializer(init.message,
          init.frame.function, init.frame.sp, init.parent_lr, frame->sp)) return {};
  } else if (!NativeMediaDashReadRecord::MatchesInitializer(init.message, init.frame.function,
              init.frame.sp, init.parent_lr, frame->sp)) return {};
  const auto attachment = cursor->selected_attachment;
  if (!attachment || attachment->transitioning || !attachment->processing.source ||
      !attachment->processing.source->SourceCurrentCached()) return {};
  const auto active_attachment = state.attachments.find(attachment->object);
  if (active_attachment == state.attachments.end() ||
      active_attachment->second != attachment) return {};

  std::array<uint32_t, 6> header{};
  if (!ReadWords(memory, cursor->body, header)) return {};
  const auto request = NativeMediaTitleReadRequest::FromCountedBody(cursor->family,
      cursor->body, header, cursor->factory_arguments, origin.arguments);
  if (!request) return {};
  const auto backing = BorrowTitleReadBacking(memory, *request);
  std::array<uint32_t, 7> overlap{};
  if (!backing || !backing->current() || !ReadWords(memory, request->overlap(), overlap) ||
      !NativeMediaDashReadRecord::IdleEventless(overlap)) return {};
  constexpr uint32_t overlap_bytes = NativeMediaDashReadRecord::kOverlapBytes;
  DashTitleRead* consumed_folder = nullptr;
  const auto aliases = [&](const auto& earlier) {
    if (!earlier->OwnsClientDestination()) return false;
    const auto& other = earlier->request;
    const auto& old = earlier->origin;
    const bool predecessor = origin.music_phase
        ? old.music_phase == (*origin.music_phase == Music::Phase::kSongs
                                  ? Music::Phase::kMoreFolders : Music::Phase::kFirstFolders)
        : old.video_owner && old.video_phase == Video::kFolderPhase;
    if (!earlier->cancel_frame && origin.consumes_folder_result && predecessor &&
        origin.browser == old.browser && origin.title == old.title &&
        origin.foreground_generation == old.foreground_generation &&
        origin.frame.thread == old.frame.thread && origin.frame.pcr == old.frame.pcr &&
        request->overlap() == other.overlap() &&
        NativeXmsgProvenance::DashReadDestinationOf(earlier->capture) ==
            NativeXmsgProvenance::DashReadDestination::kCompleting) {
      if (consumed_folder) return true;
      consumed_folder = earlier.get();
      return false;
    }
    return util::GuestIoRangesOverlap(memory, request->rows(), request->capacity(),
                                     other.rows(), other.capacity()) ||
           util::GuestIoRangesOverlap(memory, request->rows(), request->capacity(),
                                     other.overlap(), overlap_bytes) ||
           util::GuestIoRangesOverlap(memory, request->overlap(), overlap_bytes,
                                     other.rows(), other.capacity()) ||
           util::GuestIoRangesOverlap(memory, request->overlap(), overlap_bytes,
                                     other.overlap(), overlap_bytes);
  };
  if (state.dash_title_reads.size() >= 64 ||
      std::any_of(state.dash_title_reads.begin(), state.dash_title_reads.end(), aliases)) return {};
  auto reservation = std::make_shared<DashTitleRead>(DashTitleRead{
      origin, *request, cursor, cursor->insertion, attachment, cursor->source_use, backing, title_code});
  state.dash_title_reads.push_back(reservation);
  if (consumed_folder) consumed_folder->client_destination_reused = true;
  ++cursor->active;  // Keep the same existing actual extra CountedBody reference.
  return reservation;
} catch (...) { return {}; }

std::shared_ptr<NativeMediaService::DashTitleRead>
NativeMediaService::ReserveDashTitleReadCancel(void* raw,
    const NativeXmsgProvenance::DashTitleCancelBranch& cancel) noexcept try {
  if (!raw || global_critical_region::is_held_by_current_thread()) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& state = *owner->state_;
  auto& kernel = *state.kernel;
  const auto frame = ActualFrame(kernel, context, cancel.frame.function);
  if (!frame || frame->process != X_PROCTYPE_TITLE || frame->thread != cancel.frame.thread ||
      frame->pcr != cancel.frame.pcr || frame->sp != cancel.frame.sp ||
      frame->lr != cancel.frame.lr || cancel.browser > UINT32_MAX - 4 ||
      !state.RootCurrent(0x816A26F8)) return {};
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *kernel.memory();
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const auto handle_address = cancel.record + (cancel.music_playback ? Music::kPlaybackHandle :
      cancel.music_owner ? Music::kHandle :
      cancel.video_owner ? Video::kQueryHandle : NativeMediaDashReadRecord::kHandle);
  if (cancel.music_playback) {
    if (cancel.browser != cancel.record ||
        !Music::MatchesPlaybackOwner(cancel.record, cancel.overlap) ||
        !util::GuestIoRangeValid(memory, cancel.record, Music::kPlaybackOwnerBytes, false)) return {};
  } else if (cancel.music_owner) {
    if (cancel.browser != cancel.record ||
        !Music::MatchesOwner(cancel.record, cancel.overlap) ||
        !util::GuestIoRangeValid(memory, cancel.record, Music::kOwnerBytes, false)) return {};
  } else if (cancel.video_owner) {
    if (cancel.browser != cancel.record ||
        !Video::MatchesOwner(cancel.record, handle_address, cancel.overlap) ||
        !(Word(memory, cancel.record).value_or(0) & 1)) return {};
  } else {
    const auto base = Word(memory, cancel.browser + 4);
    if (!base || uint64_t(*base) + cancel.record_offset != cancel.record ||
        uint64_t(cancel.record) + NativeMediaDashReadRecord::kBytes > (uint64_t{1} << 32) ||
        cancel.record + NativeMediaDashReadRecord::kOverlap != cancel.overlap) return {};
  }
  const auto handle = Word(memory, handle_address);
  if (!handle) return {};
  std::lock_guard lock(state.mutex);
  // Revoked source/ingress blocks a new read. It cannot strand the native
  // cancel of an already-entered read during device or title withdrawal.
  if (state.retired) return {};
  for (const auto& active : state.dash_title_reads) {
    const auto& origin = active->origin;
    if (!active->OwnsClientDestination() || active->request.overlap() != cancel.overlap ||
        origin.title != cancel.title ||
        origin.foreground_generation != cancel.foreground_generation ||
        origin.frame.thread != frame->thread || origin.frame.pcr != frame->pcr ||
        origin.browser != cancel.browser || origin.record != cancel.record ||
        origin.video_owner != cancel.video_owner || origin.music_phase.has_value() != cancel.music_owner ||
        (origin.music_phase == Music::Phase::kPlaybackSongs) != cancel.music_playback ||
        origin.record_offset != cancel.record_offset || origin.arguments[0] != *handle) continue;
    if (state.ingress_closed && active->post_birth_failure_retained_only) return {};
    if (!active->ordinal.ordinal_returned || !active->capture || !active->cursor->active ||
        !active->backing || !active->backing->current() ||
        active->cancel_frame || active->cancel_returned) return {};
    active->cancel_frame = cancel.frame;
    return active;
  }
  return {};
} catch (...) { return {}; }

NativeMediaService::DashTitleCancelResult NativeMediaService::DispatchDashTitleReadCancel(void* raw,
    const NativeXmsgProvenance::DashTitleCancelBranch& origin) noexcept {
  if (!raw) return DashTitleCancelResult::kFallback;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  std::shared_ptr<NativeMediaService> owner;
  std::shared_ptr<DashTitleRead> read;
  try {
    owner = Lookup(context.kernel_state);
    if (!owner) return DashTitleCancelResult::kFallback;
    read = ReserveDashTitleReadCancel(raw, origin);
    if (!read) return DashTitleCancelResult::kFallback;
    auto& state = *owner->state_;
    const auto clear_pristine = [&] {
      {
        std::lock_guard lock(state.mutex);
        if (read->cancel_frame != std::optional(origin.frame)) return;
        read->cancel_frame.reset();
      }
      ReleaseDashTitleReadClientBacking(state.kernel, read->capture);
    };
    if (!NativeXmsgProvenance::BindDashTitleReadCancel(raw, read->capture, origin)) {
      // No original invocation was attempted, so withdraw only our proposed
      // cancellation. The caller separately checks the original read's ownership.
      clear_pristine();
      return DashTitleCancelResult::kFallback;
    }

    const std::array<uint32_t, 2> args{origin.overlap, 1};
    const auto result = state.Call(*XThread::GetCurrentThread(), NativeMediaTitleReadCancel::kEntry, args);
    using Error = cpu::GuestCallError;
    const bool refused_before_executor = !result.executed &&
        (result.error == Error::kInvalidInvocation || result.error == Error::kInvalidArguments ||
         result.error == Error::kInvalidStack || result.error == Error::kStackNotWritable);
    if (refused_before_executor &&
        NativeXmsgProvenance::WithdrawUnenteredDashTitleCancel(read->capture, origin)) {
      clear_pristine();
      return DashTitleCancelResult::kFallback;
    }
    if (!result.executed || !NativeXmsgProvenance::DashTitleCancelSettled(read->capture, origin)) {
      // A backend/executor failure or unknown native receipt supplies no
      // permission to clear the body, reused slot, packet or active Task.
      state.uncertain = true;
      return DashTitleCancelResult::kUncertain;
    }
    {
      std::lock_guard lock(state.mutex);
      read->cancel_frame.reset();
      read->cancel_returned = true;
    }
    ReleaseDashTitleReadClientBacking(state.kernel, read->capture);
    owner->RetireDashTitleRead(read);
    context.r[3] = uint32_t(result.value);
    return DashTitleCancelResult::kNativeReturned;
  } catch (...) {
    if (!read) return DashTitleCancelResult::kFallback;
    if (owner) owner->state_->uncertain = true;
    return DashTitleCancelResult::kUncertain;
  }
}

[[noreturn]] void NativeMediaService::FailOwnedDashTitleCancel() noexcept {
  FailUnsettledMedia("Native media cancellation could not settle the owned Dashboard read");
}

void NativeMediaService::CheckFallbackCancel(KernelState* kernel,
                                              uint32_t overlap) noexcept try {
  if (!kernel || !overlap) return;
  const auto owner = Lookup(kernel);
  if (!owner) return;
  auto& state = *owner->state_;
  const auto matches = [overlap](const auto& read) {
    return read->request.overlap() == overlap && read->OwnsClientDestination();
  };
  std::shared_ptr<DashTitleRead> read;
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find_if(state.dash_title_reads.begin(),
                                    state.dash_title_reads.end(), matches);
    if (found == state.dash_title_reads.end()) return;
    read = *found;
  }
  owner->RetireDashTitleRead(read);
  bool unretired;
  {
    std::lock_guard lock(state.mutex);
    unretired = std::any_of(state.dash_title_reads.begin(), state.dash_title_reads.end(), matches);
  }
  // The native wrapper may free the data buffers after this export. Its
  // event-only fallback cannot wait for an eventless native FA worker.
  if (unretired) FailOwnedDashTitleCancel();
} catch (...) { FailOwnedDashTitleCancel(); }

bool NativeMediaService::RetireDashTitleRead(const std::shared_ptr<DashTitleRead>& read) noexcept try {
  if (!read || global_critical_region::is_held_by_current_thread()) return false;
  auto& state = *state_;
  NativeXmsgProvenance::Capture capture;
  {
    std::lock_guard lock(state.mutex);
    if (std::find(state.dash_title_reads.begin(), state.dash_title_reads.end(), read) ==
        state.dash_title_reads.end()) return false;
    capture = read->capture;
  }
  const bool terminal =
      NativeXmsgProvenance::OriginalTitleMediaRetired(capture, read->request.overlap());
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find(state.dash_title_reads.begin(), state.dash_title_reads.end(), read);
    if (found == state.dash_title_reads.end() || !read->cursor->active ||
        bool(read->capture) != bool(capture) ||
        (capture && !NativeXmsgProvenance::SameCapture(read->capture, capture)) ||
        !read->ordinal.CanRetire(bool(capture), terminal, bool(read->cancel_frame))) return false;
    --read->cursor->active;
    state.dash_title_reads.erase(found);
  }
  NativeXmsgProvenance::Release(capture);
  // The caller still owns read. Final use, code, backing and object-holder
  // drops cannot execute under either metadata or allocator locks.
  return true;
} catch (...) { return false; }

bool NativeMediaService::DispatchDashMusicControl(void* raw,
    const NativeMediaDashMusicControl::Site& site, uint32_t sp,
    const std::array<uint32_t, 5>& arguments, const object_ref<UserModule>& title) noexcept try {
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  auto* kernel = context.kernel_state;
  auto* thread = XThread::GetCurrentThread();
  const auto owner = Lookup(kernel);
  if (!owner || !thread || thread->kernel_state() != kernel ||
      !NativeMediaDashMusicControl::MatchesStart(site, sp, arguments)) return false;
  auto& state = *owner->state_;
  if (!state.DashMusicControlCodeCurrent(site)) return false;
  const auto title_code = kernel->AcquireUserModuleExecutionLease(title);
  if (!title_code) return false;

  using Transport = NativeMediaDashMusicTransport;
  using Control = NativeMediaDashMusicControl;
  auto& memory = *kernel->memory();
  std::array<uint32_t, 7> words{};
  auto packet = std::span(words).first(site.packet_bytes / 4);
  if (!ReadWords(memory, arguments[3], packet) ||
      !NativeMediaDashMusicControl::MatchesPacket(site, packet)) return false;
  const bool appending = site.message == Transport::kAppend;
  const bool playlist_input = appending || site.message == 0x70031;
  std::shared_ptr<const NativeServiceBackingLease> input_backing;
  if (appending) {
    if (!Transport::MatchesAppendPacket(words) || !state.RootCurrent(0x81704900)) return false;
    const NativeServiceBackingRange rows{
        words[2], words[4] * NativeMediaDashMusicQuery::kSongRowBytes, false};
    if (util::GuestIoRangesOverlap(memory, words[1], NativeMediaDashMusicSetup::kPlaylistBytes,
                                   rows.address, rows.length)) return false;
    input_backing = memory.BorrowNativeServiceBacking(std::span(&rows, 1));
    if (!input_backing || !input_backing->current()) return false;
  }
  std::array<NativeServiceBackingRange, 2> outputs{};
  size_t output_count = 0;
  if (site.message == Control::kCurrentSong) {
    for (size_t i = 0; i < Control::kCurrentSongOutputBytes.size(); ++i) {
      if (words[i + 1]) {
        outputs[output_count++] = {words[i + 1], Control::kCurrentSongOutputBytes[i], true};
      }
    }
    if (output_count == 2 && util::GuestIoRangesOverlap(
        memory, outputs[0].address, outputs[0].length, outputs[1].address, outputs[1].length))
      return false;
  } else if (site.output_bytes) {
    outputs[output_count++] = {packet.back(), site.output_bytes, true};
  }
  for (const auto& output : std::span(outputs).first(output_count)) {
    if (util::GuestIoRangesOverlap(memory, arguments[3], site.packet_bytes,
                                   output.address, output.length) ||
        (playlist_input && util::GuestIoRangesOverlap(memory,
            words[1], NativeMediaDashMusicSetup::kPlaylistBytes, output.address, output.length)))
      return false;
  }
  std::shared_ptr<const NativeServiceBackingLease> output_backing;
  if (output_count) {
    output_backing = memory.BorrowNativeServiceBacking(std::span(outputs).first(output_count));
    if (!output_backing || !output_backing->current()) return false;
  }

  // Copy the checked pointers into the original Start packet. The guest
  // could otherwise change an output pointer between validation and copy.
  const auto payload = memory.SystemHeapAlloc(site.packet_bytes);
  if (!payload) return false;
  State::ScopedDashMusicAccess control{state, {}, payload};
  for (size_t i = 0; i < packet.size(); ++i) {
    xe::store_and_swap<uint32_t>(memory.TranslateVirtual(payload + uint32_t(i) * 4), packet[i]);
  }
  {
    std::lock_guard lock(state.mutex);
    if (state.active_music_setup) {
      context.r[3] = kNotReady;
      return true;
    }
    if (state.ingress_closed || state.retired || state.uncertain ||
        state.active_music_controls == UINT32_MAX) return false;
    if (playlist_input && (state.dash_music.module_generation != title->load_generation() ||
        state.dash_music.playlist.address != words[1] || !state.dash_music.playlist.backing ||
        !state.dash_music.playlist.backing->current())) return false;
    ++state.active_music_controls;
    control.counted = true;
  }
  auto native = arguments;
  native[3] = payload;
  if (playlist_input && Word(memory, words[1]) != words[1]) return false;
  cpu::GuestCallResult result;
  try {
    result = state.Call(*thread, 0x816A2F80, native);
  } catch (...) {
    FailUnsettledMedia("Native music control lost its caller during execution");
  }
  if (!result.executed && result.error == cpu::GuestCallError::kExecutionFailed) {
    // A failed executor supplies no original wait return. Its internal
    // stack overlap cannot be released while a worker might still own it.
    FailUnsettledMedia("Native music control lost its original wait return");
  }
  context.r[3] = result.executed ? uint32_t(result.value) : kNotReady;
  return true;
} catch (...) { return false; }

void NativeMediaService::DispatchDashMusicStatus(void* raw,
    const NativeMediaDashMusicStatus::Site& site, uint32_t payload,
    const object_ref<UserModule>& title) noexcept {
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  context.r[3] = kNotReady;
  try {
    auto* kernel = context.kernel_state;
    auto* thread = XThread::GetCurrentThread();
    const auto owner = Lookup(kernel);
    if (!owner || !thread || thread->kernel_state() != kernel) return;
    auto& state = *owner->state_;
    if (!state.DashMusicRouteCurrent(site.message, 61, 0, site.provider) ||
        !state.DashMusicManager()) return;
    const auto title_code = kernel->AcquireUserModuleExecutionLease(title);
    if (!title_code) return;

    auto& memory = *kernel->memory();
    std::array<uint32_t, 5> words{};
    const auto packet = std::span(words).first(site.packet_words);
    if (!ReadWords(memory, payload, packet) ||
        !NativeMediaDashMusicStatus::MatchesPacket(site, packet)) return;
    std::array<NativeServiceBackingRange, 4> ranges;
    size_t range_count = 0;
    for (auto output : NativeMediaDashMusicStatus::Outputs(site, packet)) {
      if (!output) continue;
      if (util::GuestIoRangesOverlap(memory, payload, uint32_t(packet.size_bytes()), output, 4))
        return;
      ranges[range_count++] = {output, 4, true};
    }
    const auto outputs = memory.BorrowNativeServiceBacking(std::span(ranges).first(range_count));
    if (!outputs || !outputs->current()) return;

    State::ScopedDashMusicAccess access{state};
    access.packet = memory.SystemHeapAlloc(uint32_t(packet.size_bytes()));
    if (!access.packet) return;
    for (size_t i = 0; i < packet.size(); ++i) {
      xe::store_and_swap<uint32_t>(
          memory.TranslateVirtual(access.packet + uint32_t(i) * 4), packet[i]);
    }
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired || state.uncertain ||
          state.active_music_setup || state.active_music_controls == UINT32_MAX) return;
      ++state.active_music_controls;
      access.counted = true;
    }
    const std::array<uint32_t, 4> args{kNativeMediaApp, site.message, access.packet, 0};
    const auto result = state.Call(*thread, 0x816A2F88, args);
    if (result.executed) context.r[3] = uint32_t(result.value);
  } catch (...) {
    context.r[3] = kAbort;
  }
}

void NativeMediaService::DispatchDashMusicProcessCall(void* raw,
    const NativeXmsgProvenance::FrameFact& frame, const NativeMediaDashMusicTransport::Site& site,
    const std::array<uint32_t, 4>& original, const object_ref<UserModule>& title) noexcept {
  using Transport = NativeMediaDashMusicTransport;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  context.r[3] = kNotReady;
  bool entered = false;
  try {
    auto* kernel = context.kernel_state;
    auto* thread = XThread::GetCurrentThread();
    const auto owner = Lookup(kernel);
    if (!owner || !thread || thread->kernel_state() != kernel) return;
    auto& state = *owner->state_;
    if (!state.DashMusicRouteCurrent(site.message, 92, site.state_slot, site.provider) ||
        !state.DashMusicManager())
      return;
    auto& memory = *kernel->memory();
    Transport::Packet words{};
    const auto packet = std::span(words).first(site.packet_bytes / sizeof(uint32_t));
    if (!ReadWords(memory, original[2], packet) || !Transport::MatchesPacket(site, packet))
      return;
    auto call = std::make_shared<State::DashMusicProcessCall>();
    call->title_code = kernel->AcquireUserModuleExecutionLease(title);
    if (!call->title_code) return;

    // ProcessCall copies this stack-shaped payload into its own envelope.
    // The temporary immutable input ends at the export return. Only the
    // referenced playlist backing needs the longer callback lifetime.
    State::ScopedDashMusicAccess input{state};
    input.packet = memory.SystemHeapAlloc(site.packet_bytes);
    if (!input.packet) return;
    for (size_t i = 0; i < packet.size(); ++i) {
      xe::store_and_swap<uint32_t>(
          memory.TranslateVirtual(input.packet + uint32_t(i) * 4), words[i]);
    }
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired || state.uncertain ||
          state.active_music_setup || state.active_music_controls == UINT32_MAX) return;
      if (site.message == Transport::kStart) {
        if (state.dash_music.module_generation != title->load_generation() ||
            state.dash_music.playlist.address != words[1] || !state.dash_music.playlist.backing ||
            !state.dash_music.playlist.backing->current()) return;
        call->playlist = state.dash_music.playlist;
      }
      ++state.active_music_controls;
      input.counted = true;
    }
    if (call->playlist.address && Word(memory, call->playlist.address) != call->playlist.address) return;
    const auto capture = NativeXmsgProvenance::BeginDashMusicProcessCall(raw, frame,
        {title->hmodule_ptr(), title->load_generation()}, site, input.packet, words);
    if (!capture) return;
    call->capture = *capture;
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired) return;
      state.dash_music_process_calls.push_back(call);
    }
    auto args = original;
    args[2] = input.packet;
    entered = true;
    const auto result = state.Call(*thread, Transport::kProcessCall, args);
    if (!result.executed) {
      if (result.error == cpu::GuestCallError::kExecutionFailed)
        FailUnsettledMedia("Native player command lost its original ProcessCall");
      RetireDashMusicProcessCall(kernel, *capture);
      return;
    }
    context.r[3] = uint32_t(result.value);
  } catch (...) {
    if (entered) FailUnsettledMedia("Native player command lost its caller during submission");
    context.r[3] = kAbort;
  }
}

void NativeMediaService::RetireDashMusicProcessCall(
    KernelState* kernel, const NativeXmsgProvenance::Capture& capture) noexcept try {
  const auto owner = Lookup(kernel);
  if (!owner) return;
  auto& state = *owner->state_;
  std::shared_ptr<State::DashMusicProcessCall> released;
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find_if(state.dash_music_process_calls.begin(),
        state.dash_music_process_calls.end(), [&](const auto& call) {
          return NativeXmsgProvenance::SameCapture(call->capture, capture);
        });
    if (found == state.dash_music_process_calls.end()) return;
    released = std::move(*found);
    state.dash_music_process_calls.erase(found);
  }
  NativeXmsgProvenance::Release(capture);
} catch (...) {}

void NativeMediaService::DispatchDashMusicSetup(void* raw,
    const NativeMediaDashMusicSetup::Site& site, uint32_t sp,
    const std::array<uint32_t, 6>& arguments, const object_ref<UserModule>& title) noexcept {
  using Setup = NativeMediaDashMusicSetup;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  context.r[3] = kNotReady;
  bool provider_entered = false;
  try {
    auto* kernel = context.kernel_state;
    auto* thread = XThread::GetCurrentThread();
    const auto owner = Lookup(kernel);
    if (!owner || !thread || thread->kernel_state() != kernel ||
        !Setup::MatchesStart(site, sp, arguments)) return;
    auto& state = *owner->state_;
    if (!state.DashMusicRouteCurrent(site.message, site.fa_slot, site.state_slot, site.provider) ||
        (site.message == Setup::kWorkspace && !state.RootCurrent(0x81863688))) return;
    const auto title_code = kernel->AcquireUserModuleExecutionLease(title);
    const auto manager = state.DashMusicManager();
    if (!title_code || !manager) return;

    auto& memory = *kernel->memory();
    std::array<uint32_t, Setup::kMaxPacketWords> words{};
    std::array<uint32_t, 2> options{};
    const auto packet = std::span(words).first(site.packet_words);
    if (!ReadWords(memory, arguments[3], packet) ||
        !ReadWords(memory, arguments[5], options) ||
        !Setup::MatchesPacket(site, packet) || !Setup::MatchesOptions(options)) return;
    const bool create = site.message == Setup::kCreate;
    const bool registration = site.message == Setup::kRegister;
    const bool deletion = site.message == Setup::kDelete;
    const bool reset = site.message == Setup::kReset;
    const bool workspace = site.message == Setup::kWorkspace && !words[1];
    const bool release_workspace = site.message == Setup::kWorkspace && words[1] == 3;
    struct ActiveSetup {
      State& state;
      Memory& memory;
      uint32_t scratch;
      bool reserved = false;
      ~ActiveSetup() {
        memory.SystemHeapFree(scratch);
        if (reserved) {
          std::lock_guard lock(state.mutex);
          state.active_music_setup = false;
        }
      }
    };
    constexpr uint32_t kOptionsOffset = Setup::kMaxPacketWords * 4;
    const auto scratch = memory.SystemHeapAlloc(kOptionsOffset + 8);
    if (!scratch) return;
    ActiveSetup active{state, memory, scratch};
    State::DashMusicSession before;
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired || state.uncertain ||
          state.active_music_setup || state.active_music_controls) return;
      const auto& session = state.dash_music;
      if ((session.module_generation && session.module_generation != title->load_generation()) ||
          (create && session.playlist.address) ||
          (registration && (session.playlist.address != words[5] || session.rows.address)) ||
          ((deletion || reset) && session.playlist.address != words[1]) ||
          (workspace && (!session.rows.address || session.source.address)) ||
          (release_workspace && !session.module_generation)) return;
      if ((reset || deletion) && std::any_of(state.dash_title_reads.begin(),
            state.dash_title_reads.end(), [](const auto& read) {
              return read->origin.music_phase == NativeMediaDashMusicQuery::Phase::kPlaybackSongs &&
                     read->OwnsClientDestination();
            })) return;
      if ((deletion || release_workspace) &&
          std::any_of(state.dash_music_process_calls.begin(), state.dash_music_process_calls.end(),
                      [](const auto& call) { return call->playlist.address != 0; })) return;
      before = session;
      active.reserved = state.active_music_setup = true;
    }

    State::DashMusicBuffer retained;
    std::shared_ptr<const NativeServiceBackingLease> output_backing;
    if (create || registration || workspace) {
      const uint32_t address = workspace ? words[2] : words[1];
      const uint32_t bytes = workspace ? words[3] : words[2];
      for (const auto* other : {&before.playlist, &before.rows, &before.source}) {
        if (other->address &&
            util::GuestIoRangesOverlap(memory, address, bytes, other->address, other->bytes))
          return;
      }
      const NativeServiceBackingRange range{address, bytes, true};
      retained = {address, bytes, memory.BorrowNativeServiceBacking(std::span(&range, 1))};
      if (!retained.backing || !retained.backing->current()) return;
      if (create) {
        const NativeServiceBackingRange output{Setup::kPlaylistOutput, 4, true};
        if (util::GuestIoRangesOverlap(memory, address, bytes, output.address, output.length))
          return;
        output_backing = memory.BorrowNativeServiceBacking(std::span(&output, 1));
        if (!output_backing || !output_backing->current()) return;
      }
    }
    if ((deletion || reset) && before.rows.address) {
      const auto pending = Word(memory, *manager + Setup::kPendingLoad);
      if (!pending) return;
      if (*pending) {
        // The original registration load can still use both allocations
        // when the emulated Dashboard resets or frees the playlist.
        // Quiesce that reader with the original locked cancellation.
        if (!state.DashMusicRouteCurrent(Setup::kCancelLoad, 92, 198, 0x81702170) ||
            !state.RootCurrent(0x817012B0)) return;
        xe::store_and_swap<uint32_t>(memory.TranslateVirtual(scratch), 0);
        const std::array<uint32_t, 5> cancel{kNativeMediaApp, Setup::kCancelLoad, 0, scratch, 4};
        provider_entered = true;
        const auto result = state.Call(*thread, 0x816A2F80, cancel);
        if (!result.executed && result.error == cpu::GuestCallError::kExecutionFailed)
          FailUnsettledMedia("Native music registration cancellation lost its original wait");
        provider_entered = false;
        if (!result.executed || result.value || thread->last_error() ||
            Word(memory, *manager + Setup::kPendingLoad) != 0u) return;
      }
    }
    for (size_t i = 0; i < packet.size(); ++i)
      xe::store_and_swap<uint32_t>(memory.TranslateVirtual(scratch + uint32_t(i) * 4), packet[i]);
    for (size_t i = 0; i < options.size(); ++i)
      xe::store_and_swap<uint32_t>(memory.TranslateVirtual(scratch + kOptionsOffset + uint32_t(i) * 4), options[i]);
    auto native = arguments;
    native[3] = scratch;
    native[5] = scratch + kOptionsOffset;
    provider_entered = true;
    const auto result = state.Call(*thread, Setup::kDispatch, native);
    if (!result.executed && result.error == cpu::GuestCallError::kExecutionFailed)
      FailUnsettledMedia("Native music setup lost its original synchronous wait");
    if (!result.executed) return;
    const bool succeeded = Succeeded(uint32_t(result.value)) && !thread->last_error();
    const auto published = create ? Word(memory, Setup::kPlaylistOutput) : std::optional<uint32_t>{0};
    std::array<uint32_t, 5> fields{};
    if ((create && !published) ||
        ((registration || deletion) && !ReadWords(memory, *manager + Setup::kRegistration, fields)))
      FailUnsettledMedia("Native music setup lost its playlist ownership receipt");
    if ((create && ((succeeded && *published != retained.address) ||
                    (*published && *published != retained.address))) ||
        (registration && succeeded && (fields[0] != 1 || fields[2] != words[5] ||
                                       fields[3] != words[1] || fields[4] != words[2])) ||
        (deletion && succeeded && fields[2]))
      FailUnsettledMedia("Native music setup published unexpected playlist backing");
    {
      std::lock_guard lock(state.mutex);
      auto& session = state.dash_music;
      if (create && *published) {
        session.module_generation = title->load_generation();
        session.playlist = std::move(retained);
      }
      // Registration sets its retained pointers before it may return an
      // error from the initial source load. Preserve them for rollback.
      if (registration && fields[3] == words[1]) session.rows = std::move(retained);
      if (workspace && succeeded) session.source = std::move(retained);
      if (deletion && succeeded) {
        session.playlist = {};
        session.rows = {};
      }
      if (release_workspace && succeeded) session.source = {};
    }
    context.r[3] = uint32_t(result.value);
  } catch (...) {
    if (provider_entered)
      FailUnsettledMedia("Native music setup lost ownership after entering the provider");
  }
}

void NativeMediaService::DispatchDashMusicPlaylist(void* raw, uint32_t message,
    uint32_t payload, uint32_t handle, const object_ref<UserModule>& title) noexcept {
  using Playlist = NativeMediaDashMusicPlaylist;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  context.r[3] = kNotReady;
  const bool init = message == Playlist::kInit;
  try {
    auto* kernel = context.kernel_state;
    auto* thread = XThread::GetCurrentThread();
    const auto owner = Lookup(kernel);
    if (!owner || !thread || thread->kernel_state() != kernel) return;
    auto& state = *owner->state_;
    const auto title_code = kernel->AcquireUserModuleExecutionLease(title);
    if (!title_code ||
        (init && !state.DashMusicRouteCurrent(message, 92, 120, 0x816FFC20)) ||
        (!init && (!state.DashMusicRouteCurrent(message, 92, 137, 0x817067B0) ||
                   !state.RootData(Playlist::kStateAddress, 4)))) return;

    auto& memory = *kernel->memory();
    std::array<uint32_t, 3> words{};
    const auto packet = std::span(words).first(init ? 3 : 2);
    if (!ReadWords(memory, payload, packet) || words[0]) return;
    std::shared_ptr<const NativeServiceBackingLease> output_backing;
    if (!init) {
      const NativeServiceBackingRange output{words[1], 4, true};
      if (!NativeMediaDashMusicSetup::Fits(output.address, 4) ||
          util::GuestIoRangesOverlap(memory, payload, 8, output.address, 4)) return;
      output_backing = memory.BorrowNativeServiceBacking(std::span(&output, 1));
      if (!output_backing || !output_backing->current()) return;
    }
    State::DashMusicSession session;
    State::ScopedDashMusicAccess access{state};
    access.packet = memory.SystemHeapAlloc(uint32_t(packet.size_bytes()));
    if (!access.packet) return;
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired || state.uncertain ||
          state.active_music_setup || state.active_music_controls == UINT32_MAX) return;
      if (init) {
        const auto cursor = state.ByHandle(handle);
        session = state.dash_music;
        if (!cursor || &cursor->family != &Playlist::Family() || cursor->active ||
            !cursor->delivered || cursor->close_requested || cursor->retire_ordinary ||
            cursor->cleanup_running || cursor->music_playlist ||
            words[2] != cursor->body + kNativeMediaEnumHeaderBytes ||
            session.module_generation != title->load_generation() ||
            session.playlist.address != words[1] || !session.playlist.backing ||
            !session.playlist.backing->current()) return;
        access.cursor = cursor;
        ++cursor->active;
      }
      ++state.active_music_controls;
      access.counted = true;
    }
    if (init && Word(memory, words[1]) != words[1]) return;
    for (size_t i = 0; i < packet.size(); ++i) {
      xe::store_and_swap<uint32_t>(
          memory.TranslateVirtual(access.packet + uint32_t(i) * 4), packet[i]);
    }
    const std::array<uint32_t, 4> args{kNativeMediaApp, message, access.packet, 0};
    const auto result = state.Call(*thread, 0x816A2F88, args);
    if (!result.executed) return;
    if (init && Succeeded(uint32_t(result.value))) {
      if (Word(memory, words[2]) != words[1]) {
        context.r[3] = kAbort;
        return;
      }
      std::lock_guard lock(state.mutex);
      access.cursor->music_playlist = words[1];
      access.cursor->music_generation = session.module_generation;
    }
    context.r[3] = uint32_t(result.value);
  } catch (...) {
    context.r[3] = kAbort;
  }
}

void NativeMediaService::ReadDashMusicPlaylist(void* raw,
    const std::array<uint32_t, 6>& args, const object_ref<UserModule>& title) noexcept {
  using Playlist = NativeMediaDashMusicPlaylist;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  context.r[3] = kNotReady;
  bool entered = false;
  try {
    auto* kernel = context.kernel_state;
    auto* thread = XThread::GetCurrentThread();
    const auto owner = Lookup(kernel);
    if (!owner || !thread || thread->kernel_state() != kernel) return;
    auto& state = *owner->state_;
    const auto title_code = kernel->AcquireUserModuleExecutionLease(title);
    if (!title_code || !state.DashMusicRouteCurrent(Playlist::kRead, 92, 125, 0x81701D48))
      return;
    auto& memory = *kernel->memory();
    const std::array<NativeServiceBackingRange, 2> ranges{{
        {args[2], args[3], true}, {args[4], 4, true}}};
    const auto backing = memory.BorrowNativeServiceBacking(ranges);
    if (!backing || !backing->current()) return;
    State::DashMusicSession session;
    State::ScopedDashMusicAccess access{state};
    {
      std::lock_guard lock(state.mutex);
      if (state.ingress_closed || state.retired || state.uncertain ||
          state.active_music_setup || state.active_music_controls == UINT32_MAX) return;
      const auto cursor = state.ByHandle(args[0]);
      session = state.dash_music;
      if (!cursor || &cursor->family != &Playlist::Family() || cursor->active ||
          !cursor->delivered || cursor->close_requested || cursor->retire_ordinary ||
          cursor->cleanup_running || !cursor->music_playlist ||
          cursor->music_generation != title->load_generation() ||
          session.module_generation != cursor->music_generation ||
          session.playlist.address != cursor->music_playlist || !session.playlist.backing ||
          !session.playlist.backing->current()) return;
      access.cursor = cursor;
      ++cursor->active;
      ++state.active_music_controls;
      access.counted = true;
    }
    const auto& cursor = *access.cursor;
    if (Word(memory, cursor.body + kNativeMediaEnumHeaderBytes) != session.playlist.address ||
        Word(memory, session.playlist.address) != session.playlist.address) return;
    for (const auto& range : ranges) {
      if (util::GuestIoRangesOverlap(memory, range.address, range.length,
                                     cursor.body, cursor.family.body_bytes()) ||
          util::GuestIoRangesOverlap(memory, range.address, range.length,
                                     session.playlist.address, session.playlist.bytes)) return;
    }
    // On TITLE the 250 body uses its private wait even with a null public
    // overlap. Keep the cursor, playlist and output ranges through that wait.
    entered = true;
    const auto result = state.Call(*thread, NativeMediaOriginal(NativeMediaOriginalCall::kEnumerate).address,
                                   args);
    if (!result.executed && result.error == cpu::GuestCallError::kExecutionFailed)
      FailUnsettledMedia("Native Now Playing read lost its original wait return");
    context.r[3] = result.executed ? uint32_t(result.value) : kAbort;
  } catch (...) {
    if (entered) FailUnsettledMedia("Native Now Playing read lost its original caller");
    context.r[3] = kAbort;
  }
}

bool NativeMediaService::DispatchDashQueryInit(void* raw, uint32_t caller,
    uint64_t generation, uint64_t module_generation) noexcept {
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  bool entered = false;
  try {
    auto* kernel = c.kernel_state;
    const auto owner = Lookup(kernel);
    if (!owner) return false;
    auto& state = *owner->state_;
    const auto frame = ActualFrame(*kernel, c, caller);
    const auto message = uint32_t(c.r[4]);
    const auto payload = uint32_t(c.r[5]);
    const auto request = state.ReadQuery(message, payload);
    using Video = NativeMediaDashVideoQuery;
    if (!frame || frame->process != X_PROCTYPE_TITLE || !request ||
        request->binding.operation != NativeMediaQueryOperation::kInit ||
        frame->sp < cpu::kGuestCallExecuteStackPadding ||
        !state.QueryAttachment(*request)) return false;
    std::optional<uint32_t> parent_lr;
    uint32_t parent_sp = 0;
    if (NativeXmsgProvenance::kDashTitleReadOwnsRetirement &&
        frame->sp <= UINT32_MAX - NativeMediaDashReadRecord::kInitializerDepth) {
      parent_sp = frame->sp + NativeMediaDashReadRecord::kInitializerDepth;
      parent_lr = Word(*kernel->memory(),
                       frame->sp + NativeMediaDashReadRecord::kInitializerSavedLr);
    }
    const bool video_initializer = parent_lr && Video::MatchesInitializer(message, caller,
        frame->sp, *parent_lr, parent_sp);
    using Music = NativeMediaDashMusicQuery;
    const auto song_phase = parent_lr &&
        *parent_lr == Music::kPlaybackInitialize.instruction + 4
        ? Music::Phase::kPlaybackSongs : Music::Phase::kSongs;
    const bool music_playback = song_phase == Music::Phase::kPlaybackSongs;
    const bool song_initializer = parent_lr && Music::MatchesInitializer(
        song_phase, message, caller, frame->sp, *parent_lr, parent_sp);
    const bool music_initializer = parent_lr &&
        (song_initializer ||
         Music::MatchesInitializer(Music::Phase::kFirstFolders, message, caller, frame->sp, *parent_lr, parent_sp) ||
         Music::MatchesInitializer(Music::Phase::kMoreFolders, message, caller, frame->sp, *parent_lr, parent_sp));
    if (message == Video::kInit &&
        (!video_initializer || !Video::MatchesInit(request->Workspace(),
            std::span<const uint32_t, 7>(request->Input().first(7))) ||
         !state.RootCurrent(0x817003B0) || !state.RootCurrent(0x81861630) ||
         !state.RootCurrent(0x818633E0))) return false;
    if (message == Music::kSongInit && (!song_initializer || !Music::MatchesSongInit(
          request->Workspace(), std::span<const uint32_t, 7>(request->Input().first(7)),
          song_phase))) return false;
    const auto title = kernel->GetExecutableModule();
    if (!title || title->load_generation() != module_generation) return false;
    auto lease = kernel->AcquireUserModuleExecutionLease(title);
    auto* emulator = kernel->emulator();
    if (!lease || !emulator || !emulator->OwnsTitleExecution(kernel)) return false;
    const auto foreground = emulator->title_execution_state().snapshot();
    if (foreground.phase != TitleExecutionState::Phase::kRunning ||
        foreground.hmodule != title->hmodule_ptr() || foreground.generation != generation) return false;
    if (!state.FaCurrent() || !state.RootCurrent(0x816A2B90) || !state.RootCurrent(0x816A29C0) ||
        !state.RootCurrent(0x818C97F8) || !state.RootCurrent(0x81706700) ||
        !state.RootData(0x815FC97C, 4) || Word(*kernel->memory(), 0x815FC97C) != 0x81706700u) return false;
    std::shared_ptr<State::Cursor> cursor;
    {
      std::lock_guard lock(state.mutex);
      cursor = state.ByWorkspace(request->Workspace());
      if (!cursor || !request->binding.Matches(cursor->family) || !cursor->delivered ||
          state.ingress_closed || state.retired || state.uncertain || cursor->active ||
          cursor->close_requested || cursor->retire_ordinary || cursor->cleanup_running ||
          cursor->factory.process != X_PROCTYPE_TITLE || cursor->factory.thread != frame->thread ||
          cursor->factory.pcr != frame->pcr ||
          cursor->factory.sp != frame->sp - cpu::kGuestCallExecuteStackPadding) return false;
      if (video_initializer) {
        const auto slot = Video::ParentOutputSlot(message);
        const auto output = cursor->original_output;
        if (!slot || parent_sp > UINT32_MAX - slot || output < Video::kQueryHandle ||
            Word(*kernel->memory(), parent_sp + slot) != std::optional(output)) return false;
        const auto browser = output - Video::kQueryHandle;
        if (!Video::MatchesOwner(browser, output, browser + Video::kOverlap) ||
            (request->words[1]
                 ? request->words[1] != browser + 0x28
                 : request->words[2] != browser + 0xDC)) return false;
      }
      if (music_initializer) {
        const uint32_t output_slot = song_initializer ? 0x54 : 0x5C;
        const uint32_t handle_offset = music_playback ? Music::kPlaybackHandle : Music::kHandle;
        const auto output = cursor->original_output;
        if (parent_sp > UINT32_MAX - output_slot || output < handle_offset ||
            Word(*kernel->memory(), parent_sp + output_slot) != output) return false;
        const auto actor = output - handle_offset;
        if (music_playback) {
          if (!Music::MatchesPlaybackOwner(actor, actor + Music::kPlaybackOverlap) ||
              state.active_music_setup ||
              state.dash_music.module_generation != module_generation ||
              !state.dash_music.rows.backing || !state.dash_music.rows.backing->current() ||
              cursor->factory_arguments[5] != NativeMediaDashMusicSetup::kTrackCapacity)
            return false;
        } else if (!Music::MatchesOwner(actor, actor + Music::kOverlap) ||
                   (request->words[2] && request->words[2] != actor + 0x28)) return false;
      }
      const auto inserted = state.dash_initializations.try_emplace(cursor->serial,
          State::DashQueryInitialization{*frame, message, payload, lease}).second;
      if (!inserted) return false;
      ++cursor->active;
      entered = true;
    }
    const std::array<uint32_t, 4> arguments{kNativeMediaApp, message, payload, 0};
    const auto result = state.Call(*XThread::GetCurrentThread(), 0x816A2F88, arguments);
    auto status = result.executed ? uint32_t(result.value) : kAbort;
    if (parent_lr && Word(*kernel->memory(), frame->sp +
            NativeMediaDashReadRecord::kInitializerSavedLr) != parent_lr) {
      parent_lr.reset();
    }
    std::shared_ptr<KernelState::UserModuleExecutionLease> release;
    {
      std::lock_guard lock(state.mutex);
      const auto invocation = state.dash_initializations.find(cursor->serial);
      const bool live_provider = std::any_of(state.scopes.begin(), state.scopes.end(),
          [&](const auto& scope) { return scope.cursor == cursor && scope.kind == State::ScopeKind::kInit; });
      if (invocation == state.dash_initializations.end() || !cursor->active || live_provider) {
        state.uncertain = true;
        status = kAbort;
      } else {
        if (Succeeded(status) && (!cursor->initialized || state.ingress_closed || cursor->close_requested)) {
          status = kNotReady;
        }
        if (parent_lr && Succeeded(status) &&
            (video_initializer || music_initializer || NativeMediaDashReadRecord::MatchesInitializer(
                message, caller, frame->sp, *parent_lr, parent_sp))) {
          cursor->dash_read_initializer = State::DashReadInitializer{
              *frame, message, *parent_lr, generation, module_generation};
        }
        --cursor->active;
        release = std::move(invocation->second.title_code);
        state.dash_initializations.erase(invocation);
      }
    }
    c.r[3] = status;
    return true;
  } catch (...) {
    if (entered) {
      if (const auto owner = Lookup(c.kernel_state)) owner->state_->uncertain = true;
      c.r[3] = kAbort;
    }
    return entered;
  }
}

bool NativeMediaService::DispatchDashVideoStart(void* raw,
    const NativeXmsgProvenance::DashVideoStartBranch& origin) {
  using Video = NativeMediaDashVideoPath;
  using Disposition = NativeXmsgProvenance::DashVideoStartDisposition;
  auto* c = static_cast<cpu::ppc::PPCContext*>(raw);
  if (!c || !c->kernel_state || global_critical_region::is_held_by_current_thread()) return false;
  std::shared_ptr<NativeMediaService> owner;
  std::shared_ptr<State::DashVideoCall> call;
  bool entered = false;
  const auto abandon_unentered = [&] {
    if (!call || !call->capture) return;
    if (owner) {
      std::lock_guard lock(owner->state_->mutex);
      auto& state = *owner->state_;
      std::erase(state.dash_video_calls, call);
      if (call->stock_scene) {
        call->stock_scene->closed = true;
        call->stock_scene->valid = false;
        state.PruneStockVideoScenes();
      }
    }
    NativeXmsgProvenance::Release(call->capture);
  };
  try {
    auto* kernel = c->kernel_state;
    owner = Lookup(kernel);
    if (!owner) return false;
    auto& state = *owner->state_;
    const auto& original = origin.frame();
    const auto frame = ActualFrame(*kernel, *c, original.function);
    const auto title = kernel->GetExecutableModule();
    auto* emulator = kernel->emulator();
    if (!frame || frame->process != X_PROCTYPE_TITLE || frame->thread != original.thread ||
        frame->pcr != original.pcr || frame->sp != original.sp || frame->lr != original.lr ||
        !title || title->hmodule_ptr() != origin.title().hmodule ||
        title->load_generation() != origin.title().generation || !emulator ||
        !emulator->OwnsTitleExecution(kernel)) return false;
    const auto foreground = emulator->title_execution_state().snapshot();
    if (foreground.phase != TitleExecutionState::Phase::kRunning ||
        foreground.hmodule != title->hmodule_ptr() ||
        foreground.generation != origin.foreground_generation()) return false;

    call = std::make_shared<State::DashVideoCall>();
    call->caller = *frame;
    call->arguments = origin.arguments();
    call->words = origin.words();
    auto& memory = *kernel->memory();
    if (!internal::ReadNativeWaitSnapshot<Video::kDescriptorBytes>(
            memory, call->words[1], call->descriptor)) {
      return false;
    }
    {
      std::lock_guard lock(state.mutex);
      call->attachment = state.TokenAttachment(std::span(call->descriptor).first(kNativeMediaSourceBytes));
    }
    if (!call->attachment) return false;
    const auto refuse = [&](const char* reason) {
      if (cvars::native_system_ui_trace) {
        static NativeSystemUiTraceLimiter trace;
        trace.Emit("media-video", reason,
                   {{"thread", frame->thread}, {"stack", frame->sp},
                    {"producer_argument", call->arguments[3]},
                    {"descriptor", call->words[1]}, {"reply", call->words[4]}});
      }
      c->r[3] = uint64_t(int64_t(int32_t(kNotReady)));
      return true;
    };
    const auto& attachment = call->attachment;
    const auto& source = attachment->processing.source;
    call->path = Video::FromLocalDescriptor(call->words, call->descriptor,
        std::span(call->descriptor).first<kNativeMediaSourceBytes>(), source->guest_volume_root_);
    if (cvars::native_system_ui_trace) {
      const auto subtype = call->descriptor[Video::kFileSubtypeOffset];
      const auto observed_layout = Video::LocalLayout(subtype);
      const auto kNameOffset = observed_layout ? observed_layout->name_offset
                                               : kNativeMediaFileDescriptorOffset;
      constexpr auto kSubtypeOffset = Video::kFileSubtypeOffset;
      const auto* bytes = call->descriptor.data();
      uint32_t units = 0, leading_separators = 0, colons = 0, trailing_dots = 0;
      bool is_prefix = true;
      for (auto at = kNameOffset; at + 1 < kSubtypeOffset; at += 2) {
        const auto value = xe::load_and_swap<uint16_t>(bytes + at);
        if (!value) break;
        const bool separator = value == '\\' || value == '/';
        leading_separators += is_prefix && separator;
        is_prefix = is_prefix && separator;
        colons += (value == ':');
        trailing_dots = (value == '.') ? trailing_dots + 1 : 0;
        ++units;
      }
      const auto& root = source->guest_volume_root_;
      static NativeSystemUiTraceLimiter descriptor_trace;
      descriptor_trace.Emit(
          "media-video", "descriptor-fields",
          {{"source_kind", xe::load_and_swap<uint32_t>(bytes + 0x28)},
           {"subtype", bytes[kSubtypeOffset]}, {"path_accepted", bool(call->path)},
           {"flags", xe::load_and_swap<uint32_t>(bytes + 0x28C)},
           {"filter", call->words[2]}, {"name_units", units},
           {"leading_separators", leading_separators},
           {"colons", colons}, {"trailing_dots", trailing_dots},
           {"root_length", root.size()},
           {"root_prefix", root.starts_with(R"(\Device\Mass)")},
           {"root_ends_in_digit", !root.empty() && root.back() >= '0' &&
                                      root.back() <= '9'},
           {"descriptor", call->words[1]}, {"reply", call->words[4]}});
    }
    if (!call->path) return refuse("descriptor-contract");
    if (!state.VideoPathCodeCurrent(call->descriptor[Video::kFileSubtypeOffset])) {
      return refuse("provider-image");
    }
    if (!state.storage->SelectedMediaProcessingCurrent(attachment->processing)) {
      return refuse("selected-source");
    }

    const std::array<NativeServiceBackingRange, 4> ranges{{
        {call->arguments[3], kNativeMediaDirectPayloadBytes, false},
        {call->arguments[5], 8, false},
        {call->words[1], Video::kDescriptorBytes, false},
        {call->words[4], Video::kReplyBytes, true},
    }};
    for (size_t i = 0; i < ranges.size(); ++i) {
      const auto& first = ranges[i];
      if (!util::GuestIoRangeValid(memory, first.address, first.length, first.writable)) {
        return refuse("guest-range");
      }
      for (const auto& other : std::span(ranges).first(i)) {
        if (util::GuestIoRangesOverlap(memory, first.address, first.length,
                                       other.address, other.length)) return refuse("guest-range-alias");
      }
    }
    call->backing = memory.BorrowNativeServiceBacking(ranges);
    std::array<uint8_t, Video::kDescriptorBytes> repeated{};
    if (!call->backing) return refuse("guest-backing-lease");
    if (!internal::ReadNativeWaitSnapshot<Video::kDescriptorBytes>(
            memory, call->words[1], repeated) ||
        repeated != call->descriptor) {
      return refuse("repeated-descriptor");
    }
    std::error_code error;
    call->source_use = kernel->xam_state()->content_manager()->sources().CaptureSelectedMediaUse(source, error);
    call->title_code = kernel->AcquireUserModuleExecutionLease(title);
    if (error || !call->source_use || !call->title_code) return refuse("source-or-title-lease");

    const auto capture = NativeXmsgProvenance::BeginDashVideoStart(raw, origin);
    if (!capture) return refuse("start-capture");
    call->capture = *capture;
    bool admitted = false;
    {
      std::lock_guard lock(state.mutex);
      if (!state.ingress_closed && state.dash_video_calls.size() < 64 &&
          state.VideoSourceCurrentLocked(*call) &&
          std::none_of(state.dash_video_calls.begin(), state.dash_video_calls.end(),
                       [&](const auto& existing) { return existing->words[4] == call->words[4]; })) {
        state.dash_video_calls.push_back(call);
        admitted = true;
      }
    }
    if (!admitted) {
      abandon_unentered();
      return refuse("publish-request");
    }

    if constexpr (kEnableStockDashVideoOpen) {
      if (!state.ReserveStockVideoScene(*c, *call,
              {origin.title().hmodule, origin.title().generation}, foreground.generation)) {
        abandon_unentered();
        return refuse("reserve-selected-scene");
      }
    }
    entered = true;
    const auto result = state.Call(*XThread::GetCurrentThread(), 0x816A2CF0, call->arguments);
    const auto disposition = NativeXmsgProvenance::FinishDashVideoStart(
        raw, call->capture, result.executed, uint32_t(result.value));
    if (disposition == Disposition::kNotEntered) {
      abandon_unentered();
      return refuse("native-entry");
    }
    if (disposition != Disposition::kNativeReturned) {
      FailUnsettledMedia("Native video request could not settle its original caller buffers");
    }
    {
      std::lock_guard lock(state.mutex);
      call->start_returned = true;
    }
    RetireDashVideoStart(kernel, call->capture);
    c->r[3] = uint32_t(result.value);
    return true;
  } catch (...) {
    if (entered) FailUnsettledMedia("Native video request lost its original completion state");
    abandon_unentered();
    return false;
  }
}

void NativeMediaService::RetireDashVideoStart(KernelState* kernel,
    const NativeXmsgProvenance::Capture& capture) noexcept try {
  const auto owner = Lookup(kernel);
  if (!owner || !NativeXmsgProvenance::DashVideoStartRetired(capture)) return;
  auto& state = *owner->state_;
  std::shared_ptr<State::DashVideoCall> released;
  {
    std::lock_guard lock(state.mutex);
    const auto found = std::find_if(state.dash_video_calls.begin(), state.dash_video_calls.end(),
        [&](const auto& call) {
          return call->start_returned && NativeXmsgProvenance::SameCapture(call->capture, capture);
        });
    if (found == state.dash_video_calls.end()) return;
    released = std::move(*found);
    state.dash_video_calls.erase(found);
  }
  NativeXmsgProvenance::Release(capture);
} catch (...) {}

bool NativeMediaService::DispatchDashSourceList(void* raw, const cpu::GuestFunction& actual_extern,
    std::unique_ptr<NativeXmsgProvenance::DashImportBranch> proof) noexcept {
  bool issued=false;
  auto* c=static_cast<cpu::ppc::PPCContext*>(raw);
  if(!c || !proof || !c->kernel_state || global_critical_region::is_held_by_current_thread())return false;
  try {
    auto* kernel=c->kernel_state;
    const auto owner=Lookup(kernel);if(!owner)return false;
    auto& s=*owner->state_;
    if(s.ingress_closed || s.retired || s.uncertain || !s.FaCurrent() || !s.RootCurrent(0x816A2F80))return false;
    const auto frame=ActualFrame(*kernel,*c,NativeXmsgProvenance::kDashImportCaller);
    if(!frame || frame->process!=X_PROCTYPE_TITLE || frame->sp>UINT32_MAX-0x64)return false;
    auto* thread=XThread::GetCurrentThread();
    auto title=kernel->GetExecutableModule();
    if(!title || title->xex_module()!=actual_extern.module())return false;
    auto call=std::make_shared<State::ImportedCall>();
    call->caller=*frame;
    call->title_code=kernel->AcquireUserModuleExecutionLease(title);
    if(!call->title_code)return false;
    auto& memory=*kernel->memory();
    const auto payload=frame->sp+0x50;
    if(!ReadDirectWords(memory,payload,call->words))return false;
    call->backing=BorrowDirectBacking(memory,kNativeMediaSourceMetadata,payload,call->words);
    if(!call->backing)return false;
    std::array<uint32_t,5> repeated{};
    if(!ReadDirectWords(memory,payload,repeated) || repeated!=call->words)return false;
    if(auto capture=NativeXmsgProvenance::BindDashImportStart(raw,actual_extern,std::move(proof)))
      call->capture=std::move(*capture);
    else return false;
    {
      std::lock_guard lock(s.mutex);
      if(s.ingress_closed || s.retired || s.uncertain || !call->backing->current() ||
         s.imported_calls.size()>=64)return false;
      s.imported_calls.push_back(call);
      issued=true;
    }
    const std::array<uint32_t,5> args{kNativeMediaApp,kNativeMediaSourceMetadata,0,
        payload,kNativeMediaDirectPayloadBytes};
    const auto result=s.Call(*thread,0x816A2F80,args);
    if(!NativeXmsgProvenance::FinishDashImportCall(raw,call->capture,
         result.executed,uint32_t(result.value)))s.uncertain=true;
    // Native Start returned the launch HRESULT. Original code already wrote
    // the distinct caller LastError. Never map either to synthetic success.
    c->r[3]=result.executed?uint32_t(result.value):kAbort;
    return true;
  } catch(...) {
    if(!issued)return false;
    if(const auto owner=Lookup(c->kernel_state))owner->state_->uncertain=true;
    c->r[3]=kAbort;
    return true;
  }
}

void NativeMediaService::RetireDashSourceList(KernelState* kernel,
    const NativeXmsgProvenance::Capture& capture) noexcept try {
  const auto owner=Lookup(kernel);if(!owner)return;
  auto& s=*owner->state_;
  std::shared_ptr<State::ImportedCall> retired;
  {
    std::lock_guard lock(s.mutex);
    const auto found=std::find_if(s.imported_calls.begin(),s.imported_calls.end(),
        [&](const auto& call){return NativeXmsgProvenance::SameCapture(call->capture,capture);});
    if(found==s.imported_calls.end())return;
    if((*found)->active_row || (*found)->backend) {s.uncertain=true;return;}
    retired=std::move(*found);
    s.imported_calls.erase(found);
  }
  NativeXmsgProvenance::Release(capture);
  // Source detach, guest backing and module lease release outside metadata/GCRC.
}catch(...){}

std::optional<uint32_t> NativeMediaService::TryMessageOnOriginalCaller(
    KernelState* kernel,uint16_t ordinal,std::span<const uint32_t> args) noexcept try {
  if(!kernel || args.size()<4 || args[0]!=kNativeMediaApp)return {};
  const bool direct=args[1]==kNativeMediaSourceMetadata || args[1]==kNativeMediaSourceStream;
  if(!direct && !NativeMediaQueryForMessage(args[1]))return {};
  const auto owner=Lookup(kernel);if(!owner)return {};
  auto& s=*owner->state_;
  if(direct) {
    if(!XThread::IsInThread() || global_critical_region::is_held_by_current_thread())return kNotReady;
    auto* direct_caller=XThread::GetCurrentThread();
    if(!direct_caller || direct_caller->kernel_state()!=kernel)return kNotReady;
    const size_t input=(ordinal==0x1F4 || ordinal==0x1F6)?2:3;
    if(input>=args.size())return kNotReady;
    bool claimed=args[1]==kNativeMediaSourceMetadata;
    if(!claimed) {
      std::array<uint32_t,5> words{};std::array<uint8_t,kNativeMediaSourceBytes> token{};
      if(ReadDirectWords(*kernel->memory(),args[input],words) && words[1] &&
          XSUCCEEDED(util::ReadGuestIoBuffer(*kernel->memory(),words[1],token))) {
        std::lock_guard lock(s.mutex);claimed=bool(s.TokenAttachment(token));
      }
    }
    if(!claimed)return {};
    // Direct1F4 is truly synchronous on TITLE too. The separate ProcessRequest
    // rule and original async Task/APC ownership are not inferred or bypassed.
    if(!NativeMediaDirectOriginalArgumentsValid(ordinal,args) || !XThread::IsInThread() ||
        global_critical_region::is_held_by_current_thread())return kNotReady;
    auto* caller=XThread::GetCurrentThread();
    if(!caller || caller->kernel_state()!=kernel)return kNotReady;
    const auto result=s.Call(*caller,0x816A2F88,args);
    return result.executed?uint32_t(result.value):kAbort;
  }
  const bool synchronous=ordinal==0x1F4;
  const uint32_t payload=args[(synchronous || ordinal==0x1F6)?2:3];
  const auto request=s.ReadQuery(args[1],payload);
  if(!request)return {};
  const auto attachment=s.QueryAttachment(*request);
  {
    std::lock_guard lock(s.mutex);
    const auto cursor=s.ByWorkspace(request->Workspace());
    if(!attachment && (!cursor || !cursor->selected))return {};
    if(!cursor || !request->binding.Matches(cursor->family))return kNotReady;
  }
  // Deliberate temporary gate blocker: original TITLE/async ownership will
  // be integrated using the already-authenticated FA wrapper, not fabricated.
  if(!synchronous || args.size()!=4)return kNotReady;
  if(!XThread::IsInThread())return kNotReady;
  auto* caller=XThread::GetCurrentThread();
  if(!caller || !XThread::IsInThread(caller) || caller->kernel_state()!=kernel ||
      global_critical_region::is_held_by_current_thread())return kNotReady;
  const auto result=s.Call(*caller,0x816A2F88,args);
  return result.executed?uint32_t(result.value):kAbort;
} catch(...) {return kAbort;}

bool NativeMediaService::State::CleanupOnTask(XThread& actual,const std::shared_ptr<Cursor>& cursor) {
  if(!XThread::IsInThread(&actual) || actual.kernel_state()!=kernel ||
     actual.native_frame_thread_identity().process_type!=X_PROCTYPE_SYSTEM ||
     !CurrentTask(actual).value_or(0) || !FaCurrent())return false;
  if(cursor->insertion && cursor->insertion->NeverInserted()) {
    std::lock_guard lock(mutex);
    if(!cursor->factory_returned || cursor->selected || cursor->uncertain)return false;
    // A normal explicit pre-insertion refusal acquired no wrapper/reference.
    // Real free remains a separate fact. If it was not observed, retain this
    // exact allocation's owner until actual Kernel stop, never fake Close/free.
    if(cursor->allocation_succeeded && !cursor->body_free_returned)
      cursor->deferred_until_stopped=true;
    return true;
  }
  if(!cursor->insertion) {
    // A genuine failed factory can free its allocation before insertion.
    return cursor->factory_returned && (!cursor->allocation_succeeded || cursor->body_free_returned);
  }
  if(!cursor->selected) {
    // The temporary creator reference is observable; never-selected/failed or
    // unrelated provisional factories relinquish it on this actual Task.
    // Their existing aliases, native close and ordinary query remain native.
    if(!cursor->delivered && !xboxkrnl::NativeMediaCountedBodyAccess::CloseActualHandles(*cursor->insertion,actual))return false;
    return xboxkrnl::NativeMediaCountedBodyAccess::RelinquishOrdinary(*cursor->insertion,actual);
  }
  if(!xboxkrnl::NativeMediaCountedBodyAccess::CloseActualHandles(*cursor->insertion,actual))return false;
  {
    std::lock_guard lock(mutex);
    if(cursor->active || !cursor->admission->handles_closed_.load())return false;
    cursor->close_message_entered=false;cursor->close_message_returned=false;
    cursor->close_returned=false;
  }
  const auto caller=ActualFrame(*kernel,*actual.thread_state()->context(),0);
  const auto task=CurrentTask(actual).value_or(0);
  if(!caller || !task)return false;
  {std::lock_guard lock(mutex);cursor->cleanup_caller=caller;cursor->cleanup_task=task;}
  const std::array<uint32_t,2> args{cursor->body,0};
  const auto close=Call(actual,0x816F1200,args);
  bool native_closed=false;
  {
    std::lock_guard lock(mutex);
    cursor->cleanup_caller.reset();cursor->cleanup_task=0;
    if(!close.executed || !cursor->close_returned){cursor->uncertain=true;uncertain=true;return false;}
    native_closed=cursor->close_message_entered && cursor->close_message_returned && Succeeded(cursor->close_result);
    if(!native_closed)cursor->deferred_until_stopped=true;
  }
  if(!native_closed) {
    // Real normally-returned failure (including source unavailable800704B1)
    // is retained, NOT promoted to a successful family close. It does not prevent the
    // existing service from joining CPUs and reaching actual stopped rundown.
    return true;
  }
  if(!xboxkrnl::NativeMediaCountedBodyAccess::Release(*cursor->insertion,actual))return false;
  std::shared_ptr<xam::SelectedMediaUse> use;
  std::shared_ptr<const Attachment> attachment;
  {std::lock_guard lock(mutex);use=std::move(cursor->source_use);attachment=std::move(cursor->selected_attachment);}
  return true;
}
bool NativeMediaService::FactoryPublicationCurrent(uint64_t serial,uint32_t handle,const Memory& memory) const noexcept {
  const auto& s=*state_;
  if(s.retired || s.uncertain || s.ingress_closed || !s.kernel || s.kernel->memory()!=&memory)return false;
  for(const auto& direct:s.direct_calls)if(direct->serial==serial) {
    if(direct->message!=kNativeMediaSourceStream || !direct->publication_ready ||
        direct->delivered || direct->uncertain || !direct->backend_result ||
        !direct->backing || !direct->backing->current() || direct->stream!=handle)return false;
    if(!handle)return !direct->file || direct->file->file()->retained_device()==direct->device;
    const auto actual=s.kernel->object_table()->LookupObject<XFile>(direct->file_handle,true);
    return direct->file && actual.get()==direct->file.get() &&
        direct->file->file()->retained_device()==direct->device;
  }
  const auto found=s.cursors.find(serial);
  if(found==s.cursors.end())return false;
  const auto& c=*found->second;
  return !c.factory_returned && !c.close_requested && c.insertion &&
      c.insertion->actual_insert_observed_ && c.insertion->actual_reference_held_ &&
      c.insertion->actual_handle_==handle && c.admission && c.admission->serial_==serial &&
      c.admission->kernel_==s.kernel && c.admission->publication_handle_==handle &&
      c.admission->publication_live_.load(std::memory_order_acquire) &&
      !c.admission->handles_closed_.load(std::memory_order_acquire) &&
      !c.admission->body_detached_.load(std::memory_order_acquire) &&
      !c.admission->issuer_.expired() && c.output_backing && c.output_backing->current();
}
void NativeMediaService::FactoryPublicationCommitted(uint64_t serial,uint32_t value) noexcept {
  for(const auto& direct:state_->direct_calls)if(direct->serial==serial && direct->stream==value)
    direct->delivered=true;
}
void util::GuestIoNativeMediaFactoryScope::Release() noexcept {
  if(lock_.owns_lock()) {
    // WriteBatch copied every byte before this callback-free metadata commit.
    owner_->FactoryPublicationCommitted(serial_,handle_);lock_.unlock();
  }
}
X_STATUS util::GuestIoNativeMediaFactoryScope::Admit() {
  if(!owner_)return X_STATUS_CANCELLED;
  lock_=std::unique_lock(owner_->state_->mutex,std::try_to_lock);
  if(!lock_.owns_lock())return X_STATUS_CANCELLED;
  if(!owner_->FactoryPublicationCurrent(serial_,handle_,memory_)) {
    lock_.unlock();return X_STATUS_CANCELLED;
  }
  return X_STATUS_SUCCESS;
}
bool NativeMediaService::OwnsScheduledWork(uint64_t serial) const noexcept try {
  const auto& s=*state_;std::lock_guard lock(s.mutex);
  const auto cursor=s.cursors.find(serial);
  return !s.retired && !s.uncertain && s.scheduled_cleanup==serial && cursor!=s.cursors.end() &&
      cursor->second->cleanup_running && !cursor->second->active && !cursor->second->uncertain;
} catch(...) {return false;}
GuestRuntime::ExecutionResult NativeSystemTaskContinuation::InvokeOwnedMediaAndWait(
    NativeMediaService& owner,uint64_t serial,Work work) {
  if(!XThread::IsInThread())return {false,0,"Media continuation requires actual guest bootstrap"};
  const auto retained=owner.shared_from_this();
  return InvokeAndWaitImpl(*XThread::GetCurrentThread(),std::move(work),Admission::Role::kOwnedMedia,nullptr,
      [retained,serial]{return retained->OwnsScheduledWork(serial);});
}

bool NativeMediaService::State::RetireDashMusicOnBootstrap(XThread& actual) {
  using Setup = NativeMediaDashMusicSetup;
  if (!ingress_closed.load(std::memory_order_acquire)) return true;
  uint64_t generation = 0;
  {
    std::lock_guard lock(mutex);
    if (!ingress_closed || !dash_music.module_generation ||
        active_music_setup || active_music_controls || !dash_music_process_calls.empty() ||
        !scopes.empty() ||
        !direct_calls.empty() || !imported_calls.empty() ||
        !dash_initializations.empty() || !dash_video_calls.empty() ||
        !attachment_calls.empty() || !token_calls.empty()) return true;
    for (const auto& read : dash_title_reads) {
      if (!read->post_birth_failure_retained_only || read->backend) return true;
    }
    generation = dash_music.module_generation;
  }
  // The host title lifecycle stops original providers before destroying guest
  // memory. Retire the actual FA manager while its SYSTEM thread and native
  // workers can still cancel/wait. Other providers keep their own stop paths.
  const auto manager = DashMusicManager();
  if (!manager || !FaCurrent() || !RootCurrent(0x818C97F8) ||
      !RootCurrent(0x81703620) || !RootCurrent(0x817012B0) ||
      !RootCurrent(0x81863688) || !RootData(0x815FC974, 4) ||
      !RootData(0x81629DF4, 1) || Word(*kernel->memory(), 0x815FC974) != 0x81703620u)
    return false;
  std::array<uint8_t, 1> slot{};
  if (!internal::ReadNativeWaitSnapshot(*kernel->memory(), 0x81629DF4, slot) ||
      slot[0] != 0x84) return false;
  const std::array<uint32_t, 3> retire{Setup::kRetire, 0, 0};
  const auto result = Call(actual, kNativeFaCallback, retire);
  std::array<uint32_t, 7> fields{};
  if (!result.executed || !Succeeded(uint32_t(result.value)) ||
      !ReadWords(*kernel->memory(), *manager + Setup::kRegistration, fields) ||
      std::any_of(fields.begin(), fields.end(), [](uint32_t value) { return value != 0; }))
    return false;
  DashMusicSession released;
  {
    std::lock_guard lock(mutex);
    if (dash_music.module_generation != generation) return false;
    released = std::exchange(dash_music, {});
  }
  return true;
}

bool NativeMediaService::StepOnBootstrap(XThread& actual) noexcept try {
  auto& s=*state_;
  if(!XThread::IsInThread(&actual) || actual.kernel_state()!=s.kernel ||
     actual.native_frame_thread_identity().process_type!=X_PROCTYPE_SYSTEM)return false;
  std::shared_ptr<State::Cursor> cursor;
  {
    std::lock_guard lock(s.mutex);
    if(s.retired || s.uncertain || s.scheduled_cleanup)return !s.uncertain;
    for(const auto& [serial,entry]:s.cursors) {
      if(!entry->factory_returned || entry->active || entry->cleanup_running || entry->uncertain || entry->deferred_until_stopped)continue;
      if(entry->selected && entry->selected_attachment &&
         !entry->selected_attachment->processing.source->SourceCurrentCached())entry->close_requested=true;
      const bool ordinary_due=!entry->selected && (entry->retire_ordinary || s.ingress_closed ||
          !entry->delivered || (entry->insertion &&
            xboxkrnl::NativeMediaCountedBodyAccess::ProvisionalHasNoGuestOwner(*entry->insertion)));
      const bool selected_due=entry->selected && (entry->close_requested || entry->admission->handles_closed_.load());
      if(!ordinary_due && !selected_due)continue;
      if(ordinary_due)entry->retire_ordinary=true;
      if(selected_due) {
        entry->close_requested=true;
        entry->admission->ingress_closed_.store(true,std::memory_order_release);
      }
      entry->cleanup_running=true;s.scheduled_cleanup=serial;cursor=entry;break;
    }
  }
  if(!cursor)return s.RetireDashMusicOnBootstrap(actual);
  const auto continuation=s.continuation.lock();
  if(!continuation) {std::lock_guard lock(s.mutex);cursor->uncertain=true;s.uncertain=true;return false;}
  const auto owner=shared_from_this();
  const auto result=continuation->InvokeOwnedMediaAndWait(*this,cursor->serial,
      [owner,cursor](XThread& task) {
        const bool healthy=owner->state_->CleanupOnTask(task,cursor);
        return GuestRuntime::ExecutionResult{healthy,healthy?0u:1u,"Owned media native cleanup"};
      });
  std::shared_ptr<State::Cursor> released;
  {
    std::lock_guard lock(s.mutex);cursor->cleanup_running=false;s.scheduled_cleanup.reset();
    if(!result.succeeded){cursor->uncertain=true;s.uncertain=true;return false;}
    if((!cursor->selected && !cursor->deferred_until_stopped) || cursor->body_free_returned) {
      const auto found=s.cursors.find(cursor->serial);
      if(found!=s.cursors.end() && found->second==cursor){released=std::move(found->second);s.cursors.erase(found);}
    } else if(cursor->close_returned && Succeeded(cursor->close_result)) {
      // Native query is closed, but borrowed guest24F pointers may keep the
      // body alive. Preserve only its exact mapping receipt until actual free
      // or stopped Kernel; do not repeatedly execute native Close.
      cursor->deferred_until_stopped=true;
    }
  }
  return true;
} catch(...) {state_->uncertain=true;return false;}
X_STATUS NativeMediaService::ValidateDirectFileOpen(KernelState* kernel,
    const vfs::File& file,uint32_t output) noexcept try {
  if(global_critical_region::is_held_by_current_thread())return X_STATUS_SUCCESS;
  const auto owner=Lookup(kernel);if(!owner)return X_STATUS_SUCCESS;
  auto& s=*owner->state_;const auto frame=s.DirectFileFrame(output);
  if(!frame)return X_STATUS_SUCCESS;
  if(!s.RootCurrent(0x818610E8))return X_STATUS_ACCESS_DENIED;
  std::lock_guard lock(s.mutex);const auto call=s.DirectFileCaller(*frame);
  if(!call)return X_STATUS_SUCCESS;
  if(call->uncertain || call->pending_file || call->file || !call->device ||
      file.retained_device()!=call->device || !file.retained_device()->is_read_only())return X_STATUS_ACCESS_DENIED;
  call->pending_file=const_cast<vfs::File*>(&file);return X_STATUS_SUCCESS;
} catch(...) {return X_STATUS_ACCESS_DENIED;}
void NativeMediaService::ObserveDirectFileOpen(KernelState* kernel,
    const object_ref<XFile>& file,uint32_t output) noexcept try {
  if(global_critical_region::is_held_by_current_thread())return;
  const auto owner=Lookup(kernel);if(!owner)return;
  auto& s=*owner->state_;const auto frame=s.DirectFileFrame(output);if(!frame)return;
  std::lock_guard lock(s.mutex);const auto call=s.DirectFileCaller(*frame);if(!call)return;
  if(!file || call->file || call->pending_file!=file->file() ||
      file->file()->retained_device()!=call->device) {
    call->uncertain=true;s.uncertain=true;return;
  }
  call->file=file;call->file_handle=file->handle();
} catch(...) {if(const auto owner=Lookup(kernel))owner->state_->uncertain=true;}
void NativeMediaService::BeginStop() noexcept {
  try {std::lock_guard lock(state_->mutex);
    state_->ingress_closed.store(true,std::memory_order_release);
    for(const auto& [serial,cursor]:state_->cursors) {
      cursor->close_requested|=cursor->selected;
      if(cursor->selected)cursor->admission->ingress_closed_.store(true,std::memory_order_release);
    }
  } catch(...) {state_->ingress_closed=true;state_->uncertain=true;}
}
bool NativeMediaService::StopOnBootstrap(XThread& actual) noexcept {
  BeginStop();
  // Every iteration completes one actual ownedTask. No spin while holding
  // locks, no fake close, and no wait for a stopped boundary that we prevent.
  for(size_t n=0;n<256;++n) {
    if(Drained() || RetainedForActualKernelStop())return true;
    if(!StepOnBootstrap(actual))return false;
  }
  return Drained() || RetainedForActualKernelStop();
}
bool NativeMediaService::Drained() const noexcept try {
  const auto& s=*state_;std::lock_guard lock(s.mutex);
  if(s.uncertain || s.scheduled_cleanup || s.active_music_controls || s.active_music_setup ||
     s.dash_music.module_generation || !s.dash_music_process_calls.empty() ||
     !s.scopes.empty() || !s.direct_calls.empty() ||
     !s.imported_calls.empty() || !s.dash_initializations.empty() || !s.dash_title_reads.empty() ||
     !s.dash_video_calls.empty() || !s.attachment_calls.empty() || !s.token_calls.empty())return false;
  for(const auto& [serial,cursor]:s.cursors) {
    if(cursor->active || cursor->cleanup_running || cursor->uncertain || !cursor->factory_returned)return false;
    if(!cursor->selected && !cursor->deferred_until_stopped)return false; // temporary ref still needs a Task
    if(!cursor->deferred_until_stopped && !cursor->body_free_returned)return false;
  }
  // Execution quiescence ONLY. deferred_until_stopped may still retain a real
  // pointer reference/source use after a genuine failed Close. It is not a
  // native close/free receipt, and post-CPU-stop retirement remains required.
  return true;
} catch(...) {return false;}
bool NativeMediaService::RetainedForActualKernelStop() const noexcept try {
  if (!NativeXmsgProvenance::kDashTitleReadOwnsRetirement) return false;
  const auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if (!s.ingress_closed || s.retired || s.uncertain || s.scheduled_cleanup ||
      s.active_music_controls || s.active_music_setup || s.dash_music.module_generation ||
      !s.dash_music_process_calls.empty() ||
      s.dash_title_reads.empty() || !s.scopes.empty() || !s.direct_calls.empty() ||
      !s.imported_calls.empty() || !s.dash_initializations.empty() || !s.dash_video_calls.empty() ||
      !s.attachment_calls.empty() || !s.token_calls.empty()) return false;
  for (const auto& read : s.dash_title_reads) {
    if (!read->post_birth_failure_retained_only || !read->original_bridge_returned ||
        !read->ordinal.ordinal_returned || !read->ordinal.reference_released ||
        !read->capture || !read->backing || !read->backing->current() || read->backend ||
        read->cancel_frame || read->cursor->active != 1) return false;
  }
  for (const auto& [serial, cursor] : s.cursors) {
    if (cursor->cleanup_running || cursor->uncertain || !cursor->factory_returned) return false;
    const auto outstanding = static_cast<uint32_t>(std::count_if(
        s.dash_title_reads.begin(), s.dash_title_reads.end(),
        [&](const auto& read) { return read->cursor == cursor; }));
    if (cursor->active != outstanding) return false;
    if (outstanding) {
      if (outstanding != 1 || !cursor->selected || !cursor->insertion ||
          !cursor->insertion->actual_reference_held_) return false;
    } else if ((!cursor->selected || !cursor->body_free_returned) && !cursor->deferred_until_stopped) {
      return false;
    }
  }
  return true;
} catch (...) { return false; }

bool NativeMediaService::RetireAfterActualKernelStop() noexcept try {
  // Only NativeSystemUiService calls this after the verified joined
  // bootstrap/CPU/I/O and backend-stop boundary. Retained eligibility is not
  // stand-alone authority to reclaim a still-running guest allocation.
  if(XThread::IsInThread() || global_critical_region::is_held_by_current_thread() ||
     (!Drained() && !RetainedForActualKernelStop()))return false;
  auto& s=*state_;std::map<uint64_t,std::shared_ptr<State::Cursor>> snapshot,retired;
  std::vector<std::shared_ptr<DashTitleRead>> retained_reads;
  {
    std::lock_guard lock(s.mutex);if(s.retired)return true;
    s.ingress_closed=true;snapshot=s.cursors;
  }
  for(const auto& [serial,cursor]:snapshot)
    if(cursor->insertion && !xboxkrnl::NativeMediaCountedBodyAccess::RetireAfterStoppedKernel(*cursor->insertion))return false;
  {
    std::lock_guard lock(s.mutex);s.retired=true;retired.swap(s.cursors);
    retained_reads.swap(s.dash_title_reads);
    s.stock_video_pending.reset();
    s.stock_video_player.reset();
    s.stock_video_scenes.clear();
    s.tokens.clear();s.attachments.clear();s.pending_storage_attachments.clear();
  }
  // This is only withdrawal of host captures after actual Kernel stop.
  // The native packet and its remaining Task memory belong to that stopped
  // Kernel heap. No Dereference, Close or native/synthetic Free is issued.
  for (const auto& read : retained_reads) NativeXmsgProvenance::Release(read->capture);
  retained_reads.clear();
  for(const auto& [serial,cursor]:retired) {
    // Guest ownership is discarded with the actually stopped Kernel memory;
    // no Dereference/PPC, synthetic7001E or false native-free claim occurs.
    cursor->source_use.reset();cursor->selected_attachment.reset();cursor->output_backing.reset();
    if(cursor->scratch){s.kernel->memory()->SystemHeapFree(cursor->scratch);cursor->scratch=0;}
  }
  s.storage.reset();s.root_code.reset();s.resident_domain={};s.config={};s.kernel=nullptr;
  return true;
} catch(...) {return false;}
} // namespace xe::kernel
