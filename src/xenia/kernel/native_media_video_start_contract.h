/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_MEDIA_VIDEO_START_CONTRACT_H_
#define XENIA_KERNEL_NATIVE_MEDIA_VIDEO_START_CONTRACT_H_

#include <array>
#include <cstdint>
#include <span>

namespace xe::kernel {

// Stock 17559 VideoScene's selected local VideoContent row. This describes
// original guest inputs only and does not authorize a source or File.
struct NativeMediaDashVideoStart {
  static constexpr uint32_t kParent = 0x922AD9B0;
  static constexpr uint32_t kParentCall = 0x922ADA08;
  static constexpr uint32_t kParentReturn = kParentCall + 4;
  static constexpr uint32_t kCaller = 0x92247E48;
  static constexpr uint32_t kCall = 0x92247EAC;
  static constexpr uint32_t kCallWord = 0x486F31E1;
  static constexpr uint32_t kThunk = 0x9293B08C;
  static constexpr uint32_t kAccessorCall = 0x92247EBC;
  static constexpr uint32_t kStartEx = 0x816A2CF0;
  static constexpr uint32_t kTlsStore = 0x81721A70;
  static constexpr uint32_t kTlsStoreReturned = 0x816A2F18;
  static constexpr uint32_t kApp = 0xFA;
  static constexpr uint32_t kMessage = 0x70057;
  static constexpr uint32_t kDescriptorBytes = 0x3F8;
  static constexpr uint32_t kResultBytes = 0xC0C;
  static constexpr uint32_t kPrivateOptions = 0x00080002;
  static constexpr uint32_t kCallerDepth = 0x80;
  static constexpr uint32_t kSavedParentLr = 0x78;
  static constexpr uint32_t kOptions = 0x50;
  static constexpr uint32_t kPayload = 0x60;
  static constexpr uint32_t kPayloadBytes = 0x14;

  static constexpr bool MatchesLink(uint32_t function, uint32_t instruction,
                                    uint32_t word, uint32_t target) noexcept {
    return function == kCaller && instruction == kCall &&
           word == kCallWord && target == kThunk;
  }

  static constexpr uint32_t Filter(uint32_t descriptor_flags) noexcept {
    if (descriptor_flags & 0x10) return 0x10;
    if (descriptor_flags & 0x10000) return 0x10000;
    if (descriptor_flags & 0x2000) return 0x2000;
    return 0;
  }

  static constexpr bool Fits(uint32_t address, uint32_t bytes) noexcept {
    return address && !(address & 3) &&
           uint64_t(address) + bytes <= (uint64_t{1} << 32);
  }

  static constexpr bool MatchesArguments(uint32_t caller_sp,
      std::span<const uint32_t, 6> args,
      std::span<const uint32_t, 2> options) noexcept {
    return !(caller_sp & 15) && Fits(caller_sp, kCallerDepth) &&
           args[0] == kApp && args[1] == kMessage && !args[2] &&
           args[3] == caller_sp + kPayload && args[4] == kPayloadBytes &&
           args[5] == caller_sp + kOptions && options[0] == kPrivateOptions && !options[1];
  }

  static constexpr bool MatchesPayload(uint32_t caller_sp, uint32_t parent_return,
      uint32_t descriptor, uint32_t flags, uint32_t parent_filter,
      std::span<const uint32_t, 5> words) noexcept {
    if (!Fits(caller_sp, kCallerDepth + kPayload + kResultBytes)) return false;
    const auto output = caller_sp + kCallerDepth + kPayload;
    const uint32_t filter = Filter(flags);
    return parent_return == kParentReturn && !words[0] &&
           words[1] == descriptor && Fits(descriptor, kDescriptorBytes) &&
           filter && filter == parent_filter && words[2] == filter &&
           !words[3] && words[4] == output;
  }

  static constexpr bool MatchesCopy(uint32_t envelope, uint32_t copied_argument,
      std::span<const uint8_t> bytes, std::span<const uint32_t, 5> issued) noexcept {
    if (!Fits(envelope, 0x1C + kPayloadBytes) || copied_argument != envelope + 0x1C ||
        bytes.size() != kPayloadBytes) return false;
    for (std::size_t i = 0; i < issued.size(); ++i) {
      const auto at = i * 4;
      const auto word = (uint32_t(bytes[at]) << 24) | (uint32_t(bytes[at + 1]) << 16) |
                        (uint32_t(bytes[at + 2]) << 8) | uint32_t(bytes[at + 3]);
      if (word != issued[i]) return false;
    }
    return true;
  }
};

}  // namespace xe::kernel
#endif  // XENIA_KERNEL_NATIVE_MEDIA_VIDEO_START_CONTRACT_H_
