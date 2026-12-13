/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_content_transfer_dispatch.h"

#include <algorithm>
#include <cstring>

#include "xenia/base/byte_order.h"

namespace xe::kernel {
namespace {

constexpr uint32_t kDashCaller = 0x922FEEE8;
constexpr uint32_t kDestinationDevice = 0x2;
constexpr uint32_t kDestinationXuid = 0x4;
constexpr uint32_t kMove = 0x1;
constexpr uint8_t kProfileTransfer = 0x80;
constexpr uint8_t kDeviceTransfer = 0x40;
constexpr uint8_t kMoveOnlyTransfer = 0x20;

template <typename T>
T ReadWire(const uint8_t* bytes) noexcept {
  xe::be<T> value;
  std::memcpy(&value, bytes, sizeof(value));
  return value.get();
}

}  // namespace

uint32_t NativeContentTransferRequest::source_device() const noexcept {
  return ReadWire<uint32_t>(source_row.data());
}

uint32_t NativeContentTransferRequest::source_content_type() const noexcept {
  return ReadWire<uint32_t>(source_row.data() + 4);
}

uint64_t NativeContentTransferRequest::source_xuid() const noexcept {
  return ReadWire<uint64_t>(source_row.data() + 0x138);
}

uint32_t NativeContentTransferRequest::source_title_id() const noexcept {
  return ReadWire<uint32_t>(source_row.data() + 0x140);
}

std::span<const uint8_t, 42>
NativeContentTransferRequest::source_file_name_bytes() const noexcept {
  return std::span<const uint8_t, kSourceBytes>(source_row)
      .subspan<0x108, 42>();
}

std::optional<NativeContentTransferTarget> SelectNativeContentTransferTarget(
    const NativeContentTransferRequest& request,
    uint8_t effective_source_attributes) noexcept {
  // Original worker 816863D4..81686474. Its authorization uses field
  // presence, so explicitly supplying the same or zero value still needs the
  // matching transfer permission. Move-only source preparation precedes the
  // actual destination writes and must be owned by the native worker.
  const bool move_only = effective_source_attributes & kMoveOnlyTransfer;
  if ((move_only && request.kind != NativeContentTransferKind::kMove) ||
      (request.destination_device &&
       !(effective_source_attributes & kDeviceTransfer) && !move_only) ||
      (request.destination_xuid &&
       !(effective_source_attributes & kProfileTransfer))) {
    return std::nullopt;
  }
  return NativeContentTransferTarget{
      request.destination_xuid.value_or(request.source_xuid()),
      request.destination_device.value_or(request.source_device()),
      move_only,
  };
}

std::optional<NativeContentTransferKind> NativeDashContentTransferAtLink(
    uint32_t function, uint32_t instruction, uint32_t word,
    uint32_t target) noexcept {
  if (function != kDashCaller) {
    return std::nullopt;
  }
  if (instruction == 0x922FF860 && word == 0x4863BECD && target == 0x9293B72C) {
    return NativeContentTransferKind::kMove;
  }
  if (instruction == 0x922FF8B0 && word == 0x4863BE5D && target == 0x9293B70C) {
    return NativeContentTransferKind::kCopy;
  }
  return std::nullopt;
}

std::optional<NativeContentTransferRequest> DecodeNativeContentTransfer(
    std::span<const uint8_t> packet) noexcept {
  if (packet.size() != NativeContentTransferRequest::kPacketBytes) {
    return std::nullopt;
  }
  const auto word = [&](size_t at) {
    return ReadWire<uint32_t>(packet.data() + at);
  };
  const auto flags = word(0x214);
  const auto xuid = ReadWire<uint64_t>(packet.data());
  const auto device = word(8);
  const bool has_xuid = flags & kDestinationXuid;
  const bool has_device = flags & kDestinationDevice;
  if ((flags & ~(kMove | kDestinationDevice | kDestinationXuid)) ||
      (!has_xuid && !has_device) || (!has_xuid && xuid) ||
      (!has_device && device) || word(0xC) || word(0x224)) {
    return std::nullopt;
  }
  NativeContentTransferRequest result{};
  result.kind = (flags & kMove) ? NativeContentTransferKind::kMove
                                : NativeContentTransferKind::kCopy;
  if (has_xuid) {
    result.destination_xuid = xuid;
  }
  if (has_device) {
    result.destination_device = device;
  }
  std::copy_n(packet.data() + 0x10, result.source_row.size(),
              result.source_row.begin());
  result.original_overlap = word(0x210);
  result.progress_callback = word(0x218);
  result.progress_context = word(0x21C);
  result.forwarded_word = word(0x220);
  return result;
}

std::optional<std::array<cpu::GuestCallArgument, 9>>
PackNativeContentTransferProgress(
    const NativeContentTransferRequest& request,
    const NativeContentTransferFileProgress& progress) noexcept {
  using Reason = NativeContentTransferProgressReason;
  if (!request.progress_callback || !progress.source_handle ||
      !progress.destination_handle ||
      progress.bytes_transferred > progress.file_bytes ||
      (progress.reason == Reason::kStreamSwitch && progress.bytes_transferred) ||
      (progress.reason == Reason::kChunkFinished && !progress.bytes_transferred) ||
      (progress.reason != Reason::kStreamSwitch &&
       progress.reason != Reason::kChunkFinished)) {
    return std::nullopt;
  }
  using Arg = cpu::GuestCallArgument;
  // Stock 8171BBE8 / 8171BCC8. The worker copies a single stream at a
  // time and passes the same 64-bit length and offset in both counter pairs.
  return std::array{
      Arg::UInt64Register(progress.file_bytes),
      Arg::UInt64Register(progress.bytes_transferred),
      Arg::UInt64Register(progress.file_bytes),
      Arg::UInt64Register(progress.bytes_transferred),
      Arg::UInt32(1),
      Arg::UInt32(uint32_t(progress.reason)),
      Arg::UInt32(progress.source_handle),
      Arg::UInt32(progress.destination_handle),
      Arg::UInt32(request.progress_context),
  };
}

NativeContentTransferProgressDecision DecodeNativeContentTransferProgressResult(
    uint32_t result) noexcept {
  using Decision = NativeContentTransferProgressDecision;
  switch (result) {
    case 0: return Decision::kContinue;
    case 3: return Decision::kQuietCurrentFile;
    default: return Decision::kAbort;
  }
}

std::optional<NativeContentTransferRequest> ParseObservedNativeContentTransfer(
    const NativeXmsgProvenance::DispatchFact& dispatch,
    uint32_t worker_argument, std::span<const uint8_t> current_packet,
    std::span<const uint8_t> producer_packet,
    NativeContentTransferKind expected_kind) noexcept {
  constexpr auto kPacketBytes = NativeContentTransferRequest::kPacketBytes;
  constexpr uint32_t kEnvelopeHeaderBytes = 0x1C;
  constexpr uint32_t kFeCallback = 0x816BD930;
  constexpr uint32_t kExecuteRequest = 0x80000007;
  if (dispatch.app != NativeContentTransferRequest::kApp ||
      dispatch.message != NativeContentTransferRequest::kMessage ||
      dispatch.provider_callback != kFeCallback ||
      dispatch.provider_argument2 ||
      dispatch.original_argument_bytes != kPacketBytes ||
      dispatch.copied_argument_bytes != kPacketBytes ||
      !dispatch.original_argument || (dispatch.original_argument & 3) ||
      uint64_t(dispatch.original_argument) + kPacketBytes > (uint64_t{1} << 32) ||
      current_packet.size() != kPacketBytes ||
      producer_packet.size() != kPacketBytes ||
      !std::equal(current_packet.begin(), current_packet.end(),
                  producer_packet.begin())) {
    return std::nullopt;
  }
  using Delivery = NativeXmsgProvenance::Delivery;
  switch (dispatch.delivery) {
    case Delivery::kDirectInProcess:
      // Request uses direct dispatch for a SYSTEM caller with no overlap.
      // FE receives the original argument and no Task envelope.
      if (dispatch.task || dispatch.envelope || dispatch.original_overlap ||
          dispatch.native_overlap || dispatch.copied_argument ||
          dispatch.copied_bytes || dispatch.provider_message != dispatch.message ||
          dispatch.provider_argument != dispatch.original_argument ||
          worker_argument != dispatch.original_argument) {
        return std::nullopt;
      }
      break;
    case Delivery::kInlineTask:
    case Delivery::kQueuedTask:
      // XMsg's own copied bytes remain the authority even for inline Tasks
      // and synchronous requests with a native temporary overlap.
      if (!dispatch.task || !dispatch.envelope || !dispatch.native_overlap ||
          dispatch.provider_message != kExecuteRequest ||
          dispatch.provider_argument != dispatch.envelope ||
          dispatch.copied_argument !=
              uint64_t(dispatch.envelope) + kEnvelopeHeaderBytes ||
          uint64_t(dispatch.copied_argument) + kPacketBytes > (uint64_t{1} << 32) ||
          worker_argument != dispatch.copied_argument ||
          (dispatch.original_overlap &&
           dispatch.original_overlap != dispatch.native_overlap) ||
          !dispatch.copied_bytes || dispatch.copied_bytes->size() != kPacketBytes ||
          !std::equal(current_packet.begin(), current_packet.end(),
                      dispatch.copied_bytes->begin())) {
        return std::nullopt;
      }
      break;
  }
  auto request = DecodeNativeContentTransfer(current_packet);
  if (!request || request->kind != expected_kind ||
      request->original_overlap != dispatch.original_overlap) {
    return std::nullopt;
  }
  return request;
}

}  // namespace xe::kernel
