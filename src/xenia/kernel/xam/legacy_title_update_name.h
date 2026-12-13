/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_NAME_H_
#define XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_NAME_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace xe::kernel::xam {

// 17559 XAM cache type 0x0B. A zero media selector is the all-media
// cache key. A packed update's execution metadata can still restrict it
// to one Media ID.
struct LegacyTitleUpdateName {
  uint32_t title_id;
  uint64_t key;
  uint64_t revision;

  uint32_t base_version() const { return static_cast<uint32_t>(key >> 32); }
  uint32_t media_selector() const { return static_cast<uint32_t>(key); }

  // The installer may see an unset Media ID in either field. When both
  // fields identify a media, they must agree.
  bool MatchesContainer(uint32_t package_title_id,
                        uint32_t package_media_id) const {
    return title_id == package_title_id &&
           (!package_media_id || !media_selector() ||
            media_selector() == package_media_id);
  }

  // A zero selector can match any media in this layer, but a declared
  // package Media ID must also be checked against the running executable.
  bool MatchesBase(uint32_t executable_title_id, uint32_t executable_version,
                   uint32_t executable_media_id) const {
    return title_id == executable_title_id &&
           base_version() == executable_version &&
           (!media_selector() || media_selector() == executable_media_id);
  }

  // Cache lookup reports a 64-bit revision. A XEX delta can explain that
  // revision only when its exact 32-bit source and target are represented.
  bool MatchesDelta(uint32_t source_version, uint32_t target_version) const {
    return source_version == base_version() && target_version == revision &&
           target_version > source_version;
  }

  static bool HasPrefix(std::string_view name) {
    return name.size() >= 3 && (name[0] == 'T' || name[0] == 't') &&
           (name[1] == 'U' || name[1] == 'u') && name[2] == '_';
  }

  static std::optional<LegacyTitleUpdateName> Parse(std::string_view name) {
    constexpr std::size_t kTitleWidth = 7;
    constexpr std::size_t kKeyWidth = 13;
    constexpr std::size_t kRevisionWidth = 13;
    constexpr std::size_t kTitleOffset = 3;
    constexpr std::size_t kKeyOffset = kTitleOffset + kTitleWidth + 1;
    constexpr std::size_t kRevisionOffset = kKeyOffset + kKeyWidth + 1;
    if (name.size() != kRevisionOffset + kRevisionWidth || !HasPrefix(name) ||
        name[kKeyOffset - 1] != '_' || name[kRevisionOffset - 1] != '.') {
      return std::nullopt;
    }
    const auto title = DecodeField(name.substr(kTitleOffset, kTitleWidth));
    const auto key = DecodeField(name.substr(kKeyOffset, kKeyWidth));
    const auto revision =
        DecodeField(name.substr(kRevisionOffset, kRevisionWidth));
    if (!title || !*title || *title > std::numeric_limits<uint32_t>::max() ||
        !key || !revision) {
      return std::nullopt;
    }
    return LegacyTitleUpdateName{static_cast<uint32_t>(*title), *key,
                                 *revision};
  }

 private:
  static std::optional<uint64_t> DecodeField(std::string_view field) {
    constexpr std::string_view kAlphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUV";
    uint64_t value = 0;
    for (char character : field) {
      if (character >= 'a' && character <= 'v') {
        character -= 'a' - 'A';
      }
      const auto digit = kAlphabet.find(character);
      if (digit == std::string_view::npos ||
          value > (std::numeric_limits<uint64_t>::max() >> 5)) {
        return std::nullopt;
      }
      value = (value << 5) | digit;
    }
    return value;
  }
};

}  // namespace xe::kernel::xam

#endif  // XENIA_KERNEL_XAM_LEGACY_TITLE_UPDATE_NAME_H_
