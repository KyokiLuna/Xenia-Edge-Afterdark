/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/legacy_title_update_name.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::kernel::xam {
namespace {

TEST_CASE("Legacy title update names carry distinct key and revision fields",
          "[kernel][content][title_update][legacy_cache]") {
  struct Example {
    std::string_view name;
    uint32_t title_id;
    uint32_t base_version;
    uint32_t media_selector;
    uint64_t revision;
  };
  constexpr Example kExamples[] = {
      {"TU_16L62K7_0000008000000.0000000000182", 0x4D530A87, 0x00000002, 0,
       0x00000502},
      {"TU_16L626M_000000C000000.00000000000O3", 0x4D5308D6, 0x00000003, 0,
       0x00000303},
      {"TU_1C422AU_0000104000000.00000000000G1", 0x5841095E, 0x00000101, 0,
       0x00000201},
      {"TU_1C4S1UH_200000C000000.0000000G000G3", 0x584E07D1, 0x20000003, 0,
       0x20000203},
      {"tu_1c4s1uh_200000c7dqrqf.0000000g000g3", 0x584E07D1, 0x20000003,
       0x0EDD6F4F, 0x20000203},
      {"TU_3VVVVVV_FVVVVVVVVVVVV.FVVVVVVVVVVVV", UINT32_MAX, UINT32_MAX,
       UINT32_MAX, UINT64_MAX},
  };
  for (const auto& example : kExamples) {
    CAPTURE(example.name);
    const auto name = LegacyTitleUpdateName::Parse(example.name);
    REQUIRE(name);
    CHECK(name->title_id == example.title_id);
    CHECK(name->base_version() == example.base_version);
    CHECK(name->media_selector() == example.media_selector);
    CHECK(name->revision == example.revision);
  }
}

TEST_CASE("Legacy title update names refuse ambiguous or overflowing fields",
          "[kernel][content][title_update][legacy_cache]") {
  constexpr std::string_view kMalformed[] = {
      "tu20000003_0edd6f4f",
      "TU_0000000_200000C000000.0000000G000G3",
      "TU_4000000_200000C000000.0000000G000G3",
      "TU_1C4S1UH_G00000C000000.0000000G000G3",
      "TU_1C4S1UH_200000C000000.G000000G000G3",
      "TU_1C4S1UH_200000C000000.0000000W000G3",
      "TU_1C4S1UH_200000C000000_0000000G000G3",
      "TU_1C4S1UH_200000C000000.0000000G000G3.tmp",
      "TU_1C4S1UH/200000C000000.0000000G000G3",
  };
  for (const auto name : kMalformed) {
    CAPTURE(name);
    CHECK_FALSE(LegacyTitleUpdateName::Parse(name));
  }
}

TEST_CASE("Legacy cache wildcard and package Media ID have separate roles",
          "[kernel][content][title_update][legacy_cache]") {
  constexpr uint32_t kTitleId = 0x584E07D1;
  constexpr uint32_t kMediaId = 0x0EDD6F4F;
  constexpr uint32_t kBaseVersion = 0x20000003;
  const auto wildcard =
      LegacyTitleUpdateName::Parse("TU_1C4S1UH_200000C000000.0000000G000G3");
  const auto specific =
      LegacyTitleUpdateName::Parse("TU_1C4S1UH_200000C7DQRQF.0000000G000G3");
  REQUIRE(wildcard);
  REQUIRE(specific);
  CHECK(wildcard->MatchesContainer(kTitleId, kMediaId));
  CHECK(specific->MatchesContainer(kTitleId, kMediaId));
  CHECK(specific->MatchesContainer(kTitleId, 0));
  CHECK_FALSE(specific->MatchesContainer(kTitleId, kMediaId + 1));
  CHECK_FALSE(wildcard->MatchesContainer(kTitleId + 1, kMediaId));
  CHECK(wildcard->MatchesBase(kTitleId, kBaseVersion, kMediaId + 1));
  CHECK(specific->MatchesBase(kTitleId, kBaseVersion, kMediaId));
  CHECK_FALSE(specific->MatchesBase(kTitleId, kBaseVersion, kMediaId + 1));
  CHECK_FALSE(wildcard->MatchesBase(kTitleId, kBaseVersion + 1, kMediaId));
}

}  // namespace
}  // namespace xe::kernel::xam
