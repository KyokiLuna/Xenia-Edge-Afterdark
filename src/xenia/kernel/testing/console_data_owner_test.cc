/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "third_party/catch/include/catch.hpp"
#include "xenia/base/platform.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/profile_publication_intent.h"
#include "xenia/base/mutex.h"
#include "xenia/emulator.h"
#include "xenia/kernel/console_data_owner.h"
#include "xenia/kernel/console_signing_identity.h"
#include "xenia/kernel/xam/folder_content_header.h"
#include "xenia/kernel/xam/fresh_profile_con_epoch.h"
#include "xenia/kernel/testing/fresh_profile_con_epoch_test_access.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xboxkrnl/xecrypt_rsa.h"
#include "xenia/kernel/xboxkrnl/xecrypt_sha.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_module.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_private.h"
#include "xenia/memory.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/virtual_file_system.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <string>
#include <vector>



namespace xe::kernel::test {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
namespace {
using filesystem::HostStorageRoot;
constexpr ConsoleSettingKey kRetail{3, 0xC};
struct ConsoleScratch {
  std::filesystem::path path;
  ConsoleScratch() {
    static std::atomic<uint64_t> sequence{0};
    path = std::filesystem::temp_directory_path() /
           ("xenia-console-owner-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) +
            "-" + std::to_string(sequence.fetch_add(1)));
    REQUIRE(std::filesystem::create_directory(path));
  }
  ~ConsoleScratch() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  std::filesystem::path Private() const {
    return path / ConsoleDataOwner::kDirectory;
  }
  std::shared_ptr<HostStorageRoot> Root() {
    std::error_code error;
    auto root = HostStorageRoot::Open(path, false, error, 0);
    REQUIRE(root);
    REQUIRE_FALSE(error);
    return root;
  }
};
std::vector<uint8_t> Read(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  REQUIRE(file.is_open());
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}
#if XE_PLATFORM_LINUX
void Write(const std::filesystem::path &path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary);
  REQUIRE(file.is_open());
  file.write(bytes.data(), bytes.size());
  file.close();
  REQUIRE_FALSE(file.fail());
}
#endif
} // namespace

TEST_CASE("Native console authority reopens preferences and the signing identity",
          "[console_owner][native_storage]") {
  ConsoleScratch scratch;
  auto parent = scratch.Root();
  auto owner = ConsoleDataOwner::Open(parent);
  REQUIRE_FALSE(owner->error());
  REQUIRE_FALSE(owner->signing_error());
  REQUIRE(owner->private_root());
  REQUIRE(owner->settings());
  REQUIRE(owner->signing_identity());
  const auto certificate = owner->signing_identity()->certificate();
  const auto saved = owner->settings()->WriteU32(kRetail, 0xABCDEF01);
  REQUIRE_FALSE(saved.error);
  REQUIRE(saved.durable);
  const auto settings_bytes = Read(scratch.Private() / "xconfig.bin");

  std::error_code error;
  const auto alias = scratch.path / "alternate-console-path";
  std::filesystem::create_directory_symlink(scratch.Private(), alias, error);
  REQUIRE_FALSE(error);
  auto duplicate = HostStorageRoot::Open(alias, true, error, 0);
  REQUIRE_FALSE(error);
  REQUIRE(duplicate);
  REQUIRE_FALSE(duplicate->GuestView(error));
  REQUIRE(error == std::errc::permission_denied);

  duplicate.reset();
  owner.reset();
  parent.reset();
  owner = ConsoleDataOwner::Open(scratch.Root());
  REQUIRE_FALSE(owner->error());
  REQUIRE_FALSE(owner->signing_error());
  REQUIRE(owner->settings());
  REQUIRE(owner->signing_identity());
  uint32_t flags = 0;
  REQUIRE_FALSE(owner->settings()->ReadU32(kRetail, 0, flags));
  CHECK(flags == 0xABCDEF01);
  CHECK(owner->signing_identity()->certificate() == certificate);
  CHECK((Read(scratch.Private() / "xconfig.bin") == settings_bytes));
}

#if XE_PLATFORM_MAC
TEST_CASE("Darwin console startup requires a native volume before writing the owner",
          "[console_owner][darwin][native_storage]") {
  ConsoleScratch scratch;
  std::error_code error;
  auto query_only = filesystem::HostStorageSpace::ForPath(
      scratch.path, 0, error, [](const auto&, auto&) {
        return std::filesystem::space_info{4096, 4096, 4096};
      });
  REQUIRE_FALSE(error);
  REQUIRE(query_only);
  auto root = HostStorageRoot::Open(scratch.path, false, error, 0, query_only);
  REQUIRE_FALSE(error);
  REQUIRE(root);
  const auto owner = ConsoleDataOwner::Open(root);
  CHECK(owner->error() == std::errc::operation_not_supported);
  CHECK_FALSE(owner->private_root());
  CHECK_FALSE(std::filesystem::exists(scratch.Private()));
}
#endif
#endif

#if XE_PLATFORM_LINUX
TEST_CASE("Console owner persists settings through VFS clear and reopen",
          "[console_owner][persistence]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE_FALSE(owner->error());
  REQUIRE(owner->private_root());
  REQUIRE(owner->settings());
  const auto update = owner->settings()->WriteU32(kRetail, 0x80123456);
  REQUIRE_FALSE(update.error);
  REQUIRE(update.published);
  REQUIRE(update.durable);
  const auto before = Read(scratch.Private() / "xconfig.bin");
  REQUIRE(std::filesystem::create_directory(scratch.path / "hdd"));
  vfs::VirtualFileSystem vfs;
  for (int title = 0; title < 2; ++title) {
    auto device = std::make_unique<vfs::HostPathDevice>(
        "hdd:", scratch.path / "hdd", false);
    REQUIRE(device->Initialize());
    REQUIRE(vfs.RegisterDevice(std::move(device)));
    vfs.Clear();
    uint32_t flags = 0;
    REQUIRE_FALSE(owner->settings()->ReadU32(kRetail, 0, flags));
    REQUIRE(flags == 0x80123456);
    std::error_code error;
    REQUIRE_FALSE(HostStorageRoot::AdmitGuestMount(
        std::vector<filesystem::GuestHostBacking>{{scratch.path, true}},
        error));
    REQUIRE(error == std::errc::permission_denied);
  }
  owner.reset();
  owner = ConsoleDataOwner::Open(root);
  REQUIRE_FALSE(owner->error());
  uint32_t flags = 0;
  REQUIRE_FALSE(owner->settings()->ReadU32(kRetail, 0, flags));
  REQUIRE(flags == 0x80123456);
  REQUIRE(Read(scratch.Private() / "xconfig.bin") == before);
}
TEST_CASE("Unknown or interrupted console bootstrap is preserved and rejected",
          "[console_owner][recovery]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  REQUIRE(std::filesystem::create_directory(scratch.Private()));
  SECTION("empty preexisting directory is not adopted") {}
  SECTION("foreign bytes are not replaced") {
    Write(scratch.Private() / ConsoleDataOwner::kMarker, "unknown owner");
    Write(scratch.Private() / "xconfig.bin", "preserve me");
  }
  const bool had_marker =
      std::filesystem::exists(scratch.Private() / ConsoleDataOwner::kMarker);
  const auto marker = had_marker
                          ? Read(scratch.Private() / ConsoleDataOwner::kMarker)
                          : std::vector<uint8_t>{};
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE(owner->error());
  REQUIRE_FALSE(owner->settings());
  REQUIRE_FALSE(owner->private_root());
  REQUIRE(std::filesystem::exists(scratch.Private() /
                                  ConsoleDataOwner::kMarker) == had_marker);
  if (had_marker) {
    REQUIRE(Read(scratch.Private() / ConsoleDataOwner::kMarker) == marker);
    REQUIRE((Read(scratch.Private() / "xconfig.bin") ==
             std::vector<uint8_t>{'p', 'r', 'e', 's', 'e', 'r', 'v', 'e', ' ',
                                  'm', 'e'}));
  }
  REQUIRE_FALSE(std::filesystem::exists(scratch.Private() / "xconfig.lock"));
}
TEST_CASE("Console owner rejects linked directory without altering target",
          "[console_owner][confinement]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  REQUIRE(std::filesystem::create_directory(scratch.path / "other"));
  Write(scratch.path / "other" / "keep", "host original");
  std::filesystem::create_directory_symlink(scratch.path / "other",
                                            scratch.Private());
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE(owner->error());
  REQUIRE_FALSE(owner->settings());
  REQUIRE(std::filesystem::is_symlink(scratch.Private()));
  REQUIRE(
      std::distance(std::filesystem::directory_iterator(scratch.path / "other"),
                    std::filesystem::directory_iterator()) == 1);
  REQUIRE((Read(scratch.path / "other" / "keep") ==
           std::vector<uint8_t>{'h', 'o', 's', 't', ' ', 'o', 'r', 'i', 'g',
                                'i', 'n', 'a', 'l'}));
}
TEST_CASE("Corrupt console store remains protected without empty replacement",
          "[console_owner][recovery]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  {
    auto owner = ConsoleDataOwner::Open(root);
    REQUIRE_FALSE(owner->error());
    REQUIRE_FALSE(owner->settings()->WriteU32(kRetail, 7).error);
  }
  Write(scratch.Private() / "xconfig.bin", "damaged database");
  const auto before = Read(scratch.Private() / "xconfig.bin");
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE(owner->error() == std::errc::bad_message);
  REQUIRE_FALSE(owner->settings());
  REQUIRE(owner->private_root());
  std::error_code error;
  REQUIRE_FALSE(HostStorageRoot::AdmitGuestMount(
      std::vector<filesystem::GuestHostBacking>{{scratch.path, true}}, error));
  REQUIRE(error == std::errc::permission_denied);
  REQUIRE(Read(scratch.Private() / "xconfig.bin") == before);
}
TEST_CASE("Console owner cannot follow a replaced directory generation",
          "[console_owner][lifetime]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE_FALSE(owner->error());
  REQUIRE_FALSE(owner->settings()->WriteU32(kRetail, 42).error);
  const auto bytes = Read(scratch.Private() / "xconfig.bin");
  std::filesystem::rename(scratch.Private(), scratch.path / "retained");
  REQUIRE(std::filesystem::create_directory(scratch.Private()));
  uint32_t flags = 0xDEADBEEF;
  REQUIRE(owner->settings()->ReadU32(kRetail, 0, flags));
  REQUIRE(flags == 0xDEADBEEF);
  auto next = ConsoleDataOwner::Open(root);
  REQUIRE(next->error());
  REQUIRE_FALSE(next->settings());
  REQUIRE(std::filesystem::is_empty(scratch.Private()));
  REQUIRE(Read(scratch.path / "retained" / "xconfig.bin") == bytes);
}
TEST_CASE("Console bootstrap obeys space admission and preserves parent errors",
          "[console_owner][admission]") {
  ConsoleScratch scratch;
  std::error_code error;
  auto space = filesystem::HostStorageSpace::ForPath(
      scratch.path, filesystem::kHostStorageReserve, error,
      [](const auto &, std::error_code &ec) {
        ec.clear();
        return std::filesystem::space_info{40ull << 30, 20ull << 30,
                                           20ull << 30};
      });
  REQUIRE(space);
  auto root = HostStorageRoot::Open(scratch.path, false, error,
                                    filesystem::kHostStorageReserve, space);
  REQUIRE(root);
  auto owner = ConsoleDataOwner::Open(root);
  REQUIRE(owner->error() == std::errc::no_space_on_device);
  REQUIRE_FALSE(owner->settings());
  REQUIRE_FALSE(std::filesystem::exists(scratch.Private()));
  const auto original = std::make_error_code(std::errc::read_only_file_system);
  owner = ConsoleDataOwner::Open({}, original);
  REQUIRE(owner->error() == original);
  REQUIRE_FALSE(owner->private_root());
}
TEST_CASE("Two console owners use the same durable authority",
          "[console_owner][persistence]") {
  ConsoleScratch scratch;
  auto root = scratch.Root();
  auto first = ConsoleDataOwner::Open(root);
  auto second = ConsoleDataOwner::Open(root);
  REQUIRE_FALSE(first->error());
  REQUIRE_FALSE(second->error());
  REQUIRE_FALSE(first->settings()->WriteU32(kRetail, 0xABCDEF01).error);
  uint32_t flags = 0;
  REQUIRE_FALSE(second->settings()->ReadU32(kRetail, 0, flags));
  REQUIRE(flags == 0xABCDEF01);
  const auto update = second->settings()->ModifyU32(kRetail, 0, ~0xFFu, 0x57);
  REQUIRE_FALSE(update.error);
  REQUIRE(update.durable);
  REQUIRE_FALSE(first->settings()->ReadU32(kRetail, 0, flags));
  REQUIRE(flags == 0xABCDEF57);
}
TEST_CASE("Console signing identity persists and verifies real digest signatures",
          "[console_owner][signing][persistence]") {
 ConsoleScratch scratch;auto root=scratch.Root();auto owner=ConsoleDataOwner::Open(root);
 REQUIRE_FALSE(owner->error());REQUIRE_FALSE(owner->signing_error());
 auto identity=owner->signing_identity();REQUIRE(identity);
 const auto certificate=identity->certificate();const auto id=identity->console_id();
 CHECK(std::equal(id.begin(),id.end(),certificate.begin()+2));
 std::array<uint8_t,20> hash{};hash[0]=0x83;hash[19]=0xE1;
 ConsoleSigningIdentity::Signature signature{};
 REQUIRE(identity->Sign(hash,signature));
 REQUIRE(std::equal(certificate.begin(),certificate.end(),signature.begin()));
 uint32_t difference=0xA5A5A5A5;REQUIRE(identity->Verify(hash,signature,difference));CHECK(difference==0);
 // Independently exercise the existing real public RSA verifier on the
 // certificate key and actual full byte-reversed signature output.
 std::array<uint8_t,144> public_key{};public_key[3]=16;
 std::copy_n(certificate.begin()+0x24,4,public_key.begin()+4);
 std::copy_n(certificate.begin()+0x28,128,public_key.begin()+16);
 CHECK(XeCryptVerifyRsaSha1Pkcs1(public_key,hash,std::span(signature).subspan(0x1A8)));
 auto tampered=signature;tampered.back()^=1;
 CHECK_FALSE(identity->Verify(hash,tampered,difference));
 auto wrong_hash=hash;wrong_hash[3]^=1;
 CHECK_FALSE(identity->Verify(wrong_hash,signature,difference));
 tampered=signature;tampered[0x12]^=1;difference=0;
 CHECK_FALSE(identity->Verify(hash,tampered,difference));CHECK(difference!=0);
 const auto before=Read(scratch.Private()/ConsoleSigningIdentity::kIdentityFile);
 const auto formatted=identity->console_id_text();
 uint64_t decimal=0;for(size_t i=0;i<11;++i){REQUIRE(formatted[i]>='0');REQUIRE(formatted[i]<='9');decimal=decimal*10+formatted[i]-'0';}
 uint64_t raw=0;for(auto byte:id)raw=raw*256+byte;
 CHECK(decimal==raw>>4);CHECK(formatted[11]==uint8_t("0123456789abcdef"[raw&15]));
 identity.reset();owner.reset();owner=ConsoleDataOwner::Open(root);
 REQUIRE_FALSE(owner->signing_error());REQUIRE(owner->signing_identity());
 CHECK(owner->signing_identity()->certificate()==certificate);
 CHECK(owner->signing_identity()->Verify(hash,signature,difference));
 // Boolean comparison prevents Catch from dumping any private key on failure.
 CHECK(bool(Read(scratch.Private()/ConsoleSigningIdentity::kIdentityFile)==before));
 auto second=ConsoleDataOwner::Open(root);REQUIRE_FALSE(second->signing_error());
 REQUIRE(second->signing_identity());CHECK(second->signing_identity()->certificate()==certificate);
 REQUIRE(second->signing_identity()->Sign(hash,tampered));
 CHECK(owner->signing_identity()->Verify(hash,tampered,difference));
 ConsoleScratch foreign;auto foreign_owner=ConsoleDataOwner::Open(foreign.Root());
 REQUIRE_FALSE(foreign_owner->signing_error());REQUIRE(foreign_owner->signing_identity());
 CHECK_FALSE(foreign_owner->signing_identity()->Verify(hash,signature,difference));CHECK(difference!=0);
 // Retained CON readers need only the already-issued public certificate.
 // A signature's own certificate must never become its trust anchor.
 uint32_t public_difference=0x12345678;
 CHECK(XeCryptVerifyConsoleSignature(certificate,hash,signature,public_difference));
 CHECK(public_difference==0);
 auto bad_signature=signature;bad_signature.back()^=1;
 CHECK_FALSE(XeCryptVerifyConsoleSignature(certificate,hash,bad_signature,public_difference));
 CHECK_FALSE(XeCryptVerifyConsoleSignature(certificate,wrong_hash,signature,public_difference));
 CHECK_FALSE(XeCryptVerifyConsoleSignature(foreign_owner->signing_identity()->certificate(),
                                         hash,signature,public_difference));
 CHECK(public_difference!=0);
 auto bad_certificate=signature;bad_certificate[0x28]^=1;
 CHECK_FALSE(XeCryptVerifyConsoleSignature(certificate,hash,bad_certificate,public_difference));
 CHECK(public_difference!=0);
 std::error_code error;CHECK_FALSE(HostStorageRoot::AdmitGuestMount(
     std::vector<filesystem::GuestHostBacking>{{scratch.Private(),true}},error));
 CHECK(error==std::errc::permission_denied);
}
TEST_CASE("Console signing bootstrap resumes exact stages and preserves damaged state",
          "[console_owner][signing][recovery]") {
 ConsoleScratch scratch;auto root=scratch.Root();auto owner=ConsoleDataOwner::Open(root);
 REQUIRE_FALSE(owner->signing_error());REQUIRE(owner->signing_identity());
 const auto certificate=owner->signing_identity()->certificate();
 auto protected_root=owner->private_root();REQUIRE(protected_root);owner.reset();
 const auto write_stage=[&](std::span<const uint8_t> bytes){
  const auto written=protected_root->WriteNewFile("console-signing.stage.v1",bytes,true);
  REQUIRE_FALSE(written.error);REQUIRE(written.bytes==bytes.size());
  REQUIRE_FALSE(protected_root->FlushDirectory());
 };
 const auto write_partial_stage=[&](std::string_view text){
  write_stage({reinterpret_cast<const uint8_t*>(text.data()),text.size()});
 };
 const auto target=scratch.Private()/ConsoleSigningIdentity::kIdentityFile;
 const auto stage=scratch.Private()/"console-signing.stage.v1";
 SECTION("fully written prepublication stage resumes the same identity"){
  std::filesystem::rename(target,stage);const auto staged=Read(stage);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE_FALSE(owner->signing_error());REQUIRE(owner->signing_identity());
  CHECK(owner->signing_identity()->certificate()==certificate);
  CHECK_FALSE(std::filesystem::exists(stage));CHECK(bool(Read(target)==staged));
 }
 SECTION("identical complete stage may remain beside authoritative canonical"){
  const auto canonical=Read(target);
  write_stage(canonical);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE_FALSE(owner->signing_error());REQUIRE(owner->signing_identity());
  CHECK(owner->signing_identity()->certificate()==certificate);
  CHECK(bool(Read(target)==canonical));CHECK(bool(Read(stage)==canonical));
 }
 SECTION("partial stage beside valid canonical is refused and both preserved"){
  const auto canonical=Read(target);write_partial_stage("incomplete conflicting stage");const auto partial=Read(stage);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE(owner->signing_error());CHECK_FALSE(owner->signing_identity());
  CHECK(bool(Read(target)==canonical));CHECK(bool(Read(stage)==partial));
 }
 SECTION("different valid stage beside canonical is refused and neither identity changes"){
  ConsoleScratch other;auto foreign=ConsoleDataOwner::Open(other.Root());REQUIRE_FALSE(foreign->signing_error());
  const auto different=Read(other.Private()/ConsoleSigningIdentity::kIdentityFile);const auto canonical=Read(target);
  write_stage(different);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE(owner->signing_error());CHECK_FALSE(owner->signing_identity());
  CHECK(bool(Read(target)==canonical));CHECK(bool(Read(stage)==different));
 }
 SECTION("corrupt canonical is not replaced by a new key"){
  Write(target,"partial original signing state");const auto damaged=Read(target);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE(owner->signing_error());CHECK_FALSE(owner->signing_identity());
  REQUIRE(owner->settings());CHECK(bool(Read(target)==damaged));
  CHECK_FALSE(std::filesystem::exists(stage));
 }
 SECTION("interrupted stage remains preserved and cannot generate another identity"){
  std::filesystem::remove(target);write_partial_stage("interrupted stage");const auto damaged=Read(stage);
  owner=ConsoleDataOwner::Open(root);REQUIRE_FALSE(owner->error());REQUIRE(owner->signing_error());CHECK_FALSE(owner->signing_identity());
  CHECK_FALSE(std::filesystem::exists(target));CHECK(bool(Read(stage)==damaged));
 }
 SECTION("foreign hard-linked identity is never adopted"){
  std::filesystem::create_hard_link(target,scratch.path/"foreign-link");const auto before=Read(target);
  owner=ConsoleDataOwner::Open(root);CHECK(owner->error());CHECK_FALSE(owner->signing_identity());
  CHECK(bool(Read(target)==before));
 }
}
TEST_CASE("Console signing guest boundaries write the real full envelope and reject invalid IO",
          "[console_owner][signing][abi]") {
 ConsoleScratch scratch;auto owner=ConsoleDataOwner::Open(scratch.Root());
 REQUIRE_FALSE(owner->signing_error());REQUIRE(owner->signing_identity());const auto& identity=*owner->signing_identity();
 Memory memory;REQUIRE(memory.Initialize());constexpr uint32_t base=0x90080000;
 REQUIRE(memory.LookupHeap(base)->AllocFixed(base,0x2000,0x1000,
     kMemoryAllocationReserve|kMemoryAllocationCommit,kMemoryProtectRead|kMemoryProtectWrite));
 std::memset(memory.TranslateVirtual(base),0xA5,0x2000);
 constexpr uint32_t hash=base+0x100,output=base+0xDF0,difference=base+0x80;
 std::array<uint8_t,20> digest{};digest[0]=0x37;digest.back()=0xE9;
 std::memcpy(memory.TranslateVirtual(hash),digest.data(),digest.size());
 REQUIRE(ConsoleSigningSignGuest(memory,identity,hash,output));
 CHECK(memory.TranslateVirtual(output)[0x228]==0xA5);
 CHECK(memory.TranslateVirtual(output)[-1]==0xA5);
 CHECK(std::memcmp(memory.TranslateVirtual(output),identity.certificate().data(),0x1A8)==0);
 REQUIRE(ConsoleSigningVerifyGuest(memory,identity,hash,output,difference));
 CHECK(xe::load_and_swap<uint32_t>(memory.TranslateVirtual(difference))==0);
 memory.TranslateVirtual(hash)[3]^=1;CHECK_FALSE(ConsoleSigningVerifyGuest(memory,identity,hash,output,difference));
 memory.TranslateVirtual(hash)[3]^=1;
 // Public GetConsoleCertificate copies exactly1A8 bytes and no signature tail.
 const uint32_t certificate=base+0x300;REQUIRE(ConsoleSigningCertificateGuest(memory,identity,certificate)==X_STATUS_SUCCESS);
 CHECK(memory.TranslateVirtual(certificate)[0x1A8]==0xA5);
 REQUIRE(ConsoleSigningIdGuest(memory,identity,base+0x40,base+0x40)==X_STATUS_SUCCESS);
 const auto text=identity.console_id_text();CHECK(std::memcmp(memory.TranslateVirtual(base+0x40),text.data(),text.size())==0);
 const std::vector<uint8_t> unchanged(memory.TranslateVirtual(base),memory.TranslateVirtual(base)+0x2000);
 CHECK_FALSE(ConsoleSigningSignGuest(memory,identity,0,output));
 CHECK_FALSE(ConsoleSigningSignGuest(memory,identity,hash,base+0x1F00));
 {auto global=global_critical_region::AcquireDirect();CHECK_FALSE(ConsoleSigningSignGuest(memory,identity,hash,output));}
 CHECK(bool(std::equal(unchanged.begin(),unchanged.end(),memory.TranslateVirtual(base))));
 cpu::ExportResolver resolver;xboxkrnl::RegisterCryptExports(&resolver,nullptr);
 xboxkrnl::XboxkrnlModule::RegisterExportTable(&resolver);
 for(uint32_t ordinal:{0x1Fu,0x246u,0x256u,0x257u}){
  const auto* entry=resolver.GetExportByOrdinal("xboxkrnl.exe",ordinal);REQUIRE(entry);REQUIRE(entry->is_implemented());
  REQUIRE(entry->function_data.trampoline);CHECK_FALSE(entry->tags&cpu::ExportTag::kStub);
  PPCContext context{};context.virtual_membase=memory.virtual_membase();context.r[3]=hash;context.r[4]=output;context.r[5]=difference;
  entry->function_data.trampoline(&context);
  CHECK(uint32_t(context.r[3])==((ordinal==0x256 || ordinal==0x257)?0u:X_STATUS_UNSUCCESSFUL));
  CHECK(bool(std::equal(unchanged.begin(),unchanged.end(),memory.TranslateVirtual(base))));
 }
}

TEST_CASE("Folder CON codec signs exact native hash spans and retains padding and opaque sidecar tail",
          "[console_owner][signing][folder_con]") {
  namespace con = xam::folder_content_detail;
  ConsoleScratch scratch; auto owner = ConsoleDataOwner::Open(scratch.Root());
  REQUIRE_FALSE(owner->error()); REQUIRE_FALSE(owner->signing_error());
  REQUIRE(owner->signing_identity()); const auto& signer = *owner->signing_identity();
  vfs::XContentContainerHeader header{};
  constexpr uint32_t extra = 37, aligned = 0xA000, tail = 11;
  header.content_header.magic = vfs::XContentPackageType::kCon;
  header.content_header.header_size = uint32_t(sizeof(header) + extra);
  header.content_header.licenses[3].licensee_id = 0x0102030405060708ull;
  header.content_metadata.metadata_version = 2;
  header.content_metadata.content_type = XContentType::kProfile;
  header.content_metadata.profile_id = 0x0009000012345678ull;
  header.content_metadata.execution_info.title_id = 0xFFFE07D1;
  header.content_metadata.content_size = 0x4321;
  header.content_metadata.volume_type = vfs::XContentVolumeType::kStfs;
  header.content_metadata.volume_descriptor.stfs.descriptor_length = 36;
  const con::PackageIdentity expected{header.content_metadata.profile_id,
      header.content_metadata.execution_info.title_id, XContentType::kProfile};
  std::vector<uint8_t> bytes(aligned + tail);
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::fill(bytes.begin() + sizeof(header), bytes.begin() + sizeof(header) + extra, 0x7B);
  // Actual retained old padding is deliberately nonzero. The unknown sidecar
  // tail starts AFTER R, not at H; only a genuine create producer may zero pad.
  std::fill(bytes.begin() + sizeof(header) + extra, bytes.begin() + aligned, 0xD3);
  std::fill(bytes.begin() + aligned, bytes.end(), 0xA9);
  const auto original = bytes;
  REQUIRE_FALSE(con::SignNativeHeader(bytes, signer));
  REQUIRE(std::equal(original.begin() + 0x344, original.end(), bytes.begin() + 0x344));
  REQUIRE(std::equal(original.begin() + 0x22C, original.begin() + 0x32C, bytes.begin() + 0x22C));
  std::error_code error;
  const auto facts = con::ValidateNativeHeader(bytes, expected, 0x8000,
      signer.certificate(), error);
  REQUIRE(facts); REQUIRE_FALSE(error); CHECK(facts->signature_class == 1);
  CHECK(facts->header_size == sizeof(header) + extra); CHECK(facts->data_offset == 0xA000);
  CHECK(facts->raw_extent == 0x12000); CHECK(facts->context_bytes == 0xA192);
  CHECK(facts->logical_geometry == 0x100000); CHECK(facts->content_size == 0x4321);
  // Independently sign a legacy H-only digest while retaining a long opaque
  // sidecar. Valid signature shape cannot make those unknown bytes native pad.
  auto wrong_range = bytes;
  std::array<uint8_t, 20> legacy_body{}, legacy_signed{};
  REQUIRE(mbedtls_sha1(wrong_range.data() + 0x344,
      sizeof(header) + extra - 0x344, legacy_body.data()) == 0);
  std::copy(legacy_body.begin(), legacy_body.end(), wrong_range.begin() + 0x32C);
  REQUIRE(mbedtls_sha1(wrong_range.data() + 0x22C, 0x118, legacy_signed.data()) == 0);
  ConsoleSigningIdentity::Signature legacy_signature{};
  REQUIRE(signer.Sign(legacy_signed, legacy_signature));
  std::copy(legacy_signature.begin(), legacy_signature.end(), wrong_range.begin() + 4);
  CHECK_FALSE(con::ValidateNativeHeader(wrong_range, expected, 0x8000,
      signer.certificate(), error)); CHECK(error == std::errc::bad_message);
  con::NativeFolderHeaderFormat format(signer.certificate());
  const std::filesystem::path package = "0009000012345678/FFFE07D1/00010000/0009000012345678";
  CHECK_FALSE(format.ValidateCurrent(package, bytes));
  auto native_thumb = bytes;
  auto* changed_header = reinterpret_cast<vfs::XContentContainerHeader*>(native_thumb.data());
  changed_header->content_metadata.thumbnail_size = 2;
  changed_header->content_metadata.thumbnail[0] = 0x51;
  changed_header->content_metadata.thumbnail[1] = 0x52;
  REQUIRE_FALSE(con::SignNativeHeader(native_thumb, signer));
  CHECK_FALSE(format.ValidateNativeChange(package, bytes, native_thumb));
  auto unowned = native_thumb;
  reinterpret_cast<vfs::XContentContainerHeader*>(unowned.data())->content_metadata.description_raw.uint[0][0] = u'Q';
  REQUIRE_FALSE(con::SignNativeHeader(unowned, signer));
  CHECK_FALSE(format.ValidateCurrent(package, unowned)); // valid crypto is not writer permission
  CHECK(format.ValidateNativeChange(package, bytes, unowned) == std::errc::operation_not_supported);
  unowned = native_thumb;
  reinterpret_cast<vfs::XContentContainerHeader*>(unowned.data())->content_metadata.thumbnail[10] ^= 1;
  REQUIRE_FALSE(con::SignNativeHeader(unowned, signer));
  CHECK(format.ValidateNativeChange(package, bytes, unowned) == std::errc::operation_not_supported);
  unowned = native_thumb; unowned.back() ^= 1; // unknown sidecar tail must be exact
  CHECK(format.ValidateNativeChange(package, bytes, unowned) == std::errc::operation_not_supported);
  auto tampered = bytes; tampered[sizeof(header) + extra + 3] ^= 1;
  CHECK_FALSE(con::ValidateNativeHeader(tampered, expected, 0x8000, signer.certificate(), error));
  CHECK(error == std::errc::bad_message); // alignment bytes are authenticated
  tampered = bytes; tampered[sizeof(header) + 3] ^= 1;
  CHECK_FALSE(con::ValidateNativeHeader(tampered, expected, 0x8000, signer.certificate(), error));
  CHECK(error == std::errc::bad_message);
  tampered = bytes; tampered[4 + 0x1A8 + 0x7F] ^= 1;
  CHECK_FALSE(con::ValidateNativeHeader(tampered, expected, 0x8000, signer.certificate(), error));
  CHECK(error == std::errc::bad_message);
  const auto wrong_owner = con::PackageIdentity{expected.xuid ^ 1, expected.title_id, expected.content_type};
  CHECK_FALSE(con::ValidateNativeHeader(bytes, wrong_owner, 0x8000, signer.certificate(), error));
  CHECK(error == std::errc::permission_denied);
  CHECK_FALSE(con::ValidateNativeHeader(bytes, expected, 0x4320, signer.certificate(), error));
  CHECK(error == std::errc::operation_not_supported);
  CHECK_FALSE(con::ValidateNativeHeader(bytes, expected, UINT64_MAX, signer.certificate(), error));
  CHECK(error == std::errc::operation_not_supported);
  // Native digest excludes the opaque sidecar tail; complete physical before
  // equality/journal/CAS remains the separate CM storage authority.
  tampered = bytes; tampered.back() ^= 1;
  CHECK(con::ValidateNativeHeader(tampered, expected, 0x8000, signer.certificate(), error));
  CHECK_FALSE(error);
}
TEST_CASE("Folder CON codec refuses foreign certificate trust and never changes malformed input on signing failure",
          "[console_owner][signing][folder_con]") {
  namespace con = xam::folder_content_detail;
  ConsoleScratch scratch, other;
  auto owner = ConsoleDataOwner::Open(scratch.Root());
  auto foreign = ConsoleDataOwner::Open(other.Root());
  REQUIRE_FALSE(owner->error()); REQUIRE_FALSE(owner->signing_error()); REQUIRE(owner->signing_identity());
  REQUIRE_FALSE(foreign->error()); REQUIRE_FALSE(foreign->signing_error()); REQUIRE(foreign->signing_identity());
  vfs::XContentContainerHeader header{};
  header.content_header.magic = vfs::XContentPackageType::kCon;
  header.content_header.header_size = sizeof(header);
  header.content_metadata.content_type = XContentType::kProfile;
  header.content_metadata.profile_id = 1;
  header.content_metadata.execution_info.title_id = 0xFFFE07D1;
  header.content_metadata.volume_descriptor.stfs.descriptor_length = 36;
  // Independent native 86DA0 fixture: Header then exactly zero [H,R).
  // This caller-formed test value is not a production CM create capability.
  std::vector<uint8_t> bytes(0xA000); std::memcpy(bytes.data(), &header, sizeof(header));
  REQUIRE_FALSE(con::SignNativeHeader(bytes, *owner->signing_identity()));
  const con::PackageIdentity expected{1, 0xFFFE07D1, XContentType::kProfile};
  std::error_code error;
  const auto own = con::ValidateNativeHeader(bytes, expected, 0,
      owner->signing_identity()->certificate(), error);
  REQUIRE(own); REQUIRE_FALSE(error);
  CHECK(own->raw_extent == 0xA000); CHECK(own->logical_geometry == 0x100000000ull);
  CHECK_FALSE(con::ValidateNativeHeader(bytes, expected, 0,
      foreign->signing_identity()->certificate(), error));
  CHECK(error == std::errc::operation_not_supported);
  const auto signed_bytes = bytes;
  bytes[0x340] = bytes[0x341] = bytes[0x342] = bytes[0x343] = 0;
  const auto malformed = bytes;
  CHECK(con::SignNativeHeader(bytes, *owner->signing_identity()) == std::errc::bad_message);
  CHECK(bytes == malformed);
  CHECK_FALSE(con::ValidateNativeHeader(malformed, expected, 0,
      owner->signing_identity()->certificate(), error)); CHECK(error == std::errc::bad_message);
  CHECK_FALSE(con::ValidateNativeHeader(signed_bytes, expected, 0,
      std::span<const uint8_t>{}, error)); CHECK(error == std::errc::invalid_argument);
}

TEST_CASE("Folder Header hash agrees with pinned native split buffers and rejects an H-only source",
          "[console_owner][folder_con][native_header_alignment]") {
  namespace con = xam::folder_content_detail;
  // 17559 C628: input1=ctx+0x37C,len=0x93D6, input2=ctx+0x98AC,
  // len=R-0x971A. Golden SHA1 was derived independently over raw [344,R),
  // not via SignNativeHeader/ValidateNativeHeader or their shared helper.
  constexpr uint32_t h = 0x973F, r = 0xA000;
  const std::array<uint8_t, 20> golden{
      0xE2, 0x6C, 0x49, 0x60, 0x34, 0x14, 0x80, 0x38, 0xD1, 0xF9, 0x6E, 0xD4, 0x3E, 0x2D, 0x09, 0x8C, 0x8A, 0x51, 0x43, 0x5B};
  std::vector<uint8_t> raw(r + 11, 0xA9);
  for (size_t i = 0x344; i < r; ++i) { raw[i] = uint8_t(i * 29 + 7); }
  xe::store_and_swap<uint32_t>(raw.data() + 0x340, h);
  std::vector<uint8_t> context(r + 0x192, 0xCE);
  std::copy_n(raw.begin(), 0x971A, context.begin() + 0x38);
  std::copy(raw.begin() + 0x971A, raw.begin() + r, context.begin() + 0x98AC);
  std::array<uint8_t, 20> native{}, actual{}, wrong{};
  xboxkrnl::XeCryptSha(context.data() + 0x37C, 0x93D6,
      context.data() + 0x98AC, r - 0x971A, nullptr, 0, native.data(), native.size());
  REQUIRE(native == golden);
  REQUIRE(con::HeaderBodyDigest(raw, actual)); CHECK(actual == golden);
  // Contiguous context includes control fields, not the native remainder.
  xboxkrnl::XeCryptSha(context.data() + 0x37C, r - 0x344,
      nullptr, 0, nullptr, 0, wrong.data(), wrong.size());
  CHECK(wrong != golden);
  // Unknown bytes after R never acquire raw/header identity.
  raw.back() ^= 1; REQUIRE(con::HeaderBodyDigest(raw, actual)); CHECK(actual == golden);
  raw[h + 1] ^= 1; REQUIRE(con::HeaderBodyDigest(raw, actual)); CHECK(actual != golden);
  raw.resize(h); CHECK_FALSE(con::HeaderBodyDigest(raw, actual));
  raw.resize(h + 11, 0xA9); CHECK_FALSE(con::HeaderBodyDigest(raw, actual));
  // Exact aligned H has no padding; the next byte requires a whole new page.
  raw.resize(r); xe::store_and_swap<uint32_t>(raw.data() + 0x340, r);
  CHECK(con::NativeHeaderAlignedSize(raw) == r);
  xe::store_and_swap<uint32_t>(raw.data() + 0x340, r + 1);
  CHECK(con::NativeHeaderAlignedSize(raw) == 0);
  raw.resize(0xB000); CHECK(con::NativeHeaderAlignedSize(raw) == 0xB000);
}

namespace {
struct EpochFixture {
  ConsoleScratch scratch;
  std::shared_ptr<HostStorageRoot> parent;
  std::shared_ptr<ConsoleDataOwner> console;
  std::shared_ptr<const filesystem::ManagedVolumeAuthority> volume;
  std::shared_ptr<filesystem::SnapshotPublicationSet> members;
  const std::filesystem::path package=
      "0009000000000017/FFFE07D1/00010000/0009000000000017";
  const std::filesystem::path target =
      "0009000000000017/FFFE07D1/hEaDeRs/00010000/0009000000000017.HeAdEr";
  std::filesystem::path content_path;
  std::vector<uint8_t> legacy;
  std::vector<filesystem::ContentPackageInitialMember> originals;
  std::map<std::filesystem::path,uint64_t> original_ids;
  vfs::XContentMetadata metadata{};
  static constexpr uint64_t kDeclared=133485408000000000ull; // Declared guest-clock fixture, not host ctime.
  const bool native_gpd_fixture;
  explicit EpochFixture(bool native_gpd=false) : native_gpd_fixture(native_gpd) {
    parent=scratch.Root();console=ConsoleDataOwner::Open(parent);
    REQUIRE_FALSE(console->error());REQUIRE(console->signing_identity());
    REQUIRE_FALSE(parent->Create("content",true));OpenVolume();
    xam::XCONTENT_AGGREGATE_DATA aggregate{};
    aggregate.device_id=1;aggregate.content_type=XContentType::kProfile;
    aggregate.xuid=0x0009000000000017ull;aggregate.title_id=0xFFFE07D1;
    aggregate.set_file_name(package.filename().generic_string());aggregate.set_display_name(u"Synthetic epoch fixture");
    legacy.resize(sizeof(aggregate)+23,0xAD);std::memcpy(legacy.data(),&aggregate,sizeof(aggregate));
    // Includes opaque Account/GPD/custom members. This test never claims a
    // synthetic payload is a valid native profile/model or avatar consumer.
    originals={{{"Account"},{1,4,9,16,25},false},
               {{"FFFE07D1.gpd"},{2,3,5,7,11,13},false},
               {{"unknown.member"},{0,0xFF,0x7B,0x18},false}};
    if (native_gpd_fixture) {
      // Actual empty XDBF geometry for the genuine PIS GPD admission. Account
      // and unknown member bytes remain opaque synthetic fixture payloads.
      auto& bytes=originals[1].bytes;bytes.assign(32,0);
      xe::store_and_swap<uint32_t>(bytes.data(),0x58444246);
      xe::store_and_swap<uint32_t>(bytes.data()+4,0x00010000);
      xe::store_and_swap<uint32_t>(bytes.data()+16,1);
      xe::store_and_swap<uint32_t>(bytes.data()+20,1);
      xe::store_and_swap<uint32_t>(bytes.data()+28,UINT32_MAX);
      REQUIRE_FALSE(filesystem::ValidateProfileGpdSnapshot(bytes));
    }
    std::error_code error;
    auto before=volume->mutations()->CaptureMetadata(filesystem::ContentMutationOwner::Kind::kCreate,package,target,error);
    REQUIRE(before);REQUIRE_FALSE(error);REQUIRE_FALSE(before->exists());
    auto created=volume->mutations()->CreateInitial(package,before,legacy,originals);
    REQUIRE_FALSE(created.error);REQUIRE(created.complete);
    metadata.content_type=XContentType::kProfile;metadata.metadata_version=2;
    metadata.profile_id=aggregate.xuid;metadata.execution_info.title_id=0xFFFE07D1;
    metadata.volume_type=vfs::XContentVolumeType::kStfs;
    const auto id=console->signing_identity()->console_id();std::copy(id.begin(),id.end(),metadata.console_id);
    std::fill(std::begin(metadata.reserved2),std::end(metadata.reserved2),0xD7);
    Reserve();
  }
  void OpenVolume(std::error_code expected = {}) {
    std::error_code error;
    filesystem::ManagedVolumeAuthority::Options options;
    options.content=parent->Subroot("content",false,error);REQUIRE(options.content);REQUIRE_FALSE(error);
    options.source_id="fixture-hdd";options.device_id=1;options.state_parent_override=parent;
    if(native_gpd_fixture) options.native_header_format=std::make_shared<const
        xam::folder_content_detail::NativeFolderHeaderFormat>(console->signing_identity()->certificate());
    volume=filesystem::ManagedVolumeAuthority::Open(std::move(options));
    REQUIRE(volume);REQUIRE(volume->error() == expected);
    if (!expected) content_path=volume->content()->path();
  }
  void Reserve() {
    std::error_code error;
    auto profile=volume->content()->Subroot(package,false,error);REQUIRE(profile);REQUIRE_FALSE(error);
    std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>> tokens;
    for(const auto& member:originals) {
      auto token=profile->CaptureSnapshot(member.relative,
          std::max(size_t(4096),member.bytes.size()),error);REQUIRE(token);REQUIRE_FALSE(error);
      auto inserted=original_ids.emplace(member.relative,token->info().file_id);
      REQUIRE(inserted.first->second==token->info().file_id);
      tokens.push_back(std::move(token));
    }
    members=filesystem::SnapshotPublicationSet::Reserve(profile,std::move(tokens),error);
    REQUIRE(members);REQUIRE_FALSE(error);
  }
  std::unique_ptr<xam::FreshProfileConEpoch> Prepare(std::error_code& error) {
    return xam::FreshProfileConEpochTestAccess::Prepare(volume,members,package,target,
        {reinterpret_cast<const uint8_t*>(&metadata),sizeof(metadata)},kDeclared,*console->signing_identity(),error);
  }
  auto Load(std::error_code& error) {
    return xam::FreshProfileConEpochTestAccess::Open(volume,members,package,target,
        console->signing_identity()->certificate(),error);
  }
  std::shared_ptr<filesystem::ProfileArtifactAdmission> AdmitHeader(std::error_code& error) {
    members.reset();
    auto profile=volume->content()->Subroot(package,false,error);REQUIRE(profile);REQUIRE_FALSE(error);
    auto gpd=profile->CaptureSnapshot("FFFE07D1.gpd",
        filesystem::ProfileGpdSnapshotStore::kMaximumBytes,error,true);
    REQUIRE(gpd);REQUIRE_FALSE(error);
    auto header=volume->mutations()->CaptureMetadata(
        filesystem::ContentMutationOwner::Kind::kHeader,package,target,error);
    REQUIRE(header);REQUIRE_FALSE(error);
    auto admission=filesystem::ProfilePublicationIntentStore::AcquireHeaderArtifacts(
        volume->intents(),volume->recovery(),volume->mutations(),Binding(),
        {{filesystem::ProfileArtifactKind::kGpd,0xFFFE07D1,gpd}},header,error);
    if(admission) members=admission->members();
    return admission;
  }
  filesystem::GpdIntentBinding Binding() const {
    const auto identity=volume->identity();
    return {identity->source_id(),identity->device_id(),0x0009000000000017ull,1,package,
      {identity->uuid(),identity->content_epoch(),identity->directory_file_id()}};
  }
  auto Bind(const std::shared_ptr<filesystem::ProfileArtifactAdmission>& admission,
      std::error_code& error) {
    return xam::FreshProfileConEpochTestAccess::Bind(volume,members,package,admission,
        console->signing_identity()->certificate(),error);
  }
  void Restart() { members.reset();volume.reset();OpenVolume();Reserve(); }
  auto HeaderBytes() {return Read(content_path/target);}
  void CheckMembers() {
    for(const auto& member:originals) CHECK(Read(content_path/package/member.relative)==member.bytes);
  }
};
} // namespace
TEST_CASE("Fresh profile CON epoch atomically retains signed map and exact legacy recovery through restart",
          "[console_owner][folder_con][fresh_con_epoch][persistence]") {
  EpochFixture f;std::error_code error;bool unowned_capacity=false,proofless_legacy=false;
  SECTION("genuine zero declared metadata retains native default geometry") {f.metadata.content_size=0;}
  SECTION("bounded explicit declaration is preserved independently of member payload sum") {f.metadata.content_size=7;}
  SECTION("unowned declared raw capacity refuses before publication") {f.metadata.content_size=UINT64_MAX;unowned_capacity=true;}
  SECTION("proof-less legacy epoch reconstructs once without a silent Header repair") {proofless_legacy=true;}
  auto operation=f.Prepare(error);
  if(unowned_capacity) {
    REQUIRE_FALSE(operation);REQUIRE(error==std::errc::operation_not_supported);
    CHECK(f.HeaderBytes()==f.legacy);f.CheckMembers();return;
  }
  REQUIRE(operation);REQUIRE_FALSE(error);
  REQUIRE(operation->receipt().stage_created);REQUIRE(operation->receipt().recovery_durable);
  CHECK(f.HeaderBytes()==f.legacy);f.CheckMembers();
  auto applied=operation->Commit();REQUIRE_FALSE(applied.error);REQUIRE(applied.published);REQUIRE(applied.durable);
  REQUIRE(applied.recovery_durable);CHECK(Read(f.volume->recovery()->root()->path()/applied.recovery)==f.legacy);
  auto bytes=f.HeaderBytes();REQUIRE(bytes.size()>0xA000);
  REQUIRE(std::memcmp(bytes.data()+0xA000,"XEPCM002",8)==0);
  CHECK(std::memcmp(bytes.data(),"CON ",4)==0);
  for(size_t n=0x22C;n<0x234;++n) CHECK(bytes[n]==0xFF);
  for(size_t n=sizeof(vfs::XContentContainerHeader);n<0xA000;++n) CHECK(bytes[n]==0);
  constexpr auto content_offset=offsetof(vfs::XContentMetadata,content_size);
  constexpr auto descriptor_offset=offsetof(vfs::XContentMetadata,volume_descriptor);
  const auto* original=reinterpret_cast<const uint8_t*>(&f.metadata);
  for(size_t n=0;n<sizeof(f.metadata);++n) {
    if(n>=descriptor_offset && n<descriptor_offset+36) continue;
    REQUIRE(bytes[0x344+n]==original[n]);
  }
  CHECK(xe::load_and_swap<uint64_t>(bytes.data()+0x344+content_offset)==uint64_t(f.metadata.content_size));
  operation.reset();applied={};
  if(proofless_legacy) {
    // Explicit synthetic prior-format fixture: preserve the exact signed
    // aligned Header, rows and digests, remove only the new proof extension.
    const std::array<uint8_t,8> marker{'S','T','F','S','P','F','0','1'};
    const auto proof=std::search(bytes.begin()+0xA000,bytes.end()-32,marker.begin(),marker.end());
    REQUIRE(proof!=bytes.end()-32);REQUIRE(proof-bytes.begin()>=0xA004);
    const auto length=xe::load_and_swap<uint32_t>(&*(proof-4));
    REQUIRE(size_t((bytes.end()-32)-proof)==length);
    bytes.erase(proof-4,bytes.end()-32);bytes[0xA007]='1';
    const auto digest=filesystem::content_mutation_wire::Digest(
        std::span<const uint8_t>(bytes).subspan(0xA000,bytes.size()-0xA000-32),error);
    REQUIRE_FALSE(error);std::copy(digest.begin(),digest.end(),bytes.end()-32);
    std::ofstream out(f.content_path/f.target,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());REQUIRE(out.good());
  }
  const auto published=bytes;f.Restart();
  auto reopened=f.Load(error);REQUIRE(reopened);REQUIRE_FALSE(error);
  REQUIRE(reopened->original_legacy_header==f.legacy);REQUIRE(reopened->declared_creation==EpochFixture::kDeclared);
  REQUIRE(reopened->metadata.size()==f.originals.size());
  REQUIRE(reopened->proof);CHECK(reopened->proof->descriptor()==reopened->logical->descriptor());
  CHECK(reopened->proof->rows().size()==f.originals.size());
  for(const auto& row:reopened->metadata) {CHECK(row.create_date==0x5821);CHECK(row.create_time==0);}
  CHECK(reopened->logical->payload_bytes()==15);f.CheckMembers();
  auto repeated=f.Prepare(error);CHECK_FALSE(repeated);CHECK(error==std::errc::operation_not_supported);
  CHECK(f.HeaderBytes()==published);
}
TEST_CASE("Signed profile epochs reopen nested members and a prefixed sibling",
          "[console_owner][folder_con][fresh_con_epoch][nested_profile_epoch]") {
  EpochFixture f;
  std::error_code error;
  f.members.reset();
  auto profile = f.volume->content()->Subroot(f.package, false, error);
  REQUIRE(profile); REQUIRE_FALSE(error);
  const std::array<uint8_t, 2> asset{0x77, 0x44};
  REQUIRE_FALSE(profile->Create("AvatarAssets", true));
  REQUIRE_FALSE(profile->Create("AvatarAssets/Empty", true));
  REQUIRE_FALSE(profile->WriteNewFile("AvatarAssets/record", asset).error);
  REQUIRE_FALSE(profile->WriteNewFile("AvatarAssets-old", asset).error);
  profile.reset();
  f.Reserve();
  auto prepared = f.Prepare(error);
  REQUIRE(prepared); REQUIRE_FALSE(error);
  auto committed = prepared->Commit();
  REQUIRE(committed.durable); REQUIRE_FALSE(committed.error);
  prepared.reset(); committed = {};
  const auto bytes = f.HeaderBytes();
  f.Restart();
  auto reopened = f.Load(error);
  REQUIRE(reopened); REQUIRE_FALSE(error);
  CHECK(reopened->original_legacy_header == f.legacy);
  auto proof = xam::FreshProfileConEpochTestAccess::ReadProof(
      bytes, *f.volume->identity(), f.package, error);
  REQUIRE(proof); REQUIRE_FALSE(error);
  REQUIRE(proof->Find("AvatarAssets/Empty"));
  CHECK(proof->Find("AvatarAssets/Empty")->directory);
  REQUIRE(proof->Find("AvatarAssets/record"));
  CHECK(proof->Find("AvatarAssets/record")->size == asset.size());
  REQUIRE(proof->Find("AvatarAssets-old"));
  CHECK(proof->Find("AvatarAssets-old")->entry_index <
        proof->Find("AvatarAssets/record")->entry_index);
  f.CheckMembers();
}

TEST_CASE("Native allocation can describe the complete staged avatar cache",
          "[console_owner][folder_con][canonical_avatar_cache_map]") {
  using Access = xam::FreshProfileConEpochTestAccess;
  using Changes = Access::AvatarCacheOverlay;
  using Action = Changes::FileEdit::Action;
  using Kind = filesystem::ProfileArtifactKind;
  using JournalAction = filesystem::ProfileArtifactAction;
  EpochFixture fixture(true);
  std::error_code error;
  bool existing = false;
  SECTION("create the cache directory and its first asset") {}
  SECTION("overwrite and prune assets while preserving unrelated children") {
    existing = true;
  }
  const std::filesystem::path cache = existing ? "avatarassets" : "AvatarAssets";
  const auto create = cache / "00000000000000010000000000000011";
  const auto replace = cache / "00000000000000020000000000000022";
  const auto remove = cache / "00000000000000030000000000000033";
  const auto unrelated = cache / "unknown.member";
  const auto root = fixture.content_path / fixture.package;
  if (existing) {
    fixture.members.reset();
    REQUIRE(std::filesystem::create_directory(root / cache));
    Write(root / replace, "old asset");
    Write(root / remove, "pruned asset");
    Write(root / unrelated, "keep");
    fixture.Reserve();
  }
  {
    auto initial = fixture.Prepare(error);
    REQUIRE(initial);
    const auto committed = initial->Commit();
    REQUIRE(committed.durable);
    REQUIRE_FALSE(committed.error);
  }
  const auto before = fixture.HeaderBytes();
  auto admission = fixture.AdmitHeader(error);
  REQUIRE(admission);
  auto live = fixture.Bind(admission, error);
  REQUIRE(live);
  REQUIRE_FALSE(error);

  const auto metadata = [](const std::filesystem::path& path) {
    return vfs::StfsSnapshotMetadata{path, 0x5822, 0, 0x5823, 0};
  };
  const auto bytes = std::make_shared<const std::vector<uint8_t>>(5000, 0xa5);
  const auto replaced = std::make_shared<const std::vector<uint8_t>>(3, 0x63);
  Changes changes;
  if (!existing) changes.created_directory = metadata(cache);
  changes.files.push_back({Action::kCreate, create, bytes, metadata(create)});
  if (existing) {
    changes.files.push_back({Action::kReplace, replace, replaced, metadata(replace)});
    changes.files.push_back({Action::kDelete, remove, {}, {}});
  }

  auto wrong_scope = changes;
  wrong_scope.files.front().relative = "Other/00000000000000010000000000000011";
  CHECK_FALSE(Access::PrepareAvatarCache(*live, wrong_scope, error));
  CHECK(error == std::errc::invalid_argument);
  auto wrong_action = changes;
  wrong_action.files.front().action = Action::kReplace;
  CHECK_FALSE(Access::PrepareAvatarCache(*live, wrong_action, error));
  CHECK(error == std::errc::state_not_recoverable);

  const auto written = metadata(create).FileTimes(error);
  REQUIRE(written);
  REQUIRE_FALSE(error);
  {
    auto canceled = Access::BeginAvatarCache(*live, error);
    REQUIRE(canceled);
    if (!existing) REQUIRE_FALSE(canceled->CreateDirectory((*written)[0]));
    auto file = canceled->OverwriteAsset(create, (*written)[0], error);
    REQUIRE(file);
    auto output = file->Write(0, *bytes, (*written)[1]);
    REQUIRE_FALSE(output.error);
    CHECK(output.bytes == bytes->size());
    canceled->Cancel();
    CHECK(file->Resize(0, (*written)[1]) == std::errc::operation_canceled);
    CHECK_FALSE(canceled->PrepareClose(error));
    CHECK(error == std::errc::operation_canceled);
    CHECK_FALSE(std::filesystem::exists(root / create));
  }

  auto working = std::shared_ptr(Access::BeginAvatarCache(*live, error));
  REQUIRE(working);
  REQUIRE_FALSE(error);
  auto new_gpd = std::make_shared<std::vector<uint8_t>>(fixture.originals[1].bytes);
  new_gpd->resize(0x1040, 0x65);
  REQUIRE_FALSE(filesystem::ValidateProfileGpdSnapshot(*new_gpd));
  const auto emulator_root = fixture.scratch.path / "emulator";
  REQUIRE(std::filesystem::create_directory(emulator_root));
  Emulator emulator("", emulator_root, emulator_root / "Content", emulator_root / "Cache");
  REQUIRE(emulator.Setup(nullptr, nullptr, false, {}, {}, {}) == X_STATUS_SUCCESS);
  auto& mounts = *emulator.file_system();
  auto storage = fixture.volume->content()->Subroot(fixture.package, false, error);
  REQUIRE(storage);
  const auto make_mount = [&](std::string_view name, bool attach) {
    auto device = std::make_unique<vfs::HostPathDevice>(name, storage->path(), false,
                                                      false, "STFS", storage);
    REQUIRE(Access::InstallAvatarMemberView(*live, *device, attach ? working : nullptr));
    REQUIRE(device->Initialize());
    REQUIRE(mounts.RegisterDevice(std::move(device)));
    return std::static_pointer_cast<vfs::HostPathDevice>(mounts.AcquireDevice(name));
  };
  auto mount = make_mount("\\Device\\AssetCacheFixture", true);
  auto alternative = make_mount("\\Device\\OtherCacheFixture", false);
  {
    auto detached = fixture.Bind(admission, error);
    REQUIRE(detached);
    CHECK_FALSE(Access::PrepareMemberAllocation(*detached, mount, true, *admission, new_gpd, error));
    CHECK(error == std::errc::operation_not_permitted);
    auto foreign = std::make_unique<vfs::HostPathDevice>("\\Device\\ForeignCacheFixture",
        storage->path(), false, false, "STFS", storage);
    CHECK_FALSE(Access::InstallAvatarMemberView(*detached, *foreign, working));
  }
  CHECK_FALSE(Access::PrepareMemberAllocation(*live, mount, false, *admission, new_gpd, error));
  CHECK(error == std::errc::operation_not_permitted);
  const vfs::FileOpenContext source{mount};
  const std::string profile_alias = "\\System??\\FixtureProfile:";
  const std::string cache_alias = "\\System??\\FixtureAssetCache:";
  std::shared_ptr<const vfs::SymbolicLinkToken> profile_link;
  REQUIRE(mounts.RegisterDeviceSymbolicLink(profile_alias, mount->mount_path(), mount,
                                            profile_link) == X_STATUS_SUCCESS);
  vfs::FileAction action{};
  vfs::File* raw = nullptr;
  const auto directory_name = xe::utf8::join_guest_paths(profile_alias, "AvatarAssets");
  const auto new_dir = mounts.OpenFile(nullptr, directory_name, vfs::FileDisposition::kCreate,
      0x00100001, true, false, &raw, &action, source);
  if (existing) {
    CHECK(new_dir == X_STATUS_OBJECT_NAME_COLLISION);
    CHECK(action == vfs::FileAction::kExists);
  } else {
    REQUIRE(new_dir == X_STATUS_SUCCESS);
    REQUIRE(raw);
    CHECK(action == vfs::FileAction::kCreated);
    raw->Destroy();
    raw = nullptr;
    CHECK_FALSE(alternative->ResolvePath("AvatarAssets"));
  }
  REQUIRE(mounts.RegisterCanonicalDirectorySymbolicLink(cache_alias, directory_name) == X_STATUS_SUCCESS);
  REQUIRE(mounts.OpenFile(nullptr, cache_alias + "\\", vfs::FileDisposition::kOpen,
      0x00100001, true, false, &raw, &action, source) == X_STATUS_SUCCESS);
  auto directory = object_ref<XFile>(new XFile(emulator.kernel_state(), raw, true, false, true));
  REQUIRE(directory->entry() == mount->ResolvePath("AvatarAssets"));
  vfs::File::Information directory_info{};
  REQUIRE(directory->QueryInformation(&directory_info) == X_STATUS_SUCCESS);
  const auto directory_times = metadata(cache).WithCreationFileTime(directory_info.create_timestamp, error);
  REQUIRE(directory_times);
  const auto guest_asset = [&](const std::filesystem::path& asset) {
    return xe::utf8::join_guest_paths(cache_alias, xe::path_to_utf8(asset.filename()));
  };
  constexpr auto read_write = filesystem::FileAccess::kGenericRead |
                              filesystem::FileAccess::kGenericWrite;
  REQUIRE(mounts.OpenFile(nullptr, guest_asset(create), vfs::FileDisposition::kOverwriteIf,
      read_write, false, true, &raw, &action, source) == X_STATUS_SUCCESS);
  REQUIRE(raw);
  CHECK(action == vfs::FileAction::kCreated);
  CHECK_FALSE(working->OpenGuestAsset(alternative, create, read_write, error));
  CHECK(error == std::errc::permission_denied);
  auto cache_file = object_ref<XFile>(new XFile(emulator.kernel_state(), raw, true, false, true));
  CHECK(cache_file->file()->retained_device() == mount);
  CHECK_FALSE(working->OverwriteAsset(create, (*written)[0], error));
  CHECK(error == std::errc::device_or_resource_busy);
  CHECK_FALSE(working->PrepareClose(error));
  CHECK(error == std::errc::device_or_resource_busy);
  REQUIRE(cache_file->SetAllocationSize(8192) == X_STATUS_SUCCESS);
  vfs::File::Information initial_size{};
  REQUIRE(cache_file->QueryInformation(&initial_size) == X_STATUS_SUCCESS);
  CHECK(initial_size.end_of_file == 0);
  REQUIRE(cache_file->SetLength(bytes->size()) == X_STATUS_SUCCESS);
  size_t transferred = 0;
  REQUIRE(cache_file->file()->WriteSync(*bytes, 0, &transferred) == X_STATUS_SUCCESS);
  REQUIRE(transferred == bytes->size());
  REQUIRE(cache_file->SetTimes((*written)[0], 0, (*written)[1]) == X_STATUS_SUCCESS);
  std::array<uint8_t, 4> view{};
  REQUIRE(cache_file->file()->ReadSync(view, 0, &transferred) == X_STATUS_SUCCESS);
  CHECK(transferred == view.size());
  CHECK(std::ranges::equal(view, std::span(*bytes).first(view.size())));
  REQUIRE(cache_file->Flush() == X_STATUS_SUCCESS);
  REQUIRE(cache_file->QueryInformation(&initial_size) == X_STATUS_SUCCESS);
  CHECK(initial_size.end_of_file == bytes->size());
  CHECK(initial_size.allocation_size == 8192);
  REQUIRE(cache_file->ReleaseHandle());
  cache_file.reset();
  REQUIRE(directory->entry()->GetChild(xe::path_to_utf8(create.filename())));
  CHECK(directory->entry()->GetChild(xe::path_to_utf8(create.filename()))->size() == bytes->size());
  alignas(X_FILE_DIRECTORY_INFORMATION) std::array<uint8_t, 256> listing{};
  auto* listed = reinterpret_cast<X_FILE_DIRECTORY_INFORMATION*>(listing.data());
  REQUIRE(directory->QueryDirectory(listed, listing.size(), xe::path_to_utf8(create.filename()),
                                    true) == X_STATUS_SUCCESS);
  CHECK(uint64_t(listed->end_of_file) == bytes->size());
  REQUIRE(mounts.OpenFile(directory->entry(), xe::path_to_utf8(create.filename()),
      vfs::FileDisposition::kOpen, filesystem::FileAccess::kFileReadData,
      false, true, &raw, &action, source) == X_STATUS_SUCCESS);
  REQUIRE(raw);
  REQUIRE(raw->ReadSync(view, 0, &transferred) == X_STATUS_SUCCESS);
  CHECK(std::ranges::equal(view, std::span(*bytes).first(view.size())));
  raw->Destroy();
  REQUIRE_FALSE(alternative->ResolvePath(xe::path_to_utf8(create)));

  const auto discarded = cache / "00000000000000040000000000000044";
  REQUIRE(mounts.OpenFile(nullptr, guest_asset(discarded), vfs::FileDisposition::kOverwriteIf,
      read_write, false, true, &raw, &action, source) == X_STATUS_SUCCESS);
  REQUIRE(raw);
  auto pending_delete = object_ref<XFile>(new XFile(emulator.kernel_state(), raw, true, false, true));
  REQUIRE(pending_delete->SetDisposition(true) == X_STATUS_SUCCESS);
  REQUIRE(pending_delete->SetDisposition(false) == X_STATUS_SUCCESS);
  REQUIRE(pending_delete->SetDisposition(true) == X_STATUS_SUCCESS);
  REQUIRE(pending_delete->ReleaseHandle());
  pending_delete.reset();
  CHECK_FALSE(directory->entry()->GetChild(xe::path_to_utf8(discarded.filename())));
  if (existing) {
    auto changed = working->OverwriteAsset(replace, (*written)[0], error);
    REQUIRE(changed);
    CHECK(working->Prune(replace) == std::errc::device_or_resource_busy);
    const auto copied = changed->Write(0, *replaced, (*written)[1]);
    REQUIRE_FALSE(copied.error);
    REQUIRE(copied.bytes == replaced->size());
    REQUIRE_FALSE(changed->SetTimes((*written)[0], 0, (*written)[1]));
    changed.reset();
    const auto read_original = [&] {
      return mounts.OpenFile(nullptr, guest_asset(remove), vfs::FileDisposition::kOpen,
          filesystem::FileAccess::kFileReadData, false, true, &raw, &action, source);
    };
    REQUIRE(read_original() == X_STATUS_SUCCESS);
    std::unique_ptr<vfs::File, void (*)(vfs::File*)> retained_old(
        raw, [](vfs::File* file) { file->Destroy(); });
    const auto open_delete = [&] {
      // The stock XAM prune wrapper requests DELETE alone via NtOpenFile.
      REQUIRE(mounts.OpenFile(nullptr, guest_asset(remove), vfs::FileDisposition::kOpen,
          0x00010000, false, true, &raw, &action, source) == X_STATUS_SUCCESS);
      return object_ref<XFile>(new XFile(emulator.kernel_state(), raw, true, false, true));
    };
    {
      auto canceled_prune = open_delete();
      REQUIRE(canceled_prune->SetDisposition(true) == X_STATUS_SUCCESS);
      CHECK(read_original() == X_STATUS(0xC0000056));  // STATUS_DELETE_PENDING
      REQUIRE(canceled_prune->SetDisposition(false) == X_STATUS_SUCCESS);
      REQUIRE(canceled_prune->ReleaseHandle());
    }
    REQUIRE(read_original() == X_STATUS_SUCCESS);
    raw->Destroy();
    {
      auto prune = open_delete();
      REQUIRE(prune->SetDisposition(true) == X_STATUS_SUCCESS);
      REQUIRE(prune->ReleaseHandle());
    }
    CHECK(read_original() == X_STATUS_OBJECT_NAME_NOT_FOUND);
    CHECK_FALSE(directory->entry()->GetChild(xe::path_to_utf8(remove.filename())));
    REQUIRE(alternative->ResolvePath(xe::path_to_utf8(remove)));
    std::array<uint8_t, 12> old_bytes{};
    REQUIRE(retained_old->ReadSync(old_bytes, 0, &transferred) == X_STATUS_SUCCESS);
    REQUIRE(transferred == old_bytes.size());
    CHECK(std::string_view(reinterpret_cast<const char*>(old_bytes.data()), old_bytes.size()) ==
          "pruned asset");
  }
  REQUIRE(directory->ReleaseHandle());
  directory.reset();

  std::promise<void> allocating;
  auto started = allocating.get_future();
  auto namespace_search = global_critical_region::AcquireDirect();
  auto allocation = std::async(std::launch::async, [&] {
    allocating.set_value();
    return Access::PrepareMemberAllocation(*live, mount, true, *admission,
                                           new_gpd, error);
  });
  started.wait();
  const auto while_lookup = allocation.wait_for(std::chrono::milliseconds(25));
  namespace_search.unlock();
  auto pending = allocation.get();
  CHECK(while_lookup == std::future_status::timeout);
  INFO("cache close result: " << error.message());
  REQUIRE(pending);
  REQUIRE_FALSE(error);
  CHECK_FALSE(working->PrepareClose(error));
  CHECK(error == std::errc::operation_canceled);
  CHECK_FALSE(pending->descriptor_unchanged());
  CHECK_FALSE(pending->BindSignedHeader(std::span(before).first(0xA000), error));
  CHECK(error == std::errc::bad_message);
  const auto after = Access::StageMapChange(*live, *pending, *admission,
      *fixture.console->signing_identity(), error);
  REQUIRE(after);
  REQUIRE_FALSE(error);
  const auto proof = Access::ReadProof(*after, *fixture.volume->identity(),
                                       fixture.package, error);
  REQUIRE(proof);
  REQUIRE_FALSE(error);
  const auto* signed_directory = proof->Find(cache);
  REQUIRE(signed_directory);
  CHECK(signed_directory->directory);
  CHECK(signed_directory->relative == cache);
  CHECK(signed_directory->metadata.create_date == directory_times->create_date);
  const auto* asset = proof->Find(create);
  REQUIRE(asset);
  CHECK(asset->size == bytes->size());
  CHECK(asset->block_count == 2);
  CHECK(asset->metadata.modified_date == 0x5823);
  std::array<uint8_t, 4096> last{};
  std::copy(bytes->begin() + last.size(), bytes->end(), last.begin());
  CHECK_FALSE(proof->VerifyMemberBlock(create, 1, last));
  last.front() ^= 1;
  CHECK(proof->VerifyMemberBlock(create, 1, last) == std::errc::bad_message);
  CHECK_FALSE(proof->Find(remove));
  CHECK_FALSE(proof->Find(discarded));
  if (existing) {
    const auto* output = proof->Find(replace);
    REQUIRE(output);
    CHECK(output->size == replaced->size());
    CHECK(output->metadata.create_date == 0x5822);
    REQUIRE(proof->Find(unrelated));
  }
  REQUIRE(proof->Find("Account"));
  REQUIRE(proof->Find("FFFE07D1.gpd"));
  CHECK(proof->Find("FFFE07D1.gpd")->size == new_gpd->size());

  // The real typed intent derives these cache changes from the sealed map.
  std::filesystem::path journal;
  using Store = filesystem::ProfilePublicationIntentStore;
  auto store = Store::PrepareArtifacts(
      admission, {{Kind::kGpd, 0xFFFE07D1, JournalAction::kReplace, *new_gpd},
                  {Kind::kPackageHeader, 0, JournalAction::kReplace, *after}},
      error, journal);
  REQUIRE(store);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(journal.empty());
  CHECK(fixture.HeaderBytes() == before);
  CHECK_FALSE(std::filesystem::exists(root / create));
  if (existing) {
    CHECK(Read(root / replace) == std::vector<uint8_t>{'o', 'l', 'd', ' ', 'a', 's', 's', 'e', 't'});
    CHECK(std::filesystem::exists(root / remove));
  }
  const auto committed = store->Advance();
  INFO(committed.error.message());
  REQUIRE_FALSE(committed.error);
  REQUIRE(committed.intent_durable);
  REQUIRE(committed.done_durable);
  const auto receipts = store->CompletedOwnMemberTokens(error);
  REQUIRE_FALSE(error);
  CHECK(receipts.size() == (existing ? 4 : 2));
  const auto rows = Store::Scan(*fixture.volume->intents(), error);
  REQUIRE(rows.size() == 1);
  CHECK(rows.front().format_version == 7);
  CHECK(rows.front().done_record_valid);
  CHECK(fixture.HeaderBytes() == *after);
  CHECK(Read(root / create) == *bytes);
  CHECK_FALSE(std::filesystem::exists(root / remove));
  if (existing) {
    CHECK(Read(root / replace) == *replaced);
    CHECK(Read(root / unrelated) == std::vector<uint8_t>{'k', 'e', 'e', 'p'});
  }
  CHECK(Read(root / "FFFE07D1.gpd") == *new_gpd);
  CHECK(Read(root / "Account") == fixture.originals[0].bytes);
  CHECK(Read(root / "unknown.member") == fixture.originals[2].bytes);
}

TEST_CASE("A signed avatar cache intent recovers the same directory and assets before Done",
          "[console_owner][folder_con][canonical_avatar_cache_recovery]") {
  using Access = xam::FreshProfileConEpochTestAccess;
  using Store = filesystem::ProfilePublicationIntentStore;
  using Kind = filesystem::ProfileArtifactKind;
  using Action = filesystem::ProfileArtifactAction;
  const auto cut = GENERATE(0u, 1u, 3u, 4u, 5u, 6u);
  const bool interrupted_write = cut >= 5;
  const bool replaces_asset = cut == 6;
  EpochFixture fixture(true);
  std::error_code error;
  const std::filesystem::path cache = "AvatarAssets";
  const auto leaf = cache / "00000000000000010000000000000011";
  const auto physical = fixture.content_path / fixture.package;
  const std::vector<uint8_t> old_asset{10, 20, 30, 40};
  if (replaces_asset) {
    fixture.members.reset();
    REQUIRE(std::filesystem::create_directory(physical / cache));
    Write(physical / leaf,
          {reinterpret_cast<const char*>(old_asset.data()), old_asset.size()});
    fixture.Reserve();
  }
  {
    auto initial = fixture.Prepare(error);
    REQUIRE(initial);
    REQUIRE(initial->Commit().durable);
  }
  const auto before = fixture.HeaderBytes();
  auto admission = fixture.AdmitHeader(error);
  REQUIRE(admission);
  auto live = fixture.Bind(admission, error);
  REQUIRE(live);
  const auto bytes = std::make_shared<const std::vector<uint8_t>>(9000, 0xab);
  Access::AvatarCacheOverlay edits;
  using Edit = Access::AvatarCacheOverlay::FileEdit::Action;
  if (!replaces_asset) {
    edits.created_directory = vfs::StfsSnapshotMetadata{cache, 0x5822, 0, 0x5823, 0};
  }
  edits.files.push_back({replaces_asset ? Edit::kReplace : Edit::kCreate, leaf,
      bytes, vfs::StfsSnapshotMetadata{leaf, 0x5822, 0, 0x5823, 0}});
  auto pending = Access::PrepareAvatarCache(*live, edits, error);
  REQUIRE(pending);
  const auto after = Access::StageMapChange(*live, *pending, *admission,
      *fixture.console->signing_identity(), error);
  REQUIRE(after);
  std::filesystem::path journal;
  auto store = Store::PrepareArtifacts(admission,
      {{Kind::kGpd, 0xFFFE07D1, Action::kObserve, {}},
       {Kind::kPackageHeader, 0, Action::kReplace, *after}}, error, journal);
  REQUIRE(store);
  REQUIRE_FALSE(journal.empty());
  std::filesystem::path partial_stage;
  std::vector<uint8_t> partial_bytes;
  if (cut) {
    const auto interrupted = interrupted_write ? Access::StopDuringAvatarAssetWrite(*store)
                                               : Access::StopAfterPublications(*store, cut);
    INFO(interrupted.error.message());
    REQUIRE(interrupted.error == std::errc::operation_canceled);
    REQUIRE(interrupted.intent_durable);
    CHECK_FALSE(interrupted.done_durable);
    if (interrupted_write) {
      const auto& receipt = interrupted.files.at(1).publication;
      CHECK(receipt.phase == filesystem::SnapshotPublicationPhase::kStageWrite);
      REQUIRE(receipt.stage_created);
      REQUIRE_FALSE(receipt.published);
      REQUIRE(receipt.staged_count > 0);
      REQUIRE(receipt.staged_count < bytes->size());
      partial_stage = fixture.volume->recovery()->root()->path() / receipt.stage;
      partial_bytes.assign(bytes->begin(), bytes->begin() + receipt.staged_count);
      CHECK(Read(partial_stage) == partial_bytes);
      CHECK_FALSE(std::filesystem::exists(physical / cache / receipt.stage));
      if (replaces_asset) CHECK(Read(physical / leaf) == old_asset);
    }
  }
  CHECK(std::filesystem::exists(physical / cache) == (cut >= 1));
  CHECK(std::filesystem::exists(physical / leaf) ==
        (cut == 3 || cut == 4 || replaces_asset));
  CHECK(fixture.HeaderBytes() == (cut == 4 ? *after : before));
  pending.reset();
  store.reset();
  live.reset();
  admission.reset();
  fixture.Restart();
  const auto rows = Store::Scan(*fixture.volume->intents(), error);
  REQUIRE_FALSE(error);
  REQUIRE(rows.size() == 1);
  CHECK(rows.front().format_version == 7);
  CHECK(rows.front().done_record_valid);
  CHECK(fixture.HeaderBytes() == *after);
  CHECK(Read(physical / leaf) == *bytes);
  if (interrupted_write) CHECK(Read(partial_stage) == partial_bytes);
  auto reopened = fixture.Load(error);
  REQUIRE(reopened);
  REQUIRE_FALSE(error);
  CHECK(reopened->original_legacy_header == fixture.legacy);
  fixture.CheckMembers();
}

TEST_CASE("Fresh profile CON epoch refuses changed complete membership and canceled prepared publication",
          "[console_owner][folder_con][fresh_con_epoch][recovery]") {
  EpochFixture f;std::error_code error;
  auto operation=f.Prepare(error);REQUIRE(operation);REQUIRE_FALSE(error);
  SECTION("a newly added member cannot disappear from its signed allocation epoch") {
    auto profile=f.volume->content()->Subroot(f.package,false,error);REQUIRE(profile);REQUIRE_FALSE(error);
    const std::array<uint8_t,3> extra{8,6,7};auto write=profile->WriteNewFile("new.member",extra);
    REQUIRE_FALSE(write.error);REQUIRE(write.bytes==extra.size());
    auto refused=operation->Commit();CHECK_FALSE(refused.published);
    CHECK(refused.error==std::errc::state_not_recoverable);
    CHECK(Read(f.content_path/f.package/"new.member")==std::vector<uint8_t>(extra.begin(),extra.end()));
  }
  SECTION("cancellation retains the actual old Header and prepared recovery artifacts") {
    std::atomic<bool> canceled{true};auto refused=operation->Commit(&canceled);
    CHECK(refused.error==std::errc::operation_canceled);CHECK_FALSE(refused.published);
    REQUIRE(refused.recovery_durable);CHECK(Read(f.volume->recovery()->root()->path()/refused.recovery)==f.legacy);
  }
  SECTION("a removed exact source cannot publish prepared Header or borrow another epoch") {
    f.volume->content()->Retire();auto refused=operation->Commit();
    CHECK_FALSE(refused.published);CHECK((refused.error==std::errc::no_such_device || refused.error==std::errc::operation_canceled));
  }
  SECTION("unpublished prepared bytes never become a recovered canonical epoch") {
    operation.reset();f.Restart();auto unavailable=f.Load(error);CHECK_FALSE(unavailable);
    CHECK(error==std::errc::bad_message);
  }
  CHECK(f.HeaderBytes()==f.legacy);f.CheckMembers();
}
TEST_CASE("Fresh profile CON epoch refuses foreign metadata unknown birth and corrupt persisted map without member loss",
          "[console_owner][folder_con][fresh_con_epoch][validation]") {
  EpochFixture f;std::error_code error;
  SECTION("complete metadata belongs to the exact existing profile and console") {
    f.metadata.profile_id=0x0009000000000018ull;
    auto refused=f.Prepare(error);CHECK_FALSE(refused);CHECK(error==std::errc::permission_denied);
    CHECK(f.HeaderBytes()==f.legacy);
  }
  SECTION("another registered source cannot borrow this profile member admission") {
    REQUIRE_FALSE(f.parent->Create("other-content",true));
    filesystem::ManagedVolumeAuthority::Options options;
    options.content=f.parent->Subroot("other-content",false,error);REQUIRE(options.content);REQUIRE_FALSE(error);
    options.source_id="fixture-other";options.device_id=2;options.state_parent_override=f.parent;
    auto other=filesystem::ManagedVolumeAuthority::Open(std::move(options));REQUIRE(other);REQUIRE_FALSE(other->error());
    auto refused=xam::FreshProfileConEpochTestAccess::Prepare(other,f.members,f.package,f.target,
      {reinterpret_cast<const uint8_t*>(&f.metadata),sizeof(f.metadata)},EpochFixture::kDeclared,*f.console->signing_identity(),error);
    CHECK_FALSE(refused);CHECK(error==std::errc::permission_denied);CHECK(f.HeaderBytes()==f.legacy);
  }
  SECTION("case-folded identity cannot take the place of the exact Header path") {
    const std::filesystem::path wrong_spelling =
        "0009000000000017/FFFE07D1/Headers/00010000/0009000000000017.header";
    auto refused = xam::FreshProfileConEpochTestAccess::Prepare(
        f.volume, f.members, f.package, wrong_spelling,
        {reinterpret_cast<const uint8_t*>(&f.metadata), sizeof(f.metadata)},
        EpochFixture::kDeclared, *f.console->signing_identity(), error);
    CHECK_FALSE(refused);
    CHECK(error == std::errc::state_not_recoverable);
    CHECK(f.HeaderBytes() == f.legacy);
  }
  SECTION("no historical host timestamp substitutes for an explicit valid creation declaration") {
    auto refused=xam::FreshProfileConEpochTestAccess::Prepare(f.volume,f.members,f.package,f.target,
      {reinterpret_cast<const uint8_t*>(&f.metadata),sizeof(f.metadata)},0,*f.console->signing_identity(),error);
    CHECK_FALSE(refused);CHECK(error==std::errc::operation_not_supported);CHECK(f.HeaderBytes()==f.legacy);
  }
  SECTION("restart rejects corrupted compact map and does not repair it with new defaults") {
    auto operation=f.Prepare(error);REQUIRE(operation);REQUIRE_FALSE(error);
    auto applied=operation->Commit();REQUIRE_FALSE(applied.error);REQUIRE(applied.durable);
    operation.reset();applied={};f.members.reset();f.volume.reset();
    auto corrupt=f.HeaderBytes();corrupt.back()^=0x80;
    {std::ofstream out(f.content_path/f.target,std::ios::binary|std::ios::trunc);
     out.write(reinterpret_cast<const char*>(corrupt.data()),corrupt.size());REQUIRE(out.good());}
    f.OpenVolume();f.Reserve();auto refused=f.Load(error);
    CHECK_FALSE(refused);CHECK(error==std::errc::bad_message);CHECK(f.HeaderBytes()==corrupt);
  }
  SECTION("recomputed opaque tail checksum cannot authenticate corrupted native table proof") {
    auto operation=f.Prepare(error);REQUIRE(operation);REQUIRE_FALSE(error);
    auto applied=operation->Commit();REQUIRE_FALSE(applied.error);REQUIRE(applied.durable);
    operation.reset();applied={};f.members.reset();f.volume.reset();
    auto corrupt=f.HeaderBytes();
    const std::array<uint8_t,8> marker{'S','T','F','S','P','F','0','1'};
    const auto proof=std::search(corrupt.begin()+0xA000,corrupt.end()-32,marker.begin(),marker.end());
    REQUIRE(proof!=corrupt.end()-32);REQUIRE((corrupt.end()-32)-proof>56);
    *(proof+56)^=0x80; // Actual carried native hash block, not member data.
    const auto digest=filesystem::content_mutation_wire::Digest(
        std::span<const uint8_t>(corrupt).subspan(0xA000,corrupt.size()-0xA000-32),error);
    REQUIRE_FALSE(error);std::copy(digest.begin(),digest.end(),corrupt.end()-32);
    {std::ofstream out(f.content_path/f.target,std::ios::binary|std::ios::trunc);
     out.write(reinterpret_cast<const char*>(corrupt.data()),corrupt.size());REQUIRE(out.good());}
    f.OpenVolume();f.Reserve();auto refused=f.Load(error);
    CHECK_FALSE(refused);CHECK(error==std::errc::bad_message);CHECK(f.HeaderBytes()==corrupt);
  }
  f.CheckMembers();
}


TEST_CASE("A live signed map refuses a journal describing different members",
          "[console_owner][folder_con][canonical_map_live_join][persistence]") {
  using Kind = filesystem::ProfileArtifactKind;
  using Action = filesystem::ProfileArtifactAction;
  using Store = filesystem::ProfilePublicationIntentStore;
  using Access = xam::FreshProfileConEpochTestAccess;
  EpochFixture fixture(true);
  std::error_code error;
  {
    auto initial = fixture.Prepare(error);
    REQUIRE(initial);
    REQUIRE_FALSE(error);
    const auto committed = initial->Commit();
    REQUIRE(committed.durable);
    REQUIRE_FALSE(committed.error);
  }
  const auto before = fixture.HeaderBytes();
  auto admission = fixture.AdmitHeader(error);
  REQUIRE(admission);
  auto live = fixture.Bind(admission, error);
  REQUIRE(live);
  auto expected_gpd = fixture.originals[1].bytes;
  expected_gpd.resize(0x2000, 0x65);
  REQUIRE_FALSE(filesystem::ValidateProfileGpdSnapshot(expected_gpd));
  const auto after = Access::StageGpdChange(*live, *admission,
      std::make_shared<const std::vector<uint8_t>>(expected_gpd),
      *fixture.console->signing_identity(), error);
  REQUIRE(after);
  REQUIRE_FALSE(error);

  auto wrong_gpd = expected_gpd;
  wrong_gpd.back() ^= 1;
  REQUIRE_FALSE(filesystem::ValidateProfileGpdSnapshot(wrong_gpd));
  auto action = Action::kReplace;
  SECTION("the journal carries different valid bytes of the same size") {}
  SECTION("the journal only observes the member that needs replacing") {
    action = Action::kObserve;
    wrong_gpd.clear();
  }
  std::filesystem::path journal;
  auto refused = Store::PrepareArtifacts(admission,
      {{Kind::kGpd, 0xFFFE07D1, action, wrong_gpd},
       {Kind::kPackageHeader, 0, Action::kReplace, *after}}, error, journal);
  REQUIRE_FALSE(refused);
  CHECK(error == std::errc::state_not_recoverable);
  CHECK(journal.empty());
  CHECK(Store::Scan(*fixture.volume->intents(), error).empty());
  REQUIRE_FALSE(error);
  CHECK(fixture.HeaderBytes() == before);
  fixture.CheckMembers();

  auto accepted = Store::PrepareArtifacts(admission,
      {{Kind::kGpd, 0xFFFE07D1, Action::kReplace, expected_gpd},
       {Kind::kPackageHeader, 0, Action::kReplace, *after}}, error, journal);
  REQUIRE(accepted);
  REQUIRE_FALSE(error);
  REQUIRE_FALSE(journal.empty());
  const auto done = accepted->Advance();
  REQUIRE_FALSE(done.error);
  REQUIRE(done.done_durable);
  REQUIRE(done.files.front().publication.current);
  const auto replaced_id = done.files.front().publication.current->info().file_id;
  auto& expected_id = fixture.original_ids.at(fixture.originals[1].relative);
  REQUIRE(replaced_id != expected_id);
  expected_id = replaced_id;
  accepted.reset();
  live.reset();
  admission.reset();
  fixture.originals[1].bytes = expected_gpd;
  fixture.Restart();
  auto reopened = fixture.Load(error);
  REQUIRE(reopened);
  REQUIRE_FALSE(error);
  CHECK(fixture.HeaderBytes() == *after);
  fixture.CheckMembers();
}

TEST_CASE("Reopen completes a signed profile map whose Header grows or shrinks",
          "[console_owner][folder_con][canonical_map_recovery][persistence]") {
  using ArtifactKind = filesystem::ProfileArtifactKind;
  using Action = filesystem::ProfileArtifactAction;
  using Store = filesystem::ProfilePublicationIntentStore;
  using Access = xam::FreshProfileConEpochTestAccess;
  size_t published = 0;
  bool foreign_asset = false;
  bool modify_after_recovery = false;
  SECTION("after the durable intent only") {}
  SECTION("after the GPD replacement") { published = 1; }
  SECTION("after both replacements but before Done") { published = 2; }
  SECTION("after an unlisted cache asset changes") { foreign_asset = true; }
  SECTION("after a cache asset changes between recovery preparation and advance") {
    foreign_asset = true;
    modify_after_recovery = true;
  }
  for (const bool grows : {true, false}) {
    CAPTURE(grows, published);
    EpochFixture f(true);
    std::error_code error;
    auto small = f.originals[1].bytes;
    auto large = small;
    // Retained XDBF slack is valid and crosses the STFS level-zero limit.
    large.resize(0xB0000, 0x26);
    REQUIRE_FALSE(filesystem::ValidateProfileGpdSnapshot(large));
    const auto& old_gpd = grows ? small : large;
    const auto& next_gpd = grows ? large : small;
    if (!grows) {
      f.members.reset();
      Write(f.content_path / f.package / f.originals[1].relative,
            {reinterpret_cast<const char*>(old_gpd.data()), old_gpd.size()});
      f.originals[1].bytes = old_gpd;
      f.Reserve();
    }
    const auto cache_file = f.content_path / f.package / "AvatarAssets/stock";
    if (foreign_asset) {
      f.members.reset();
      REQUIRE(std::filesystem::create_directory(cache_file.parent_path()));
      Write(cache_file, "native asset");
      f.Reserve();
    }
    {
      auto initial = f.Prepare(error);
      REQUIRE(initial); REQUIRE_FALSE(error);
      const auto committed = initial->Commit();
      REQUIRE(committed.durable); REQUIRE_FALSE(committed.error);
    }
    const auto before_header = f.HeaderBytes();
    auto admission = f.AdmitHeader(error);
    REQUIRE(admission); REQUIRE_FALSE(error);
    auto live = f.Bind(admission, error);
    REQUIRE(live); REQUIRE_FALSE(error);
    auto after_header = Access::StageGpdChange(*live, *admission,
        std::make_shared<const std::vector<uint8_t>>(next_gpd),
        *f.console->signing_identity(), error);
    REQUIRE(after_header); REQUIRE_FALSE(error);
    REQUIRE((grows ? after_header->size() > before_header.size() :
                     after_header->size() < before_header.size()));

    std::filesystem::path journal;
    auto store = Store::PrepareArtifacts(admission,
        {{ArtifactKind::kGpd, 0xFFFE07D1, Action::kReplace, next_gpd},
         {ArtifactKind::kPackageHeader, 0, Action::kReplace, *after_header}}, error, journal);
    REQUIRE(store); REQUIRE_FALSE(error); REQUIRE_FALSE(journal.empty());
    const auto before_restart = Store::Scan(*f.volume->intents(), error);
    REQUIRE_FALSE(error); REQUIRE(before_restart.size() == 1);
    CHECK(before_restart.front().format_version == 6);
    CHECK_FALSE(before_restart.front().done_record_valid);
    if (published) {
      const auto partial = Access::StopAfterPublications(*store, published);
      REQUIRE(partial.error == std::errc::operation_canceled);
      REQUIRE(partial.intent_durable); REQUIRE_FALSE(partial.done_durable);
      REQUIRE(partial.files[published - 1].publication.durable);
    }
    store.reset(); live.reset(); admission.reset();
    CHECK(f.HeaderBytes() == (published == 2 ? *after_header : before_header));
    CHECK(Read(f.content_path / f.package / f.originals[1].relative) ==
          (published ? next_gpd : old_gpd));

    if (foreign_asset) {
      f.members.reset();
      if (modify_after_recovery) {
        auto profile = f.volume->content()->Subroot(f.package, false, error);
        REQUIRE(profile); REQUIRE_FALSE(error);
        auto recovery = Store::Recover(f.volume->intents(), f.volume->recovery(),
            journal, f.Binding(), profile, error, f.volume->mutations());
        REQUIRE(recovery); REQUIRE_FALSE(error);
        Write(cache_file, "edited asset");
        const auto refused = recovery->Advance();
        CHECK(refused.error == std::errc::state_not_recoverable);
        CHECK_FALSE(refused.done_durable);
      } else {
        f.volume.reset();
        Write(cache_file, "edited asset");
        f.OpenVolume(std::make_error_code(std::errc::bad_message));
      }
      CHECK(f.HeaderBytes() == before_header);
      CHECK(Read(f.content_path / f.package / f.originals[1].relative) == old_gpd);
      const auto bytes = Read(cache_file);
      CHECK(std::string(bytes.begin(), bytes.end()) == "edited asset");
      f.volume.reset();
      Write(cache_file, "native asset");
    }
    f.original_ids.erase(f.originals[1].relative);
    f.originals[1].bytes = next_gpd;
    f.Restart();
    const auto after_restart = Store::Scan(*f.volume->intents(), error);
    REQUIRE_FALSE(error); REQUIRE(after_restart.size() == 1);
    CHECK(after_restart.front().done_record_valid);
    CHECK(f.HeaderBytes() == *after_header);
    auto reopened = f.Load(error);
    REQUIRE(reopened); REQUIRE_FALSE(error);
    CHECK(reopened->original_legacy_header == f.legacy);
    f.CheckMembers();
  }
}

TEST_CASE("A live canonical profile epoch reuses its exact issued Header and keeps old immutable bytes through source loss",
          "[console_owner][folder_con][canonical_live_epoch][persistence]") {
  EpochFixture f(true);std::error_code error;
  auto operation=f.Prepare(error);REQUIRE(operation);REQUIRE_FALSE(error);
  auto committed=operation->Commit();REQUIRE_FALSE(committed.error);REQUIRE(committed.durable);
  operation.reset();committed={};
  const auto canonical=f.HeaderBytes();
  auto admission=f.AdmitHeader(error);REQUIRE(admission);REQUIRE_FALSE(error);
  const auto* expected=admission->header()->expected().get();
  auto live=f.Bind(admission,error);REQUIRE(live);REQUIRE_FALSE(error);
  CHECK(live->header_before().get()==expected);
  CHECK(live->facts().original_legacy_header==f.legacy);
  CHECK(live->facts().declared_creation==EpochFixture::kDeclared);
  const auto immutable=live->facts().logical;REQUIRE(immutable);
  const std::vector<uint8_t> old_blocks(immutable->block_image().begin(),immutable->block_image().end());
  for(const auto& row:live->facts().metadata) {CHECK(row.create_date==0x5821);CHECK(row.create_time==0);}
  {auto batch=live->Validate(error);REQUIRE(batch);REQUIRE_FALSE(error);}
  // The handle retains the actual outer PIS/CM admission, not only raw bytes.
  std::weak_ptr<filesystem::ProfileArtifactAdmission> lifetime=admission;
  admission.reset();CHECK_FALSE(lifetime.expired());
  SECTION("the real joined batch retains Header and PIS until after guard release") {
    auto batch=live->Validate(error);REQUIRE(batch);REQUIRE_FALSE(error);
    CHECK(batch->batch().root()==f.members->base());
    live.reset();CHECK_FALSE(lifetime.expired());
    batch.reset();CHECK(lifetime.expired());
    CHECK(std::vector<uint8_t>(immutable->block_image().begin(),immutable->block_image().end())==old_blocks);
  }
  SECTION("a real global critical region cannot enter physical currentness IO") {
    const auto global=global_critical_region::AcquireDirect();
    CHECK_FALSE(live->Validate(error));CHECK(error==std::errc::operation_would_block);
  }
  SECTION("source loss closes currentness without invalidating owned logical reads") {
    f.volume->content()->Retire();CHECK_FALSE(live->Validate(error));REQUIRE(error);
    CHECK(std::vector<uint8_t>(immutable->block_image().begin(),immutable->block_image().end())==old_blocks);
  }
  SECTION("an additional unrecorded member cannot be omitted from currentness") {
    const auto path=f.content_path/f.package/"later.member";
    {std::ofstream out(path,std::ios::binary);out.put('x');REQUIRE(out.good());}
    CHECK_FALSE(live->Validate(error));CHECK(error==std::errc::state_not_recoverable);
    CHECK(std::vector<uint8_t>(immutable->block_image().begin(),immutable->block_image().end())==old_blocks);
  }
  SECTION("actual member continuation closes the old epoch without killing retained bytes") {
    const auto held=lifetime.lock();REQUIRE(held);
    auto before=held->header()->CaptureMemberSnapshot(error);REQUIRE(before);REQUIRE_FALSE(error);
    const auto& expected=held->expected();
    const auto gpd=std::find_if(expected.begin(),expected.end(),[](const auto& row) {
      return row.kind==filesystem::ProfileArtifactKind::kGpd;
    });
    REQUIRE(gpd!=expected.end());REQUIRE(gpd->token);
    // A genuine same-set, same-byte CAS still owns an actual backup, rename,
    // durability barrier and current token. An empty/equal recapture cannot
    // authorize continuation. This storage fixture grants no native success.
    const auto publication=held->members()->Publish(*f.volume->recovery(),
        gpd->token,gpd->token->bytes());
    REQUIRE_FALSE(publication.error);REQUIRE(publication.published);
    REQUIRE(publication.durable);REQUIRE(publication.current);
    const std::array<std::shared_ptr<const filesystem::HostStorageSnapshotToken>,1>
        current{publication.current};
    auto continuation=held->members()->PrepareContinuation(*before,current,error);
    REQUIRE(continuation);REQUIRE_FALSE(error);
    f.members=continuation->successor();
    REQUIRE(continuation->Apply());continuation->ReleaseLocksAfterApply();
    CHECK_FALSE(live->Validate(error));CHECK(error==std::errc::operation_canceled);
    CHECK(std::vector<uint8_t>(immutable->block_image().begin(),immutable->block_image().end())==old_blocks);
    // This is the real member-set primitive only. The still-old Header/PIS
    // owner is NOT retargeted and no whole native flush is completed here.
  }
  SECTION("restart rebuilds from the same signed persisted FAT provenance") {
    live.reset();CHECK(lifetime.expired());f.Restart();
    auto next=f.AdmitHeader(error);REQUIRE(next);REQUIRE_FALSE(error);
    auto rebound=f.Bind(next,error);REQUIRE(rebound);REQUIRE_FALSE(error);
    CHECK(rebound->facts().logical->descriptor()==immutable->descriptor());
    CHECK(rebound->facts().metadata.size()==f.originals.size());
    CHECK(rebound->facts().declared_creation==EpochFixture::kDeclared);
  }
  CHECK(f.HeaderBytes()==canonical);f.CheckMembers();
}
TEST_CASE("A live canonical epoch refuses a foreign admission and real changed Header or member before issuing authority",
          "[console_owner][folder_con][canonical_live_epoch][validation]") {
  EpochFixture f(true);std::error_code error;
  auto operation=f.Prepare(error);REQUIRE(operation);REQUIRE_FALSE(error);
  auto committed=operation->Commit();REQUIRE_FALSE(committed.error);REQUIRE(committed.durable);
  operation.reset();committed={};auto admission=f.AdmitHeader(error);REQUIRE(admission);REQUIRE_FALSE(error);
  const auto canonical=f.HeaderBytes();
  SECTION("another publication set cannot be substituted for this Header") {
    auto other=f.volume->content()->Subroot(f.package,false,error);REQUIRE(other);REQUIRE_FALSE(error);
    auto token=other->CaptureSnapshot("unknown.member",4096,error);REQUIRE(token);REQUIRE_FALSE(error);
    auto other_set=filesystem::SnapshotPublicationSet::Reserve(other,{token},error);
    REQUIRE(other_set);REQUIRE_FALSE(error);
    auto refused=xam::FreshProfileConEpochTestAccess::Bind(f.volume,other_set,f.package,admission,
        f.console->signing_identity()->certificate(),error);
    CHECK_FALSE(refused);CHECK(error==std::errc::permission_denied);
    other_set.reset();token.reset();other.reset();
    REQUIRE(f.Bind(admission,error));REQUIRE_FALSE(error);
  }
  SECTION("a real Header replacement invalidates the exact retained token") {
    auto live=f.Bind(admission,error);REQUIRE(live);REQUIRE_FALSE(error);
    // Deliberately external uncooperative replacement simulates source damage;
    // equality of bytes cannot replace the already-issued file identity.
    const auto alternate=f.content_path/f.target.parent_path()/"foreign.header";
    {std::ofstream out(alternate,std::ios::binary);out.write(reinterpret_cast<const char*>(canonical.data()),canonical.size());REQUIRE(out.good());}
    std::filesystem::rename(alternate,f.content_path/f.target);
    CHECK_FALSE(live->Validate(error));REQUIRE(error);
    CHECK_FALSE(f.Bind(admission,error));REQUIRE(error);
  }
  SECTION("a real member edit is not normalized into a fresh map") {
    auto bytes=f.originals[2].bytes;bytes.back()^=0x80;
    {std::ofstream out(f.content_path/f.package/"unknown.member",std::ios::binary|std::ios::trunc);
     out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());REQUIRE(out.good());}
    CHECK_FALSE(f.Bind(admission,error));REQUIRE(error);
    CHECK(f.HeaderBytes()==canonical);
  }
}

#elif !XE_PLATFORM_MAC
TEST_CASE("Console owner records unsupported protection without creating data",
          "[console_owner]") {
  auto owner = ConsoleDataOwner::Open({});
  REQUIRE(owner->error() == std::errc::operation_not_supported);
  REQUIRE_FALSE(owner->private_root());
  REQUIRE_FALSE(owner->settings());
  WARN("UNVERIFIED: console authority mount protection on this platform");
}
#endif
} // namespace xe::kernel::test
