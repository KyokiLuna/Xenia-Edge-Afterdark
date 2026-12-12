/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include <array>
#include <span>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/memory.h"
#include "xenia/kernel/native_avatar_contract.h"

namespace xe::kernel::test {
namespace {

struct StockMipJob {
  // Buffer coordinates from the retained 17559 Editor run. Generation values
  // are fixture identities. The renderer's native actor must provide them.
  NativeAvatarMipJobIdentity owner{1, 2, 3, 0x4e847250};
  NativeAvatarMipAssetResult asset{
      owner, 4, 0x4e93b5f0, 0x3787c, 0xfbca5000, 0xed000, 0x4e847284, 0};
  NativeAvatarMipCall call{owner, asset.cpu, 0, 0x64000, 0xfc196000, 0x4e8472a0};
  NativeAvatarMipGpuAllocation gpu{asset.gpu_allocation, asset.gpu, 0x555000};
  std::array<uint8_t, 0x70> bytes{};

  StockMipJob() { WriteCallFields(); }

  void WriteCallFields() {
    xe::store_and_swap<uint32_t>(bytes.data() + 0x1c, asset.cpu);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x20, asset.cpu);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x24, asset.gpu);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x28, call.output);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x2c, call.capacity);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x4c, asset.native_status);
    xe::store_and_swap<uint32_t>(bytes.data() + 0x6c, call.flags);
  }

  auto Capture() const {
    return CaptureNativeAvatarMipBuffers(asset, call, gpu, bytes);
  }
};

TEST_CASE("The stock mip job keeps the GPU result and mip tail separate",
          "[kernel][native_avatar_mip_buffers]") {
  StockMipJob job;
  const auto captured = job.Capture();
  REQUIRE(captured);
  CHECK((captured->cpu_result == NativeAvatarMipRange{0x4e93b5f0, 0x3787c}));
  CHECK((captured->gpu_base == NativeAvatarMipRange{0xfbca5000, 0xed000}));
  CHECK((captured->gpu_mip_tail == NativeAvatarMipRange{0xfc196000, 0x64000}));
  CHECK((captured->overlap == NativeAvatarMipRange{0x4e8472a0, 0x1c}));
  CHECK(captured->gpu_mip_tail.address - captured->gpu_base.address -
            captured->gpu_base.bytes == 0x404000);
  job.asset.native_status = 1;
  job.WriteCallFields();
  CHECK(job.Capture());
}

TEST_CASE("Uncommitted or replaced avatar outputs cannot seed a native mip job",
          "[kernel][native_avatar_mip_buffers]") {
  StockMipJob job;
  SECTION("title changed") { ++job.call.owner.title; }
  SECTION("job address reused in the same title") { ++job.call.owner.job; }
  SECTION("engine session retired") { ++job.call.owner.session; }
  SECTION("parent allocation replaced at exactly the same virtual address") {
    ++job.gpu.generation;
  }
  SECTION("native worker returned failure") {
    job.asset.native_status = 0x80004004;
    job.WriteCallFields();
  }
  SECTION("base request is still pending") {
    xe::store_and_swap<uint32_t>(job.bytes.data() + 0x34, 0x3e5);
  }
  SECTION("guest base result does not match the observed completion") {
    xe::store_and_swap<uint32_t>(job.bytes.data() + 0x4c, 0x80004005);
  }
  SECTION("mips already submitted") { job.bytes[0x30] = 1; }
  SECTION("5E2 overlaps its old 5E1 completion") { job.call.overlap = job.asset.overlap; }
  SECTION("5E1 uses a private overlap") { job.asset.overlap += 4; }
  CHECK_FALSE(job.Capture());
}

TEST_CASE("The mip job rejects malformed or foreign ranges",
          "[kernel][native_avatar_mip_buffers]") {
  StockMipJob job;
  SECTION("short GPU parent") { --job.gpu.bytes; }
  SECTION("misaligned output") { ++job.call.output; }
  SECTION("GPU result aliases the mip tail") { job.call.output = job.asset.gpu; }
  SECTION("overflowing output") { job.call.output = 0xfffff000; }
  SECTION("overflowing CPU result") { job.asset.cpu_bytes = 0xffffffff; }
  SECTION("mip capacity is zero") { job.call.capacity = 0; }
  SECTION("base GPU capacity is zero") { job.asset.gpu_bytes = 0; }
  SECTION("CPU result overlaps the job") { job.asset.cpu = job.call.cpu = job.owner.object + 8; }
  SECTION("CPU output ends before the root table pointer") { job.asset.cpu_bytes = 0x13; }
  SECTION("current GPU parent does not start at the original allocation") { --job.gpu.base; }
  job.WriteCallFields();
  CHECK_FALSE(job.Capture());
}

TEST_CASE("The saved job fields and copied F2 mip packet must still match",
          "[kernel][native_avatar_mip_buffers]") {
  StockMipJob job;
  CHECK_FALSE(CaptureNativeAvatarMipBuffers(
      job.asset, job.call, job.gpu, std::span(job.bytes).first(0x6f)));

  const auto field = GENERATE(0x1c, 0x20, 0x24, 0x28, 0x2c, 0x6c);
  job.bytes[field + 3] ^= 1;
  CHECK_FALSE(job.Capture());

  job.call.flags = 1;
  std::array<uint8_t, 0x10> packet{};
  xe::store_and_swap<uint32_t>(packet.data(), job.call.cpu);
  xe::store_and_swap<uint32_t>(packet.data() + 4, job.call.flags);
  xe::store_and_swap<uint32_t>(packet.data() + 8, job.call.capacity);
  xe::store_and_swap<uint32_t>(packet.data() + 12, job.call.output);
  CHECK(MatchesNativeAvatarMipPacket(packet, job.call));
  CHECK_FALSE(MatchesNativeAvatarMipPacket(std::span(packet).first(0xf), job.call));
  const auto packet_word = GENERATE(0, 4, 8, 12);
  packet[packet_word + 3] ^= 1;
  CHECK_FALSE(MatchesNativeAvatarMipPacket(packet, job.call));
}

TEST_CASE("Avatar render jobs admit mips only after the exact base completion",
          "[kernel][native_avatar_mip_buffers][native_avatar_mip_job]") {
  StockMipJob job;
  NativeAvatarMipJobLedger ledger(job.owner.session, job.owner.title);
  const NativeAvatarMipRange cpu{job.asset.cpu, job.asset.cpu_bytes};
  const NativeAvatarMipRange gpu{job.asset.gpu, job.asset.gpu_bytes};
  const auto owner = ledger.Begin(job.owner.object, cpu, job.gpu);
  REQUIRE(owner);
  job.call.owner = *owner;
  CHECK_FALSE(ledger.Begin(job.owner.object, cpu, job.gpu));
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, job.bytes));
  CHECK_FALSE(ledger.AdmitBase(*owner, 0, cpu, gpu, job.asset.overlap));
  CHECK_FALSE(ledger.AdmitBase(*owner, 61, cpu, gpu, job.call.overlap));
  CHECK_FALSE(ledger.AdmitBase(*owner, 61, cpu, {gpu.address - 4, gpu.bytes}, job.asset.overlap));
  CHECK_FALSE(ledger.AdmitBase(*owner, 61, {cpu.address, cpu.bytes + 4}, gpu, job.asset.overlap));
  REQUIRE(ledger.AdmitBase(*owner, 61, cpu, gpu, job.asset.overlap));
  CHECK_FALSE(ledger.AdmitBase(*owner, 62, cpu, gpu, job.asset.overlap));
  CHECK_FALSE(ledger.CompleteBase(*owner, 62, 0));
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, job.bytes));

  REQUIRE(ledger.CompleteBase(*owner, 61, 0));
  CHECK_FALSE(ledger.CompleteBase(*owner, 61, 0));
  const NativeAvatarMipGpuAllocation other{job.gpu.generation + 1, job.gpu.base, job.gpu.bytes};
  CHECK_FALSE(ledger.AdmitMip(job.call, other, job.bytes));
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, std::span(job.bytes).first(20)));
  REQUIRE(ledger.AdmitMip(job.call, job.gpu, job.bytes));
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, job.bytes));
}

TEST_CASE("Late avatar completions and retirements cannot affect a reused job",
          "[kernel][native_avatar_mip_buffers][native_avatar_mip_job]") {
  StockMipJob job;
  NativeAvatarMipJobLedger ledger(job.owner.session, job.owner.title);
  const NativeAvatarMipRange cpu{job.asset.cpu, job.asset.cpu_bytes};
  const NativeAvatarMipRange gpu{job.asset.gpu, job.asset.gpu_bytes};
  const auto original = ledger.Begin(job.owner.object, cpu, job.gpu);
  REQUIRE(original);
  REQUIRE(ledger.AdmitBase(*original, 61, cpu, gpu, job.asset.overlap));
  // The original object destructor closes admission before waiting for the
  // guest's cancellation. Its already admitted native Request retires separately.
  REQUIRE(ledger.Retire(*original));
  CHECK_FALSE(ledger.CompleteBase(*original, 61, 0));
  CHECK_FALSE(ledger.Retire(*original));

  ++job.gpu.generation;
  const auto replacement = ledger.Begin(job.owner.object, cpu, job.gpu);
  REQUIRE(replacement);
  REQUIRE(*replacement != *original);
  REQUIRE(ledger.AdmitBase(*replacement, 62, cpu, gpu, job.asset.overlap));
  CHECK_FALSE(ledger.CompleteBase(*original, 62, 0));
  CHECK_FALSE(ledger.CompleteBase(*replacement, 61, 0));
  CHECK_FALSE(ledger.Retire(*original));
  job.call.owner = *original;
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, job.bytes));
  job.call.owner = *replacement;
  REQUIRE(ledger.CompleteBase(*replacement, 62, 0x80004004));
  CHECK_FALSE(ledger.CompleteBase(*replacement, 62, 0));
  CHECK_FALSE(ledger.AdmitMip(job.call, job.gpu, job.bytes));
  REQUIRE(ledger.Retire(*replacement));
}

}  // namespace
}  // namespace xe::kernel::test
