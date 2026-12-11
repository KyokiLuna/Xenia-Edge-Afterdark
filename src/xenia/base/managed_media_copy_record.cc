/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/managed_media_copy_record.h"

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <utility>

#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "third_party/utfcpp/source/utf8.h"

namespace xe::filesystem::managed_media_copy {
namespace {

constexpr std::array<uint8_t, 8> kMagic{'A', 'D', 'M', 'C', 'O', 'P', 2, 0};
constexpr size_t kDigestBytes = 32;
constexpr size_t kMaximumNameBytes = 256;
constexpr uint32_t kTypeBits = 0170000;
constexpr uint32_t kDirectoryMode = 0040000;
constexpr uint32_t kRegularMode = 0100000;

bool ValidNonce(std::string_view text) {
  return text.size() == 32 &&
         text.find_first_not_of("0123456789abcdef") == std::string_view::npos &&
         text.find_first_not_of('0') != std::string_view::npos;
}

bool ValidDisplayName(std::string_view name) {
  if (name.empty() || name.size() > kMaximumNameBytes ||
      !::utf8::is_valid(name.begin(), name.end())) {
    return false;
  }
  size_t code_units = 0;
  for (const unsigned char byte : name) {
    if (byte < 0x20 || byte == 0x7f) {
      return false;
    }
    if ((byte & 0xc0) != 0x80) {
      code_units += byte >= 0xf0 ? 2 : 1;
    }
  }
  return code_units <= 63;
}

bool ValidRelative(std::string_view path) {
  if (path.empty() || path.size() > kMaximumRelativeBytes ||
      !::utf8::is_valid(path.begin(), path.end()) ||
      path.find_first_of("\\:*?\"<>|") != std::string_view::npos ||
      std::ranges::any_of(path, [](unsigned char byte) {
        return byte < 0x20 || byte == 0x7f;
      })) {
    return false;
  }
  size_t cursor = 0;
  size_t depth = 0;
  for (;;) {
    const auto end = path.find('/', cursor);
    const auto component = path.substr(cursor, end - cursor);
    if (component.empty() || component.size() > 255 || component == "." ||
        component == ".." || ++depth > 64) {
      return false;
    }
    if (end == std::string_view::npos) {
      return true;
    }
    cursor = end + 1;
  }
}

bool ValidMode(uint32_t mode, uint32_t type) {
  return (mode & kTypeBits) == type && !(mode & ~(kTypeBits | 0700));
}

bool ValidPhase(Phase phase) {
  switch (phase) {
    case Phase::kPreparing:
    case Phase::kCommitPending:
    case Phase::kReady:
    case Phase::kDiscarding:
    case Phase::kRemovalPending:
      return true;
  }
  return false;
}

bool Unsealed(Phase phase) {
  return phase == Phase::kPreparing || phase == Phase::kDiscarding;
}

bool ValidRecord(const Record& record) {
  if (!ValidNonce(record.id) || !ValidDisplayName(record.name) ||
      record.device_id < 3 || record.mass_slot > 9 ||
      (record.input != InputKind::kFiles &&
       record.input != InputKind::kFolder) ||
      !ValidPhase(record.phase) || !ValidNonce(record.owner.nonce) ||
      !record.owner.filesystem || !record.owner.directory ||
      !record.tree_inode || !ValidMode(record.tree_mode, kDirectoryMode) ||
      record.members.size() > kMaximumMembers) {
    return false;
  }

  std::set<uint64_t> inodes{record.owner.directory};
  if (!inodes.insert(record.tree_inode).second) {
    return false;
  }
  std::set<std::string, std::less<>> folded;
  std::set<std::string_view, std::less<>> directories;
  std::string_view previous;
  bool has_file = false;
  uint64_t file_bytes = 0;
  for (const Member& member : record.members) {
    if (member.relative <= previous || !ValidRelative(member.relative) ||
        !member.inode || !inodes.insert(member.inode).second) {
      return false;
    }
    previous = member.relative;
    auto guest_name = member.relative;
    for (char& value : guest_name) {
      if (value >= 'A' && value <= 'Z') {
        value += 'a' - 'A';
      }
    }
    if (!folded.insert(std::move(guest_name)).second) {
      return false;
    }
    const auto parent = member.relative.rfind('/');
    if (parent != std::string::npos &&
        !directories.contains(
            std::string_view(member.relative).substr(0, parent))) {
      return false;
    }

    if (member.kind == NodeKind::kDirectory) {
      if (!ValidMode(member.mode, kDirectoryMode) || member.bytes ||
          member.written || member.changed) {
        return false;
      }
      directories.insert(member.relative);
    } else if (member.kind == NodeKind::kFile) {
      if (!ValidMode(member.mode, kRegularMode) ||
          member.bytes > uint64_t(std::numeric_limits<int64_t>::max()) ||
          member.bytes > std::numeric_limits<uint64_t>::max() - file_bytes ||
          (Unsealed(record.phase) && (member.written || member.changed))) {
        return false;
      }
      file_bytes += member.bytes;
      has_file = true;
    } else {
      return false;
    }
  }
  return has_file || record.input == InputKind::kFolder;
}

void AppendWord(std::vector<uint8_t>& out, uint64_t value, unsigned width) {
  while (width) {
    --width;
    out.push_back(uint8_t(value >> (8 * width)));
  }
}

void AppendText(std::vector<uint8_t>& out, std::string_view value) {
  AppendWord(out, value.size(), 2);
  out.insert(out.end(), value.begin(), value.end());
}

std::optional<std::array<uint8_t, kDigestBytes>> Digest(
    std::span<const uint8_t> bytes) {
  std::array<uint8_t, kDigestBytes> result{};
  if (mbedtls_sha256(bytes.data(), bytes.size(), result.data(), 0)) {
    return std::nullopt;
  }
  return result;
}

class Reader {
 public:
  explicit Reader(std::span<const uint8_t> tail) : tail_(tail) {}

  template <typename T>
  bool Word(T& out) {
    if (tail_.size() < sizeof(T)) {
      return false;
    }
    out = 0;
    for (const uint8_t byte : tail_.first(sizeof(T))) {
      out = static_cast<T>((out << 8) | byte);
    }
    tail_ = tail_.subspan(sizeof(T));
    return true;
  }

  bool Text(std::string& out, size_t maximum) {
    uint16_t size;
    if (!Word(size) || size > maximum || size > tail_.size()) {
      return false;
    }
    out.assign(reinterpret_cast<const char*>(tail_.data()), size);
    tail_ = tail_.subspan(size);
    return true;
  }

  bool empty() const { return tail_.empty(); }

 private:
  std::span<const uint8_t> tail_;
};

bool Absent(const TreeObservation& tree, std::string_view leaf,
            const OwnerIdentity& owner) {
  return tree.state == TreeState::kAbsent && tree.leaf == leaf &&
         tree.filesystem == owner.filesystem && !tree.inode && !tree.mode &&
         tree.members.empty();
}

bool Matches(const Record& record, const TreeObservation& tree,
             std::string_view leaf, bool allow_missing) {
  if (tree.state != TreeState::kPresent || tree.leaf != leaf ||
      tree.filesystem != record.owner.filesystem ||
      tree.inode != record.tree_inode || tree.mode != record.tree_mode ||
      tree.members.size() > record.members.size() ||
      (!allow_missing && tree.members.size() != record.members.size())) {
    return false;
  }

  size_t index = 0;
  std::set<std::string_view, std::less<>> directories;
  for (const auto& observed : tree.members) {
    const auto& actual = observed.member;
    while (index < record.members.size() &&
           record.members[index].relative < actual.relative) {
      ++index;
    }
    if (index == record.members.size()) {
      return false;
    }
    const auto& expected = record.members[index++];
    if (expected.relative != actual.relative || expected.kind != actual.kind ||
        expected.inode != actual.inode || expected.mode != actual.mode) {
      return false;
    }
    if (allow_missing) {
      const auto parent = actual.relative.rfind('/');
      if (parent != std::string::npos &&
          !directories.contains(
              std::string_view(actual.relative).substr(0, parent))) {
        return false;
      }
    }
    if (actual.kind == NodeKind::kDirectory) {
      if (!observed.links) {
        return false;
      }
      if (allow_missing) {
        directories.insert(actual.relative);
      }
    } else if (observed.links != 1 ||
               (Unsealed(record.phase)
                    ? actual.bytes > expected.bytes
                    : actual.bytes != expected.bytes ||
                          actual.written != expected.written ||
                          actual.changed != expected.changed)) {
      return false;
    }
  }
  return true;
}

bool SameScope(const Record& current, const Record& next) {
  return current.id == next.id && current.name == next.name &&
         current.device_id == next.device_id &&
         current.mass_slot == next.mass_slot && current.input == next.input &&
         current.owner == next.owner && current.tree_inode == next.tree_inode &&
         current.tree_mode == next.tree_mode &&
         current.members.size() == next.members.size();
}

bool SameMembers(const Record& current, const Record& next) {
  for (size_t i = 0; i != current.members.size(); ++i) {
    const Member& before = current.members[i];
    const Member& after = next.members[i];
    if (before.relative != after.relative || before.kind != after.kind ||
        before.inode != after.inode || before.mode != after.mode ||
        before.bytes != after.bytes) {
      return false;
    }
  }
  return true;
}

}  // namespace

std::string StageLeaf(std::string_view id) {
  return ValidNonce(id) ? ".stage-" + std::string(id) : std::string{};
}

std::string PayloadLeaf(std::string_view id) {
  return ValidNonce(id) ? "copy-" + std::string(id) : std::string{};
}

std::vector<uint8_t> Encode(const Record& record) {
  if (!ValidRecord(record)) {
    return {};
  }
  std::vector<uint8_t> wire(kMagic.begin(), kMagic.end());
  AppendText(wire, record.id);
  AppendText(wire, record.name);
  AppendWord(wire, record.device_id, 4);
  wire.push_back(record.mass_slot);
  wire.push_back(uint8_t(record.input));
  wire.push_back(uint8_t(record.phase));
  AppendText(wire, record.owner.nonce);
  AppendWord(wire, record.owner.filesystem, 8);
  AppendWord(wire, record.owner.directory, 8);
  AppendWord(wire, record.tree_inode, 8);
  AppendWord(wire, record.tree_mode, 4);
  AppendWord(wire, record.members.size(), 2);
  for (const Member& member : record.members) {
    AppendText(wire, member.relative);
    wire.push_back(uint8_t(member.kind));
    AppendWord(wire, member.inode, 8);
    AppendWord(wire, member.mode, 4);
    AppendWord(wire, member.bytes, 8);
    AppendWord(wire, member.written, 8);
    AppendWord(wire, member.changed, 8);
  }
  if (wire.size() > kMaximumWireBytes - kDigestBytes) {
    return {};
  }
  const auto digest = Digest(wire);
  if (!digest) {
    return {};
  }
  wire.insert(wire.end(), digest->begin(), digest->end());
  return wire;
}

std::optional<Record> Decode(std::span<const uint8_t> wire) {
  if (wire.size() < kMagic.size() + kDigestBytes ||
      wire.size() > kMaximumWireBytes ||
      !std::ranges::equal(kMagic, wire.first(kMagic.size()))) {
    return std::nullopt;
  }
  const auto body = wire.first(wire.size() - kDigestBytes);
  const auto digest = Digest(body);
  if (!digest || !std::ranges::equal(*digest, wire.last(kDigestBytes))) {
    return std::nullopt;
  }

  Reader reader(body.subspan(kMagic.size()));
  Record record;
  uint8_t input;
  uint8_t phase;
  uint16_t member_count;
  if (!reader.Text(record.id, 32) ||
      !reader.Text(record.name, kMaximumNameBytes) ||
      !reader.Word(record.device_id) || !reader.Word(record.mass_slot) ||
      !reader.Word(input) || !reader.Word(phase) ||
      !reader.Text(record.owner.nonce, 32) ||
      !reader.Word(record.owner.filesystem) ||
      !reader.Word(record.owner.directory) || !reader.Word(record.tree_inode) ||
      !reader.Word(record.tree_mode) || !reader.Word(member_count) ||
      member_count > kMaximumMembers) {
    return std::nullopt;
  }
  record.input = static_cast<InputKind>(input);
  record.phase = static_cast<Phase>(phase);
  record.members.reserve(member_count);
  for (unsigned i = 0; i != member_count; ++i) {
    Member member;
    uint8_t kind;
    if (!reader.Text(member.relative, kMaximumRelativeBytes) ||
        !reader.Word(kind) || !reader.Word(member.inode) ||
        !reader.Word(member.mode) || !reader.Word(member.bytes) ||
        !reader.Word(member.written) || !reader.Word(member.changed)) {
      return std::nullopt;
    }
    member.kind = static_cast<NodeKind>(kind);
    record.members.push_back(std::move(member));
  }
  if (!reader.empty() || !ValidRecord(record)) {
    return std::nullopt;
  }
  return record;
}

RecoveryAction InspectRecovery(const Record& record,
                               const Observation& observation) {
  using enum RecoveryAction;
  if (!ValidRecord(record) || observation.owner != record.owner) {
    return kRefuse;
  }
  const auto stage = StageLeaf(record.id);
  const auto payload = PayloadLeaf(record.id);
  const bool stage_absent = Absent(observation.stage, stage, record.owner);
  const bool payload_absent =
      Absent(observation.payload, payload, record.owner);
  switch (record.phase) {
    case Phase::kPreparing:
      return payload_absent && Matches(record, observation.stage, stage, false)
                 ? kBeginDiscard
                 : kRefuse;
    case Phase::kCommitPending:
      if (stage_absent &&
          Matches(record, observation.payload, payload, false)) {
        return kConfirmPayload;
      }
      return payload_absent && Matches(record, observation.stage, stage, false)
                 ? kPublishStage
                 : kRefuse;
    case Phase::kReady:
      return stage_absent &&
                     Matches(record, observation.payload, payload, false)
                 ? kMountPayload
                 : kRefuse;
    case Phase::kDiscarding:
      if (!payload_absent) {
        return kRefuse;
      }
      if (stage_absent) {
        return observation.stage.durable ? kFinishDiscard : kConfirmRetirement;
      }
      return Matches(record, observation.stage, stage, true) ? kPurgeStage
                                                             : kRefuse;
    case Phase::kRemovalPending:
      if (!stage_absent ||
          (!payload_absent &&
           !Matches(record, observation.payload, payload, true))) {
        return kRefuse;
      }
      if ((observation.guest != Rundown::kExactPublicationDrained &&
           observation.guest != Rundown::kColdStartNoPublication) ||
          observation.drained_id != record.id ||
          observation.drained_tree_inode != record.tree_inode) {
        return kAwaitRundown;
      }
      if (!payload_absent) {
        return kPurgePayload;
      }
      return observation.payload.durable ? kFinishRemoval : kConfirmRetirement;
  }
  return kRefuse;
}

bool CanTransition(const Record& current, const Record& next,
                   const Observation& observation) {
  if (!ValidRecord(current) || !ValidRecord(next) ||
      !SameScope(current, next) || observation.owner != current.owner) {
    return false;
  }
  const auto stage = StageLeaf(current.id);
  const auto payload = PayloadLeaf(current.id);
  if (current.phase == Phase::kPreparing &&
      next.phase == Phase::kCommitPending) {
    return SameMembers(current, next) && observation.stage.durable &&
           Matches(next, observation.stage, stage, false) &&
           Absent(observation.payload, payload, current.owner);
  }
  if (current.members != next.members) {
    return false;
  }
  if (current.phase == Phase::kPreparing && next.phase == Phase::kDiscarding) {
    return Matches(current, observation.stage, stage, false) &&
           Absent(observation.payload, payload, current.owner);
  }
  if (current.phase == Phase::kCommitPending && next.phase == Phase::kReady) {
    return observation.payload.durable &&
           Absent(observation.stage, stage, current.owner) &&
           Matches(current, observation.payload, payload, false);
  }
  if (current.phase == Phase::kReady && next.phase == Phase::kRemovalPending) {
    return Absent(observation.stage, stage, current.owner) &&
           (Absent(observation.payload, payload, current.owner) ||
            Matches(current, observation.payload, payload, false));
  }
  return false;
}

}  // namespace xe::filesystem::managed_media_copy
