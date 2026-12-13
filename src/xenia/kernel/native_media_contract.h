/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_MEDIA_CONTRACT_H_
#define XENIA_KERNEL_NATIVE_MEDIA_CONTRACT_H_
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include "xenia/kernel/native_media_video_start_contract.h"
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

// Flash Dashboard query creators pass the real request at SP+60
// with length zero. The owned family determines the request extent.
inline constexpr bool NativeMediaDashInitPayloadMatches(uint32_t sp, uint32_t payload) noexcept {
  return sp && !(sp & 15) && sp <= UINT32_MAX - 0x80 && payload == sp + 0x60;
}
struct NativeMediaSyncProvider {
  static constexpr uint32_t kWrapper = 0x81706700;
  static constexpr uint32_t kBackend = 0x81706478;
  static constexpr uint32_t kBackendReturn = 0x81706724;
  static constexpr uint32_t kBackendReturnWord = 0x80610050;
  static constexpr uint32_t kResultOffset = 0x50;
  static constexpr uint32_t kCountOffset = 0x54;

  // InProcessCall, app descriptor lock, Invoke, FA and synchronous wrapper
  // reserve 0x80+0x90+0x80+0x80+0x60 in this order.
  static constexpr bool MatchesFrame(uint32_t entry_sp, uint32_t backend_sp,
                                     uint32_t lr, uint32_t count,
                                     uint32_t result) noexcept {
    constexpr uint32_t depth = 0x270;
    return entry_sp > depth && !(entry_sp & 15) &&
           backend_sp == entry_sp - depth && lr == kBackendReturn &&
           count == backend_sp + kCountOffset &&
           result == backend_sp + kResultOffset;
  }
};

inline constexpr bool NativeMediaDashInitProviderFrameMatches(
    uint32_t entry_sp, uint32_t backend_sp, uint32_t lr,
    uint32_t count, uint32_t extended) noexcept {
  return NativeMediaSyncProvider::MatchesFrame(entry_sp, backend_sp, lr, count,
                                               extended);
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

// Stock 17559 System Music Player uses one overlap across three counted
// reads. Its first two reads produce folder records. The second starts
// after the consumed first result in the same backing buffer.
struct NativeMediaDashMusicQuery {
  using Link = NativeMediaDashVideoQuery::Link;
  enum class Phase { kFirstFolders, kMoreFolders, kSongs, kPlaybackSongs };
  static constexpr uint32_t kSongInit = 0x70014;
  static constexpr uint32_t kSongRead = 0x70015;
  static constexpr uint32_t kSongClose = 0x70016;
  static constexpr uint32_t kSongWorkspaceBytes = 0x1628, kSongRowBytes = 0x3D8;
  static constexpr Link kFirstRead{0x923503E8, 0x92350504, 0x485E9C99, 0x9293A19C};
  static constexpr Link kNextRead{0x92350570, 0x923507D4, 0x485E99C9, 0x9293A19C};
  static constexpr Link kCancel{0x92350360, 0x92350388, 0x485E9CF5, 0x9293A07C};
  static constexpr Link kFirstInit{0x923503E8, 0x923504AC, 0x4BEF7CED, 0x92248198};
  static constexpr Link kNextFolderInit{0x92350570, 0x923508E0, 0x4BEF78B9, 0x92248198};
  static constexpr Link kSongInitialize{0x92350570, 0x92350784, 0x4BEF8DE5, 0x92249568};
  static constexpr Link kSongCreate{0x92249568, 0x922495D4, 0x486F1AA9, 0x9293B07C};
  static constexpr Link kSongInitImport{0x92249568, 0x92249650, 0x486F090D, 0x92939F5C};
  static constexpr Link kPlaybackInitialize{0x922A5A68, 0x922A5AAC, 0x4BFA3ABD, 0x92249568};
  static constexpr Link kPlaybackRead{0x922A5A68, 0x922A5B10, 0x4856C029, 0x92811B38};
  static constexpr Link kPlaybackCancel{0x922A5A68, 0x922A5B6C, 0x4856B4FD, 0x92811068};
  static constexpr Link kPlaybackClose{0x922A4CF8, 0x922A4D28, 0x4856C341, 0x92811068};
  static constexpr uint32_t kOwnerBytes = 0x3AC;
  static constexpr uint32_t kBuffer = 0x360, kCapacity = 0x364;
  static constexpr uint32_t kHandle = 0x368, kOverlap = 0x36C, kPhase = 0x388;
  static constexpr uint32_t kFirstRows = 0x38C, kFirstCount = 0x390, kFolderRows = 0x394;
  static constexpr uint32_t kFolderCount = 0x398, kSongRows = 0x39C;
  static constexpr uint32_t kPlaybackHandle = 0x11E94, kPlaybackOverlap = 0x11E74;
  static constexpr uint32_t kPlaybackOwnerBytes = 0x11EA4;

  static constexpr std::optional<Phase> ContinuationPhase(uint32_t phase) noexcept {
    if (phase == 2) return Phase::kMoreFolders;
    if (phase == 3) return Phase::kSongs;
    return {};
  }

  static constexpr uint32_t RowBytes(Phase phase) noexcept {
    return IsSongPhase(phase) ? kSongRowBytes : kNativeMediaRowBytes;
  }

  static constexpr bool IsSongPhase(Phase phase) noexcept {
    return phase == Phase::kSongs || phase == Phase::kPlaybackSongs;
  }

  static constexpr bool MatchesPlaybackOwner(uint32_t owner, uint32_t overlap) noexcept {
    return owner && !(owner & 3) &&
           uint64_t(owner) + kPlaybackOwnerBytes <= (uint64_t{1} << 32) &&
           overlap == owner + kPlaybackOverlap;
  }

  static constexpr bool MatchesOwner(uint32_t owner, uint32_t overlap) noexcept {
    return owner && !(owner & 3) &&
           uint64_t(owner) + kOwnerBytes <= (uint64_t{1} << 32) &&
           overlap == owner + kOverlap;
  }

  static constexpr bool MatchesInitializer(Phase phase, uint32_t message,
      uint32_t initializer, uint32_t sp, uint32_t parent_lr, uint32_t reader_sp) noexcept {
    const auto& link = phase == Phase::kPlaybackSongs ? kPlaybackInitialize :
        phase == Phase::kSongs ? kSongInitialize :
        phase == Phase::kMoreFolders ? kNextFolderInit : kFirstInit;
    const auto expected = IsSongPhase(phase) ? kSongInit : kNativeMediaQueryInit;
    return message == expected && initializer == link.target && sp && !(sp & 15) &&
           uint64_t(sp) + NativeMediaDashReadRecord::kInitializerDepth == reader_sp &&
           parent_lr == link.instruction + 4;
  }

  static constexpr bool MatchesWindow(Phase phase, uint32_t buffer, uint32_t capacity,
      uint32_t first_count, uint32_t folder_count, uint32_t rows, uint32_t bytes) noexcept {
    const uint64_t prefix = (uint64_t(first_count) + folder_count) * kNativeMediaRowBytes;
    return buffer && !(buffer & 3) && uint64_t(buffer) + capacity <= (uint64_t{1} << 32) &&
           (phase != Phase::kFirstFolders || !first_count) &&
           (phase == Phase::kSongs || !folder_count) &&
           prefix < capacity && capacity - prefix >= RowBytes(phase) &&
           uint64_t(buffer) + prefix == rows && capacity - prefix == bytes;
  }

  static const NativeMediaQueryFamily& SongFamily() noexcept;
  static std::optional<NativeMediaQueryMessage> ForMessage(uint32_t message) noexcept;
  static bool MatchesSongCreate(std::span<const uint32_t, 8> args) noexcept;
  static bool MatchesSongInit(uint32_t workspace, std::span<const uint32_t, 7> words,
                              Phase phase = Phase::kSongs) noexcept;
};

// The stock music scene submits these control packets with a null public
// overlap. XAM supplies its own stack overlap, waits and sets LastError.
struct NativeMediaDashMusicControl {
  using Link = NativeMediaDashVideoQuery::Link;
  static constexpr uint32_t kCurrentSong = 0x7000E;
  static constexpr uint32_t kSetVolume = 0x7004F;
  static constexpr std::array<uint32_t, 2> kCurrentSongOutputBytes{0x494, 0x3E0};
  struct Site {
    Link link;
    uint32_t message, code_bytes, packet_bytes, output_bytes;
    uint32_t state_branch, provider;
    const char* sha256;
  };
  static constexpr Site kSites[]{
      {{0x922486B0, 0x922486F4, 0x486F1BE9, 0x9293A2DC}, 0x70011, 0x90, 0x1C, 0,
       0x81705210, 0x81704D90, "521a9a61c320365c47c25ce48ca4382a501c43901ae7795c032e5201ae513925"},
      {{0x92248C58, 0x92248C88, 0x486F1655, 0x9293A2DC}, 0x70031, 0x7C, 12, 4,
       0x81705430, 0x817004C8, "473feb796ae651c4a34f3e80fb4398014101f7129391be8dfa5f96d588f19c57"},
      {{0x922494F0, 0x9224951C, 0x486F0DC1, 0x9293A2DC}, 0x7004A, 0x78, 8, 0,
       0x817054A8, 0x81700198, "fc919433e1bfb2bc944a2cffd03774e87a959ec30012066cae59b959fad4eb60"},
      {{0x92249318, 0x92249344, 0x486F0F99, 0x9293A2DC}, 0x7004B, 0x78, 8, 4,
       0x81705494, 0x81700148, "01b53aaa75e986a269983e37052a66e5fdc81b1024dd9e8bd96831570ccab7ef"},
      {{0x92249838, 0x92249868, 0x486F0A75, 0x9293A2DC}, 0x70046, 0x78, 12,
       kNativeMediaSourceMetadataBytes, 0, 0x81861420,
       "653e935d9629af8ab3019c14895cf09ae6b0052c93acbffceed265840c7bb436"},
      {{0x92249390, 0x922493B8, 0x486F0F25, 0x9293A2DC}, 0x7004C, 0x78, 4, 0,
       0x817054BC, 0x81702080, "bdb53268c5f99669d47cdb762322c604a17996095defad694c2c0427ed3ba68d"},
      {{0x92249408, 0x92249430, 0x486F0EAD, 0x9293A2DC}, 0x7004D, 0x78, 4, 0,
       0x817054D0, 0x81702120, "faec0207ee5656b78749b8a07ef66e4bd4117de994a90408c0b1abbacbe377d4"},
      {{0x92249A28, 0x92249A60, 0x486F087D, 0x9293A2DC}, kSetVolume, 0x90, 12, 0,
       0, 0x81704220, "320ba21201a345c1f0d94e9417f05338739a031fa1978e3343578d51d625cbd3"},
      {{0x9224A3B0, 0x9224A3E8, 0x486EFEF5, 0x9293A2DC}, kCurrentSong, 0x90, 12, 0,
       0, 0x81707438, "b8d36852eccb40ef84d1146cd944322a34429f3f48a352bc21ac11b72f52b70c"},
  };

  static constexpr const Site* ForInstruction(uint32_t instruction) noexcept {
    if (instruction < 0x922486F4 || instruction > 0x9224A3E8) return nullptr;
    for (const auto& site : kSites) {
      if (site.link.instruction == instruction) return &site;
    }
    return nullptr;
  }

  static constexpr bool MatchesStart(const Site& site, uint32_t sp,
      std::span<const uint32_t, 5> arguments) noexcept {
    return sp && !(sp & 15) && sp <= UINT32_MAX - 0x50 - site.packet_bytes &&
           arguments[0] == kNativeMediaApp && arguments[1] == site.message &&
           !arguments[2] && arguments[3] == sp + 0x50 &&
           arguments[4] == site.packet_bytes;
  }

  static constexpr bool MatchesPacket(const Site& site,
      std::span<const uint32_t> words) noexcept {
    if (words.size_bytes() != site.packet_bytes || words.empty() || words[0]) return false;
    const auto valid_output = [](uint32_t address, uint32_t size) {
      return address && !(address & 3) &&
             uint64_t(address) + size <= (uint64_t{1} << 32);
    };
    if (site.message == kCurrentSong) {
      return (words[1] || words[2]) &&
             (!words[1] || valid_output(words[1], kCurrentSongOutputBytes[0])) &&
             (!words[2] || valid_output(words[2], kCurrentSongOutputBytes[1]));
    }
    // The Dashboard asks for the current playback source through selector 0.
    if (site.message == 0x70046 && words[1]) return false;
    // Now Playing's sliderVolume handler sends a finite gain in [0, 1]
    // with source selector 1.
    if (site.message == kSetVolume &&
        ((words[1] > 0x3F800000 && words[1] != 0x80000000) || words[2] != 1))
      return false;
    if (!site.output_bytes) return true;
    return valid_output(words.back(), site.output_bytes);
  }
};

// Dashboard's local player owns a guest-backed playlist and two workspaces.
// These are its original extended starts, separate from title XMP playlists.
struct NativeMediaDashMusicSetup {
  using Link = NativeMediaDashVideoQuery::Link;
  static constexpr uint32_t kThunk = NativeMediaDashVideoStart::kThunk;
  static constexpr uint32_t kCreate = 0x7000D, kRegister = 0x7002F,
                            kWorkspace = 0x70044, kDelete = 0x70013, kReset = 0x70028;
  static constexpr uint32_t kTrackCapacity = 9000;
  // FA/7002E has no player-state side effects. The existing XMP size query
  // computes the same allocation as the original 81709598.
  static constexpr uint32_t kPlaylistBytes = kTrackCapacity * 0x3E8 + 0x88;
  static constexpr uint32_t kRowsBytes = kTrackCapacity * 0x3D8;
  static constexpr uint32_t kSourceBytes = 0x02480000;
  static constexpr uint32_t kPlaylistOutput = 0x92A42508;
  static constexpr uint32_t kRowsCell = 0x92A4250C, kRowsCapacityCell = 0x92A42514;
  static constexpr uint32_t kTaskOptions = 0x00080002;
  static constexpr uint32_t kDispatch = NativeMediaDashVideoStart::kStartEx;
  static constexpr uint32_t kCancelLoad = 0x70054;
  static constexpr uint32_t kRetire = 0x80000006;
  static constexpr uint32_t kManagerCell = 0x81AAD7A8;
  static constexpr uint32_t kRegistration = 0x1D40;
  static constexpr uint32_t kPendingLoad = 0x1D58;
  static constexpr uint32_t kMaxCodeBytes = 0x1AC, kMaxPacketWords = 9;

  struct Site {
    Link link;
    uint32_t message, code_bytes, packet_words, packet_offset, options_offset;
    uint32_t fa_slot, state_slot, provider;
    const char* sha256;
  };
  static constexpr Site kSites[]{
      {{0x9224A608, 0x9224A754, 0x486F0939, kThunk}, kCreate, 0x1AC, 9, 0x70, 0x58, 92, 7, 0x81704C40,
       "a2fe2bb6f309a46b1d78ddc1c96a2bc292d8e05c760ad59c9c54b072ff43608d"},
      {{0x92248A08, 0x92248AD4, 0x486F25B9, kThunk}, kRegister, 0x128, 6, 0x60, 0x50, 0, 0, 0x817043C0,
       "aa5dfd0955f0a12e42cfb7762fcd4d4befd0c73bbe04d76cb8bf6e498047eb7f"},
      {{0x92248BB8, 0x92248C18, 0x486F2475, kThunk}, kWorkspace, 0x9C, 4, 0x60, 0x50, 92, 168, 0x81700918,
       "03d338bc46a81d3743ea0065daa7093d0f0744ddb93cf896673c1e9076679361"},
      {{0x9224A7B8, 0x9224A820, 0x486F086D, kThunk}, kDelete, 0xF0, 2, 0x58, 0x50, 92, 12, 0x816FFAB0,
       "99d4f0698f84b77a432ef61242480d3c67391a396803da162df5f72ca7ee3e6e"},
      {{0x922488E0, 0x92248938, 0x486F2755, kThunk}, kReset, 0xA4, 2, 0x58, 0x50, 92, 32, 0x816FFEF0,
       "3b65363210f98fe6de0158075bd7934a00776b33e7c1b7411f44b7ec8a435e1e"},
  };
  static constexpr const Site* ForInstruction(uint32_t address) noexcept {
    if (address < 0x92248938 || address > 0x9224A820) return nullptr;
    for (const auto& site : kSites) {
      if (site.link.instruction == address) return &site;
    }
    return nullptr;
  }
  static constexpr bool MatchesStart(const Site& site, uint32_t sp,
                                     std::span<const uint32_t, 6> args) noexcept {
    return sp && !(sp & 15) && sp <= UINT32_MAX - 0x94 &&
           args[0] == kNativeMediaApp && args[1] == site.message && !args[2] &&
           args[3] == sp + site.packet_offset && args[4] == site.packet_words * 4 &&
           args[5] == sp + site.options_offset;
  }
  static constexpr bool MatchesOptions(std::span<const uint32_t, 2> words) noexcept {
    return words[0] == kTaskOptions && !words[1];
  }
  static constexpr bool Fits(uint32_t address, uint32_t bytes) noexcept {
    return address && !(address & 3) && uint64_t(address) + bytes <= 0x100000000ull;
  }
  static constexpr bool MatchesPacket(const Site& site,
                                      std::span<const uint32_t> words) noexcept {
    if (words.empty() || words.size() != site.packet_words || words[0]) return false;
    switch (site.message) {
      case kCreate:
        return Fits(words[1], words[2]) && words[2] == kPlaylistBytes &&
               !words[3] && words[4] == kTrackCapacity && !words[5] &&
               !words[6] && !words[7] && words[8] == kPlaylistOutput;
      case kRegister:
        // The original wrapper writes only words 0, 1, 2 and 5.
        return Fits(words[1], words[2]) && words[2] == kRowsBytes && Fits(words[5], kPlaylistBytes);
      case kWorkspace:
        return (words[1] == 0 && words[3] == kSourceBytes && Fits(words[2], words[3])) ||
               (words[1] == 3 && !words[2] && !words[3]);
      case kDelete:
      case kReset:
        return Fits(words[1], kPlaylistBytes);
      default:
        return false;
    }
  }
};

struct NativeMediaDashMusicTransport {
  using Link = NativeMediaDashVideoQuery::Link;
  static constexpr uint32_t kAppend = 0x70011, kStart = 0x70056;
  static constexpr uint32_t kThunk = 0x9293A2CC;
  static constexpr uint32_t kProcessCall = 0x816A2FF8, kScheduleReturn = 0x816A30FC;
  static constexpr uint32_t kProcessFrameBytes = 0x80, kTaskOutput = 0x54;
  static constexpr uint32_t kMaxPacketBytes = 0x10, kMaxCodeBytes = 0x60;
  using Packet = std::array<uint32_t, kMaxPacketBytes / 4>;
  struct Site {
    Link link;
    uint32_t message, code_bytes, packet_bytes, packet_offset, state_slot, provider;
    const char* sha256;
  };
  static constexpr Site kSites[]{
      {{0x9224A8A8, 0x9224A8F4, 0x486EF9D9, kThunk}, kStart, 0x60, 16, 0x50, 67, 0x817031B0,
       "1a73031e3686729a32f0970b27206b670eabb2c8b9d780b049a7636df62beec3"},
      {{0x9224A908, 0x9224A92C, 0x486EF9A1, kThunk}, 0x70003, 0x38, 4, 0x74, 76, 0x81703EB0,
       "b1fd384a3774c8f54950c0286ce0b41b36935630334fff58734afb77dec06ecb"},
      {{0x9224A940, 0x9224A978, 0x486EF955, kThunk}, 0x70004, 0x4C, 8, 0x50, 81, 0x81704010,
       "4f45c2c173e71c7ea5a0eea12bf9d089ef2c8865e7c013f81003e6e2df56bb06"},
      {{0x9224A990, 0x9224A9B4, 0x486EF919, kThunk}, 0x70005, 0x38, 4, 0x74, 86, 0x81703F10,
       "8a8ab0cf7972af1ef26ba45fae35b93a081a18250baa793b96c01a1fb5e11c3e"},
      {{0x9224A9C8, 0x9224A9EC, 0x486EF8E1, kThunk}, 0x70006, 0x38, 4, 0x74, 91, 0x81703F70,
       "0670589ec794cd8c266cfd67e6ad448c006e582a4ff43cc480cf4d650ebac570"},
      {{0x9224AA00, 0x9224AA24, 0x486EF8A9, kThunk}, 0x70007, 0x38, 4, 0x74, 96, 0x81703FC0,
       "0fe593c9bf7b1e422c807d5d488373b1c9227933eb1bedef3d91bb24deab5b6a"},
      {{0x92249778, 0x9224979C, 0x486F0B31, kThunk}, 0x70049, 0x38, 4, 0x74, 71, 0x81703E58,
       "5090d58cbd0b27fc5d23539db3570c9a23a071a6f30ca409828fc497bb8bd715"},
  };
  static constexpr const Site* ForInstruction(uint32_t instruction) noexcept {
    if (instruction != 0x9224979C && (instruction < 0x9224A8F4 || instruction > 0x9224AA24))
      return nullptr;
    for (const auto& site : kSites) {
      if (site.link.instruction == instruction) return &site;
    }
    return nullptr;
  }

  static constexpr bool MatchesImport(const Site& site, uint32_t sp,
      std::span<const uint32_t, 4> args) noexcept {
    return sp && !(sp & 15) && sp <= UINT32_MAX - site.packet_offset - site.packet_bytes &&
           args[0] == kNativeMediaApp && args[1] == site.message &&
           args[2] == sp + site.packet_offset && args[3] == site.packet_bytes;
  }
  static constexpr bool MatchesPacket(const Site& site, std::span<const uint32_t> words) noexcept {
    if (words.size_bytes() != site.packet_bytes || words.empty() || words[0] > 6) return false;
    if (site.message == 0x70004) return words[1] <= 1;
    if (site.message != kStart) return true;
    using Setup = NativeMediaDashMusicSetup;
    return !words[0] && Setup::Fits(words[1], Setup::kPlaylistBytes) &&
           words[2] < Setup::kTrackCapacity && words[3] <= 1;
  }
  static constexpr bool MatchesAppendPacket(std::span<const uint32_t, 7> words) noexcept {
    using Setup = NativeMediaDashMusicSetup;
    constexpr auto row_bytes = NativeMediaDashMusicQuery::kSongRowBytes;
    return !words[0] && Setup::Fits(words[1], Setup::kPlaylistBytes) &&
           !words[3] && words[4] && words[4] <= Setup::kTrackCapacity &&
           Setup::Fits(words[2], words[4] * row_bytes) && !words[5] && !words[6];
  }
};

// The timer, pause button and volume slider query the original XAM player
// synchronously.
struct NativeMediaDashMusicStatus {
  using Link = NativeMediaDashVideoQuery::Link;
  static constexpr uint32_t kState = 0x70009, kVolume = 0x7004E, kPosition = 0x70052;
  static constexpr uint32_t kMaxCodeBytes = 0x70;
  struct Site {
    Link link;
    uint32_t message, code_bytes, packet_words, provider;
    const char* sha256;
  };
  static constexpr Site kSites[]{
      {{0x9224A440, 0x9224A468, 0x486EFAF5, 0x92939F5C}, kState, 0x60, 2, 0x81706FE0,
       "9081846f7905439142eff184e271ee802a8ea280d764a6375804070cd2e90226"},
      {{0x922499C0, 0x922499EC, 0x486F0571, 0x92939F5C}, kVolume, 0x68, 3, 0x817000B8,
       "fdb66a43dab77ee208e0061a03b7e3445a97e585a7ba29476f12dbb8b8cd6d92"},
      {{0x92249AB8, 0x92249AEC, 0x486F0471, 0x92939F5C}, kPosition, 0x70, 5, 0x816FFF58,
       "04643b068d431507d409f8c45219872b7fb9b3d1e6a787b3c3d8b1435e4c6f75"},
  };
  static constexpr const Site* ForInstruction(uint32_t instruction) noexcept {
    for (const auto& site : kSites) {
      if (site.link.instruction == instruction) return &site;
    }
    return nullptr;
  }
  static constexpr std::span<const uint32_t> Outputs(
      const Site& site, std::span<const uint32_t> words) noexcept {
    return words.subspan(site.message == kVolume ? 2 : 1);
  }
  static constexpr bool MatchesPacket(const Site& site, std::span<const uint32_t> words) noexcept {
    if (words.size() != site.packet_words || words.empty() || words[0] > 6) return false;
    if (site.message == kVolume && words[1] != 1) return false;
    bool output = false;
    for (auto destination : Outputs(site, words)) {
      if (!destination) continue;
      if (!NativeMediaDashMusicSetup::Fits(destination, 4)) return false;
      output = true;
    }
    return output;
  }
};

// Now Playing reads a registered playlist, rather than a selected media
// source. Its cursor contains a playlist pointer and enumeration state.
struct NativeMediaDashMusicPlaylist {
  using Link = NativeMediaDashVideoQuery::Link;
  static constexpr uint32_t kInit = 0x70041, kRead = 0x70042, kClose = 0x70043;
  static constexpr uint32_t kState = 0x70033, kStateAddress = 0x81AAD7B0;
  static constexpr uint32_t kWorkspaceBytes = 0x14, kRowBytes = 8;
  static constexpr uint32_t kRowsBytes = NativeMediaDashMusicSetup::kTrackCapacity * kRowBytes;
  static constexpr uint32_t kRowsOffset = 0x148, kCountOffset = 0x11A88;
  static_assert(kRowsOffset + kRowsBytes == kCountOffset);

  static constexpr Link kCreate{0x92248578, 0x922485D4, 0x486F2AA9, 0x9293B07C};
  static constexpr Link kInitImport{0x92248578, 0x92248654, 0x486F1909, 0x92939F5C};
  static constexpr Link kReadCall{0x922A65E0, 0x922A6668, 0x4856B4D1, 0x92811B38};
  static constexpr Link kStateImport{0x922490B8, 0x922490E0, 0x486F0E7D, 0x92939F5C};
  static constexpr uint32_t kInitCodeBytes = 0x134, kStateCodeBytes = 0x64, kReadCodeBytes = 0xFC;
  static constexpr char kInitCodeHash[] =
      "c016e233c47195288a609cb585e4fd1f51f46fc359d9f94b5ff201ceaee2f0ec";
  static constexpr char kStateCodeHash[] =
      "01868832095ae22315829087c097875381899c7955b163cc591756fac516ee80";
  static constexpr char kReadCodeHash[] =
      "9a8a114f9f6c0f7a2683a709b04ab2e57c020be06c85eab90a9396946f215888";

  static const NativeMediaQueryFamily& Family() noexcept;
  static constexpr bool MatchesCreate(std::span<const uint32_t, 8> args) noexcept {
    return args[0] == UINT32_MAX && args[1] == kNativeMediaApp && args[2] == kRead &&
           args[3] == kClose && args[4] == kWorkspaceBytes &&
           args[5] == NativeMediaDashMusicSetup::kTrackCapacity &&
           args[6] == 0x20000001 && NativeMediaDashMusicSetup::Fits(args[7], 4);
  }
  static constexpr bool MatchesRead(
      uint32_t owner, std::span<const uint32_t, 6> args) noexcept {
    return NativeMediaDashMusicSetup::Fits(owner, kCountOffset + 4) &&
           args[0] && !args[1] && args[2] == owner + kRowsOffset &&
           args[3] == kRowsBytes && args[4] == owner + kCountOffset && !args[5];
  }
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
      case NativeMediaDashMusicQuery::kSongRead: return 0x81866B50;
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
      case NativeMediaDashMusicQuery::kSongRead: return 0x7C;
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
