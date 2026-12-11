/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2024 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_UTIL_CRYPTO_UTILS_H_
#define XENIA_KERNEL_UTIL_CRYPTO_UTILS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace xe {
namespace kernel {
namespace util {

const uint8_t* GetXeKey(uint32_t idx, bool devkit = false);

void RC4(const uint8_t* key, uint32_t key_size_in, const uint8_t* data,
         uint32_t data_size, uint8_t* out, uint32_t out_size);

// The Account member begins with a 16-byte authentication tag and an
// encrypted 8-byte confounder followed by the 0x17C-byte Account record.
inline constexpr std::size_t kAccountPayloadSize = 0x17C;
inline constexpr std::size_t kAccountEnvelopeSize = 0x194;
inline constexpr std::size_t kAccountConfounderSize = 8;
using AccountPayload = std::array<uint8_t, kAccountPayloadSize>;
using AccountEnvelope = std::array<uint8_t, kAccountEnvelopeSize>;
using AccountConfounder = std::array<uint8_t, kAccountConfounderSize>;

bool DecodeAccount(std::span<const uint8_t, kAccountEnvelopeSize> input,
                   std::span<uint8_t, kAccountPayloadSize> output,
                   bool devkit);
void EncodeAccount(std::span<const uint8_t, kAccountPayloadSize> input,
                   std::span<uint8_t, kAccountEnvelopeSize> output,
                   const AccountConfounder& confounder, bool devkit);

}  // namespace util
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_UTIL_CRYPTO_UTILS_H_
