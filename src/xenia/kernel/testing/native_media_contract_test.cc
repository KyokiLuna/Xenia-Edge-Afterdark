/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_media_contract.h"
#include "xenia/kernel/native_xmsg_provenance_state.h"
#include "xenia/kernel/native_media_service.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/native_media_object_admission.h"
#include "xenia/kernel/xevent.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_private.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include <cstring>
#include <algorithm>
#include "xenia/kernel/xam/content_source.h"
#include "xenia/kernel/xam/selected_media_source_proof.h"
#include "xenia/kernel/native_content_storage_source.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/media_selection.h"
#include "xenia/base/mutex.h"
#include "xenia/base/byte_order.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/util/object_table.h"
#include "xenia/memory.h"
#include "xenia/kernel/testing/isolated_kernel_runtime_settings.h"
#include "xenia/kernel/xam/xam_module.h"
#include "xenia/kernel/xam/system_manifest.h"
#include "xenia/kernel/xmodule.h"
#include "xenia/kernel/xthread.h"
#include <cstdlib>
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/vfs/file.h"
#include "third_party/catch/include/catch.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <future>
#include <initializer_list>
#include <thread>

namespace xe::kernel::test {
// Non-admitting range borrow only. This seam cannot create a service, native
// attachment/stream/File witness, Task, callback, code or readiness receipt.
class NativeMediaDirectTestAccess {
 public:
  static auto Borrow(Memory& memory,uint32_t message,uint32_t payload,
                     std::span<const uint32_t> words) {
    return NativeMediaService::BorrowDirectBacking(memory,message,payload,words);
  }
  static auto BorrowTitleRead(Memory& memory,
                             const NativeMediaTitleReadRequest& request) {
    return NativeMediaService::BorrowTitleReadBacking(memory, request);
  }
  static auto BorrowQueryInit(Memory& memory,uint32_t message,uint32_t payload,
                              std::span<const uint32_t> words) {
    const auto binding=NativeMediaQueryForMessage(message);
    REQUIRE(binding);
    return NativeMediaService::BorrowQueryInitBacking(memory,*binding,payload,words);
  }
};
class NativeMediaDeniedAliasTestAccess {
 public:
  static auto CountedBirth(util::ObjectTable& table) { return table.CaptureCountedBodyBirth(); }
  static bool CurrentCountedBirth(const util::ObjectTable& table,
      const std::weak_ptr<const uint8_t>& birth) { return table.CurrentCountedBodyBirth(birth); }
  static std::unique_ptr<util::GuestIoNativeMediaFactoryScope> DeniedPublication(Memory& memory) {
    // No real owner is fabricated. This is a deny-only publication scope.
    return std::unique_ptr<util::GuestIoNativeMediaFactoryScope>(
        new util::GuestIoNativeMediaFactoryScope({},0,0,memory));
  }
  static std::shared_ptr<const uint8_t> ProvisionalMetadataOnly(XObject& object) {
    auto issuer=std::make_shared<const uint8_t>(0);
    auto admission=std::shared_ptr<NativeMediaObjectAdmission>(
        new NativeMediaObjectAdmission(issuer,object.kernel_state(),1));
    auto global=global_critical_region::AcquireDirect();
    object.native_media_admission_=std::move(admission);
    return issuer;
  }
  static void SelectAliasDenialOnly(XObject& object) {
    auto global=global_critical_region::AcquireDirect();
    object.native_media_admission_->selected_.store(true);
  }
  static void DenyOnly(XObject& object) {
    // This test seam can only close real handle publication. It never creates
    // a native body, guest pointer reference, initialized query or ready owner.
    auto issuer=std::make_shared<const uint8_t>(0);
    auto admission=std::shared_ptr<NativeMediaObjectAdmission>(
        new NativeMediaObjectAdmission(issuer,object.kernel_state(),1));
    admission->ingress_closed_.store(true);
    auto global=global_critical_region::AcquireDirect();
    object.native_media_admission_=std::move(admission);
  }
};
}
namespace xe::kernel::xam::test {
// Tests can exercise ONLY the actual private nonwaiting use admission with a
// proof issued by the real registry snapshot. It cannot mint/replace a proof,
// native receipt, source result, pointer ref, Task or native completion.
class SelectedMediaNativeAdmissionAccess {
 public:
  static auto Capture(ContentSourceRegistry& registry,
      const std::shared_ptr<const SelectedMediaSourceProof>& proof,
      std::error_code& error, vfs::FileOpenContext* open_context = nullptr) {
    return registry.CaptureSelectedMediaUse(proof, error, open_context);
  }
};
namespace {
struct MediaScratch {
  std::filesystem::path path;
  MediaScratch() {
    static std::atomic<uint64_t> next{0};
    path=std::filesystem::temp_directory_path()/("xenia-native-media-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-"+
        std::to_string(next.fetch_add(1)));
    REQUIRE(std::filesystem::create_directory(path));
  }
  ~MediaScratch(){std::error_code error;std::filesystem::remove_all(path,error);}
};
ContentSource Source(std::string id="selected",uint32_t device=7) {
  return {std::move(id),device,DeviceType::USBMASS,ContentSourceKind::kSelectedMedia,
      {},"",u"Media",true,0,"\\Device\\Mass"+std::to_string(device)};
}
std::shared_ptr<const SelectedMediaSourceProof> Proof(
    ContentSourceRegistry& registry, std::string_view id = "selected") {
  auto connection=registry.storage_notifications()->Connect([](auto){});
  REQUIRE(connection);
  const auto& devices = connection->initial.devices;
  const auto selected = std::find_if(devices.begin(), devices.end(), [&](const auto& row) {
    return row.selected_media_proof && row.selected_media_proof->source_id() == id;
  });
  REQUIRE(selected != devices.end());
  REQUIRE(selected->available);REQUIRE(selected->type==DeviceType::USBMASS);
  REQUIRE_FALSE(selected->managed_format_proof);
  auto proof = selected->selected_media_proof;
  connection->subscription->BeginStop();REQUIRE(connection->subscription->Drain());
  return proof;
}
struct Selection {
  std::shared_ptr<filesystem::HostStorageRoot> root;
  std::shared_ptr<filesystem::MediaSelection> media;
  Selection(const std::filesystem::path& path) {
    std::error_code error;root=filesystem::HostStorageRoot::Open(path,true,error,0);
    REQUIRE(root);REQUIRE_FALSE(error);
    media=filesystem::MediaSelection::CaptureFiles({{"Music/song.mp3",root,"song"}},error);
    REQUIRE(media);REQUIRE_FALSE(error);
  }
};
}

// Use the installed codec modules and a real SYSTEM caller. The 17559
// console's xam__gen_codecs corpus is the reference for the public results.
TEST_CASE("Installed AV codecs publish and release references to the original module",
          "[.installed_codec_loader][kernel][native_media_owner][installed_system]") {
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;
  const char* installed_system = std::getenv("XENIA_TEST_SYSTEM_SOURCE_ROOT");
  REQUIRE(installed_system);
  REQUIRE(std::filesystem::is_directory(installed_system));
  cvars::system_readonly_source_root = installed_system;
  cvars::cpu = "any";

  MediaScratch scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path / "content"));
  REQUIRE(std::filesystem::create_directory(scratch.path / "cache"));
  auto emulator = std::make_unique<Emulator>(
      "", scratch.path, scratch.path / "content", scratch.path / "cache");
  REQUIRE(emulator->Setup(nullptr, nullptr, true, {}, {}, {}) == X_STATUS_SUCCESS);
  KernelState* kernel = emulator->kernel_state();

  REQUIRE(emulator->RefreshInstalledSystemSource());

  const uint16_t load_ordinal = GENERATE(0x7DC, 0x7E3);
  const uint16_t unload_ordinal = load_ordinal + 1;
  const std::string_view codec = load_ordinal == 0x7DC
      ? "dash.ExtraAVCodecs.xex" : "dash.ExtraAVCodecs2.xex";
  const auto path = FindSystemExtFile(codec);
  REQUIRE_FALSE(path.empty());
  REQUIRE(kernel->file_system()->ResolvePath(path));
  REQUIRE_FALSE(kernel->GetModule(path, true));

  const auto* load = emulator->export_resolver()->GetExportByOrdinal("xam.xex", load_ordinal);
  const auto* unload = emulator->export_resolver()->GetExportByOrdinal("xam.xex", unload_ordinal);
  REQUIRE(load);
  REQUIRE(load->function_data.trampoline);
  REQUIRE(unload);
  REQUIRE(unload->function_data.trampoline);

  auto& memory = *emulator->memory();
  const uint32_t output = memory.SystemHeapAlloc(sizeof(uint32_t));
  REQUIRE(output);
  struct ReleaseOutput {
    Memory& memory;
    uint32_t address;
    ~ReleaseOutput() { memory.SystemHeapFree(address); }
  } output_owner{memory, output};

  struct LoadObservation {
    uint32_t status = 0;
    uint32_t output = 0;
    uint32_t export_address = 0;
    uint32_t handle = 0;
    uint32_t references = 0;
  } first, second, after_one_unload, reloaded;
  uint32_t null_output = 0;
  bool gone = false;
  bool finally_gone = false;
  auto caller = object_ref<XHostThread>(new XHostThread(kernel, 128 * 1024, 0, [&] {
    auto* context = XThread::GetCurrentThread()->thread_state()->context();
    auto* export_ptr = memory.TranslateVirtual<xe::be<uint32_t>*>(output);
    auto observe = [&] {
      LoadObservation result;
      if (const auto module = kernel->GetModule(path, true)) {
        result.handle = module->hmodule_ptr();
        result.export_address = module->GetProcAddressByOrdinal(1);
        const auto* entry = memory.TranslateVirtual<X_LDR_DATA_TABLE_ENTRY*>(result.handle);
        result.references = entry->load_count;
      }
      return result;
    };
    auto invoke_load = [&] {
      *export_ptr = 0xA77AA77A;
      context->r[3] = output;
      load->function_data.trampoline(context);
      auto result = observe();
      result.status = static_cast<uint32_t>(context->r[3]);
      result.output = *export_ptr;
      return result;
    };

    context->r[3] = 0;
    load->function_data.trampoline(context);
    null_output = static_cast<uint32_t>(context->r[3]);
    first = invoke_load();
    second = invoke_load();
    unload->function_data.trampoline(context);
    after_one_unload = observe();
    unload->function_data.trampoline(context);
    gone = !kernel->GetModule(path, true);
    unload->function_data.trampoline(context);
    reloaded = invoke_load();
    unload->function_data.trampoline(context);
    finally_gone = !kernel->GetModule(path, true);
    return 0;
  }, kernel->GetSystemProcess()));
  REQUIRE(caller->Create() == X_STATUS_SUCCESS);
  REQUIRE(threading::Wait(caller->thread(), false) == threading::WaitResult::kSuccess);

  CHECK(null_output == 0x80004003);
  CHECK(first.status == 0x10000000);
  REQUIRE(first.export_address);
  CHECK(first.output == first.export_address);
  CHECK(first.references == 1);
  CHECK(second.status == X_ERROR_SUCCESS);
  CHECK(second.output == first.output);
  CHECK(second.handle == first.handle);
  CHECK(second.references == 2);
  CHECK(after_one_unload.handle == first.handle);
  CHECK(after_one_unload.references == 1);
  CHECK(gone);
  CHECK(reloaded.status == 0x10000000);
  REQUIRE(reloaded.export_address);
  CHECK(reloaded.output == reloaded.export_address);
  CHECK(reloaded.references == 1);
  CHECK(finally_gone);
}

TEST_CASE("Native media factory selects the exact real ABI and leaves other app enums alone",
          "[kernel][native_media_owner][abi]") {
  const std::array<uint32_t,8> original{0,kNativeMediaApp,kNativeMediaQueryRead,
      kNativeMediaQueryClose,kNativeMediaQueryBytes,13,0x80000001,0x40001000};
  REQUIRE(NativeMediaCreateArgumentsValid(original));
  REQUIRE_FALSE(NativeMediaCreateArgumentsValid(std::span(original).first(7)));
  for(size_t index:{size_t(1),size_t(2),size_t(3),size_t(4),size_t(7)}) {
    auto changed=original;changed[index]=index==7?0:changed[index]+1;
    REQUIRE_FALSE(NativeMediaCreateArgumentsValid(changed));
  }
  // Item count/user/flags remain genuine native inputs, not invented host
  // media filters or a parallel header/row serializer.
  for(size_t index:{size_t(0),size_t(5),size_t(6)}) {
    auto changed=original;changed[index]=0xFFFFFFFF;
    REQUIRE(NativeMediaCreateArgumentsValid(changed));
  }
  const auto& create=NativeMediaOriginal(NativeMediaOriginalCall::kCreate);
  REQUIRE(create.address==0x816F0F78);REQUIRE(create.arguments==8);
  REQUIRE(NativeMediaOriginal(NativeMediaOriginalCall::kGetPrivate).arguments==2);
  REQUIRE(NativeMediaOriginal(NativeMediaOriginalCall::kEnumerate).arguments==6);
  REQUIRE(NativeMediaOriginal(NativeMediaOriginalCall::kCloseProcedure).returns_void);
  REQUIRE_FALSE(NativeMediaCode(0x817002E8)); // bounded interior is not a callable entry
  const auto* free_tail=NativeMediaCode(0x816E6B10);REQUIRE(free_tail);
  REQUIRE(free_tail->bytes==4); // actual free tail, not neighboring body
  const auto* ctor=NativeMediaCode(0x81703410);REQUIRE(ctor);REQUIRE(ctor->bytes==328);
  const auto* wrapper=NativeMediaCode(0x81706738);REQUIRE(wrapper);REQUIRE(wrapper->bytes==120);
}
TEST_CASE("Native query families keep authentic body shape, identity, and phase",
          "[kernel][native_media_owner][query_family][abi]") {
  const auto create=[](uint32_t read,uint32_t close,uint32_t bytes) {
    return std::array<uint32_t,8>{0xFFFFFFFF,kNativeMediaApp,read,close,bytes,
                                 13,0x20000001,0x40001000};
  };
  const auto* folder=NativeMediaQueryForCreate(create(0x7001D,0x7001E,0x14E0));
  const auto* picture=NativeMediaQueryForCreate(create(0x70020,0x70021,0x14D8));
  REQUIRE(folder);
  REQUIRE(picture);
  CHECK(folder->body_bytes()==0x14F8);
  CHECK(picture->body_bytes()==0x14F0);
  CHECK_FALSE(NativeMediaQueryForCreate(create(0x7001D,0x70021,0x14E0)));
  CHECK_FALSE(NativeMediaQueryForCreate(create(0x70020,0x70021,0x14E0)));

  const auto folder_init=NativeMediaQueryForMessage(folder->init);
  const auto picture_init=NativeMediaQueryForMessage(picture->init);
  const auto picture_read=NativeMediaQueryForMessage(picture->read);
  const auto folder_read=NativeMediaQueryForMessage(folder->read);
  const auto picture_close=NativeMediaQueryForMessage(picture->close);
  REQUIRE(folder_init);
  REQUIRE(picture_init);
  REQUIRE(folder_read);
  REQUIRE(picture_read);
  REQUIRE(picture_close);

  const std::array<uint32_t,8> words{0,0,0x40002000,0x800,1,0,0x40003000,0x40004000};
  const auto picture_words=std::span(words).first(7);
  CHECK(folder_init->Workspace(0,words)==0x40004000);
  CHECK(picture_init->Workspace(0,picture_words)==0x40003000);
  CHECK(picture_init->Workspace(0,words)==0);
  CHECK(picture_init->InitDescriptorBytes(picture_words)==0x23C);
  CHECK_FALSE(picture_init->Matches(*folder));
  CHECK(picture_read->Workspace(0,words)==0x40002000);
  CHECK(folder_read->ReadRowExtent(2)==0x668);
  CHECK(picture_read->ReadRowExtent(2)==0x660);
  CHECK_FALSE(picture_read->ReadRowExtent(UINT32_MAX));
  CHECK(picture_close->Workspace(0x40003000,{})==0x40003000);
  CHECK_FALSE(picture_close->Matches(*folder));
  CHECK_FALSE(NativeMediaQueryForMessage(0x7002A));
}

#if !XE_PLATFORM_WIN32
TEST_CASE("Native media operation uses require the exact live issuer and retain no path authority",
          "[kernel][native_media_owner][selected_media]") {
  MediaScratch scratch;std::ofstream(scratch.path/"song")<<"original";
  Selection selected(scratch.path);ContentSourceRegistry registry;vfs::VirtualFileSystem fs;
  REQUIRE(registry.RegisterSelectedMedia(Source(),selected.media,1,fs));
  const auto proof=Proof(registry);REQUIRE(proof->source_id()=="selected");REQUIRE(proof->generation()==1);
  const auto source=registry.Source("selected");REQUIRE(source);REQUIRE(source->available);
  REQUIRE_FALSE(source->storage);REQUIRE(source->source.root.empty());
  REQUIRE_FALSE(source->profile_writable);REQUIRE_FALSE(source->format_eligible);
  REQUIRE_FALSE(registry.Resolve("selected","Music/song.mp3",false));
  bool matched=false;std::error_code error;
  REQUIRE_FALSE(registry.CaptureSourceDirectory(scratch.path,true,matched,error));
  REQUIRE(matched);REQUIRE(error==std::errc::permission_denied);
  std::shared_ptr<SelectedMediaUse> use;
  {
    auto global=global_critical_region::AcquireDirect();
    use=SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error);
    REQUIRE(use);REQUIRE_FALSE(error);REQUIRE(use->current());
    vfs::FileOpenContext forbidden;
    REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry, proof, error, &forbidden));
    REQUIRE(error == std::errc::operation_would_block);
    REQUIRE_FALSE(forbidden.expected_device);
  } // No filesystem observation or root capability was substituted under GCRC.
  Selection separate(scratch.path);ContentSourceRegistry other;vfs::VirtualFileSystem other_fs;
  REQUIRE(other.RegisterSelectedMedia(Source(),separate.media,1,other_fs));
  const auto other_proof=Proof(other);
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(other,proof,error));
  REQUIRE(error==std::errc::no_such_device);
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry,other_proof,error));
  REQUIRE(error==std::errc::no_such_device);
  vfs::FileOpenContext conflict;
  conflict.expected_device = other_fs.AcquireDevice(Source().guest_volume_root);
  REQUIRE(conflict.expected_device);
  const auto foreign = conflict.expected_device;
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry, proof, error, &conflict));
  REQUIRE(error == std::errc::permission_denied);
  REQUIRE(conflict.expected_device == foreign);
  REQUIRE(use->current());REQUIRE(registry.Source("selected")->available);
  other_fs.Clear();fs.Clear();
}
TEST_CASE("Controlled media withdrawal retains the actual backend until the exact use drains",
          "[kernel][native_media_owner][selected_media][lifetime]") {
  MediaScratch scratch;std::ofstream(scratch.path/"song")<<"kept";
  Selection selected(scratch.path);ContentSourceRegistry registry;vfs::VirtualFileSystem fs;
  REQUIRE(registry.RegisterSelectedMedia(Source(),selected.media,1,fs));
  const auto proof=Proof(registry);const auto old_device=fs.AcquireDevice(Source().guest_volume_root);
  REQUIRE(old_device);std::error_code error;
  vfs::FileOpenContext old_open;
  auto use=SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error,&old_open);
  REQUIRE(use);REQUIRE_FALSE(error);REQUIRE(old_open.expected_device == old_device);
  const auto guest_path = Source().guest_volume_root + R"(\Music\song.mp3)";
  vfs::File* refused = nullptr;
  vfs::FileAction action{};
  REQUIRE(selected.root->open_file_count()==1);
  REQUIRE(registry.WithdrawSelectedMedia("selected",1));
  REQUIRE_FALSE(use->current());REQUIRE_FALSE(registry.Source("selected")->available);
  vfs::FileOpenContext denied;
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error,&denied));
  REQUIRE(error==std::errc::no_such_device);REQUIRE_FALSE(denied.expected_device);
  REQUIRE(XFAILED(fs.OpenFile(nullptr, guest_path, vfs::FileDisposition::kOpen,
      0x80100000u, false, true, &refused, &action, old_open)));
  REQUIRE_FALSE(refused);
  // A use is not native Close proof. It only retains the genuine old physical
  // attachment during controlled drainage; new operations are already shut.
  REQUIRE(selected.root->open_file_count()==1);
  auto physical=registry.storage_notifications()->Connect([](auto){});REQUIRE(physical);
  REQUIRE(physical->initial.devices.size()==1);REQUIRE(physical->initial.devices[0].available);
  REQUIRE(physical->initial.devices[0].generation==1);
  physical->subscription->BeginStop();REQUIRE(physical->subscription->Drain());
  Selection replacement(scratch.path);
  REQUIRE_FALSE(registry.RegisterSelectedMedia(Source(),replacement.media,2,fs));
  REQUIRE(fs.AcquireDevice(Source().guest_volume_root)==old_device);
  use.reset();(void)registry.Source("selected");
  REQUIRE(selected.root->open_file_count()==0);
  REQUIRE(registry.RegisterSelectedMedia(Source(),replacement.media,2,fs));
  const auto fresh=Proof(registry);REQUIRE(fresh!=proof);REQUIRE(fresh->generation()==2);
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error));
  REQUIRE(error==std::errc::no_such_device);
  auto current=SelectedMediaNativeAdmissionAccess::Capture(registry,fresh,error);REQUIRE(current);REQUIRE_FALSE(error);
  REQUIRE_FALSE(registry.WithdrawSelectedMedia("selected",1));
  REQUIRE(current->current());REQUIRE(fs.AcquireDevice(Source().guest_volume_root)!=old_device);
  REQUIRE(XFAILED(fs.OpenFile(nullptr, guest_path, vfs::FileDisposition::kOpen,
      0x80100000u, false, true, &refused, &action, old_open)));
  REQUIRE_FALSE(refused);
  fs.Clear();
}
TEST_CASE("Actual selected Device retirement closes only its exact cached operation admission",
          "[kernel][native_media_owner][selected_media][lifetime]") {
  MediaScratch scratch;std::ofstream(scratch.path/"song")<<"bytes";
  Selection selected(scratch.path);ContentSourceRegistry registry;vfs::VirtualFileSystem fs;
  REQUIRE(registry.RegisterSelectedMedia(Source(),selected.media,1,fs));const auto proof=Proof(registry);
  std::error_code error;auto use=SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error);REQUIRE(use);
  const auto old=fs.AcquireDevice(Source().guest_volume_root);REQUIRE(old);
  REQUIRE(fs.UnregisterDevice(Source().guest_volume_root));
  REQUIRE(old->namespace_retiring());REQUIRE_FALSE(use->current());
  REQUIRE_FALSE(SelectedMediaNativeAdmissionAccess::Capture(registry,proof,error));
  REQUIRE(error==std::errc::no_such_device);
  Selection replacement(scratch.path);
  REQUIRE_FALSE(registry.RegisterSelectedMedia(Source(),replacement.media,2,fs));
  use.reset();REQUIRE(registry.RegisterSelectedMedia(Source(),replacement.media,2,fs));
  const auto fresh=Proof(registry);auto active=SelectedMediaNativeAdmissionAccess::Capture(registry,fresh,error);
  REQUIRE(active);REQUIRE_FALSE(error);REQUIRE(active->current());
  old->Retire(); // A stale exact device cannot close the replacement's atomic.
  REQUIRE(active->current());fs.Clear();
}
#endif
TEST_CASE("Missing native media owner refuses its exact HLE factory without publishing a handle",
          "[kernel][native_media_owner][abi][lifetime]") {
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;MediaScratch scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path/"content"));
  REQUIRE(std::filesystem::create_directory(scratch.path/"cache"));
  auto emulator=std::make_unique<Emulator>("",scratch.path,scratch.path/"content",scratch.path/"cache");
  REQUIRE(emulator->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);
  auto& memory=*emulator->memory();const auto page=memory.SystemHeapAlloc(0x1000,0x1000);REQUIRE(page);
  memory.Fill(page,0x1000,0xA7);
  const auto entry=emulator->export_resolver()->GetExportByOrdinal("xam.xex",0x24E);
  REQUIRE(entry);REQUIRE(entry->function_data.trampoline);
  PPCContext context{};context.virtual_membase=memory.virtual_membase();context.r[1]=page+0x800;
  const std::array families{
      std::array<uint32_t,3>{kNativeMediaQueryRead,kNativeMediaQueryClose,kNativeMediaQueryBytes},
      std::array<uint32_t,3>{kNativeMediaPictureQueryRead,kNativeMediaPictureQueryClose,kNativeMediaPictureQueryBytes}};
  const auto before=emulator->kernel_state()->object_table()->GetObjectsByType<XObject>(XObject::Type::Undefined).size();
  const auto create_args=[page](const auto& family) {
    return std::array<uint32_t,8>{0,kNativeMediaApp,family[0],family[1],family[2],1,0,page};
  };
  for(const auto& family:families) {
    const auto args=create_args(family);
    for(size_t n=0;n<args.size();++n)context.r[n+3]=args[n];
    entry->function_data.trampoline(&context);
    REQUIRE(uint32_t(context.r[3])==0x8007139F);
    REQUIRE(*memory.TranslateVirtual<xe::be<uint32_t>*>(page)==0xA7A7A7A7);
    REQUIRE(emulator->kernel_state()->object_table()->GetObjectsByType<XObject>(XObject::Type::Undefined).size()==before);
  }
  // Final typed admission is reached only after actual provider waits. A
  // missing/revoked owner never publishes its formal4-byte API output.
  auto denied_scope=xe::kernel::test::NativeMediaDeniedAliasTestAccess::DeniedPublication(memory);
  const std::array<uint8_t,4> handle_bytes{0x01,0x02,0x03,0x04};
  const util::GuestIoWrite denied_write{page,handle_bytes};
  REQUIRE(util::WriteGuestIoBuffers(memory,std::span(&denied_write,1),*denied_scope)==X_STATUS_CANCELLED);
  REQUIRE(*memory.TranslateVirtual<xe::be<uint32_t>*>(page)==0xA7A7A7A7);
#if !XE_PLATFORM_WIN32
  constexpr uint32_t physical_alias=0xE1000000;
  memory.SetPhysicalAliasSkipHostProtect(true);
  REQUIRE(memory.LookupHeap(physical_alias)->AllocFixed(physical_alias,0x1000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,kMemoryProtectRead|kMemoryProtectWrite));
  const auto physical=memory.GetPhysicalAddress(physical_alias);REQUIRE(physical!=UINT32_MAX);
  std::memset(memory.TranslatePhysical(physical),0x5B,0x1000);
  struct Provider {uint32_t physical;bool ran=false,outside=false;} provider{physical};
  auto* token=memory.RegisterPhysicalMemoryReadCallback(
      [](void* raw,uint32_t start,uint32_t length,Memory::PhysicalAccess) {
        auto& value=*static_cast<Provider*>(raw);
        if(value.ran || uint64_t(start)+length<=value.physical || start>=value.physical+0x1000)return;
        value.ran=true;value.outside=!global_critical_region::is_held_by_current_thread();
      },&provider);
  REQUIRE(token);
  memory.EnablePhysicalMemoryAccessCallbacks(physical,0x1000,true,true);
  auto physical_scope=xe::kernel::test::NativeMediaDeniedAliasTestAccess::DeniedPublication(memory);
  const util::GuestIoWrite physical_write{physical_alias+32,handle_bytes};
  REQUIRE(util::WriteGuestIoBuffers(memory,std::span(&physical_write,1),*physical_scope)==X_STATUS_CANCELLED);
  REQUIRE(provider.ran);REQUIRE(provider.outside);
  REQUIRE(std::all_of(memory.TranslatePhysical(physical),memory.TranslatePhysical(physical)+0x1000,
      [](uint8_t byte){return byte==0x5B;}));
  memory.UnregisterPhysicalMemoryReadCallback(token);
#endif
  auto unrelated=create_args(families.front());unrelated[1]=0xFB;
  REQUIRE_FALSE(NativeMediaService::TryEnumerationOnOriginalCaller(emulator->kernel_state(),0x24E,unrelated));
  REQUIRE_FALSE(NativeMediaService::TryEnumerationOnOriginalCaller(emulator->kernel_state(),0x24F,std::array<uint32_t,2>{0x1234,page}));
  // Actual ObjectTable aliasing stays ordinary until denial metadata closes
  // admission. This exercises the real table and numeric slots, not a fake
  // native CountedBody/refcount or a made-up native Close result.
  auto ordinary=object_ref<XEvent>(new XEvent(emulator->kernel_state()));
  ordinary->Initialize(true,false);
  auto* table=emulator->kernel_state()->object_table();
  const auto primary=ordinary->handle();uint32_t alias=0;
  REQUIRE(table->DuplicateHandle(primary,&alias)==X_STATUS_SUCCESS);REQUIRE(alias!=primary);
  REQUIRE(table->LookupObject<XEvent>(alias).get()==ordinary.get());
  const auto metadata_issuer=xe::kernel::test::NativeMediaDeniedAliasTestAccess::ProvisionalMetadataOnly(*ordinary);
  REQUIRE(metadata_issuer);
  REQUIRE(table->ReleaseHandle(alias)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(primary)==X_STATUS_SUCCESS);
  REQUIRE(ordinary->handles().empty());
  // A real object retained by the caller can reopen after its last alias when
  // its role is still provisional. No native FA body/readiness is fabricated.
  uint32_t reopened=0;
  REQUIRE(table->AddHandle(ordinary.get(),&reopened,true)==X_STATUS_SUCCESS);
  REQUIRE(table->LookupObject<XEvent>(reopened).get()==ordinary.get());
  xe::kernel::test::NativeMediaDeniedAliasTestAccess::SelectAliasDenialOnly(*ordinary);
  REQUIRE(table->DuplicateHandle(reopened,&alias)==X_STATUS_SUCCESS);
  REQUIRE(table->RetainHandle(reopened)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(reopened)==X_STATUS_SUCCESS); // same slot survives
  REQUIRE(table->LookupObject<XEvent>(reopened).get()==ordinary.get());
  REQUIRE(table->ReleaseHandle(alias)==X_STATUS_SUCCESS); // another alias survives
  uint32_t surviving_alias=0;
  REQUIRE(table->DuplicateHandle(reopened,&surviving_alias)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(surviving_alias)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(reopened)==X_STATUS_SUCCESS); // actual final slot
  REQUIRE(ordinary->handles().empty());
  uint32_t refused=0xD7D7D7D7;
  REQUIRE(table->AddHandle(ordinary.get(),&refused,true)==X_STATUS_INVALID_HANDLE);
  REQUIRE(refused==0xD7D7D7D7);
  auto replacement=object_ref<XEvent>(new XEvent(emulator->kernel_state()));
  replacement->Initialize(true,false);const auto replacement_handle=replacement->handle();
  REQUIRE(table->LookupObject<XEvent>(replacement_handle).get()==replacement.get());
  REQUIRE(table->DuplicateHandle(replacement_handle,&alias)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(alias)==X_STATUS_SUCCESS);
  REQUIRE(table->ReleaseHandle(replacement_handle)==X_STATUS_SUCCESS);
  ordinary.reset();replacement.reset();
  denied_scope.reset();
#if !XE_PLATFORM_WIN32
  physical_scope.reset();
#endif
  memory.SystemHeapFree(page);
  emulator.reset();
}

TEST_CASE("Media alias final-close policy stays linearized during real table publication",
          "[kernel][native_media_owner][lifetime][concurrency]") {
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;MediaScratch scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path/"content"));
  REQUIRE(std::filesystem::create_directory(scratch.path/"cache"));
  auto emulator=std::make_unique<Emulator>("",scratch.path,scratch.path/"content",scratch.path/"cache");
  REQUIRE(emulator->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);
  auto* table=emulator->kernel_state()->object_table();
  const bool selected=GENERATE(false,true);
  for(size_t iteration=0;iteration<16;++iteration) {
    auto object=object_ref<XEvent>(new XEvent(emulator->kernel_state()));
    object->Initialize(true,false);
    const auto issuer=xe::kernel::test::NativeMediaDeniedAliasTestAccess::ProvisionalMetadataOnly(*object);
    REQUIRE(issuer);
    if(selected)xe::kernel::test::NativeMediaDeniedAliasTestAccess::SelectAliasDenialOnly(*object);
    const auto primary=object->handle();
    std::promise<void> ready,start;auto starting=start.get_future();
    X_STATUS published=X_STATUS_UNSUCCESSFUL;uint32_t alias=0xA7A7A7A7;
    std::thread publisher([&] {
      ready.set_value();starting.wait();
      published=table->AddHandle(object.get(),&alias,true);
    });
    ready.get_future().wait();start.set_value();
    const auto closed=table->ReleaseHandle(primary);
    publisher.join(); // No assertion or destruction races the actual publisher.
    REQUIRE(closed==X_STATUS_SUCCESS);
    if(XSUCCEEDED(published)) {
      REQUIRE(table->LookupObject<XEvent>(alias).get()==object.get());
      REQUIRE(table->ReleaseHandle(alias)==X_STATUS_SUCCESS);
    } else {
      REQUIRE(selected);REQUIRE(published==X_STATUS_INVALID_HANDLE);
      REQUIRE(alias==0xA7A7A7A7);
    }
    REQUIRE(object->handles().empty());
    uint32_t after=0xD7D7D7D7;
    const auto reopened=table->AddHandle(object.get(),&after,true);
    if(selected) {
      REQUIRE(reopened==X_STATUS_INVALID_HANDLE);REQUIRE(after==0xD7D7D7D7);
    } else {
      REQUIRE(reopened==X_STATUS_SUCCESS);
      REQUIRE(table->LookupObject<XEvent>(after).get()==object.get());
      REQUIRE(table->ReleaseHandle(after)==X_STATUS_SUCCESS);
    }
  }
  // Denial-only metadata on real XEvents exercises table locking and aliases;
  // it does not mint a native body/ref, initialization, Task or Close receipt.
  emulator.reset();
}
TEST_CASE("Counted table Reset invalidates escaped birth metadata without reminting it",
          "[kernel][native_media_owner][lifetime][counted]") {
  util::ObjectTable table;
  using Access=xe::kernel::test::NativeMediaDeniedAliasTestAccess;
  const auto old=Access::CountedBirth(table);
  REQUIRE(Access::CurrentCountedBirth(table,old));
  // This actual host object and table do not claim native guest allocation.
  auto object=object_ref<XObject>(new XObject(XObject::Type::Undefined));
  uint32_t handle=0;REQUIRE(table.AddHandle(object.get(),&handle,true)==X_STATUS_SUCCESS);
  REQUIRE(table.LookupObject<XObject>(handle).get()==object.get());
  table.Reset();REQUIRE(object->handles().empty());REQUIRE(old.expired());
  REQUIRE_FALSE(Access::CurrentCountedBirth(table,old));
  const auto fresh=Access::CountedBirth(table);
  REQUIRE(Access::CurrentCountedBirth(table,fresh));
  REQUIRE_FALSE(Access::CurrentCountedBirth(table,old));
  table.Reset();REQUIRE(fresh.expired());
}
TEST_CASE("Real sequential Kernels reject an escaped counted wrapper before current insertion",
          "[kernel][native_media_owner][lifetime][counted]") {
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;MediaScratch scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path/"content"));
  REQUIRE(std::filesystem::create_directory(scratch.path/"cache"));
  auto setup=[&] {
    auto owner=std::make_unique<Emulator>("",scratch.path,scratch.path/"content",scratch.path/"cache");
    REQUIRE(owner->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);return owner;
  };
  constexpr uint32_t page=0x90011000,body=page+0x110,type=page+0x300,output=page+0x500;
  auto prepare=[&](Emulator& owner) {
    auto& memory=*owner.memory();
    REQUIRE(memory.LookupHeap(page)->AllocFixed(page,0x1000,0x1000,
        kMemoryAllocationReserve|kMemoryAllocationCommit,kMemoryProtectRead|kMemoryProtectWrite));
    memory.Fill(page,0x1000,0xA7);
    X_OBJECT_HEADER header{};header.pointer_count=5;header.object_type_ptr=type;
    std::memcpy(memory.TranslateVirtual(body-sizeof(header)),&header,sizeof(header));
    // The genuine public counted-object primitive accepts this caller-owned
    // custom type. No native FA allocation or callback success is fabricated;
    // all procedures are zero, and the retained guest pointers never hit zero.
    X_OBJECT_TYPE custom{};std::memcpy(memory.TranslateVirtual(type),&custom,sizeof(custom));
  };
  auto call=[&](Emulator& owner,uint16_t ordinal,std::initializer_list<uint32_t> args) {
    auto* entry=owner.export_resolver()->GetExportByOrdinal("xboxkrnl.exe",ordinal);
    REQUIRE(entry);REQUIRE(entry->function_data.trampoline);
    PPCContext context{};context.virtual_membase=owner.memory()->virtual_membase();
    context.kernel_state=owner.kernel_state();context.processor=owner.processor();context.r[1]=page+0x800;
    size_t index=3;for(auto arg:args)context.r[index++]=arg;
    entry->function_data.trampoline(&context);return uint32_t(context.r[3]);
  };
  auto first=setup();prepare(*first);
  REQUIRE(call(*first,0x108,{body,0,1,output})==X_STATUS_SUCCESS);
  const auto first_handle=*first->memory()->TranslateVirtual<xe::be<uint32_t>*>(output);
  auto escaped=first->kernel_state()->object_table()->LookupObject<XObject>(first_handle);
  REQUIRE(escaped);const auto* first_kernel=first->kernel_state();
  REQUIRE(escaped->kernel_state()==first_kernel);
  // A same-Kernel native pointer may genuinely reopen an empty handle list.
  REQUIRE(call(*first,0xCF,{first_handle})==X_STATUS_SUCCESS);
  REQUIRE(escaped->handles().empty());
  REQUIRE(call(*first,0x10E,{body,output})==X_STATUS_SUCCESS);
  const auto reopened=*first->memory()->TranslateVirtual<xe::be<uint32_t>*>(output);
  REQUIRE(first->kernel_state()->object_table()->LookupObject<XObject>(reopened).get()==escaped.get());
  REQUIRE(call(*first,0xCF,{reopened})==X_STATUS_SUCCESS);
  REQUIRE(escaped->handles().empty());
  REQUIRE(call(*first,0x10E,{body,output})==X_STATUS_SUCCESS);
  REQUIRE(escaped->handles().size()==1);
  first.reset(); // Actual old table/Kernel/Memory teardown; wrapper stays escaped.
  REQUIRE(escaped->handles().empty()); // The real old table withdrew its alias.
  auto second=setup();prepare(*second);
  auto* current=second->kernel_state()->object_table();
  const auto count=current->GetAllObjects().size();
  std::array<uint8_t,sizeof(X_OBJECT_HEADER)> header_before{};
  std::memcpy(header_before.data(),second->memory()->TranslateVirtual(body-sizeof(X_OBJECT_HEADER)),header_before.size());
  REQUIRE(call(*second,0x108,{body,0,1,output})==X_STATUS_INVALID_HANDLE);
  REQUIRE(*second->memory()->TranslateVirtual<xe::be<uint32_t>*>(output)==0xA7A7A7A7);
  REQUIRE(current->GetAllObjects().size()==count);REQUIRE(escaped->handles().empty());
  REQUIRE(escaped->kernel_state()==first_kernel); // pointer comparison only
  REQUIRE(std::equal(header_before.begin(),header_before.end(),
      second->memory()->TranslateVirtual<const uint8_t*>(body-sizeof(X_OBJECT_HEADER))));
  REQUIRE(call(*second,0x10E,{body,output})==X_STATUS_INVALID_HANDLE);
  REQUIRE(*second->memory()->TranslateVirtual<xe::be<uint32_t>*>(output)==0); // real export's failure convention
  REQUIRE(current->GetAllObjects().size()==count);REQUIRE(escaped->handles().empty());
  REQUIRE(std::equal(header_before.begin(),header_before.end(),
      second->memory()->TranslateVirtual<const uint8_t*>(body-sizeof(X_OBJECT_HEADER))));
  // A refused insertion did not acquire a current wrapper or guest reference.
  // The caller's actual allocation reference remains separately owned; real
  // reference/dereference primitives affect only that current header. We keep
  // it above zero and make no native allocator/free-completion claim here.
  auto* current_header=second->memory()->TranslateVirtual<X_OBJECT_HEADER*>(body-sizeof(X_OBJECT_HEADER));
  REQUIRE(current_header->pointer_count==5);REQUIRE(current_header->handle_count==0);
  (void)call(*second,0x10F,{body});
  REQUIRE(current_header->pointer_count==6);REQUIRE(current_header->handle_count==0);
  (void)call(*second,0x105,{body});
  REQUIRE(current_header->pointer_count==5);REQUIRE(current_header->handle_count==0);
  REQUIRE(current->GetAllObjects().size()==count);REQUIRE(escaped->handles().empty());
  REQUIRE(call(*second,0x108,{body,0,1,output})==X_STATUS_INVALID_HANDLE);
  REQUIRE(current_header->pointer_count==5);REQUIRE(current_header->handle_count==0);
  // Rejection preserves the exact old map entry. Only its real last host owner
  // leaving removes that entry; a fresh current-Kernel insertion then succeeds.
  escaped.reset();
  REQUIRE(call(*second,0x108,{body,0,1,output})==X_STATUS_SUCCESS);
  const auto fresh_handle=*second->memory()->TranslateVirtual<xe::be<uint32_t>*>(output);
  auto fresh=current->LookupObject<XObject>(fresh_handle);REQUIRE(fresh);
  REQUIRE(fresh->kernel_state()==second->kernel_state());
  REQUIRE(call(*second,0xCF,{fresh_handle})==X_STATUS_SUCCESS);
  REQUIRE(fresh->handles().empty());fresh.reset();second.reset();
}
TEST_CASE("Ordinary counted reference lookup and paired release preserve real guest counts",
          "[kernel][native_listener][reference]") {
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;MediaScratch scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path/"content"));
  REQUIRE(std::filesystem::create_directory(scratch.path/"cache"));
  auto emulator=std::make_unique<Emulator>("",scratch.path,scratch.path/"content",scratch.path/"cache");
  REQUIRE(emulator->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);
  auto& memory=*emulator->memory();
  constexpr uint32_t page=0x90011000,body=page+0x110,type=page+0x300,output=page+0x500;
  REQUIRE(memory.LookupHeap(page)->AllocFixed(page,0x1000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,kMemoryProtectRead|kMemoryProtectWrite));
  memory.Fill(page,0x1000,0);
  X_OBJECT_HEADER header{};header.pointer_count=5;header.object_type_ptr=type;
  std::memcpy(memory.TranslateVirtual(body-sizeof(header)),&header,sizeof(header));
  // Real ordinary Object Manager primitive, caller-owned custom type. No
  // native listener body/registry/Task/readiness/close receipt is fabricated.
  const auto call=[&](uint16_t ordinal,std::initializer_list<uint32_t> args){
    auto* entry=emulator->export_resolver()->GetExportByOrdinal("xboxkrnl.exe",ordinal);
    REQUIRE(entry);REQUIRE(entry->function_data.trampoline);
    PPCContext context{};context.virtual_membase=memory.virtual_membase();
    context.kernel_state=emulator->kernel_state();context.processor=emulator->processor();context.r[1]=page+0x800;
    size_t index=3;for(auto arg:args)context.r[index++]=arg;
    entry->function_data.trampoline(&context);return uint32_t(context.r[3]);
  };
  REQUIRE(call(0x108,{body,0,1,output})==X_STATUS_SUCCESS);
  const uint32_t handle=*memory.TranslateVirtual<xe::be<uint32_t>*>(output);
  auto wrapper=emulator->kernel_state()->object_table()->LookupObject<XObject>(handle);REQUIRE(wrapper);
  const auto counts=[&]{return std::pair(int32_t(memory.TranslateVirtual<X_OBJECT_HEADER*>(body-sizeof(header))->pointer_count),
                                        int32_t(memory.TranslateVirtual<X_OBJECT_HEADER*>(body-sizeof(header))->handle_count));};
  const auto baseline=counts();REQUIRE(baseline.first>1);REQUIRE(baseline.second==1);
  REQUIRE(call(0x110,{handle,type,output})==X_STATUS_SUCCESS);
  CHECK(uint32_t(*memory.TranslateVirtual<xe::be<uint32_t>*>(output))==body);
  CHECK(counts()==std::pair(baseline.first+1,baseline.second));
  call(0x105,{body});CHECK(counts()==baseline);
  *memory.TranslateVirtual<xe::be<uint32_t>*>(output)=0xA7A7A7A7;
  CHECK(call(0x110,{handle,type+4,output})==X_STATUS_OBJECT_TYPE_MISMATCH);
  CHECK(uint32_t(*memory.TranslateVirtual<xe::be<uint32_t>*>(output))==0);CHECK(counts()==baseline);
  *memory.TranslateVirtual<xe::be<uint32_t>*>(output)=0xA7A7A7A7;
  CHECK(call(0x110,{0xFFFFFFFC,type,output})==X_STATUS_INVALID_HANDLE);
  CHECK(uint32_t(*memory.TranslateVirtual<xe::be<uint32_t>*>(output))==0);CHECK(counts()==baseline);
  REQUIRE(emulator->kernel_state()->object_table()->ReleaseHandle(handle)==X_STATUS_SUCCESS);
  REQUIRE(wrapper->handles().empty());wrapper.reset();emulator.reset();
}
TEST_CASE("Direct native source metadata and stream requests preserve their distinct real ABI",
          "[kernel][native_media_owner][direct][abi]") {
  const std::array<uint32_t,4> original{kNativeMediaApp,kNativeMediaSourceStream,0x90010000,0};
  REQUIRE(NativeMediaDirectOriginalArgumentsValid(0x1F4,original));
  for(uint16_t ordinal:{uint16_t(0x1F6),uint16_t(0x1F7),uint16_t(0x1FC),uint16_t(0x49F)})
    CHECK_FALSE(NativeMediaDirectOriginalArgumentsValid(ordinal,original));
  CHECK_FALSE(NativeMediaDirectOriginalArgumentsValid(0x1F4,std::span(original).first(3)));
  // B's scalar filter is never a pointer. The actual native writer requires
  // ten B4-byte slots when an array is supplied, or just count4 for sizing.
  std::array<uint32_t,5> metadata{0,0xFFFF1234,0,0,0x90012000};
  REQUIRE(NativeMediaDirectPayloadValid(kNativeMediaSourceMetadata,metadata));
  metadata[2]=0x90014000;metadata[3]=9;
  // It remains a valid wire request: the original native body returns its
  // actual capacity error before touching the undersized array.
  CHECK(NativeMediaDirectPayloadValid(kNativeMediaSourceMetadata,metadata));
  metadata[3]=10;REQUIRE(NativeMediaDirectPayloadValid(kNativeMediaSourceMetadata,metadata));
  CHECK(kNativeMediaSourceMetadataCapacity*kNativeMediaSourceMetadataBytes==0x708);
  const std::array<uint32_t,5> stream{0,0x90016000,0x40,0,0x90012000};
  REQUIRE(NativeMediaDirectPayloadValid(kNativeMediaSourceStream,stream));
  std::array<uint8_t,kNativeMediaFileIdentityBytes> identity;
  identity.fill(0x7F);
  auto* descriptor=identity.data()+kNativeMediaFileDescriptorOffset;
  descriptor[kNativeMediaFileNameBytes]=1;
  CHECK_FALSE(NativeMediaFileIdentityValid(identity));
  // The final permitted UTF16 terminator is at index260, immediately before
  // the tag. No terminator outside that real field can qualify this input.
  descriptor[0x208]=descriptor[0x209]=0;
  REQUIRE(NativeMediaFileIdentityValid(identity));
  CHECK_FALSE(NativeMediaFileIdentityValid(std::span(identity).first(0x28)));
  descriptor[kNativeMediaFileNameBytes]=2;
  descriptor[0x208]=descriptor[0x209]=0x7F;
  descriptor[0]=descriptor[1]=0; // Tag2 consumes descriptor+6, not this prefix.
  CHECK_FALSE(NativeMediaFileIdentityValid(identity));
  descriptor[6]=descriptor[7]=0;REQUIRE(NativeMediaFileIdentityValid(identity));
  descriptor[kNativeMediaFileNameBytes]=3;CHECK_FALSE(NativeMediaFileIdentityValid(identity));
}
namespace {
std::array<uint32_t, 8> TitleMediaFactoryArguments(
    const NativeMediaQueryFamily& family, uint32_t client, uint32_t rows) {
  return {client, kNativeMediaApp, family.read, family.close,
          family.workspace_bytes, rows, 0x20000001, 0x40000100};
}
}  // namespace

TEST_CASE("Stock Portable Device reads retain the factory client through mode 2",
          "[kernel][native_media_owner][title_mode2][portable_client]") {
  const auto binding = NativeMediaQueryForMessage(kNativeMediaQueryRead);
  REQUIRE(binding);
  const auto& family = *binding->family;
  constexpr uint32_t client = UINT32_MAX;
  constexpr uint32_t rows_requested = 0x9AE;
  constexpr uint32_t body = 0x40010000;
  constexpr uint32_t rows = 0x45610030;
  constexpr uint32_t overlap = 0x4486E10C;
  constexpr uint32_t capacity = 0x1F0158;
  constexpr uint32_t ordinal_sp = 0x40003000;
  constexpr uint32_t start_sp = ordinal_sp - 0xC0;
  constexpr uint32_t envelope = 0x40004000;
  const auto factory = TitleMediaFactoryArguments(family, client, rows_requested);
  const std::array<uint32_t, 6> header{
      kNativeMediaApp, family.read, family.close, client, rows_requested, 0x20000001};
  const std::array<uint32_t, 6> enumerate{0x68, 0, rows, capacity, 0, overlap};
  const auto request = NativeMediaTitleReadRequest::FromCountedBody(
      family, body, header, factory, enumerate);
  REQUIRE(request);
  const std::array<uint32_t, 8> words{
      client, 0x80000000, body + 0x18, rows, capacity, rows_requested, 0, overlap};
  std::array<uint8_t, 0x20> packet{};
  for (size_t i = 0; i < words.size(); ++i) {
    xe::store_and_swap<uint32_t>(packet.data() + i * sizeof(uint32_t), words[i]);
  }
  const std::array<uint32_t, 6> start{
      kNativeMediaApp, family.read, overlap, start_sp + 0x60, 0x20, start_sp + 0x58};
  const std::array<uint32_t, 2> options{0x00080002, 0};
  CHECK(request->MatchesStart(ordinal_sp, 0x816F1188, start, options, packet));
  CHECK(request->MatchesCopiedRequest(envelope, envelope + 0x1C, packet));

  xe::store_and_swap<uint32_t>(packet.data(), 0);
  CHECK_FALSE(request->MatchesStart(ordinal_sp, 0x816F1188, start, options, packet));
  CHECK_FALSE(request->MatchesCopiedRequest(envelope, envelope + 0x1C, packet));
  auto changed_header = header;
  changed_header[3] = 0;
  CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
      family, body, changed_header, factory, enumerate));
  changed_header = header;
  --changed_header[4];
  CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
      family, body, changed_header, factory, enumerate));
}

TEST_CASE("Flash title media reads match the original mode-2 request and result",
          "[kernel][native_media_owner][title_mode2]") {
  constexpr uint32_t body = 0x40010000;
  constexpr uint32_t rows = 0x40020000;
  constexpr uint32_t overlap = 0x4003025C;
  constexpr uint32_t caller_sp = 0x40041000;
  constexpr uint32_t sender_sp = caller_sp - 0xC0;
  constexpr uint32_t envelope = 0x40050000;
  for (const uint32_t message : {kNativeMediaQueryRead, kNativeMediaPictureQueryRead}) {
    const auto read = NativeMediaQueryForMessage(message);
    REQUIRE(read);
    const auto& family = *read->family;
    const uint32_t capacity = 2 * family.row_bytes;
    const std::array<uint32_t, 6> header{
        kNativeMediaApp, family.read, family.close, 0, 2, 0x20000001};
    const auto factory = TitleMediaFactoryArguments(family, 0, 2);
    const std::array<uint32_t, 6> enumerate{0x68, 0, rows, capacity, 0, overlap};
    const auto request = NativeMediaTitleReadRequest::FromCountedBody(
        family, body, header, factory, enumerate);
    REQUIRE(request);
    CHECK(request->body() == body);
    CHECK(request->body_bytes() == family.body_bytes());

    const std::array<uint32_t, 8> words{
        0, 0x80000000, body + 0x18, rows, capacity, 2, 0, overlap};
    alignas(uint32_t) std::array<uint8_t, 0x20> packet{};
    for (size_t n = 0; n < words.size(); ++n) {
      xe::store_and_swap<uint32_t>(packet.data() + n * sizeof(uint32_t), words[n]);
    }
    const std::array<uint32_t, 6> start{
        kNativeMediaApp, message, overlap, sender_sp + 0x60, 0x20, sender_sp + 0x58};
    const std::array<uint32_t, 2> options{0x00080002, 0};
    REQUIRE(request->MatchesStart(caller_sp, 0x816F1188, start, options, packet));
    CHECK_FALSE(request->MatchesStart(caller_sp, 0x816F1154, start, options, packet));
    CHECK_FALSE(request->MatchesStart(caller_sp + 16, 0x816F1188, start, options, packet));
    auto rewritten = start;
    rewritten[2] += 4;
    CHECK_FALSE(request->MatchesStart(caller_sp, 0x816F1188, rewritten, options, packet));
    auto wrong_mode = options;
    wrong_mode[0] = 4;
    CHECK_FALSE(request->MatchesStart(caller_sp, 0x816F1188, start, wrong_mode, packet));
    CHECK(request->MatchesCopiedRequest(envelope, envelope + 0x1C, packet));
    CHECK_FALSE(request->MatchesCopiedRequest(envelope, envelope + 0x18, packet));
    CHECK_FALSE(request->MatchesCopiedRequest(0xFFFFFFE0, 0xFFFFFFFC, packet));
    CHECK_FALSE(request->MatchesCopiedRequest(envelope, envelope + 0x1C,
                                              std::span(packet).first(0x1F)));
    packet[0x17] ^= 1;
    CHECK_FALSE(request->MatchesCopiedRequest(envelope, envelope + 0x1C, packet));

    auto other_header = header;
    other_header[2] = family.close == kNativeMediaQueryClose
                          ? kNativeMediaPictureQueryClose
                          : kNativeMediaQueryClose;
    CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
        family, body, other_header, factory, enumerate));
    other_header = header;
    other_header[4] = UINT32_MAX;
    CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
        family, body, other_header, factory, enumerate));
    auto other_args = enumerate;
    other_args[4] = rows + 4;
    CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
        family, body, header, factory, other_args));
    other_args = enumerate;
    other_args[5] = 0;
    CHECK_FALSE(NativeMediaTitleReadRequest::FromCountedBody(
        family, body, header, factory, other_args));

    // The browser can consume real rows from ERROR_NO_MORE_ITEMS.
    constexpr uint32_t no_more_items = 0x80070103;
    std::array<uint32_t, 7> published{0x65B, 1, 0, 0, 0, 0, no_more_items};
    CHECK(request->MatchesPublishedResult(no_more_items, 1, no_more_items, published));
    CHECK_FALSE(request->MatchesPublishedResult(no_more_items, 0, no_more_items, published));
    CHECK_FALSE(request->MatchesPublishedResult(no_more_items, 1, 0, published));
    published[0] = 997;
    CHECK_FALSE(request->MatchesPublishedResult(no_more_items, 1, no_more_items, published));
    published = {0, 2, 0, 0, 0, 0, 0};
    CHECK(request->MatchesPublishedResult(0, 2, 0, published));
    published[1] = 3;
    CHECK_FALSE(request->MatchesPublishedResult(0, 3, 0, published));

    // A short writable buffer remains an admissible shape. Only the original
    // caller is permitted to report the native insufficient-buffer result.
    other_args = enumerate;
    other_args[3] = family.row_bytes - 1;
    const auto short_read = NativeMediaTitleReadRequest::FromCountedBody(
        family, body, header, factory, other_args);
    REQUIRE(short_read);
    constexpr uint32_t insufficient = 0x8007007A;
    published = {0x65B, 0, 0, 0, 0, 0, insufficient};
    CHECK(short_read->MatchesPublishedResult(insufficient, 0, insufficient, published));
    published[1] = 1;
    CHECK_FALSE(short_read->MatchesPublishedResult(insufficient, 1, insufficient, published));
  }
}

TEST_CASE("Stock music player controls use the exact null-overlap request layouts",
          "[kernel][native_media_owner][music_control]") {
  using Control = NativeMediaDashMusicControl;
  using Provenance = NativeXmsgProvenance;
  constexpr uint32_t sp = 0x70004000;
  for (const auto& site : Control::kSites) {
    const auto& link = site.link;
    CHECK(Control::ForInstruction(link.instruction) == &site);
    CHECK(Provenance::IsDashImportLink(link.function, link.instruction, link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function + 4, link.instruction,
                                            link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function, link.instruction,
                                            link.word ^ 2, link.target));

    std::array<uint32_t, 5> request{kNativeMediaApp, site.message, 0, sp + 0x50,
                                    site.packet_bytes};
    CHECK(Control::MatchesStart(site, sp, request));
    request[2] = sp + 0x80;
    CHECK_FALSE(Control::MatchesStart(site, sp, request));
    request[2] = 0;
    --request[4];
    CHECK_FALSE(Control::MatchesStart(site, sp, request));
  }
  std::array<uint32_t, 2> user_mode{0, 2};
  CHECK(Control::MatchesPacket(*Control::ForInstruction(0x9224951C), user_mode));
  CHECK_FALSE(Control::MatchesPacket(*Control::ForInstruction(0x92249344), user_mode));
  user_mode[1] = 0x70009000;
  CHECK(Control::MatchesPacket(*Control::ForInstruction(0x92249344), user_mode));

  const auto& source = *Control::ForInstruction(0x92249868);
  std::array<uint32_t, 3> query{0, 0, 0xFFFFFF80};
  CHECK_FALSE(Control::MatchesPacket(source, query));
  query[2] = 0x70100000;
  CHECK(Control::MatchesPacket(source, query));
  query[1] = 1;
  CHECK_FALSE(Control::MatchesPacket(source, query));
}

TEST_CASE("Stock music append and queued start carry separate request layouts",
          "[kernel][native_media_owner][music_transport]") {
  using Transport = NativeMediaDashMusicTransport;
  using Setup = NativeMediaDashMusicSetup;
  using Provenance = NativeXmsgProvenance;
  constexpr uint32_t playlist = 0x40100030, rows = 0x42000030, sp = 0x7011F000;
  std::array<uint32_t, 7> append{0, playlist, rows, 0, 2, 0, 0};
  CHECK(Transport::MatchesAppendPacket(append));
  append[4] = 0;
  CHECK_FALSE(Transport::MatchesAppendPacket(append));
  append[4] = Setup::kTrackCapacity + 1;
  CHECK_FALSE(Transport::MatchesAppendPacket(append));
  append[4] = 2;
  append[2] = 0xFFFFFE00;
  CHECK_FALSE(Transport::MatchesAppendPacket(append));
  append[2] = rows;
  append[6] = 1;
  CHECK_FALSE(Transport::MatchesAppendPacket(append));

  const auto& start_site = Transport::kSites[0];
  Transport::Packet start{0, playlist, 0, 1};
  CHECK(Transport::MatchesPacket(start_site, start));
  start[2] = Setup::kTrackCapacity;
  CHECK_FALSE(Transport::MatchesPacket(start_site, start));
  start[2] = 0;
  start[1] = 0;
  CHECK_FALSE(Transport::MatchesPacket(start_site, start));

  std::array<uint32_t, 4> process{kNativeMediaApp, Transport::kStart, sp + 0x50, 0x10};
  CHECK(Transport::MatchesImport(start_site, sp, process));
  process[3] = 0x1C;
  CHECK_FALSE(Transport::MatchesImport(start_site, sp, process));
  for (const auto& site : Transport::kSites) {
    const auto& link = site.link;
    CHECK(Transport::ForInstruction(link.instruction) == &site);
    CHECK(Provenance::IsDashImportThunk(link.target));
    CHECK(Provenance::IsDashImportLink(link.function, link.instruction, link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function, link.instruction, link.word,
                                             Provenance::kDashImportThunk));
    process = {kNativeMediaApp, site.message, sp + site.packet_offset, site.packet_bytes};
    CHECK(Transport::MatchesImport(site, sp, process));
    process[2] -= 4;
    CHECK_FALSE(Transport::MatchesImport(site, sp, process));
    if (site.message == Transport::kStart) continue;
    std::array<uint32_t, 2> scalar{0, 1};
    auto words = std::span(scalar).first(site.packet_bytes / 4);
    CHECK(Transport::MatchesPacket(site, words));
    scalar[0] = 7;
    CHECK_FALSE(Transport::MatchesPacket(site, words));
    scalar[0] = 0;
    if (site.message == 0x70004) {
      scalar[1] = 2;
      CHECK_FALSE(Transport::MatchesPacket(site, words));
    }
  }
}

TEST_CASE("Stock music clock and volume match the Dashboard producer packets",
          "[kernel][native_media_owner][music_transport]") {
  using Status = NativeMediaDashMusicStatus;
  using Control = NativeMediaDashMusicControl;
  using Provenance = NativeXmsgProvenance;
  const auto& clock = *Status::ForInstruction(0x92249AEC);
  std::array<uint32_t, 5> outputs{0, 0, 0, 0x7011F050, 0};
  CHECK(Status::MatchesPacket(clock, outputs));
  outputs[3] |= 1;
  CHECK_FALSE(Status::MatchesPacket(clock, outputs));
  outputs[3] = 0;
  CHECK_FALSE(Status::MatchesPacket(clock, outputs));
  for (const auto& site : Status::kSites) {
    const auto& link = site.link;
    CHECK(Provenance::IsDashImportLink(link.function, link.instruction, link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function, link.instruction, link.word ^ 4,
                                             link.target));
  }
  const auto& get_volume = *Status::ForInstruction(0x922499EC);
  std::array<uint32_t, 3> gain{0, 1, 0x7011F050};
  REQUIRE(Status::MatchesPacket(get_volume, gain));
  REQUIRE(Status::Outputs(get_volume, gain).size() == 1);
  CHECK(Status::Outputs(get_volume, gain).front() == gain[2]);
  gain[1] = 2;
  CHECK_FALSE(Status::MatchesPacket(get_volume, gain));
  gain[1] = 1;
  gain[2] = 0;
  CHECK_FALSE(Status::MatchesPacket(get_volume, gain));
  gain[2] = 0x7011F051;
  CHECK_FALSE(Status::MatchesPacket(get_volume, gain));

  const auto& set_volume = *Control::ForInstruction(0x92249A60);
  std::array<uint32_t, 3> ratio{0, 0x3F000000, 1};
  CHECK(Control::MatchesPacket(set_volume, ratio));
  ratio[1] = 0x7FC00000;
  CHECK_FALSE(Control::MatchesPacket(set_volume, ratio));
  ratio[1] = 0x3F800001;
  CHECK_FALSE(Control::MatchesPacket(set_volume, ratio));
  ratio[1] = 0x3F000000;
  ratio[2] = 2;
  CHECK_FALSE(Control::MatchesPacket(set_volume, ratio));

  const auto& current = *Control::ForInstruction(0x9224A3E8);
  std::array<uint32_t, 3> song{0, 0, 0x7011F050};
  CHECK(Control::MatchesPacket(current, song));
  song[1] = 0x7011F500;
  CHECK(Control::MatchesPacket(current, song));
  song[2] = 0;
  CHECK(Control::MatchesPacket(current, song));
  song[1] = 0xFFFFFF00;
  CHECK_FALSE(Control::MatchesPacket(current, song));
  song[1] = 0;
  CHECK_FALSE(Control::MatchesPacket(current, song));
}

TEST_CASE("Now Playing uses its own counted playlist cursor and synchronous rows",
          "[kernel][native_media_owner][music_playlist]") {
  using Playlist = NativeMediaDashMusicPlaylist;
  using Setup = NativeMediaDashMusicSetup;
  using Provenance = NativeXmsgProvenance;
  std::array<uint32_t, 8> create{UINT32_MAX, kNativeMediaApp, Playlist::kRead,
      Playlist::kClose, 0x14, Setup::kTrackCapacity, 0x20000001, 0x7008E050};
  CHECK(Playlist::MatchesCreate(create));
  CHECK(Playlist::Family().row_bytes == 8);
  CHECK(Playlist::Family().body_bytes() == 0x2C);
  CHECK_FALSE(NativeMediaDashMusicQuery::MatchesSongCreate(create));
  const auto valid = create;
  create[6] = 0x20000000;
  CHECK_FALSE(Playlist::MatchesCreate(create));
  create = valid;
  create[5] = 8999;
  CHECK_FALSE(Playlist::MatchesCreate(create));
  create = valid;
  create[2] = NativeMediaDashMusicQuery::kSongRead;
  CHECK_FALSE(Playlist::MatchesCreate(create));
  create = valid;
  create[7] |= 2;
  CHECK_FALSE(Playlist::MatchesCreate(create));

  constexpr uint32_t owner = 0x42000000;
  std::array<uint32_t, 6> read{0x231, 0, owner + 0x148,
                              0x11940, owner + 0x11A88, 0};
  CHECK(Playlist::MatchesRead(owner, read));
  CHECK_FALSE(Playlist::MatchesRead(0xFFFF0000, read));
  auto another = read;
  another[5] = owner + 0x11E74;
  CHECK_FALSE(Playlist::MatchesRead(owner, another));
  another = read;
  another[4] = another[2];
  CHECK_FALSE(Playlist::MatchesRead(owner, another));
  another = read;
  another[3] -= 8;
  CHECK_FALSE(Playlist::MatchesRead(owner, another));
  const auto& link = Playlist::kReadCall;
  CHECK(Provenance::IsDashTitleReadLink(link.function, link.instruction, link.word, link.target));
  CHECK_FALSE(Provenance::IsDashTitleReadLink(link.function + 4, link.instruction, link.word,
                                            link.target));
  for (const auto& import : {Playlist::kInitImport, Playlist::kStateImport}) {
    CHECK(Provenance::IsDashImportLink(
        import.function, import.instruction, import.word, import.target));
    CHECK_FALSE(Provenance::IsDashImportLink(
        import.function, import.instruction, import.word ^ 1, import.target));
  }
}

TEST_CASE("Stock Dashboard music bootstrap passes the native playlist and workspace ABI",
          "[kernel][native_media_owner][music_setup]") {
  using Setup = NativeMediaDashMusicSetup;
  using Provenance = NativeXmsgProvenance;
  constexpr uint32_t sp = 0x7011F000, playlist = 0x40A50000, rows = 0x42000000;
  for (const auto& site : Setup::kSites) {
    const auto& link = site.link;
    REQUIRE(Setup::ForInstruction(link.instruction) == &site);
    CHECK(Provenance::IsDashImportLink(link.function, link.instruction, link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function + 4, link.instruction, link.word, link.target));
    CHECK_FALSE(Provenance::IsDashImportLink(link.function, link.instruction, link.word, link.target + 4));
    std::array<uint32_t, 6> arguments{kNativeMediaApp, site.message, 0, sp + site.packet_offset,
                                       site.packet_words * 4, sp + site.options_offset};
    CHECK(Setup::MatchesStart(site, sp, arguments));
    arguments[2] = sp + 0x90;
    CHECK_FALSE(Setup::MatchesStart(site, sp, arguments));
    arguments[2] = 0;
    arguments[5] += 4;
    CHECK_FALSE(Setup::MatchesStart(site, sp, arguments));
  }
  CHECK(Setup::MatchesOptions(std::array<uint32_t, 2>{0x00080002, 0}));
  CHECK_FALSE(Setup::MatchesOptions(std::array<uint32_t, 2>{0x00080002, 1}));
  CHECK_FALSE(Setup::MatchesOptions(std::array<uint32_t, 2>{0, 0}));

  const auto& create = *Setup::ForInstruction(0x9224A754);
  std::array<uint32_t, 9> create_words{0, playlist, Setup::kPlaylistBytes, 0,
                                       9000, 0, 0, 0, Setup::kPlaylistOutput};
  CHECK(Setup::MatchesPacket(create, create_words));
  --create_words[2];
  CHECK_FALSE(Setup::MatchesPacket(create, create_words));
  ++create_words[2];
  create_words[8] = sp + 0x80;
  CHECK_FALSE(Setup::MatchesPacket(create, create_words));
  CHECK_FALSE(Setup::MatchesPacket(create, std::span(create_words).first(8)));

  const auto& register_player = *Setup::ForInstruction(0x92248AD4);
  std::array<uint32_t, 6> registration{0, rows, 0x8721C0, 3, 7, playlist};
  CHECK(Setup::MatchesPacket(register_player, registration));
  registration[5] = 4;
  CHECK(Setup::MatchesPacket(register_player, registration));
  // A syntactically valid address still needs the actual creation receipt
  // and allocator backing. The packet check is intentionally memory-free.
  registration[5] = 0xFFFF0000;
  CHECK_FALSE(Setup::MatchesPacket(register_player, registration));
  registration[5] = playlist;
  --registration[2];
  CHECK_FALSE(Setup::MatchesPacket(register_player, registration));

  const auto& workspace = *Setup::ForInstruction(0x92248C18);
  CHECK(Setup::MatchesPacket(workspace, std::array<uint32_t, 4>{0, 0, rows, 0x02480000}));
  CHECK(Setup::MatchesPacket(workspace, std::array<uint32_t, 4>{0, 3, 0, 0}));
  CHECK_FALSE(Setup::MatchesPacket(workspace, std::array<uint32_t, 4>{0, 3, rows, 0}));
  CHECK_FALSE(Setup::MatchesPacket(workspace, std::array<uint32_t, 4>{0, 0, 0, 0}));
  const auto& deletion = *Setup::ForInstruction(0x9224A820);
  CHECK(Setup::MatchesPacket(deletion, std::array<uint32_t, 2>{0, playlist}));
  CHECK_FALSE(Setup::MatchesPacket(deletion, std::array<uint32_t, 2>{0, 0}));
  const auto& reset = *Setup::ForInstruction(0x92248938);
  CHECK(Setup::MatchesPacket(reset, std::array<uint32_t, 2>{0, playlist}));
  CHECK_FALSE(Setup::MatchesPacket(reset, std::array<uint32_t, 2>{2, playlist}));
}

TEST_CASE("Stock Play All uses the registered rows and its own cancel sites",
          "[kernel][native_media_owner][title_read_admission][music_query]") {
  using Music = NativeMediaDashMusicQuery;
  using Provenance = NativeXmsgProvenance;
  using Phase = Music::Phase;
  const auto& read = Music::kPlaybackRead;
  CHECK(Provenance::IsDashTitleReadLink(read.function, read.instruction, read.word, read.target));
  for (const auto& cancel : {Music::kPlaybackCancel, Music::kPlaybackClose}) {
    CHECK(Provenance::IsDashTitleCancelCall(cancel.function, cancel.instruction, cancel.word,
                                          cancel.target));
    CHECK_FALSE(Provenance::IsDashTitleCancelCall(cancel.function, cancel.instruction, cancel.word,
                                                read.target));
  }
  CHECK(Music::MatchesPlaybackOwner(0x40100000, 0x40111E74));
  CHECK_FALSE(Music::MatchesPlaybackOwner(0x40100000, 0x4010036C));
  CHECK_FALSE(Music::MatchesPlaybackOwner(0xFFFF0000, 0x00001E74));
  CHECK(Music::RowBytes(Phase::kPlaybackSongs) == 0x3D8);
  constexpr uint32_t sp = 0x70100000;
  const auto& init = Music::kPlaybackInitialize;
  CHECK(Music::MatchesInitializer(Phase::kPlaybackSongs, Music::kSongInit,
                                  init.target, sp, init.instruction + 4, sp + 0xE0));
  CHECK_FALSE(Music::MatchesInitializer(Phase::kSongs, Music::kSongInit,
                                        init.target, sp, init.instruction + 4, sp + 0xE0));
  CHECK_FALSE(Music::MatchesInitializer(Phase::kPlaybackSongs, Music::kSongInit,
                                        init.target, sp, init.instruction + 4, sp + 0xE4));
  constexpr uint32_t workspace = 0x200B18;
  std::array<uint32_t, 7> words{0, 0x92A5A018, 0, 0, 1, 4, workspace};
  CHECK(Music::MatchesSongInit(workspace, words, Phase::kPlaybackSongs));
  CHECK_FALSE(Music::MatchesSongInit(workspace, words, Phase::kSongs));
  words[4] = 6;
  CHECK(Music::MatchesSongInit(workspace, words, Phase::kPlaybackSongs));
  words[5] = 0xD;
  CHECK_FALSE(Music::MatchesSongInit(workspace, words, Phase::kPlaybackSongs));
}

TEST_CASE("Stock music enumeration preserves the native owner and read windows",
          "[kernel][native_media_owner][title_read_admission][music_query]") {
  using Music = NativeMediaDashMusicQuery;
  using Phase = Music::Phase;
  using Owner = NativeXmsgProvenance;
  for (const auto& link : {Music::kFirstRead, Music::kNextRead, Music::kCancel}) {
    CHECK(Owner::IsDashMusicLink(link.function, link.instruction, link.word, link.target));
    CHECK_FALSE(Owner::IsDashMusicLink(link.function, link.instruction, link.word ^ 1, link.target));
    CHECK_FALSE(Owner::IsDashMusicLink(link.function, link.instruction, link.word, link.target + 4));
  }
  constexpr uint32_t owner = 0x40010000, buffer = 0x45610030, bytes = 0x4B12C0;
  constexpr uint32_t overlap = owner + Music::kOverlap, sp = 0x70001000;
  CHECK(Music::MatchesOwner(owner, overlap));
  CHECK_FALSE(Music::MatchesOwner(owner, overlap + 4));
  CHECK_FALSE(Music::MatchesOwner(0xFFFFFF00, 0x26C));
  CHECK(Music::MatchesInitializer(Phase::kFirstFolders, kNativeMediaQueryInit,
      0x92248198, sp - 0xE0, 0x923504B0, sp));
  CHECK(Music::MatchesInitializer(Phase::kMoreFolders, kNativeMediaQueryInit,
      0x92248198, sp - 0xE0, 0x923508E4, sp));
  CHECK_FALSE(Music::MatchesInitializer(Phase::kMoreFolders, kNativeMediaQueryInit,
      0x92248198, sp - 0xE0, 0x923504B0, sp));
  CHECK(Music::MatchesInitializer(Phase::kSongs, Music::kSongInit,
      0x92249568, sp - 0xE0, 0x92350788, sp));
  CHECK_FALSE(Music::MatchesInitializer(Phase::kSongs, kNativeMediaQueryInit,
      0x92248198, sp - 0xE0, 0x923508E4, sp));
  CHECK_FALSE(Music::ContinuationPhase(1));
  CHECK(Music::ContinuationPhase(2) == Phase::kMoreFolders);
  CHECK(Music::ContinuationPhase(3) == Phase::kSongs);
  CHECK(Music::MatchesWindow(Phase::kFirstFolders, buffer, bytes, 0, 0, buffer, bytes));
  constexpr uint32_t prefix = 3 * kNativeMediaRowBytes;
  CHECK(Music::MatchesWindow(Phase::kMoreFolders, buffer, bytes, 3, 0, buffer + prefix, bytes - prefix));
  CHECK(Music::MatchesWindow(Phase::kSongs, buffer, bytes, 1, 2, buffer + prefix, bytes - prefix));
  CHECK_FALSE(Music::MatchesWindow(Phase::kMoreFolders, buffer, bytes, 3, 0, buffer, bytes - prefix));
  CHECK_FALSE(Music::MatchesWindow(Phase::kMoreFolders, buffer, bytes, 3, 0, buffer + prefix, bytes));
  CHECK_FALSE(Music::MatchesWindow(Phase::kMoreFolders, buffer, bytes, 1, 2, buffer + prefix, bytes - prefix));
  CHECK_FALSE(Music::MatchesWindow(Phase::kSongs, buffer, bytes, UINT32_MAX, UINT32_MAX, buffer, bytes));
  CHECK_FALSE(Music::MatchesWindow(Phase::kFirstFolders, 0xFFFFFF00, bytes, 0, 0, 0xFFFFFF00, bytes));
  CHECK_FALSE(Music::MatchesWindow(Phase::kSongs, buffer, Music::kSongRowBytes - 4,
      0, 0, buffer, Music::kSongRowBytes - 4));

  const auto workspace = buffer + 0x10000;
  const std::array<uint32_t, 7> init{0, owner, 0, 0, 1, 0xD, workspace};
  CHECK(Music::MatchesSongInit(workspace, init));
  auto invalid = init;
  invalid[2] = owner + 0x28;
  CHECK_FALSE(Music::MatchesSongInit(workspace, invalid));
  invalid = init;
  invalid[5] = 4;
  CHECK_FALSE(Music::MatchesSongInit(workspace, invalid));
  invalid = init;
  invalid[3] = 1;
  invalid[4] = 0;
  CHECK_FALSE(Music::MatchesSongInit(workspace, invalid));
  invalid = init;
  invalid[4] = 6;
  CHECK_FALSE(Music::MatchesSongInit(workspace, invalid));
  invalid[1] = 0;
  invalid[2] = owner + 0x28;
  CHECK(Music::MatchesSongInit(workspace, invalid));
  constexpr uint32_t capacity = bytes - prefix, count = capacity / Music::kSongRowBytes;
  const std::array<uint32_t, 8> factory{UINT32_MAX, kNativeMediaApp, Music::kSongRead,
      Music::kSongClose, Music::kSongWorkspaceBytes, count, 0x20000001, owner + Music::kHandle};
  CHECK(Music::MatchesSongCreate(factory));
  const std::array<uint32_t, 6> header{kNativeMediaApp, Music::kSongRead,
      Music::kSongClose, UINT32_MAX, count, 0x20000001};
  const std::array<uint32_t, 6> args{0xF80001B0, 0, buffer + prefix, capacity, 0, overlap};
  const auto request = NativeMediaTitleReadRequest::FromCountedBody(
      Music::SongFamily(), workspace - kNativeMediaEnumHeaderBytes, header, factory, args);
  REQUIRE(request);
  CHECK(request->message() == Music::kSongRead);
  CHECK(request->capacity() == capacity);
  CHECK(NativeMediaTitleReadProvider::SourceLookupReturn(Music::kSongRead) == 0x81866B50);
}

TEST_CASE("Flash native media binds the wrapped 250 to its original browser record",
          "[kernel][native_media_owner][title_mode2][title_read_admission]") {
  using Owner = NativeXmsgProvenance;
  using Record = NativeMediaDashReadRecord;
  CHECK(Owner::IsDashImportThunk(Owner::kDashTitleReadThunk) ==
        Owner::kDashTitleReadOwnsRetirement);
  CHECK(Owner::IsDashImportThunk(Owner::kDashImportThunk));
  CHECK(Owner::IsDashImportThunk(Owner::kDashQueryInitThunk));
  CHECK(Owner::IsDashTitleReadLink(0x92293810, 0x92293A7C, 0x4857E0BD, 0x92811B38));
  CHECK_FALSE(Owner::IsDashTitleReadLink(0x92293810, 0x92293A7C, 0x4857E0BC, 0x92811B38));
  CHECK_FALSE(Owner::IsDashTitleReadLink(0x92293810, 0x92293A7C, 0x4857E0BD, 0x9293A19C));
  CHECK_FALSE(Owner::IsDashImportLink(0x92293810, 0x92293A7C, 0x4857E0BD, 0x92811B38));
  CHECK(Owner::IsDashTitleReadTail(0x92811B38, 0x92811B4C, 0x48128650, 0x9293A19C));
  CHECK_FALSE(Owner::IsDashTitleReadTail(0x92811B38, 0x92811B4C, 0x48128651, 0x9293A19C));
  CHECK_FALSE(Owner::IsDashTitleReadTail(0x92811B38, 0x92811B4C, 0x48128650, 0x9293A07C));

  constexpr uint32_t deck = 0x40010000, record = deck + 2 * Record::kBytes;
  constexpr uint32_t overlap = record + Record::kOverlap;
  CHECK(Record::Matches(deck, 2, 0x568, record, overlap));
  CHECK_FALSE(Record::Matches(deck, 2, 0x568, record, overlap + 4));
  CHECK_FALSE(Record::Matches(deck, 2, 0x568, record, overlap + Record::kBytes));
  CHECK_FALSE(Record::Matches(deck, 3, 0x568, record, overlap));
  CHECK_FALSE(Record::Matches(0xFFFFFF00, 0, 0, 0xFFFFFF00, 0x15C));
  CHECK_FALSE(Record::Matches(deck, UINT32_MAX, 0, deck, deck + Record::kOverlap));

  std::array<uint32_t, 7> old_result{0x65B, 1, 0, 0, 0, 0, 0x80070103};
  CHECK(Record::IdleEventless(old_result));
  for (const size_t index : {2, 3, 4}) {
    auto installed = old_result;
    installed[index] = 0x40008000;
    CHECK_FALSE(Record::IdleEventless(installed));
  }
  old_result[0] = 997;
  CHECK_FALSE(Record::IdleEventless(old_result));

  constexpr uint32_t parent = 0x40002000, init = parent - 0xE0;
  CHECK(Record::MatchesInitializer(0x7001C, 0x92248198, init, 0x922939EC, parent));
  CHECK(Record::MatchesInitializer(0x7001F, 0x922482E8, init, 0x92293A14, parent));
  CHECK_FALSE(Record::MatchesInitializer(0x7001C, 0x922482E8, init, 0x922939EC, parent));
  CHECK_FALSE(Record::MatchesInitializer(0x7001F, 0x922482E8, init, 0x922939EC, parent));
  CHECK_FALSE(Record::MatchesInitializer(0x7001C, 0x92248198, init, 0x922939EC, parent + 16));
  CHECK_FALSE(Record::MatchesInitializer(0x7002B, 0x922482E8, init, 0x92293A14, parent));
}

TEST_CASE("Flash title media retains the selected cursor through ordinal and cancel rundown",
          "[kernel][native_media_owner][title_mode2][title_read_reservation]") {
  using Owner = NativeXmsgProvenance;
  using Ordinal = NativeMediaTitleReadOrdinal;
  CHECK(Owner::IsDashTitleCancelCall(0x92293008, 0x92293058, 0x4857E011, 0x92811068));
  CHECK_FALSE(Owner::IsDashTitleCancelCall(0x92293008, 0x92293058, 0x4857E010, 0x92811068));
  CHECK_FALSE(Owner::IsDashTitleCancelCall(0x92293008, 0x92293058, 0x4857E011, 0x9293A07C));
  CHECK(Owner::IsDashTitleCancelLink(0x92811068, 0x92811078, 0x48129005, 0x9293A07C));
  CHECK_FALSE(Owner::IsDashTitleCancelLink(0x92811068, 0x92811078, 0x48129004, 0x9293A07C));
  CHECK_FALSE(Owner::IsDashTitleCancelLink(0x92811068, 0x92811078, 0x48129005, 0x9293A19C));
  using Record = NativeMediaDashReadRecord;
  CHECK(Owner::HooksDashTitleCancelEntry(0x92811068) == Owner::kDashTitleReadOwnsRetirement);
  CHECK_FALSE(Owner::HooksDashTitleCancelEntry(0x92811078));
  CHECK(Owner::IsDashImportThunk(0x9293A07C) == Owner::kDashTitleReadOwnsRetirement);
  constexpr uint32_t wrapper_sp = 0x40003100, overlap = 0x4000325C;
  CHECK(Record::MatchesCancelFrame(wrapper_sp, wrapper_sp - 0x60, overlap, overlap));
  CHECK_FALSE(Record::MatchesCancelFrame(wrapper_sp, wrapper_sp - 0x50, overlap, overlap));
  CHECK_FALSE(Record::MatchesCancelFrame(wrapper_sp, wrapper_sp - 0x60, overlap, overlap + 4));
  CHECK_FALSE(Record::MatchesCancelFrame(wrapper_sp, wrapper_sp - 0x60, 0, 0));

  constexpr uint32_t entry = 0x40002100, sp = entry - 0xC0;
  CHECK(Ordinal::MatchesReferenceOutput(entry, sp, sp + 0x50));
  CHECK_FALSE(Ordinal::MatchesReferenceOutput(entry, sp, sp + 0x60));
  CHECK_FALSE(Ordinal::MatchesReferenceOutput(entry, sp + 16, sp + 0x50));
  CHECK(Ordinal::MatchesDedicatedWorker(Ordinal::kTaskStartFlags));
  CHECK_FALSE(Ordinal::MatchesDedicatedWorker(kNativeMediaDashTitleQueueFlags));
  CHECK_FALSE(Ordinal::MatchesDedicatedWorker(0x83));

  Ordinal original;
  CHECK(original.CanRetire(false, false, false));  // Never entered guest.
  original.issued = true;
  CHECK_FALSE(original.CanRetire(false, false, false));
  original.entered = original.reference_returned = original.ordinal_returned = true;
  CHECK_FALSE(original.CanRetire(false, false, false));
  original.reference_entered = true;
  CHECK(original.CanRetire(false, false, false));  // Original CountedRef refusal.
  CHECK_FALSE(original.CanRetire(true, false, false));
  original.reference_acquired = true;
  CHECK_FALSE(original.CanRetire(true, true, false));  // Own CountedRef still outstanding.
  original.reference_released = true;
  CHECK_FALSE(original.CanRetire(true, true, false));  // Missing actual release entry.
  original.release_entered = true;
  CHECK_FALSE(original.CanRetire(true, false, false));  // Caller return alone.
  CHECK_FALSE(original.CanRetire(false, true, false));
  CHECK_FALSE(original.CanRetire(true, true, true));  // Concurrent native Cancel.
  CHECK(original.CanRetire(true, true, false));
  original.ordinal_returned = false;
  CHECK_FALSE(original.CanRetire(true, true, false));  // Worker beat caller back.
}

TEST_CASE("Flash queued FA media results use the original private wrapper outputs",
          "[kernel][native_media_owner][title_mode2][title_read_provider]") {
  using Provider = NativeMediaTitleReadProvider;
  constexpr uint32_t sp = 0x40002100;
  CHECK(Provider::MatchesFrame(sp, 0x8170676C, sp + 0x50, sp + 0x54));
  CHECK_FALSE(Provider::MatchesFrame(sp, 0x81706724, sp + 0x50, sp + 0x54));
  CHECK_FALSE(Provider::MatchesFrame(sp, 0x8170676C, sp + 0x54, sp + 0x50));
  CHECK_FALSE(Provider::MatchesFrame(0xFFFFFFF0, 0x8170676C, 0x40, 0x44));
  CHECK(Provider::FamilyBranch(kNativeMediaQueryRead) == 0x18C);
  CHECK(Provider::FamilyBranch(kNativeMediaPictureQueryRead) == 0x1CC);
  CHECK_FALSE(Provider::FamilyBranch(kNativeMediaSourceMetadata));
  CHECK(Provider::SourceLookupReturn(kNativeMediaQueryRead) == 0x81866A90);
  CHECK(Provider::SourceLookupReturn(kNativeMediaPictureQueryRead) == 0x81866C10);
  CHECK_FALSE(Provider::SourceLookupReturn(kNativeMediaSourceMetadata));

  const auto read = NativeMediaQueryForMessage(kNativeMediaPictureQueryRead);
  REQUIRE(read);
  const std::array<uint32_t, 6> header{
      kNativeMediaApp, read->family->read, read->family->close, 0, 4, 0x20000001};
  const std::array<uint32_t, 6> args{0x68, 0, 0x40012000, 2 * read->family->row_bytes,
                                     0, 0x40013000};
  const auto request = NativeMediaTitleReadRequest::FromCountedBody(
      *read->family, 0x40010000, header,
      TitleMediaFactoryArguments(*read->family, 0, 4), args);
  REQUIRE(request);
  CHECK(request->MatchesProviderItems(2));
  CHECK_FALSE(request->MatchesProviderItems(3));
  // An original short result still carries native picture rows.
  const Provider::Result short_result{0, 2, 0x80070103};
  const std::array<uint32_t, 7> published{0, 2, 0, 0, 0, 0, 0x80070103};
  CHECK(request->MatchesPublishedResult(short_result.status, short_result.items,
                                        short_result.extended, published));
}

TEST_CASE("Flash title media borrows disjoint rows and the exact public overlap",
          "[kernel][native_media_owner][title_mode2][memory]") {
  Memory memory;
  REQUIRE(memory.Initialize());
  constexpr uint32_t body = 0x90010000;
  constexpr uint32_t rows = 0x90014000;
  constexpr uint32_t overlap_tail = 0x90019000;
  constexpr uint32_t overlap_page = overlap_tail - 0x1000;
  constexpr uint32_t overlap_bytes = sizeof(XAM_OVERLAPPED);
  constexpr uint32_t rw = kMemoryProtectRead | kMemoryProtectWrite;
  constexpr uint32_t commit = kMemoryAllocationReserve | kMemoryAllocationCommit;
  auto* heap = memory.LookupHeap(body);
  REQUIRE(heap->AllocFixed(body, 0x2000, 0x1000, commit, rw));
  REQUIRE(heap->AllocFixed(rows, 0x2000, 0x1000, commit, rw));
  REQUIRE(heap->AllocFixed(overlap_page, 0x2000, 0x1000, commit, rw));
  REQUIRE(heap->Protect(overlap_tail, 0x1000, kMemoryProtectNoAccess));

  const auto read = NativeMediaQueryForMessage(kNativeMediaQueryRead);
  REQUIRE(read);
  const std::array<uint32_t, 6> header{
      kNativeMediaApp, read->family->read, read->family->close, 0, 5, 0x20000001};
  using Access = xe::kernel::test::NativeMediaDirectTestAccess;
  const auto borrow = [&](uint32_t destination, uint32_t size, uint32_t public_overlap) {
    const std::array<uint32_t, 6> args{0x68, 0, destination, size, 0, public_overlap};
    const auto request = NativeMediaTitleReadRequest::FromCountedBody(
        *read->family, body, header,
        TitleMediaFactoryArguments(*read->family, 0, 5), args);
    REQUIRE(request);
    return Access::BorrowTitleRead(memory, *request);
  };

  const uint32_t overlap = overlap_tail - overlap_bytes;
  CHECK_FALSE(borrow(rows, 0x1004, overlap + 4));
  CHECK_FALSE(borrow(body + 0x18, 0x100, overlap));
  CHECK_FALSE(borrow(rows, 0x100, body + 0x18));
  CHECK_FALSE(borrow(rows, 0x100, rows + 0x20));
  REQUIRE(heap->Protect(rows + 0x1000, 0x1000, kMemoryProtectNoAccess));
  CHECK_FALSE(borrow(rows, 0x1004, overlap));
  REQUIRE(heap->Protect(rows + 0x1000, 0x1000, rw));

  auto lease = borrow(rows, 0x1004, overlap);
  REQUIRE(lease);
  CHECK(lease->current());
  CHECK_FALSE(heap->Protect(rows + 0x1000, 0x1000, kMemoryProtectNoAccess));
  CHECK_FALSE(heap->Protect(overlap_page, 0x1000, kMemoryProtectNoAccess));
  lease.reset();
  CHECK(heap->Protect(rows + 0x1000, 0x1000, kMemoryProtectNoAccess));
  CHECK(heap->Protect(overlap_page, 0x1000, kMemoryProtectNoAccess));
  REQUIRE(heap->Release(overlap_page));
  REQUIRE(heap->Release(rows));
  REQUIRE(heap->Release(body));
}

TEST_CASE("Native query init borrows the full nested descriptor across pages",
          "[kernel][native_media_owner][query_init][memory]") {
  Memory memory;
  REQUIRE(memory.Initialize());
  constexpr uint32_t request=0x90010000, source=0x90014000, tail=source+0x1000;
  constexpr uint32_t descriptor=tail-kNativeMediaSourceBytes;
  constexpr uint32_t rw=kMemoryProtectRead|kMemoryProtectWrite;
  auto* heap=memory.LookupHeap(request);
  REQUIRE(heap->AllocFixed(request,0x1000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,rw));
  REQUIRE(heap->AllocFixed(source,0x2000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,rw));
  REQUIRE(heap->Protect(tail,0x1000,kMemoryProtectNoAccess));

  using Access=xe::kernel::test::NativeMediaDirectTestAccess;
  auto words=std::array<uint32_t,8>{};
  words[1]=descriptor;
  for(const auto message:{kNativeMediaQueryInit,kNativeMediaPictureQueryInit}) {
    const auto binding=NativeMediaQueryForMessage(message);
    REQUIRE(binding);
    // The short family ends at the exact guest page boundary. Probing an
    // eighth DWORD here would read an unrelated, unavailable page.
    const auto input=std::span(words).first(binding->input_words());
    const auto payload=request+0x1000-input.size_bytes();
    auto primary=Access::BorrowQueryInit(memory,message,uint32_t(payload),input);
    REQUIRE(primary);
    primary.reset();

    words[1]=0;
    words[2]=descriptor;
    CHECK_FALSE(Access::BorrowQueryInit(memory,message,uint32_t(payload),input));
    REQUIRE(heap->Protect(tail,0x1000,rw));
    auto nested=Access::BorrowQueryInit(memory,message,uint32_t(payload),input);
    REQUIRE(nested);
    CHECK_FALSE(heap->Protect(tail,0x1000,kMemoryProtectNoAccess));
    nested.reset();
    REQUIRE(heap->Protect(tail,0x1000,kMemoryProtectNoAccess));
    words[1]=descriptor;
    words[2]=0;
  }
  REQUIRE(heap->Release(source));
  REQUIRE(heap->Release(request));
}

TEST_CASE("Direct media backing protects the actual nested outputs and cannot substitute aliases",
          "[kernel][native_media_owner][direct][memory]") {
  Memory memory;REQUIRE(memory.Initialize());
  constexpr uint32_t payload=0x90010000,count=0x90012000,identity=0x90014000,array=0x90016FF0;
  constexpr uint32_t rw=kMemoryProtectRead|kMemoryProtectWrite;
  auto* heap=memory.LookupHeap(payload);
  for(uint32_t page:{payload,count,identity})REQUIRE(heap->AllocFixed(page,0x1000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,rw));
  REQUIRE(heap->AllocFixed(0x90016000,0x2000,0x1000,
      kMemoryAllocationReserve|kMemoryAllocationCommit,rw));
  using Access=xe::kernel::test::NativeMediaDirectTestAccess;
  std::array<uint32_t,5> words{0,0xFFFF1234,array,10,count};
  auto borrowed=Access::Borrow(memory,kNativeMediaSourceMetadata,payload,words);
  REQUIRE(borrowed);REQUIRE(borrowed->current());
  CHECK_FALSE(heap->Decommit(payload,0x1000));
  CHECK_FALSE(heap->Decommit(count,0x1000));
  CHECK_FALSE(heap->Decommit(0x90017000,0x1000)); // B output actually crosses it.
  CHECK_FALSE(heap->Release(0x90016000));
  borrowed.reset();
  REQUIRE(heap->Protect(identity,0x1000,kMemoryProtectRead));
  words={0,identity,0x40,0,count};
  borrowed=Access::Borrow(memory,kNativeMediaSourceStream,payload,words);
  REQUIRE(borrowed);CHECK_FALSE(heap->Release(identity));
  CHECK_FALSE(heap->Protect(count,0x1000,kMemoryProtectNoAccess));
  words[4]=payload+4; // Writable input/output alias still cannot qualify.
  CHECK_FALSE(Access::Borrow(memory,kNativeMediaSourceStream,payload,words));
  borrowed.reset();
  REQUIRE(heap->Protect(count,0x1000,kMemoryProtectRead));
  words[4]=count;CHECK_FALSE(Access::Borrow(memory,kNativeMediaSourceStream,payload,words));
  REQUIRE(heap->Protect(count,0x1000,rw));
  words={0,1,array,9,count};
  borrowed=Access::Borrow(memory,kNativeMediaSourceMetadata,payload,words);
  REQUIRE(borrowed); // Native capacity failure needs no array access/borrow.
  CHECK(heap->Decommit(0x90017000,0x1000));
  borrowed.reset();
  // The range lease preserves pages, not custom-heap allocation ownership.
  for(uint32_t page:{payload,count,identity,0x90016000u})REQUIRE(heap->Release(page));
}
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
TEST_CASE("Direct media source use transfers into a real XFile through final close and saved removal",
          "[kernel][native_media_owner][direct][selected_media][lifetime]") {
  const bool folder=GENERATE(false,true);
  xe::kernel::test::IsolatedKernelRuntimeSettings settings;MediaScratch runtime,input;
  REQUIRE(std::filesystem::create_directory(runtime.path/"content"));
  REQUIRE(std::filesystem::create_directory(runtime.path/"cache"));
  std::ofstream(input.path/"song")<<"original";
  const auto setup=[&] {
    auto result=std::make_unique<Emulator>("",runtime.path,runtime.path/"content",runtime.path/"cache");
    REQUIRE(result->Setup(nullptr,nullptr,false,{},{},{})==X_STATUS_SUCCESS);return result;
  };
  auto emulator=setup();auto* kernel=emulator->kernel_state();
  auto* content=kernel->content_manager();auto* fs=emulator->file_system();auto* table=kernel->object_table();
  const auto added=content->AddMediaReference({folder?input.path:input.path/"song"},folder,*fs);
  REQUIRE_FALSE(added.error);REQUIRE(added.persisted);REQUIRE(added.durable);REQUIRE(added.active);
  auto source=content->sources().Source(added.id);REQUIRE(source);
  const auto mount=source->source.guest_volume_root;
  std::error_code error;
  vfs::FileOpenContext open_context;
  auto direct_use=SelectedMediaNativeAdmissionAccess::Capture(content->sources(),
      Proof(content->sources(), added.id), error, &open_context);
  REQUIRE(direct_use);REQUIRE_FALSE(error);
  auto device=fs->AcquireDevice(mount);REQUIRE(device);
  REQUIRE(open_context.expected_device == device);
  vfs::File* raw=nullptr;vfs::FileAction action{};
  const auto guest_path=mount+(folder?R"(\song)":R"(\0\song)");
  REQUIRE(fs->OpenFile(nullptr,guest_path,vfs::FileDisposition::kOpen,
      vfs::FileAccess::kGenericWrite,false,true,&raw,&action,open_context)==X_STATUS_ACCESS_DENIED);
  REQUIRE_FALSE(raw);
  // Stock XMF uses absolute guest path, read/SYNCHRONIZE and disposition OPEN.
  REQUIRE(fs->OpenFile(nullptr,guest_path,vfs::FileDisposition::kOpen,
      0x80100000u,false,true,&raw,&action,open_context)==X_STATUS_SUCCESS);
  REQUIRE(raw);REQUIRE(raw->retained_device()==device);
  auto file=object_ref<XFile>(new XFile(kernel,raw,true,false,true));
  open_context.expected_device.reset();
  std::array<uint8_t,5> bytes_read{};
  size_t transferred = 0;
  REQUIRE(raw->ReadSync(bytes_read, 4, &transferred)==X_STATUS_SUCCESS);
  CHECK(transferred == 4);
  CHECK(std::string_view(reinterpret_cast<const char*>(bytes_read.data()),transferred)=="inal");
  REQUIRE(raw->ReadSync(bytes_read, 1, &transferred)==X_STATUS_SUCCESS);
  CHECK(transferred == 5);
  CHECK(std::string_view(reinterpret_cast<const char*>(bytes_read.data()),transferred)=="rigin");
  const uint32_t primary=file->handle();uint32_t alias=0;
  REQUIRE(table->DuplicateHandle(primary,&alias)==X_STATUS_SUCCESS);
  auto in_flight=table->LookupObject<XFile>(primary);REQUIRE(in_flight.get()==file.get());
  // This is the actual common File authority after direct-call handoff, with
  // a real I/O-style object_ref. No native stream/Task/readiness is fabricated.
  direct_use.reset();file.reset();
  const auto removed=content->RemoveMediaReference(added.id,*fs);
  REQUIRE(removed.removed);REQUIRE(removed.persisted);REQUIRE(removed.durable);
  REQUIRE(removed.error==std::errc::device_or_resource_busy);
  REQUIRE(fs->AcquireDevice(mount)==device);REQUIRE(device->has_open_files());
  auto* close=emulator->export_resolver()->GetExportByOrdinal("xboxkrnl.exe",0xCF);
  REQUIRE(close);REQUIRE(close->function_data.trampoline);
  const auto actual_close=[&](uint32_t handle) {
    PPCContext context{};context.virtual_membase=emulator->memory()->virtual_membase();
    context.kernel_state=kernel;context.processor=emulator->processor();context.r[3]=handle;
    close->function_data.trampoline(&context);return uint32_t(context.r[3]);
  };
  REQUIRE(actual_close(primary)==X_STATUS_SUCCESS);
  REQUIRE(table->LookupObject<XFile>(alias).get()==in_flight.get());
  REQUIRE(actual_close(alias)==X_STATUS_SUCCESS);REQUIRE(in_flight->handles().empty());
  REQUIRE(content->RestoreMediaReferences(*fs,error).empty());REQUIRE_FALSE(error);
  REQUIRE(fs->AcquireDevice(mount)==device);REQUIRE(device->has_open_files());
  in_flight.reset();REQUIRE_FALSE(device->has_open_files());
  REQUIRE(content->RestoreMediaReferences(*fs,error).empty());REQUIRE_FALSE(error);
  REQUIRE_FALSE(fs->AcquireDevice(mount));REQUIRE_FALSE(content->sources().Source(added.id));
  source.reset();device.reset();emulator.reset();
  // The real durable removal cannot resurrect the source after a fresh Kernel.
  emulator=setup();content=emulator->kernel_state()->content_manager();fs=emulator->file_system();
  REQUIRE(content->RestoreMediaReferences(*fs,error).empty());REQUIRE_FALSE(error);
  REQUIRE_FALSE(content->sources().Source(added.id));REQUIRE_FALSE(fs->AcquireDevice(mount));
  std::ifstream original(input.path/"song");std::string bytes;original>>bytes;REQUIRE(bytes=="original");
}
#endif
} // namespace xe::kernel::xam::test

namespace xe::kernel::test {
// Actual private production metadata methods, not a native service fixture.
// These tests cannot publish a service/Task/source or bypass its code gates.
class NativeXmsgProvenanceTestAccess final {
 public:
  using Owner=NativeXmsgProvenance;
  using State=Owner::State;
  using Record=Owner::Capture::Record;
  using Frame=Owner::FrameFact;
  static constexpr Owner::RootFact kRoot{17,23,29};
  static std::shared_ptr<Record> Request(const std::shared_ptr<State>& state,uint64_t capture=1) {
    auto record=std::make_shared<Record>();record->owner=state;record->capture=capture;
    record->producer.root=kRoot;record->producer.app=0xFB;record->producer.message=0xB0004;
    record->producer.argument=0x90100100;record->producer.argument_bytes=4;
    record->producer.overlap=0x90101000;record->copy_entered=true;
    state->records.push_back(record);return record;
  }
  static void DistinctProducerForms() {
    auto state=std::make_shared<State>(kRoot);const auto record=Request(state);
    cpu::ppc::PPCContext context{};
    context.r[3]=0xFB;context.r[4]=0xB0004;context.r[5]=0x90100100;context.r[6]=4;context.r[7]=0x90101000;
    REQUIRE(state->PublicArguments(*record,context,false));
    CHECK_FALSE(state->PublicArguments(*record,context,true));
    std::swap(context.r[5],context.r[7]);std::swap(context.r[6],context.r[7]);
    // Genuine direct Start r5=overlap,r6=argument,r7=copy extent.
    REQUIRE(state->PublicArguments(*record,context,true));
    CHECK_FALSE(state->PublicArguments(*record,context,false));
    context.r[6]=0x1122334490100100ull;CHECK_FALSE(state->PublicArguments(*record,context,true));
    context.r[6]=0xFFFFFFFF90100100ull;REQUIRE(state->PublicArguments(*record,context,true));
    // Common provider callback arg2 is opaque and independently observed.
    Owner::DispatchFact fact;fact.original_argument_bytes=4;fact.provider_argument2=0;
    CHECK(fact.original_argument_bytes==4);CHECK(fact.provider_argument2==0);
    // This real metadata object is not an installed/authenticated native owner.
    Owner::Capture capture(record);CHECK(Owner::FactsAvailable(capture));
    CHECK_FALSE(Owner::CurrentDispatch(&context,capture));
  }
  static void JitImportWitnessRequiresEmittedReturn() {
    constexpr auto caller=Owner::kDashImportCaller, at=Owner::kDashImportInstruction,
                   word=Owner::kDashImportInstructionWord, target=Owner::kDashImportThunk;
    CHECK(Owner::IsDashImportLink(caller,at,word,target));
    CHECK_FALSE(Owner::IsDashImportLink(caller+4,at,word,target));
    CHECK_FALSE(Owner::IsDashImportLink(caller,at+4,word,target));
    CHECK_FALSE(Owner::IsDashImportLink(caller,at,word&~1u,target));
    CHECK_FALSE(Owner::IsDashImportLink(caller,at,word,target+4));
    constexpr uint64_t base=0x10ABC0000ull;
    CHECK(Owner::MatchesDashHostCallReturn(base,0x200,0x84,base+0x84));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(base,0x200,0,base));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(base,0x200,0x200,base+0x200));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(base,0x200,0x84,base+0x85));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(base+0x400,0x200,0x84,base+0x84));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(base,0x200,0x84,at+4));
    CHECK_FALSE(Owner::MatchesDashHostCallReturn(UINT64_MAX-1,0x200,0x84,0x82));
  }
  static void ImportedWrapperTransfer() {
    auto state=std::make_shared<State>(kRoot);const auto record=Request(state);
    cpu::ppc::PPCContext context{}, other_context{};
    const uint32_t thread=1, other_thread=2;
    const Frame hle{9,0x90104000,0x90103000,0x922497EC,0x922497B0};
    Frame started{hle.thread,hle.pcr,hle.sp-0xB0,0xBCBCBCBC,0x816A2F80};
    record->producer_thread=&thread;
    record->producer.form=Owner::ProducerForm::kImportedStart;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,started,&thread));
    record->imported_start=Record::ImportedStart{&context,context.thread_state,{2,3},4,hle};
    REQUIRE(state->ImportedWrapperFrame(*record,context,started,&thread));
    CHECK_FALSE(state->ImportedWrapperFrame(*record,other_context,started,&thread));
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,started,&other_thread));
    auto wrong=started;wrong.lr=hle.lr;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,wrong,&thread));
    wrong=started;wrong.sp=hle.sp;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,wrong,&thread));
    wrong=started;++wrong.pcr;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,wrong,&thread));
    wrong=started;wrong.function=0x816A2CF0;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,wrong,&thread));
    record->wrapper_entered=true;
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,started,&thread));
    State::TerminalNotices notices;
    record->wrapper_entered=false;state->Invalidate(*record, notices);
    CHECK_FALSE(state->ImportedWrapperFrame(*record,context,started,&thread));
  }
  static void CopyFreeAndReuse() {
    State::TerminalNotices notices;
    auto state=std::make_shared<State>(kRoot);const auto old=Request(state);
    const std::array<uint8_t,4> input{0x31,0,0x72,0xA4};
    Memory memory;REQUIRE(memory.Initialize());constexpr uint32_t page=0x90200000;
    REQUIRE(memory.LookupHeap(page)->AllocFixed(page,0x1000,0x1000,
        kMemoryAllocationReserve|kMemoryAllocationCommit,kMemoryProtectRead|kMemoryProtectWrite));
    std::memcpy(memory.TranslateVirtual(page+0x1C),input.data(),input.size());
    const auto owned=State::ReadCopiedPayload(memory,page+0x1C,4);REQUIRE(owned);
    REQUIRE(state->BindCopiedPayload(*old,0,true,true,page,page+0x1C,owned, notices));
    const auto old_copy=old->copy_serial;REQUIRE(old_copy);
    CHECK((old->copied_bytes && std::equal(input.begin(),input.end(),old->copied_bytes->begin())));
    std::memset(memory.TranslateVirtual(page+0x1C),0xCC,input.size());
    REQUIRE(memory.LookupHeap(page)->Release(page));
    CHECK(std::equal(input.begin(),input.end(),old->copied_bytes->begin()));
    CHECK_FALSE(State::ReadCopiedPayload(memory,page+0x1C,4));
    CHECK_FALSE(state->BindCopiedPayload(*old,old->version,true,true,0x90300000,0x9030001C,owned, notices));
    Owner::Capture retained(old);
    state->Revoke(0, notices);state->Revoke(0x99990000, notices);CHECK(state->Live(*old));
    REQUIRE(Owner::FactsAvailable(retained));
    const auto before=Owner::Observe(retained);REQUIRE(before);
    CHECK_FALSE(before->authority_revoked);CHECK_FALSE(before->kernel_stopped);
    state->Revoke(0x90200000, notices);CHECK_FALSE(state->Live(*old));CHECK(old->revoked);
    CHECK_FALSE(Owner::FactsAvailable(retained));
    const auto revoked=Owner::Observe(retained);REQUIRE(revoked);
    CHECK(revoked->authority_revoked);CHECK_FALSE(revoked->released);
    CHECK_FALSE(revoked->kernel_stopped); // Free ENTRY is no completed free/stop.
    const auto fresh=Request(state,2);
    REQUIRE(state->BindCopiedPayload(*fresh,0,true,true,0x90200000,0x9020001C,owned, notices));
    REQUIRE(fresh->copy_serial!=old_copy);CHECK(fresh->envelope==old->envelope);
    CHECK(Owner::FactsAvailable(Owner::Capture(fresh)));
    CHECK_FALSE(Owner::FactsAvailable(retained));
    const auto selected=state->Unique(notices, [](const auto& r){return r.envelope==0x90200000;});
    CHECK(selected==fresh);CHECK_FALSE(state->Live(*old));
    auto canceled=Request(state,3);Owner::Capture cancellation(canceled);Owner::Release(cancellation);
    CHECK_FALSE(state->BindCopiedPayload(*canceled,canceled->version,true,true,0x90400000,0x9040001C,owned, notices));
    auto wrong=Request(state,4);
    CHECK_FALSE(state->BindCopiedPayload(*wrong,0,true,true,0x90500000,0xDEAD0000,owned, notices));
    CHECK(wrong->unavailable);CHECK(wrong->envelope==0);CHECK(wrong->copy_serial==0);
    auto failed=Request(state,5);
    REQUIRE(state->BindCopiedPayload(*failed,0,false,true,0,0,{}, notices));
    CHECK(failed->copy_returned);CHECK(failed->envelope==0);CHECK(failed->copy_serial==0);
    auto no_entry=Request(state,6);no_entry->copy_entered=false;
    CHECK_FALSE(state->BindCopiedPayload(*no_entry,0,true,true,0x90600000,0x9060001C,owned, notices));
  }
  static void MetadataOnlyCopyIsolation() {
    State::TerminalNotices notices;
    auto state=std::make_shared<State>(kRoot);uint64_t capture=1;
    const auto metadata=[&] {
      auto record=Request(state,capture++);record->producer.app=0xFC;
      record->producer.message=0x58001;record->producer.argument_bytes=0x568;
      record->identity_service_metadata_only=true;return record;
    };
    constexpr uint32_t envelope=0x90200000,argument=envelope+0x1C;
    const auto old=metadata();
    REQUIRE(state->BindCopiedPayload(*old,0,true,true,envelope,argument,{}, notices));
    const auto old_copy=old->copy_serial;REQUIRE(old_copy);
    CHECK(old->copy_returned);CHECK(old->envelope==envelope);
    CHECK(old->copied_argument==argument);CHECK_FALSE(old->copied_bytes);
    // Copy metadata is no authenticated service origin or provider callback.
    CHECK(old->identity_service.expired());CHECK_FALSE(old->callback_entered);
    CHECK(state->providers.empty());Owner::Capture retained(old);
    REQUIRE(Owner::FactsAvailable(retained));
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,retained));
    state->Revoke(envelope, notices);CHECK_FALSE(state->Live(*old));
    CHECK_FALSE(Owner::FactsAvailable(retained));
    const auto fresh=metadata();
    REQUIRE(state->BindCopiedPayload(*fresh,0,true,true,envelope,argument,{}, notices));
    CHECK(fresh->copy_serial!=old_copy);CHECK_FALSE(fresh->copied_bytes);
    CHECK(state->Unique(notices, [&](const auto& r){return r.envelope==envelope;})==fresh);
    CHECK_FALSE(Owner::FactsAvailable(retained));
    CHECK(fresh->identity_service.expired());CHECK_FALSE(fresh->callback_entered);
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,Owner::Capture(fresh)));
    CHECK_FALSE(state->BindCopiedPayload(*fresh,fresh->version,true,true,
                                        0x90300000,0x9030001C,{}, notices));
    const auto payload=std::make_shared<const std::vector<uint8_t>>(0x568,0xA5);
    // Equal extent does not let ordinary data requests omit their owned copy.
    const auto ordinary=Request(state,capture++);ordinary->producer.argument_bytes=0x568;
    CHECK_FALSE(state->BindCopiedPayload(*ordinary,0,true,true,0x90400000,0x9040001C,{}, notices));
    CHECK(ordinary->unavailable);CHECK_FALSE(Owner::FactsAvailable(Owner::Capture(ordinary)));
    const auto data=Request(state,capture++);data->producer.argument_bytes=0x568;
    REQUIRE(state->BindCopiedPayload(*data,0,true,true,0x90400000,0x9040001C,payload, notices));
    CHECK(data->copied_bytes==payload);CHECK_FALSE(data->identity_service_metadata_only);
    const auto wrong_size=metadata();wrong_size->producer.argument_bytes=0x564;
    CHECK_FALSE(state->BindCopiedPayload(*wrong_size,0,true,true,0x90500000,0x9050001C,{}, notices));
    const auto supplied_payload=metadata();
    CHECK_FALSE(state->BindCopiedPayload(*supplied_payload,0,true,true,0x90600000,0x9060001C,payload, notices));
    const auto wrong_argument=metadata();
    CHECK_FALSE(state->BindCopiedPayload(*wrong_argument,0,true,true,0x90700000,0x90700020,{}, notices));
    for(const auto& rejected:{wrong_size,supplied_payload,wrong_argument}) {
      CHECK(rejected->unavailable);CHECK(rejected->envelope==0);
      CHECK(rejected->copy_serial==0);CHECK_FALSE(rejected->copied_bytes);
      CHECK_FALSE(Owner::FactsAvailable(Owner::Capture(rejected)));
    }
    const auto failed=metadata();
    REQUIRE(state->BindCopiedPayload(*failed,0,false,true,0,0,{}, notices));
    CHECK(failed->copy_returned);CHECK(failed->envelope==0);
    CHECK(failed->copy_serial==0);CHECK_FALSE(failed->copied_bytes);
    CHECK(failed->identity_service.expired());CHECK(state->providers.empty());
  }
  // Production metadata ownership transitions only. The real runtime adapter
  // must additionally prove its current provider/Task and NativeProfileOwner
  // CD588 acceptance/pending pair; these fixtures execute no PPC or Kernel.
  struct AcceptedEnvelopeFixture {
    std::shared_ptr<State> state;
    std::shared_ptr<Record> record;
    Frame acceptance{6,0x90004000,0x70818000,0x818CDD2C,0x818CD588};
    explicit AcceptedEnvelopeFixture(std::shared_ptr<State> existing={},uint64_t capture=1)
        :state(existing?std::move(existing):std::make_shared<State>(kRoot)),record(Request(state,capture)){
      State::TerminalNotices notices;
      record->producer.app=0xFC;record->producer.message=0x58001;record->producer.overlap=0;
      record->producer.argument_bytes=0x568;record->identity_service_metadata_only=true;
      record->start={3,0x90001000,0x708AFA00,0x818309A0,0x816A2CF0};record->start_entered=true;
      REQUIRE(state->BindCopiedPayload(*record,record->version,true,true,0x90200000,0x9020001C,{}, notices));
      record->callback={acceptance.thread,acceptance.pcr,0x70820000,0x816B8B64,0x816A2C80};record->callback_entered=true;
      record->task=0x90400000;record->birth_generation=1000+capture;record->birth_origin=1;
      record->native_overlap=record->start.sp-0x70;
    }
    Owner::IdentityServiceEnvelope Expected() const {
      return {kRoot,record->capture,record->copy_serial,record->envelope,record->copied_argument,
          record->native_overlap,record->task,record->birth_generation,record->birth_origin};
    }
    bool Transfer(){const auto expected=Expected();
      return state->TransferIdentityServiceEnvelope(*record,expected,acceptance,expected.argument,expected.overlap);
    }
  };
  static void AcceptedEnvelopeOutlivesDispatchTask(){
    State::TerminalNotices notices;
    AcceptedEnvelopeFixture f;CHECK(f.record->identity_envelope_available.load());
    CHECK_FALSE(Owner::SubscribeToTerminal(Owner::Capture(f.record), [] {}));
    CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));
    REQUIRE(f.Transfer());const auto expected=f.Expected();
    f.record->callback_returned=true;f.state->Revoke(f.record->task, notices);
    CHECK(f.record->revoked);CHECK_FALSE(f.state->Live(*f.record));CHECK_FALSE(Owner::FactsAvailable(Owner::Capture(f.record)));
    CHECK_FALSE(f.state->Unique(notices, [&](const auto& r){return r.capture==expected.capture;}));
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,Owner::Capture(f.record)));
    const auto retained=f.state->AcceptedIdentityServiceEnvelope(*f.record);REQUIRE(retained);
    CHECK(retained->capture==expected.capture);CHECK(retained->copy==expected.copy);
    CHECK(retained->envelope==expected.envelope);CHECK(retained->task==expected.task); // Historical correlation only.
    CHECK_FALSE(f.Transfer()); // A freed Task never reissues this handoff.
    auto owner=std::shared_ptr<Owner>(new Owner(f.state));owner->BeginStop();
    CHECK(f.state->AcceptedIdentityServiceEnvelope(*f.record));CHECK_FALSE(owner->Drained());
    f.state->Revoke(f.record->envelope, notices);CHECK_FALSE(f.record->identity_envelope_available.load());
    CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));CHECK_FALSE(f.Transfer());
    CHECK(f.record->accepted_identity_service); // Closing admission never fabricates completion or erases history.
  }
  static void AcceptedEnvelopeRequiresExactPositiveHandoff(){
    State::TerminalNotices notices;
    for(unsigned fault=0;fault<16;++fault){AcceptedEnvelopeFixture f;
      auto expected=f.Expected();auto acceptance=f.acceptance;uint32_t request=expected.argument,overlap=expected.overlap;
      switch(fault){
        case 0:++expected.root.generation;break;case 1:++expected.capture;break;case 2:++expected.copy;break;
        case 3:expected.envelope+=4;break;case 4:expected.argument+=4;break;case 5:expected.overlap+=4;break;
        case 6:expected.task+=4;break;case 7:++expected.birth;break;case 8:++expected.origin;break;
        case 9:acceptance.function=0x818CEE08;break;case 10:acceptance.lr+=4;break;
        case 11:++acceptance.thread;break;case 12:acceptance.pcr+=0x1000;break;
        case 13:acceptance.sp=f.record->callback.sp;break;case 14:request+=4;break;default:overlap+=4;break;
      }
      CHECK_FALSE(f.state->TransferIdentityServiceEnvelope(*f.record,expected,acceptance,request,overlap));
      CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));REQUIRE(f.Transfer());
    }
    {AcceptedEnvelopeFixture f;f.state->Revoke(f.record->task, notices);
      CHECK_FALSE(f.Transfer());CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));
    }
    {AcceptedEnvelopeFixture f;f.record->callback_returned=true;
      CHECK_FALSE(f.Transfer());CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));
    }
    {AcceptedEnvelopeFixture f;f.record->identity_service_metadata_only=false;CHECK_FALSE(f.Transfer());}
    {AcceptedEnvelopeFixture f;f.record->identity_envelope_available.store(false);
      CHECK_FALSE(f.Transfer());CHECK_FALSE(f.record->identity_envelope_available.load());
    }
  }
  static void AcceptedEnvelopeClosureAndReuse(){
    State::TerminalNotices notices;
    for(unsigned loss=0;loss<3;++loss){AcceptedEnvelopeFixture f;REQUIRE(f.Transfer());
      if(loss==0)f.state->Invalidate(*f.record, notices);
      if(loss==1)Owner::Release(Owner::Capture(f.record));
      if(loss==2){f.state->retired=true;f.state->CloseAvailability(*f.record, notices);} // Actual-stop metadata withdrawal, no native result.
      CHECK_FALSE(f.record->identity_envelope_available.load());CHECK_FALSE(Owner::FactsAvailable(Owner::Capture(f.record)));
      CHECK_FALSE(f.state->AcceptedIdentityServiceEnvelope(*f.record));CHECK_FALSE(f.Transfer());
    }
    {std::shared_ptr<Record> escaped;
      {AcceptedEnvelopeFixture f;REQUIRE(f.Transfer());escaped=f.record;}
      CHECK(escaped->owner.expired());CHECK_FALSE(escaped->facts_available.load());CHECK_FALSE(escaped->identity_envelope_available.load());
    }
    AcceptedEnvelopeFixture old;REQUIRE(old.Transfer());const auto previous=old.Expected();
    old.state->Revoke(old.record->task, notices);old.state->Revoke(old.record->envelope, notices);
    AcceptedEnvelopeFixture fresh(old.state,2);const auto current=fresh.Expected();
    REQUIRE(current.copy!=previous.copy);REQUIRE(current.capture!=previous.capture);
    CHECK(current.envelope==previous.envelope);CHECK(current.task==previous.task);
    CHECK_FALSE(fresh.state->TransferIdentityServiceEnvelope(*fresh.record,previous,fresh.acceptance,previous.argument,previous.overlap));
    REQUIRE(fresh.Transfer());CHECK(fresh.state->AcceptedIdentityServiceEnvelope(*fresh.record));
    CHECK_FALSE(old.state->AcceptedIdentityServiceEnvelope(*old.record));CHECK_FALSE(old.state->Live(*old.record));
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,Owner::Capture(old.record)));
  }
  static void ProviderShadowsAndHistoricalCapture() {
    auto state=std::make_shared<State>(kRoot);const auto record=Request(state);
    int actual_thread=0,other_thread=0;
    const Frame outer{3,0x80004000,0x70810000,0x816A2BE8,0x816A29C0};
    auto body=outer;body.sp-=0x80;body.lr=0x816A2A24;
    State::Provider provider;provider.frame=outer;provider.actual_thread=&actual_thread;
    provider.record=record;provider.serial=1;provider.fact=std::make_shared<Owner::DispatchFact>();
    state->providers.push_back(provider);
    REQUIRE(state->CurrentProvider(*record,body,&actual_thread));
    CHECK_FALSE(state->CurrentProvider(*record,outer,&actual_thread));
    CHECK_FALSE(state->CurrentProvider(*record,body,&other_thread));
    State::Provider unadmitted;unadmitted.frame=outer;unadmitted.frame.sp-=0x180;
    unadmitted.actual_thread=&actual_thread;unadmitted.serial=2;
    state->providers.push_back(unadmitted);auto nested=body;nested.sp-=0x180;
    CHECK_FALSE(state->CurrentProvider(*record,nested,&actual_thread)); // never search older matching app
    state->providers.back().returned=true;state->Prune();
    REQUIRE(state->CurrentProvider(*record,body,&actual_thread));
    state->provider_overflow=true;CHECK_FALSE(state->CurrentProvider(*record,body,&actual_thread));
    state->provider_overflow=false;Owner::Capture historical(record);Owner::Release(historical);
    CHECK(historical);CHECK_FALSE(state->Live(*record));CHECK_FALSE(Owner::FactsAvailable(historical));
    CHECK_FALSE(state->CurrentProvider(*record,body,&actual_thread));
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,historical));
  }
  static void DashPrivateRequestLifetime() {
    {
      CHECK_FALSE(Owner::HasActiveDashImport());
      auto ordinary=std::make_shared<Record>();
      ordinary->CountDashLifetime();
      CHECK_FALSE(Owner::HasActiveDashImport());
      auto title=std::make_shared<Record>();
      title->imported_start=Record::ImportedStart{nullptr,nullptr,{},0,{}};
      title->CountDashLifetime();
      title->CountDashLifetime(); // repeated publication cannot issue another count
      auto second=std::make_shared<Record>();
      second->imported_start=Record::ImportedStart{nullptr,nullptr,{},0,{}};
      second->CountDashLifetime();
      CHECK(Owner::HasActiveDashImport());
      auto callback=title;
      title.reset();
      second.reset();
      CHECK(Owner::HasActiveDashImport());
      callback.reset();
      CHECK_FALSE(Owner::HasActiveDashImport());
    }
    Record::DashTerminal normal;
    normal.event=0x200;
    normal.create_seen=normal.event_result_known=true;
    normal.start_restore=normal.hle_returned=normal.schedule_returned=true;
    normal.wait_returned=normal.handle_closed=normal.published=normal.signalled=true;
    CHECK_FALSE(normal.Joined(true,true,true,true));
    normal.event_ref_released=normal.task_ref_closed=normal.packet_freed=true;
    CHECK_FALSE(normal.Joined(true,true,true,true)); // event and actual free precede C80 return
    normal.callback_returned=true;
    CHECK(normal.Joined(true,true,true,true));
    normal.hle_returned=false;
    CHECK_FALSE(normal.Joined(true,true,true,true)); // C80 may finish before caller wakes
    normal.hle_returned=true;
    normal.handle_closed=false;
    CHECK_FALSE(normal.Joined(true,true,true,true));
    normal.handle_closed=true;
    CHECK_FALSE(normal.Joined(true,true,true,false)); // pointer equality is not a birth

    Record::DashTerminal refused;
    refused.return_status=0x8007000E;
    refused.start_restore=refused.hle_returned=true;
    CHECK_FALSE(refused.Joined(false,false,false,false));
    refused.no_packet=true;
    CHECK(refused.Joined(false,false,false,false)); // actual pre-copy / copy failure cut
    refused.no_packet=false;
    refused.event=0x200;
    refused.event_ref=0x90001234;
    refused.create_seen=refused.event_result_known=true;
    refused.handle_closed=refused.failure_refs_released=refused.packet_freed=true;
    CHECK(refused.Joined(false,true,false,false)); // copied, no Task transfer
    refused.schedule_returned=refused.schedule_failed=true;
    CHECK_FALSE(refused.Joined(true,true,false,false)); // Missing birth cannot prove allocation refusal.
    refused.schedule_refused_before_birth=true;
    CHECK(refused.Joined(true,true,false,false)); // Exact original pre-birth allocation failure.
    CHECK_FALSE(refused.Joined(true,true,false,true)); // Allocated then negatively queued.
    refused.schedule_refused_before_birth=false;
    CHECK_FALSE(refused.Joined(true,true,false,true));
    refused.schedule_refused_before_birth=true;
    refused.failure_refs_released=false;
    CHECK_FALSE(refused.Joined(true,true,false,false));
  }

  static void PublicMediaRetirement() {
    State::TerminalNotices notices;
    using Media = Record::MediaTerminal;
    using Exchange = Media::TaskExchange;
    const auto state = std::make_shared<State>(kRoot);
    const auto record = Request(state);
    record->producer.app = kNativeMediaApp;
    record->producer.message = kNativeMediaQueryRead;
    record->producer.argument_bytes = 0x20;
    record->media_terminal = std::make_unique<Media>();
    auto& media = *record->media_terminal;
    const Owner::Capture original(record);
    const auto overlap = record->producer.overlap;

    // A pre-copy refusal must be from the authenticated public caller.
    media.submission = Media::Submission::kRefusedWithoutEnvelope;
    media.start_returned = true;
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap));
    media.original_return = X_ERROR_NOT_ENOUGH_MEMORY;
    CHECK(Owner::OriginalTitleMediaRetired(original, overlap));
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap + 0x20));

    // The later pre-birth branch owes both rollback stores and actual Free.
    media.submission = Media::Submission::kRolledBackBeforeTaskBirth;
    REQUIRE(state->BindCopiedPayload(*record, record->version, true, true,
        0x40801000, 0x4080101C, std::make_shared<const std::vector<uint8_t>>(0x20), notices));
    media.failed_context_restored = true;
    media.failed_status_published = true;
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap));
    state->Revoke(record->envelope, notices);  // Revocation is the actual free ENTRY cut.
    CHECK_FALSE(Owner::FactsAvailable(original));
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap));
    media.envelope_free_returned = true;
    CHECK(Owner::OriginalTitleMediaRetired(original, overlap));
    media.failed_status_published = false;
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap));

    // A second Capture may enter the same public address. Its terminal claims
    // never replace the first Capture's native rollback or retirement.
    media.failed_status_published = true;
    const auto next = Request(state, 2);
    next->producer.app = kNativeMediaApp;
    next->producer.message = kNativeMediaPictureQueryRead;
    next->producer.argument_bytes = 0x20;
    next->media_terminal = std::make_unique<Media>();
    const Owner::Capture successor(next);
    CHECK(next->producer.overlap == overlap);
    CHECK(Owner::OriginalTitleMediaRetired(original, overlap));
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(successor, overlap));
    Owner::Release(original);
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(original, overlap));
    CHECK(Owner::FactsAvailable(successor));

    auto& queued = *next->media_terminal;
    queued.submission = Media::Submission::kQueued;
    queued.start_returned = true;
    queued.envelope_free_returned = true;
    queued.worker_callback_returned = true;
    queued.completion = Media::Completion{true, Exchange::kOwnReference, true};
    // The media worker may have completed before the public return.
    CHECK_FALSE(queued.Joined(true, true, true));
    queued.original_return = X_ERROR_IO_PENDING;
    CHECK_FALSE(queued.Joined(true, true, false)); // Not the exact final Task close.
    CHECK(queued.Joined(true, true, true));
    CHECK_FALSE(Owner::OriginalTitleMediaRetired(successor, overlap));

    // Completion may have taken the public ref first. A concurrently entered
    // cancel still owes its own native Status wait and original return.
    auto& cancel = queued.cancellation.emplace();
    cancel.context = Media::CancelContext::kNoEnvelope;
    CHECK_FALSE(queued.Joined(true, true, true));
    cancel.original_returned = cancel.status_wait_returned = true;
    CHECK(queued.Joined(true, true, true));

    // If Cancel took the reference, it restores Context before its real
    // cancel/Wait/Close chain. Completion must have observed an empty exchange.
    cancel.context = Media::CancelContext::kClaimedEnvelope;
    cancel.context_restored = true;
    cancel.exchange = Exchange::kOwnReference;
    cancel.cancel_returned = cancel.task_wait_returned = cancel.close_returned = true;
    CHECK_FALSE(queued.Joined(true, true, true)); // Two claims for the same ref.
    queued.completion = Media::Completion{true, Exchange::kEmpty, false};
    CHECK(queued.Joined(true, true, true));
    cancel.task_wait_returned = false;
    CHECK_FALSE(queued.Joined(true, true, true));
    cancel.task_wait_returned = true;
    queued.worker_callback_returned = false;
    CHECK_FALSE(queued.Joined(true, true, true));
    queued.worker_callback_returned = true;
    queued.submission = Media::Submission::kFailedWithTaskBirth;
    queued.original_return = X_ERROR_NOT_ENOUGH_MEMORY;
    CHECK_FALSE(queued.Joined(true, true, true)); // Separate native failure branch.
  }

  static void TerminalDispatchNotification() {
    auto state = std::make_shared<State>(kRoot);
    auto changed = Request(state);
    const Owner::Capture selected(changed);
    int notified = 0;
    bool callback_saw_revocation = false;
    bool callback_retained_hook = false;
    REQUIRE(Owner::SubscribeToTerminal(selected, [&] {
      // Observe takes the original State mutex again. It must work inside
      // this callback and observe the already-committed native free cut.
      const auto status = Owner::Observe(selected);
      callback_saw_revocation =
          status && status->authority_revoked && !status->released;
      callback_retained_hook = state->hooks == 1;
      ++notified;
    }));
    CHECK_FALSE(Owner::SubscribeToTerminal(selected, [&] { ++notified; }));
    changed->envelope = 0x90200000;
    auto media = Request(state, 8);
    media->producer.app = kNativeMediaApp;
    const Owner::Capture media_capture(media);
    CHECK_FALSE(Owner::SubscribeToTerminal(media_capture, [] {}));
    {
      State::TerminalHookExit exit{*state, true};
      {
        std::lock_guard lock(state->mutex);
        ++state->hooks;
        state->Revoke(0x90300000, exit.notices);
        CHECK(Owner::FactsAvailable(selected));
        state->Revoke(changed->envelope, exit.notices);
        CHECK_FALSE(Owner::FactsAvailable(selected));
      }
      Owner::Release(media_capture);
      CHECK(notified == 0);  // Unrelated FA release cannot run the FB handoff.
    }
    CHECK(callback_saw_revocation);
    CHECK(callback_retained_hook);
    CHECK(notified == 1);
    Owner::Release(selected);
    CHECK(notified == 1);

    auto late = Request(state, 2);
    const Owner::Capture historical(late);
    Owner::Release(historical);
    REQUIRE(Owner::SubscribeToTerminal(historical, [&] { ++notified; }));
    CHECK(notified == 2);
    CHECK_FALSE(Owner::SubscribeToTerminal(historical, [&] { ++notified; }));

    auto observation_lost = Request(state, 3);
    const Owner::Capture unavailable(observation_lost);
    REQUIRE(Owner::SubscribeToTerminal(unavailable, [&] { ++notified; }));
    {
      State::TerminalHookExit exit{*state, true};
      std::lock_guard lock(state->mutex);
      ++state->hooks;
      CHECK_FALSE(state->BindCopiedPayload(*observation_lost, 0, true, false,
                                         0x90400000, 0, {}, exit.notices));
      CHECK(notified == 2);
    }
    CHECK(notified == 3);
    CHECK_FALSE(Owner::FactsAvailable(unavailable));

    auto retired = Request(state, 4);
    const Owner::Capture shutdown(retired);
    REQUIRE(Owner::SubscribeToTerminal(shutdown, [&] { ++notified; }));
    auto owner = std::shared_ptr<Owner>(new Owner(state));
    owner->BeginStop();
    CHECK(notified == 3);
    CHECK(Owner::FactsAvailable(shutdown));
    REQUIRE(owner->RetireAfterActualKernelStop());
    CHECK(notified == 4);
    CHECK_FALSE(Owner::FactsAvailable(shutdown));

    auto historical_state = std::make_shared<State>(kRoot);
    auto historical_record = Request(historical_state);
    const Owner::Capture destruction(historical_record);
    REQUIRE(Owner::SubscribeToTerminal(destruction, [&] { ++notified; }));
    historical_state.reset();
    CHECK(notified == 5);
    CHECK_FALSE(Owner::FactsAvailable(destruction));
    CHECK_FALSE(Owner::SubscribeToTerminal(destruction, [&] { ++notified; }));
  }

  static void StartCopyFailureNotification() {
    State::TerminalNotices notices;
    auto state = std::make_shared<State>(kRoot);
    auto failed = Request(state);
    failed->start_entered = true;
    const Owner::Capture refused(failed);
    int notified = 0;
    REQUIRE(Owner::SubscribeToTerminal(refused, [&] { ++notified; }));
    {
      State::TerminalHookExit exit{*state, true};
      std::lock_guard lock(state->mutex);
      ++state->hooks;
      REQUIRE(state->BindCopiedPayload(*failed, 0, false, true, 0, 0, {},
                                       exit.notices, 0x8007000Eu));
      CHECK(Owner::FactsAvailable(refused));
      state->ObserveStartReturn(*failed, 0x8007000Eu, exit.notices);
      CHECK_FALSE(Owner::FactsAvailable(refused));
      CHECK(notified == 0);
    }
    CHECK(notified == 1);

    auto other = Request(state, 2);
    other->start_entered = true;
    const Owner::Capture different(other);
    REQUIRE(Owner::SubscribeToTerminal(different, [&] { ++notified; }));
    {
      State::TerminalHookExit exit{*state, true};
      std::lock_guard lock(state->mutex);
      ++state->hooks;
      REQUIRE(state->BindCopiedPayload(*other, 0, false, true, 0, 0, {},
                                       exit.notices, 0x8007000Eu));
      state->ObserveStartReturn(*other, 0x80070057u, exit.notices);
      CHECK(Owner::FactsAvailable(different));
    }
    CHECK(notified == 1);
    Owner::Release(different);
    CHECK(notified == 2);

    auto positive = Request(state, 3);
    positive->start_entered = true;
    const Owner::Capture scheduled(positive);
    const auto bytes = std::make_shared<const std::vector<uint8_t>>(4, 0);
    REQUIRE(state->BindCopiedPayload(*positive, 0, true, true, 0x90300000,
                                    0x9030001C, bytes, notices));
    state->ObserveStartReturn(*positive, 0x8007000Eu, notices);
    CHECK(Owner::FactsAvailable(scheduled));
  }
  static void StopJoinsActiveHookStack() {
    using namespace std::chrono_literals;
    using Stop = Owner::StopDisposition;
    auto state = std::make_shared<State>(kRoot);
    const auto record = Request(state);
    Owner owner(state);
    owner.BeginStop();
    // A real hook exit keeps its borrow through delivery of terminal notices.
    auto hook = std::unique_ptr<State::TerminalHookExit>(
        new State::TerminalHookExit{*state});
    {
      std::lock_guard lock(state->mutex);
      hook->entered = true;
      ++state->hooks;
    }
    Owner::RetainedStopObservation observation;
    CHECK(owner.JoinHookStackForStop(std::chrono::steady_clock::now(),
                                     &observation) == Stop::kBusy);
    CHECK(observation.hooks == 1);
    auto waiter = std::async(std::launch::async, [&] {
      return owner.JoinHookStackForStop(
          std::chrono::steady_clock::now() + 2s, nullptr);
    });
    CHECK(waiter.wait_for(10ms) == std::future_status::timeout);
    hook.reset();
    CHECK(waiter.get() == Stop::kRetained);
    CHECK(Owner::FactsAvailable(Owner::Capture(record)));
    Owner::Release(Owner::Capture(record));
    CHECK(owner.JoinHookStackForStop(std::chrono::steady_clock::now(),
                                     nullptr) == Stop::kDrained);
  }
  static void SharedReleaseHasNoHandleWrite() {
    auto state=std::make_shared<State>(kRoot);const auto record=Request(state);Owner::Capture capture(record);
    const auto historical=record->capture;std::array<std::thread,2> workers;
    std::atomic<unsigned> terminal_notices{0};
    bool subscribed = false;
    struct Join {std::array<std::thread,2>& workers;~Join(){for(auto& worker:workers)if(worker.joinable())worker.join();}} join{workers};
    workers[0]=std::thread([&]{for(unsigned n=0;n<100;++n)Owner::Release(capture);});
    workers[1]=std::thread([&]{
      subscribed = Owner::SubscribeToTerminal(capture, [&] { ++terminal_notices; });
      for(unsigned n=0;n<100;++n){
        (void)Owner::FactsAvailable(capture);(void)Owner::Observe(capture);Owner::Release(capture);
      }
    });
    for(auto& worker:workers)worker.join();
    CHECK(subscribed);
    CHECK(terminal_notices.load() == 1);
    CHECK(capture);CHECK(record->released);CHECK(record->capture==historical);
    CHECK_FALSE(state->Live(*record));CHECK_FALSE(Owner::FactsAvailable(capture));
    const auto observed=Owner::Observe(capture);REQUIRE(observed);CHECK(observed->released);
    CHECK_FALSE(Owner::CurrentDispatch(nullptr,capture));
  }
};
TEST_CASE("Accepted native FC envelopes outlive their temporary dispatch Task", "[kernel][xmsg_provenance][identity_service][lifetime]") {
  NativeXmsgProvenanceTestAccess::AcceptedEnvelopeOutlivesDispatchTask();
}
TEST_CASE("Native FC envelope handoff requires the exact live accepted pending pair", "[kernel][xmsg_provenance][identity_service][abi][lifetime]") {
  NativeXmsgProvenanceTestAccess::AcceptedEnvelopeRequiresExactPositiveHandoff();
}
TEST_CASE("Accepted FC envelope loss release stop and reuse never revive dispatch", "[kernel][xmsg_provenance][identity_service][lifetime][race]") {
  NativeXmsgProvenanceTestAccess::AcceptedEnvelopeClosureAndReuse();
}
TEST_CASE("Original XMsg request and direct Start producer forms retain their distinct ABI", "[kernel][xmsg_provenance][abi]") {
  NativeXmsgProvenanceTestAccess::DistinctProducerForms();
}
TEST_CASE("Flash Dash import witness requires the exact emitted host call return", "[kernel][xmsg_provenance][abi]") {
  NativeXmsgProvenanceTestAccess::JitImportWitnessRequiresEmittedReturn();
}
TEST_CASE("Imported XMsg Start binds only its own pending reentry frame", "[kernel][xmsg_provenance][abi][lifetime]") {
  NativeXmsgProvenanceTestAccess::ImportedWrapperTransfer();
}
TEST_CASE("Observed native XMsg copies revoke on real free and never retarget equal address reuse", "[kernel][xmsg_provenance][copy][lifetime]") {
  NativeXmsgProvenanceTestAccess::CopyFreeAndReuse();
}
TEST_CASE("Identity service metadata copies keep lifetime and data-provider authority separate", "[kernel][xmsg_provenance][identity_service][copy][lifetime]") {
  NativeXmsgProvenanceTestAccess::MetadataOnlyCopyIsolation();
}
TEST_CASE("Unadmitted nested XMsg providers and released historical captures cannot lend older facts", "[kernel][xmsg_provenance][provider][lifetime]") {
  NativeXmsgProvenanceTestAccess::ProviderShadowsAndHistoricalCapture();
}
TEST_CASE("Native source-list rows use actual packed return indices",
          "[kernel][media][dash_xmsg_row]") {
  constexpr uint32_t array=0x90001200;
  constexpr uint32_t stride=kNativeMediaSourceMetadataBytes;
  CHECK(NativeMediaSourceListRowMatches(array,10,7,4,array+4*stride));
  CHECK(NativeMediaSourceListRowMatches(array,10,9,9,array+9*stride));
  CHECK_FALSE(NativeMediaSourceListRowMatches(array,10,7,4,array+7*stride));
  CHECK_FALSE(NativeMediaSourceListRowMatches(array,10,7,8,array+8*stride));
  CHECK_FALSE(NativeMediaSourceListRowMatches(array,10,10,9,array+9*stride));
  CHECK_FALSE(NativeMediaSourceListRowMatches(array,9,7,4,array+4*stride));
  CHECK_FALSE(NativeMediaSourceListRowMatches(0,10,0,0,0));
  CHECK_FALSE(NativeMediaSourceListRowMatches(0xFFFFFF00,10,0,0,0xFFFFFF00));
}

TEST_CASE("Dashboard private request retirement requires both real native paths",
          "[kernel][xmsg_provenance][dash_xmsg_lifetime]") {
  NativeXmsgProvenanceTestAccess::DashPrivateRequestLifetime();
}
TEST_CASE("Flash eventless media joins one public reference and native returns",
          "[kernel][xmsg_provenance][public_media_lifetime]") {
  NativeXmsgProvenanceTestAccess::PublicMediaRetirement();
}
TEST_CASE("XMsg terminal notification follows the exact one-shot dispatch withdrawal", "[kernel][xmsg_provenance][terminal][lifetime]") {
  NativeXmsgProvenanceTestAccess::TerminalDispatchNotification();
}
TEST_CASE("XMsg Start only withdraws on the original matching copy refusal", "[kernel][xmsg_provenance][terminal][abi]") {
  NativeXmsgProvenanceTestAccess::StartCopyFailureNotification();
}
TEST_CASE("XMsg stop waits for real host hooks and preserves live captures",
          "[kernel][xmsg_provenance][stop_lifecycle]") {
  NativeXmsgProvenanceTestAccess::StopJoinsActiveHookStack();
}
TEST_CASE("Shared XMsg release changes only synchronized subscription metadata", "[kernel][xmsg_provenance][concurrency]") {
  NativeXmsgProvenanceTestAccess::SharedReleaseHasNoHandleWrite();
}
TEST_CASE("Flash query initializers require their original call and provider frame",
          "[native_media_owner][title_query_init]") {
  for (const auto& site : NativeXmsgProvenance::kDashQueryInitSites) {
    REQUIRE(NativeXmsgProvenance::IsDashImportLink(site.function, site.instruction,
        site.word, NativeXmsgProvenance::kDashQueryInitThunk));
    REQUIRE_FALSE(NativeXmsgProvenance::IsDashImportLink(site.function, site.instruction,
        site.word ^ 1, NativeXmsgProvenance::kDashQueryInitThunk));
    REQUIRE_FALSE(NativeXmsgProvenance::IsDashImportLink(site.function, site.instruction,
        site.word, NativeXmsgProvenance::kDashImportThunk));
    REQUIRE(NativeMediaQueryForMessage(site.message)->operation == NativeMediaQueryOperation::kInit);
  }
  REQUIRE(NativeMediaDashInitPayloadMatches(0x1000, 0x1060));
  REQUIRE_FALSE(NativeMediaDashInitPayloadMatches(0x1000, 0x105C));
  REQUIRE_FALSE(NativeMediaDashInitPayloadMatches(0xFFFFFFB0, 0x10));
  REQUIRE(NativeMediaDashInitProviderFrameMatches(0x1000, 0xD90, 0x81706724, 0xDE4, 0xDE0));
  REQUIRE_FALSE(NativeMediaDashInitProviderFrameMatches(0x1000, 0xD90, 0x8170676C, 0xDE4, 0xDE0));
  REQUIRE_FALSE(NativeMediaDashInitProviderFrameMatches(0x1000, 0xD90, 0x81706724, 0xDE0, 0xDE4));
  REQUIRE_FALSE(NativeMediaDashInitProviderFrameMatches(0x1000, 0xDA0, 0x81706724, 0xDF4, 0xDF0));
}

}  // namespace xe::kernel::test
