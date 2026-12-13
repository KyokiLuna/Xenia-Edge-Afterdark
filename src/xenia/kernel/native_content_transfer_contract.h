/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_CONTRACT_H_
#define XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_CONTRACT_H_

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "xenia/cpu/guest_call_abi.h"

namespace xe::kernel {

enum class NativeContentTransferKind { kCopy, kMove };

struct NativeContentTransferRequest {
  static constexpr uint32_t kApp = 0xFE;
  static constexpr uint32_t kMessage = 0x2000C;
  static constexpr uint32_t kPacketBytes = 0x228;
  static constexpr uint32_t kSourceBytes = 0x200;

  NativeContentTransferKind kind;
  // A supplied field can be zero. Only the original flags determine presence.
  std::optional<uint64_t> destination_xuid;
  std::optional<uint32_t> destination_device;
  std::array<uint8_t, kSourceBytes> source_row;
  uint32_t original_overlap;
  uint32_t progress_callback;
  uint32_t progress_context;
  uint32_t forwarded_word;

  uint32_t source_device() const noexcept;
  uint32_t source_content_type() const noexcept;
  uint64_t source_xuid() const noexcept;
  uint32_t source_title_id() const noexcept;
  std::span<const uint8_t, 42> source_file_name_bytes() const noexcept;
};

// This byte belongs to the source's original content metadata (offset 13CD).
// The worker evaluates it after the stock privilege and Move preparation
// probes. A source-row flag or a synthesized catalog header is not the byte.
struct NativeContentTransferTarget {
  uint64_t xuid;
  uint32_t device;
  bool requires_native_source_preparation;
};

std::optional<NativeContentTransferTarget> SelectNativeContentTransferTarget(
    const NativeContentTransferRequest& request,
    uint8_t effective_source_attributes) noexcept;

// Matches original Flash Dash branch bytes. A match alone grants no title,
// module, source, profile or transaction authority.
std::optional<NativeContentTransferKind> NativeDashContentTransferAtLink(
    uint32_t function, uint32_t instruction, uint32_t word,
    uint32_t target) noexcept;

// Decode the exact packet emitted by the two original 17559 wrappers. The
// complete guest source row is retained. No guest address is dereferenced.
std::optional<NativeContentTransferRequest> DecodeNativeContentTransfer(
    std::span<const uint8_t> packet) noexcept;

enum class NativeContentTransferProgressReason : uint32_t {
  kChunkFinished = 0,
  kStreamSwitch = 1,
};

// One real file copy, including the original pair of live guest file handles.
// The native worker starts a fresh stream for every file, including empty files.
struct NativeContentTransferFileProgress {
  uint64_t file_bytes;
  uint64_t bytes_transferred;
  NativeContentTransferProgressReason reason;
  uint32_t source_handle;
  uint32_t destination_handle;
};

std::optional<std::array<cpu::GuestCallArgument, 9>>
PackNativeContentTransferProgress(const NativeContentTransferRequest&,
                                  const NativeContentTransferFileProgress&) noexcept;

enum class NativeContentTransferProgressDecision {
  kContinue,
  kQuietCurrentFile,
  kAbort,
};

NativeContentTransferProgressDecision DecodeNativeContentTransferProgressResult(
    uint32_t result) noexcept;

}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_CONTRACT_H_
