/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/managed_media_copy_record.h"

#include <algorithm>
#include <array>

#include "third_party/catch/include/catch.hpp"
#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "xenia/base/media_reference_store.h"

namespace xe::filesystem::managed_media_copy {
namespace {

Record Copy(Phase phase = Phase::kReady) {
  Record result{
      .id = "0123456789abcdef0123456789abcdef",
      .name = "Folder copied from host",
      .device_id = 3,
      .mass_slot = 4,
      .input = InputKind::kFolder,
      .phase = phase,
      .owner = {"abcdabcdabcdabcdabcdabcdabcdabcd", 7, 20},
      .tree_inode = 21,
      .tree_mode = 0040700,
      .members =
          {
              {"photos", NodeKind::kDirectory, 22, 0040700},
              {"photos/empty", NodeKind::kDirectory, 23, 0040700},
              {"photos/sample.jpg", NodeKind::kFile, 24, 0100600, 8192},
              {"zero", NodeKind::kFile, 25, 0100600, 0},
          },
  };
  if (phase != Phase::kPreparing && phase != Phase::kDiscarding) {
    result.members[2].written = 101;
    result.members[2].changed = 102;
    result.members[3].written = 103;
    result.members[3].changed = 104;
  }
  return result;
}

struct RecoveryFixture {
  Record record;
  std::string stage = StageLeaf(record.id);
  std::string payload = PayloadLeaf(record.id);
  std::vector<ObservedMember> members;

  explicit RecoveryFixture(Phase phase) : record(Copy(phase)) {
    for (const auto& member : record.members) {
      members.push_back({member, member.kind == NodeKind::kFile ? 1u : 2u});
    }
  }

  TreeObservation Absent(std::string_view leaf, bool durable = false) const {
    return {
        .state = TreeState::kAbsent,
        .leaf = leaf,
        .filesystem = record.owner.filesystem,
        .durable = durable,
    };
  }

  TreeObservation Present(std::string_view leaf, bool durable = false) const {
    return {
        .state = TreeState::kPresent,
        .leaf = leaf,
        .filesystem = record.owner.filesystem,
        .inode = record.tree_inode,
        .mode = record.tree_mode,
        .members = members,
        .durable = durable,
    };
  }

  Observation Staged() const {
    return {record.owner, Present(stage), Absent(payload)};
  }

  Observation Published() const {
    return {record.owner, Absent(stage), Present(payload)};
  }
};

void RewriteChecksum(std::vector<uint8_t>& wire) {
  std::array<uint8_t, 32> digest{};
  REQUIRE(wire.size() >= digest.size());
  REQUIRE(mbedtls_sha256(wire.data(), wire.size() - digest.size(),
                         digest.data(), 0) == 0);
  std::copy(digest.begin(), digest.end(), wire.end() - digest.size());
}

std::vector<uint8_t> FromHex(std::string_view hex) {
  auto nibble = [](char c) -> uint8_t {
    return c >= 'a' ? uint8_t(c - 'a' + 10) : uint8_t(c - '0');
  };
  std::vector<uint8_t> out;
  for (size_t i = 0; i != hex.size(); i += 2) {
    out.push_back(uint8_t((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
  }
  return out;
}

}  // namespace

TEST_CASE("Managed media copy wire keeps the complete typed catalog row",
          "[base][managed_media_copy]") {
  for (const auto phase :
       {Phase::kPreparing, Phase::kCommitPending, Phase::kReady,
        Phase::kDiscarding, Phase::kRemovalPending}) {
    const auto record = Copy(phase);
    const auto wire = Encode(record);
    REQUIRE_FALSE(wire.empty());
    REQUIRE(Decode(wire));
    CHECK(*Decode(wire) == record);
    const auto leaf = MediaReferenceStore::Leaf(record.id);
    auto catalog = MediaReferenceStore::DecodeCatalogRecord(leaf, wire);
    REQUIRE(catalog);
    CHECK(std::get<Record>(*catalog) == record);
    CHECK_FALSE(MediaReferenceStore::DecodeCatalogRecord("other", wire));
  }

  auto empty = Copy();
  empty.members.clear();
  REQUIRE(Decode(Encode(empty)));
  CHECK(Decode(Encode(empty))->members.empty());
  empty.input = InputKind::kFiles;
  CHECK(Encode(empty).empty());
  empty.members = {{"0", NodeKind::kDirectory, 22, 0040700},
                   {"0/empty.jpg", NodeKind::kFile, 25, 0100600}};
  REQUIRE(Decode(Encode(empty)));
  CHECK(Decode(Encode(empty))->members[1].bytes == 0);
}

TEST_CASE("Legacy reference bytes retain their original catalog meaning",
          "[base][managed_media_copy]") {
  const auto legacy = FromHex(
      "41444d5245460100000000096c65676163792d7161000000030000000c4c656761"
      "63792066696c65730000000d5c4465766963655c4d617373300000000000000001"
      "00000009302f7261772e6a70670000000b2f686f73742f6d656469610000000772"
      "61772e6a70670000000000000007000000000000000a000000000000000b000000"
      "110000000361626329a605e9fcfd0d9aba1ecf1c139f1f43d7537ae3ca693eb629"
      "47cff12bfd8ad9");
  const auto leaf = MediaReferenceStore::Leaf("legacy-qa");
  auto record = MediaReferenceStore::DecodeCatalogRecord(leaf, legacy);
  REQUIRE(record);
  const auto& reference = std::get<MediaReference>(*record);
  CHECK(reference.name == "Legacy files");
  CHECK(reference.guest_volume_root == R"(\Device\Mass0)");
  REQUIRE(reference.members.size() == 1);
  CHECK(reference.members[0].root == "/host/media");
  CHECK(reference.members[0].file == 11);
  const std::vector<uint8_t> unknown{0, 0, 0, 17, 0, 0, 0, 3, 'a', 'b', 'c'};
  CHECK(reference.unknown == unknown);
  CHECK_FALSE(Decode(legacy));
  CHECK_FALSE(MediaReferenceStore::DecodeCatalogRecord("foreign", legacy));
}

TEST_CASE("Managed media decoder rejects signed invalid paths and states",
          "[base][managed_media_copy]") {
  const auto record = Copy();
  auto wire = Encode(record);
  REQUIRE_FALSE(wire.empty());
  wire.back() ^= 1;
  CHECK_FALSE(Decode(wire));
  wire = Encode(record);
  CHECK_FALSE(Decode(std::span(wire).first(wire.size() - 1)));
  const std::string_view from = "photos/sample.jpg";
  const std::string_view to = "../out/sample.jpg";
  REQUIRE(from.size() == to.size());
  const auto found =
      std::search(wire.begin(), wire.end(), from.begin(), from.end());
  REQUIRE(found != wire.end());
  std::copy(to.begin(), to.end(), found);
  RewriteChecksum(wire);
  CHECK_FALSE(Decode(wire));

  auto invalid = record;
  SECTION("ASCII case-only duplicate") {
    invalid.members.insert(invalid.members.end() - 1,
                           {"photos/Sample.jpg", NodeKind::kFile, 26, 0100600});
    std::ranges::sort(invalid.members, {}, &Member::relative);
  }
  SECTION("ancestor must use the canonical directory spelling") {
    invalid.members[0].relative = "Photos";
  }
  SECTION("ancestor must exist and be a directory") {
    invalid.members.erase(invalid.members.begin());
  }
  SECTION("no duplicate physical inode") {
    invalid.members[2].inode = invalid.members[3].inode;
  }
  SECTION("owner directory cannot be payload") {
    invalid.tree_inode = invalid.owner.directory;
  }
  SECTION("empty record ID cannot derive native names") {
    invalid.id.clear();
    CHECK(StageLeaf(invalid.id).empty());
    CHECK(PayloadLeaf(invalid.id).empty());
  }
  SECTION("unsealed record cannot assert final file stamps") {
    invalid.phase = Phase::kPreparing;
  }
  SECTION("unrecognized phase is rejected") { invalid.phase = Phase(42); }
  SECTION("mode, kind and owner-private access agree") {
    invalid.members[2].mode = 0100644;
  }
  CHECK(Encode(invalid).empty());
}

TEST_CASE("Managed media copy journal permits only proved forward transitions",
          "[base][managed_media_copy]") {
  using enum RecoveryAction;
  RecoveryFixture preparing(Phase::kPreparing);
  const auto staged = preparing.Staged();
  CHECK(InspectRecovery(preparing.record, staged) == kBeginDiscard);

  auto discarding = preparing.record;
  discarding.phase = Phase::kDiscarding;
  CHECK(CanTransition(preparing.record, discarding, staged));
  CHECK_FALSE(CanTransition(discarding, preparing.record, staged));

  RecoveryFixture sealed(Phase::kCommitPending);
  auto copied = sealed.Staged();
  CHECK(InspectRecovery(sealed.record, copied) == kPublishStage);
  CHECK_FALSE(CanTransition(preparing.record, sealed.record, copied));
  copied.stage.durable = true;
  CHECK(CanTransition(preparing.record, sealed.record, copied));

  auto changed = sealed.record;
  changed.members[2].inode++;
  CHECK_FALSE(CanTransition(preparing.record, changed, copied));
  changed = sealed.record;
  changed.members[2].bytes++;
  CHECK_FALSE(CanTransition(preparing.record, changed, copied));

  auto ready = sealed.record;
  ready.phase = Phase::kReady;
  CHECK_FALSE(CanTransition(preparing.record, ready, copied));
  CHECK_FALSE(CanTransition(sealed.record, ready, copied));
  auto published = sealed.Published();
  CHECK(InspectRecovery(sealed.record, published) == kConfirmPayload);
  CHECK_FALSE(CanTransition(sealed.record, ready, published));
  published.payload.durable = true;
  CHECK(CanTransition(sealed.record, ready, published));
  CHECK(InspectRecovery(ready, published) == kMountPayload);
  published.stage = copied.stage;
  CHECK(InspectRecovery(sealed.record, published) == kRefuse);
  CHECK_FALSE(CanTransition(sealed.record, ready, published));
}

TEST_CASE("Managed media only retires its own recorded tree after real rundown",
          "[base][managed_media_copy]") {
  using enum RecoveryAction;
  RecoveryFixture fixture(Phase::kReady);
  auto tombstone = fixture.record;
  tombstone.phase = Phase::kRemovalPending;
  auto observed = fixture.Published();
  CHECK(CanTransition(fixture.record, tombstone, observed));
  CHECK(InspectRecovery(tombstone, observed) == kAwaitRundown);
  observed.guest = Rundown::kExactPublicationDrained;
  observed.drained_id = "foreign";
  observed.drained_tree_inode = fixture.record.tree_inode;
  CHECK(InspectRecovery(tombstone, observed) == kAwaitRundown);
  observed.drained_id = fixture.record.id;
  CHECK(InspectRecovery(tombstone, observed) == kPurgePayload);

  // Existing row and exact physical root also apply to verified cold replay.
  observed.guest = Rundown::kColdStartNoPublication;
  CHECK(InspectRecovery(tombstone, observed) == kPurgePayload);
  observed.owner.nonce[0] = '0';
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  observed.owner = fixture.record.owner;
  ++observed.payload.inode;
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  observed.payload = fixture.Present(fixture.payload);

  ++fixture.members[2].member.changed;
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  --fixture.members[2].member.changed;
  ++fixture.members[2].links;
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  --fixture.members[2].links;
  fixture.members[2].member.relative = "photos/unrecorded.jpg";
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  fixture.members[2].member.relative = "photos/sample.jpg";

  observed.payload.members = std::span(fixture.members).last(1);
  CHECK(InspectRecovery(fixture.record, observed) == kRefuse);
  CHECK(InspectRecovery(tombstone, observed) == kPurgePayload);
  observed.payload.members = std::span(fixture.members).subspan(2, 1);
  CHECK(InspectRecovery(tombstone, observed) ==
        kRefuse);  // Lost actual parent.
  observed.payload = {};
  CHECK(InspectRecovery(tombstone, observed) == kRefuse);
  observed.payload = fixture.Absent(fixture.payload);
  CHECK(InspectRecovery(tombstone, observed) == kConfirmRetirement);
  observed.payload.durable = true;
  CHECK(InspectRecovery(tombstone, observed) == kFinishRemoval);
}

TEST_CASE("Managed media discards only an admitted partial stage",
          "[base][managed_media_copy]") {
  using enum RecoveryAction;
  RecoveryFixture fixture(Phase::kPreparing);
  auto observed = fixture.Staged();
  fixture.members[2].member.bytes /= 2;
  fixture.members[2].member.written = 102;
  fixture.members[2].member.changed = 103;
  CHECK(InspectRecovery(fixture.record, observed) == kBeginDiscard);
  auto discarded = fixture.record;
  discarded.phase = Phase::kDiscarding;
  CHECK(CanTransition(fixture.record, discarded, observed));

  observed.stage.members = std::span(fixture.members).last(1);
  CHECK(InspectRecovery(fixture.record, observed) == kRefuse);
  CHECK(InspectRecovery(discarded, observed) == kPurgeStage);
  observed.stage = fixture.Present(fixture.stage);
  fixture.members[2].member.bytes = 8193;
  CHECK(InspectRecovery(discarded, observed) == kRefuse);
  observed.stage = fixture.Absent(fixture.stage);
  CHECK(InspectRecovery(discarded, observed) == kConfirmRetirement);
  observed.stage.durable = true;
  CHECK(InspectRecovery(discarded, observed) == kFinishDiscard);
  observed.payload = fixture.Present(fixture.payload);
  CHECK(InspectRecovery(discarded, observed) == kRefuse);
}
}  // namespace xe::filesystem::managed_media_copy
