/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/native_content_transfer_dispatch.h"
#include "xenia/kernel/native_content_resolve.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/byte_order.h"
#include "xenia/base/content_mutation_wire.h"
#include "xenia/cpu/raw_module.h"
#include "xenia/cpu/testing/util.h"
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
  fact.original_argument = 0x2004200;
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
  const auto parse = [&](const auto& dispatch, const Packet& current,
                         Kind kind = Kind::kMove) {
    return ParseObservedNativeContentTransfer(dispatch, fact.copied_argument,
                                              current, packet, kind);
  };
  REQUIRE(parse(fact, packet));
  CHECK_FALSE(parse(fact, packet, Kind::kCopy));
  CHECK_FALSE(ParseObservedNativeContentTransfer(fact, fact.original_argument,
                                                 packet, packet, Kind::kMove));

  auto changed = packet;
  for (const size_t offset : {0x31, 0x210, 0x21C, 0x220}) {
    changed[offset] ^= 1;
    CHECK_FALSE(parse(fact, changed));
    changed[offset] ^= 1;
  }
  auto mismatch = fact;
  mismatch.provider_argument = fact.copied_argument;
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  mismatch.native_overlap += 4;
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  mismatch.original_overlap = mismatch.native_overlap = 0x20050E0;
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  mismatch.task.reset();
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  mismatch.delivery = NativeXmsgProvenance::Delivery::kDirectInProcess;
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  mismatch.message = 0x2000D;
  CHECK_FALSE(parse(mismatch, packet));
  mismatch = fact;
  changed[0x200] ^= 1;
  mismatch.copied_bytes = std::make_shared<const std::vector<uint8_t>>(
      changed.begin(), changed.end());
  CHECK_FALSE(parse(mismatch, changed));
}

TEST_CASE("Synchronous native transfer retains the distinct Start overlap",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  PutWire<uint32_t>(packet.data() + 0x210, 0);
  auto fact = Dispatch(packet);
  fact.delivery = NativeXmsgProvenance::Delivery::kInlineTask;
  REQUIRE(ParseObservedNativeContentTransfer(fact, fact.copied_argument, packet,
                                              packet, Kind::kMove));
  fact.native_overlap = 0;
  CHECK_FALSE(ParseObservedNativeContentTransfer(fact, fact.copied_argument,
                                                 packet, packet, Kind::kMove));
}

TEST_CASE("Direct SYSTEM transfer retains the original Request argument",
          "[native_content_transfer]") {
  auto packet = TransferPacket();
  PutWire<uint32_t>(packet.data() + 0x210, 0);
  auto fact = Dispatch(packet);
  fact.delivery = NativeXmsgProvenance::Delivery::kDirectInProcess;
  fact.task.reset();
  fact.envelope = fact.copied_argument = fact.native_overlap = 0;
  fact.copied_bytes.reset();
  fact.provider_message = fact.message;
  fact.provider_argument = fact.original_argument;
  const auto parse = [&](const auto& dispatch, uint32_t worker,
                         const Packet& current) {
    return ParseObservedNativeContentTransfer(dispatch, worker, current,
                                              packet, Kind::kMove);
  };
  REQUIRE(parse(fact, fact.original_argument, packet));
  CHECK_FALSE(parse(fact, fact.original_argument + 4, packet));
  auto changed = packet;
  changed[0x31] ^= 1;
  CHECK_FALSE(parse(fact, fact.original_argument, changed));
  auto mismatch = fact;
  mismatch.task.emplace();
  CHECK_FALSE(parse(mismatch, fact.original_argument, packet));
  mismatch = fact;
  mismatch.original_overlap = 0x20040E0;
  CHECK_FALSE(parse(mismatch, fact.original_argument, packet));
  mismatch = fact;
  mismatch.provider_message = 0x80000007;
  CHECK_FALSE(parse(mismatch, fact.original_argument, packet));
}

TEST_CASE("Native transfer passes file counters, live handles and callback context",
          "[native_content_transfer]") {
  using Arg = xe::cpu::GuestCallArgument;
  using Reason = NativeContentTransferProgressReason;
  using Decision = NativeContentTransferProgressDecision;
  const auto request = DecodeNativeContentTransfer(TransferPacket());
  REQUIRE(request);
  NativeContentTransferFileProgress progress{
      0x203040506ULL, 0, Reason::kStreamSwitch, 0xF0000020, 0xF0000024};
  auto args = PackNativeContentTransferProgress(*request, progress);
  REQUIRE(args);
  CHECK((*args)[1].bits == 0);
  CHECK((*args)[5].bits == 1);
  progress.bytes_transferred = 0x102030405ULL;
  progress.reason = Reason::kChunkFinished;
  args = PackNativeContentTransferProgress(*request, progress);
  REQUIRE(args);
  const std::array<uint64_t, 9> expected{
      0x203040506ULL, 0x102030405ULL, 0x203040506ULL, 0x102030405ULL,
      1, 0, 0xF0000020, 0xF0000024, 0x2004000};
  for (size_t i = 0; i < expected.size(); ++i) {
    CHECK((*args)[i].kind == (i < 4 ? Arg::Kind::kUInt64Register
                                   : Arg::Kind::kUInt32));
    CHECK((*args)[i].bits == expected[i]);
  }
  progress.source_handle = 0;
  CHECK_FALSE(PackNativeContentTransferProgress(*request, progress));
  progress.source_handle = 0xF0000020;
  progress.bytes_transferred = progress.file_bytes + 1;
  CHECK_FALSE(PackNativeContentTransferProgress(*request, progress));
  progress.bytes_transferred = 1;
  progress.reason = Reason::kStreamSwitch;
  CHECK_FALSE(PackNativeContentTransferProgress(*request, progress));
  progress.file_bytes = progress.bytes_transferred = 0;
  CHECK(PackNativeContentTransferProgress(*request, progress));
  CHECK(DecodeNativeContentTransferProgressResult(0) == Decision::kContinue);
  CHECK(DecodeNativeContentTransferProgressResult(3) == Decision::kQuietCurrentFile);
  CHECK(DecodeNativeContentTransferProgressResult(1) == Decision::kAbort);
  CHECK(DecodeNativeContentTransferProgressResult(2) == Decision::kAbort);
  CHECK(DecodeNativeContentTransferProgressResult(0xFFFFFFFF) == Decision::kAbort);
}

TEST_CASE("The stock Dashboard transfer callback consumes the native PPC frame",
          "[.native_transfer_stock]") {
  const auto* path = std::getenv("XENIA_TEST_NATIVE_TRANSFER_DASH");
  REQUIRE(path);
  constexpr uint32_t callback = 0x922FDB00;
  constexpr uint32_t image_base = 0x92000000;
  constexpr uint32_t code_page = callback & ~0xFFFu;
  std::array<uint8_t, 0x40> code{};
  std::ifstream image(path, std::ios::binary);
  REQUIRE(image.seekg(callback - image_base));
  REQUIRE(image.read(reinterpret_cast<char*>(code.data()), code.size()));
  const std::array<uint8_t, 32> expected_digest{
      0xF5, 0x3D, 0x09, 0x24, 0x02, 0xA1, 0x67, 0x5E,
      0xD1, 0xE8, 0x04, 0x32, 0x3F, 0xE9, 0x21, 0xA1,
      0xD4, 0xAD, 0x2C, 0x78, 0x40, 0x03, 0x5D, 0xF0,
      0x7E, 0x24, 0x59, 0x62, 0x2F, 0x14, 0xC9, 0x98};
  std::error_code error;
  REQUIRE(filesystem::content_mutation_wire::Digest(code, error) == expected_digest);
  REQUIRE_FALSE(error);

  Memory memory;
  REQUIRE(memory.Initialize());
  cpu::Processor processor(&memory, nullptr);
  REQUIRE(processor.Setup(cpu::testing::CreateBackend()));
  REQUIRE(memory.LookupHeap(code_page)->AllocFixed(
      code_page, 0x1000, 0x1000,
      kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  std::memcpy(memory.TranslateVirtual(callback), code.data(), code.size());
  auto module = std::make_unique<cpu::RawModule>(&processor);
  module->SetAddressRange(callback, uint32_t(code.size()));
  REQUIRE(processor.AddModule(std::move(module)));
  constexpr uint32_t stack_size = 64 * 1024;
  const auto stack = memory.SystemHeapAlloc(stack_size);
  const auto progress_object = memory.SystemHeapAlloc(0x200);
  REQUIRE(stack);
  REQUIRE(progress_object);
  cpu::ThreadState thread(&processor, 0x100, stack + stack_size);
  auto* object = memory.TranslateVirtual<uint8_t*>(progress_object);
  std::memset(object, 0, 0x200);
  xe::store_and_swap<uint64_t>(object + 0x38, 0x1000000000ULL);
  xe::store_and_swap<uint64_t>(object + 0x40, 0x20);
  auto request = DecodeNativeContentTransfer(TransferPacket());
  REQUIRE(request);
  request->progress_context = progress_object;
  REQUIRE(request->progress_callback == callback);
  const auto invoke = [&](NativeContentTransferProgressReason reason,
                          uint64_t bytes) {
    const auto args = PackNativeContentTransferProgress(
        *request, {0x200000100, bytes, reason, 0xF0000020, 0xF0000024});
    REQUIRE(args);
    const auto result =
        cpu::ExecuteGuestCall(&processor, &thread, callback, *args);
    REQUIRE(result.executed);
    return DecodeNativeContentTransferProgressResult(uint32_t(result.value));
  };
  using Reason = NativeContentTransferProgressReason;
  using Decision = NativeContentTransferProgressDecision;
  CHECK(invoke(Reason::kStreamSwitch, 0) == Decision::kContinue);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x40) == 0);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x38) == 0x1000000000ULL);
  CHECK(invoke(Reason::kChunkFinished, 0x100000000) == Decision::kContinue);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x40) == 0x100000000ULL);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x38) == 0x1100000000ULL);
  object[0x11D] = 1;
  CHECK(invoke(Reason::kChunkFinished, 0x100000100) == Decision::kAbort);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x40) == 0x100000100ULL);
  CHECK(xe::load_and_swap<uint64_t>(object + 0x38) == 0x1100000100ULL);
}

TEST_CASE("Transfer metadata and policy cuts preserve PPC flow without a native owner",
          "[native_content_transfer]") {
  using Content = NativeContentResolve;
  constexpr uint32_t page = Content::kTransferWorker & ~0xFFFu;
  Memory memory;
  REQUIRE(memory.Initialize());
  cpu::Processor processor(&memory, nullptr);
  REQUIRE(processor.Setup(cpu::testing::CreateBackend()));
  REQUIRE(memory.LookupHeap(page)->AllocFixed(
      page, 0x1000, 0x1000, kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  constexpr uint32_t raw_reader = 0x816836D0;
  REQUIRE(memory.LookupHeap(raw_reader)->AllocFixed(
      raw_reader & ~0xFFFu, 0x1000, 0x1000,
      kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  for (uint32_t at = Content::kTransferWorker; at <= Content::kTransferWorkerExit + 4; at += 4) {
    xe::store_and_swap<uint32_t>(memory.TranslateVirtual(at), 0x60000000);  // nop
  }
  const auto emit = [&](uint32_t at, uint32_t word) {
    xe::store_and_swap<uint32_t>(memory.TranslateVirtual(at), word);
  };
  emit(Content::kTransferWorker, 0x7C0802A6);  // mflr r0
  emit(Content::kTransferMetadataCall, Content::kTransferMetadataCallWord);
  emit(Content::kTransferPolicy, Content::kTransferPolicyWord);
  emit(Content::kTransferPolicy + 4, 0x3863002A);  // addi r3,r3,42
  emit(Content::kTransferWorkerExit, 0x7C0803A6);  // mtlr r0
  emit(Content::kTransferWorkerExit + 4, 0x4E800020);  // blr
  emit(raw_reader, 0x38600015);  // li r3,21
  emit(raw_reader + 4, 0x4E800020);  // blr
  auto reader_module = std::make_unique<cpu::RawModule>(&processor);
  reader_module->SetAddressRange(raw_reader, 8);
  REQUIRE(processor.AddModule(std::move(reader_module)));
  auto module = std::make_unique<cpu::RawModule>(&processor);
  module->SetAddressRange(Content::kTransferWorker,
                          Content::kTransferWorkerExit + 8 - Content::kTransferWorker);
  REQUIRE(processor.AddModule(std::move(module)));
  constexpr uint32_t stack_size = 64 * 1024;
  const uint32_t stack = memory.SystemHeapAlloc(stack_size);
  REQUIRE(stack);
  cpu::ThreadState thread(&processor, 0x100, stack + stack_size);
  thread.context()->scratch = 1;
  const auto result = cpu::ExecuteGuestCall(&processor, &thread, Content::kTransferWorker, {});
  REQUIRE(result.executed);
  CHECK(thread.context()->scratch == 0);
  CHECK(result.value == 63);
}

TEST_CASE("FE transfer return is observed from a separately translated arm",
          "[native_content_transfer]") {
  using Content = NativeContentResolve;
  constexpr uint32_t arm = Content::kTransferWorkerLink - 8;
  constexpr uint32_t target = 0x81687F30;
  constexpr uint32_t page = arm & ~0xFFFu;
  Memory memory;
  REQUIRE(memory.Initialize());
  cpu::Processor processor(&memory, nullptr);
  REQUIRE(processor.Setup(cpu::testing::CreateBackend()));
  REQUIRE(memory.LookupHeap(page)->AllocFixed(
      page, 0x1000, 0x1000, kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  const auto emit = [&](uint32_t address, uint32_t word) {
    xe::store_and_swap<uint32_t>(memory.TranslateVirtual(address), word);
  };
  for (uint32_t address = arm; address < target; address += 4) {
    emit(address, 0x60000000);  // nop
  }
  emit(arm, 0x38600015);  // li r3,21
  emit(Content::kTransferWorkerLink, Content::kTransferWorkerLinkWord);
  emit(target, 0x4E800020);  // blr
  auto module = std::make_unique<cpu::RawModule>(&processor);
  module->SetAddressRange(arm, target + 4 - arm);
  REQUIRE(processor.AddModule(std::move(module)));
  constexpr uint32_t stack_size = 64 * 1024;
  const uint32_t stack = memory.SystemHeapAlloc(stack_size);
  REQUIRE(stack);
  cpu::ThreadState thread(&processor, 0x100, stack + stack_size);
  const auto result = cpu::ExecuteGuestCall(&processor, &thread, arm, {});
  REQUIRE(result.executed);
  CHECK(result.value == 21);
  CHECK(thread.context()->scratch == Content::kTransferWorkerLink);
}

}  // namespace xe::kernel::test
