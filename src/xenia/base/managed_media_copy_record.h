/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_BASE_MANAGED_MEDIA_COPY_RECORD_H_
#define XENIA_BASE_MANAGED_MEDIA_COPY_RECORD_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace xe::filesystem::managed_media_copy {

inline constexpr size_t kMaximumMembers = 4095;
inline constexpr size_t kMaximumRelativeBytes = 1024;
inline constexpr size_t kMaximumWireBytes = 8u << 20;

enum class InputKind : uint8_t { kFiles = 1, kFolder = 2 };
enum class NodeKind : uint8_t { kFile = 1, kDirectory = 2 };
enum class Phase : uint8_t {
  kPreparing = 1,
  kCommitPending = 2,
  kReady = 3,
  kDiscarding = 4,
  kRemovalPending = 5,
};

struct OwnerIdentity {
  std::string nonce;
  uint64_t filesystem = 0;
  uint64_t directory = 0;
  bool operator==(const OwnerIdentity&) const = default;
};

struct Member {
  std::string relative;
  NodeKind kind{};
  uint64_t inode = 0;
  uint32_t mode = 0;
  uint64_t bytes = 0;
  // Native write/change time, in the retained-file metadata representation.
  // Unsealed files and all directories keep these fields zero.
  uint64_t written = 0;
  uint64_t changed = 0;
  bool operator==(const Member&) const = default;
};

struct Record {
  std::string id;
  std::string name;
  uint32_t device_id = 0;
  uint8_t mass_slot = 0;
  InputKind input{};
  Phase phase{};
  OwnerIdentity owner;
  // No-replace publish moves this physical directory to its committed name.
  uint64_t tree_inode = 0;
  uint32_t tree_mode = 0;
  std::vector<Member> members;
  bool operator==(const Record&) const = default;
};

// These names are derived solely from the validated 32-hex catalog ID.
std::string StageLeaf(std::string_view id);
std::string PayloadLeaf(std::string_view id);

std::vector<uint8_t> Encode(const Record& record);
std::optional<Record> Decode(std::span<const uint8_t> wire);

enum class TreeState : uint8_t { kUnverified, kAbsent, kPresent };
enum class Rundown : uint8_t {
  kUnproved,
  kExactPublicationDrained,
  kColdStartNoPublication,
};

struct ObservedMember {
  Member member;
  uint64_t links = 0;
};

struct TreeObservation {
  TreeState state = TreeState::kUnverified;
  std::string_view leaf;
  uint64_t filesystem = 0;
  uint64_t inode = 0;
  uint32_t mode = 0;
  std::span<const ObservedMember> members;
  // Set only after acknowledged durability of the present tree and name or
  // of a removal in the actual parent. Ordinary observations leave this false.
  bool durable = false;
};

// The storage owner supplies these observations from its actual retained
// root, while holding the matching native admission/lease. Callers must
// revalidate them under that authority before any filesystem effect. A wire
// checksum, guessed absence, or per-copy string does not confer I/O authority.
struct Observation {
  OwnerIdentity owner;
  TreeObservation stage;
  TreeObservation payload;
  Rundown guest = Rundown::kUnproved;
  // Bind the rundown observation to this exact publication or cold-start
  // slot. The caller validates the original issued runtime capability first.
  std::string_view drained_id;
  uint64_t drained_tree_inode = 0;
};

enum class RecoveryAction {
  kRefuse,
  kBeginDiscard,
  kPurgeStage,
  kConfirmRetirement,
  kFinishDiscard,
  kPublishStage,
  kConfirmPayload,
  kMountPayload,
  kAwaitRundown,
  kPurgePayload,
  kFinishRemoval,
};

RecoveryAction InspectRecovery(const Record& record,
                               const Observation& observation);
// Checks the legal successor from the exact current row and the current
// native observation. Persist the successor before its phase authorizes work.
bool CanTransition(const Record& current, const Record& next,
                   const Observation& observation);

}  // namespace xe::filesystem::managed_media_copy

#endif  // XENIA_BASE_MANAGED_MEDIA_COPY_RECORD_H_
