/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia contributors. All rights reserved.                    *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include <array>
#include <set>
#include <string>
#include <string_view>

#include "third_party/catch/include/catch.hpp"
#include "xenia/kernel/guest_runtime_plan.h"
#include "xenia/kernel/native_system_content.h"
#include "xenia/kernel/native_system_ui_public_calls.h"

namespace xe::kernel::test {
namespace {
ValidatedGuestRuntimePlan ContentPlan() {
  ValidatedGuestRuntimePlan plan;
  for (const auto& profile : NativeSystemContentProfiles()) {
    GuestRuntime::Function function;
    function.identity = profile.identity;
    function.address = profile.address;
    function.arguments.resize(profile.argument_count);
    function.return_kind = profile.returns_void
                               ? GuestRuntime::ReturnKind::kVoid
                               : GuestRuntime::ReturnKind::kHResult;
    plan.catalog.emplace(function.identity, function);
    auto& contract = plan.contracts[function.identity];
    contract.caller = ValidatedGuestRuntimePlan::CallerPolicy::kSystemTaskOnly;
    contract.result = profile.returns_void
                          ? ValidatedGuestRuntimePlan::ResultPolicy::kVoid
                          : ValidatedGuestRuntimePlan::ResultPolicy::kHResult;
  }
  return plan;
}

TEST_CASE(
    "Native content extension rejects partial or changed execution contracts",
    "[kernel][native_system_content]") {
  using F = NativeSystemContentPlanFamily;
  CHECK(CheckNativeSystemContentPlanFamily({}) == F::kAbsent);
  auto plan = ContentPlan();
  REQUIRE(CheckNativeSystemContentPlanFamily(plan) == F::kComplete);
  const std::string attach = "native-system-content-source-attach";
  SECTION("A legacy Guide plan has no content permission") {
    plan.catalog.clear();
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kAbsent);
  }
  SECTION("Partial content families cannot silently become legacy Guide") {
    plan.catalog.erase(attach);
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("An ordinary SYSTEM caller is not an actual native Task") {
    plan.contracts.at(attach).caller =
        ValidatedGuestRuntimePlan::CallerPolicy::kSystemOnly;
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("Original TITLE callers cannot initialize system sources") {
    plan.contracts.at(attach).caller =
        ValidatedGuestRuntimePlan::CallerPolicy::kOriginalTitleOrSystem;
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("A fixed source constant cannot replace actual source observation") {
    plan.catalog.at(attach).arguments[0] = 1;
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("HRESULT failure must not be accepted as any return") {
    plan.contracts.at(attach).result =
        ValidatedGuestRuntimePlan::ResultPolicy::kAny;
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("The prototype must match the parser's HRESULT return kind") {
    plan.catalog.at(attach).return_kind = GuestRuntime::ReturnKind::kUInt32;
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("Deferred source calls cannot become heap initializers") {
    plan.plan.phases.push_back({"bad-initializer", {plan.catalog.at(attach)}});
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
  SECTION("Unknown additions do not acquire native source authority") {
    auto function = plan.catalog.at(attach);
    function.identity = "native-system-content-pretend-ready";
    plan.catalog.emplace(function.identity, function);
    CHECK(CheckNativeSystemContentPlanFamily(plan) == F::kInvalid);
  }
}

TEST_CASE("Zeroed native manager memory is not a constructed package service",
          "[kernel][native_system_content]") {
  NativeSystemContentManagerData data;
  CHECK_FALSE(data.PristineConstructor());
  data.list_links = {0x81AAC1D4, 0x81AAC1D4, 0x81AAC1DC, 0x81AAC1DC};
  REQUIRE(data.PristineConstructor());
  data.sources[0] = {0, 1, 1, 0};
  CHECK_FALSE(data.PristineConstructor());
  REQUIRE(data.HasBuiltinSource(1));
  SECTION("A duplicate device does not prove one attachment") {
    data.sources[1] = data.sources[0];
    CHECK_FALSE(data.HasBuiltinSource(1));
  }
  SECTION("Removable and builtin source contracts are distinct") {
    data.sources[0].type = 2;
    CHECK_FALSE(data.HasBuiltinSource(1));
  }
  SECTION("A path override cannot masquerade as the fixed builtin root") {
    data.sources[0].path = 0x90010000;
    CHECK_FALSE(data.HasBuiltinSource(1));
  }
  SECTION("Extended partition files are a separate source family") {
    data.sources[0].extended_file = 1;
    CHECK_FALSE(data.HasBuiltinSource(1));
  }
}

TEST_CASE("Native index output must stay inside readonly system content",
          "[kernel][native_system_content]") {
  constexpr std::string_view prefix =
      "\\Device\\Harddisk0\\SystemExtPartition\\Content\\";
  constexpr std::string_view relative =
      "0000000000000000\\FFFE07DF\\00008000\\FFFE07DF00000002";
  const auto path = std::string(prefix) + std::string(relative);
  REQUIRE(NativeSystemContentRelativePackagePath(path));
  CHECK(*NativeSystemContentRelativePackagePath(path) ==
        "0000000000000000/FFFE07DF/00008000/FFFE07DF00000002");
  CHECK(NativeSystemContentRelativePackagePath(
      "\\device\\harddisk0\\systemextpartition\\content\\0000000000000000\\fffe"
      "07df\\00008000\\fffe07df00000002"));
  for (const auto& invalid :
       {"\\Device\\Harddisk0\\Partition1\\Content\\" + std::string(relative),
        std::string(prefix) + "..\\" + std::string(relative),
        std::string(prefix) + std::string(relative) + "\\extra",
        std::string(prefix) +
            "0000000000000001\\FFFE07DF\\00008000\\FFFE07DF00000002",
        std::string(prefix) + "0000000000000000\\FFFE07DF\\00008000\\..",
        std::string(prefix) +
            "0000000000000000/FFFE07DF/00008000/FFFE07DF00000002",
        std::string(prefix) +
            "0000000000000000\\FFFE07DF\\00008000\\FFFE07DF00000002:stream"}) {
    CAPTURE(invalid);
    CHECK_FALSE(NativeSystemContentRelativePackagePath(invalid));
  }
}

TEST_CASE("Native storage readiness needs its real initialized ownership",
          "[kernel][native_system_content]") {
  NativeSystemStorageData data;
  REQUIRE_FALSE(data.Pristine());
  REQUIRE_FALSE(data.FormattedBuiltinHdd());
  data.table_zero = true;
  data.next_device = 1;
  data.work_event = {0x01000000, 0, 0x81A81350, 0x81A81350};
  data.acknowledgement = {0, 1, 0x81A81360, 0x81A81360};
  REQUIRE(data.Pristine());
  SECTION("A previous owned task cannot be silently initialized twice") {
    data.worker_task = 0x40000101;
    REQUIRE_FALSE(data.Pristine());
  }
  SECTION("Zero is not the native initial device-ID sequence") {
    data.next_device = 0;
    REQUIRE_FALSE(data.Pristine());
  }
  SECTION("A formatted slot is a separate observation from zeroed storage") {
    data.table_zero = false;
    data.volumes[0] = {"\\Device\\Harddisk0\\Partition1\\", 1, 1, 3};
    REQUIRE_FALSE(data.Pristine());
    REQUIRE(data.FormattedBuiltinHdd() == 1);
    data.volumes[1] = data.volumes[0];
    REQUIRE_FALSE(data.FormattedBuiltinHdd());
  }
  SECTION("An unformatted native device cannot satisfy source readiness") {
    data.volumes[0] = {"\\Device\\Harddisk0\\Partition1\\", 1, 1, 4};
    REQUIRE_FALSE(data.FormattedBuiltinHdd());
  }
}

TEST_CASE("Avatar catalog documents prerequisites without enabling its routes",
          "[kernel][native_system_content][native_avatar_catalog]") {
  std::set<uint16_t> ordinals;
  std::set<uint16_t> avatar_ordinals;
  size_t notifications = 0;
  size_t managed_io = 0;
  size_t package_manager = 0;
  size_t profile_creation = 0;
  size_t profile_sync = 0;
  size_t profile_account = 0;
  size_t request_workspace = 0;
  for (const auto& profile : NativeSystemUiPublicProfiles()) {
    REQUIRE(ordinals.insert(uint16_t(profile.call)).second);
    if (profile.family == NativeSystemPublicFamily::kUiInput) {
      CHECK(NativeSystemPublicFamilyRouteEnabled(profile.family));
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kPackageManager) {
      ++package_manager;
      CHECK(profile.call == NativeSystemUiPublicCall::kGetPackageExperienceMode);
      CHECK(NativeSystemPublicFamilyRouteEnabled(profile.family));
      CHECK(profile.argument_count == 1);
      CHECK(profile.uint64_register_mask == 0);
      CHECK(profile.prerequisites == (kOwnedSystemRuntime | kNativeTaskTransport |
                                     kSystemContentIndexAndOpen));
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kProfileCreation) {
      ++profile_creation;
      CHECK(NativeSystemPublicFamilyRouteEnabled(profile.family));
      CHECK(profile.prerequisites == (kOwnedSystemRuntime | kNativeTaskTransport |
                                     kPersistentProfileProvider));
      if (profile.call == NativeSystemUiPublicCall::kProfileCreate) {
        CHECK(profile.argument_count == 8);
        CHECK(profile.uint64_register_mask == (1u << 2));
      } else {
        CHECK(profile.call == NativeSystemUiPublicCall::kProfileCreationStatus);
        CHECK(profile.argument_count == 2);
        CHECK(profile.uint64_register_mask == 0);
      }
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kProfileSync) {
      ++profile_sync;
      CHECK(profile.call == NativeSystemUiPublicCall::kProfileSync);
      CHECK(profile.address == 0x816B1A20);
      CHECK(profile.code_size == 124);
      CHECK(profile.argument_count == 2);
      CHECK(profile.uint64_register_mask == 0);
      CHECK(NativeSystemPublicFamilyRouteEnabled(profile.family));
      CHECK(profile.prerequisites == (kOwnedSystemRuntime | kNativeTaskTransport |
                                     kPersistentProfileProvider));
      const std::array<uint64_t, 2> synchronous{0x8000000A, 0};
      const std::array<uint64_t, 2> overlapped{1, 0x80100000};
      const std::array<uint64_t, 2> invalid{1, 0x180100000};
      CHECK(NativeSystemUiPublicArgumentsValid(profile.call, synchronous));
      CHECK(NativeSystemUiPublicArgumentsValid(profile.call, overlapped));
      CHECK_FALSE(NativeSystemUiPublicArgumentsValid(profile.call, invalid));
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kProfileAccount) {
      ++profile_account;
      CHECK(profile.call == NativeSystemUiPublicCall::kProfileLoadAccount);
      CHECK(profile.ExportAddress() == 0x816DB020);
      CHECK(profile.code_size == 0x58);
      CHECK(profile.uint64_register_mask == (1u << 1));
      REQUIRE(NativeSystemPublicFamilyRouteEnabled(profile.family));
      const std::array<uint64_t, 3> hdd{1, 0xE000000000000123, 0x70001004};
      CHECK(NativeSystemUiPublicArgumentsValid(profile.call, hdd));
      auto invalid = hdd;
      invalid[2] = 0x170001004;
      CHECK_FALSE(NativeSystemUiPublicArgumentsValid(profile.call, invalid));
      invalid[2] = 0x70001002;
      CHECK_FALSE(NativeSystemUiPublicArgumentsValid(profile.call, invalid));
      invalid[2] = hdd[2];
      invalid[0] = 0x100000003;
      CHECK_FALSE(NativeSystemUiPublicArgumentsValid(profile.call, invalid));
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kImageCodec) {
      CHECK((profile.call == NativeSystemUiPublicCall::kPngDecode ||
             profile.call == NativeSystemUiPublicCall::kPngEncodeEx));
      CHECK(profile.prerequisites == (kOwnedSystemRuntime | kNativeTaskTransport));
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kRequestWorkspace) {
      ++request_workspace;
      CHECK(profile.call == NativeSystemUiPublicCall::kSizeRequestWorkspace);
      CHECK(profile.prerequisites == kOwnedSystemRuntime);
      continue;
    }
    CHECK_FALSE(NativeSystemPublicFamilyRouteEnabled(profile.family));
    CHECK(profile.prerequisites & kOwnedSystemRuntime);
    if (profile.family == NativeSystemPublicFamily::kNotifications) {
      ++notifications;
      const uint8_t expected_mask =
          profile.call == NativeSystemUiPublicCall::kNotifyQueue ? 0x14 :
          profile.call == NativeSystemUiPublicCall::kNotifyQueueEx ? 0x84 : 0;
      CHECK(profile.uint64_register_mask == expected_mask);
      CHECK(profile.prerequisites & kNativeNonmodalPresentation);
      CHECK(profile.prerequisites & kNativeNotificationCue);
      CHECK(profile.prerequisites & kNativeNotificationPreferences);
      CHECK(profile.prerequisites & kCurrentLocalUserProvider);
      continue;
    }
    if (profile.family == NativeSystemPublicFamily::kManagedFormatIo) {
      ++managed_io;
      CHECK(profile.prerequisites & kNativeTaskTransport);
      CHECK(profile.uint64_register_mask == 0);
      continue;
    }
    avatar_ordinals.insert(uint16_t(profile.call));
    CHECK(profile.uint64_register_mask == 0);
  }
  const std::set<uint16_t> expected_avatar_ordinals = {
      0x5DC, 0x5DD, 0x5DE, 0x5E0, 0x5E1, 0x5E2, 0x5E4, 0x5E7,
      0x5EB, 0x5EE, 0x5EF, 0x5F1, 0x5F3, 0x5F5, 0x6A4, 0x7DB};
  CHECK(avatar_ordinals == expected_avatar_ordinals);
  CHECK(managed_io == 2);
  CHECK(package_manager == 1);
  CHECK(profile_creation == 2);
  CHECK(profile_sync == 1);
  CHECK(profile_account == 1);
  CHECK(request_workspace == 1);
  CHECK(notifications == 6);

  struct AvatarAssetImport {
    NativeSystemUiPublicCall call;
    uint16_t ordinal;
    std::string_view identity;
    uint32_t address;
  };
  // XamAvatarGetAssetIcon and XamAvatarGetAssetBinary are actual 17559
  // AvatarEditor imports. The catalog records only their dormant contracts.
  constexpr std::array asset_imports{
      AvatarAssetImport{NativeSystemUiPublicCall::kAvatarGetAssetIcon, 0x5F3,
                        "native-public-avatar-get-asset-icon", 0x81674C18},
      AvatarAssetImport{NativeSystemUiPublicCall::kAvatarGetAssetBinary, 0x5F5,
                        "native-public-avatar-get-asset-binary", 0x81674B70}};
  constexpr uint32_t kAssetPrerequisites =
      kOwnedSystemRuntime | kNativeTaskTransport | kNativeAvatarEngineReady;
  for (const auto& asset : asset_imports) {
    CAPTURE(asset.ordinal);
    const auto* profile = NativeSystemUiPublicProfile(
        static_cast<NativeSystemUiPublicCall>(asset.ordinal));
    REQUIRE(profile);
    CHECK(profile->call == asset.call);
    CHECK(profile->identity == asset.identity);
    CHECK(profile->address == asset.address);
    CHECK(profile->argument_count == 5);
    CHECK(profile->family == NativeSystemPublicFamily::kAvatarEngine);
    CHECK(profile->prerequisites == kAssetPrerequisites);
    CHECK_FALSE(NativeSystemPublicFamilyRouteEnabled(profile->family));
  }
  const auto* init =
      NativeSystemUiPublicProfile(NativeSystemUiPublicCall::kAvatarInitialize);
  REQUIRE(init);
  CHECK(init->prerequisites & kSystemContentIndexAndOpen);
  const auto* signed_out = NativeSystemUiPublicProfile(
      NativeSystemUiPublicCall::kAvatarGetMetadataSignedOutProfile);
  REQUIRE(signed_out);
  CHECK(signed_out->family == NativeSystemPublicFamily::kAvatarProfiles);
  CHECK(signed_out->prerequisites & kPersistentProfileProvider);
  CHECK_FALSE(signed_out->prerequisites & kNativeAvatarEngineReady);
}

TEST_CASE("Native workspace sizing uses the synchronous XLIVEBASE message body",
          "[kernel][native_system_content]") {
  const auto call = NativeSystemUiPublicCall::kSizeRequestWorkspace;
  const auto* profile = NativeSystemUiPublicProfile(call);
  REQUIRE(profile);
  CHECK(profile->address == 0x818E1828);
  CHECK(profile->ExportAddress() == 0x816A2F88);
  CHECK(NativeSystemPublicFamilyRouteEnabled(profile->family));
  CHECK(NativeSystemUiPublicArgumentsValid(call,
                                          std::array<uint64_t, 2>{0, 0x1000}));
  for (const auto& invalid : {std::array<uint64_t, 2>{1, 0x1000},
                             std::array<uint64_t, 2>{0, 0},
                             std::array<uint64_t, 2>{0, 0x1001},
                             std::array<uint64_t, 2>{0, 0xFFFFFFF0}}) {
    CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, invalid));
  }
}

TEST_CASE("Native workspace stack follows fields and nested lists",
          "[kernel][native_system_content]") {
  const std::string long_name(798, 'a');
  const auto large_field = long_name + "{t:str,offset:0,size:8,loc:body}";
  CHECK(NativeRequestWorkspaceVariableStackBytes(large_field, std::nullopt) ==
        192);
  CHECK(NativeRequestWorkspaceVariableStackBytes(std::nullopt, std::nullopt) ==
        0);
  CHECK(NativeRequestWorkspaceVariableStackBytes("", std::nullopt) == 96);

  constexpr std::string_view request = "a{t:uint},b{t:str},c{t:str},d{t:uint}";
  constexpr std::string_view response = "a{t:item}[b{t:item}[c{t:str}]]";
  // The larger object area stays allocated while the deeper response parses.
  CHECK(NativeRequestWorkspaceVariableStackBytes(request, response) ==
        464 + 2 * 0x2E0);
  for (std::string_view invalid : {"missing-fields", "a{t:str", "a{t:str}]",
                                  "a{t:item}[b{t:str}"}) {
    CHECK_FALSE(
        NativeRequestWorkspaceVariableStackBytes(std::nullopt, invalid));
  }
}

TEST_CASE("Native PNG decode admits the stock synchronous linear buffer ABI",
          "[kernel][native_system_content][native_png]") {
  constexpr auto call = NativeSystemUiPublicCall::kPngDecode;
  const auto* profile = NativeSystemUiPublicProfile(call);
  REQUIRE(profile);
  CHECK(profile->address == 0x816B11C0);
  CHECK(NativeSystemPublicFamilyRouteEnabled(profile->family));
  const std::array<uint64_t, 7> request{0x10000, 112, 0x20000, 0x4000, 0, 0, 0};
  REQUIRE(NativeSystemUiPublicArgumentsValid(call, request));
  for (size_t index = 0; index != 4; ++index) {
    auto missing = request;
    missing[index] = 0;
    CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, missing));
  }
  for (size_t index = 4; index != request.size(); ++index) {
    auto unowned = request;
    unowned[index] = 0x30000;
    CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, unowned));
  }
  auto wrapped = request;
  wrapped[2] = 0xFFFFFFFE;
  CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, wrapped));
  wrapped[2] = 0x100000000;
  CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, wrapped));
}

TEST_CASE("Native PNG encode bounds padded input rows and its count pointer",
          "[kernel][native_system_content][native_png]") {
  constexpr auto call = NativeSystemUiPublicCall::kPngEncodeEx;
  const auto* profile = NativeSystemUiPublicProfile(call);
  REQUIRE(profile);
  CHECK(profile->address == 0x816B1140);
  CHECK(NativePngEncodeInputBytes(64, 2, 272) == 528);
  CHECK_FALSE(NativePngEncodeInputBytes(64, 2, 252));
  CHECK_FALSE(NativePngEncodeInputBytes(0xFFFFFFFF, 2, 0xFFFFFFFF));
  CHECK_FALSE(NativePngEncodeInputBytes(64, 0xFFFFFFFF, 272));
  std::array<uint64_t, 8> request{0x10000, 64, 64, 256, 0x20000, 0x30000, 0, 0};
  CHECK(NativeSystemUiPublicArgumentsValid(call, request));
  request[6] = 1;
  CHECK(NativeSystemUiPublicArgumentsValid(call, request));
  request[7] = 0x40000;
  CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, request));
  request[7] = 0;
  request[5] += 2;
  CHECK_FALSE(NativeSystemUiPublicArgumentsValid(call, request));
}
}  // namespace
}  // namespace xe::kernel::test
