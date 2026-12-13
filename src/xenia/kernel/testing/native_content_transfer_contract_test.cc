/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_content_transfer_dispatch.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/byte_order.h"
#include "xenia/vfs/devices/stfs_xbox.h"

namespace xe::kernel::test {
namespace {

using Packet = std::array<uint8_t, NativeContentTransferRequest::kPacketBytes>;
using Kind = NativeContentTransferKind;
static_assert(offsetof(xe::vfs::XContentMetadata, flags) == 0x13CD);
static_assert(offsetof(xe::vfs::XContentMetadata, device_id) == 0xB9);

template <typename T>
void PutWire(uint8_t* bytes, T host_value) {
  const xe::be<T> value(host_value);
  std::memcpy(bytes, &value, sizeof(value));
}

Packet TransferPacket() {
  Packet packet{};
  PutWire<uint64_t>(packet.data(), 0xE0000123456789AB);
  PutWire<uint32_t>(packet.data() + 8, 0xF1000002);
  PutWire<uint32_t>(packet.data() + 0x10, 0xF1000001);
  PutWire<uint32_t>(packet.data() + 0x14, 0x00000001);
  packet[0x118] = 0x80;
  packet[0x119] = 'S';
  packet[0x141] = 'Z';
  packet[0x142] = 0xDE;
  PutWire<uint64_t>(packet.data() + 0x148, 0xE000098765432100);
  PutWire<uint32_t>(packet.data() + 0x150, 0x584E07D2);
  packet[0x20F] = 0x40;
  PutWire<uint32_t>(packet.data() + 0x210, 0x20040E0);
  PutWire<uint32_t>(packet.data() + 0x214, 7);
  PutWire<uint32_t>(packet.data() + 0x218, 0x922FDB00);
  PutWire<uint32_t>(packet.data() + 0x21C, 0x2004000);
  PutWire<uint32_t>(packet.data() + 0x220, 0xB1234567);
  return packet;
}

// Detached parser fixture. This does not enter the provenance ledger, expose
// a provider, acquire a Task, or hold a source.
NativeXmsgProvenance::DispatchFact Dispatch(const Packet& packet) {
  NativeXmsgProvenance::DispatchFact fact{};
  fact.delivery = NativeXmsgProvenance::Delivery::kQueuedTask;
  fact.app = 0xFE;
  fact.message = 0x2000C;
  fact.original_argument_bytes = fact.copied_argument_bytes = 0x228;
  xe::be<uint32_t> overlap;
  std::memcpy(&overlap, packet.data() + 0x210, sizeof(overlap));
  fact.original_overlap = overlap.get();
  fact.envelope = 0x30000000;
  fact.copied_argument = fact.envelope + 0x1C;
  fact.native_overlap =
      fact.original_overlap ? fact.original_overlap : 0x2FFF2040;
  fact.provider_callback = 0x816BD930;
  fact.provider_message = 0x80000007;
  fact.provider_argument = fact.envelope;
  fact.task.emplace();
  fact.copied_bytes = std::make_shared<const std::vector<uint8_t>>(
      packet.begin(), packet.end());
  return fact;
}

}  // namespace

TEST_CASE("Native Dash content transfer matches the two actual 17559 links",
          "[native_content_transfer]") {
  REQUIRE(NativeDashContentTransferAtLink(0x922FEEE8, 0x922FF860, 0x4863BECD,
                                          0x9293B72C) == Kind::kMove);
  REQUIRE(NativeDashContentTransferAtLink(0x922FEEE8, 0x922FF8B0, 0x4863BE5D,
                                          0x9293B70C) == Kind::kCopy);
  CHECK_FALSE(NativeDashContentTransferAtLink(0x922FEEE8, 0x922FF8B0,
                                              0x4863BE5D, 0x9293B72C));
  CHECK_FALSE(NativeDashContentTransferAtLink(0x922FEEE8, 0x922FF8B0,
                                              0x4863BE5C, 0x9293B70C));
  CHECK_FALSE(NativeDashContentTransferAtLink(0x922FEEE4, 0x922FF8B0,
                                              0x4863BE5D, 0x9293B70C));
}

TEST_CASE("Native content transfer preserves the complete source and options",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  auto parsed = DecodeNativeContentTransfer(packet);
  REQUIRE(parsed);
  CHECK(parsed->kind == Kind::kMove);
  CHECK(parsed->destination_xuid == 0xE0000123456789AB);
  CHECK(parsed->destination_device == 0xF1000002);
  CHECK(parsed->source_device() == 0xF1000001);
  CHECK(parsed->source_content_type() == 1);
  CHECK(parsed->source_xuid() == 0xE000098765432100);
  CHECK(parsed->source_title_id() == 0x584E07D2);
  CHECK(parsed->source_file_name_bytes()[0] == 0x80);
  CHECK(parsed->source_file_name_bytes()[41] == 'Z');
  CHECK(parsed->source_row[0x132] == 0xDE);
  CHECK(parsed->source_row.back() == 0x40);
  CHECK(parsed->original_overlap == 0x20040E0);
  CHECK(parsed->progress_callback == 0x922FDB00);
  CHECK(parsed->progress_context == 0x2004000);
  CHECK(parsed->forwarded_word == 0xB1234567);

  alignas(8) std::array<uint8_t, NativeContentTransferRequest::kPacketBytes + 1>
      odd_address{};
  std::copy(packet.begin(), packet.end(), odd_address.begin() + 1);
  const auto unaligned =
      DecodeNativeContentTransfer(std::span(odd_address).subspan(1));
  REQUIRE(unaligned);
  CHECK(unaligned->source_row == parsed->source_row);
  CHECK(unaligned->destination_xuid == parsed->destination_xuid);

  PutWire<uint64_t>(packet.data(), 0);
  PutWire<uint32_t>(packet.data() + 8, 0);
  packet[0x217] = 4;
  parsed = DecodeNativeContentTransfer(packet);
  REQUIRE(parsed);
  CHECK(parsed->kind == Kind::kCopy);
  CHECK(parsed->destination_xuid == 0);
  CHECK_FALSE(parsed->destination_device);
  packet[0x217] = 2;
  parsed = DecodeNativeContentTransfer(packet);
  REQUIRE(parsed);
  CHECK_FALSE(parsed->destination_xuid);
  CHECK(parsed->destination_device == 0);
}

TEST_CASE("Native content transfer rejects a noncanonical wrapper packet",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  CHECK_FALSE(DecodeNativeContentTransfer(std::span(packet).first(0x210)));
  auto extended = std::vector<uint8_t>(packet.begin(), packet.end());
  extended.push_back(0);
  CHECK_FALSE(DecodeNativeContentTransfer(extended));

  for (const size_t offset : {0xC, 0x224}) {
    packet[offset] = 1;
    CHECK_FALSE(DecodeNativeContentTransfer(packet));
    packet[offset] = 0;
  }
  for (const uint8_t flags : {0x0F, 0x01, 0x02, 0x04}) {
    packet[0x217] = flags;
    CHECK_FALSE(DecodeNativeContentTransfer(packet));
  }
}

TEST_CASE("Native transfer permissions apply to each supplied destination",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  packet[0x217] = 6; // Copy, both coordinates present.
  const auto copy = DecodeNativeContentTransfer(packet);
  REQUIRE(copy);
  CHECK_FALSE(SelectNativeContentTransferTarget(*copy, 0x03));
  CHECK_FALSE(SelectNativeContentTransferTarget(*copy, 0x80));
  CHECK_FALSE(SelectNativeContentTransferTarget(*copy, 0x40));
  CHECK_FALSE(SelectNativeContentTransferTarget(*copy, 0xE0));
  const auto permitted = SelectNativeContentTransferTarget(*copy, 0xC0);
  REQUIRE(permitted);
  CHECK(permitted->device == *copy->destination_device);
  CHECK(permitted->xuid == *copy->destination_xuid);
  CHECK_FALSE(permitted->requires_native_source_preparation);

  PutWire<uint64_t>(packet.data(), 0);
  packet[0x217] = 3; // Move, only the device is supplied.
  const auto move = DecodeNativeContentTransfer(packet);
  REQUIRE(move);
  const auto special = SelectNativeContentTransferTarget(*move, 0x20);
  REQUIRE(special);
  CHECK(special->requires_native_source_preparation);
  CHECK(special->device == *move->destination_device);
  CHECK(special->xuid == move->source_xuid());
  CHECK_FALSE(SelectNativeContentTransferTarget(*move, 0x80));

  PutWire<uint32_t>(packet.data() + 8, 0);
  const auto explicit_zero = DecodeNativeContentTransfer(packet);
  REQUIRE(explicit_zero);
  CHECK_FALSE(SelectNativeContentTransferTarget(*explicit_zero, 0x00));
  const auto zero = SelectNativeContentTransferTarget(*explicit_zero, 0x40);
  REQUIRE(zero);
  CHECK(zero->device == 0);

  packet[0x217] = 4; // Copy, only profile is supplied, explicitly zero.
  const auto profile = DecodeNativeContentTransfer(packet);
  REQUIRE(profile);
  CHECK_FALSE(SelectNativeContentTransferTarget(*profile, 0x40));
  const auto profile_target = SelectNativeContentTransferTarget(*profile, 0x80);
  REQUIRE(profile_target);
  CHECK(profile_target->xuid == 0);
  CHECK(profile_target->device == profile->source_device());
}

TEST_CASE("Native transfer Task wire validates the actual copied argument",
          "[native_content_transfer]") {
  const auto packet = TransferPacket();
  const auto fact = Dispatch(packet);
  REQUIRE(ParseObservedNativeContentTransfer(fact, packet, Kind::kMove));
  CHECK_FALSE(ParseObservedNativeContentTransfer(fact, packet, Kind::kCopy));

  auto changed = packet;
  for (const size_t offset : {0x31, 0x210, 0x21C, 0x220}) {
    changed[offset] ^= 1;
    CHECK_FALSE(ParseObservedNativeContentTransfer(fact, changed, Kind::kMove));
    changed[offset] ^= 1;
  }
  auto mismatch = fact;
  mismatch.provider_argument = fact.copied_argument;
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
  mismatch = fact;
  mismatch.native_overlap += 4;
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
  mismatch = fact;
  mismatch.original_overlap = mismatch.native_overlap = 0x20050E0;
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
  mismatch = fact;
  mismatch.task.reset();
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
  mismatch = fact;
  mismatch.delivery = NativeXmsgProvenance::Delivery::kDirectInProcess;
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
  mismatch = fact;
  mismatch.message = 0x2000D;
  CHECK_FALSE(
      ParseObservedNativeContentTransfer(mismatch, packet, Kind::kMove));
}

TEST_CASE("Synchronous native transfer retains the distinct Start overlap",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  PutWire<uint32_t>(packet.data() + 0x210, 0);
  auto fact = Dispatch(packet);
  fact.delivery = NativeXmsgProvenance::Delivery::kInlineTask;
  REQUIRE(ParseObservedNativeContentTransfer(fact, packet, Kind::kMove));
  fact.native_overlap = 0;
  CHECK_FALSE(ParseObservedNativeContentTransfer(fact, packet, Kind::kMove));
}

}  // namespace xe::kernel::test
