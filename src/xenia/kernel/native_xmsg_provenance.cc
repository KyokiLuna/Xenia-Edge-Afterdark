/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_xmsg_provenance.h"
#include "xenia/kernel/native_xmsg_provenance_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <utility>

#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/mutex.h"
#include "xenia/base/utf8.h"
#include "xenia/cpu/guest_call_abi.h"
#include "xenia/cpu/export_resolver.h"
#include "xenia/emulator.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/guest_runtime_call_executor.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/native_import_domain.h"
#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_media_service.h"
#include "xenia/kernel/native_system_allocation_authority.h"
#include "xenia/kernel/native_system_ui_startup.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/native_wait_snapshot.h"
#include "xenia/kernel/xthread.h"
#include "xenia/memory.h"

namespace xe::kernel {
namespace {
using Frame=NativeXmsgProvenance::FrameFact;
using Root=NativeXmsgProvenance::RootFact;
using Module=NativeXmsgProvenance::ModuleFact;
using Form=NativeXmsgProvenance::ProducerForm;
using MusicTransport = NativeMediaDashMusicTransport;
constexpr uint32_t kRequest=0x816A3128, kRequestEx=0x816A31C8,
    kStartWrapper=0x816A2F80,kStart=0x816A2CF0,kCopy=0x816A2A48,
    kInProcess=0x816A2F88,kInvoke=0x816A29C0,kCallback=0x816A2C80,
    kSchedule=0x816BA440,kInline=0x816B9D68,kAllocate=0x816B9A18,
    kFree=0x816E6AB0,kEnvelopeBytes=0x1C;
constexpr uint32_t kIdentityServiceProducer=0x81830878,kIdentityServiceAccept=0x818CD588,
    kIdentityServiceComplete=0x816A2588,kIdentityServiceCancel=0x816A26F8;
constexpr uint32_t kFlashSourceList = NativeXmsgProvenance::kDashImportCaller;
constexpr uint32_t kFlashSourceListCall = NativeXmsgProvenance::kDashImportInstruction;
constexpr uint32_t kFlashSourceListBranch = NativeXmsgProvenance::kDashImportInstructionWord;
constexpr uint32_t kFlashXmsgImport = NativeXmsgProvenance::kDashImportThunk;
constexpr uint32_t kHostGuestCallReturn = 0xBCBCBCBC;
constexpr size_t kCaptureLimit=128,kProviderDepthLimit=256;
constexpr uint32_t kCopyBudgetLimit=1024*1024;
struct Code {uint32_t address,bytes;const char* hash;};
// Complete selected original bodies, not guessed callback allowlists. The
// eight-byte direct Start leaf is its actual tail wrapper, not a new frame.
using VideoStart = NativeMediaDashVideoStart;
constexpr uint32_t kVideoPrivateWait = 0x816A2898;
constexpr Code kVideoStartCode[]={
 {kVideoPrivateWait,0x90,"ff635319bb88d7c6818d50721d16104ea3cd2349909dbddc457818210d71669b"},
 {VideoStart::kTlsStore,0x18,"ad7a2b1528e3b330c957f7692054933abcb4f0315a826aef61046cdcb1bbee0d"},
};
constexpr Code kCode[]={
 {kIdentityServiceProducer,352,"2d25796d52b308dec369b0f1e2de415d0688950364c1cfc3cbcd042118ab230e"},
 {kIdentityServiceAccept,252,"c8980e538f08e68fb8a1202e4e3b447d01388d885abb38d83dc3e06ecc096361"},
 {kIdentityServiceComplete,364,"cb8e83d7817263c223f0ac9719175540bbd78746a39ce1b5a38221550bf953d1"},
 {kIdentityServiceCancel,352,"b1af64f353766148e34db02ed938743371561d2ff3d694bb5a8209e5c205051a"},
 {kRequest,160,"eff55fae08849d9f77335f79e43d95faf1c060280b9eeecdef31e403661469e0"},
 {kRequestEx,192,"b5050cffde4ee93439285e1ffbd59772e0b93ccb760f6ca08819e76f80d48f9a"},
 {kStartWrapper,8,"63324809f1fc1f0af90fe10acf82eb80b80f5852144749f4a1341a5a4890a292"},
 {kStart,656,"e00dfeaa77f3f52c68a5f89f5bea3f6a259c38f2fb3e15ae02f922803f75339a"},
 {kCopy,128,"7ebaa0f5422b037352ac5cfb6a5bd2a3954d4e6fdc3901d5e00a9f0d3c4f053d"},
 {kInProcess,108,"54aa9344cb2e1d5b8b6999a513a4356308f1b87452aefe73d1ad574b4b2b3e74"},
 {kInvoke,136,"c2eba3f74a1f3c6c838caf8c35345c5dd68f63e3bb20335c06dad73dcaf8c1ce"},
 {0x816A2B90,116,"3dfc6fc1d67c11edbebfa7dbcf4a547ac510bb742d6c567fc6ef5a00d70b0bf8"},
 {0x816A2C08,120,"ad5b30fd51636ad75b859557d4057f0d258be540077f7a632938a7cd3898baae"},
 {kCallback,108,"21da95341366e83781ab2e46696f0c04afa43d71ae7c11f91dc8e108d1b1db94"},
 {kFree,96,"cd4506be3ef237ff9fa71650947f227043d3e76d06559fea0ed12f6693a78149"},
};
constexpr uint32_t kDashStartCopyReturned = 0x816A2D30;
constexpr uint32_t kDashStartAppNotFound = 0x816A2F6C;
constexpr uint32_t kDashStartEventCreated = 0x816A2DA8;
constexpr uint32_t kDashStartPending = 0x816A2E84;
constexpr uint32_t kDashStartScheduleReturned = 0x816A2EC8;
constexpr uint32_t kDashStartWaitReturned = 0x816A2F10;
constexpr uint32_t kDashStartFailureRefsReleased = 0x816A2F28;
constexpr uint32_t kDashStartCloseReturned = 0x816A2F4C;
constexpr uint32_t kDashStartFreeReturned = 0x816A2F68;
constexpr uint32_t kDashStartRestore = 0x816A2F7C;
constexpr uint32_t kDashCompletePublished = 0x816A2634;
constexpr uint32_t kDashCompleteSignalReturned = 0x816A2694;
constexpr uint32_t kDashCompleteEventReleaseReturned = 0x816A269C;
constexpr uint32_t kDashCompleteClose = 0x816A26DC;
constexpr uint32_t kDashCompleteCloseReturned = 0x816A26E0;
constexpr uint32_t kDashCompleteFreeReturned = 0x816A26E8;
constexpr uint32_t kTitleStartPendingStored = 0x816A2E88;
constexpr uint32_t kTitleStartFailureStatusStored = 0x816A2F38;
constexpr uint32_t kTitleStartFree = 0x816A2F64;
constexpr uint32_t kTitleCompleteTaskExchange = 0x816A26D0;
constexpr uint32_t kTitleCompleteFree = 0x816A26E4;
constexpr uint32_t kTitleWorkerCreate = 0x816B9748;
constexpr uint32_t kTitleWorkerCreateCall = 0x816B97C0;
constexpr uint32_t kTitleWorkerCreateReturn = 0x816B97C4;
constexpr Code kTitleWorkerCreateCode{
    kTitleWorkerCreate, 324, "72506e54e11ba77d38d3d634f5bc97027478f88a6f76a8891565aa5941e8702b"};
constexpr Code kMusicProcessCode{MusicTransport::kProcessCall, 0x12C,
    "ba25abae13eded052f59a02e329eba7add73e847ea975cc67b2eeac809fd9754"};
// The original callback returns to common Task (already instrumented).
// Other pinned cuts deliberately use the known post-BL return instruction.
constexpr std::array<NativeXmsgProvenance::InstructionSite,
    NativeXmsgProvenance::kDashTerminalSiteCount> kDashCuts{{
 {kStart,kDashStartCopyReturned,0x7C7C1B79},
 {kStart,kDashStartAppNotFound,0x3F808007},
 {kStart,kDashStartEventCreated,0x2C030000},
 {kStart,kDashStartPending,0x917B0000},
 {kStart,kDashStartScheduleReturned,0x7C7C1B78},
 {kStart,kDashStartWaitReturned,0x80610078},
 {kStart,kDashStartFailureRefsReleased,0x2F1C0000},
 {kStart,kDashStartCloseReturned,0x2F1C0000},
 {kStart,kDashStartFreeReturned,0x4800000C},
 {kStart,kDashStartRestore,0x4808A48C},
 {kIdentityServiceComplete,kDashCompletePublished,0x419A00B4},
 {kIdentityServiceComplete,kDashCompleteSignalReturned,0x807F0010},
 {kIdentityServiceComplete,kDashCompleteEventReleaseReturned,0x815F0018},
 {kIdentityServiceComplete,kDashCompleteClose,0x480154A5},
 {kIdentityServiceComplete,kDashCompleteCloseReturned,0x7FE3FB78},
 {kIdentityServiceComplete,kDashCompleteFreeReturned,0x7F03C378},
 {kStart,VideoStart::kTlsStoreReturned,0x48000010},
 {kStart,kTitleStartPendingStored,0x483CF44D},
 {kStart,kTitleStartFailureStatusStored,0x39610060},
 {kStart,kTitleStartFree,0x48043B4D},
 {kIdentityServiceComplete,kTitleCompleteTaskExchange,0x7D234B78},
 {kIdentityServiceComplete,kTitleCompleteFree,0x480443CD},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kRetryContextEmpty,0x419A00C4},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kClaimContext,0x815F0018},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kTakeTask,0x7D3D4B78},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kRestoreContext,0x2B1D0000},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kCancelTask,0x48017E59},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kCancelTask+4,0x2F1B0000},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kWaitTask,0x48017E51},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kWaitTask+4,0x7FA3EB78},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kCloseTask,0x48015369},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kCloseTask+4,0x483CFAA9},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kInitialContextEmpty,0x7F83E378},
 {kIdentityServiceCancel,NativeMediaTitleReadCancel::kStatusSettled,0x38600000},
 {kTitleWorkerCreate,kTitleWorkerCreateCall,0x483B8B55},
 {kTitleWorkerCreate,kTitleWorkerCreateReturn,0x3D608000},
}};

constexpr std::array<NativeXmsgProvenance::InstructionSite,1> kSites{{
 {kInvoke,0x816A2A1C,0x7D6903A6}
}};
std::mutex registry_mutex;
// An exact live imported record can cross native SYSTEM workers. Keep the
// common terminal cuts cheap when no such record is owned anywhere.
std::atomic<size_t> active_dash_imports{0};
std::map<KernelState*,std::weak_ptr<NativeXmsgProvenance>> registry;
std::optional<uint32_t> Dword(uint64_t raw) noexcept {
 const auto low=uint32_t(raw);
 if(raw==low || raw==uint64_t(int64_t(int32_t(low))))return low;
 return {};
}
std::optional<uint32_t> Word(Memory& memory,uint32_t address) {
 std::array<uint8_t,4> bytes;
 if(!internal::ReadNativeWaitSnapshot(memory,address,bytes))return {};
 return xe::load_and_swap<uint32_t>(bytes.data());
}
uint32_t Value(std::span<const uint8_t> bytes,size_t offset) {
 return xe::load_and_swap<uint32_t>(bytes.data()+offset);
}
bool SameThread(const Frame& a,const Frame& b) noexcept {
 return a.thread==b.thread && a.pcr==b.pcr;
}
bool EnteredFrom(const Frame& entered,const Frame& parent,uint32_t instruction,
                 uint32_t depth) noexcept {
 return SameThread(entered,parent) && parent.sp>=depth &&
     entered.sp==parent.sp-depth && entered.lr==instruction+4;
}
std::optional<Frame> Actual(KernelState& kernel,cpu::ppc::PPCContext& c,
                            uint32_t function) {
 auto* thread=XThread::IsInThread()?XThread::GetCurrentThread():nullptr;
 const auto sp=Dword(c.r[1]),lr=Dword(c.lr),pcr=Dword(c.r[13]);
 if(!thread || !XThread::IsInThread(thread) || thread->kernel_state()!=&kernel ||
    c.kernel_state!=&kernel || c.processor!=kernel.processor() ||
    c.thread_state!=thread->thread_state() || c.thread_state->context()!=&c ||
    !sp || *sp<0x200 || (*sp&15) || !lr || *lr<4 || (*lr&3) ||
    !pcr || *pcr!=thread->pcr_ptr())return {};
 const auto process=thread->native_frame_thread_identity().process_type;
 if(process!=X_PROCTYPE_TITLE && process!=X_PROCTYPE_SYSTEM)return {};
 return Frame{thread->thread_id(),*pcr,*sp,*lr,function};
}
bool SameExecution(const NativeProfileIdentityOwner::TaskExecutionObservation& a,
                   const NativeProfileIdentityOwner::TaskExecutionObservation& b) {
 return a.kernel==b.kernel && a.domain==b.domain && a.root_generation==b.root_generation &&
  a.birth_generation==b.birth_generation && a.invocation==b.invocation &&
  a.module_generation==b.module_generation && a.task==b.task && a.thread==b.thread &&
  a.pcr==b.pcr && a.dispatcher_sp==b.dispatcher_sp && a.body_sp==b.body_sp &&
  a.callback==b.callback && a.argument==b.argument && a.module==b.module && a.callback_lr==b.callback_lr;
}
bool Hash(std::span<const uint8_t> bytes,const char* expected) {
 if(!expected || std::char_traits<char>::length(expected)!=64)return false;
 std::array<uint8_t,32> digest{};
 if(mbedtls_sha256(bytes.data(),bytes.size(),digest.data(),0))return false;
 constexpr char hex[]="0123456789abcdef";
 for(size_t n=0;n<digest.size();++n)
  if(expected[n*2]!=hex[digest[n]>>4] || expected[n*2+1]!=hex[digest[n]&15])return false;
 return true;
}
object_ref<UserModule> CurrentFlashImportTitle(cpu::ppc::PPCContext& c,
    uint64_t& generation, bool stopping_allowed = false) {
  auto* kernel = c.kernel_state;
  auto* thread = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
  if (!kernel || !thread || thread->kernel_state() != kernel ||
      thread->native_frame_thread_identity().process_type != X_PROCTYPE_TITLE) return {};
  auto* emulator = kernel->emulator();
  if (!emulator || !emulator->OwnsTitleExecution(kernel)) return {};
  auto title = kernel->GetExecutableModule();
  const auto active = emulator->title_execution_state().snapshot();
  if (!title || !title->xex_module() || !title->hmodule_ptr() || !title->load_generation() ||
      !active.generation || active.hmodule != title->hmodule_ptr() ||
      (active.phase != TitleExecutionState::Phase::kRunning &&
       !(stopping_allowed && active.phase == TitleExecutionState::Phase::kStopping))) return {};
  generation = active.generation;
  return title;
}

bool FlashCodeMapped(KernelState& kernel, cpu::XexModule& module, uint32_t at) {
  xex2_section_type type;
  return kernel.processor()->LookupModule(at) == &module && module.GetPageSectionType(at, &type) &&
      type == XEX_SECTION_CODE && module.TranslateCode(at) == kernel.memory()->TranslateVirtual<const uint8_t*>(at);
}

bool FlashWrapperCodeCurrent(KernelState& kernel, UserModule& title) {
  std::array<uint8_t, 0x84> bytes;
  auto& module = *title.xex_module();
  auto read = global_critical_region::AcquireDirect();
  if (!FlashCodeMapped(kernel, module, kFlashSourceList) ||
      !FlashCodeMapped(kernel, module, kFlashSourceList + uint32_t(bytes.size()) - 4) ||
      !internal::ReadNativeWaitSnapshot(*kernel.memory(), kFlashSourceList, bytes)) return false;
  return Value(bytes, kFlashSourceListCall - kFlashSourceList) == kFlashSourceListBranch &&
      Hash(bytes, "49abd47acc0f965fbd300af74d6c15fc6f14db79e2dc4a0433bb0432f723203c");
}

bool FlashCodeMatches(KernelState& kernel, cpu::XexModule& module, uint32_t address,
                      std::span<uint8_t> bytes, const char* digest) {
  for (size_t offset = 0; offset < bytes.size(); offset += 4) {
    if (!FlashCodeMapped(kernel, module, address + uint32_t(offset))) return false;
  }
  for (size_t offset = 0; offset < bytes.size(); offset += 0x100) {
    const auto chunk = bytes.subspan(offset, std::min<size_t>(0x100, bytes.size() - offset));
    if (!internal::ReadNativeWaitSnapshot(*kernel.memory(), address + uint32_t(offset),
                                          chunk)) return false;
  }
  return Hash(bytes, digest);
}

template <size_t N>
bool FlashMusicLinkCurrent(KernelState& kernel, cpu::XexModule& module,
    const NativeMediaDashMusicQuery::Link& link, const char* digest) {
  auto read = global_critical_region::AcquireDirect();
  std::array<uint8_t, N> bytes{};
  return FlashCodeMatches(kernel, module, link.function, bytes, digest) &&
         Value(bytes, link.instruction - link.function) == link.word;
}

constexpr char kFlashPlaybackReadAndCancelCode[] =
    "0ed1b7ee2564ca1cb6026b5b48dc6d8f7bbc1bf1efbd66682142742e4e8e4bc4";

bool FlashTitleReadCodeCurrent(KernelState& kernel, UserModule& title, bool video_owner,
                               bool music_playback) {
  using Owner = NativeXmsgProvenance;
  auto read = global_critical_region::AcquireDirect();
  auto& module = *title.xex_module();
  std::array<uint8_t, 0x2B0> caller{};
  std::array<uint8_t, 0x18> wrapper{};
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const Video::Link picture{Owner::kDashTitleReadCaller, Owner::kDashTitleReadCall,
                            Owner::kDashTitleReadCallWord, Owner::kDashTitleReadWrapper};
  const auto& link = music_playback ? Music::kPlaybackRead : video_owner ? Video::kPublicRead : picture;
  const auto caller_start = link.function;
  const auto call = link.instruction;
  const auto window = std::span(caller).first(music_playback ? 0x12C : video_owner ? 0x1A8 : caller.size());
  const auto digest = music_playback ? kFlashPlaybackReadAndCancelCode : video_owner
      ? "fccd719e8e0a88c3993f9bf05f23f34f8ccd80ac1cf9214dd7982ebe9e9755e8"
      : "07bfad255278fc5bcbe08cb2402107d4bdb1f17fd27b6d4ca48d22d5d81f0236";
  return FlashCodeMatches(kernel, module, caller_start, window, digest) &&
         FlashCodeMatches(kernel, module, Owner::kDashTitleReadWrapper, wrapper,
                 "a228384913d72e51acb003e36bef5099108f5105d6660875bb6d05771175a7d2") &&
         Owner::IsDashTitleReadLink(caller_start, call, Value(window, call - caller_start),
                                    Owner::kDashTitleReadWrapper) &&
         Owner::IsDashTitleReadTail(Owner::kDashTitleReadWrapper, Owner::kDashTitleReadTail,
             Value(wrapper, Owner::kDashTitleReadTail - Owner::kDashTitleReadWrapper),
             Owner::kDashTitleReadThunk);
}

bool FlashTitleCancelCodeCurrent(KernelState& kernel, UserModule& title, bool video_owner,
                                 const NativeMediaDashMusicQuery::Link* playback) {
  using Owner = NativeXmsgProvenance;
  auto read = global_critical_region::AcquireDirect();
  auto& module = *title.xex_module();
  std::array<uint8_t, 0x12C> caller{};
  std::array<uint8_t, 0x28> wrapper{};
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const Video::Link picture{Owner::kDashTitleCancelCaller, Owner::kDashTitleCancelCall,
                            Owner::kDashTitleCancelCallWord, Owner::kDashTitleCancelWrapper};
  const auto& link = playback ? *playback : video_owner ? Video::kPublicCancel : picture;
  const auto caller_start = link.function;
  const auto call = link.instruction;
  const bool failure_cancel = playback == &Music::kPlaybackCancel;
  const auto window = std::span(caller).first(playback ? (failure_cancel ? 0x12C : 0x5C) :
                                              video_owner ? 0x74 : 0x108);
  const auto digest = playback
      ? (failure_cancel ? kFlashPlaybackReadAndCancelCode :
          "6278aef472da3dfd0396f1a79e050c0ea787fb994db488142fa288a84fdb302d")
      : video_owner
      ? "4fc54af3c1572d74fc9c6f013fa4e3d40ce799294b22454193c8a9dd6a786ac6"
      : "9836144786710fcc868a111abc0b7334cd0400f6c813394933f66eb07eb96a3a";
  return FlashCodeMatches(kernel, module, caller_start, window, digest) &&
         FlashCodeMatches(kernel, module, Owner::kDashTitleCancelWrapper, wrapper,
             "8bc71469fbe6418481790bd4d56b84e062d705680df93e8feff16aa4113d477b") &&
         Owner::IsDashTitleCancelCall(caller_start, call, Value(window, call - caller_start),
                                      Owner::kDashTitleCancelWrapper) &&
         Owner::IsDashTitleCancelLink(Owner::kDashTitleCancelWrapper, Owner::kDashTitleCancelLink,
             Value(wrapper, Owner::kDashTitleCancelLink - Owner::kDashTitleCancelWrapper),
             Owner::kDashTitleCancelThunk);
}

bool DashTitleMediaStartArguments(Memory& memory, const cpu::ppc::PPCContext& context,
                                  uint32_t ordinal_sp, uint32_t start_lr,
                                  const NativeMediaTitleReadRequest& request) {
  std::array<uint32_t, 6> args{};
  for (size_t i = 0; i < args.size(); ++i) {
    const auto word = Dword(context.r[i + 3]);
    if (!word) return false;
    args[i] = *word;
  }
  if (ordinal_sp < NativeMediaTitleReadOrdinal::kDepth) return false;
  const auto sp = ordinal_sp - NativeMediaTitleReadOrdinal::kDepth;
  std::array<uint8_t, 0x28> bytes{};
  if (!internal::ReadNativeWaitSnapshot(memory, sp + 0x58, bytes)) return false;
  const std::array<uint32_t, 2> options{Value(bytes, 0), Value(bytes, 4)};
  return request.MatchesStart(ordinal_sp, start_lr, args, options, std::span(bytes).subspan(8));
}

std::optional<std::array<uint32_t, 5>> DashVideoArguments(
    Memory& memory, const cpu::ppc::PPCContext& context, Frame caller,
    std::span<const uint32_t, 6> args) {
  if (!VideoStart::Fits(caller.sp, VideoStart::kCallerDepth +
                                 VideoStart::kPayload + VideoStart::kResultBytes)) return {};
  std::array<uint8_t, 8> options{};
  std::array<uint8_t, VideoStart::kPayloadBytes> payload{};
  const auto descriptor = Dword(context.r[31]);
  if (!descriptor || !VideoStart::Fits(*descriptor, VideoStart::kDescriptorBytes) ||
      !internal::ReadNativeWaitSnapshot(memory, caller.sp + VideoStart::kOptions, options) ||
      !internal::ReadNativeWaitSnapshot(memory, caller.sp + VideoStart::kPayload, payload) ||
      !VideoStart::MatchesArguments(caller.sp, args,
          std::array{Value(options, 0), Value(options, 4)})) return {};
  std::array<uint32_t, 5> words{};
  for (size_t i = 0; i < words.size(); ++i) words[i] = Value(payload, i * 4);
  const auto parent_return = Word(memory, caller.sp + VideoStart::kSavedParentLr);
  const auto filter = Word(memory, caller.sp + VideoStart::kCallerDepth + 0x50);
  const auto flags = Word(memory, *descriptor + 0x28C);
  if (!parent_return || !filter || !flags ||
      !VideoStart::MatchesPayload(caller.sp, *parent_return, *descriptor, *flags,
                                  *filter, words)) return {};
  return words;
}

bool DashImportArguments(cpu::ppc::PPCContext& c, Frame frame) {
  return frame.sp <= UINT32_MAX - 0x64 && Dword(c.r[3]) == std::optional(0xFAu) &&
      Dword(c.r[4]) == std::optional(0x7002Bu) && Dword(c.r[5]) == std::optional(0u) &&
      Dword(c.r[6]) == std::optional(frame.sp + 0x50) && Dword(c.r[7]) == std::optional(0x14u);
}

bool MappedFlashExtern(KernelState& kernel, UserModule& title,
                       const cpu::GuestFunction& actual_extern,
                       uint16_t ordinal = 0x1F7,
                       uint32_t thunk_address = kFlashXmsgImport) {
  auto& module = *title.xex_module();
  const auto* expected = kernel.processor()->export_resolver()->GetExportByOrdinal("xam.xex", ordinal);
  if (!expected || expected->get_type() != cpu::Export::Type::kFunction ||
      actual_extern.module() != &module ||
      actual_extern.behavior() != cpu::Function::Behavior::kExtern || !actual_extern.extern_handler() ||
      actual_extern.export_data() != expected ||
      actual_extern.extern_handler() != reinterpret_cast<cpu::GuestFunction::ExternHandler>(
          expected->function_data.trampoline)) return false;
  auto read = global_critical_region::AcquireDirect();
  if (actual_extern.address() != thunk_address ||
      module.LookupSymbol(thunk_address, false) != &actual_extern ||
      !FlashCodeMapped(kernel, module, thunk_address) ||
      !FlashCodeMapped(kernel, module, thunk_address + 12)) return false;
  const auto& libraries = *module.import_libraries();
  bool found = false;
  for (const auto& library : libraries) {
    if (!utf8::equal_case(library.name, "xam")) continue;
    for (const auto& entry : library.imports) {
      if (entry.ordinal != ordinal || entry.thunk_address != thunk_address) continue;
      if (found) return false;
      found = true;
    }
  }
  std::array<uint8_t, 16> thunk;
  return found && internal::ReadNativeWaitSnapshot(*kernel.memory(), thunk_address, thunk) &&
      Value(thunk, 0) == 0x44000042 && Value(thunk, 4) == 0x4E800020 &&
      Value(thunk, 8) == 0x60000000 && Value(thunk, 12) == 0x60000000;
}
}  // namespace

NativeXmsgProvenance::State::State(Config value):config(std::move(value)),
    kernel(config.catalog->calls()->kernel()),
    root{config.allocation->owner().kernel_epoch,config.domain->id(),config.domain->root().generation}{}
NativeXmsgProvenance::State::~State() {
  // The last shared State owner has gone. This is host retirement of
  // observations, so no notice can establish a native result.
  TerminalNotices notices;
  for (const auto& weak : records) {
    if (const auto record = weak.lock()) CloseAvailability(*record, notices);
  }
  DeliverTerminalNotices(std::move(notices));
}

void NativeXmsgProvenance::State::CloseDispatch(
    Record& record, TerminalNotices& notices) noexcept {
  record.facts_available.store(false, std::memory_order_release);
  if (record.terminal_notice) {
    record.terminal_notice->next = std::move(notices);
    notices = std::move(record.terminal_notice);
  }
}

void NativeXmsgProvenance::State::CloseAvailability(
    Record& record, TerminalNotices& notices) noexcept {
  CloseDispatch(record, notices);
  record.identity_envelope_available.store(false, std::memory_order_release);
}

void NativeXmsgProvenance::State::ObserveStartReturn(
    Record& record, std::optional<uint32_t> status,
    TerminalNotices& notices) noexcept {
  record.start_returned = true;
  // 17559 Start checks the exact Copy return at 816A2D30. A negative
  // result branches at 816A2D34 to the own-return, before envelope setup or
  // dispatch. Requiring the exact same returned HRESULT distinguishes this
  // path from a later provider or scheduling failure.
  if (status && record.copy_failure_status == status && record.copy_entered &&
      record.copy_returned && !record.copy_serial && !record.envelope &&
      !record.inprocess_entered && !record.schedule_entered &&
      !record.callback_entered) {
    Invalidate(record, notices);
  }
}

void NativeXmsgProvenance::State::DeliverTerminalNotices(
    TerminalNotices pending) noexcept {
  while (pending) {
    auto notice = std::move(pending);
    pending = std::move(notice->next);
    try {
      notice->notify();
    } catch (...) {
      // Notification failure has no authority over the native operation.
    }
  }
}

NativeXmsgProvenance::State::TerminalHookExit::~TerminalHookExit() {
  if (!entered) return;
  // Keep the original hook's rundown borrow until its own handoff ends.
  State::DeliverTerminalNotices(std::move(notices));
  std::lock_guard lock(state.mutex);
  state.LeaveHookLocked();
}
bool NativeXmsgProvenance::State::CodeCurrent(uint32_t at) const {
  const auto original=std::find_if(std::begin(kCode),std::end(kCode),[&](const Code& c){return c.address==at;});
  const auto* found = original != std::end(kCode) ? original :
      at == kTitleWorkerCreate && kDashTitleReadOwnsRetirement ? &kTitleWorkerCreateCode : nullptr;
  if (!found && at == MusicTransport::kProcessCall && kDashTitleReadOwnsRetirement)
    found = &kMusicProcessCode;
  if (!found && kDashTitleReadOwnsRetirement) {
    const auto video = std::find_if(std::begin(kVideoStartCode), std::end(kVideoStartCode),
                                    [at](const Code& code) { return code.address == at; });
    if (video != std::end(kVideoStartCode)) found = video;
  }
  if(!found || !kernel || !config.catalog || !config.domain || !config.domain->active() ||
     !config.allocation || !config.allocation->MatchesDomain(config.domain))return false;
  const auto calls=config.catalog->calls();const auto module=calls?calls->module():nullptr;
  if(!module || !module->xex_module() || !module->native_import_ready() ||
     calls->load_generation()!=root.generation || module->load_generation()!=root.generation ||
     config.domain->root()!=NativeImportDomain::Member{module->hmodule_ptr(),root.generation})return false;
  auto read=global_critical_region::AcquireDirect();auto& memory=*kernel->memory();
  if(memory.QueryRangeAccess(at,found->bytes)==memory::PageAccess::kNoAccess)return false;
  for(uint32_t n=0;n<found->bytes;n+=4){xex2_section_type type;
   if(kernel->GetUserModuleForAddress(at+n).get()!=module.get() ||
      kernel->processor()->LookupModule(at+n)!=module->xex_module() ||
      !module->xex_module()->GetPageSectionType(at+n,&type) || type!=XEX_SECTION_CODE ||
      module->xex_module()->TranslateCode(at+n)!=memory.TranslateVirtual<const uint8_t*>(at+n))return false;
  }
  return Hash({memory.TranslateVirtual<const uint8_t*>(at),found->bytes},found->hash);
 }
std::optional<Module> NativeXmsgProvenance::State::ModuleAt(uint32_t at,bool require_domain) const {
  if(at<4 || (at&3))return {};
  auto read=global_critical_region::AcquireDirect();const auto module=kernel->GetUserModuleForAddress(at);
  xex2_section_type type;
  if(!module || !module->xex_module() || !module->load_generation() ||
     (require_domain && !config.domain->Contains({module->hmodule_ptr(),module->load_generation()})) ||
     kernel->processor()->LookupModule(at)!=module->xex_module() ||
     !module->xex_module()->GetPageSectionType(at,&type) || type!=XEX_SECTION_CODE ||
     module->xex_module()->TranslateCode(at)!=kernel->memory()->TranslateVirtual<const uint8_t*>(at))return {};
  return Module{module->hmodule_ptr(),module->load_generation()};
 }
void NativeXmsgProvenance::State::Prune() {
  records.erase(std::remove_if(records.begin(),records.end(),[](const auto& r){return r.expired();}),records.end());
  // A historical fact owns values only. No source/File/module/native owner
  // can be destroyed by this metadata retirement under the mutex.
  providers.erase(std::remove_if(providers.begin(),providers.end(),[](const Provider& p){return p.returned;}),providers.end());
 }
NativeXmsgProvenance::State::Provider* NativeXmsgProvenance::State::Innermost(const Frame& frame,const void* actual_thread) {
  for(auto i=providers.rbegin();i!=providers.rend();++i)
   if(!i->returned && i->actual_thread==actual_thread && SameThread(i->frame,frame))return &*i;
  return nullptr;
 }
NativeXmsgProvenance::State::Provider* NativeXmsgProvenance::State::CurrentProvider(
    const Record& record,const Frame& frame,const void* actual_thread) {
 if(provider_overflow || !Live(record) || record.owner.lock().get()!=this)return nullptr;
 auto* current=Innermost(frame,actual_thread);
 if(!current || current->unavailable || current->record.lock().get()!=&record || !current->fact ||
    current->frame.sp<0x80 || frame.sp>current->frame.sp-0x80)return nullptr;
 return current;
}
bool NativeXmsgProvenance::State::PublicArguments(const Record& r,cpu::ppc::PPCContext& c,bool start_form) const {
  const auto& p=r.producer;
  return Dword(c.r[3])==std::optional(p.app) && Dword(c.r[4])==std::optional(p.message) &&
    Dword(c.r[start_form?6:5])==std::optional(p.argument) &&
    Dword(c.r[start_form?7:6])==std::optional(p.argument_bytes) &&
    Dword(c.r[start_form?5:7])==std::optional(p.overlap);
 }
bool NativeXmsgProvenance::State::Execution(const Record& r,const NativeProfileIdentityOwner::TaskExecutionObservation& x) const {
  const auto module=config.catalog->calls()->module();
  return x.kernel==root.kernel && x.domain==root.domain && x.root_generation==root.generation &&
   x.birth_generation && x.birth_generation==r.birth_generation && x.task==r.task &&
   x.callback==kCallback && x.argument==r.envelope && x.invocation &&
   x.module==module->hmodule_ptr() && x.module_generation==root.generation &&
   x.callback_lr==(r.delivery==Delivery::kQueuedTask?0x816B8B64u:0x816B7EA4u);
 }

std::shared_ptr<const std::vector<uint8_t>> NativeXmsgProvenance::State::ReadCopiedPayload(
    Memory& memory,uint32_t address,uint32_t size) {
 // The largest currently observed request is FE/20001 (0x268); FE/20012
 // and FE/20016 also exceed the wait-record default. Keep the actual packet
 // bound independent of the general capture budget.
 constexpr uint32_t kNativePacketLimit = 0x268;
 if(size>kNativePacketLimit || uint64_t(address)+size>uint64_t(UINT32_MAX)+1)return {};
 auto bytes=std::make_shared<std::vector<uint8_t>>(size);
 if(size && !internal::ReadNativeWaitSnapshot<kNativePacketLimit>(memory,address,*bytes))return {};
 return bytes; // Owned bytes only: no raw pointer/page/allocator pin escapes.
}
void NativeXmsgProvenance::State::Revoke(uint32_t pointer, TerminalNotices& notices) noexcept {
 if(!pointer)return;
 for(const auto& weak:records)if(const auto r=weak.lock();r && !r->released &&
     (pointer==r->envelope || pointer==r->task)){
  // Generic dispatch authority always ends, including on temporary Task
  // free. Only actual envelope free ends an already transferred FC envelope.
  if(pointer==r->envelope)r->identity_envelope_available.store(false,std::memory_order_release);
  r->revoked=true;CloseDispatch(*r, notices);++r->version;
 }
}
bool NativeXmsgProvenance::State::BindCopiedPayload(Record& r,uint64_t expected_version,
    bool success,bool valid,uint32_t envelope,uint32_t copied_argument,
    std::shared_ptr<const std::vector<uint8_t>> payload, TerminalNotices& notices,
    std::optional<uint32_t> failure_status) noexcept {
 if(!Live(r) || !r.copy_entered || r.version!=expected_version || r.copy_returned)return false;
 r.copy_returned=true;
 if(!valid || (success && (!envelope || (envelope&3) ||
     (r.identity_service_metadata_only ? (payload || r.producer.argument_bytes!=0x568) :
       (!payload || payload->size()!=r.producer.argument_bytes)) ||
     uint64_t(envelope)+kEnvelopeBytes+r.producer.argument_bytes>uint64_t(UINT32_MAX)+1 ||
     copied_argument!=(r.producer.argument?envelope+kEnvelopeBytes:0) ||
     !next_copy || next_copy==UINT64_MAX))){Invalidate(r, notices);return false;}
 if(success){r.copy_serial=next_copy++;r.envelope=envelope;r.copied_argument=copied_argument;
  r.copied_bytes=std::move(payload);
  if(r.identity_service_metadata_only)r.identity_envelope_available.store(true,std::memory_order_release);
 } else if (r.producer.app == 0xFB && failure_status &&
            static_cast<int32_t>(*failure_status) < 0) {
  r.copy_failure_status = failure_status;
 }
 ++r.version;return true;
}

bool NativeXmsgProvenance::State::TransferIdentityServiceEnvelope(Record& r,
    const IdentityServiceEnvelope& expected,Frame acceptance,uint32_t pending_request,uint32_t pending_overlap) noexcept {
 if(retired || !Live(r) || !r.identity_service_metadata_only || r.accepted_identity_service ||
    r.producer.root!=root || expected.root!=root || !r.capture || expected.capture!=r.capture ||
    !r.start_entered || r.start_returned || !r.copy_returned || !r.copy_serial || expected.copy!=r.copy_serial ||
    !r.callback_entered || r.callback_returned || !r.task || !r.birth_generation || !r.native_overlap ||
    expected.envelope!=r.envelope || expected.argument!=r.copied_argument || expected.overlap!=r.native_overlap ||
    expected.task!=r.task || expected.birth!=r.birth_generation || expected.origin!=r.birth_origin ||
    r.producer.app!=0xFC || r.producer.message!=0x58001 || r.producer.argument_bytes!=0x568 ||
    r.producer.overlap || !r.identity_envelope_available.load(std::memory_order_acquire) ||
    acceptance.function!=kIdentityServiceAccept || acceptance.lr!=0x818CDD2C ||
    !SameThread(acceptance,r.callback) || acceptance.sp>=r.callback.sp ||
    pending_request!=expected.argument || pending_overlap!=expected.overlap)return false;
 // BeginStop seals NEW ingress. This is the true return of an already entered
 // native request, whose completion ownership must survive until real free.
 r.identity_acceptance=acceptance;r.accepted_identity_service=expected;++r.version;return true;
}
std::optional<NativeXmsgProvenance::IdentityServiceEnvelope>
NativeXmsgProvenance::State::AcceptedIdentityServiceEnvelope(const Record& r) const noexcept {
 if(retired || r.released || r.unavailable || !r.identity_service_metadata_only ||
    r.owner.lock().get()!=this || !r.accepted_identity_service ||
    r.accepted_identity_service->root!=root || !r.identity_envelope_available.load(std::memory_order_acquire))return {};
 // A historical dispatch Task is deliberately not a Live admission source.
 // Only the earlier exact CD588 pending-pair handoff permits this getter.
 return r.accepted_identity_service;
}

void NativeXmsgProvenance::Capture::Record::CountDashLifetime() noexcept {
  if((!UsesPrivateWait() && !media_title_start) || dash_lifetime_counted)return;
  dash_lifetime_counted=true;
  active_dash_imports.fetch_add(1,std::memory_order_release);
}
NativeXmsgProvenance::Capture::Record::~Record() {
  if(dash_lifetime_counted)active_dash_imports.fetch_sub(1,std::memory_order_release);
}
bool NativeXmsgProvenance::HasActiveDashImport() noexcept {
  return active_dash_imports.load(std::memory_order_acquire)!=0;
}
NativeXmsgProvenance::NativeXmsgProvenance(std::shared_ptr<State> state)
    :state_(std::move(state)){}
std::shared_ptr<NativeXmsgProvenance> NativeXmsgProvenance::Lookup(KernelState* kernel) {
 if(!kernel)return {};
 std::lock_guard lock(registry_mutex);const auto found=registry.find(kernel);
 return found==registry.end()?nullptr:found->second.lock();
}
std::shared_ptr<NativeXmsgProvenance> NativeXmsgProvenance::CreateBeforeWorkers(
    Config config,std::string* error) {
 const auto fail=[&](const char* why)->std::shared_ptr<NativeXmsgProvenance>{if(error)*error=why;return {};};
 if(!config.catalog || !config.domain || !config.allocation)return fail("Missing actual XMsg root owners");
 if(bool(config.dash_import_dispatch)!=bool(config.dash_import_retire) ||
    bool(config.dash_video_dispatch)!=bool(config.dash_video_retire))
  return fail("Dash XMsg ingress and actual terminal owner must be supplied together");
 auto state=std::make_shared<State>(std::move(config));
 if(!state->kernel || !state->root.kernel || !state->root.domain || !state->root.generation)
  return fail("Missing actual XMsg root identity");
 for(const auto& code:kCode)if(!state->CodeCurrent(code.address))return fail("Original XMsg code differs from pinned17559 protocol");
 state->records.reserve(kCaptureLimit);state->providers.reserve(kProviderDepthLimit);
 auto owner=std::shared_ptr<NativeXmsgProvenance>(new NativeXmsgProvenance(state));
 {
  std::lock_guard lock(registry_mutex);auto& prior=registry[state->kernel];
  if(!prior.expired())return fail("XMsg provenance owner already installed");
  prior=owner;
 }
 if(error)error->clear();return owner;
}
bool NativeXmsgProvenance::HooksFunction(uint32_t at) noexcept {
 switch(at){
  case kRequest:case kRequestEx:case kStartWrapper:case kStart:case kCopy:
  case kInProcess:case 0x816A2B90:case 0x816A2C08:case kInvoke:case kCallback:case kSchedule:case kInline:
  case kAllocate:case kFree:case kIdentityServiceProducer:case kIdentityServiceAccept:
  case kIdentityServiceComplete:case kIdentityServiceCancel:return true;
  case MusicTransport::kProcessCall: return kDashTitleReadOwnsRetirement;
  default:return false;
 }
}
std::span<const NativeXmsgProvenance::InstructionSite>
NativeXmsgProvenance::InstructionSites() noexcept {return kSites;}

std::optional<NativeXmsgProvenance::Capture> NativeXmsgProvenance::Begin(
    void* raw,AuthenticatedProducer capsule) noexcept try {
 if(!raw)return {};
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 const auto owner=Lookup(c.kernel_state);if(!owner)return {};auto& s=*owner->state_;
 struct Exit{State& state;bool entered=false;~Exit(){if(entered){std::lock_guard lock(state.mutex);state.LeaveHookLocked();}}} exit{s};
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || s.stopping || !s.kernel || s.hooks==SIZE_MAX)return {};
  ++s.hooks;exit.entered=true;
 }
 const auto& p=capsule.fields_;
 const bool identity_service=bool(capsule.identity_service_);
 if(p.indexed_package && (identity_service || p.producer.function!=0x816E8D40 ||
    p.producer_instruction!=0x816E8D8C || p.wrapper!=kStartWrapper ||
    p.form!=Form::kDirectStart || p.app!=0xFE || p.message!=0x25002 ||
    p.argument_bytes!=16 || p.overlap || p.copied_bytes_budget!=16))return {};

 if(identity_service && (p.producer.function!=kIdentityServiceProducer || p.wrapper!=kStartWrapper ||
    p.form!=Form::kDirectStart || p.app!=0xFC || p.message!=0x58001 ||
    p.argument_bytes!=0x568 || p.overlap || p.copied_bytes_budget))return {};
 if(p.root!=s.root || (!identity_service && (!p.public_invocation.invocation ||
    !p.public_invocation.function || !p.public_invocation.module.hmodule ||
    !p.public_invocation.module.generation || !p.public_invocation.caller_module.hmodule ||
    !p.public_invocation.caller_module.generation)) || !p.producer_instruction ||
    p.producer_instruction<4 || (p.producer_instruction&3) || !p.producer.function ||
    (p.argument_bytes && !p.argument) ||
    (!identity_service && p.argument_bytes>p.copied_bytes_budget) || p.copied_bytes_budget>kCopyBudgetLimit ||
    (p.form==Form::kRequestWrapper && p.wrapper!=kRequest && p.wrapper!=kRequestEx) ||
    (p.form==Form::kDirectStart && p.wrapper!=kStartWrapper) ||
    (p.form!=Form::kRequestWrapper && p.form!=Form::kDirectStart))return {};
 const auto frame=Actual(*s.kernel,c,p.producer.function);
 if(!frame || *frame!=p.producer || (!identity_service && (!SameThread(p.public_invocation.frame,p.producer) ||
    p.public_invocation.frame.sp<p.producer.sp || p.public_invocation.frame.lr<4)) ||
    !s.CodeCurrent(p.wrapper))return {};
 const auto public_module=s.ModuleAt(p.public_invocation.function);
 const auto caller_module=s.ModuleAt(p.public_invocation.frame.lr-4,false);
 const auto producer_module=s.ModuleAt(p.producer_instruction);
 if((!identity_service && (public_module!=std::optional(p.public_invocation.module) ||
    caller_module!=std::optional(p.public_invocation.caller_module))) || !producer_module)return {};
 const auto branch=Word(*s.kernel->memory(),p.producer_instruction);
 if(!branch || (*branch&0xFC000003u)!=0x48000001u)return {};
 const int32_t displacement=int32_t((*branch&0x03FFFFFCu)<<6)>>6;
 if(p.producer_instruction+uint32_t(displacement)!=p.wrapper)return {};
 auto record=std::make_shared<Capture::Record>();record->producer=p;
 record->identity_service=capsule.identity_service_;record->identity_service_metadata_only=identity_service;
 record->producer_thread=XThread::GetCurrentThread();record->owner=owner->state_;
 if(!s.PublicArguments(*record,c,p.form==Form::kDirectStart))return {};
 {
  std::lock_guard lock(s.mutex);s.Prune();
  if(s.stopping || s.retired || s.records.size()>=kCaptureLimit || !s.next_capture ||
     s.next_capture==UINT64_MAX)return {};
  for(const auto& weak:s.records)if(const auto old=weak.lock();old && s.Live(*old) &&
      old->producer_thread==record->producer_thread && old->producer.producer==p.producer &&
      old->producer.producer_instruction==p.producer_instruction)return {};
  record->capture=s.next_capture++;s.records.push_back(record);
 }
 return Capture(std::move(record));
}catch(...){return {};}

bool NativeXmsgProvenance::State::ImportedWrapperFrame(const Record& r,
    const cpu::ppc::PPCContext& c, Frame frame, const void* thread) const noexcept {
  const auto& import = r.imported_start;
  return r.producer.form == Form::kImportedStart && import && !r.wrapper_entered &&
         Live(r) && r.producer.root == root && r.producer_thread == thread &&
         import->context == &c && import->cpu == c.thread_state &&
         SameThread(frame, import->hle) && import->hle.sp >= cpu::kGuestCallExecuteStackPadding &&
         frame.sp == import->hle.sp - cpu::kGuestCallExecuteStackPadding &&
         frame.lr == kHostGuestCallReturn && frame.function == kStartWrapper;
}

std::unique_ptr<NativeXmsgProvenance::DashImportBranch>
NativeXmsgProvenance::ObserveDashImportBranch(void* raw,
    const cpu::GuestFunction& caller, uint32_t instruction, uint32_t word) noexcept try {
  if (!raw || instruction != kFlashSourceListCall || word != kFlashSourceListBranch ||
      caller.address() != kFlashSourceList ||
      global_critical_region::is_held_by_current_thread()) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  auto* kernel = c.kernel_state;
  const auto owner = Lookup(kernel);
  if (!owner) return {};
  const auto frame = Actual(*kernel, c, kFlashSourceList);
  if (!frame || !DashImportArguments(c, *frame)) return {};
  auto* thread = XThread::GetCurrentThread();
  uint64_t foreground_generation = 0;
  const auto title = CurrentFlashImportTitle(c, foreground_generation);
  if (!title || caller.module() != title->xex_module() ||
      !FlashWrapperCodeCurrent(*kernel, *title)) return {};
  auto proof = std::unique_ptr<DashImportBranch>(new DashImportBranch);
  proof->root = owner->state_->root;
  proof->title = {title->hmodule_ptr(), title->load_generation()};
  proof->foreground_generation = foreground_generation;
  proof->branch = *frame;
  proof->context = &c;
  proof->thread = thread;
  proof->cpu = c.thread_state;
  return proof;
} catch (...) { return {}; }

std::optional<NativeXmsgProvenance::Capture>
NativeXmsgProvenance::BindDashImportStart(void* raw, const cpu::GuestFunction& actual_extern,
    std::unique_ptr<DashImportBranch> proof) noexcept try {
  if (!raw || !proof || proof->context != raw || actual_extern.address() != kFlashXmsgImport ||
      global_critical_region::is_held_by_current_thread()) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(c.kernel_state);
  if (!owner) return {};
  auto& s = *owner->state_;
  struct HookExit {
    State& state;
    ~HookExit() { std::lock_guard lock(state.mutex); state.LeaveHookLocked(); }
  };
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || s.stopping || !s.kernel || proof->root != s.root || s.hooks == SIZE_MAX) return {};
    ++s.hooks;
  }
  HookExit exit{s};
  const auto frame = Actual(*s.kernel, c, kFlashSourceList);
  if (!frame || frame->lr != kFlashSourceListCall + 4 || frame->sp != proof->branch.sp ||
      !SameThread(*frame, proof->branch) || c.thread_state != proof->cpu ||
      XThread::GetCurrentThread() != proof->thread || !DashImportArguments(c, *frame)) return {};
  uint64_t foreground_generation = 0;
  const auto title = CurrentFlashImportTitle(c, foreground_generation);
  if (!title || foreground_generation != proof->foreground_generation ||
      Module{title->hmodule_ptr(), title->load_generation()} != proof->title ||
      !MappedFlashExtern(*s.kernel, *title, actual_extern) || !s.CodeCurrent(kStartWrapper)) return {};
  auto record = std::make_shared<Capture::Record>();
  auto& p = record->producer;
  p.root = s.root;
  p.producer = *frame;
  p.producer_instruction = kFlashSourceListCall;
  p.wrapper = kStartWrapper;
  p.form = Form::kImportedStart;
  p.app = 0xFA;
  p.message = 0x7002B;
  p.argument = frame->sp + 0x50;
  p.argument_bytes = 0x14;
  p.copied_bytes_budget = 0x14;
  p.public_invocation = {0, proof->title, proof->title, kFlashSourceList,
                         kFlashSourceListCall, *frame};
  record->owner = owner->state_;
  record->producer_thread = proof->thread;
  record->imported_start = Capture::Record::ImportedStart{
      &c, c.thread_state, proof->title, foreground_generation, *frame};
  std::lock_guard lock(s.mutex);
  s.Prune();
  if (s.stopping || s.retired || s.records.size() >= kCaptureLimit || !s.next_capture ||
      s.next_capture == UINT64_MAX) return {};
  for (const auto& weak : s.records) if (const auto old = weak.lock(); old && s.Live(*old) &&
      old->producer_thread == record->producer_thread && old->producer.producer == *frame &&
      old->producer.producer_instruction == kFlashSourceListCall) return {};
  record->capture = s.next_capture++;
  p.public_invocation.invocation = record->capture;
  s.records.push_back(record);
  // The local strong owner exists until the caller admits or abandons it.
  // Last-record release also covers exceptions before native Start executes.
  record->CountDashLifetime();
  return Capture(std::move(record));
} catch (...) { return {}; }

bool NativeXmsgProvenance::MatchesDashHostCallReturn(uint64_t base, size_t bytes,
    uint32_t offset, uint64_t actual) noexcept {
  return base && offset && offset < bytes && actual >= base && actual - base == offset;
}

std::unique_ptr<NativeXmsgProvenance::DashImportBranch>
NativeXmsgProvenance::DashImportFromJitReturn(void* raw,
    const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t foreground_generation = 0;
  const auto title = CurrentFlashImportTitle(c, foreground_generation);
  if (!title || actual_extern.address() != kDashImportThunk ||
      !MappedFlashExtern(*c.kernel_state, *title, actual_extern)) return {};
  auto* symbol = title->xex_module()->LookupSymbol(kFlashSourceList, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return {};
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  // Compare to the one emitted CALL return offset of THIS compiled caller.
  // Looking up the exact current module symbol also refuses old code-cache
  // frames after title replacement without scanning the global code map.
  if (!MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
        caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return {};
  // The actual extern's first PPC instruction is sc2. The BL has installed
  // LR, and the caller's SP and input operands are still the original values.
  return ObserveDashImportBranch(&c, caller, kFlashSourceListCall, kFlashSourceListBranch);
} catch (...) { return {}; }

std::optional<NativeXmsgProvenance::DashTitleReadBranch>
NativeXmsgProvenance::DashTitleReadFromJitReturn(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t foreground_generation = 0;
  const auto title = CurrentFlashImportTitle(context, foreground_generation);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern,
                                  0x250, kDashTitleReadThunk)) return {};
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const auto lr = Dword(context.lr);
  const bool first_music_read = lr == Music::kFirstRead.instruction + 4;
  const bool next_music_read = lr == Music::kNextRead.instruction + 4;
  const bool music_owner = first_music_read || next_music_read;
  const bool music_playback = lr == Music::kPlaybackRead.instruction + 4;
  const bool video_owner = lr == Video::kPublicRead.instruction + 4;
  const Video::Link picture{kDashTitleReadCaller, kDashTitleReadCall,
                            kDashTitleReadCallWord, kDashTitleReadWrapper};
  const auto& link = first_music_read ? Music::kFirstRead :
      next_music_read ? Music::kNextRead : music_playback ? Music::kPlaybackRead :
      video_owner ? Video::kPublicRead : picture;
  if (lr != link.instruction + 4) return {};
  auto& module = *title->xex_module();
  auto* caller_symbol = module.LookupSymbol(link.function, false);
  if (!caller_symbol || caller_symbol->type() != cpu::Symbol::Type::kFunction) return {};
  const auto& caller = *static_cast<cpu::GuestFunction*>(caller_symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return {};
  const bool current = first_music_read
      ? FlashMusicLinkCurrent<0x188>(*context.kernel_state, module, link,
            "4898861f4c8ab0a505e832965a05717827fd9d1c2042577d2136ddbfbea18602")
      : next_music_read
      ? FlashMusicLinkCurrent<0x3C0>(*context.kernel_state, module, link,
            "aa5672570e2571d59981bd2e172f1022c93c4bc6447a070ad93f7307640bf81f")
      : FlashTitleReadCodeCurrent(*context.kernel_state, *title, video_owner, music_playback);
  if (!current) return {};

  const auto frame = Actual(*context.kernel_state, context, link.function);
  if (!frame || frame->lr != link.instruction + 4) return {};
  std::array<uint32_t, 6> arguments{};
  for (size_t i = 0; i < arguments.size(); ++i) {
    const auto value = Dword(context.r[i + 3]);
    if (!value) return {};
    arguments[i] = *value;
  }
  if (music_playback) {
    const auto actor = Dword(context.r[31]);
    if (!actor || !Music::MatchesPlaybackOwner(*actor, arguments[5]) ||
        Dword(context.r[26]) != *actor + Music::kPlaybackHandle ||
        Dword(context.r[28]) != arguments[5]) return {};
    DashTitleReadBranch result{{title->hmodule_ptr(), title->load_generation()},
        foreground_generation, *frame, *actor, 0, 0, *actor, 0, 0,
        Music::kSongRowBytes, arguments};
    result.music_phase = Music::Phase::kPlaybackSongs;
    return result;
  }
  if (music_owner) {
    const auto browser = Dword(context.r[31]);
    if (!browser || !Music::MatchesOwner(*browser, arguments[5]) ||
        Dword(context.r[30]) != *browser + Music::kHandle) return {};
    std::optional<Music::Phase> phase = Music::Phase::kFirstFolders;
    if (next_music_read) {
      auto read = global_critical_region::AcquireDirect();
      phase = Music::ContinuationPhase(
          Word(*context.kernel_state->memory(), *browser + Music::kPhase).value_or(0));
    }
    if (!phase) return {};
    DashTitleReadBranch result{{title->hmodule_ptr(), title->load_generation()},
        foreground_generation, *frame, *browser, 0, 0, *browser, 0, 0,
        Music::RowBytes(*phase), arguments};
    result.music_phase = phase;
    result.consumes_folder_result = next_music_read;
    return result;
  }
  if (video_owner) {
    const auto owner = Dword(context.r[29]), handle = Dword(context.r[31]),
               overlap = Dword(context.r[27]), phase = Dword(context.r[26]),
               rows = Dword(context.r[24]), count = Dword(context.r[30]),
               stride = Dword(context.r[28]);
    if (!owner || !handle || !overlap || !phase || !rows || !count || !stride ||
        !Video::MatchesOwner(*owner, *handle, *overlap) ||
        Video::RowBytesForPhase(*phase) != *stride ||
        Dword(context.r[5]) != rows || Dword(context.r[8]) != overlap) return {};
    DashTitleReadBranch result{{title->hmodule_ptr(), title->load_generation()},
        foreground_generation, *frame, *owner, 0, 0, *owner, 0, 0,
        *stride, arguments, true, *phase, *count};
    // This stock successor is reachable only after consuming the folder
    // overlap and closing its handle. Save/validate its real parent frame as
    // well as the already-authenticated public read site.
    if (*phase == Video::kFilePhase && frame->sp <= UINT32_MAX - 0xA8) {
      auto read = global_critical_region::AcquireDirect();
      if (Word(*context.kernel_state->memory(), frame->sp + 0xA8) == 0x922B73FCu) {
        std::array<uint8_t, 0x230> completion_consumer{};
        result.consumes_folder_result = FlashCodeMatches(*context.kernel_state,
            module, 0x922B71D0, completion_consumer,
            "edaec7494c7078a117ac41e157bd1aef5d276bb9093cc6d7a8aee22adec25883");
      }
    }
    return result;
  }
  const auto browser = Dword(context.r[31]), index = Dword(context.r[24]),
             offset = Dword(context.r[23]), record = Dword(context.r[11]),
             row_count_slot = Dword(context.r[19]), rows_slot = Dword(context.r[21]),
             row_bytes = Dword(context.r[20]);
  if (!frame || frame->lr != kDashTitleReadCall + 4 || !browser || !index ||
      !offset || !record || !row_count_slot || !rows_slot || !row_bytes) return {};
  DashTitleReadBranch result{{title->hmodule_ptr(), title->load_generation()},
      foreground_generation, *frame, *browser, *index, *offset, *record,
      *row_count_slot, *rows_slot, *row_bytes, arguments};
  return result;
} catch (...) { return {}; }

std::optional<NativeXmsgProvenance::Capture> NativeXmsgProvenance::BeginDashTitleReadStart(
    void* raw, const DashTitleReadBranch& origin, FrameFact ordinal,
    const NativeMediaTitleReadRequest& request) noexcept try {
  if (!raw || global_critical_region::is_held_by_current_thread()) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& s = *owner->state_;
  struct HookExit {
    State& state;
    ~HookExit() { std::lock_guard lock(state.mutex); state.LeaveHookLocked(); }
  };
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || s.stopping || !s.kernel || s.hooks == SIZE_MAX) return {};
    ++s.hooks;
  }
  HookExit exit{s};
  using Ordinal = NativeMediaTitleReadOrdinal;
  const auto frame = Actual(*s.kernel, context, Ordinal::kEntry);
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation);
  if (!frame || !title || generation != origin.foreground_generation ||
      ModuleFact{title->hmodule_ptr(), title->load_generation()} != origin.title ||
      !SameThread(*frame, ordinal) || !SameThread(ordinal, origin.frame) ||
      ordinal.function != Ordinal::kEntry || ordinal.lr != kHostGuestCallReturn ||
      origin.frame.sp < cpu::kGuestCallExecuteStackPadding ||
      ordinal.sp != origin.frame.sp - cpu::kGuestCallExecuteStackPadding ||
      ordinal.sp < Ordinal::kDepth || frame->sp != ordinal.sp - Ordinal::kDepth ||
      !s.CodeCurrent(kStart) || !s.CodeCurrent(kCopy) ||
      !DashTitleMediaStartArguments(*s.kernel->memory(), context, ordinal.sp,
                                   Ordinal::kStart + 4, request)) return {};
  const auto xam = s.ModuleAt(Ordinal::kStart);
  const auto call = origin.frame.lr - 4;
  const auto caller = s.ModuleAt(call, false);
  if (!xam || caller != std::optional(origin.title)) return {};
  auto record = std::make_shared<Capture::Record>();
  auto& p = record->producer;
  p.root = s.root;
  p.public_invocation = {0, *xam, origin.title, Ordinal::kEntry, call, origin.frame};
  p.producer = *frame;
  p.producer_instruction = Ordinal::kStart;
  p.wrapper = kStart;
  p.form = Form::kMediaTitleStartEx;
  p.app = kNativeMediaApp;
  p.message = uint32_t(context.r[4]); // Verified by MatchesStart.
  p.argument = frame->sp + 0x60;
  p.argument_bytes = p.copied_bytes_budget = 0x20;
  p.overlap = request.overlap();
  record->owner = owner->state_;
  record->producer_thread = XThread::GetCurrentThread();
  record->media_title_start = Capture::Record::MediaTitleStart{ordinal.sp, request};
  record->media_terminal = std::make_unique<Capture::Record::MediaTerminal>();
  record->CountDashLifetime();
  std::lock_guard lock(s.mutex);
  s.Prune();
  if (s.stopping || s.retired || s.records.size() >= kCaptureLimit || !s.next_capture ||
      s.next_capture == UINT64_MAX) return {};
  for (const auto& weak : s.records) {
    const auto earlier = weak.lock();
    if (!earlier || earlier->released || !earlier->media_title_start ||
        earlier->producer.overlap != p.overlap) continue;
    const auto destination = earlier->dash_read_destination.load(std::memory_order_acquire);
    if (destination == DashReadDestination::kPublished) continue;
    // The media reservation separately joins the exact browser and ranges.
    // Here, accept the consumed folder overlap even if the earlier host
    // post-store observer has yet to run on its other guest CPU.
    if (destination == DashReadDestination::kCompleting &&
        origin.consumes_folder_result && earlier->producer.message == kNativeMediaQueryRead &&
        earlier->producer_thread == record->producer_thread &&
        earlier->producer.public_invocation.caller_module == origin.title) continue;
    return {};
  }
  record->capture = s.next_capture++;
  p.public_invocation.invocation = record->capture;
  s.records.push_back(record);
  return Capture(std::move(record));
} catch (...) { return {}; }

void NativeXmsgProvenance::FinishDashTitleReadOrdinal(const Capture& capture,
    uint32_t result) noexcept try {
  const auto& record = capture.record_;
  if (!record || !record->media_title_start || !record->media_terminal) return;
  const auto state = record->owner.lock();
  if (!state) return;
  std::lock_guard lock(state->mutex);
  if (state->retired || record->released || record->unavailable ||
      record->media_terminal->original_return) return;
  record->media_terminal->original_return = result;
} catch (...) {}

bool NativeXmsgProvenance::CurrentDashTitleReadStart(void* raw,
    const Capture& capture) noexcept try {
  if (!raw || !capture.record_) return false;
  const auto& record = *capture.record_;
  const auto s = record.owner.lock();
  if (!s) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  std::lock_guard lock(s->mutex);
  if (s->retired || !s->kernel || context.kernel_state != s->kernel || !s->Live(record) ||
      !record.media_title_start || !record.start_entered || record.copy_entered ||
      record.producer.form != Form::kMediaTitleStartEx ||
      record.producer_thread != XThread::GetCurrentThread()) return false;
  const auto frame = Actual(*s->kernel, context, kStart);
  return frame && *frame == record.start && s->PublicArguments(record, context, true);
} catch (...) { return false; }

std::optional<NativeXmsgProvenance::DashTitleReadDispatch>
NativeXmsgProvenance::CurrentDashTitleReadDispatch(void* raw) noexcept try {
  if (!raw) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& s = *owner->state_;
  std::shared_ptr<Capture::Record> record;
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || !s.kernel || s.kernel != context.kernel_state) return {};
    const auto frame = Actual(*s.kernel, context, kInvoke);
    const auto* provider = frame ? s.Innermost(*frame, XThread::GetCurrentThread()) : nullptr;
    if (!provider || provider->message != NativeMediaTitleReadProvider::kQueuedControl) return {};
    record = provider->record.lock();
    if (!record || !record->media_title_start) return {};
  }
  Capture capture(std::move(record));
  return DashTitleReadDispatch{capture, CurrentDispatch(raw, capture)};
} catch (...) { return {}; }

std::optional<NativeXmsgProvenance::DashTitleCancelEntryFact>&
NativeXmsgProvenance::DashTitleCancelEntryCell() noexcept {
  // The fixed wrapper executes no intervening guest call between its actual
  // entry and its nested 1F8 BL. The slot owns no guest resource and cannot
  // keep a replaced context alive. Every witnessed wrapper entry resets it.
  static thread_local std::optional<DashTitleCancelEntryFact> incoming;
  return incoming;
}

void NativeXmsgProvenance::ObserveDashTitleCancelEntry(void* raw,
    uint64_t host_return) noexcept try {
  auto& slot = DashTitleCancelEntryCell();
  slot.reset();
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation, true);
  if (!title || cpu::ThreadState::Get() != context.thread_state) return;
  const auto frame = Actual(*context.kernel_state, context, kDashTitleCancelWrapper);
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  const bool video_owner = frame && frame->lr == Video::kPublicCancel.instruction + 4;
  const Music::Link* playback = nullptr;
  if (frame && frame->lr == Music::kPlaybackClose.instruction + 4) playback = &Music::kPlaybackClose;
  if (frame && frame->lr == Music::kPlaybackCancel.instruction + 4) playback = &Music::kPlaybackCancel;
  const auto call = playback ? playback->instruction :
      video_owner ? Video::kPublicCancel.instruction : kDashTitleCancelCall;
  const auto caller_start = playback ? playback->function :
      video_owner ? Video::kPublicCancel.function : kDashTitleCancelCaller;
  const bool direct_owner = video_owner || playback;
  const auto browser = Dword(context.r[direct_owner ? 31 : 30]);
  const auto offset = direct_owner ? std::optional(0u) : Dword(context.r[31]);
  const auto record = direct_owner ? browser : Dword(context.r[11]);
  const auto overlap = Dword(context.r[3]);
  if (!frame || frame->lr != call + 4 ||
      !browser || !offset || !record || !overlap || !*overlap ||
      (video_owner && !Video::MatchesOwner(*browser, *browser + Video::kQueryHandle, *overlap)) ||
      (playback && !Music::MatchesPlaybackOwner(*browser, *overlap))) return;
  auto& module = *title->xex_module();
  auto* symbol = module.LookupSymbol(caller_start, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return;
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  const auto return_offset = playback == &Music::kPlaybackCancel
      ? caller.dash_import_secondary_return_offset() : caller.dash_import_return_offset();
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), return_offset, host_return) ||
      !FlashTitleCancelCodeCurrent(*context.kernel_state, *title, video_owner, playback)) return;
  slot.emplace(DashTitleCancelEntryFact{{title->hmodule_ptr(), title->load_generation()},
      generation, *frame, raw, context.thread_state, XThread::GetCurrentThread(),
      *browser, *offset, *record, *overlap, video_owner, playback != nullptr});
} catch (...) {}

void NativeXmsgProvenance::ClearDashTitleCancelEntry(void* raw) noexcept {
  auto& slot = DashTitleCancelEntryCell();
  if (slot && slot->context == raw) slot.reset();
}

std::optional<NativeXmsgProvenance::DashTitleCancelBranch>
NativeXmsgProvenance::TakeDashTitleCancelFromJit(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t wrapper_host_return) noexcept try {
  // Consume even when the inner return or operands fail authentication.
  const auto entry = std::exchange(DashTitleCancelEntryCell(), std::nullopt);
  if (!raw || !wrapper_host_return ||
      global_critical_region::is_held_by_current_thread()) return {};
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation, true);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern,
                                   0x1F8, kDashTitleCancelThunk)) return {};
  auto& module = *title->xex_module();
  using Music = NativeMediaDashMusicQuery;
  if (Dword(context.lr) == Music::kCancel.instruction + 4) {
    auto* symbol = module.LookupSymbol(Music::kCancel.function, false);
    if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return {};
    const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
    const auto frame = Actual(*context.kernel_state, context, Music::kCancel.function);
    const auto browser = Dword(context.r[31]), overlap = Dword(context.r[3]);
    if (!frame || !browser || !overlap || Dword(context.r[4]) != 1u ||
        !Music::MatchesOwner(*browser, *overlap) || caller.module() != &module ||
        !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
            caller.machine_code_length(), caller.dash_import_return_offset(), wrapper_host_return) ||
        !FlashMusicLinkCurrent<0x50>(*context.kernel_state, module, Music::kCancel,
            "0db26cb899bd37fbd396f14dc7219478bb896d4f1dfc0dbdaffc6f88b1e7a720")) return {};
    return DashTitleCancelBranch{{title->hmodule_ptr(), title->load_generation()},
        generation, *frame, *browser, 0, *browser, *overlap, false, true};
  }
  if (!entry || entry->context != raw || generation != entry->foreground_generation ||
      ModuleFact{title->hmodule_ptr(), title->load_generation()} != entry->title ||
      context.thread_state != entry->thread_state ||
      cpu::ThreadState::Get() != context.thread_state ||
      XThread::GetCurrentThread() != entry->thread) return {};
  auto* symbol = module.LookupSymbol(kDashTitleCancelWrapper, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return {};
  const auto& wrapper = *static_cast<cpu::GuestFunction*>(symbol);
  if (wrapper.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(wrapper.machine_code()),
          wrapper.machine_code_length(), wrapper.dash_import_return_offset(), wrapper_host_return)) return {};
  const auto frame = Actual(*context.kernel_state, context, kDashTitleCancelWrapper);
  if (!frame || !SameThread(*frame, entry->frame) || frame->lr != kDashTitleCancelLink + 4 ||
      !NativeMediaDashReadRecord::MatchesCancelFrame(entry->frame.sp, frame->sp,
          entry->overlap, Dword(context.r[3]).value_or(0)) ||
      Word(*context.kernel_state->memory(), frame->sp + NativeMediaDashReadRecord::kCancelWrapperSavedLr) !=
          std::optional(entry->frame.lr) ||
      Dword(context.r[4]) != std::optional(1u)) return {};
  if (entry->video_owner || entry->music_playback) {
    if (Dword(context.r[31]) != std::optional(entry->browser)) return {};
  } else if (Dword(context.r[30]) != std::optional(entry->browser) ||
             Dword(context.r[31]) != std::optional(entry->record_offset) ||
             Dword(context.r[11]) != std::optional(entry->record)) return {};
  return DashTitleCancelBranch{entry->title, generation, *frame, entry->browser,
                               entry->record_offset, entry->record, entry->overlap,
                               entry->video_owner, entry->music_playback, entry->music_playback};
} catch (...) { return {}; }

bool NativeXmsgProvenance::TryDashQueryInit(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  if (!host_return || Dword(c.r[3]) != std::optional(kNativeMediaApp) ||
      Dword(c.r[6]) != std::optional(0u) ||
      global_critical_region::is_held_by_current_thread()) return false;
  auto site = std::find_if(std::begin(kDashQueryInitSites), std::end(kDashQueryInitSites),
      [&](const auto& candidate) {
        return Dword(c.r[4]) == std::optional(candidate.message) &&
               Dword(c.lr) == std::optional(candidate.instruction + 4);
      });
  if (site == std::end(kDashQueryInitSites)) {
    if (!kDashTitleReadOwnsRetirement) return false;
    const auto message = Dword(c.r[4]);
    if (message == kDashVideoInitSite.message) site = &kDashVideoInitSite;
    else if (message == kDashSongInitSite.message) site = &kDashSongInitSite;
    else return false;
    if (Dword(c.lr) != site->instruction + 4) return false;
  }
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(c, generation);
  if (!title || !MappedFlashExtern(*c.kernel_state, *title, actual_extern, 0x1F4,
                                   kDashQueryInitThunk)) return false;
  auto* symbol = title->xex_module()->LookupSymbol(site->function, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return false;
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  if (caller.module() != title->xex_module() ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return false;
  const auto frame = Actual(*c.kernel_state, c, site->function);
  if (!frame || !NativeMediaDashInitPayloadMatches(frame->sp, Dword(c.r[5]).value_or(0))) return false;
  std::array<uint8_t, 0x150> code{};
  const auto window = std::span(code).first(site->bytes);
  {
    auto read = global_critical_region::AcquireDirect();
    auto& module = *title->xex_module();
    if (!FlashCodeMapped(*c.kernel_state, module, site->function) ||
        !FlashCodeMapped(*c.kernel_state, module, site->function + site->bytes - 4) ||
        !internal::ReadNativeWaitSnapshot(*c.kernel_state->memory(), site->function,
                                          window.first(0x100)) ||
        !internal::ReadNativeWaitSnapshot(*c.kernel_state->memory(), site->function + 0x100,
                                          window.subspan(0x100)) ||
        Value(window, site->instruction - site->function) != site->word ||
        !Hash(window, site->sha256)) return false;
  }
  return NativeMediaService::DispatchDashQueryInit(
      raw, site->function, generation, title->load_generation());
} catch (...) { return false; }

bool NativeXmsgProvenance::MatchesDashQueryFactory(
    void* raw, uint32_t output, uint32_t message) noexcept try {
  using Video = NativeMediaDashVideoQuery;
  using Music = NativeMediaDashMusicQuery;
  using Playlist = NativeMediaDashMusicPlaylist;
  if (message == Playlist::kRead) {
    if (!raw || global_critical_region::is_held_by_current_thread()) return false;
    auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
    uint64_t generation = 0;
    const auto title = CurrentFlashImportTitle(context, generation);
    if (!title) return false;
    const auto frame = Actual(*context.kernel_state, context, Playlist::kCreate.function);
    return frame && frame->lr == Playlist::kCreate.instruction + 4 &&
           Dword(context.r[28]) == output &&
           FlashMusicLinkCurrent<Playlist::kInitCodeBytes>(*context.kernel_state,
               *title->xex_module(), Playlist::kCreate, Playlist::kInitCodeHash);
  }
  const bool song = message == Music::kSongRead;
  if (!song && message != Video::kRead) return false;
  const auto& link = song ? Music::kSongCreate : Video::kCreate;
  const auto& initializer = song ? kDashSongInitSite : kDashVideoInitSite;
  if (!kDashTitleReadOwnsRetirement || !raw ||
      global_critical_region::is_held_by_current_thread()) return false;
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(c, generation);
  if (!title) return false;
  const auto frame = Actual(*c.kernel_state, c, link.function);
  if (!frame || frame->lr != link.instruction + 4 ||
      frame->sp > UINT32_MAX - 0x134 || Dword(c.r[28]) != std::optional(output)) return false;
  // Provisional factory only. The independently authenticated 1F4 call
  // binds the exact cursor/owner and selected source after real 24F.
  auto read = global_critical_region::AcquireDirect();
  std::array<uint8_t, kDashSongInitSite.bytes> code{};
  const auto window = std::span(code).first(initializer.bytes);
  return FlashCodeMatches(*c.kernel_state, *title->xex_module(), link.function,
                          window, initializer.sha256) &&
         Value(window, link.instruction - link.function) == link.word &&
         Word(*c.kernel_state->memory(), frame->sp + 0x134) == std::optional(output);
} catch (...) { return false; }

std::optional<NativeXmsgProvenance::DashVideoStartBranch>
NativeXmsgProvenance::DashVideoStartFromJitReturn(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  if (!kDashTitleReadOwnsRetirement || !raw || !host_return ||
      global_critical_region::is_held_by_current_thread()) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(c, generation);
  if (!title || !MappedFlashExtern(*c.kernel_state, *title, actual_extern,
                                  0x1FC, VideoStart::kThunk)) return {};
  auto& module = *title->xex_module();
  auto* symbol = module.LookupSymbol(VideoStart::kCaller, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return {};
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return {};
  const auto frame = Actual(*c.kernel_state, c, VideoStart::kCaller);
  if (!frame || frame->lr != VideoStart::kCall + 4) return {};
  auto global = global_critical_region::AcquireDirect();
  std::array<uint8_t, 0x9C> wrapper{};
  std::array<uint8_t, 0xE0> parent{};
  std::array<uint8_t, 0x48> selector{};
  std::array<uint8_t, 0x44> getter{};
  std::array<uint8_t, 0x20> tls_read{};
  if (!FlashCodeMatches(*c.kernel_state, module, VideoStart::kCaller, wrapper,
            "73f47e3803f9dbc14feafd282977537766472abff20c5107e6f4cfd0aef9cb77") ||
      !FlashCodeMatches(*c.kernel_state, module, VideoStart::kParent, parent,
            "9a43135f554f7854b741bc2a564050f7b32acd927441f10ce7284c917ad5e363") ||
      !FlashCodeMatches(*c.kernel_state, module, 0x922AD968, selector,
            "656f93229e71bea2fbad45230cd3e7bb2ab4a5f278066b0408d08df80e1749a9") ||
      !FlashCodeMatches(*c.kernel_state, module, 0x92192450, getter,
            "74eaad60df054be69c29eb09e4967daf31260abefd517ba775fa85db22dc30cb") ||
      !FlashCodeMatches(*c.kernel_state, module, 0x921979A0, tls_read,
            "8a3d8e91bd13bea61c9cf2c5f069ae0a4a5fd1a8e6643d0034ee14881e511095") ||
      !VideoStart::MatchesLink(VideoStart::kCaller, VideoStart::kCall,
          Value(wrapper, VideoStart::kCall - VideoStart::kCaller), VideoStart::kThunk)) return {};
  DashVideoStartBranch origin;
  origin.title_ = {title->hmodule_ptr(), title->load_generation()};
  origin.foreground_generation_ = generation;
  origin.frame_ = *frame;
  origin.context_ = raw;
  for (size_t i = 0; i < origin.arguments_.size(); ++i) {
    const auto word = Dword(c.r[i + 3]);
    if (!word) return {};
    origin.arguments_[i] = *word;
  }
  const auto words = DashVideoArguments(*c.kernel_state->memory(), c, *frame, origin.arguments_);
  if (!words) return {};
  origin.words_ = *words;
  return origin;
} catch (...) { return {}; }

std::optional<NativeXmsgProvenance::Capture> NativeXmsgProvenance::BeginDashVideoStart(
    void* raw, const DashVideoStartBranch& origin) noexcept try {
  if (!kDashTitleReadOwnsRetirement || !raw || origin.context_ != raw ||
      global_critical_region::is_held_by_current_thread()) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(c.kernel_state);
  if (!owner) return {};
  auto& s = *owner->state_;
  State::TerminalHookExit exit{s};
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || s.stopping || !s.kernel || s.hooks == SIZE_MAX ||
        !s.config.dash_video_dispatch || !s.config.dash_video_retire) return {};
    ++s.hooks;
    exit.entered = true;
  }
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(c, generation);
  const auto frame = Actual(*s.kernel, c, VideoStart::kCaller);
  if (!title || generation != origin.foreground_generation() ||
      ModuleFact{title->hmodule_ptr(), title->load_generation()} != origin.title() ||
      frame != std::optional(origin.frame()) || frame->pcr > UINT32_MAX - 0x150 ||
      Word(*s.kernel->memory(), frame->pcr + 0x150) != std::optional(0u) ||
      !s.CodeCurrent(kStart) ||
      !s.CodeCurrent(kCopy) || !s.CodeCurrent(kVideoPrivateWait) ||
      !s.CodeCurrent(VideoStart::kTlsStore) ||
      DashVideoArguments(*s.kernel->memory(), c, *frame, origin.arguments()) !=
          std::optional(origin.words())) return {};
  const auto xam = s.ModuleAt(kStart);
  if (!xam) return {};
  auto record = std::make_shared<Capture::Record>();
  auto& p = record->producer;
  p.root = s.root;
  p.public_invocation = {0, *xam, origin.title(), VideoStart::kCaller, VideoStart::kCall, *frame};
  p.producer = *frame;
  p.producer_instruction = VideoStart::kCall;
  p.wrapper = kStart;
  p.form = Form::kMediaVideoStartEx;
  p.app = VideoStart::kApp;
  p.message = VideoStart::kMessage;
  p.argument = origin.arguments()[3];
  p.argument_bytes = p.copied_bytes_budget = VideoStart::kPayloadBytes;
  record->owner = owner->state_;
  record->producer_thread = XThread::GetCurrentThread();
  record->media_video_start.emplace(Capture::Record::MediaVideoStart{origin});
  std::lock_guard lock(s.mutex);
  s.Prune();
  if (s.stopping || s.retired || s.records.size() >= kCaptureLimit ||
      !s.next_capture || s.next_capture == UINT64_MAX) return {};
  for (const auto& weak : s.records) if (const auto old = weak.lock(); old &&
      !old->released && old->media_video_start &&
      old->producer_thread == record->producer_thread && old->producer.producer == *frame) return {};
  record->capture = s.next_capture++;
  p.public_invocation.invocation = record->capture;
  s.records.push_back(record);
  record->CountDashLifetime();
  return Capture(std::move(record));
} catch (...) { return {}; }

bool NativeXmsgProvenance::CurrentDashVideoStart(void* raw, const Capture& capture) noexcept try {
  if (!raw || !capture.record_) return false;
  const auto& record = *capture.record_;
  const auto s = record.owner.lock();
  if (!s) return false;
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  std::lock_guard lock(s->mutex);
  if (s->retired || !s->kernel || s->kernel != c.kernel_state || !s->Live(record) ||
      !record.media_video_start || !record.start_entered || record.copy_entered ||
      record.media_video_start->origin.context_ != raw ||
      record.producer_thread != XThread::GetCurrentThread()) return false;
  return Actual(*s->kernel, c, kStart) == std::optional(record.start) &&
         s->PublicArguments(record, c, true) &&
         Dword(c.r[8]) == std::optional(record.parameters);
} catch (...) { return false; }

std::optional<NativeXmsgProvenance::DashVideoDispatch>
NativeXmsgProvenance::CurrentDashVideoDispatch(void* raw) noexcept try {
  if (!raw) return {};
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(c.kernel_state);
  if (!owner) return {};
  auto& s = *owner->state_;
  std::shared_ptr<Capture::Record> record;
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || !s.kernel || s.kernel != c.kernel_state) return {};
    const auto frame = Actual(*s.kernel, c, kInvoke);
    const auto* provider = frame ? s.Innermost(*frame, XThread::GetCurrentThread()) : nullptr;
    if (!provider || provider->message != NativeMediaTitleReadProvider::kQueuedControl) return {};
    record = provider->record.lock();
    if (!record || !record->media_video_start) return {};
  }
  Capture capture(std::move(record));
  return DashVideoDispatch{capture, CurrentDispatch(raw, capture)};
} catch (...) { return {}; }

bool NativeXmsgProvenance::TryDashMusicControl(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto lr = Dword(context.lr);
  if (!lr || *lr < 4) return false;
  const auto* site = NativeMediaDashMusicControl::ForInstruction(*lr - 4);
  if (!site) return false;
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern, 0x1F7,
                                  kDashImportThunk)) return false;
  auto& module = *title->xex_module();
  auto* symbol = module.LookupSymbol(site->link.function, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return false;
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return false;
  const auto frame = Actual(*context.kernel_state, context, site->link.function);
  if (!frame) return false;
  std::array<uint32_t, 5> arguments{};
  for (size_t i = 0; i < arguments.size(); ++i) {
    const auto value = Dword(context.r[i + 3]);
    if (!value) return false;
    arguments[i] = *value;
  }
  if (!NativeMediaDashMusicControl::MatchesStart(*site, frame->sp, arguments)) return false;
  {
    auto read = global_critical_region::AcquireDirect();
    std::array<uint8_t, 0x90> code{};
    auto window = std::span(code).first(site->code_bytes);
    if (!FlashCodeMatches(*context.kernel_state, module, site->link.function, window, site->sha256) ||
        Value(window, site->link.instruction - site->link.function) != site->link.word) return false;
  }
  return NativeMediaService::DispatchDashMusicControl(raw, *site, frame->sp, arguments, title);
} catch (...) { return false; }

bool NativeXmsgProvenance::TryDashMusicSetup(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  using Setup = NativeMediaDashMusicSetup;
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto lr = Dword(context.lr);
  if (!lr || *lr < 4) return false;
  const auto* site = Setup::ForInstruction(*lr - 4);
  if (!site) return false;
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation, true);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern,
                                  0x1FC, Setup::kThunk)) return false;
  auto& module = *title->xex_module();
  auto* symbol = module.LookupSymbol(site->link.function, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return false;
  const auto& caller = *static_cast<cpu::GuestFunction*>(symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return false;
  const auto frame = Actual(*context.kernel_state, context, site->link.function);
  if (!frame) return false;
  {
    auto read = global_critical_region::AcquireDirect();
    std::array<uint8_t, Setup::kMaxCodeBytes> code{};
    auto window = std::span(code).first(site->code_bytes);
    if (!FlashCodeMatches(*context.kernel_state, module, site->link.function, window, site->sha256) ||
        Value(window, site->link.instruction - site->link.function) != site->link.word) return false;
  }
  std::array<uint32_t, 6> arguments{};
  for (size_t i = 0; i < arguments.size(); ++i) {
    const auto value = Dword(context.r[i + 3]);
    if (!value) {
      context.r[3] = uint32_t(X_E_INVALIDARG);
      return true;
    }
    arguments[i] = *value;
  }
  NativeMediaService::DispatchDashMusicSetup(raw, *site, frame->sp, arguments, title);
  return true;
} catch (...) { return false; }

bool NativeXmsgProvenance::TryDashMusicPlaylist(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  using Playlist = NativeMediaDashMusicPlaylist;
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto lr = Dword(context.lr);
  const bool init = lr == Playlist::kInitImport.instruction + 4;
  const bool read = lr == Playlist::kReadCall.instruction + 4;
  if (!init && !read && lr != Playlist::kStateImport.instruction + 4) return false;
  const auto& link = read ? Playlist::kReadCall :
                         init ? Playlist::kInitImport : Playlist::kStateImport;
  const auto thunk = read ? kDashTitleReadThunk : kDashQueryInitThunk;
  if (actual_extern.address() != thunk) return false;
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern,
                                   read ? 0x250 : 0x1F4, thunk)) return false;
  auto& kernel = *context.kernel_state;
  auto& module = *title->xex_module();
  const auto* symbol = module.LookupSymbol(link.function, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return false;
  const auto& caller = *static_cast<const cpu::GuestFunction*>(symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return false;
  const auto frame = Actual(kernel, context, link.function);
  if (!frame || frame->sp > UINT32_MAX - 0x70) return false;
  if (read) {
    std::array<uint32_t, 6> args{};
    for (size_t i = 0; i < args.size(); ++i) {
      const auto value = Dword(context.r[i + 3]);
      if (!value) return false;
      args[i] = *value;
    }
    if (!Playlist::MatchesRead(Dword(context.r[31]).value_or(0), args) ||
        Word(*kernel.memory(), frame->sp + 0x50) != args[0] ||
        !FlashMusicLinkCurrent<Playlist::kReadCodeBytes>(
            kernel, module, link, Playlist::kReadCodeHash)) return false;
    {
      auto lock = global_critical_region::AcquireDirect();
      std::array<uint8_t, 0x18> wrapper{};
      if (!FlashCodeMatches(kernel, module, kDashTitleReadWrapper, wrapper,
             "a228384913d72e51acb003e36bef5099108f5105d6660875bb6d05771175a7d2"))
        return false;
    }
    NativeMediaService::ReadDashMusicPlaylist(raw, args, title);
    return true;
  }
  const auto message = init ? Playlist::kInit : Playlist::kState;
  const auto payload = frame->sp + (init ? 0x58u : 0x50u);
  if (Dword(context.r[3]) != kNativeMediaApp || Dword(context.r[4]) != message ||
      Dword(context.r[5]) != payload || Dword(context.r[6]) != 0u) return false;
  uint32_t handle = 0;
  if (init) {
    if (!FlashMusicLinkCurrent<Playlist::kInitCodeBytes>(
            kernel, module, link, Playlist::kInitCodeHash)) return false;
    const auto handle_slot = Dword(context.r[28]);
    if (!handle_slot) return false;
    handle = Word(*kernel.memory(), *handle_slot).value_or(0);
    if (!handle) return false;
  } else if (!FlashMusicLinkCurrent<Playlist::kStateCodeBytes>(
                 kernel, module, link, Playlist::kStateCodeHash)) {
    return false;
  }
  NativeMediaService::DispatchDashMusicPlaylist(raw, message, payload, handle, title);
  return true;
} catch (...) { return false; }

bool NativeXmsgProvenance::TryDashMusicPlayerCall(
    void* raw, const cpu::GuestFunction& actual_extern, uint64_t host_return) noexcept try {
  if (!raw || !host_return || global_critical_region::is_held_by_current_thread()) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto lr = Dword(context.lr);
  if (!lr || *lr < 4) return false;
  const auto* transport = actual_extern.address() == MusicTransport::kThunk ?
      MusicTransport::ForInstruction(*lr - 4) : nullptr;
  const auto* status = actual_extern.address() == kDashQueryInitThunk ?
      NativeMediaDashMusicStatus::ForInstruction(*lr - 4) : nullptr;
  if (!transport && !status) return false;
  const auto& link = transport ? transport->link : status->link;
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation);
  if (!title || !MappedFlashExtern(*context.kernel_state, *title, actual_extern,
                                   transport ? 0x1F6 : 0x1F4, link.target)) return false;
  auto& module = *title->xex_module();
  const auto* symbol = module.LookupSymbol(link.function, false);
  if (!symbol || symbol->type() != cpu::Symbol::Type::kFunction) return false;
  const auto& caller = *static_cast<const cpu::GuestFunction*>(symbol);
  if (caller.module() != &module ||
      !MatchesDashHostCallReturn(reinterpret_cast<uintptr_t>(caller.machine_code()),
          caller.machine_code_length(), caller.dash_import_return_offset(), host_return)) return false;
  {
    auto lock = global_critical_region::AcquireDirect();
    std::array<uint8_t, NativeMediaDashMusicStatus::kMaxCodeBytes> code{};
    static_assert(MusicTransport::kMaxCodeBytes <= code.size());
    const auto body = std::span(code).first(transport ? transport->code_bytes : status->code_bytes);
    if (!FlashCodeMatches(*context.kernel_state, module, link.function, body,
                          transport ? transport->sha256 : status->sha256) ||
        Value(body, link.instruction - link.function) != link.word) return false;
  }
  const auto frame = Actual(*context.kernel_state, context, link.function);
  if (!frame) return false;
  std::array<uint32_t, 4> args;
  for (size_t i = 0; i < args.size(); ++i) {
    const auto value = Dword(context.r[i + 3]);
    if (!value) return false;
    args[i] = *value;
  }
  if (transport) {
    if (!MusicTransport::MatchesImport(*transport, frame->sp, args)) return false;
    NativeMediaService::DispatchDashMusicProcessCall(raw, *frame, *transport, args, title);
  } else {
    if (args[0] != kNativeMediaApp || args[1] != status->message || args[3] ||
        frame->sp > UINT32_MAX - 0x64 || args[2] != frame->sp + 0x50) return false;
    NativeMediaService::DispatchDashMusicStatus(raw, *status, args[2], title);
  }
  return true;
} catch (...) { return false; }

std::optional<NativeXmsgProvenance::Capture> NativeXmsgProvenance::BeginDashMusicProcessCall(
    void* raw, const FrameFact& caller, const ModuleFact& title, const MusicTransport::Site& site,
    uint32_t payload, const MusicTransport::Packet& words) noexcept try {
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return {};
  auto& state = *owner->state_;
  const auto module = state.ModuleAt(MusicTransport::kProcessCall);
  if (!module || !state.CodeCurrent(MusicTransport::kProcessCall)) return {};
  auto record = std::make_shared<Capture::Record>();
  record->owner = owner->state_;
  record->producer_thread = XThread::GetCurrentThread();
  record->producer = {
      .root = state.root,
      .public_invocation = {0, *module, title, caller.function,
                            site.link.instruction, caller},
      .producer = caller,
      .producer_instruction = site.link.instruction,
      .wrapper = MusicTransport::kProcessCall,
      .form = Form::kMediaMusicProcessCall,
      .app = kNativeMediaApp,
      .message = site.message,
      .argument = payload,
      .argument_bytes = site.packet_bytes,
      .copied_bytes_budget = site.packet_bytes,
  };
  record->music_process.emplace(Capture::Record::MusicProcessCall{words});
  std::lock_guard lock(state.mutex);
  state.Prune();
  if (state.stopping || state.retired || state.records.size() >= kCaptureLimit ||
      !state.next_capture || state.next_capture == UINT64_MAX) return {};
  record->capture = state.next_capture++;
  record->producer.public_invocation.invocation = record->capture;
  state.records.push_back(record);
  return Capture(std::move(record));
} catch (...) { return {}; }

void NativeXmsgProvenance::NotifyDashMusicProcessRetired(const Capture& capture) noexcept try {
  const auto& record = capture.record_;
  const auto state = record ? record->owner.lock() : nullptr;
  if (!state || global_critical_region::is_held_by_current_thread()) return;
  State::TerminalHookExit exit{*state};
  KernelState* kernel;
  {
    std::lock_guard lock(state->mutex);
    if (state->retired || !state->kernel || state->hooks == SIZE_MAX ||
        record->released || record->unavailable || !record->music_process) return;
    const auto& music = *record->music_process;
    if (!music.process_status) return;
    // ProcessCall frees a refused packet itself. After successful submission,
    // the original callback frees it and returns after leaving the app lock.
    const bool rejected = int32_t(*music.process_status) < 0 && !record->callback_entered &&
        (!record->schedule_entered ||
         (music.schedule_status && int32_t(*music.schedule_status) < 0 &&
          music.envelope_free_entered));
    const bool delivered = *music.process_status == 0 && music.schedule_status &&
        int32_t(*music.schedule_status) >= 0 && music.envelope_free_entered &&
        record->callback_returned;
    if (!rejected && !delivered) return;
    kernel = state->kernel;
    ++state->hooks;
    exit.entered = true;
  }
  NativeMediaService::RetireDashMusicProcessCall(kernel, capture);
} catch (...) {}

void NativeXmsgProvenance::DispatchDashImportExtern(void* raw, uint64_t actual_extern,
    uint64_t host_return) {
  auto* c = static_cast<cpu::ppc::PPCContext*>(raw);
  const auto* symbol = reinterpret_cast<const cpu::GuestFunction*>(actual_extern);
  if (!c || !symbol || !symbol->extern_handler()) return;
  if (symbol->address() == MusicTransport::kThunk) {
    if (!TryDashMusicPlayerCall(c, *symbol, host_return))
      symbol->extern_handler()(c, c->kernel_state);
    return;
  }
  if (symbol->address() == NativeMediaDashMusicSetup::kThunk &&
      TryDashMusicSetup(c, *symbol, host_return)) return;
  if (kDashTitleReadOwnsRetirement && symbol->address() == VideoStart::kThunk) {
    DashVideoDispatchCallback dispatch = nullptr;
    if (const auto owner = Lookup(c->kernel_state)) {
      std::lock_guard lock(owner->state_->mutex);
      const auto& state = *owner->state_;
      if (!state.stopping && !state.retired && state.config.dash_video_retire)
        dispatch = state.config.dash_video_dispatch;
    }
    const auto origin = dispatch ? DashVideoStartFromJitReturn(c, *symbol, host_return) : std::nullopt;
    if (!origin || !dispatch(c, *origin)) symbol->extern_handler()(c, c->kernel_state);
    return;
  }
  if (symbol->address() == kDashQueryInitThunk) {
    if (!TryDashMusicPlayerCall(c, *symbol, host_return) &&
        !TryDashMusicPlaylist(c, *symbol, host_return) &&
        !TryDashQueryInit(c, *symbol, host_return)) symbol->extern_handler()(c, c->kernel_state);
    return;
  }
  if (kDashTitleReadOwnsRetirement && symbol->address() == kDashTitleReadThunk) {
    if (TryDashMusicPlaylist(c, *symbol, host_return)) return;
    const auto origin = DashTitleReadFromJitReturn(c, *symbol, host_return);
    if (!origin || !NativeMediaService::DispatchDashTitleRead(c, *origin)) {
      symbol->extern_handler()(c, c->kernel_state);
    }
    return;
  }
  if (kDashTitleReadOwnsRetirement && symbol->address() == kDashTitleCancelThunk) {
    using Result = NativeMediaService::DashTitleCancelResult;
    const auto origin = TakeDashTitleCancelFromJit(c, *symbol, host_return);
    const auto result = origin ? NativeMediaService::DispatchDashTitleReadCancel(c, *origin)
                               : Result::kFallback;
    if (result == Result::kNativeReturned) return;
    if (result == Result::kUncertain) NativeMediaService::FailOwnedDashTitleCancel();
    // If no native Cancel ran, the fallback export owns the liveness check.
    symbol->extern_handler()(c, c->kernel_state);
    return;
  }
  if (symbol->address() == kDashImportThunk && TryDashMusicControl(c, *symbol, host_return)) return;
  DashImportDispatch dispatch = nullptr;
  if (Dword(c->r[3]) == std::optional(0xFAu) && Dword(c->r[4]) == std::optional(0x7002Bu) &&
      Dword(c->lr) == std::optional(kFlashSourceListCall + 4) &&
      !global_critical_region::is_held_by_current_thread()) {
    if (const auto owner = Lookup(c->kernel_state)) {
      std::lock_guard lock(owner->state_->mutex);
      if (!owner->state_->retired && !owner->state_->stopping) dispatch = owner->state_->config.dash_import_dispatch;
    }
  }
  if (dispatch) {
    auto witness = DashImportFromJitReturn(c, *symbol, host_return);
    // The typed adapter receives the actual CallExtern symbol, consumes this
    // scoped branch witness in BindDashImportStart, and owns the HLE result.
    // No pending slot, guessed origin, or foreign handler lookup is involved.
    if (witness && dispatch(c, *symbol, std::move(witness))) return;
  }
  symbol->extern_handler()(c, c->kernel_state);
}

bool NativeXmsgProvenance::FactsAvailable(const Capture& capture) noexcept {
 return capture.record_ && capture.record_->facts_available.load(std::memory_order_acquire);
}
std::optional<NativeXmsgProvenance::ObservationState>
NativeXmsgProvenance::Observe(const Capture& capture) noexcept {
 const auto record=capture.record_;if(!record)return {};
 const auto state=record->owner.lock();if(!state)return {};
 std::lock_guard lock(state->mutex);
 return ObservationState{record->released,record->revoked,record->unavailable,state->retired};
}
bool NativeXmsgProvenance::SubscribeToTerminal(
    const Capture& capture, std::function<void()> on_terminal) noexcept try {
  const auto record = capture.record_;
  if (!record || record->producer.app != 0xFB || !on_terminal) return false;
  const auto state = record->owner.lock();
  if (!state) return false;
  auto notice = std::make_unique<TerminalNotice>();
  notice->notify = std::move(on_terminal);
  {
    std::lock_guard lock(state->mutex);
    if (record->terminal_subscribed) return false;
    record->terminal_subscribed = true;
    if (state->Live(*record)) record->terminal_notice = std::move(notice);
  }
  State::DeliverTerminalNotices(std::move(notice));
  return true;
} catch (...) {
  return false;
}

void NativeXmsgProvenance::Release(const Capture& capture) noexcept {
 const auto record=capture.record_;
 if(record)if(const auto state=record->owner.lock()){
  State::TerminalNotices pending;
  {
   std::lock_guard lock(state->mutex);
   record->released=true;state->CloseAvailability(*record, pending);++record->version;
  }
  State::DeliverTerminalNotices(std::move(pending));
 }
 // The handle remains historical metadata. Leaving its shared_ptr unchanged
 // also permits a real concurrent CurrentDispatch/Release without a data race
 // on the handle itself. No source/File/module/native owner is held here.
}
void NativeXmsgProvenance::BeginStop() noexcept {
 std::lock_guard lock(state_->mutex);state_->stopping=true;
}
bool NativeXmsgProvenance::State::AllCapturesReleasedLocked() const noexcept {
 for(const auto& weak:records)if(const auto record=weak.lock();record && !record->released)return false;
 return true;
}
bool NativeXmsgProvenance::Drained() const noexcept {
 std::lock_guard lock(state_->mutex);
 return state_->stopping && !state_->hooks && state_->AllCapturesReleasedLocked();
}
bool NativeXmsgProvenance::RetainedForActualKernelStop() const noexcept {
 return RetainedForActualKernelStop(nullptr);
}
bool NativeXmsgProvenance::RetainedForActualKernelStop(
    RetainedStopObservation* observation) const noexcept {
 std::lock_guard lock(state_->mutex);
 if(!observation)return state_->stopping && !state_->retired && !state_->hooks;
 // The original inputs are sampled once under the SAME original mutex.
 // Computing the original bool from these plain scalar values is unchanged.
 const bool stopping=state_->stopping,retired=state_->retired;
 const auto hooks=state_->hooks;
 const bool retained=stopping && !retired && !hooks;
 *observation={true,stopping,retired,retained,uint64_t(hooks)};
 return retained;
}
NativeXmsgProvenance::StopDisposition NativeXmsgProvenance::JoinHookStackForStop(
    std::chrono::steady_clock::time_point deadline,
    RetainedStopObservation* observation) const noexcept try {
  if (XThread::IsInThread() || XThread::GetCurrentFiberThread() ||
      global_critical_region::is_held_by_current_thread()) {
    return StopDisposition::kBusy;
  }
  auto& state = *state_;
  std::unique_lock lock(state.mutex);
  if (state.stopping && !state.retired && state.hooks) {
    // The service is still live while the admitted host hooks unwind.
    // Native tasks and terminal callbacks can run while the mutex is released.
    state.hooks_drained.wait_until(lock, deadline, [&] { return !state.hooks; });
  }
  const bool idle = state.stopping && !state.retired && !state.hooks;
  if (observation) {
    *observation = {true, state.stopping, state.retired, idle, uint64_t(state.hooks)};
  }
  if (!idle) {
    return StopDisposition::kBusy;
  }
  return state.AllCapturesReleasedLocked() ? StopDisposition::kDrained
                                            : StopDisposition::kRetained;
} catch (...) {
  return StopDisposition::kBusy;
}
bool NativeXmsgProvenance::RetireAfterActualKernelStop() noexcept {
 if(XThread::IsInThread() || global_critical_region::is_held_by_current_thread())return false;
 State::TerminalNotices pending;
 {
  std::lock_guard retirement(state_->retirement_mutex);
  // Only the service's factual joined-CPU hook calls this. Keep a defensive
  // check against accidental early withdrawal, without inferring native drain.
  KernelState* observed=nullptr;
  {std::lock_guard lock(state_->mutex);observed=state_->kernel;}
  if(observed)for(const auto& thread:observed->object_table()->GetObjectsByType<XThread>(XObject::Type::Thread))
   if(thread->is_running())return false;
  Config retired;KernelState* kernel=nullptr;
  {
   std::lock_guard lock(state_->mutex);
   if(!state_->stopping || state_->hooks)return false;
   if(state_->retired)return true;
   state_->retired=true;kernel=std::exchange(state_->kernel,nullptr);
   for(const auto& weak:state_->records)if(const auto r=weak.lock()){
    r->revoked=true;state_->CloseAvailability(*r, pending);r->released=true;++r->version;
   }
   state_->providers.clear();state_->records.clear();retired=std::move(state_->config);
  }
  {std::lock_guard lock(registry_mutex);const auto found=registry.find(kernel);
   if(found!=registry.end() && found->second.lock().get()==this)registry.erase(found);}
  // Existing shared service owners drop only at the caller's factual stopped
  // boundary, outside provenance/registry/GCRC; no PPC destructor is invoked.
 }
 State::DeliverTerminalNotices(std::move(pending));
 return true;
}

std::span<const NativeXmsgProvenance::InstructionSite>
NativeXmsgProvenance::DashTerminalSites() noexcept { return kDashCuts; }

bool NativeXmsgProvenance::CurrentDashStart(void* raw, const Capture& capture) noexcept try {
 if(!raw || !capture.record_)return false;
 const auto& r=*capture.record_;
 const auto owner=r.owner.lock();if(!owner)return false;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 std::lock_guard lock(owner->mutex);
 if(!owner->kernel || c.kernel_state!=owner->kernel || !owner->Live(r) ||
    !r.imported_start || !r.start_entered || r.copy_entered ||
    r.imported_start->context!=raw || r.producer_thread!=XThread::GetCurrentThread())return false;
 const auto frame=Actual(*owner->kernel,c,kStart);
 return frame && *frame==r.start && owner->PublicArguments(r,c,true);
}catch(...){return false;}

bool NativeXmsgProvenance::IndexedPackageTerminal(
    const Capture& capture, uint32_t original_result) noexcept try {
 const auto& record=capture.record_;
 const auto state=record?record->owner.lock():nullptr;
 if(!state)return false;
 std::lock_guard lock(state->mutex);
 if(!record->producer.indexed_package || record->released)return false;
 if(record->terminal_receipt)
  return NativeProfileIdentityOwner::ObservedTerminalTaskClose(record->terminal_receipt);
 // Caller returned a real negative result without publishing a Task. If
 // native Start copied an envelope, its original free must have withdrawn it.
 return int32_t(original_result)<0 && !record->birth_generation && !record->task &&
     !record->callback_entered && !record->unavailable &&
     (!record->schedule_entered || record->indexed_allocator_failure) &&
     (!record->envelope || record->revoked);
}catch(...){return false;}

void NativeXmsgProvenance::RetireDashIfJoined(const Capture& capture) noexcept try {
 if(global_critical_region::is_held_by_current_thread())return;
 const auto& r=capture.record_;if(!r)return;
 const auto state=r->owner.lock();if(!state)return;
 DashImportRetire retire=nullptr;
 KernelState* kernel=nullptr;
 {
  std::lock_guard lock(state->mutex);
  if(state->retired || r->released || r->dash.notified || !r->imported_start ||
     !r->dash.Joined(r->schedule_entered,bool(r->envelope),r->callback_entered,bool(r->birth_generation)))return;
  retire=state->config.dash_import_retire;
  kernel=state->kernel;
  if(!retire || !kernel || state->hooks==SIZE_MAX)return;
  ++state->hooks; // Preserve Kernel/config while making the cross-owner call.
  r->dash.notified=true;
 }
 retire(kernel,capture);
 std::lock_guard lock(state->mutex);
 state->LeaveHookLocked();
}catch(...){}

bool NativeXmsgProvenance::OriginalTaskRetired(const Capture& capture) noexcept try {
 const auto& record = capture.record_;
 if (!record) return false;
 const auto state = record->owner.lock();
 if (!state) return false;
 std::lock_guard lock(state->mutex);
 return NativeProfileIdentityOwner::ObservedTerminalTaskClose(record->terminal_receipt);
} catch (...) {
 return false;
}

NativeXmsgProvenance::DashReadDestination
NativeXmsgProvenance::DashReadDestinationOf(const Capture& capture) noexcept {
  if (!capture.record_) return DashReadDestination::kInFlight;
  return capture.record_->dash_read_destination.load(std::memory_order_acquire);
}

bool NativeXmsgProvenance::OriginalTitleMediaRetired(
    const Capture& capture, uint32_t overlap) noexcept try {
 constexpr uint32_t kReadPacketBytes = 8 * sizeof(uint32_t);
 const auto& record = capture.record_;
 if (!record || !overlap) return false;
 const auto state = record->owner.lock();
 if (!state) return false;
 std::lock_guard lock(state->mutex);
 if (state->retired || record->released || record->unavailable ||
     record->producer.root != state->root || !record->capture || record->imported_start ||
     record->identity_service_metadata_only || !record->media_terminal ||
     record->producer.app != kNativeMediaApp || record->producer.overlap != overlap ||
     record->producer.argument_bytes != kReadPacketBytes ||
     !NativeMediaTitleReadProvider::FamilyBranch(record->producer.message))
   return false;
 const bool copied = record->copy_serial != 0;
 const bool born = record->birth_generation != 0;
 if (copied != bool(record->envelope) || born != bool(record->task)) return false;
 if (copied && (!record->copy_returned || !record->copied_bytes ||
                record->copied_bytes->size() != kReadPacketBytes ||
                record->copied_argument != record->envelope + kEnvelopeBytes))
   return false;
 if (born && !record->birth_origin) return false;
 const bool task_retired =
     NativeProfileIdentityOwner::ObservedTerminalTaskClose(record->terminal_receipt);
 return record->media_terminal->Joined(copied, born, task_retired);
} catch (...) {
 return false;
}

bool NativeXmsgProvenance::OriginalTitleMediaPostBirthFailureRetainable(
    const Capture& capture, uint32_t overlap) noexcept try {
  const auto& record = capture.record_;
  if (!record || !overlap) return false;
  const auto state = record->owner.lock();
  if (!state) return false;
  std::lock_guard lock(state->mutex);
  if (state->retired || record->released || record->unavailable ||
      record->producer.root != state->root || !record->capture || !record->media_title_start ||
      !record->media_terminal || record->producer.overlap != overlap ||
      record->producer.form != Form::kMediaTitleStartEx || !record->copy_returned ||
      !record->copy_serial || !record->envelope || !record->copied_bytes ||
      !record->task || !record->birth_generation || !record->terminal_receipt ||
      record->callback_entered || record->execution) return false;
  const auto& start = *record->media_title_start;
  const auto& terminal = *record->media_terminal;
  return start.request.MatchesCopiedRequest(record->envelope, record->copied_argument,
                                            *record->copied_bytes) &&
         start.worker_create_argument && start.worker_create_failure &&
         int32_t(*start.worker_create_failure) < 0 &&
         start.schedule_result && int32_t(*start.schedule_result) < 0 &&
         start.start_restore_result == start.schedule_result &&
         terminal.submission == Capture::Record::MediaTerminal::Submission::kFailedWithTaskBirth &&
         terminal.start_returned && terminal.original_return &&
         *terminal.original_return != 0 && *terminal.original_return != 997 &&
         terminal.failed_context_restored && terminal.failed_status_published &&
         !terminal.completion && !terminal.envelope_free_returned &&
         !terminal.worker_callback_returned;
} catch (...) { return false; }

bool NativeXmsgProvenance::FinishDashImportCall(void* raw, const Capture& capture,
    bool executed,uint32_t result) noexcept try {
 if(!raw || !capture.record_ || !executed)return false;
 const auto& r=capture.record_;
 const auto state=r->owner.lock();if(!state)return false;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 {
  std::lock_guard lock(state->mutex);
  if(state->retired || c.kernel_state!=state->kernel || !r->imported_start || r->released ||
     r->imported_start->context!=raw || r->producer_thread!=XThread::GetCurrentThread())return false;
  const auto frame=Actual(*state->kernel,c,kFlashSourceList);
  auto& d=r->dash;
  if(!frame || *frame!=r->imported_start->hle || !d.start_restore ||
     d.hle_returned || result!=d.return_status)return false;
  d.hle_returned=true;
 }
 RetireDashIfJoined(capture);
 return true;
}catch(...){return false;}

NativeXmsgProvenance::DashVideoStartDisposition NativeXmsgProvenance::FinishDashVideoStart(
    void* raw, const Capture& capture, bool executed, uint32_t result) noexcept try {
  using Disposition = DashVideoStartDisposition;
  if (!raw || !capture.record_) return Disposition::kRetained;
  const auto& record = capture.record_;
  const auto state = record->owner.lock();
  if (!state) return Disposition::kRetained;
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  {
    std::lock_guard lock(state->mutex);
    if (state->retired || state->kernel != c.kernel_state || !record->media_video_start ||
        record->released || record->unavailable ||
        record->media_video_start->origin.context_ != raw ||
        record->producer_thread != XThread::GetCurrentThread() ||
        Actual(*state->kernel, c, VideoStart::kCaller) !=
            std::optional(record->media_video_start->origin.frame())) return Disposition::kRetained;
    if (!executed && !record->start_entered) return Disposition::kNotEntered;
    auto& d = record->dash;
    if (!executed || !record->start_returned || !d.start_restore || d.hle_returned ||
        d.return_status != result || (d.event && !d.handle_closed)) return Disposition::kRetained;
    d.hle_returned = true;
    // A clean pre-submit refusal never used provider output. Normal success
    // needs the real private wait, publish and native TLS helper return.
    if (int32_t(result) < 0) {
      if (!d.Joined(record->schedule_entered, bool(record->envelope),
                    record->callback_entered, bool(record->birth_generation)))
        return Disposition::kRetained;
    } else if (!d.event || !d.wait_returned || !d.published ||
               !record->media_video_start->tls_returned) {
      return Disposition::kRetained;
    }
  }
  NotifyDashVideoIfRetired(capture);
  return Disposition::kNativeReturned;
} catch (...) { return DashVideoStartDisposition::kRetained; }

bool NativeXmsgProvenance::DashVideoStartRetired(const Capture& capture) noexcept try {
  const auto& record = capture.record_;
  if (!record) return false;
  const auto state = record->owner.lock();
  if (!state) return false;
  std::lock_guard lock(state->mutex);
  if (state->retired || record->released || record->unavailable ||
      record->producer.root != state->root || !record->media_video_start ||
      !record->start_returned || !record->dash.Joined(record->schedule_entered,
          bool(record->envelope), record->callback_entered, bool(record->birth_generation))) return false;
  if (int32_t(record->dash.return_status) < 0) return !record->terminal_receipt;
  return record->media_video_start->tls_returned &&
         NativeProfileIdentityOwner::ObservedTerminalTaskClose(record->terminal_receipt);
} catch (...) { return false; }

void NativeXmsgProvenance::NotifyDashVideoIfRetired(const Capture& capture) noexcept try {
  if (global_critical_region::is_held_by_current_thread() || !DashVideoStartRetired(capture)) return;
  const auto& record = capture.record_;
  const auto state = record->owner.lock();
  if (!state) return;
  DashVideoRetireCallback callback = nullptr;
  KernelState* kernel = nullptr;
  State::TerminalHookExit exit{*state};
  {
    std::lock_guard lock(state->mutex);
    if (state->retired || !state->kernel || record->released || record->unavailable ||
        record->dash.notified || !state->config.dash_video_retire || state->hooks == SIZE_MAX) return;
    callback = state->config.dash_video_retire;
    kernel = state->kernel;
    record->dash.notified = true;
    ++state->hooks;
    exit.entered = true;
  }
  callback(kernel, capture);
} catch (...) {}

void NativeXmsgProvenance::NotifyDashTitleReadIfRetired(const Capture& capture) noexcept try {
  const auto record = capture.record_;
  if (!record || !record->media_title_start || global_critical_region::is_held_by_current_thread() ||
      !OriginalTitleMediaRetired(capture, record->producer.overlap)) return;
  const auto state = record->owner.lock();
  if (!state) return;
  KernelState* kernel = nullptr;
  {
    std::lock_guard lock(state->mutex);
    if (state->retired || !state->kernel || state->hooks == SIZE_MAX) return;
    kernel = state->kernel;
    ++state->hooks;
  }
  NativeMediaService::RetireDashTitleReadCapture(kernel, capture);
  std::lock_guard lock(state->mutex);
  state->LeaveHookLocked();
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleTaskRetired(KernelState* kernel,
    const std::shared_ptr<const identity_detail::NativeTaskTerminalReceipt>& receipt) noexcept try {
  if (!kDashTitleReadOwnsRetirement || !HasActiveDashImport() ||
      !NativeProfileIdentityOwner::ObservedTerminalTaskClose(receipt)) return;
  const auto owner = Lookup(kernel);
  if (!owner) return;
  auto& s = *owner->state_;
  std::shared_ptr<Capture::Record> selected;
  {
    std::lock_guard lock(s.mutex);
    for (const auto& weak : s.records) {
      auto record = weak.lock();
      if (!record || record->released ||
          (!record->media_title_start && !record->media_video_start) ||
          record->terminal_receipt != receipt) continue;
      if (selected) return;
      selected = std::move(record);
    }
  }
  if (selected) {
    if (selected->media_video_start) NotifyDashVideoIfRetired(Capture(std::move(selected)));
    else NotifyDashTitleReadIfRetired(Capture(std::move(selected)));
  }
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleCompleteEntry(void* raw) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  if (Dword(context.lr) != std::optional(NativeMediaTitleReadProvider::kCompleteCall + 4)) return;
  const auto current = CurrentDashTitleReadDispatch(raw);
  if (!current || !current->fact) return;
  const auto provider = NativeMediaService::DashTitleReadCompletionInput(raw, *current);
  if (!provider) return;
  const auto record = current->capture.record_;
  const auto state = record->owner.lock();
  if (!state || !state->CodeCurrent(kIdentityServiceComplete)) return;
  const auto frame = Actual(*context.kernel_state, context, kIdentityServiceComplete);
  const uint32_t status = (*provider)[0] & 0x80000000u ? 0x65B : 0;
  if (!frame || Dword(context.r[3]) != std::optional(record->producer.overlap) ||
      Dword(context.r[4]) != std::optional(status) ||
      Dword(context.r[5]) != std::optional((*provider)[2]) ||
      Dword(context.r[6]) != std::optional((*provider)[1])) return;

  std::lock_guard lock(state->mutex);
  if (!state->Live(*record) || !record->media_title_start || !record->media_terminal ||
      !record->media_title_start->pending || record->media_title_start->complete ||
      !record->execution || !current->fact->task ||
      !SameExecution(*record->execution, *current->fact->task)) return;
  record->media_title_start->complete =
      Capture::Record::MediaTitleStart::Complete{*frame, *provider};
  record->media_terminal->completion.emplace();
  record->dash_read_destination.store(DashReadDestination::kCompleting,
                                      std::memory_order_release);
} catch (...) {}

bool NativeXmsgProvenance::BindDashTitleReadCancel(void* raw, const Capture& capture,
    const DashTitleCancelBranch& origin) noexcept try {
  if (!raw || !capture.record_ || global_critical_region::is_held_by_current_thread()) return false;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto state = capture.record_->owner.lock();
  if (!state || !context.kernel_state || !state->CodeCurrent(kIdentityServiceCancel)) return false;
  uint64_t generation = 0;
  const auto title = CurrentFlashImportTitle(context, generation, true);
  const auto wrapper = Actual(*context.kernel_state, context, origin.frame.function);
  if (!title || !wrapper || *wrapper != origin.frame ||
      generation != origin.foreground_generation ||
      ModuleFact{title->hmodule_ptr(), title->load_generation()} != origin.title ||
      Dword(context.r[3]) != std::optional(origin.overlap) ||
      Dword(context.r[4]) != std::optional(1u)) return false;
  std::lock_guard lock(state->mutex);
  auto& record = *capture.record_;
  if (state->retired || state->kernel != context.kernel_state || record.released ||
      !record.media_title_start || !record.media_terminal || record.media_title_start->cancel ||
      record.media_terminal->cancellation || !record.media_terminal->original_return ||
      record.producer.overlap != origin.overlap ||
      record.producer.public_invocation.caller_module != origin.title ||
      !SameThread(record.producer.public_invocation.frame, *wrapper)) return false;
  // Dispatch may already be revoked by an actual packet Free. This record
  // lends no provider authority: the original wait=1 caller can still owe
  // the no-envelope branch and true Status wait.
  record.media_title_start->cancel = Capture::Record::MediaTitleStart::Cancel{*wrapper};
  return true;
} catch (...) { return false; }

bool NativeXmsgProvenance::WithdrawUnenteredDashTitleCancel(const Capture& capture,
    const DashTitleCancelBranch& origin) noexcept try {
  if (!capture.record_) return false;
  const auto state = capture.record_->owner.lock();
  if (!state) return false;
  std::lock_guard lock(state->mutex);
  auto& record = *capture.record_;
  if (record.released || !record.media_title_start || !record.media_terminal ||
      record.media_terminal->cancellation || record.producer.overlap != origin.overlap) return false;
  auto& cancel = record.media_title_start->cancel;
  if (!cancel || cancel->wrapper != origin.frame || cancel->native) return false;
  cancel.reset();
  return true;
} catch (...) { return false; }

bool NativeXmsgProvenance::DashTitleCancelSettled(const Capture& capture,
    const DashTitleCancelBranch& origin) noexcept try {
  if (!capture.record_) return false;
  const auto state = capture.record_->owner.lock();
  if (!state) return false;
  std::lock_guard lock(state->mutex);
  const auto& record = *capture.record_;
  if (record.released || !record.media_title_start || !record.media_terminal ||
      record.producer.overlap != origin.overlap) return false;
  const auto& cancel = record.media_title_start->cancel;
  const auto& result = record.media_terminal->cancellation;
  return cancel && cancel->wrapper == origin.frame && cancel->native &&
         result && result->Settled();
} catch (...) { return false; }

void NativeXmsgProvenance::ObserveDashTitleNativeCancelEntry(void* raw) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& state = *owner->state_;
  const auto frame = Actual(*context.kernel_state, context, NativeMediaTitleReadCancel::kEntry);
  if (!frame || frame->lr != kHostGuestCallReturn || Dword(context.r[4]) != std::optional(1u)) return;
  std::lock_guard lock(state.mutex);
  if (state.retired || state.kernel != context.kernel_state) return;
  std::shared_ptr<Capture::Record> selected;
  for (const auto& weak : state.records) {
    auto record = weak.lock();
    if (!record || record->released || !record->media_title_start ||
        !record->media_terminal || record->media_terminal->cancellation ||
        Dword(context.r[3]) != std::optional(record->producer.overlap)) continue;
    const auto& cancel = record->media_title_start->cancel;
    if (!cancel || cancel->native || !SameThread(cancel->wrapper, *frame) ||
        cancel->wrapper.sp < cpu::kGuestCallExecuteStackPadding ||
        frame->sp != cancel->wrapper.sp - cpu::kGuestCallExecuteStackPadding) continue;
    if (selected) return;
    selected = std::move(record);
  }
  if (!selected) return;
  selected->media_title_start->cancel->native = *frame;
  selected->media_terminal->cancellation.emplace();
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleNativeCancelReturn(void* raw) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& state = *owner->state_;
  const auto frame = Actual(*context.kernel_state, context, NativeMediaTitleReadCancel::kEntry);
  if (!frame || Dword(context.r[3]) != std::optional(0u)) return;
  std::lock_guard lock(state.mutex);
  if (state.retired || state.kernel != context.kernel_state) return;
  for (const auto& weak : state.records) {
    const auto record = weak.lock();
    if (!record || record->released || !record->media_title_start || !record->media_terminal ||
        !record->media_terminal->cancellation) continue;
    const auto& cancel = record->media_title_start->cancel;
    if (!cancel || !cancel->native || *cancel->native != *frame) continue;
    // This own-return alone does not establish the Status wait or prove
    // that native Cancel, Wait, or Close returned on the owning branch.
    record->media_terminal->cancellation->original_returned = true;
    return;
  }
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleCancelInstruction(void* raw,
    uint32_t address) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  using Cancel = NativeMediaTitleReadCancel;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& state = *owner->state_;
  auto frame = Actual(*context.kernel_state, context, Cancel::kEntry);
  if (!frame || frame->sp > UINT32_MAX - Cancel::kDepth) return;
  frame->sp += Cancel::kDepth;
  auto global = global_critical_region::AcquireDirect();
  const auto saved_lr = Word(*context.kernel_state->memory(), frame->sp - 8);
  if (!saved_lr) return;
  frame->lr = *saved_lr;
  std::lock_guard lock(state.mutex);
  if (state.retired || state.kernel != context.kernel_state) return;
  std::shared_ptr<Capture::Record> chosen;
  for (const auto& weak : state.records) {
    auto record = weak.lock();
    if (!record || record->released || !record->media_title_start ||
        !record->media_terminal || !record->media_terminal->cancellation ||
        record->media_terminal->cancellation->original_returned ||
        Dword(context.r[28]) != std::optional(record->producer.overlap) ||
        Dword(context.r[30]) != std::optional(record->producer.overlap + 8) ||
        Dword(context.r[27]) != std::optional(1u)) continue;
    const auto& cancel = record->media_title_start->cancel;
    if (!cancel || !cancel->native || *cancel->native != *frame) continue;
    if (chosen) return;
    chosen = std::move(record);
  }
  if (!chosen) return;
  auto& route = *chosen->media_title_start->cancel;
  auto& proof = *chosen->media_terminal->cancellation;
  const auto previous = Dword(context.r[9]), envelope = Dword(context.r[31]),
             returned_lr = Dword(context.lr), argument = Dword(context.r[3]);
  const bool claimed_envelope = proof.context == Cancel::Context::kClaimedEnvelope &&
      chosen->envelope && envelope == std::optional(chosen->envelope);
  const bool owning = claimed_envelope && proof.exchange == Cancel::Exchange::kOwnReference &&
      proof.context_restored && chosen->task &&
      Dword(context.r[29]) == std::optional(chosen->task | 1u);

  switch (address) {
    case Cancel::kInitialContextEmpty:
      if (proof.context == Cancel::Context::kUnobserved && envelope == std::optional(0u))
        proof.context = Cancel::Context::kNoEnvelope;
      break;
    case Cancel::kRetryContextEmpty:
      if (proof.context == Cancel::Context::kUnobserved &&
          Dword(context.r[11]) == std::optional(0u)) route.retry_observed_empty = true;
      break;
    case Cancel::kClaimContext:
      // The preceding compare/branch accepted the successful old Context.
      // Another thread can already have exchanged the live word again.
      if (proof.context == Cancel::Context::kUnobserved && chosen->envelope &&
          envelope == std::optional(chosen->envelope) && Dword(context.r[11]) == envelope)
        proof.context = Cancel::Context::kClaimedEnvelope;
      break;
    case Cancel::kTakeTask:
      if (!claimed_envelope || proof.exchange != Cancel::Exchange::kUnobserved || !previous) break;
      if (!*previous) proof.exchange = Cancel::Exchange::kEmpty;
      else if (chosen->task && *previous == (chosen->task | 1u))
        proof.exchange = Cancel::Exchange::kOwnReference;
      break;
    case Cancel::kRestoreContext:
      // This cut follows the original successful reservation-loop store.
      // Never require the restored live word to survive a concurrent Complete.
      if (claimed_envelope && proof.exchange != Cancel::Exchange::kUnobserved)
        proof.context_restored = true;
      break;
    case Cancel::kCancelTask:
      if (owning && argument == std::optional(chosen->task | 1u)) route.cancel_entered = true;
      break;
    case Cancel::kCancelTask + 4:
      if (route.cancel_entered && returned_lr == std::optional(address)) proof.cancel_returned = true;
      break;
    case Cancel::kWaitTask:
      if (owning && proof.cancel_returned && argument == std::optional(chosen->task | 1u))
        route.wait_entered = true;
      break;
    case Cancel::kWaitTask + 4:
      if (route.wait_entered && returned_lr == std::optional(address)) proof.task_wait_returned = true;
      break;
    case Cancel::kCloseTask:
      if (owning && proof.task_wait_returned && argument == std::optional(chosen->task | 1u))
        route.close_entered = true;
      break;
    case Cancel::kCloseTask + 4:
      if (route.close_entered && returned_lr == std::optional(address)) proof.close_returned = true;
      // The original Context retry takes this same target when it loses to
      // a real Clear. There has not been a previous-reference exchange.
      else if (route.retry_observed_empty && returned_lr != std::optional(address) &&
               proof.context == Cancel::Context::kUnobserved &&
               Dword(context.r[11]) == std::optional(0u))
        proof.context = Cancel::Context::kNoEnvelope;
      break;
    case Cancel::kStatusSettled: {
      const auto status = Dword(context.r[11]);
      if (status && *status != 997 && (proof.context == Cancel::Context::kNoEnvelope ||
          (claimed_envelope && proof.context_restored &&
           (proof.exchange == Cancel::Exchange::kEmpty || proof.close_returned))))
        proof.status_wait_returned = true;
      break;
    }
  }
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleWorkerCreate(void* raw,
    uint32_t address) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& state = *owner->state_;
  const auto frame = Actual(*context.kernel_state, context, kTitleWorkerCreate);
  constexpr uint32_t kWorkerDepth = 0x90;
  constexpr uint32_t kFromSchedule = 0x90 + 0x80 + kWorkerDepth;
  if (!frame || frame->sp > UINT32_MAX - kFromSchedule ||
      !state.CodeCurrent(kTitleWorkerCreate)) return;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *context.kernel_state->memory();
  if (Word(memory, frame->sp + kWorkerDepth - 8) != std::optional(0x816B9D44u)) return;
  const auto task = Dword(context.r[30]), item = Dword(context.r[31]);
  if (!task || !*task || *task > UINT32_MAX - 0x34 ||
      !item || !*item || *item > UINT32_MAX - 0x1C) return;

  std::lock_guard lock(state.mutex);
  if (state.retired || state.kernel != context.kernel_state) return;
  std::shared_ptr<Capture::Record> selected;
  for (const auto& weak : state.records) {
    auto record = weak.lock();
    if (!record || record->released || record->unavailable || !record->media_title_start ||
        !record->media_terminal || !record->media_title_start->pending ||
        !record->schedule_entered || record->schedule_returned || record->callback_entered ||
        record->delivery != Delivery::kQueuedTask || !record->birth_generation ||
        !record->terminal_receipt || record->task != *task || !record->envelope ||
        record->schedule.sp != frame->sp + kFromSchedule ||
        !SameThread(record->schedule, *frame)) continue;
    if (selected) return;
    selected = std::move(record);
  }
  if (!selected || Word(memory, selected->envelope + 0x18) != std::optional(*task | 1u) ||
      Word(memory, *task + 0x30) != std::optional(kCallback) ||
      Word(memory, *task + 0x34) != std::optional(selected->envelope) ||
      !NativeMediaTitleReadOrdinal::MatchesDedicatedWorker(Word(memory, *task + 8).value_or(0))) return;
  auto& media = *selected->media_title_start;
  if (address == kTitleWorkerCreateCall &&
      Dword(context.r[3]) == std::optional(*item + 0x1C) &&
      Dword(context.r[4]) == std::optional(0x10000u) &&
      Dword(context.r[5]) == std::optional(0u) &&
      Dword(context.r[6]) == std::optional(0u) &&
      Dword(context.r[7]) == std::optional(NativeMediaTitleReadOrdinal::kWorkerEntry) &&
      Dword(context.r[8]) == item &&
      Dword(context.r[9]) == std::optional(NativeMediaTitleReadOrdinal::kWorkerCreateFlags) &&
      !media.worker_create_argument) {
    media.worker_create_argument = *item;
  } else if (address == kTitleWorkerCreateReturn && media.worker_create_argument == *item &&
             frame->lr == kTitleWorkerCreateReturn && !media.worker_create_failure) {
    const auto status = Dword(context.r[3]);
    // The kernel's original ExCreateThread bridge returns negative before
    // publishing a KTHREAD. The selected mode-2 worker is initially suspended
    // and this exact negative original branch never executes the Resume path.
    if (status && int32_t(*status) < 0) media.worker_create_failure = *status;
  }
} catch (...) {}

void NativeXmsgProvenance::ObserveDashTitleTerminalInstruction(void* raw,
    uint32_t address) noexcept try {
  if (!raw || !HasActiveDashImport()) return;
  const auto cut = std::find_if(kDashCuts.begin(), kDashCuts.end(),
      [address](const auto& site) { return site.address == address; });
  if (cut == kDashCuts.end()) return;
  if (cut->function == kIdentityServiceCancel) {
    ObserveDashTitleCancelInstruction(raw, address);
    return;
  }
  if (cut->function == kTitleWorkerCreate) {
    ObserveDashTitleWorkerCreate(raw, address);
    return;
  }
  const bool start = cut->function == kStart;
  const uint32_t depth = start ? (address == kDashStartRestore ? 0 : 0xD0) : 0xA0;
  auto& context = *static_cast<cpu::ppc::PPCContext*>(raw);
  const auto owner = Lookup(context.kernel_state);
  if (!owner) return;
  auto& s = *owner->state_;
  auto frame = Actual(*context.kernel_state, context, cut->function);
  if (!frame || frame->sp > UINT32_MAX - depth) return;
  frame->sp += depth;
  auto global = global_critical_region::AcquireDirect();
  auto& memory = *context.kernel_state->memory();
  const auto saved_lr = Word(memory, frame->sp - 8);
  if (!saved_lr) return;
  frame->lr = *saved_lr;
  std::unique_lock lock(s.mutex);
  if (s.retired || s.kernel != context.kernel_state) return;
  std::shared_ptr<Capture::Record> selected;
  for (const auto& weak : s.records) {
    auto record = weak.lock();
    if (!record || record->released || record->unavailable || !record->media_title_start ||
        !record->media_terminal || !record->start_entered) continue;
    const auto& media = *record->media_title_start;
    if (start ? (record->start_returned || record->start != *frame)
              : (!media.complete || media.complete->frame != *frame))
      continue;
    if (selected) return;
    selected = std::move(record);
  }
  if (!selected) return;
  auto& record = *selected;
  auto& media = *record.media_title_start;
  auto& terminal = *record.media_terminal;
  const auto overlap = record.producer.overlap;
  const auto value = Dword(context.r[3]);
  if (start) {
    const auto envelope = Dword(context.r[30]);
    const auto requested = Dword(context.r[27]);
    const auto result = Dword(context.r[28]);
    switch (address) {
      case kDashStartAppNotFound:
        if (!record.envelope) media.no_packet = true;
        break;
      case kDashStartCopyReturned:
        if (value && int32_t(*value) < 0 && !record.envelope) media.no_packet = true;
        break;
      case kTitleStartPendingStored:
        if (record.envelope && record.copy_serial && envelope == std::optional(record.envelope) &&
            requested == std::optional(overlap) && Word(memory, overlap) == std::optional(997u) &&
            Word(memory, overlap + 8) == std::optional(record.envelope) &&
            Word(memory, record.envelope + 8) == std::optional(overlap) &&
            Word(memory, record.envelope + 0x10) == std::optional(0u) &&
            Word(memory, record.envelope + 0x14) == std::optional(0u)) media.pending = true;
        break;
      case kDashStartScheduleReturned:
        if (media.pending && record.schedule_entered && !media.schedule_result && value)
          media.schedule_result = *value;
        break;
      case kDashStartFailureRefsReleased:
        if (media.pending && envelope == std::optional(record.envelope) &&
            requested == std::optional(overlap) && result && int32_t(*result) < 0 &&
            Word(memory, overlap + 8) == std::optional(0u)) terminal.failed_context_restored = true;
        break;
      case kTitleStartFailureStatusStored:
        if (terminal.failed_context_restored && requested == std::optional(overlap) &&
            Word(memory, overlap) == std::optional(0x65Bu)) terminal.failed_status_published = true;
        break;
      case kTitleStartFree:
        if (record.envelope && value == std::optional(record.envelope) &&
            envelope == value && result && int32_t(*result) < 0 &&
            Word(memory, record.envelope + 0x18) == std::optional(0u))
          media.failed_free_entered = true;
        break;
      case kDashStartFreeReturned:
        if (media.failed_free_entered && record.revoked && envelope == std::optional(record.envelope) &&
            Dword(context.lr) == std::optional(kDashStartFreeReturned)) terminal.envelope_free_returned = true;
        break;
      case kDashStartRestore:
        if (!value || value != result || media.start_restore_result) break;
        media.start_restore_result = *value;
        // Classify this original path independently of resource retirement.
        // A post-birth failure with a tagged output can still own the packet.
        terminal.submission = NativeMediaTitleReadTermination::ClassifyStart(*value,
            media.pending, media.no_packet, bool(record.envelope), bool(record.birth_generation),
            bool(record.terminal_receipt), media.schedule_result, media.allocation_failure);
        break;
    }
    return;
  }

  auto& complete = *media.complete;
  auto& completion = *terminal.completion;
  if (Dword(context.r[31]) != std::optional(record.envelope) || !record.envelope) return;
  using Exchange = Capture::Record::MediaTerminal::TaskExchange;
  switch (address) {
    case kDashCompletePublished: {
      if (Dword(context.r[30]) != std::optional(overlap) || completion.result_published) break;
      const auto status = Dword(context.r[28]);
      const auto length = Dword(context.r[26]);
      const auto extended = Dword(context.r[27]);
      if (!status || !length || !extended) break;
      // The matched Complete just executed the actual Status store. Its
      // pinned instructions cleared Context and stored Length/Extended using
      // these registers. The idle eventless request has no other user fields.
      // Do not reread the client's memory, which may belong to the successor.
      const std::array<uint32_t, 7> result{*status, *length, 0, 0, 0, 0, *extended};
      if (!media.request.MatchesPublishedResult(complete.provider[0], complete.provider[1],
                                                complete.provider[2], result)) break;
      completion.result_published = true;
      record.dash_read_destination.store(DashReadDestination::kPublished, std::memory_order_release);
      auto* kernel = s.kernel;
      lock.unlock();
      global.unlock();
      NativeMediaService::ReleaseDashTitleReadClientBacking(kernel, Capture(std::move(selected)));
      return;
    }
    case kTitleCompleteTaskExchange: {
      const auto previous = Dword(context.r[9]);
      if (!completion.result_published || completion.exchange != Exchange::kUnobserved || !previous) break;
      if (!*previous) completion.exchange = Exchange::kEmpty;
      else if (record.task && *previous == (record.task | 1u)) completion.exchange = Exchange::kOwnReference;
      break;
    }
    case kDashCompleteClose:
      if (completion.exchange == Exchange::kOwnReference && value == std::optional(record.task | 1u))
        complete.close_entered = true;
      break;
    case kDashCompleteCloseReturned:
      if (complete.close_entered && Dword(context.lr) == std::optional(kDashCompleteCloseReturned))
        completion.close_returned = true;
      break;
    case kTitleCompleteFree:
      if (value == std::optional(record.envelope) &&
          (completion.exchange == Exchange::kEmpty || completion.close_returned)) complete.free_entered = true;
      break;
    case kDashCompleteFreeReturned:
      if (complete.free_entered && record.revoked && Dword(context.lr) == std::optional(kDashCompleteFreeReturned))
        terminal.envelope_free_returned = true;
      break;
  }
} catch (...) {}

void NativeXmsgProvenance::ObserveDashCompleteEntry(void* raw) noexcept try {
 if (kDashTitleReadOwnsRetirement) ObserveDashTitleCompleteEntry(raw);
 if(!HasActiveDashImport() || !raw)return;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 if(Dword(c.lr)!=std::optional(0x81706798u))return;
 const auto owner=Lookup(c.kernel_state);if(!owner)return;
 auto& s=*owner->state_;
 std::shared_ptr<Capture::Record> r;
 State::TerminalNotices notices;
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || !s.kernel ||
      (!s.config.dash_import_dispatch && !s.config.dash_video_dispatch))return;
  const auto frame=Actual(*s.kernel,c,kIdentityServiceComplete);
  if(!frame)return;
  r=s.Unique(notices, [&](const auto& item){
    return item.UsesPrivateWait() && item.callback_entered && !item.dash.completion.function &&
        SameThread(*frame,item.callback) && Dword(c.r[3])==std::optional(item.dash.overlap);
  });
 }
 // Only imported FA records match. No SAVE observer can be bound here.
 State::DeliverTerminalNotices(std::move(notices));
 if(!r)return;
 // Validate the complete original body once for this admitted completion.
 // Entry has not modified r4/r5 or the private overlap yet.
 if(!s.CodeCurrent(kIdentityServiceComplete))return;
 const auto fact=CurrentDispatch(raw,Capture(r));
 if(!fact || fact->delivery!=Delivery::kQueuedTask || fact->provider_callback!=0x816FF868 ||
    fact->provider_message!=0x80000007 || fact->provider_argument!=fact->envelope ||
    fact->app!=0xFA || fact->message!=r->producer.message || !fact->task ||
    (r->media_video_start && (!fact->task->original_queued_flags ||
      !NativeMediaTitleReadOrdinal::MatchesDedicatedWorker(*fact->task->original_queued_flags))))return;
 const auto status=Dword(c.r[4]),extended=Dword(c.r[5]);
 if(!status || (*status!=0 && *status!=0x65B) || !extended)return;
 std::lock_guard lock(s.mutex);
 if(!s.Live(*r) || !r->dash.pending || !r->dash.event_ref ||
    r->native_overlap!=r->dash.overlap ||
    r->dash.completion.function || !s.kernel)return;
 const auto frame=Actual(*s.kernel,c,kIdentityServiceComplete);
 if(!frame || !s.CurrentProvider(*r,*frame,XThread::GetCurrentThread()) ||
    Dword(c.r[3])!=std::optional(r->dash.overlap))return;
 r->dash.completion=*frame;
 r->dash.backend_status=*status;
 r->dash.extended=*extended;
}catch(...){}

void NativeXmsgProvenance::ObserveDashTerminalInstruction(void* raw,uint32_t address) noexcept try {
 if (kDashTitleReadOwnsRetirement) ObserveDashTitleTerminalInstruction(raw, address);
 if(!HasActiveDashImport() || !raw)return;
 const auto cut=std::find_if(kDashCuts.begin(),kDashCuts.end(),
     [address](const auto& site){return site.address==address;});
 if(cut==kDashCuts.end() || cut->function==kIdentityServiceCancel ||
    cut->function==kTitleWorkerCreate)return;
 const bool caller=cut->function==kStart;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 const auto owner=Lookup(c.kernel_state);if(!owner)return;
 auto& s=*owner->state_;
 struct Exit {State& state;bool entered=false;
  ~Exit(){if(entered){std::lock_guard lock(state.mutex);state.LeaveHookLocked();}}
 } exit{s};
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || (!s.config.dash_import_dispatch && !s.config.dash_video_dispatch) ||
      !s.kernel || s.hooks==SIZE_MAX)return;
  ++s.hooks;exit.entered=true;
 }
 // Original Start/Complete entry pinned the function while the root was
 // live. Compile-time instruction cuts plus the retained exact frame identify
 // the continuation without rehashing native text on each terminal edge.
 auto body=Actual(*s.kernel,c,cut->function);
 const uint32_t depth=caller?(address==kDashStartRestore?0u:0xD0u):0xA0u;
 if(!body || body->sp>UINT32_MAX-depth)return;
 body->sp+=depth;
 const auto value=Dword(c.r[3]);
 // ReadNativeWaitSnapshot uses GCRC. Respect the established GCRC -> State
 // order whenever a cut also reads packet/overlap words.
 auto read=global_critical_region::AcquireDirect();
 // A real intervening BL changes the live PPC LR. Both pinned prologues
 // saved incoming r12 at original SP-8; use that original frame identity.
 const auto saved_lr=Word(*s.kernel->memory(),body->sp-8);
 if(!saved_lr)return;
 body->lr=*saved_lr;
 std::lock_guard lock(s.mutex);
 std::shared_ptr<Capture::Record> selected;
 for(const auto& weak:s.records) {
  auto r=weak.lock();
  if(!r || r->released || !r->UsesPrivateWait() || !r->start_entered ||
     (caller?r->start!=*body:r->dash.completion!=*body))continue;
  if(selected)return; // Ambiguity never earns a positive receipt.
  selected=std::move(r);
 }
 if(!selected)return;
 auto& d=selected->dash;
 auto& memory=*s.kernel->memory();
 const uint32_t sp=body->sp-depth;
 switch(address) {
  case kDashStartCopyReturned:
   if(value && int32_t(*value)<0)d.no_packet=true;
   break;
  case kDashStartAppNotFound:
   d.no_packet=true;
   break;
  case kDashStartEventCreated: {
   if(d.create_seen || !value || sp>UINT32_MAX-0x78)break;
   d.create_seen=true;
   if(int32_t(*value)<0)d.event_result_known=true;
   else {
    d.event=Word(memory,sp+0x6C).value_or(0);
    if(d.event){d.overlap=sp+0x60;d.event_result_known=true;}
   }
   break;
  }
  case kDashStartPending:
   if(d.event && d.overlap && selected->envelope &&
      Dword(c.r[27])==std::optional(d.overlap) && Dword(c.r[30])==std::optional(selected->envelope) &&
      Word(memory,selected->envelope+8)==std::optional(d.overlap) &&
      Word(memory,d.overlap+8)==std::optional(selected->envelope) &&
      Word(memory,selected->envelope+0x14)==std::optional(0u)) {
    d.event_ref=Word(memory,selected->envelope+0x10).value_or(0);
    d.pending=bool(d.event_ref);
   }
   break;
  case kDashStartScheduleReturned:
   if(d.pending && selected->schedule_entered && selected->delivery==Delivery::kQueuedTask &&
      !d.schedule_returned && value) {
    d.schedule_returned=true;d.schedule_failed=int32_t(*value)<0;
    // This original BA440 return can propagate the exact allocator failure.
    // Missing birth metadata or a later worker/queue failure cannot do so.
    d.schedule_refused_before_birth=d.schedule_failed && !selected->birth_generation &&
        d.allocator_failure==value;
   }
   break;
  case kDashStartWaitReturned: {
   const auto status = d.overlap ? Word(memory, d.overlap) : std::nullopt;
   if(d.schedule_returned && !d.schedule_failed && d.overlap &&
      Dword(c.r[27])==std::optional(d.overlap) &&
      (status==std::optional(0u) || status==std::optional(0x65Bu))) {
    auto& video = selected->media_video_start;
    if (!video) {
     d.wait_returned = true;
    } else if (value == status && d.published &&
               Word(memory, d.overlap + 0x18) == std::optional(d.extended)) {
     video->extended_after_wait = d.extended;
     d.wait_returned = true;
    }
   }
   break;
  }
  case VideoStart::kTlsStoreReturned:
   if (auto& video = selected->media_video_start; video &&
       d.wait_returned && video->extended_after_wait &&
       body->pcr && body->pcr <= UINT32_MAX - 0x150 &&
       Word(memory, body->pcr + 0x150) == std::optional(0u)) {
    const auto tls = Word(memory, body->pcr + 0x100);
    if (tls && *tls && *tls <= UINT32_MAX - 0x160 &&
        Word(memory, *tls + 0x160) == video->extended_after_wait)
      video->tls_returned = true;
   }
   break;
  case kDashStartFailureRefsReleased:
   if(d.pending && Dword(c.r[28]) && int32_t(*Dword(c.r[28]))<0 &&
      Dword(c.r[30])==std::optional(selected->envelope))
    d.failure_refs_released=true;
   break;
  case kDashStartCloseReturned:
   if(d.event && value && int32_t(*value)>=0 && Dword(c.r[27])==std::optional(d.overlap))
    d.handle_closed=true;
   break;
  case kDashStartFreeReturned:
   if(selected->envelope && Dword(c.r[30])==std::optional(selected->envelope))
    d.packet_freed=true;
   break;
  case kDashStartRestore:
   if(!d.start_restore && value && Dword(c.r[28])==value) {
    d.return_status=*value;d.start_restore=true;
   }
   break;
  case kDashCompletePublished:
   if(d.pending && Dword(c.r[30])==std::optional(d.overlap) &&
      Dword(c.r[31])==std::optional(selected->envelope) &&
      Word(memory,d.overlap)==std::optional(d.backend_status) &&
      Word(memory,d.overlap+0x18)==std::optional(d.extended))
    d.published=true;
   break;
  case kDashCompleteSignalReturned:
   if(d.published && Dword(c.r[31])==std::optional(selected->envelope) &&
      Word(memory,selected->envelope+0x10)==std::optional(d.event_ref))
    d.signalled=true;
   break;
  case kDashCompleteEventReleaseReturned:
   if(d.signalled)d.event_ref_released=true;
   break;
  case kDashCompleteClose:
   if(d.event_ref_released && selected->task && value==std::optional(selected->task|1u) &&
      Dword(c.r[31])==std::optional(selected->envelope))
    d.task_close_entered=true;
   break;
  case kDashCompleteCloseReturned:
   if(d.task_close_entered)d.task_ref_closed=true;
   break;
  case kDashCompleteFreeReturned:
   if(d.task_ref_closed && Dword(c.r[31])==std::optional(selected->envelope))
    d.packet_freed=true;
   break;
 }
}catch(...){}

void NativeXmsgProvenance::ObserveDashCallbackReturn(void* raw) noexcept try {
 if(!HasActiveDashImport() || !raw)return;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 const auto task=Dword(c.r[31]);
 if(Dword(c.lr)!=std::optional(0x816B8B64u) || !task || !*task)return;
 // This builtin runs immediately before the neutral ledger settles the
 // same common post-BL cut. CurrentTaskExecution still proves its selected
 // birth and callback operands, even though generic packet facts closed.
 const auto actual=NativeProfileIdentityOwner::CurrentTaskExecution(raw,*task);
 if(!actual || actual->callback!=kCallback || actual->callback_lr!=0x816B8B64u ||
    Dword(c.r[1])!=std::optional(actual->body_sp))return;
 const auto owner=Lookup(c.kernel_state);if(!owner)return;
 auto& s=*owner->state_;
 std::shared_ptr<Capture::Record> record;
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || !s.kernel)return;
  for(const auto& weak:s.records) {
   auto r=weak.lock();
   if(!r || r->released || !r->execution || !SameExecution(*r->execution,*actual))continue;
   const bool imported = r->UsesPrivateWait() && r->dash.packet_freed;
   const bool public_read = kDashTitleReadOwnsRetirement && r->media_title_start &&
       r->media_terminal && r->media_terminal->envelope_free_returned;
   if (!imported && !public_read) continue;
   if(record)return;
   record=std::move(r);
  }
  if(!record)return;
  if (record->media_title_start) record->media_terminal->worker_callback_returned = true;
  else record->dash.callback_returned = true;
 }
 Capture observed(std::move(record));
 if (kDashTitleReadOwnsRetirement && observed.record_->media_title_start)
   NotifyDashTitleReadIfRetired(observed);
 else if (observed.record_->media_video_start)
   NotifyDashVideoIfRetired(observed);
 else RetireDashIfJoined(observed);
}catch(...){}

void NativeXmsgProvenance::ObserveEntry(void* raw,uint64_t address) noexcept {
 if(!raw || address>UINT32_MAX || !HooksFunction(uint32_t(address)))return;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 if(uint32_t(address)==kIdentityServiceComplete){
  (void)NativeProfileIdentityOwner::ObserveIdentityServiceFastBoundary(raw,uint32_t(address),false);
  ObserveDashCompleteEntry(raw);
  return;
 }
 if(uint32_t(address)==kFree && NativeProfileIdentityOwner::ObserveIdentityServiceFastBoundary(
      raw,uint32_t(address),false))return;
 const auto owner=Lookup(c.kernel_state);if(!owner)return;auto& s=*owner->state_;
 State::TerminalHookExit exit{s};
 std::shared_ptr<Capture::Record> touched;
 const auto at=uint32_t(address);
 try {
  {
   std::lock_guard lock(s.mutex);s.Prune();
   const bool identity_boundary=at==kIdentityServiceProducer || at==kIdentityServiceAccept ||
       at==kIdentityServiceComplete || at==kIdentityServiceCancel || at==kStartWrapper || at==kFree;
   if(s.retired || !s.kernel || (s.records.empty() && !identity_boundary) || s.hooks==SIZE_MAX)return;
   ++s.hooks;exit.entered=true;
  }
  const auto frame=Actual(*s.kernel,c,at);
  if(!frame){if(at==kInvoke){std::lock_guard lock(s.mutex);s.provider_overflow=true;}return;}
  const auto* thread=XThread::GetCurrentThread();
  // Task-only authenticates these complete bodies. This component observes
  // their real scalar ancestry; it does not install a second Task protocol.
  const bool task_function=at==kSchedule || at==kInline || at==kAllocate;
  if(!task_function && !s.CodeCurrent(at)){
   if(at==kInvoke){std::lock_guard lock(s.mutex);s.provider_overflow=true;}return;
  }
  if(at==kIdentityServiceProducer || at==kIdentityServiceAccept ||
     at==kIdentityServiceComplete || at==kIdentityServiceCancel){
   if (kDashTitleReadOwnsRetirement && at == kIdentityServiceCancel)
     ObserveDashTitleNativeCancelEntry(raw);
   NativeProfileIdentityOwner::ObserveIdentityServiceBoundary(raw,at,false);return;
  }
  if(at==kStartWrapper){
   const auto origin=NativeProfileIdentityOwner::CaptureIdentityServiceStart(raw);
   if(origin){
    ProducerFields p;p.root=s.root;p.producer={frame->thread,frame->pcr,frame->sp,frame->lr,kIdentityServiceProducer};
    p.producer_instruction=0x8183099C;p.wrapper=kStartWrapper;p.form=Form::kDirectStart;
    p.app=0xFC;p.message=0x58001;p.argument=uint32_t(c.r[6]);p.argument_bytes=0x568;
    if(auto capture=Begin(raw,AuthenticatedProducer(p,origin))){
     auto link=std::shared_ptr<NativeXmsgIdentityServiceLink>(new NativeXmsgIdentityServiceLink);
     link->capture_=std::move(*capture);NativeProfileIdentityOwner::BindIdentityServiceLink(origin,std::move(link));
    }
   }
  }
  if(at==kFree){
   NativeProfileIdentityOwner::ObserveIdentityServiceBoundary(raw,at,false);
   const auto pointer=Dword(c.r[3]);if(!pointer)return;
   std::lock_guard lock(s.mutex);
   for (const auto& weak : s.records) {
    const auto record = weak.lock();
    if (!record || record->released || !record->music_process ||
        record->envelope != *pointer || !record->envelope) continue;
    if ((record->callback_entered && EnteredFrom(*frame, record->callback, 0x816A2CD4, 0x80)) ||
        (record->start_entered && EnteredFrom(*frame, record->start, 0x816A30D4,
                                              MusicTransport::kProcessFrameBytes)))
      record->music_process->envelope_free_entered = true;
   }
   s.Revoke(*pointer, exit.notices);
   return; // Revocation, never a native free/completion/refcount receipt.
  }
  if (at == MusicTransport::kProcessCall) {
   std::lock_guard lock(s.mutex);
   const auto record = s.Unique(exit.notices, [&](const auto& candidate) {
    return candidate.music_process && candidate.producer_thread == thread &&
        !candidate.start_entered && frame->lr == kHostGuestCallReturn &&
        SameThread(*frame, candidate.producer.producer) &&
        uint64_t(frame->sp) + cpu::kGuestCallExecuteStackPadding == candidate.producer.producer.sp;
   });
   if (!record) return;
   const auto& producer = record->producer;
   if (Dword(c.r[3]) != producer.app || Dword(c.r[4]) != producer.message ||
       Dword(c.r[5]) != producer.argument || Dword(c.r[6]) != producer.argument_bytes) {
    s.Invalidate(*record, exit.notices);
    return;
   }
   record->start = *frame;
   record->start_entered = true;
   ++record->version;
   return;
  }
  if(at==kRequest || at==kRequestEx || at==kStartWrapper){
   std::unique_lock lock(s.mutex);
   auto record=s.Unique(exit.notices, [&](const auto& r){
    if(r.imported_start)return s.ImportedWrapperFrame(r,c,*frame,thread);
    return r.producer_thread==thread && !r.wrapper_entered && r.producer.wrapper==at &&
       EnteredFrom(*frame,r.producer.producer,r.producer.producer_instruction,0);
   });
   if(record && record->imported_start){
    touched=record;
    const auto version=record->version;
    const auto expected=record->imported_start->title;
    const uint64_t required_foreground=record->imported_start->foreground_generation;
    lock.unlock();
    uint64_t foreground_generation=0;
    const auto title=CurrentFlashImportTitle(c,foreground_generation,true);
    const bool current=title && foreground_generation==required_foreground &&
        Module{title->hmodule_ptr(),title->load_generation()}==expected;
    lock.lock();
    if(record->version!=version || !s.ImportedWrapperFrame(*record,c,*frame,thread))return;
    if(!current || !s.PublicArguments(*record,c,true)){s.Invalidate(*record, exit.notices);return;}
    record->wrapper=*frame;record->wrapper_entered=true;++record->version;return;
   }
   bool inner=false;
   if(!record && at==kRequest){
    record=s.Unique(exit.notices, [&](const auto& r){return r.producer_thread==thread &&
      r.producer.wrapper==kRequestEx && r.wrapper_entered && !r.wrapper_returned &&
      !r.inner_entered && EnteredFrom(*frame,r.wrapper,0x816A327C,0x90);});inner=bool(record);
   }
   if(!record)return;touched=record;
   if(!s.PublicArguments(*record,c,record->producer.form==Form::kDirectStart)){
    s.Invalidate(*record, exit.notices);return;
   }
   if(inner){record->inner_wrapper=*frame;record->inner_entered=true;}
   else {record->wrapper=*frame;record->wrapper_entered=true;}
   ++record->version;return;
  }
  if(at==kStart){
   std::optional<decltype(global_critical_region::AcquireDirect())> media_memory;
   if (kDashTitleReadOwnsRetirement &&
       (frame->lr == NativeMediaTitleReadOrdinal::kStart + 4 ||
        frame->lr == kHostGuestCallReturn)) {
    // Keep the alias/packet read's GCRC -> metadata lock order. The disabled
    // or unrelated common Start route does not acquire a new allocator lock.
    media_memory.emplace(global_critical_region::AcquireDirect());
   }
   std::lock_guard lock(s.mutex);
   const auto r=s.Unique(exit.notices, [&](const auto& r){
    if (r.media_video_start) {
     return r.producer.form == Form::kMediaVideoStartEx && r.producer_thread == thread &&
         r.media_video_start->origin.context_ == raw && !r.start_entered &&
         frame->lr == kHostGuestCallReturn && SameThread(*frame, r.producer.producer) &&
         r.producer.producer.sp >= cpu::kGuestCallExecuteStackPadding &&
         frame->sp == r.producer.producer.sp - cpu::kGuestCallExecuteStackPadding;
    }
    if (r.media_title_start) {
     return r.producer.form == Form::kMediaTitleStartEx && r.producer_thread == thread &&
         !r.start_entered && EnteredFrom(*frame, r.producer.producer, r.producer.producer_instruction, 0);
    }
    if(r.producer_thread!=thread || !r.wrapper_entered || r.wrapper_returned || r.start_entered)return false;
    if(r.producer.form==Form::kDirectStart || r.producer.form==Form::kImportedStart)
     return SameThread(*frame,r.wrapper) &&
      frame->sp==r.wrapper.sp && frame->lr==r.wrapper.lr;
    if(r.producer.wrapper==kRequestEx && !r.inner_entered)
     return EnteredFrom(*frame,r.wrapper,0x816A3230,0x90);
    const auto& parent=r.inner_entered?r.inner_wrapper:r.wrapper;
    return !r.inner_returned && EnteredFrom(*frame,parent,0x816A318C,0x80);
   });
   if(!r)return;touched=r;
   if (r->media_title_start && !DashTitleMediaStartArguments(*s.kernel->memory(), c,
           r->media_title_start->ordinal_sp, frame->lr, r->media_title_start->request)) {
    s.Invalidate(*r, exit.notices);
    return;
   }
   const auto options=Dword(c.r[8]);
   if (r->media_video_start) {
    const auto& origin = r->media_video_start->origin;
    if (DashVideoArguments(*s.kernel->memory(), c, origin.frame(), origin.arguments()) !=
        std::optional(origin.words())) { s.Invalidate(*r, exit.notices); return; }
   }
   const uint32_t expected_options = r->media_video_start ?
       r->media_video_start->origin.arguments()[5] :
       r->media_title_start ? frame->sp + 0x58 :
       frame->lr == 0x816A3234 ? frame->sp + 0x50 : 0;
   if(!s.PublicArguments(*r,c,true) || !options || *options!=expected_options){s.Invalidate(*r, exit.notices);return;}
   r->start=*frame;r->start_entered=true;r->parameters=*options;++r->version;return;
  }
  if(at==kCopy){
   std::lock_guard lock(s.mutex);
   const auto r=s.Unique(exit.notices, [&](const auto& r){return r.producer_thread==thread &&
      r.start_entered && !r.start_returned && !r.copy_entered &&
      EnteredFrom(*frame,r.start,0x816A2D2C,0xD0);});
   if(!r)return;touched=r;
   if(Dword(c.r[3])!=std::optional(r->producer.argument) ||
      Dword(c.r[4])!=std::optional(r->producer.argument_bytes) ||
      frame->sp>UINT32_MAX-0x50 || Dword(c.r[5])!=std::optional(frame->sp+0x50)){
    s.Invalidate(*r, exit.notices);return;
   }
   r->copier=*frame;r->copy_output=frame->sp+0x50;r->copy_entered=true;++r->version;return;
  }
  if (at == kSchedule && frame->lr == MusicTransport::kScheduleReturn) {
   // ProcessCall builds its envelope inline. The native schedule boundary is
   // the first point where the copied packet and its original owner coincide.
   const auto envelope = Dword(c.r[4]);
   std::shared_ptr<Capture::Record> record;
   uint64_t version = 0;
   {
    std::lock_guard lock(s.mutex);
    record = s.Unique(exit.notices, [&](const auto& candidate) {
     return candidate.music_process && candidate.producer_thread == thread &&
         candidate.start_entered && !candidate.start_returned && !candidate.schedule_entered &&
         EnteredFrom(*frame, candidate.start, MusicTransport::kScheduleReturn - 4,
                     MusicTransport::kProcessFrameBytes);
    });
    if (record) version = record->version;
   }
   if (!record) return;
   touched = record;
   std::array<uint8_t, kEnvelopeBytes + MusicTransport::kMaxPacketBytes> storage{};
   const auto packet = std::span(storage).first(kEnvelopeBytes + record->producer.argument_bytes);
   const bool readable = envelope &&
       internal::ReadNativeWaitSnapshot(*s.kernel->memory(), *envelope, packet);
   std::lock_guard lock(s.mutex);
   if (!s.Live(*record) || record->version != version) return;
   if (!readable || (*envelope & 3) || Dword(c.r[3]) != kCallback || Dword(c.r[5]) != 0u ||
       Dword(c.r[6]) != frame->sp + MusicTransport::kTaskOutput ||
       Value(packet, 0) != record->producer.app || Value(packet, 4) != record->producer.message ||
       Value(packet, 8) || Value(packet, 12) != *envelope + kEnvelopeBytes) {
    s.Invalidate(*record, exit.notices);
    return;
   }
   const auto expected = std::span(record->music_process->words).first(
       record->producer.argument_bytes / sizeof(uint32_t));
   for (size_t i = 0; i < expected.size(); ++i) {
    if (Value(packet, kEnvelopeBytes + i * 4) != expected[i]) {
     s.Invalidate(*record, exit.notices);
     return;
    }
   }
   auto payload = std::make_shared<const std::vector<uint8_t>>(
       packet.begin() + kEnvelopeBytes, packet.end());
   record->copy_entered = true;
   if (!s.BindCopiedPayload(*record, record->version, true, true, *envelope,
                            *envelope + kEnvelopeBytes, std::move(payload), exit.notices)) return;
   record->schedule = *frame;
   record->schedule_entered = true;
   record->delivery = Delivery::kQueuedTask;
   ++record->version;
   return;
  }
  if(at==kSchedule || at==kInline){
   std::lock_guard lock(s.mutex);
   const auto r=s.Unique(exit.notices, [&](const auto& r){return r.producer_thread==thread &&
      r.start_entered && !r.start_returned && r.copy_returned && r.envelope &&
      !r.schedule_entered && EnteredFrom(*frame,r.start,at==kSchedule?0x816A2EC4:0x816A2EB4,0xD0);});
   if(!r)return;touched=r;
   if(((r->media_title_start || r->media_video_start) && at != kSchedule) ||
      Dword(c.r[3])!=std::optional(kCallback) || Dword(c.r[4])!=std::optional(r->envelope) ||
      Dword(c.r[5])!=std::optional(r->parameters) ||
      (at==kSchedule && Dword(c.r[6])!=std::optional(r->envelope+0x18))){s.Invalidate(*r, exit.notices);return;}
   r->schedule=*frame;r->schedule_entered=true;
   r->delivery=at==kSchedule?Delivery::kQueuedTask:Delivery::kInlineTask;++r->version;return;
  }
  if(at==kCallback){
   const auto packet=Dword(c.r[3]);if(!packet)return;
   {
    std::lock_guard lock(s.mutex);
    touched=s.Unique(exit.notices, [&](const auto& r){return r.envelope==*packet && r.task && r.birth_generation &&
      r.schedule_entered && !r.callback_entered;});
   }
   if(!touched)return;
   const auto actual=NativeProfileIdentityOwner::CurrentTaskExecution(&c,touched->task);
   std::array<uint8_t,kEnvelopeBytes> header{};
   const bool valid=actual && s.Execution(*touched,*actual) &&
     actual->thread==frame->thread && actual->pcr==frame->pcr && actual->body_sp==frame->sp &&
     actual->callback_lr==frame->lr &&
     (!(touched->media_title_start || touched->media_video_start) ||
      (actual->original_queued_flags &&
       NativeMediaTitleReadOrdinal::MatchesDedicatedWorker(*actual->original_queued_flags))) &&
     internal::ReadNativeWaitSnapshot(*s.kernel->memory(),*packet,header) &&
     Value(header,0)==touched->producer.app && Value(header,4)==touched->producer.message &&
     Value(header,12)==touched->copied_argument;
   std::lock_guard lock(s.mutex);
   if(!s.Live(*touched))return;
   if(!valid || touched->callback_entered ||
      (touched->media_video_start &&
       (!touched->dash.pending || Value(header,8) != touched->dash.overlap))) {
    s.Invalidate(*touched, exit.notices);return;
   }
   touched->execution=*actual;touched->callback=*frame;touched->callback_entered=true;
   touched->native_overlap=Value(header,8);++touched->version;return;
  }
  if(at==kInProcess){
   std::lock_guard lock(s.mutex);
   const auto r=s.Unique(exit.notices, [&](const auto& r){
    if(r.producer_thread!=thread || r.producer.form!=Form::kRequestWrapper ||
       !r.wrapper_entered || r.wrapper_returned || r.inprocess_entered)return false;
    const auto& parent=r.inner_entered?r.inner_wrapper:r.wrapper;
    return parent.function==kRequest && !r.inner_returned && EnteredFrom(*frame,parent,0x816A316C,0x80);
   });
   if(!r)return;touched=r;
   if(thread->native_frame_thread_identity().process_type!=X_PROCTYPE_SYSTEM || r->producer.overlap ||
      Dword(c.r[3])!=std::optional(r->producer.app) || Dword(c.r[4])!=std::optional(r->producer.message) ||
      Dword(c.r[5])!=std::optional(r->producer.argument) || Dword(c.r[6])!=std::optional(0u)){
    s.Invalidate(*r, exit.notices);return;
   }
   r->inprocess=*frame;r->inprocess_entered=true;r->delivery=Delivery::kDirectInProcess;++r->version;return;
  }
  if(at==0x816A2B90 || at==0x816A2C08){
   std::lock_guard lock(s.mutex);
   const bool direct=at==0x816A2B90;
   const auto r=s.Unique(exit.notices, [&](const auto& r){return direct?
     r.producer_thread==thread && r.inprocess_entered && !r.inprocess_returned && !r.shared_entered &&
       EnteredFrom(*frame,r.inprocess,0x816A2FD8,0x80):
     r.callback_entered && !r.callback_returned && !r.controls_entered &&
       EnteredFrom(*frame,r.callback,0x816A2CBC,0x80);});
   if(!r)return;touched=r;
   const auto object=Dword(c.r[3]);
   if(!object || !*object || (*object&3) ||
      (direct && (Dword(c.r[4])!=std::optional(r->producer.message) ||
        Dword(c.r[5])!=std::optional(r->producer.argument) || Dword(c.r[6])!=std::optional(0u))) ||
      (!direct && Dword(c.r[4])!=std::optional(r->envelope))){s.Invalidate(*r, exit.notices);return;}
   r->provider_object=*object;
   if(direct){r->shared=*frame;r->shared_entered=true;}
   else {r->controls=*frame;r->controls_entered=true;}
   ++r->version;return;
  }
  if(at==kInvoke){
   const auto object=Dword(c.r[3]),message=Dword(c.r[4]),argument=Dword(c.r[5]),bytes=Dword(c.r[6]);
   std::lock_guard lock(s.mutex);
   if(s.providers.size()>=kProviderDepthLimit || !s.next_provider || s.next_provider==UINT64_MAX){
    s.provider_overflow=true;return; // No older provider fact can become current.
   }
   State::Provider boundary{*frame,thread};boundary.serial=s.next_provider++;
   if(object && message && argument && bytes){
    boundary.object=*object;boundary.message=*message;boundary.argument=*argument;boundary.bytes=*bytes;
    touched=s.Unique(exit.notices, [&](const auto& r){
     if(r.provider_object!=*object || std::any_of(s.providers.begin(),s.providers.end(),
         [&](const auto& older){return !older.returned && older.record.lock().get()==&r;}))return false;
     if(r.delivery==Delivery::kDirectInProcess)return r.producer_thread==thread &&
       r.shared_entered && !r.shared_returned && EnteredFrom(*frame,r.shared,0x816A2BE4,0x90) &&
       *message==r.producer.message && *argument==r.producer.argument && !*bytes;
     if(!r.controls_entered || r.controls_returned || !r.execution ||
        !SameThread(*frame,r.callback) || r.next_control>=3)return false;
     constexpr uint32_t calls[]={0x816A2C34,0x816A2C4C,0x816A2C64};
     constexpr uint32_t messages[]={0x8000000B,0x80000007,0x8000000C};
     return EnteredFrom(*frame,r.controls,calls[r.next_control],0x70) &&
       *message==messages[r.next_control] && *argument==(r.next_control==1?r.envelope:0) && !*bytes;
    });
    if(touched){boundary.record=touched;if(touched->delivery!=Delivery::kDirectInProcess)++touched->next_control;}
   }else boundary.unavailable=true;
   // Even an unadmitted nested provider is a real shadow boundary. It never
   // inherits or searches backwards for an older matching app/message.
   s.providers.push_back(std::move(boundary));return;
  }
 }catch(...){
  {std::lock_guard lock(s.mutex);
   if(touched){s.Invalidate(*touched, exit.notices);++touched->version;}
   if(at==kInvoke)s.provider_overflow=true; // Lost shadow cannot lend an older fact.
  }
  // Observation failure does not deny/replace original native execution.
 }
}

void NativeXmsgProvenance::ObserveInstruction(void* raw,uint32_t address) noexcept {
 if(!raw || address!=kSites[0].address)return;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 const auto owner=Lookup(c.kernel_state);if(!owner)return;auto& s=*owner->state_;
 State::TerminalHookExit exit{s};
 std::shared_ptr<Capture::Record> record;uint64_t serial=0,version=0;
 try {
  {
   std::lock_guard lock(s.mutex);
   if(s.retired || !s.kernel || s.records.empty() || s.hooks==SIZE_MAX)return;
   ++s.hooks;exit.entered=true;
  }
  const auto body=Actual(*s.kernel,c,kInvoke);if(!body || !s.CodeCurrent(kInvoke))return;
  const auto* thread=XThread::GetCurrentThread();
  Frame parent;uint32_t object=0,message=0,argument=0,bytes=0;
  {
   std::lock_guard lock(s.mutex);const auto boundary=s.Innermost(*body,thread);
   if(!boundary || boundary->unavailable || boundary->fact || s.provider_overflow)return;
   record=boundary->record.lock();if(!record || !s.Live(*record))return;
   serial=boundary->serial;parent=boundary->frame;object=boundary->object;
   message=boundary->message;argument=boundary->argument;bytes=boundary->bytes;version=record->version;
  }
  const auto target=Dword(c.r[11]);const auto module=target?s.ModuleAt(*target):std::nullopt;
  const bool scalar=parent.sp>=0x80 && body->sp==parent.sp-0x80 &&
    SameThread(*body,parent) && target && *target && module &&
    Dword(c.r[3])==std::optional(message) && Dword(c.r[4])==std::optional(argument) &&
    Dword(c.r[5])==std::optional(bytes);
  const auto actual=record->delivery==Delivery::kDirectInProcess?
    std::optional<NativeProfileIdentityOwner::TaskExecutionObservation>{}:
    NativeProfileIdentityOwner::CurrentTaskExecution(&c,record->task);
  const bool execution=record->delivery==Delivery::kDirectInProcess ||
    (actual && record->execution && s.Execution(*record,*actual) && SameExecution(*actual,*record->execution));
  if(!scalar || !execution){std::lock_guard lock(s.mutex);s.Invalidate(*record, exit.notices);++record->version;return;}
  auto fact=std::make_shared<DispatchFact>();fact->root=s.root;fact->public_invocation=record->producer.public_invocation;
  fact->capture=record->capture;fact->copy=record->copy_serial;fact->provider_invocation=serial;
  fact->delivery=record->delivery;fact->producer=record->producer.producer;fact->wrapper=record->wrapper;
  fact->start=record->start;fact->copier=record->copier;fact->callback=record->callback;fact->provider=parent;
  fact->provider_module=*module;fact->app=record->producer.app;fact->message=record->producer.message;
  fact->original_argument=record->producer.argument;fact->original_argument_bytes=record->producer.argument_bytes;
  fact->original_overlap=record->producer.overlap;fact->envelope=record->envelope;
  fact->copied_argument=record->copied_argument;fact->copied_argument_bytes=record->producer.argument_bytes;
  fact->native_overlap=record->native_overlap;fact->copied_bytes=record->copied_bytes;
  fact->provider_object=object;fact->provider_message=message;fact->provider_argument=argument;
  fact->provider_argument2=bytes;fact->provider_callback=*target;fact->task=actual;
  {
   std::lock_guard lock(s.mutex);const auto boundary=s.Innermost(*body,thread);
   if(!boundary || boundary->serial!=serial || boundary->record.lock()!=record ||
      boundary->unavailable || boundary->fact || !s.Live(*record) || record->version!=version || s.provider_overflow)return;
   boundary->fact=std::move(fact);
  }
 }catch(...){
  if(record){std::lock_guard lock(s.mutex);s.Invalidate(*record, exit.notices);++record->version;}
 }
}

std::shared_ptr<const NativeXmsgProvenance::DispatchFact>
NativeXmsgProvenance::CurrentDispatch(void* raw,const Capture& capture) noexcept try {
 if(!raw || !capture.record_)return {};
 const auto record=capture.record_;const auto state=record->owner.lock();if(!state)return {};
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);auto& s=*state;
 struct Exit{State& state;bool entered=false;~Exit(){if(entered){std::lock_guard lock(state.mutex);state.LeaveHookLocked();}}} exit{s};
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || !s.kernel || c.kernel_state!=s.kernel || s.hooks==SIZE_MAX)return {};
  ++s.hooks;exit.entered=true;
 }
 const auto frame=Actual(*s.kernel,c,kInvoke);if(!frame || !s.CodeCurrent(kInvoke))return {};
 const auto* thread=XThread::GetCurrentThread();std::shared_ptr<const DispatchFact> fact;uint64_t version=0;
 {
  std::lock_guard lock(s.mutex);const auto current=s.CurrentProvider(*record,*frame,thread);
  if(!current)return {};
  fact=current->fact;version=record->version;
 }
 if(s.ModuleAt(fact->provider_callback)!=std::optional(fact->provider_module))return {};
 if(fact->delivery!=Delivery::kDirectInProcess){
  const auto actual=NativeProfileIdentityOwner::CurrentTaskExecution(&c,fact->task?fact->task->task:0);
  if(!actual || !fact->task || !SameExecution(*actual,*fact->task))return {};
 }
 {
  std::lock_guard lock(s.mutex);const auto current=s.CurrentProvider(*record,*frame,thread);
  if(record->version!=version || !current || current->fact!=fact)return {};
 }
 return fact;
}catch(...){return {};}

bool NativeXmsgProvenance::MatchesProviderCallbackReturn(
    void* raw, const Capture& capture, const DispatchFact& expected) noexcept try {
  if (!raw || !capture.record_ || global_critical_region::is_held_by_current_thread())
    return false;
  const auto& record = capture.record_;
  const auto state = record->owner.lock();
  if (!state) return false;
  auto& c = *static_cast<cpu::ppc::PPCContext*>(raw);
  auto& s = *state;
  State::TerminalHookExit exit{s};
  {
    std::lock_guard lock(s.mutex);
    if (s.retired || !s.kernel || c.kernel_state != s.kernel || s.hooks == SIZE_MAX)
      return false;
    ++s.hooks;
    exit.entered = true;
  }
  const auto frame = Actual(*s.kernel, c, kInvoke);
  if (!frame || !EnteredFrom(*frame, expected.provider, 0x816A2A20, 0x80) ||
      !s.CodeCurrent(kInvoke)) return false;
  const auto* thread = XThread::GetCurrentThread();
  std::lock_guard lock(s.mutex);
  const auto* provider = s.Innermost(*frame, thread);
  // A revoked request is allowed here solely to consume its old reference.
  // The still-entered provider must be the exact one that supplied the fact.
  return !s.provider_overflow && !record->released && !record->unavailable &&
         provider && !provider->unavailable && provider->frame == expected.provider &&
         provider->record.lock() == record && provider->fact.get() == &expected;
} catch (...) {
  return false;
}

void NativeXmsgProvenance::ObserveReturn(void* raw,uint64_t address) noexcept {
 if(!raw || address>UINT32_MAX || !HooksFunction(uint32_t(address)))return;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 if(uint32_t(address)==kIdentityServiceComplete){
  (void)NativeProfileIdentityOwner::ObserveIdentityServiceFastBoundary(raw,uint32_t(address),true);return;
 }
 if(uint32_t(address)==kFree && NativeProfileIdentityOwner::ObserveIdentityServiceFastBoundary(
      raw,uint32_t(address),true))return;
 const auto owner=Lookup(c.kernel_state);if(!owner)return;auto& s=*owner->state_;
 State::TerminalHookExit exit{s};
 std::shared_ptr<Capture::Record> touched;const auto at=uint32_t(address);
 try {
  {
   std::lock_guard lock(s.mutex);
   const bool identity_boundary=at==kIdentityServiceProducer || at==kIdentityServiceAccept ||
       at==kIdentityServiceComplete || at==kIdentityServiceCancel || at==kStartWrapper || at==kFree;
   if(s.retired || !s.kernel || (s.records.empty() && !identity_boundary) || s.hooks==SIZE_MAX)return;
   ++s.hooks;exit.entered=true;
  }
  const auto frame=Actual(*s.kernel,c,at);
  if(!frame){if(at==kInvoke){std::lock_guard lock(s.mutex);s.provider_overflow=true;}return;}
  if(at==kAllocate){
   // The Task-only owner has just completed its real normal-return observer
   // and released State/GCRC. This same adapter runs before original PPC.
   const auto actual=NativeProfileIdentityOwner::TakeTaskAllocationReturnAtNativeCut(&c);
   if(!actual || actual->root.kernel!=s.root.kernel || actual->root.domain!=s.root.domain ||
      actual->root.generation!=s.root.generation || actual->allocator.thread!=frame->thread ||
      actual->allocator.pcr!=frame->pcr || actual->allocator.sp!=frame->sp ||
      actual->allocator.lr!=frame->lr || actual->allocator.function!=at)return;
   const Frame producer{actual->producer.thread,actual->producer.pcr,actual->producer.sp,
                        actual->producer.lr,actual->producer.function};
   std::lock_guard lock(s.mutex);
   const auto r=s.Unique(exit.notices, [&](const auto& r){return r.schedule_entered && !r.schedule_returned &&
      !r.task && r.schedule==producer;});
   if(!r)return;touched=r;
   if(int32_t(actual->native_status)<0){
    if(r->UsesPrivateWait() && r->delivery==Delivery::kQueuedTask &&
       !actual->validated_birth && !actual->task && !actual->birth_generation)
      r->dash.allocator_failure=actual->native_status;
    if(r->producer.indexed_package && r->delivery==Delivery::kQueuedTask &&
       !actual->validated_birth && !actual->task && !actual->birth_generation)
      r->indexed_allocator_failure=actual->native_status;
    if (r->media_title_start && r->delivery == Delivery::kQueuedTask &&
        !actual->validated_birth && !actual->task && !actual->birth_generation)
      r->media_title_start->allocation_failure = actual->native_status;
    return; // No failed allocation birth.
   }
   if(!actual->validated_birth || !actual->task || (actual->task&3) ||
      !actual->birth_generation || !actual->birth_origin){s.Invalidate(*r, exit.notices);return;}
   if (actual->terminal_receipt &&
       (actual->terminal_capture != r->capture || actual->terminal_copy != r->copy_serial ||
        (!r->producer.overlap && !r->producer.indexed_package &&
         !(r->media_video_start && r->dash.pending)) ||
        r->terminal_receipt)) {
    s.Invalidate(*r, exit.notices);return;
   }
   r->task=actual->task;r->birth_generation=actual->birth_generation;r->birth_origin=actual->birth_origin;
   r->terminal_receipt=actual->terminal_receipt;
   ++r->version;return;
  }
  if(at!=kSchedule && at!=kInline && !s.CodeCurrent(at)){
   if(at==kInvoke){std::lock_guard lock(s.mutex);s.provider_overflow=true;}return;
  }
  if(at==kIdentityServiceProducer || at==kIdentityServiceAccept ||
     at==kIdentityServiceComplete || at==kIdentityServiceCancel || at==kFree){
   if (kDashTitleReadOwnsRetirement && at == kIdentityServiceCancel)
     ObserveDashTitleNativeCancelReturn(raw);
   NativeProfileIdentityOwner::ObserveIdentityServiceBoundary(raw,at,true);return;
  }
  if (at == MusicTransport::kProcessCall || at == kSchedule || at == kCallback) {
   std::shared_ptr<Capture::Record> music;
   {
    std::lock_guard lock(s.mutex);
    for (const auto& weak : s.records) {
     auto record = weak.lock();
     if (!record || record->released || record->unavailable || !record->music_process) continue;
     const bool matches = at == MusicTransport::kProcessCall ?
         record->start_entered && !record->start_returned && record->start == *frame :
         at == kSchedule ?
         record->schedule_entered && !record->schedule_returned && record->schedule == *frame :
         record->callback_entered && !record->callback_returned && record->callback == *frame;
     if (!matches) continue;
     if (music) return;
     music = std::move(record);
    }
    if (music) {
     if (at == MusicTransport::kProcessCall) {
      music->start_returned = true;
      music->music_process->process_status = Dword(c.r[3]);
     } else if (at == kSchedule) {
      music->schedule_returned = true;
      music->music_process->schedule_status = Dword(c.r[3]);
     } else {
      music->callback_returned = true;
     }
     ++music->version;
    }
   }
   // Exact own-return can occur after Free has revoked generic dispatch
   // facts. It can retire only the existing command's backing borrow.
   if (music) {
    NotifyDashMusicProcessRetired(Capture(std::move(music)));
    return;
   }
  }
  const auto* thread=XThread::GetCurrentThread();
  if(at==kInvoke){
   std::lock_guard lock(s.mutex);auto* current=s.Innermost(*frame,thread);
   if(current && current->frame==*frame){current->returned=true;return;}
   if(current){
    current->unavailable=true;
    if(const auto r=current->record.lock()){
     s.Invalidate(*r, exit.notices);
    }
   }
   for(auto& earlier:s.providers)if(!earlier.returned && earlier.actual_thread==thread && earlier.frame==*frame){
    earlier.returned=true;earlier.unavailable=true;
    if(const auto r=earlier.record.lock()){
     s.Invalidate(*r, exit.notices);
    }
   }
   return; // Never settle a different provider's completion.
  }
  if (kDashTitleReadOwnsRetirement && at == kStart) {
   // The epilogue's restore cut captures the original outcome; only this
   // actual own-return closes the caller. Native Free may already have
   // revoked dispatch, so locate the exact historical frame without Live().
   std::lock_guard lock(s.mutex);
   std::shared_ptr<Capture::Record> media_record;
   for (const auto& weak : s.records) {
    auto candidate = weak.lock();
    if (!candidate || candidate->released || candidate->unavailable ||
        (!candidate->media_video_start &&
         (!candidate->media_title_start || !candidate->media_terminal)) ||
        !candidate->start_entered || candidate->start_returned || candidate->start != *frame) continue;
    if (media_record) return;
    media_record = std::move(candidate);
   }
   if (media_record) {
    if (media_record->media_video_start) {
     if (media_record->dash.start_restore &&
         Dword(c.r[3]) == std::optional(media_record->dash.return_status))
       media_record->start_returned = true;
     return;
    }
    if (!media_record->media_terminal->start_returned &&
        media_record->media_title_start->start_restore_result == Dword(c.r[3]) &&
        media_record->media_title_start->start_restore_result) {
     media_record->start_returned = true;
     media_record->media_terminal->start_returned = true;
    }
    return;
   }
  }
  uint64_t version=0;
  {
   std::lock_guard lock(s.mutex);
   touched=s.Unique(exit.notices, [&](const auto& r){
    if(at==kCopy)return r.copy_entered && !r.copy_returned && r.copier==*frame;
    if(at==kStart)return r.start_entered && !r.start_returned && r.start==*frame;
    if(at==kSchedule || at==kInline)return r.schedule_entered && !r.schedule_returned && r.schedule==*frame;
    if(at==kCallback)return r.callback_entered && !r.callback_returned && r.callback==*frame;
    if(at==kInProcess)return r.inprocess_entered && !r.inprocess_returned && r.inprocess==*frame;
    if(at==0x816A2B90)return r.shared_entered && !r.shared_returned && r.shared==*frame;
    if(at==0x816A2C08)return r.controls_entered && !r.controls_returned && r.controls==*frame;
    if(at==kRequest && r.inner_entered && !r.inner_returned && r.inner_wrapper==*frame)return true;
    return (at==kRequest || at==kRequestEx) && r.wrapper_entered && !r.wrapper_returned && r.wrapper==*frame;
   });
   if(touched)version=touched->version;
  }
  if(!touched)return;
  if(at==kCopy){
   const bool success=int32_t(uint32_t(c.r[3]))>=0;
   const auto envelope=success?Word(*s.kernel->memory(),touched->copy_output):std::optional<uint32_t>{};
   std::shared_ptr<const std::vector<uint8_t>> payload;
   uint32_t copied_argument=0;bool valid=!success;
   if(success && envelope && *envelope && !(*envelope&3) &&
      uint64_t(*envelope)+kEnvelopeBytes+touched->producer.argument_bytes<=uint64_t(UINT32_MAX)+1){
    const auto argument=Word(*s.kernel->memory(),*envelope+12);
    copied_argument=touched->producer.argument?*envelope+kEnvelopeBytes:0;
    if(argument==std::optional(copied_argument)){
     if(touched->identity_service_metadata_only)valid=true;
     else {
      payload=s.ReadCopiedPayload(*s.kernel->memory(),*envelope+kEnvelopeBytes,
                                  touched->producer.argument_bytes);
      valid=payload && (!touched->media_title_start ||
          touched->media_title_start->request.MatchesCopiedRequest(*envelope, copied_argument, *payload)) &&
          (!touched->media_video_start || VideoStart::MatchesCopy(*envelope, copied_argument,
              *payload, touched->media_video_start->origin.words()));
     }
    }
   }
   std::lock_guard lock(s.mutex);
   s.BindCopiedPayload(*touched,version,success,valid,envelope.value_or(0),
       copied_argument,std::move(payload),exit.notices,Dword(c.r[3]));
   return;
  }
  std::lock_guard lock(s.mutex);if(!s.Live(*touched) || touched->version!=version)return;
  if(at==kStart)s.ObserveStartReturn(*touched,Dword(c.r[3]),exit.notices);
  else if(at==kSchedule || at==kInline)touched->schedule_returned=true;
  else if(at==kCallback)touched->callback_returned=true;
  else if(at==kInProcess)touched->inprocess_returned=true;
  else if(at==0x816A2B90)touched->shared_returned=true;
  else if(at==0x816A2C08)touched->controls_returned=true;
  else if(at==kRequest && touched->inner_entered && touched->inner_wrapper==*frame)touched->inner_returned=true;
  else touched->wrapper_returned=true;
  ++touched->version;
 }catch(...){
  std::lock_guard lock(s.mutex);
  if(touched){s.Invalidate(*touched, exit.notices);++touched->version;}
  if(at==kInvoke)s.provider_overflow=true;
 }
}

std::optional<NativeXmsgProvenance::IdentityServiceEnvelope>
NativeXmsgProvenance::IdentityServiceRequest(const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept try {
 if(!link || !link->capture_.record_)return {};
 const auto record=link->capture_.record_;const auto owner=record->owner.lock();if(!owner)return {};
 std::lock_guard lock(owner->mutex);
 if(!owner->Live(*record) || !record->identity_service_metadata_only || record->identity_service.expired() ||
    !record->copy_returned || !record->copy_serial || !record->callback_entered ||
    !record->task || !record->birth_generation || !record->native_overlap)return {};
 return IdentityServiceEnvelope{owner->root,record->capture,record->copy_serial,record->envelope,
     record->copied_argument,record->native_overlap,record->task,record->birth_generation,record->birth_origin};
}catch(...){return {};}
bool NativeXmsgProvenance::TransferIdentityServiceEnvelope(void* raw,
    const std::shared_ptr<NativeXmsgIdentityServiceLink>& link,
    const std::shared_ptr<NativeProfileIdentityOwner::IdentityServiceOrigin>& origin,
    const IdentityServiceEnvelope& expected,Frame acceptance,
    uint32_t pending_request,uint32_t pending_overlap) noexcept try {
 if(!raw || !link || !link->capture_.record_ || !origin)return false;
 const auto record=link->capture_.record_;const auto state=record->owner.lock();if(!state)return false;
 // The original provider/Task is still genuinely current at CD588 own-return.
 // This proof is consumed now, never recreated later from a freed Task.
 const auto dispatch=CurrentDispatch(raw,link->capture_);
 if(!dispatch || dispatch->app!=0xFC || dispatch->message!=0x58001 ||
    dispatch->capture!=expected.capture || dispatch->copy!=expected.copy ||
    dispatch->provider_callback!=0x818C9940 || dispatch->provider_message!=0x80000007 ||
    dispatch->provider_argument!=expected.envelope || dispatch->copied_argument_bytes!=0x568)return false;
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 if(c.thread_id!=acceptance.thread || Dword(c.r[1])!=std::optional(acceptance.sp) || Dword(c.lr)!=std::optional(acceptance.lr) ||
    Dword(c.r[13])!=std::optional(acceptance.pcr) || Dword(c.r[3])!=std::optional<uint32_t>{0})return false;
 std::lock_guard lock(state->mutex);
 if(record->identity_service.lock()!=origin)return false;
 return state->TransferIdentityServiceEnvelope(*record,expected,acceptance,pending_request,pending_overlap);
}catch(...){return false;}
std::optional<NativeXmsgProvenance::IdentityServiceEnvelope>
NativeXmsgProvenance::AcceptedIdentityServiceEnvelope(const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept try {
 if(!link || !link->capture_.record_)return {};
 const auto record=link->capture_.record_;const auto state=record->owner.lock();if(!state)return {};
 std::lock_guard lock(state->mutex);
 if(record->identity_service.expired())return {};
 return state->AcceptedIdentityServiceEnvelope(*record);
}catch(...){return {};}
std::shared_ptr<const NativeXmsgProvenance::DispatchFact>
NativeXmsgProvenance::IdentityServiceDispatch(void* raw,const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept {
 return link?CurrentDispatch(raw,link->capture_):nullptr;
}
void NativeXmsgProvenance::ReleaseIdentityService(const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept {
 if(link)Release(link->capture_);
}
std::atomic<bool>* NativeXmsgProvenance::IdentityServiceAvailability(
    const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept {
 return link && link->capture_.record_ && link->capture_.record_->identity_service_metadata_only?
     &link->capture_.record_->identity_envelope_available:nullptr;
}
std::atomic<bool>* NativeXmsgProvenance::IdentityServiceDispatchAvailability(
    const std::shared_ptr<NativeXmsgIdentityServiceLink>& link) noexcept {
 return link && link->capture_.record_?&link->capture_.record_->facts_available:nullptr;
}

std::optional<NativeXmsgProvenance::TitleTaskProducerFact>
NativeXmsgProvenance::CaptureTitleTaskProducer(void* raw,uint32_t function) noexcept try {
 if(!raw || (function!=kSchedule && function!=kInline))return {};
 auto& c=*static_cast<cpu::ppc::PPCContext*>(raw);
 const auto owner=Lookup(c.kernel_state);if(!owner)return {};auto& s=*owner->state_;
 State::TerminalHookExit exit{s};
 {
  std::lock_guard lock(s.mutex);
  if(s.retired || !s.kernel || s.hooks==SIZE_MAX)return {};
  ++s.hooks;exit.entered=true;
 }
 const auto* thread=XThread::IsInThread()?XThread::GetCurrentThread():nullptr;
 const auto frame=Actual(*s.kernel,c,function);
 if(!thread || thread->native_frame_thread_identity().process_type!=X_PROCTYPE_TITLE ||
    !frame)return {};
 const bool music = function == kSchedule && frame->lr == MusicTransport::kScheduleReturn;
 if (music ? !s.CodeCurrent(MusicTransport::kProcessCall) :
             (!s.CodeCurrent(kStart) || !s.CodeCurrent(kCopy))) return {};
 std::lock_guard lock(s.mutex);
 const auto record=s.Unique(exit.notices, [&](const auto& r){return r.producer_thread==thread &&
     r.schedule_entered && !r.schedule_returned && r.schedule==*frame &&
     r.start_entered && !r.start_returned && r.copy_returned && r.copy_serial && r.envelope;});
 if(!record || Dword(c.r[3])!=std::optional(kCallback) ||
    Dword(c.r[4])!=std::optional(record->envelope) ||
    Dword(c.r[5])!=std::optional(record->parameters) ||
    music != bool(record->music_process))return {};
 const auto output = music ? frame->sp + MusicTransport::kTaskOutput :
                     function == kSchedule ? record->envelope + 0x18 : 0;
 if (function == kSchedule && Dword(c.r[6]) != output) return {};
 return TitleTaskProducerFact{s.root,*frame,record->capture,record->copy_serial,
     uint32_t(thread->native_frame_thread_identity().process_type),kCallback,
     record->envelope,record->parameters,output,
     function==kSchedule && (record->producer.overlap ||
                               record->producer.indexed_package ||
                               (record->media_video_start && record->dash.pending))};
}catch(...){return {};}
}  // namespace xe::kernel
