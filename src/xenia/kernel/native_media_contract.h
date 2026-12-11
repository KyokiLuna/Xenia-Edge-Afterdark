/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_MEDIA_CONTRACT_H_
#define XENIA_KERNEL_NATIVE_MEDIA_CONTRACT_H_
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
namespace xe::kernel {
// Actual shared native ABI, not a host media-row/header serializer.
inline constexpr uint32_t kNativeMediaApp=0xFA;
inline constexpr uint32_t kNativeMediaSourceMetadata=0x7002B;
inline constexpr uint32_t kNativeMediaSourceStream=0x7002C;
inline constexpr uint32_t kNativeMediaDirectPayloadBytes=20;
inline constexpr uint32_t kNativeMediaSourceMetadataCapacity=10;
inline constexpr uint32_t kNativeMediaSourceMetadataBytes=0xB4;
inline constexpr uint32_t kNativeMediaSourceListIndex=0x81AE49F8;
inline constexpr uint32_t kNativeMediaSourceListSlotOffset=0x8464;
inline constexpr uint32_t kNativeMediaSourceListFirstUsbSlot=7;
inline constexpr uint32_t kNativeMediaSourceListRowDepth=0x1C0;
inline constexpr uint32_t kNativeMediaSourceListRowReturn=0x818631C4;
// Original B9C14 for zero Task options from the exact TITLE source-list
// import. This selects mode four with its high-bit alternate cleared.
inline constexpr uint32_t kNativeMediaDashTitleQueueFlags=0x02A00004;

// The caller packs only successfully formatted rows. The fixed device slot
// and the packed output index can differ when connected-only skips a slot.
inline constexpr bool NativeMediaSourceListRowMatches(
    uint32_t array,uint32_t capacity,uint32_t slot,uint32_t published,uint32_t row) noexcept {
  constexpr uint32_t bytes=kNativeMediaSourceMetadataBytes;
  constexpr uint32_t max=kNativeMediaSourceMetadataCapacity;
  return array && capacity>=max && slot<max && published<=slot &&
      uint64_t(array)+max*bytes<=(uint64_t{1}<<32) &&
      uint64_t(array)+published*bytes==row;
}

inline constexpr uint32_t kNativeMediaFileIdentityBytes=0x23C;
inline constexpr uint32_t kNativeMediaFileDescriptorOffset=0x2C;
inline constexpr uint32_t kNativeMediaFileNameBytes=0x20A;
// Exact original B/C inputs. B+4 is a scalar filter; C+4 is an identity.
// These validate ABI bounds only, never native/source/Task readiness.
bool NativeMediaDirectOriginalArgumentsValid(uint16_t ordinal,
    std::span<const uint32_t>) noexcept;
bool NativeMediaDirectPayloadValid(uint32_t message,
                                  std::span<const uint32_t>) noexcept;
bool NativeMediaFileIdentityValid(std::span<const uint8_t>) noexcept;
inline constexpr uint32_t kNativeMediaQueryInit=0x7001C;
inline constexpr uint32_t kNativeMediaQueryRead=0x7001D;
inline constexpr uint32_t kNativeMediaQueryClose=0x7001E;
inline constexpr uint32_t kNativeMediaEnumType=0x81A85494;
inline constexpr uint32_t kNativeMediaEnumHeaderBytes=0x18;
inline constexpr uint32_t kNativeMediaQueryBytes=0x14E0;
inline constexpr uint32_t kNativeMediaPictureQueryInit=0x7001F;
inline constexpr uint32_t kNativeMediaPictureQueryRead=0x70020;
inline constexpr uint32_t kNativeMediaPictureQueryClose=0x70021;
inline constexpr uint32_t kNativeMediaPictureQueryBytes=0x14D8;
inline constexpr uint32_t kNativeMediaPictureRowBytes=0x330;
inline constexpr uint32_t kNativeMediaRowBytes=0x334;
inline constexpr uint32_t kNativeMediaSourceBytes=0x28;

// Both Flash Dashboard query creators pass the real request at SP+60
// with length zero. The owned family determines the request extent.
inline constexpr bool NativeMediaDashInitPayloadMatches(uint32_t sp, uint32_t payload) noexcept {
  return sp && !(sp & 15) && sp <= UINT32_MAX - 0x80 && payload == sp + 0x60;
}
// Original InProcessCall, app descriptor lock, Invoke, FA and synchronous
// vtable wrapper reserve 0x80+0x90+0x80+0x80+0x60 in this order.
inline constexpr bool NativeMediaDashInitProviderFrameMatches(
    uint32_t entry_sp, uint32_t backend_sp, uint32_t lr,
    uint32_t count, uint32_t extended) noexcept {
  constexpr uint32_t depth = 0x270;
  return entry_sp > depth && !(entry_sp & 15) && backend_sp == entry_sp - depth &&
         lr == 0x81706724 && count == backend_sp + 0x54 && extended == backend_sp + 0x50;
}
enum class NativeMediaQueryOperation { kInit, kRead, kClose };
struct NativeMediaQueryFamily {
  uint32_t init, read, close;
  uint32_t workspace_bytes, row_bytes, init_words;

  constexpr uint32_t body_bytes() const {
    return kNativeMediaEnumHeaderBytes + workspace_bytes;
  }
};
struct NativeMediaQueryMessage {
  const NativeMediaQueryFamily* family;
  NativeMediaQueryOperation operation;

  uint32_t input_words() const;
  bool Matches(const NativeMediaQueryFamily& owner) const { return family == &owner; }
  // Close carries the exact workspace itself, with no separate request bytes.
  uint32_t Workspace(uint32_t payload, std::span<const uint32_t> words) const;
  uint32_t InitDescriptorBytes(std::span<const uint32_t> words) const;
  // Check multiplication before the original provider evaluates it in PPC.
  // A representable short buffer is left to the actual native size error.
  std::optional<uint32_t> ReadRowExtent(uint32_t rows) const;
};
const NativeMediaQueryFamily* NativeMediaQueryForCreate(std::span<const uint32_t>) noexcept;
std::optional<NativeMediaQueryMessage> NativeMediaQueryForMessage(uint32_t message) noexcept;
// Value and range contract for a verified Flash Dashboard TITLE
// ordinal 250 cohort. The existing cursor owner must supply authenticated
// invocation, counted-body identity and lifetime before using this view.
// Matching bytes never admits a Task or proves completion or retirement.
class NativeMediaTitleReadRequest final {
 public:
  static std::optional<NativeMediaTitleReadRequest> FromCountedBody(
      const NativeMediaQueryFamily& family, uint32_t body,
      std::span<const uint32_t, 6> header,
      std::span<const uint32_t, 8> factory_arguments,
      std::span<const uint32_t, 6> enumerate_args) noexcept;

  uint32_t body() const { return words_[2] - kNativeMediaEnumHeaderBytes; }
  uint32_t body_bytes() const { return family_->body_bytes(); }
  uint32_t rows() const { return words_[3]; }
  uint32_t capacity() const { return words_[4]; }
  uint32_t overlap() const { return words_[7]; }
  uint32_t message() const { return family_->read; }
  bool MatchesProviderItems(uint32_t items) const noexcept {
    return items <= words_[5] && uint64_t(items) * family_->row_bytes <= capacity();
  }

  // ordinal_sp is the original SP at 816F1070 entry. The original ordinal
  // constructs both the request and the options in its own 0xC0-byte frame.
  bool MatchesStart(uint32_t ordinal_sp, uint32_t start_lr,
                    std::span<const uint32_t, 6> start_args,
                    std::span<const uint32_t, 2> options,
                    std::span<const uint8_t> original) const noexcept;
  bool MatchesCopiedRequest(uint32_t envelope, uint32_t copied_address,
                            std::span<const uint8_t> bytes) const noexcept;

  // Observe the genuine FA result only after the owner's original callback
  // and exact native Status publication cut. The overlap Length holds an item count.
  bool MatchesPublishedResult(uint32_t provider_result, uint32_t provider_items,
                              uint32_t provider_extended,
                              std::span<const uint32_t, 7> published) const noexcept;

 private:
  NativeMediaTitleReadRequest(const NativeMediaQueryFamily& family,
                              std::array<uint32_t, 8> words)
      : family_(&family), words_(words) {}
  bool MatchesWords(std::span<const uint8_t>) const noexcept;
  const NativeMediaQueryFamily* family_;
  std::array<uint32_t, 8> words_;
};
// The matched Flash caller creates the cursor and the eventless public read
// within one browser record, with two genuine initializers. This is a value
// contract only. The service separately owns the initialized cursor, selected
// attachment, counted reference, browser origin and caller's backing.
struct NativeMediaDashReadRecord {
  static constexpr uint32_t kBytes = 0x2B4;
  static constexpr uint32_t kHandle = 0x24C;
  static constexpr uint32_t kOverlap = 0x25C;
  static constexpr uint32_t kOverlapBytes = 0x1C;
  static constexpr uint32_t kInitializerDepth = 0xE0;
  static constexpr uint32_t kInitializerSavedLr = 0xD8;
  static constexpr uint32_t kCancelWrapperBytes = 0x60;
  static constexpr uint32_t kCancelWrapperSavedLr = 0x58;

  static constexpr bool MatchesCancelFrame(uint32_t entry_sp, uint32_t import_sp,
                                            uint32_t entry_overlap,
                                            uint32_t import_overlap) noexcept {
    return entry_sp >= kCancelWrapperBytes && !(entry_sp & 15) &&
           import_sp == entry_sp - kCancelWrapperBytes &&
           entry_overlap && !(entry_overlap & 3) && entry_overlap == import_overlap;
  }

  static constexpr uint32_t InitializerParentReturn(uint32_t message) noexcept {
    switch (message) {
      case kNativeMediaQueryInit:
        return 0x922939EC;
      case kNativeMediaPictureQueryInit:
        return 0x92293A14;
      default:
        return 0;
    }
  }

  static constexpr bool MatchesInitializer(uint32_t message, uint32_t initializer,
                                           uint32_t initializer_sp, uint32_t parent_lr,
                                           uint32_t reader_sp) noexcept {
    const auto expected_lr = InitializerParentReturn(message);
    const auto expected_initializer = message == kNativeMediaQueryInit
                                          ? 0x92248198u : 0x922482E8u;
    return expected_lr && initializer == expected_initializer &&
           initializer_sp && !(initializer_sp & 15) &&
           reader_sp == uint64_t(initializer_sp) + kInitializerDepth &&
           parent_lr == expected_lr;
  }

  // Actual Start branches on Event and CompletionRoutine. Context and
  // Status reject a visible in-flight request, but their idle values alone
  // never retire its Task or grant exclusive custody of the overlap.
  static constexpr bool IdleEventless(std::span<const uint32_t, 7> overlap) noexcept {
    constexpr uint32_t pending = 997;
    return overlap[0] != pending && !overlap[2] && !overlap[3] && !overlap[4];
  }

  static constexpr bool Matches(uint32_t base, uint32_t index, uint32_t stride_offset,
                                uint32_t record, uint32_t overlap_address) noexcept {
    const uint64_t offset = uint64_t(index) * kBytes;
    return base && !(base & 3) && stride_offset == offset &&
           record == uint64_t(base) + offset &&
           uint64_t(record) + kBytes <= (uint64_t{1} << 32) &&
           overlap_address == record + kOverlap;
  }
};

// Original stock Flash VideoContent USB folder and file query bindings.
struct NativeMediaDashVideoQuery {
  static constexpr uint32_t kInit = 0x70022;
  static constexpr uint32_t kRead = 0x70023;
  static constexpr uint32_t kClose = 0x70024;
  static constexpr uint32_t kWorkspaceBytes = 0x15C0;
  static constexpr uint32_t kRowBytes = 0x3A4;
  static constexpr uint32_t kQueryHandle = 4;
  static constexpr uint32_t kOverlap = 8;
  static constexpr uint32_t kOwnerBytes = 0x4EC;
  static constexpr uint32_t kBuffer = 0x4D4;
  static constexpr uint32_t kBufferBytes = 0x4D8;
  static constexpr uint32_t kFolderRows = 0x4E4;
  static constexpr uint32_t kFolderPhase = 0x80;
  static constexpr uint32_t kFilePhase = 0x100;

  struct Link {
    uint32_t function, instruction, word, target;
    constexpr bool Matches(uint32_t observed_function, uint32_t observed_instruction,
                           uint32_t observed_word, uint32_t observed_target) const noexcept {
      return function == observed_function && instruction == observed_instruction &&
             word == observed_word && target == observed_target;
    }
  };
  static constexpr Link kInitializeFolders{0x922B66C0, 0x922B6794, 0x4BF91A05, 0x92248198};
  static constexpr Link kInitialize{0x922B66C0, 0x922B67BC, 0x4BF91C75, 0x92248430};
  static constexpr Link kCreate{0x92248430, 0x9224849C, 0x486F2BE1, 0x9293B07C};
  static constexpr Link kGetPrivate{0x92248430, 0x922484C8, 0x486F2BD5, 0x9293B09C};
  static constexpr Link kInitImport{0x92248430, 0x92248518, 0x486F1A45, 0x92939F5C};
  static constexpr Link kPublicRead{0x922B66C0, 0x922B6804, 0x4855B335, 0x92811B38};
  static constexpr Link kPublicCancel{0x922B6648, 0x922B666C, 0x4855A9FD, 0x92811068};

  static constexpr bool MatchesInitFrame(uint32_t sp, uint32_t reader_sp,
                                         uint32_t lr) noexcept {
    return sp && !(sp & 15) && uint64_t(sp) + NativeMediaDashReadRecord::kInitializerDepth == reader_sp &&
           lr == kInitialize.instruction + 4;
  }
  static constexpr bool MatchesOwner(uint32_t owner, uint32_t handle_field,
                                     uint32_t overlap) noexcept {
    constexpr uint64_t end_of_address_space = uint64_t{1} << 32;
    return owner && !(owner & 3) &&
           uint64_t(owner) + kOwnerBytes <= end_of_address_space &&
           handle_field == owner + kQueryHandle && overlap == owner + kOverlap;
  }

  static constexpr uint32_t RowBytesForPhase(uint32_t phase) noexcept {
    return phase == kFolderPhase ? kNativeMediaRowBytes :
           phase == kFilePhase ? kRowBytes : 0;
  }

  static constexpr bool MatchesInitializer(uint32_t message, uint32_t initializer,
                                           uint32_t initializer_sp, uint32_t parent_lr,
                                           uint32_t reader_sp) noexcept {
    if (message != kNativeMediaQueryInit && message != kInit) return false;
    const auto& link = message == kInit ? kInitialize : kInitializeFolders;
    return initializer == link.target && initializer_sp && !(initializer_sp & 15) &&
           uint64_t(initializer_sp) + NativeMediaDashReadRecord::kInitializerDepth == reader_sp &&
           parent_lr == link.instruction + 4;
  }

  static constexpr uint32_t ParentOutputSlot(uint32_t message) noexcept {
    return message == kInit ? 0x54 : message == kNativeMediaQueryInit ? 0x5C : 0;
  }

  static constexpr bool MatchesReadWindow(uint32_t phase, uint32_t buffer,
      uint32_t capacity, uint32_t folder_rows, uint32_t rows, uint32_t count,
      uint32_t bytes) noexcept {
    const uint32_t row_bytes = RowBytesForPhase(phase);
    const uint64_t prefix = phase == kFilePhase
                                ? uint64_t(folder_rows) * kNativeMediaRowBytes : 0;
    return row_bytes && buffer && !(buffer & 3) && count && prefix < capacity &&
           uint64_t(buffer) + capacity <= (uint64_t{1} << 32) &&
           uint64_t(buffer) + prefix == rows &&
           count == (capacity - prefix) / row_bytes &&
           uint64_t(count) * row_bytes == bytes;
  }

  static const NativeMediaQueryFamily& Family() noexcept;
  static std::optional<NativeMediaQueryMessage> ForMessage(uint32_t message) noexcept;
  static bool MatchesCreate(std::span<const uint32_t, 8> args) noexcept;
  // Actual stack payload, already read from the owner's checked backing.
  // Exactly one of the primary or nested source descriptors is supplied.
  static bool MatchesInit(uint32_t workspace, std::span<const uint32_t, 7> words) noexcept;

  struct RowFields {
    uint32_t flags;
    uint32_t companion;
    bool operator==(const RowFields&) const = default;
  };
  // The current selected attachment identity comes from the original B4.
  // This observes only the file row shape. The provider and actual File open
  // still need the caller/cursor/attachment authority and a live source lease.
  static std::optional<RowFields> ReadLocalRow(
      std::span<const uint8_t> row,
      std::span<const uint8_t, kNativeMediaSourceBytes> identity) noexcept;
};

// Values from the original 17559 selected USB VideoContent path handoff.
// This view compares the native output. It supplies neither a guest address
// lease nor authority to use the selected source.
class NativeMediaDashVideoPath final {
 public:
  static constexpr uint32_t kMessage = 0x70057;
  static constexpr uint32_t kDescriptorBytes = 0x3F8;
  static constexpr uint32_t kReplyBytes = 0xC0C;
  static constexpr uint32_t kPathBytes = 0x30C;
  static constexpr uint32_t kLocalReplyBytes = 4 + kPathBytes;
  static constexpr uint32_t kProvider = 0x81863628;
  static constexpr uint32_t kProviderReturnAddress = 0x81703B58;
  static constexpr uint32_t kSourceLookupReturnAddress = 0x8186364C;
  static constexpr uint32_t kProviderStackBytes = 0x80;
  static constexpr uint32_t kFileSubtypeOffset =
      kNativeMediaFileDescriptorOffset + kNativeMediaFileNameBytes;

  struct LocalFileLayout {
    uint32_t name_offset;
    uint32_t provider;
  };

  // XAM's USB provider uses the same source and reply for both local layouts.
  static constexpr std::optional<LocalFileLayout> LocalLayout(uint8_t subtype) noexcept {
    switch (subtype) {
      case 1: return LocalFileLayout{kNativeMediaFileDescriptorOffset, 0x8187EE90};
      case 2: return LocalFileLayout{kNativeMediaFileDescriptorOffset + 6, 0x8187FE90};
      default: return std::nullopt;
    }
  }

  static std::optional<NativeMediaDashVideoPath> FromLocalDescriptor(
      std::span<const uint32_t, 5> payload, std::span<const uint8_t> descriptor,
      std::span<const uint8_t, kNativeMediaSourceBytes> attachment,
      std::string_view guest_volume_root) noexcept;

  const std::string& bare_path() const noexcept { return bare_path_; }
  bool MatchesLocalReply(std::span<const uint8_t> bytes) const noexcept;

  // Bare local XMF file open. The caller supplies observations from the owned
  // worker and its actual backend object/path allocation. Byte equality alone
  // grants no open or Unicode authority.
  static constexpr uint32_t kLocalOpenFrameBytes = 0xE0;
  static constexpr uint32_t kLocalBackendOpenReturn = 0x924345C0;
  static constexpr uint32_t kLocalOpenImportReturn = 0x9250A4E8;
  bool MatchesLocalOpen(
      uint32_t stack, uint32_t handle_output, uint32_t path_address,
      std::span<const uint32_t, 8> arguments,
      std::span<const uint8_t, kLocalOpenFrameBytes> frame,
      std::span<const uint8_t> path_bytes) const noexcept;

 private:
  explicit NativeMediaDashVideoPath(std::string bare_path);
  std::string bare_path_;
};

// The selected cursor already owns an actual, separate CountedBody reference.
// These cuts record the original ordinal's temporary reference and its own
// return. A declined reference is a native outcome, not an empty output slot.
struct NativeMediaTitleReadOrdinal {
  static constexpr uint32_t kEntry = 0x816F1070;
  static constexpr uint32_t kDepth = 0xC0;
  static constexpr uint32_t kReference = 0x816F109C;
  static constexpr uint32_t kReferenceReturn = 0x816F10A0;
  static constexpr uint32_t kReferenceOutput = 0x50;
  static constexpr uint32_t kStart = 0x816F1184;
  static constexpr uint32_t kRelease = 0x816F11C8;
  static constexpr uint32_t kReleaseReturn = 0x816F11CC;
  static constexpr uint32_t kTaskStartFlags = 0x00080002;
  static constexpr uint32_t kTaskKindMask = 0x1F;
  static constexpr uint32_t kDedicatedTaskKind = 2;
  static constexpr uint32_t kWorkerEntry = 0x816B9668;
  static constexpr uint32_t kWorkerCreateFlags = 0x83;

  struct Instruction {
    uint32_t address, word;
  };
  static constexpr Instruction kCuts[] = {
      {kReference, 0x483815A9}, {kReferenceReturn, 0x48381355},
      {kStart, 0x4BFB1B6D}, {kRelease, 0x48380FBD}, {kReleaseReturn, 0x2F1E0000},
  };

  static constexpr bool MatchesReferenceOutput(uint32_t entry_sp, uint32_t instruction_sp,
                                                uint32_t output) noexcept {
    return entry_sp >= kDepth && !(entry_sp & 15) && instruction_sp == entry_sp - kDepth &&
           output == instruction_sp + kReferenceOutput;
  }
  static constexpr bool MatchesDedicatedWorker(uint32_t flags) noexcept {
    return (flags & kTaskKindMask) == kDedicatedTaskKind;
  }

  bool issued = false;
  bool entered = false;
  bool reference_entered = false;
  bool reference_returned = false;
  bool reference_acquired = false;
  bool release_entered = false;
  bool reference_released = false;
  bool ordinal_returned = false;

  // A normal return does not retire a queued Task. The common XMsg predicate
  // supplies the joined original callback/cancel/close/free receipts.
  bool CanRetire(bool capture_bound, bool capture_retired, bool cancel_entered) const noexcept {
    if (cancel_entered) return false;
    if (!issued) return !entered && !reference_entered && !reference_returned &&
                        !reference_acquired && !release_entered && !reference_released &&
                        !ordinal_returned && !capture_bound && !capture_retired;
    if (!entered || !reference_entered || !reference_returned || !ordinal_returned) return false;
    if (!reference_acquired) {
      return !release_entered && !reference_released && !capture_bound && !capture_retired;
    }
    return release_entered && reference_released && capture_bound && capture_retired;
  }
};

// Original queued FA vtable method. Its two private result words differ
// from the synchronous initializer method and from the public overlap.
struct NativeMediaTitleReadProvider {
  static constexpr uint32_t kWrapper = 0x81706738;
  static constexpr uint32_t kBackend = 0x81706478;
  static constexpr uint32_t kBackendReturn = 0x8170676C;
  static constexpr uint32_t kCompleteCall = 0x81706794;
  static constexpr uint32_t kQueuedControl = 0x80000007;
  static constexpr uint32_t kItemsOffset = 0x50;
  static constexpr uint32_t kExtendedOffset = 0x54;
  static constexpr uint32_t kSourceLookup = 0x81862240;
  // Dispatcher 0x90, manager 0x90, query 0x80, index consumer 0xA0.
  static constexpr uint32_t kSourceLookupDepth = 0x240;
  static constexpr uint32_t SourceLookupReturn(uint32_t message) noexcept {
    switch (message) {
      case kNativeMediaQueryRead: return 0x81866A90;
      case kNativeMediaPictureQueryRead: return 0x81866C10;
      case NativeMediaDashVideoQuery::kRead: return 0x81866CD0;
      default: return 0;
    }
  }

  static constexpr bool MatchesFrame(uint32_t sp, uint32_t lr, uint32_t items,
                                     uint32_t extended) noexcept {
    return sp && !(sp & 15) && sp <= UINT32_MAX - kExtendedOffset &&
           lr == kBackendReturn && items == sp + kItemsOffset &&
           extended == sp + kExtendedOffset;
  }
  static constexpr uint32_t FamilyBranch(uint32_t message) noexcept {
    switch (message) {
      case kNativeMediaQueryRead: return 0x18C;
      case kNativeMediaPictureQueryRead: return 0x1CC;
      case NativeMediaDashVideoQuery::kRead: return 0x20C;
      default: return 0;
    }
  }
  struct Result {
    uint32_t status, items, extended;
  };
};

struct NativeMediaTitleReadTermination {
  enum class Submission {
    kUnobserved,
    kRefusedWithoutEnvelope,
    kRolledBackBeforeTaskBirth,
    kQueued,
    kFailedWithTaskBirth,
  };

  static constexpr Submission ClassifyStart(uint32_t result, bool pending, bool no_packet,
      bool envelope, bool birth, bool task_receipt, std::optional<uint32_t> scheduler,
      std::optional<uint32_t> allocator) noexcept {
    if (int32_t(result) >= 0) {
      return pending && envelope && birth && task_receipt && scheduler && int32_t(*scheduler) >= 0
          ? Submission::kQueued : Submission::kUnobserved;
    }
    if (birth) return Submission::kFailedWithTaskBirth;
    if (no_packet && !envelope) return Submission::kRefusedWithoutEnvelope;
    if (envelope && scheduler && int32_t(*scheduler) < 0 && scheduler == allocator)
      return Submission::kRolledBackBeforeTaskBirth;
    return Submission::kUnobserved;
  }
};

struct NativeMediaTitleReadCancel {
  static constexpr uint32_t kEntry = 0x816A26F8;
  static constexpr uint32_t kDepth = 0x80;
  static constexpr uint32_t kRetryContextEmpty = 0x816A2758;
  static constexpr uint32_t kClaimContext = 0x816A27A0;
  static constexpr uint32_t kTakeTask = 0x816A27D8;
  static constexpr uint32_t kRestoreContext = 0x816A27F4;
  static constexpr uint32_t kCancelTask = 0x816A2800;
  static constexpr uint32_t kWaitTask = 0x816A2810;
  static constexpr uint32_t kCloseTask = 0x816A2818;
  static constexpr uint32_t kInitialContextEmpty = 0x816A2820;
  static constexpr uint32_t kStatusSettled = 0x816A284C;

  // The selected cancel's old-reference duties depend on the actual old
  // word from native exchange. A numeric zero is meaningful at that cut
  // only, and only some paths have a public envelope to exchange at all.
  enum class Context { kUnobserved, kNoEnvelope, kClaimedEnvelope };
  enum class Exchange { kUnobserved, kEmpty, kOwnReference };
  static constexpr bool Settled(Context context, Exchange exchange,
      bool context_restored, bool cancel_returned, bool wait_returned,
      bool close_returned, bool status_returned, bool original_returned) noexcept {
    if (!original_returned || !status_returned) return false;
    if (context == Context::kNoEnvelope)
      return exchange == Exchange::kUnobserved && !context_restored &&
             !cancel_returned && !wait_returned && !close_returned;
    if (context != Context::kClaimedEnvelope || !context_restored) return false;
    if (exchange == Exchange::kEmpty)
      return !cancel_returned && !wait_returned && !close_returned;
    return exchange == Exchange::kOwnReference && cancel_returned &&
           wait_returned && close_returned;
  }
};

struct NativeMediaCodeProfile {
  uint32_t address,bytes;
  std::string_view sha256;
};
std::span<const NativeMediaCodeProfile> NativeMediaCodeProfiles();
const NativeMediaCodeProfile* NativeMediaCode(uint32_t address);
enum class NativeMediaOriginalCall { kCreate, kGetPrivate, kEnumerate,
                                    kMessage, kStart, kStartEx, kCancel, kCloseProcedure };
struct NativeMediaOriginalProfile {
  NativeMediaOriginalCall call;
  uint32_t address,arguments;
  bool returns_void;
};
const NativeMediaOriginalProfile& NativeMediaOriginal(NativeMediaOriginalCall);
// Original creator type/source and whole entry signatures must agree. A
// successful creation is not a native initialization or ready/readable cursor.
bool NativeMediaCreateArgumentsValid(std::span<const uint32_t>) noexcept;
} // namespace xe::kernel
#endif
