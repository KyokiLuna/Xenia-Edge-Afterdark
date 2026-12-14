/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/xam/fresh_profile_con_epoch.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <set>
#include "third_party/mbedtls/include/mbedtls/sha256.h"
#include "xenia/base/clock.h"
#include "xenia/base/mutex.h"
#include "xenia/base/profile_publication_intent.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/folder_content_header.h"
#include "xenia/kernel/native_profile_save_gpd_stage.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/host_path_entry.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/host_storage_errors.h"
namespace xe::kernel::xam {
namespace {
namespace fs = filesystem;
namespace wire = fs::content_mutation_wire;
namespace con = folder_content_detail;
constexpr std::array<uint8_t, 8> kLegacyMagic{'X', 'E', 'P', 'C', 'M', '0', '0', '1'};
constexpr std::array<uint8_t, 8> kMagic{'X', 'E', 'P', 'C', 'M', '0', '0', '2'};
constexpr std::array<uint8_t, 8> kFreshMagic{'X', 'E', 'P', 'C', 'M', '0', '0', '3'};
constexpr size_t kAligned = 0xA000;
constexpr uint32_t kDeleteAccess = 0x00010000;
std::error_code Error(std::errc e) { return std::make_error_code(e); }
std::string CacheAssetKey(const std::filesystem::path& path,
                          const std::filesystem::path& directory) {
  if (path.parent_path() != directory) return {};
  auto leaf = path.filename().generic_string();
  if (leaf.size() != 32) return {};
  for (char& c : leaf) {
    if (c >= 'A' && c <= 'F') c += 'a' - 'A';
    if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return {};
  }
  return leaf;
}
std::filesystem::path NewCacheStageName() {
  constexpr char kHex[] = "0123456789abcdef";
  std::random_device random;
  std::string name = "snapshot-";
  for (size_t i = 0; i < 4; ++i) {
    const uint32_t word = random();
    for (unsigned shift = 0; shift < 32; shift += 4) {
      name.push_back(kHex[(word >> shift) & 15]);
    }
  }
  return name + ".bin";
}
bool Same(std::span<const uint8_t> a, std::span<const uint8_t> b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}
std::error_code ValidateCanonicalNativeDelta(std::span<const uint8_t> before,
                                             std::span<const uint8_t> intended) {
  if (before.size() < kAligned || intended.size() < kAligned ||
      con::NativeHeaderSize(before) != con::NativeHeaderSize(intended)) {
    return Error(std::errc::bad_message);
  }
  vfs::XContentContainerHeader parsed{};
  std::memcpy(&parsed, intended.data(), sizeof(parsed));
  const auto thumb = uint32_t(parsed.content_metadata.thumbnail_size);
  if (thumb > vfs::XContentMetadata::kThumbLengthV2) return Error(std::errc::bad_message);
  for (size_t i = 0; i < kAligned; ++i) {
    const bool native_field = (i >= 4 && i < 0x22C) || (i >= 0x32C && i < 0x340) ||
        (i >= 0x379 && i < 0x39D) || (i >= 0x1712 && i < 0x1716) ||
        (i >= 0x171A && i < 0x171A + thumb);
    if (!native_field && before[i] != intended[i]) {
      return Error(std::errc::operation_not_supported);
    }
  }
  return {};
}
uint64_t Hex(std::string_view value) {
  uint64_t result = 0;
  for (unsigned char c : value) {
    result = result * 16 + (c <= '9'   ? c - '0'
                            : c <= 'F' ? c - 'A' + 10
                                       : c - 'a' + 10);
  }
  return result;
}
std::optional<con::PackageIdentity> Profile(const std::filesystem::path& p) {
  if (!wire::ValidPackage(p)) {
    return {};
  }
  std::vector<std::string> parts;
  for (const auto& v : p) {
    parts.push_back(v.generic_string());
  }
  if (parts.size() != 4 || Hex(parts[0]) == 0 ||
      !xe::utf8::equal_case(parts[0], parts[3]) ||
      Hex(parts[1]) != 0xFFFE07D1 ||
      Hex(parts[2]) != uint32_t(XContentType::kProfile)) {
    return {};
  }
  return con::PackageIdentity{Hex(parts[0]), 0xFFFE07D1,
                              XContentType::kProfile};
}
struct Writer {
  std::vector<uint8_t> bytes;
  void U64(uint64_t v) {
    for (int n = 7; n >= 0; --n) {
      bytes.push_back(uint8_t(v >> (n * 8)));
    }
  }
  void U32(uint32_t v) {
    for (int n = 3; n >= 0; --n) {
      bytes.push_back(uint8_t(v >> (n * 8)));
    }
  }
  void U16(uint16_t v) {
    bytes.push_back(uint8_t(v >> 8));
    bytes.push_back(uint8_t(v));
  }
  void Blob(std::span<const uint8_t> s) {
    bytes.insert(bytes.end(), s.begin(), s.end());
  }
  void Path(const std::filesystem::path& p) {
    auto text = p.generic_string();
    U32(uint32_t(text.size()));
    Blob({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
  }
};
struct Reader {
  std::span<const uint8_t> bytes;
  bool good = true;
  std::span<const uint8_t> Take(size_t n) {
    if (n > bytes.size()) {
      good = false;
      return {};
    }
    auto out = bytes.first(n);
    bytes = bytes.subspan(n);
    return out;
  }
  uint64_t U64() {
    uint64_t out = 0;
    for (auto v : Take(8)) {
      out = (out << 8) | v;
    }
    return out;
  }
  uint32_t U32() {
    uint32_t out = 0;
    for (auto v : Take(4)) {
      out = (out << 8) | v;
    }
    return out;
  }
  uint16_t U16() {
    uint16_t out = 0;
    for (auto v : Take(2)) {
      out = uint16_t((out << 8) | v);
    }
    return out;
  }
  std::filesystem::path Path() {
    auto n = U32();
    if (n > 4096) {
      good = false;
      return {};
    }
    auto text = Take(n);
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
  }
};
std::array<uint8_t, 32> MemberDigest(fs::ContentPackageStreamSource& source,
                                     size_t index, std::error_code& error) {
  std::array<uint8_t, 32> digest{};
  if (source.members()[index].directory) {
    return digest;
  }
  struct Sha {
    mbedtls_sha256_context value;
    Sha() { mbedtls_sha256_init(&value); }
    ~Sha() { mbedtls_sha256_free(&value); }
  } sha;
  if (mbedtls_sha256_starts(&sha.value, 0)) {
    error = Error(std::errc::io_error);
    return {};
  }
  std::array<uint8_t, 65536> buffer;
  for (uint64_t offset = 0; offset < source.members()[index].size;) {
    auto count = size_t(std::min<uint64_t>(
        buffer.size(), source.members()[index].size - offset));
    auto io = source.Read(index, offset, std::span(buffer).first(count));
    if (io.error || io.bytes != count) {
      error = io.error ? io.error : Error(std::errc::io_error);
      return {};
    }
    if (mbedtls_sha256_update(&sha.value, buffer.data(), count)) {
      error = Error(std::errc::io_error);
      return {};
    }
    offset += count;
  }
  if (mbedtls_sha256_finish(&sha.value, digest.data())) {
    error = Error(std::errc::io_error);
  }
  return digest;
}
std::vector<uint8_t> Map(const FreshProfileConEpoch::Reopened& facts,
                         const fs::ManagedDeviceIdentity& identity,
                         const std::filesystem::path& package,
                         fs::ContentPackageStreamSource& source,
                         std::error_code& error,
                         std::span<const fs::ContentPackageInitialEntry> known = {}) {
  Writer w;
  if (!known.empty() && known.size() != source.members().size()) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  w.Blob(facts.original_legacy_header.empty() ? kFreshMagic : kMagic);
  w.U32(vfs::StfsLogicalSnapshot::kLayoutVersion);
  w.Blob(identity.uuid());
  w.U64(identity.content_epoch());
  w.U64(identity.directory_file_id());
  w.Path(package);
  w.U64(facts.declared_creation);
  w.U32(uint32_t(source.members().size()));
  w.U32(uint32_t(facts.original_legacy_header.size()));
  w.Blob(facts.original_legacy_header);
  std::map<std::filesystem::path, const vfs::StfsSnapshotMemberLayout*>
      assignments;
  for (const auto& row : facts.logical->member_layout()) {
    assignments.emplace(row.relative, &row);
  }
  for (size_t i = 0; i < source.members().size(); ++i) {
    const auto& member = source.members()[i];
    const auto& time = facts.metadata[i];
    w.Path(member.relative);
    w.U32(member.directory ? 1 : 0);
    w.U64(member.size);
    w.U16(time.create_date);
    w.U16(time.create_time);
    w.U16(time.modified_date);
    w.U16(time.modified_time);
    auto assigned = assignments.find(member.relative);
    if (assigned == assignments.end()) {
      error = Error(std::errc::state_not_recoverable);
      return {};
    }
    const auto& layout = *assigned->second;
    w.U32(layout.entry_index);
    w.U32(layout.start_block);
    w.U32(layout.block_count);
    if (!known.empty()) {
      const auto& row = known[i];
      if (row.entry.relative != member.relative ||
          row.entry.directory != member.directory ||
          (!member.directory && row.entry.bytes != member.size)) {
        error = Error(std::errc::state_not_recoverable);
        return {};
      }
      w.Blob(row.digest);
    } else {
      w.Blob(MemberDigest(source, i, error));
      if (error) { return {}; }
    }
  }
  if(!facts.proof || facts.proof->descriptor()!=facts.logical->descriptor()) {
    error=Error(std::errc::state_not_recoverable);return {};
  }
  const auto proof=facts.proof->Encode();
  w.U32(uint32_t(proof.size()));w.Blob(proof);
  auto digest = wire::Digest(w.bytes, error);
  if (error) {
    return {};
  }
  w.Blob(digest);
  return std::move(w.bytes);
}
std::optional<vfs::StfsSnapshotMetadata> NativeMemberTimes(
    const fs::ContentPackageTreeEntry& row, uint64_t declared,
    std::error_code& error) {
  if (row.write_seconds < -11644473600ll ||
      row.write_seconds >
          int64_t(UINT64_MAX / 10000000ull) - 11644473600ll ||
      row.write_nanoseconds >= 1000000000u) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  fs::FileInfo info{};
  info.create_timestamp =
      declared;  // Explicit NEW canonical-epoch creation only.
  const uint64_t seconds = uint64_t(row.write_seconds + 11644473600ll);
  const uint64_t subsecond = row.write_nanoseconds / 100;
  if (seconds > (UINT64_MAX - subsecond) / 10000000ull) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  info.write_timestamp = seconds * 10000000ull + subsecond;
  return vfs::StfsSnapshotMetadata::FromFileInfo(row.relative, info, error);
}
std::optional<std::vector<vfs::StfsSnapshotMetadata>> NewTimes(
    const fs::HostStorageContentSnapshot& source, uint64_t declared,
    std::error_code& error) {
  std::vector<vfs::StfsSnapshotMetadata> out;
  std::map<std::filesystem::path, const fs::ContentPackageTreeEntry*> entries;
  for (const auto& row : source.layout().entries()) {
    entries.emplace(row.relative, &row);
  }
  for (const auto& member : source.members()) {
    auto found = entries.find(member.relative);
    if (found == entries.end()) {
      error = Error(std::errc::state_not_recoverable);
      return {};
    }
    const auto* row = found->second;
    auto native = NativeMemberTimes(*row, declared, error);
    if (!native) {
      return {};
    }
    out.push_back(*native);
  }
  return out;
}
std::error_code Legacy(std::span<const uint8_t> bytes,
                       con::PackageIdentity expected,
                       const std::filesystem::path& package) {
  if (bytes.size() < sizeof(XCONTENT_AGGREGATE_DATA) ||
      bytes.size() > wire::kMaximumMetadataBytes ||
      !std::memcmp(bytes.data(), "CON ", 4) ||
      !std::memcmp(bytes.data(), "LIVE", 4) ||
      !std::memcmp(bytes.data(), "PIRS", 4)) {
    return Error(std::errc::operation_not_supported);
  }
  XCONTENT_AGGREGATE_DATA old{};
  std::memcpy(&old, bytes.data(), sizeof(old));
  if (uint64_t(old.xuid) != expected.xuid ||
      old.title_id != expected.title_id ||
      old.content_type != expected.content_type ||
      old.display_name_raw.uint[127] ||
      !xe::utf8::equal_case(old.file_name(),
                            package.filename().generic_string())) {
    return Error(std::errc::bad_message);
  }
  return {};
}
bool ValidMapOrigin(std::span<const uint8_t> magic, std::span<const uint8_t> before,
    con::PackageIdentity expected, const std::filesystem::path& package) {
  return Same(magic, kFreshMagic) ? before.empty() : !Legacy(before, expected, package);
}
bool ProofMap(std::span<const uint8_t> magic) {
  return Same(magic, kMagic) || Same(magic, kFreshMagic);
}

enum class CanonicalBinding { kCurrent, kCopied };

constexpr size_t kMapBindingOffset = kAligned + 8 + 4;

bool ReadCanonicalBinding(Reader& r, const fs::ManagedDeviceIdentity& managed,
                          const std::filesystem::path& package,
                          CanonicalBinding use, std::error_code& error) {
  const auto version = r.U32();
  const auto uuid = r.Take(16);
  const auto epoch = r.U64();
  const auto directory = r.U64();
  const auto recorded_package = r.Path();
  if (!r.good || version != vfs::StfsLogicalSnapshot::kLayoutVersion ||
      std::ranges::all_of(uuid, [](uint8_t value) { return value == 0; }) ||
      !epoch || !directory || recorded_package != package) {
    error = Error(std::errc::bad_message);
    return false;
  }
  const bool copied = !Same(uuid, managed.uuid());
  if (use == CanonicalBinding::kCopied && copied) {
    return true;
  }
  if (use == CanonicalBinding::kCurrent) {
    if (!copied && epoch == managed.content_epoch() &&
        directory == managed.directory_file_id()) {
      return true;
    }
    if (copied) {
      error = Error(std::errc::cross_device_link);
      return false;
    }
  }
  error = Error(std::errc::bad_message);
  return false;
}

// Decode only format facts from an ALREADY owned complete immutable source.
// Both cold read and live-session binding use the exact same digest, FAT,
// allocation and signed descriptor checks. Their distinct final source/Header
// ownership joins remain with their actual caller, never this byte parser.
std::unique_ptr<FreshProfileConEpoch::Reopened> DecodeCanonical(
    std::span<const uint8_t> bytes, const fs::ManagedDeviceIdentity& managed,
    const std::filesystem::path& package, con::PackageIdentity identity,
    fs::HostStorageContentSnapshot& snapshot, std::span<const uint8_t> trusted,
    std::error_code& error, CanonicalBinding binding = CanonicalBinding::kCurrent) {
  // Both callers check the bounded aligned Header shape BEFORE capturing
  // members. No extra shape pass or malformed-header IO is introduced here.
  Reader r{bytes.subspan(kAligned, bytes.size() - kAligned - 32)};
  auto body = r.bytes;
  auto encoded_digest = wire::Digest(body, error);
  const auto magic=r.Take(8);
  const bool proof_epoch = ProofMap(magic);
  if (error || !Same(encoded_digest, bytes.last(32)) ||
      (!proof_epoch && !Same(magic, kLegacyMagic))) {
    error = Error(std::errc::bad_message);
    return {};
  }
  if (!ReadCanonicalBinding(r, managed, package, binding, error)) {
    return {};
  }
  auto out = std::make_unique<FreshProfileConEpoch::Reopened>();
  out->declared_creation = r.U64();
  fs::FileInfo declared{};
  declared.create_timestamp = declared.write_timestamp = out->declared_creation;
  auto birth =
      vfs::StfsSnapshotMetadata::FromFileInfo("declared", declared, error);
  if (!birth) {
    return {};
  }
  auto count = r.U32(), legacy_size = r.U32();
  auto legacy = r.Take(legacy_size);
  if (count != snapshot.members().size() ||
      count > vfs::StfsLogicalSnapshot::kMaximumMembers || !r.good ||
      !ValidMapOrigin(magic, legacy, identity, package)) {
    error = Error(std::errc::bad_message);
    return {};
  }
  out->original_legacy_header.assign(legacy.begin(), legacy.end());
  std::vector<vfs::StfsSnapshotMemberLayout> layout;
  for (size_t i = 0; i < count; ++i) {
    const auto& member = snapshot.members()[i];
    auto path = r.Path();
    auto directory = r.U32();
    auto size = r.U64();
    vfs::StfsSnapshotMetadata t{path, r.U16(), r.U16(), r.U16(), r.U16()};
    layout.push_back({path, r.U32(), r.U32(), r.U32()});
    auto digest = r.Take(32);
    auto actual = MemberDigest(snapshot, i, error);
    if (error || !r.good || path != member.relative ||
        directory != (member.directory ? 1u : 0u) || size != member.size ||
        !t.FileTimes(error) || !Same(digest, actual)) {
      error = Error(std::errc::bad_message);
      return {};
    }
    out->metadata.push_back(t);
  }
  std::span<const uint8_t> encoded_proof;
  if(proof_epoch) {
    const auto size=r.U32();
    if(!size || size>vfs::StfsCanonicalMetadataProof::kMaximumProofBytes) {
      error=Error(std::errc::bad_message);return {};
    }
    encoded_proof=r.Take(size);
  }
  if (!r.good || !r.bytes.empty()) {
    error = Error(std::errc::bad_message);
    return {};
  }
  // Map metadata is not trusted merely because its checksum parses. Rebuild
  // against complete current bytes and compare the actual signed root/layout.
  out->logical =
      vfs::StfsLogicalSnapshot::Build(snapshot, out->metadata, error);
  if (!out->logical) {
    return {};
  }
  std::map<std::filesystem::path, vfs::StfsSnapshotMemberLayout> assignments;
  for (const auto& row : out->logical->member_layout()) {
    assignments.emplace(row.relative, row);
  }
  for (const auto& row : layout) {
    auto actual = assignments.find(row.relative);
    if (actual == assignments.end() || actual->second != row) {
      error = Error(std::errc::bad_message);
      return {};
    }
  }
  auto facts = con::ValidateNativeHeader(
      bytes, identity, snapshot.layout().statistics().data_extent, trusted,
      error);
  // Native metadata+8 is its actual declared size/geometry input, including
  // the genuine zero/default lane. Signature/identity/owned-extent checks
  // above remain mandatory; SUM(member bytes) is not this field's producer.
  if (!facts || facts->descriptor != out->logical->descriptor()) {
    if (!error) {
      error = Error(std::errc::bad_message);
    }
    return {};
  }
  // The tail checksum is NOT metadata authentication. The proof itself must
  // reach the exact native root already authenticated by the signed Header.
  // Legacy proof-less epochs keep their existing full reconstruction above;
  // deriving an immutable proof here neither repairs nor writes that Header.
  out->proof=proof_epoch?vfs::StfsCanonicalMetadataProof::Decode(
      encoded_proof,facts->descriptor,error):
      vfs::StfsCanonicalMetadataProof::Capture(*out->logical,error);
  if(!out->proof)return {};
  return out;
}
}  // namespace
std::unique_ptr<FreshProfileConEpoch::InitialAllocation>
FreshProfileConEpoch::PrepareInitialAllocation(
    std::unique_ptr<InitialAllocation::MemberSource> source,
    const fs::ManagedDeviceIdentity& identity, const std::filesystem::path& package,
    uint64_t declared, std::error_code& error) try {
  error.clear();
  const auto expected = Profile(package);
  if (global_critical_region::is_held_by_current_thread() || !source ||
      !expected || !source->MatchesDestination(identity, package)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  fs::FileInfo birth{};
  birth.create_timestamp = birth.write_timestamp = declared;
  if (!vfs::StfsSnapshotMetadata::FromFileInfo("declared", birth, error)) {
    return {};
  }
  Reopened facts;
  facts.declared_creation = declared;
  for (const auto& row : source->entries()) {
    auto native = NativeMemberTimes(row.entry, declared, error);
    if (!native) { return {}; }
    facts.metadata.push_back(std::move(*native));
  }
  facts.logical = vfs::StfsLogicalSnapshot::Build(*source, facts.metadata, error);
  if (!facts.logical) { return {}; }
  facts.proof = vfs::StfsCanonicalMetadataProof::Capture(*facts.logical, error);
  if (!facts.proof) { return {}; }
  auto map = Map(facts, identity, package, *source, error, source->entries());
  if (error) { return {}; }
  if (map.size() > wire::kMaximumMetadataBytes - kAligned) {
    error = Error(std::errc::file_too_large);
    return {};
  }
  auto out = std::unique_ptr<InitialAllocation>(new InitialAllocation);
  for (const auto& row : facts.proof->rows()) {
    out->extent_ += uint64_t(row.block_count) * 4096;
  }
  out->xuid_ = expected->xuid;
  out->descriptor_ = facts.logical->descriptor();
  out->map_ = std::move(map);
  out->source_ = std::move(source);
  return out;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

std::vector<uint8_t> FreshProfileConEpoch::InitialAllocation::BindSignedHeader(
    std::span<const uint8_t> actual, const ConsoleSigningIdentity::Certificate& trust,
    std::error_code& error) const try {
  error = source_->CheckCurrent();
  if (error) { return {}; }
  if (actual.size() != kAligned || con::NativeHeaderAlignedSize(actual) != kAligned) {
    error = Error(std::errc::bad_message);
    return {};
  }
  const auto facts = con::ValidateNativeHeader(actual,
      {xuid_, 0xFFFE07D1, XContentType::kProfile}, extent_, trust, error);
  if (!facts || facts->descriptor != descriptor_) {
    if (!error) { error = Error(std::errc::bad_message); }
    return {};
  }
  std::vector<uint8_t> joined;
  joined.reserve(actual.size() + map_.size());
  joined.insert(joined.end(), actual.begin(), actual.end());
  joined.insert(joined.end(), map_.begin(), map_.end());
  return joined;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

struct FreshProfileConEpoch::Data {
  Source source;
  std::shared_ptr<const fs::HostStorageSnapshotToken> metadata_account;
  std::shared_ptr<fs::ContentMutationOwner> owner;
  std::shared_ptr<fs::HostStorageRoot> header_reservation;
  std::shared_ptr<const fs::HostStorageSnapshotToken> header_before;
  std::unique_ptr<fs::HostStorageContentSnapshot> snapshot;
  std::unique_ptr<fs::PreparedSnapshotPublication> prepared;
  fs::SnapshotPublicationReceipt failed;
  bool active = false;
  std::mutex mutex;
  ~Data() {
    prepared.reset();
    snapshot.reset();
    header_before.reset();
    if (header_reservation) {
      header_reservation->Retire();
      header_reservation->ReleaseRetiredSnapshotReservation();
    }
    if (active) {
      owner->active_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }
};
FreshProfileConEpoch::FreshProfileConEpoch(std::unique_ptr<Data> data)
    : data_(std::move(data)) {}
FreshProfileConEpoch::~FreshProfileConEpoch() = default;
const fs::SnapshotPublicationReceipt& FreshProfileConEpoch::receipt() const {
  return data_->prepared ? data_->prepared->receipt() : data_->failed;
}
std::error_code FreshProfileConEpoch::ValidateLegacyHeader(
    std::span<const uint8_t> bytes, const std::filesystem::path& package) {
  const auto expected = Profile(package);
  return expected ? Legacy(bytes, *expected, package)
                  : Error(std::errc::permission_denied);
}
std::unique_ptr<FreshProfileConEpoch> FreshProfileConEpoch::Prepare(
    Source source, const std::filesystem::path& physical_header,
    std::span<const uint8_t> metadata, uint64_t declared,
    const ConsoleSigningIdentity& signer, std::error_code& error,
    const std::atomic<bool>* canceled) {
  return Prepare(std::move(source), physical_header, metadata, declared, signer,
                 error, canceled, nullptr);
}
std::unique_ptr<FreshProfileConEpoch::Data>
FreshProfileConEpoch::ReserveColdHeader(
    Source source, const std::filesystem::path& physical_header,
    std::shared_ptr<const fs::HostStorageSnapshotToken> metadata_account,
    std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !source.volume ||
      source.volume->error() || !source.volume->identity() ||
      !source.volume->mutations() || !source.volume->recovery() ||
      !source.members || !source.members->base() ||
      !source.members->base()->directory_identity() ||
      (metadata_account &&
       (metadata_account->root() != source.members->base() ||
        !metadata_account->exists() ||
        !xe::utf8::equal_case(
            metadata_account->relative().generic_string(), "Account")))) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  auto expected = Profile(source.package);
  auto owner = source.volume->mutations();
  if (!expected || owner->identity_ != source.volume->identity() ||
      !owner->content_->directory_identity()->SameEntry(
          source.package, *source.members->base()->directory_identity(), {})) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  std::unique_lock operation(owner->operation_mutex_, std::try_to_lock);
  if (!operation.owns_lock()) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  error = owner->CheckCurrent();
  if (!error &&
      (!owner->ready() || owner->active_.load(std::memory_order_acquire))) {
    error = Error(std::errc::device_or_resource_busy);
  }
  if (error) {
    return {};
  }
  auto data = std::make_unique<Data>();
  data->source = std::move(source);
  data->metadata_account = std::move(metadata_account);
  data->owner = owner;
  owner->active_.fetch_add(1, std::memory_order_acq_rel);
  data->active = true;
  using Mutations = fs::ContentMutationOwner;
  auto before = owner->CaptureMetadata(
      Mutations::Kind::kHeader, data->source.package, physical_header, error,
      Mutations::HeaderParents::kExistingOnly);
  if (!before) {
    return {};
  }
  const auto& target = before->relative();
  auto parent = owner->content_->Subroot(target.parent_path(), false, error);
  if (!parent) {
    return {};
  }
  auto linked = parent->WithDependency(data->source.members->base(), error);
  if (!linked) {
    return {};
  }
  auto local = linked->CaptureSnapshot(
      target.filename(), wire::kMaximumMetadataBytes, error, true);
  if (!local || !local->exists() || !Same(local->bytes(), before->bytes()) ||
      local->info().file_id != before->info().file_id ||
      local->info().filesystem_id != before->info().filesystem_id) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  data->header_reservation = linked->ReserveSnapshotFile(local, error);
  if (!data->header_reservation) {
    return {};
  }
  local = data->header_reservation->CaptureSnapshot(
      target.filename(), wire::kMaximumMetadataBytes, error, true);
  if (!local || !local->exists() || !Same(local->bytes(), before->bytes()) ||
      local->info().file_id != before->info().file_id ||
      local->info().filesystem_id != before->info().filesystem_id) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  data->header_before = std::move(local);
  return data;
}

std::unique_ptr<FreshProfileConEpoch> FreshProfileConEpoch::Prepare(
    Source source, const std::filesystem::path& physical_header,
    std::span<const uint8_t> metadata, uint64_t declared,
    const ConsoleSigningIdentity& signer, std::error_code& error,
    const std::atomic<bool>* canceled,
    std::shared_ptr<const fs::HostStorageSnapshotToken> metadata_account) {
  error.clear();
  if (metadata.size() != sizeof(vfs::XContentMetadata)) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  fs::FileInfo declaration{};
  declaration.create_timestamp = declaration.write_timestamp = declared;
  if (!vfs::StfsSnapshotMetadata::FromFileInfo("declared", declaration,
                                               error)) {
    return {};
  }
  auto data = ReserveColdHeader(std::move(source), physical_header,
                               std::move(metadata_account), error);
  if (!data) {
    return {};
  }
  const auto expected = Profile(data->source.package);
  const auto& before = data->header_before;
  error = Legacy(before->bytes(), *expected, data->source.package);
  if (error) {
    return {};
  }
  data->snapshot = data->source.members->CaptureContentSnapshotForCM(
      *data->owner->content_, data->source.package, error);
  if (!data->snapshot) {
    return {};
  }
  // The existing common Header bound covers the complete compact record as
  // well as aligned native bytes. Admit its exact size before allocating or
  // signing; no new arbitrary memory quota or payload duplication is needed.
  uint64_t map_size = 8 + 4 + 16 + 8 + 8 + 4 +
                      data->source.package.generic_string().size() + 8 + 4 + 4 +
                      before->bytes().size() + 32;
  for (const auto& member : data->snapshot->members()) {
    map_size +=
        4 + member.relative.generic_string().size() + 4 + 8 + 8 + 12 + 32;
  }
  if (map_size > wire::kMaximumMetadataBytes - kAligned) {
    error = Error(std::errc::file_too_large);
    return {};
  }
  auto times = NewTimes(*data->snapshot, declared, error);
  if (!times) {
    return {};
  }
  Reopened facts;
  facts.metadata = std::move(*times);
  facts.declared_creation = declared;
  facts.original_legacy_header.assign(before->bytes().begin(),
                                      before->bytes().end());
  facts.logical =
      vfs::StfsLogicalSnapshot::Build(*data->snapshot, facts.metadata, error);
  if (!facts.logical) {
    return {};
  }
  facts.proof=vfs::StfsCanonicalMetadataProof::Capture(*facts.logical,error);
  if(!facts.proof)return {};
  vfs::XContentContainerHeader header{};
  std::memcpy(&header.content_metadata, metadata.data(), metadata.size());
  const auto console_id = signer.console_id();
  if (uint64_t(header.content_metadata.profile_id) != expected->xuid ||
      uint32_t(header.content_metadata.execution_info.title_id) !=
          expected->title_id ||
      header.content_metadata.content_type != expected->content_type ||
      header.content_metadata.volume_type != vfs::XContentVolumeType::kStfs ||
      !std::equal(console_id.begin(), console_id.end(),
                  header.content_metadata.console_id)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  // Preserve the actual complete creation metadata, especially its +8
  // declared size/geometry (zero selects the native default lane). This
  // legacy repair owns only its real folder extent, not a hypothetical larger
  // raw allocation; a larger declared capacity needs that separate producer.
  if (uint64_t(header.content_metadata.content_size) >
      data->snapshot->layout().statistics().data_extent) {
    error = Error(std::errc::operation_not_supported);
    return {};
  }
  // Native86DA0's fixed first344/new padding and first licensee defaults.
  // This declared canonical transition assigns only its NEW descriptor;
  // complete input metadata and original member bytes remain intact.
  header.content_header.magic = vfs::XContentPackageType::kCon;
  header.content_header.header_size = sizeof(header);
  header.content_header.licenses[0].licensee_id = UINT64_MAX;
  std::memcpy(&header.content_metadata.volume_descriptor.stfs,
              facts.logical->descriptor().data(), 36);
  std::vector<uint8_t> intended(kAligned);
  std::memcpy(intended.data(), &header, sizeof(header));
  error = con::SignNativeHeader(intended, signer);
  if (error) {
    return {};
  }
  auto map = Map(facts, *data->source.volume->identity(), data->source.package,
                 *data->snapshot, error);
  if (error || map.size() > wire::kMaximumMetadataBytes - intended.size()) {
    if (!error) {
      error = Error(std::errc::file_too_large);
    }
    return {};
  }
  intended.insert(intended.end(), map.begin(), map.end());
  // Stage+exact old Header backup precede publication. No profile file copies,
  // Account mutation, guest completion or native control grant are performed.
  data->prepared = fs::SnapshotPublisher::Prepare(
      *data->source.volume->recovery(), before, intended, canceled);
  if (!data->prepared) {
    error = Error(std::errc::not_enough_memory);
    return {};
  }
  error = data->prepared->receipt().error;
  return std::unique_ptr<FreshProfileConEpoch>(
      new FreshProfileConEpoch(std::move(data)));
}

std::unique_ptr<FreshProfileConEpoch> FreshProfileConEpoch::PrepareCopied(
    Source source, std::shared_ptr<const fs::HostStorageSnapshotToken> header,
    std::span<const uint8_t> trusted, std::error_code& error) {
  if (!header || !header->exists()) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  auto data = ReserveColdHeader(std::move(source), header->relative(), {}, error);
  if (!data) {
    return {};
  }
  const auto& before = data->header_before;
  const auto bytes = before->bytes();
  if (header->root() != data->owner->content_ ||
      before->info().file_id != header->info().file_id ||
      before->info().filesystem_id != header->info().filesystem_id ||
      !Same(bytes, header->bytes()) || bytes.size() < kAligned + 32 ||
      !HasCanonicalProofMarker(bytes) || con::NativeHeaderAlignedSize(bytes) != kAligned) {
    error = Error(std::errc::bad_message);
    return {};
  }

  data->snapshot = data->source.members->CaptureContentSnapshotForCM(
      *data->owner->content_, data->source.package, error);
  if (!data->snapshot) {
    return {};
  }
  const auto& managed = *data->source.volume->identity();
  const auto expected = Profile(data->source.package);
  // A relocated profile must prove the complete member tree against the
  // signed native root. A valid tail checksum alone does not authenticate it.
  if (!DecodeCanonical(bytes, managed, data->source.package, *expected,
                       *data->snapshot, trusted, error, CanonicalBinding::kCopied)) {
    return {};
  }

  Writer binding;
  binding.Blob(managed.uuid());
  binding.U64(managed.content_epoch());
  binding.U64(managed.directory_file_id());
  std::vector<uint8_t> intended(bytes.begin(), bytes.end());
  std::ranges::copy(binding.bytes, intended.begin() + kMapBindingOffset);
  const auto tail = std::span(intended).subspan(kAligned, intended.size() - kAligned - 32);
  const auto digest = wire::Digest(tail, error);
  if (error) {
    return {};
  }
  std::ranges::copy(digest, intended.end() - digest.size());
  data->prepared = fs::SnapshotPublisher::Prepare(
      *data->source.volume->recovery(), before, intended);
  if (!data->prepared) {
    error = Error(std::errc::not_enough_memory);
    return {};
  }
  error = data->prepared->receipt().error;
  return std::unique_ptr<FreshProfileConEpoch>(
      new FreshProfileConEpoch(std::move(data)));
}

fs::SnapshotPublicationReceipt FreshProfileConEpoch::Commit(
    const std::atomic<bool>* canceled) {
  if (global_critical_region::is_held_by_current_thread()) {
    auto failed = receipt();
    failed.error = Error(std::errc::operation_not_permitted);
    return failed;
  }
  std::lock_guard operation(data_->mutex);
  if (!data_->prepared) {
    return data_->failed;
  }
  if (data_->prepared->receipt().error) {
    return data_->prepared->receipt();
  }
  std::error_code error;
  auto guard = data_->snapshot->Validate(error);
  if (!guard) {
    auto failed = receipt();
    failed.error = error;
    return failed;
  }
  // A concurrent Account edit can change the name used by the native factory.
  // Join the authenticated input to the existing full-member commit guard so
  // an otherwise valid replacement Header cannot describe an older Account.
  if (const auto& before = data_->metadata_account) {
    const bool present = std::ranges::any_of(guard->tokens(), [&](const auto& member) {
      return member->relative() == before->relative() && member->exists() &&
             member->info().filesystem_id == before->info().filesystem_id &&
             member->info().file_id == before->info().file_id &&
             Same(member->bytes(), before->bytes());
    });
    if (!present) {
      auto failed = receipt();
      failed.error = Error(std::errc::state_not_recoverable);
      return failed;
    }
  }
  // The full actual tree membership and every immutable byte token remain
  // guarded until the SAME native Header rename and durability barrier finish.
  return fs::SnapshotPublisher::CommitWithSnapshotGuard(*data_->prepared,
                                                        *guard, canceled);
}
std::unique_ptr<FreshProfileConEpoch::Reopened> FreshProfileConEpoch::Open(
    Source source, const std::filesystem::path& physical_header,
    std::span<const uint8_t> trusted, std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !source.volume ||
      source.volume->error() || !source.volume->identity() ||
      !source.volume->mutations() || !source.volume->recovery() ||
      !source.members || !source.members->base() ||
      !source.members->base()->directory_identity()) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  auto identity = Profile(source.package);
  auto owner = source.volume->mutations();
  if (!identity || owner->identity_ != source.volume->identity() ||
      !owner->content_->directory_identity()->SameEntry(
          source.package, *source.members->base()->directory_identity(), {})) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  using Mutations = fs::ContentMutationOwner;
  auto header = owner->CaptureMetadata(
      Mutations::Kind::kHeader, source.package, physical_header, error,
      Mutations::HeaderParents::kExistingOnly);
  if (!header) {
    return {};
  }
  const auto& target = header->relative();
  // Header is outside the profile-root member batch. Own its exact existing
  // reservation through parsing/reconstruction and join its complete token
  // under the SAME final source guard; a pre-build read alone is insufficient.
  auto parent = owner->content_->Subroot(target.parent_path(), false, error);
  if (!parent) {
    return {};
  }
  auto linked = parent->WithDependency(source.members->base(), error);
  if (!linked) {
    return {};
  }
  auto local = linked->CaptureSnapshot(
      target.filename(), wire::kMaximumMetadataBytes, error, true);
  if (!local || !local->exists() || !Same(local->bytes(), header->bytes()) ||
      local->info().file_id != header->info().file_id ||
      local->info().filesystem_id != header->info().filesystem_id) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  struct HeaderReadReservation {
    std::shared_ptr<fs::HostStorageRoot> root;
    ~HeaderReadReservation() {
      if (root) {
        root->Retire();
        root->ReleaseRetiredSnapshotReservation();
      }
    }
  } retained{linked->ReserveSnapshotFile(local, error)};
  if (!retained.root) {
    return {};
  }
  local = retained.root->CaptureSnapshot(
      target.filename(), wire::kMaximumMetadataBytes, error, true);
  if (!local || !local->exists() || !Same(local->bytes(), header->bytes()) ||
      local->info().file_id != header->info().file_id ||
      local->info().filesystem_id != header->info().filesystem_id) {
    if (!error) {
      error = Error(std::errc::state_not_recoverable);
    }
    return {};
  }
  auto bytes = local->bytes();
  if (bytes.size() < kAligned + 32 ||
      con::NativeHeaderAlignedSize(bytes) != kAligned) {
    error = Error(std::errc::bad_message);
    return {};
  }
  auto snapshot = source.members->CaptureContentSnapshotForCM(
      *owner->content_, source.package, error);
  if (!snapshot) {
    return {};
  }
  auto out = DecodeCanonical(bytes, *source.volume->identity(), source.package,
                             *identity, *snapshot, trusted, error);
  if (!out) { return {}; }
  // Native birth is the persisted exact FAT row, not generic batch ctime.
  // This read-only reopened format fact still grants NO Session/Control0/2/4.
  auto guard = snapshot->Validate(error);
  if (!guard) {
    return {};
  }
  error = retained.root->ValidateExternalContentHeaderWithSnapshotGuard(
      *guard, *owner->content_, source.package, target, *local);
  if (error) {
    return {};
  }
  return out;
}
struct FreshProfileConEpoch::Live::Data {
  Source source;
  std::shared_ptr<fs::ProfileArtifactAdmission> admission;
  std::shared_ptr<fs::ContentMutationOwner::ProfileHeaderPublication> header;
  std::shared_ptr<const fs::HostStorageSnapshotToken> before;
  std::shared_ptr<fs::HostStorageContentSnapshot> snapshot;
  std::unique_ptr<Reopened> facts;
  std::shared_ptr<const vfs::StfsCanonicalMetadataView> metadata;
  std::vector<uint8_t> trusted;
};

struct FreshProfileConEpoch::AvatarCacheStage::Slot {
  std::filesystem::path relative;
  std::unique_ptr<fs::HostStorageSnapshotStage> stage;
  uint64_t created_at = 0, written_at = 0, size = 0;
  std::error_code failure;
  bool existed = false, delete_on_close = false;
};

struct FreshProfileConEpoch::AvatarCacheStage::State {
  enum class Phase { kOpen, kPrepared, kCanceled };
  std::shared_ptr<Live::Data> source;
  std::shared_ptr<const fs::SnapshotRecoveryOwner> recovery;
  std::filesystem::path directory = "AvatarAssets";
  std::optional<vfs::StfsSnapshotMetadata> created_directory;
  std::weak_ptr<vfs::HostPathDevice> guest_mount;
  const vfs::HostPathDevice* guest_mount_identity = nullptr;
  bool existing_directory = false;
  uint64_t staged_bytes = 0;
  std::atomic<Phase> phase{Phase::kOpen};
  // Published once by the closing thread before kPrepared. Namespace
  // publication can compare proof identity without taking the stage I/O lock.
  std::shared_ptr<const vfs::StfsCanonicalMetadataProof> successor_proof;
  std::mutex mutex;
  std::map<std::string, std::shared_ptr<Slot>> files;

  std::unique_lock<std::mutex> Lock(std::error_code& error) {
    if (global_critical_region::is_held_by_current_thread()) {
      error = Error(std::errc::operation_would_block);
      return {};
    }
    std::unique_lock lock(mutex);
    error.clear();
    if (phase.load(std::memory_order_acquire) != Phase::kOpen ||
        source->source.members->base()->retiring() ||
        source->source.volume->identity()->retiring() || recovery->root()->retiring()) {
      error = Error(std::errc::operation_canceled);
    }
    return lock;
  }
};

namespace {
std::optional<vfs::StfsSnapshotMetadata> CacheTimes(
    const std::filesystem::path& path, uint64_t created_at, uint64_t written_at,
    std::error_code& error) {
  const auto created = vfs::StfsSnapshotMetadata{path, 0, 0, 0, 0}
                           .WithCreationFileTime(created_at, error);
  return created ? created->WithModifiedFileTime(written_at, error) : std::nullopt;
}
}  // namespace

FreshProfileConEpoch::AvatarCacheStage::AssetFile::AssetFile(
    std::shared_ptr<State> state, std::shared_ptr<Slot> slot)
    : state_(std::move(state)), slot_(std::move(slot)) {}

fs::FileIoResult FreshProfileConEpoch::AvatarCacheStage::AssetFile::Read(
    size_t offset, std::span<uint8_t> bytes) {
  std::error_code error;
  auto lock = state_->Lock(error);
  return error ? fs::FileIoResult{error, 0} : slot_->stage->ReadResult(offset, bytes);
}

fs::FileIoResult FreshProfileConEpoch::AvatarCacheStage::AssetFile::Write(
    size_t offset, std::span<const uint8_t> bytes, uint64_t written_at) {
  constexpr auto maximum = vfs::StfsLogicalSnapshot::kMaximumPayloadBytes;
  if (offset > maximum || bytes.size() > maximum - offset) {
    return {Error(std::errc::file_too_large), 0};
  }
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error || slot_->failure) return {error ? error : slot_->failure, 0};
  const auto next_size = std::max(slot_->size, uint64_t(offset + bytes.size()));
  if (next_size - slot_->size > maximum - state_->staged_bytes) {
    return {Error(std::errc::file_too_large), 0};
  }
  const auto io = slot_->stage->WriteAllResult(offset, bytes);
  if (io.bytes) {
    const auto size = std::max(slot_->size, uint64_t(offset + io.bytes));
    state_->staged_bytes += size - slot_->size;
    slot_->size = size;
    slot_->written_at = written_at;
  }
  if (io.error || io.bytes != bytes.size()) {
    slot_->failure = io.error ? io.error : Error(std::errc::io_error);
  }
  return {slot_->failure, io.bytes};
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AssetFile::Resize(
    size_t size, uint64_t written_at) {
  if (size > vfs::StfsLogicalSnapshot::kMaximumPayloadBytes) {
    return Error(std::errc::file_too_large);
  }
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error || slot_->failure) return error ? error : slot_->failure;
  const auto other_bytes = state_->staged_bytes - slot_->size;
  if (size > vfs::StfsLogicalSnapshot::kMaximumPayloadBytes - other_bytes) {
    return Error(std::errc::file_too_large);
  }
  slot_->failure = slot_->stage->ResizeResult(size);
  if (!slot_->failure) {
    state_->staged_bytes = other_bytes + size;
    slot_->size = size;
    slot_->written_at = written_at;
  }
  return slot_->failure;
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AssetFile::SetTimes(
    uint64_t creation, uint64_t access, uint64_t write) {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error || slot_->failure) return error ? error : slot_->failure;
  const auto birth = creation ? creation : slot_->created_at;
  const auto modified = write ? write : slot_->written_at;
  if (!CacheTimes(slot_->relative, birth, modified, error)) return error;
  slot_->failure = slot_->stage->SetTimesResult(access, write);
  if (!slot_->failure) {
    slot_->created_at = birth;
    slot_->written_at = modified;
  }
  return slot_->failure;
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AssetFile::DeleteOnClose(bool apply) {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (!error) slot_->delete_on_close = apply;
  return error;
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AssetFile::Flush() {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error || slot_->failure) return error ? error : slot_->failure;
  return slot_->stage->FlushResult();
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AssetFile::Query(
    vfs::File::Information& result) const {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error || slot_->failure) return error ? error : slot_->failure;
  const auto info = slot_->stage->QueryMetadata(error);
  if (!info) return error ? error : Error(std::errc::io_error);
  if (info->size != slot_->size) return Error(std::errc::state_not_recoverable);
  vfs::File::Information actual{};
  actual.end_of_file = info->size;
  if (XFAILED(vfs::RoundFileAllocationSize(info->size, 4096, &actual.allocation_size))) {
    return Error(std::errc::value_too_large);
  }
  actual.attributes = vfs::kFileAttributeNormal;
  actual.create_timestamp = slot_->created_at;
  actual.access_timestamp = info->access_timestamp;
  actual.write_timestamp = actual.change_timestamp = slot_->written_at;
  result = actual;
  return {};
}

namespace {
class StagedAssetEntry final : public vfs::Entry {
 public:
  StagedAssetEntry(vfs::Device& device, const std::filesystem::path& relative)
      : Entry(&device, nullptr, xe::utf8::fix_guest_path_separators(xe::path_to_utf8(relative))),
        coordinate_(std::make_shared<CheckpointCoordinate>(CheckpointCoordinate{relative})) {
    attributes_ = vfs::kFileAttributeNormal;
  }
  auto RetainCheckpointCoordinate() -> std::shared_ptr<const CheckpointCoordinate> override {
    return coordinate_;
  }
  bool allows_namespace_mutation() const override { return false; }
  X_STATUS Open(uint32_t, vfs::File**) override { return X_STATUS_ACCESS_DENIED; }
 private:
  bool DeleteEntryInternal(vfs::Entry*) override { return false; }
  std::shared_ptr<const CheckpointCoordinate> coordinate_;
};
class WorkingCacheDirectoryFile final : public vfs::File {
 public:
  explicit WorkingCacheDirectoryFile(uint32_t access) : File(access, nullptr) {}
  void Adopt(std::shared_ptr<vfs::HostPathDevice> device, vfs::HostPathEntry& retained) {
    device_owner_ = std::move(device);
    entry_ = &retained;
  }
  void Destroy() override {
    entry_->ReleaseFile();
    if (close_) close_->data_status.store(X_STATUS_SUCCESS, std::memory_order_release);
    delete this;
  }
  void ObserveCheckpointClose(std::shared_ptr<CheckpointCloseObservation> close) override {
    close_ = std::move(close);
  }
  X_STATUS ReadSync(std::span<uint8_t>, size_t, size_t* count) override {
    *count = 0;
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  X_STATUS WriteSync(std::span<const uint8_t>, size_t, size_t* count) override {
    *count = 0;
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
 private:
  std::shared_ptr<CheckpointCloseObservation> close_;
};
}  // namespace

class FreshProfileConEpoch::AvatarCacheStage::GuestAssetFile final
    : public vfs::File, public vfs::FileDispositionBackend {
 public:
  GuestAssetFile(const std::shared_ptr<vfs::HostPathDevice>& mount,
                 const std::filesystem::path& relative, uint32_t access)
      : GuestAssetFile(std::make_unique<StagedAssetEntry>(*mount, relative), access) {}
  void Adopt(std::unique_ptr<AssetFile> writer) { writer_ = std::move(writer); }
  void PublishOnClose(std::weak_ptr<AvatarCacheStage> workspace, Information info,
                      bool disposition_only = false) {
    workspace_ = std::move(workspace);
    namespace_info_ = info;
    disposition_only_ = disposition_only;
  }
  void Destroy() override {
    // All XFile requests have drained. The cache close still owns fsync and the
    // signed publication. Dropping this last writer discharges only its handle.
    X_STATUS status = X_STATUS_SUCCESS;
    if (auto workspace = workspace_.lock(); workspace && (delete_on_close_ || !disposition_only_)) {
      auto& device = static_cast<vfs::HostPathDevice&>(*device_owner_);
      const auto coordinate = entry_->RetainCheckpointCoordinate();
      status = delete_on_close_
          ? device.WithdrawAvatarCacheFile(*workspace, coordinate->path)
          : device.PublishAvatarCacheEntry(*workspace, coordinate->path, namespace_info_);
      if (XFAILED(status)) workspace->Cancel();
    }
    writer_.reset();
    if (close_) close_->data_status.store(status, std::memory_order_release);
    delete this;
  }
  void ObserveCheckpointClose(std::shared_ptr<CheckpointCloseObservation> close) override {
    close_ = std::move(close);
  }
  X_STATUS ReadSync(std::span<uint8_t> output, size_t offset, size_t* count) override {
    *count = 0;
    if (const auto status = Current(); XFAILED(status)) return status;
    if (!(file_access_ & (fs::FileAccess::kFileReadData | fs::FileAccess::kGenericRead |
                         fs::FileAccess::kGenericAll))) return X_STATUS_ACCESS_DENIED;
    const auto io = writer_->Read(offset, output);
    *count = io.bytes;
    return vfs::HostStorageError(io.error);
  }
  X_STATUS WriteSync(std::span<const uint8_t> input, size_t offset, size_t* count) override {
    *count = 0;
    if (const auto status = Current(); XFAILED(status)) return status;
    if (!Writable()) return X_STATUS_ACCESS_DENIED;
    const auto now = Clock::QueryGuestSystemTime();
    const auto io = writer_->Write(offset, input, now);
    *count = io.bytes;
    if (io.bytes) RememberSize(std::max<uint64_t>(namespace_info_.end_of_file, offset + io.bytes), now);
    return vfs::HostStorageError(io.error);
  }
  X_STATUS QueryInformation(Information* output) const override {
    if (!output) return X_STATUS_INVALID_PARAMETER;
    if (const auto status = Current(); XFAILED(status)) return status;
    if (disposition_only_) {
      *output = namespace_info_;
      return X_STATUS_SUCCESS;
    }
    return vfs::HostStorageError(writer_->Query(*output));
  }
  X_STATUS QueryAllocationSize(uint64_t* output) const override {
    if (!output) return X_STATUS_INVALID_PARAMETER;
    Information info;
    const auto status = QueryInformation(&info);
    if (XSUCCEEDED(status)) *output = info.allocation_size;
    return status;
  }
  X_STATUS SetAllocationSize(uint64_t length) override {
    if (!Writable()) return X_STATUS_ACCESS_DENIED;
    if (length > vfs::StfsLogicalSnapshot::kMaximumPayloadBytes) {
      return vfs::HostStorageError(Error(std::errc::file_too_large));
    }
    // Preserve the existing folder-file allocation policy. Growth allocates
    // when the guest writes and leaves EOF unchanged up to that write.
    return File::SetAllocationSize(length);
  }
  X_STATUS SetLength(size_t length) override {
    if (const auto status = Current(); XFAILED(status)) return status;
    if (!Writable()) return X_STATUS_ACCESS_DENIED;
    const auto now = Clock::QueryGuestSystemTime();
    const auto error = writer_->Resize(length, now);
    if (!error) RememberSize(length, now);
    return vfs::HostStorageError(error);
  }
  X_STATUS SetTimes(uint64_t creation, uint64_t access, uint64_t write) override {
    if (const auto status = Current(); XFAILED(status)) return status;
    if (!Writable()) return X_STATUS_ACCESS_DENIED;
    const auto error = writer_->SetTimes(creation, access, write);
    if (!error) {
      if (creation) namespace_info_.create_timestamp = creation;
      if (access) namespace_info_.access_timestamp = access;
      if (write) namespace_info_.write_timestamp = namespace_info_.change_timestamp = write;
    }
    return vfs::HostStorageError(error);
  }
  X_STATUS SetFileDisposition(bool pending) override {
    if (const auto status = Current(); XFAILED(status)) return status;
    if (!Writable() && !disposition_only_) return X_STATUS_ACCESS_DENIED;
    const auto error = writer_->DeleteOnClose(pending);
    if (!error) delete_on_close_ = pending;
    return vfs::HostStorageError(error);
  }
  X_STATUS Flush() override {
    if (const auto status = Current(); XFAILED(status)) return status;
    if (disposition_only_) return X_STATUS_NOT_SUPPORTED;
    return vfs::HostStorageError(writer_->Flush());
  }
 private:
  GuestAssetFile(std::unique_ptr<StagedAssetEntry> entry, uint32_t access)
      : File(access, entry.get()), entry_owner_(std::move(entry)) {}
  X_STATUS Current() const {
    return writer_ && device_owner_ && !device_owner_->namespace_retiring()
               ? X_STATUS_SUCCESS
               : vfs::HostStorageError(Error(std::errc::no_such_device));
  }
  bool Writable() const {
    return (file_access_ & (fs::FileAccess::kFileWriteData | fs::FileAccess::kGenericWrite |
                            fs::FileAccess::kGenericAll)) != 0;
  }
  void RememberSize(uint64_t size, uint64_t now) {
    namespace_info_.end_of_file = size;
    vfs::RoundFileAllocationSize(size, 4096, &namespace_info_.allocation_size);
    namespace_info_.write_timestamp = namespace_info_.change_timestamp = now;
  }
  std::unique_ptr<StagedAssetEntry> entry_owner_;
  std::unique_ptr<AssetFile> writer_;
  std::shared_ptr<CheckpointCloseObservation> close_;
  std::weak_ptr<AvatarCacheStage> workspace_;
  Information namespace_info_{};
  bool disposition_only_ = false;
  bool delete_on_close_ = false;
};

std::unique_ptr<vfs::File> FreshProfileConEpoch::AvatarCacheStage::OpenGuestAsset(
    const std::shared_ptr<vfs::HostPathDevice>& mount,
    const std::filesystem::path& relative, uint32_t access, std::error_code& error) try {
  if (!(access & (fs::FileAccess::kFileWriteData | fs::FileAccess::kGenericWrite |
                  fs::FileAccess::kGenericAll))) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  if ((error = AdmitGuestMount(mount))) return {};
  auto file = std::make_unique<GuestAssetFile>(mount, relative, access);
  auto writer = OverwriteAsset(relative, Clock::QueryGuestSystemTime(), error);
  if (!writer) return {};
  if (!mount->UsesCanonicalView(*state_->source->metadata)) {
    Cancel();
    error = Error(std::errc::operation_canceled);
    return {};
  }
  file->Adopt(std::move(writer));
  return file;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::AdmitGuestMount(
    const std::shared_ptr<vfs::HostPathDevice>& mount) {
  if (!mount || mount->is_read_only() || !state_->source->metadata) {
    return Error(std::errc::permission_denied);
  }
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error) return error;
  const bool same_mount = state_->guest_mount_identity == mount.get() &&
      !state_->guest_mount.owner_before(mount) && !mount.owner_before(state_->guest_mount);
  if (!mount->UsesCanonicalView(*state_->source->metadata) ||
      (state_->guest_mount_identity && !same_mount)) return Error(std::errc::permission_denied);
  state_->guest_mount = mount;
  state_->guest_mount_identity = mount.get();
  return {};
}

bool FreshProfileConEpoch::InstallAvatarMemberView(const Live& live, vfs::HostPathDevice& mount,
    std::shared_ptr<AvatarCacheStage> workspace) {
  return live.data_ && live.data_->metadata && !mount.is_read_only() &&
         (!workspace || workspace->state_->source == live.data_) &&
         mount.InstallCanonicalMetadataForMount(live.data_->metadata) &&
         (!workspace || mount.InstallAvatarCacheWorkspace(std::move(workspace)));
}

bool FreshProfileConEpoch::PrepareAvatarMemberView(
    const std::shared_ptr<AvatarCacheStage>& cache,
    const fs::ContentMutationOwner::ProfileHeaderPublication& header,
    vfs::HostPathDevice& mount) {
  return cache && cache->state_->source->header.get() == &header &&
         cache->state_->phase.load(std::memory_order_acquire) == AvatarCacheStage::State::Phase::kOpen &&
         InstallAvatarMemberView(Live(cache->state_->source), mount);
}

std::unique_ptr<FreshProfileConEpoch::Pending>
FreshProfileConEpoch::PrepareMemberAllocation(
    const Live& live, const std::shared_ptr<vfs::HostPathDevice>& mount,
    std::vector<Overlay> overlays, bool closing, std::error_code& error,
    const std::shared_ptr<AvatarCacheStage>& expected_cache) {
  if (!mount || global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  std::shared_ptr<vfs::HostPathDevice::AvatarCacheWorkspace> workspace;
  {
    // The original STFS control is already on its blocking I/O carrier.
    // Wait for the namespace to finish its current lookup before retaining
    // the workspace. Release this lock before any cache or file work.
    auto held = global_critical_region::AcquireDirect();
    if (mount->namespace_retiring()) {
      error = Error(std::errc::operation_canceled);
      return {};
    }
    workspace = mount->WorkingAvatarCache("AvatarAssets");
  }
  if (expected_cache && expected_cache != workspace) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  if (!workspace) return PreparePending(live, std::move(overlays), error);
  // The final close owns the mounted cache. Intermediate profile flushes
  // cannot seal it or advance the signed baseline under a live cache writer.
  auto cache = std::dynamic_pointer_cast<AvatarCacheStage>(workspace);
  if (!closing || !cache || cache->state_->source != live.data_) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  error = cache->AdmitGuestMount(mount);
  return error ? nullptr : cache->PrepareClose(error, std::move(overlays));
}

X_STATUS FreshProfileConEpoch::AvatarCacheStage::Open(
    const std::shared_ptr<vfs::HostPathDevice>& mount,
    const std::filesystem::path& relative, vfs::FileDisposition disposition,
    uint32_t access, bool directory, bool non_directory,
    vfs::File** output, vfs::FileAction* action) try {
  *output = nullptr;
  *action = vfs::FileAction::kDoesNotExist;
  if (const auto error = AdmitGuestMount(mount)) return vfs::HostStorageError(error);
  using vfs::FileDisposition;
  using vfs::FileAction;
  std::error_code error;
  if (relative == state_->directory) {
    if (non_directory) return X_STATUS_FILE_IS_A_DIRECTORY;
    if (disposition != FileDisposition::kOpen && disposition != FileDisposition::kCreate &&
        disposition != FileDisposition::kOpenIf) return X_STATUS_ACCESS_DENIED;
    auto handle = std::make_unique<WorkingCacheDirectoryFile>(access);
    bool created = false;
    if (disposition != FileDisposition::kOpen) {
      error = CreateDirectory(Clock::QueryGuestSystemTime());
      if (!error) {
        created = true;
      } else if (error != std::errc::file_exists || disposition == FileDisposition::kCreate) {
        if (error == std::errc::file_exists) *action = FileAction::kExists;
        return vfs::HostStorageError(error);
      }
    }
    vfs::File::Information info{};
    info.attributes = vfs::kFileAttributeDirectory;
    {
      auto lock = state_->Lock(error);
      if (error) return vfs::HostStorageError(error);
      if (!state_->existing_directory && !state_->created_directory) {
        return X_STATUS_OBJECT_NAME_NOT_FOUND;
      }
      if (state_->created_directory) {
        const auto times = state_->created_directory->FileTimes(error);
        if (!times) return vfs::HostStorageError(error);
        info.create_timestamp = (*times)[0];
        info.write_timestamp = info.change_timestamp = (*times)[1];
      }
    }
    vfs::HostPathEntry* retained = nullptr;
    const auto status = mount->PublishAvatarCacheEntry(*this, relative, info, &retained);
    if (XFAILED(status)) {
      if (created) Cancel();
      return status;
    }
    handle->Adopt(mount, *retained);
    *action = created ? FileAction::kCreated : FileAction::kOpened;
    *output = handle.release();
    return X_STATUS_SUCCESS;
  }
  if (directory) return X_STATUS_NOT_A_DIRECTORY;
  const auto key = CacheAssetKey(relative, state_->directory);
  if (key.empty()) return X_STATUS_OBJECT_NAME_NOT_FOUND;

  bool existed = false;
  const bool writable = (access & (fs::FileAccess::kFileWriteData |
      fs::FileAccess::kGenericWrite | fs::FileAccess::kGenericAll)) != 0;
  {
    auto lock = state_->Lock(error);
    if (error) return vfs::HostStorageError(error);
    if (!state_->existing_directory && !state_->created_directory) return X_STATUS_OBJECT_PATH_NOT_FOUND;
    const auto found = state_->files.find(key);
    const auto* original = state_->source->facts->proof->Find(relative);
    existed = original && !original->directory;
    if (found != state_->files.end()) {
      if (found->second->delete_on_close && found->second.use_count() != 1) {
        return X_STATUS(0xC0000056);  // STATUS_DELETE_PENDING
      }
      existed = !found->second->delete_on_close;
    }
    if (disposition == FileDisposition::kOpen && existed && !writable) {
      if (access & kDeleteAccess) {
        if (access & (fs::FileAccess::kFileReadData | fs::FileAccess::kGenericRead |
                      fs::FileAccess::kFileAppendData)) return X_STATUS_ACCESS_DENIED;
        if (found != state_->files.end() && found->second.use_count() != 1) {
          return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
        }
        auto slot = found == state_->files.end() ? std::make_shared<Slot>() : found->second;
        if (found == state_->files.end()) {
          slot->relative = original->relative;
          slot->existed = true;
        }
        vfs::File::Information info{};
        {
          auto held = global_critical_region::AcquireDirect();
          auto* entry = mount->ResolveCanonicalEntry(xe::path_to_utf8(slot->relative));
          if (!entry || (entry->attributes() & vfs::kFileAttributeDirectory)) {
            return X_STATUS_OBJECT_NAME_NOT_FOUND;
          }
          info = {entry->create_timestamp(), entry->access_timestamp(),
              entry->write_timestamp(), entry->write_timestamp(),
              entry->allocation_size(), entry->size(), entry->attributes()};
        }
        auto prune = std::make_unique<GuestAssetFile>(mount, slot->relative, access);
        prune->Adopt(std::unique_ptr<AssetFile>(new AssetFile(state_, slot)));
        prune->PublishOnClose(weak_from_this(), info, true);
        if (found == state_->files.end()) state_->files.emplace(key, std::move(slot));
        *output = prune.release();
        *action = FileAction::kOpened;
        return X_STATUS_SUCCESS;
      }
      if (found != state_->files.end() && found->second->stage) {
        auto reader = std::make_unique<GuestAssetFile>(mount, found->second->relative, access);
        reader->Adopt(std::unique_ptr<AssetFile>(new AssetFile(state_, found->second)));
        *output = reader.release();
        *action = FileAction::kOpened;
        return X_STATUS_SUCCESS;
      }
      if (original && !original->directory) {
        auto held = global_critical_region::AcquireDirect();
        auto* entry = mount->ResolveCanonicalEntry(xe::path_to_utf8(original->relative));
        const auto status = entry ? entry->Open(access, output) : X_STATUS_OBJECT_NAME_NOT_FOUND;
        if (XSUCCEEDED(status)) *action = FileAction::kOpened;
        return status;
      }
    }
  }
  if (disposition == FileDisposition::kOpen && !existed) return X_STATUS_OBJECT_NAME_NOT_FOUND;
  if (disposition != FileDisposition::kOverwriteIf) return X_STATUS_ACCESS_DENIED;
  auto file = OpenGuestAsset(mount, relative, access, error);
  if (!file) return vfs::HostStorageError(error);
  vfs::File::Information info{};
  auto status = file->QueryInformation(&info);
  if (XSUCCEEDED(status)) status = mount->PublishAvatarCacheEntry(*this, relative, info);
  if (XFAILED(status)) {
    Cancel();
    return status;
  }
  static_cast<GuestAssetFile&>(*file).PublishOnClose(weak_from_this(), info);
  *action = existed ? FileAction::kOverwritten : FileAction::kCreated;
  *output = file.release();
  return X_STATUS_SUCCESS;
} catch (const std::bad_alloc&) {
  Cancel();
  return X_STATUS_NO_MEMORY;
}

FreshProfileConEpoch::AvatarCacheStage::AvatarCacheStage(std::shared_ptr<State> state)
    : state_(std::move(state)) {}
FreshProfileConEpoch::AvatarCacheStage::~AvatarCacheStage() { Cancel(); }
void FreshProfileConEpoch::AvatarCacheStage::Cancel() noexcept {
  state_->phase.store(State::Phase::kCanceled, std::memory_order_release);
}
bool FreshProfileConEpoch::AvatarCacheStage::AcceptsSuccessor(
    const vfs::StfsCanonicalMetadataView& view) const noexcept {
  return state_->phase.load(std::memory_order_acquire) == State::Phase::kPrepared &&
         state_->successor_proof == view.proof();
}

std::unique_ptr<FreshProfileConEpoch::AvatarCacheStage>
FreshProfileConEpoch::BeginAvatarCache(const Live& live, std::error_code& error) try {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !live.data_ ||
      !live.data_->source.volume || !live.data_->source.members ||
      !live.data_->facts || !live.data_->facts->proof || !live.data_->admission) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }
  const auto& source = live.data_->source;
  const auto recovery = source.volume->recovery();
  if (!recovery || (error = recovery->CheckTarget(*source.members->base()))) {
    if (!error) error = Error(std::errc::operation_not_supported);
    return {};
  }
  auto state = std::make_shared<AvatarCacheStage::State>();
  state->source = live.data_;
  state->recovery = recovery;
  if (const auto* existing = live.data_->facts->proof->Find(state->directory)) {
    if (!existing->directory) {
      error = Error(std::errc::not_a_directory);
      return {};
    }
    state->directory = existing->relative;
    state->existing_directory = true;
  }
  return std::unique_ptr<AvatarCacheStage>(new AvatarCacheStage(std::move(state)));
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::CreateDirectory(uint64_t created_at) {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error) return error;
  if (state_->existing_directory || state_->created_directory) {
    return Error(std::errc::file_exists);
  }
  if (!created_at) return Error(std::errc::invalid_argument);
  state_->created_directory = CacheTimes(state_->directory, created_at, created_at, error);
  return error;
}

std::unique_ptr<FreshProfileConEpoch::AvatarCacheStage::AssetFile>
FreshProfileConEpoch::AvatarCacheStage::OverwriteAsset(
    const std::filesystem::path& path, uint64_t opened_at, std::error_code& error) try {
  auto lock = state_->Lock(error);
  if (error) return {};
  const auto key = CacheAssetKey(path, state_->directory);
  if (key.empty() || (!state_->existing_directory && !state_->created_directory)) {
    error = Error(std::errc::invalid_argument);
    return {};
  }
  const auto* original = state_->source->facts->proof->Find(path);
  const auto previous = state_->files.find(key);
  if ((original && original->directory) ||
      (previous != state_->files.end() && previous->second.use_count() != 1)) {
    error = Error(original && original->directory ? std::errc::is_a_directory
                                                  : std::errc::device_or_resource_busy);
    return {};
  }
  if (previous == state_->files.end() &&
      state_->files.size() == vfs::StfsLogicalSnapshot::kMaximumMembers) {
    error = Error(std::errc::file_too_large);
    return {};
  }
  if (previous != state_->files.end() && previous->second->stage) {
    const auto& slot = previous->second;
    auto result = std::unique_ptr<AssetFile>(new AssetFile(state_, slot));
    error = slot->stage->ResizeResult(0);
    slot->failure = error;
    if (error) return {};
    state_->staged_bytes -= slot->size;
    slot->size = 0;
    slot->written_at = opened_at;
    slot->delete_on_close = false;
    return result;
  }
  auto slot = std::make_shared<Slot>();
  slot->existed = original != nullptr;
  slot->relative = original ? original->relative :
      (previous == state_->files.end() ? path : previous->second->relative);
  slot->created_at = opened_at;
  slot->written_at = opened_at;
  if (original) {
    const auto times = original->metadata.FileTimes(error);
    if (!times) return {};
    slot->created_at = (*times)[0];
  }
  for (unsigned attempt = 0; attempt < 8; ++attempt) {
    bool created = false;
    slot->stage = state_->recovery->root()->CreateSnapshotStage(NewCacheStageName(), created, error);
    if (slot->stage || created || error != std::errc::file_exists) break;
  }
  if (!slot->stage) {
    if (!error) error = Error(std::errc::io_error);
    return {};
  }
  auto result = std::unique_ptr<AssetFile>(new AssetFile(state_, slot));
  state_->files.insert_or_assign(key, std::move(slot));
  return result;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
} catch (const std::system_error& failure) {
  error = failure.code();
  return {};
}

std::error_code FreshProfileConEpoch::AvatarCacheStage::Prune(
    const std::filesystem::path& path) try {
  std::error_code error;
  auto lock = state_->Lock(error);
  if (error) return error;
  const auto key = CacheAssetKey(path, state_->directory);
  if (key.empty()) return Error(std::errc::invalid_argument);
  const auto found = state_->files.find(key);
  if (found != state_->files.end()) {
    if (found->second.use_count() != 1) return Error(std::errc::device_or_resource_busy);
    if (found->second->delete_on_close) return Error(std::errc::no_such_file_or_directory);
    found->second->delete_on_close = true;
    return {};
  }
  const auto* original = state_->source->facts->proof->Find(path);
  if (!original) return Error(std::errc::no_such_file_or_directory);
  if (original->directory) return Error(std::errc::is_a_directory);
  auto slot = std::make_shared<Slot>();
  slot->relative = original->relative;
  slot->existed = true;
  slot->delete_on_close = true;
  state_->files.emplace(key, std::move(slot));
  return {};
} catch (const std::bad_alloc&) {
  return Error(std::errc::not_enough_memory);
}

std::unique_ptr<FreshProfileConEpoch::Pending>
FreshProfileConEpoch::AvatarCacheStage::PrepareClose(std::error_code& error,
    std::vector<Overlay> overlays) try {
  // Release the mount pin outside the stage lock, including on failure.
  std::shared_ptr<vfs::HostPathDevice> mount;
  auto lock = state_->Lock(error);
  if (error) return {};
  if (state_->guest_mount_identity) {
    mount = state_->guest_mount.lock();
    if (!mount || !mount->UsesCanonicalView(*state_->source->metadata)) {
      error = Error(std::errc::operation_canceled);
      return {};
    }
  }
  if (std::ranges::any_of(state_->files, [](const auto& file) {
        return file.second.use_count() != 1;
      })) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  AvatarCacheOverlay changes;
  changes.created_directory = state_->created_directory;
  using Action = AvatarCacheOverlay::FileEdit::Action;
  uint64_t staged_bytes = 0;
  for (const auto& [key, slot] : state_->files) {
    if (slot->delete_on_close) {
      if (slot->existed) changes.files.push_back({Action::kDelete, slot->relative, {}, {}});
      continue;
    }
    // A delete-only handle that closed after clearing disposition owns no
    // output file. Keep the authenticated original and omit a journal edit.
    if (!slot->stage) continue;
    if ((error = slot->failure) || (error = slot->stage->FlushResult())) return {};
    const auto file = slot->stage->QueryMetadata(error);
    if (!file) return {};
    if (file->size != slot->size) {
      error = Error(std::errc::state_not_recoverable);
      return {};
    }
    if (file->size > vfs::StfsLogicalSnapshot::kMaximumPayloadBytes - staged_bytes) {
      error = Error(std::errc::file_too_large);
      return {};
    }
    staged_bytes += file->size;
    auto bytes = std::make_shared<std::vector<uint8_t>>(size_t(file->size));
    for (size_t offset = 0; offset < bytes->size();) {
      auto part = std::span(*bytes).subspan(offset, std::min(bytes->size() - offset, size_t(1 << 20)));
      const auto io = slot->stage->ReadResult(offset, part);
      if (io.error || !io.bytes || io.bytes > part.size()) {
        error = io.error ? io.error : Error(std::errc::io_error);
        return {};
      }
      offset += io.bytes;
    }
    const auto after = slot->stage->QueryMetadata(error);
    if (!after) return {};
    if (after->size != file->size || after->write_timestamp != file->write_timestamp ||
        after->change_timestamp != file->change_timestamp) {
      error = Error(std::errc::state_not_recoverable);
      return {};
    }
    auto times = CacheTimes(slot->relative, slot->created_at, slot->written_at, error);
    if (!times) return {};
    changes.files.push_back({slot->existed ? Action::kReplace : Action::kCreate,
        slot->relative, std::move(bytes), std::move(times)});
  }
  auto pending = PreparePending(Live(state_->source), std::move(overlays), &changes, error);
  if (pending && mount && !mount->UsesCanonicalView(*state_->source->metadata)) {
    Cancel();
  }
  if (pending) {
    state_->successor_proof = pending->facts().proof;
    auto open = State::Phase::kOpen;
    if (!state_->phase.compare_exchange_strong(open, State::Phase::kPrepared,
                                              std::memory_order_acq_rel)) {
      error = Error(std::errc::operation_canceled);
      return {};
    }
  }
  return pending;
} catch (const std::bad_alloc&) {
  error = Error(std::errc::not_enough_memory);
  return {};
}
std::shared_ptr<const vfs::StfsCanonicalMetadataProof>
FreshProfileConEpoch::ReadMetadataProof(std::span<const uint8_t> bytes,
    const fs::ManagedDeviceIdentity& managed,const std::filesystem::path& package,
    std::error_code& error) {
  error.clear();
  if(bytes.size()<kAligned+32 || bytes.size()>wire::kMaximumMetadataBytes ||
      con::NativeHeaderAlignedSize(bytes)!=kAligned) {
    error=Error(std::errc::bad_message);return {};
  }
  Reader r{bytes.subspan(kAligned,bytes.size()-kAligned-32)};
  const auto digest=wire::Digest(r.bytes,error);
  const auto magic = r.Take(8);
  if (error || !Same(digest, bytes.last(32)) || !ProofMap(magic)) {
    error = Error(std::errc::bad_message);
    return {};
  }
  if (!ReadCanonicalBinding(r, managed, package, CanonicalBinding::kCurrent, error)) {
    return {};
  }
  r.U64(); // Global declaration is provenance, NEVER synthetic root birth.
  const auto count=r.U32(),legacy_bytes=r.U32();const auto legacy=r.Take(legacy_bytes);
  const auto identity=Profile(package);
  if(!r.good || !identity || count>vfs::StfsLogicalSnapshot::kMaximumMembers ||
      !ValidMapOrigin(magic,legacy,*identity,package)) {error=Error(std::errc::bad_message);return {};}
  struct Row {
    std::filesystem::path path;bool directory=false;uint64_t size=0;
    vfs::StfsSnapshotMetadata time;vfs::StfsSnapshotMemberLayout layout;
  };
  try {
    std::vector<Row> rows;rows.reserve(count);
    for(uint32_t i=0;i<count;++i) {
      Row row;row.path=r.Path();const auto directory=r.U32();row.directory=directory==1;row.size=r.U64();
      row.time={row.path,r.U16(),r.U16(),r.U16(),r.U16()};
      row.layout={row.path,r.U32(),r.U32(),r.U32()};
      r.Take(32); // Legacy SHA256 is not native metadata/payload authority.
      if(!r.good || directory>1){error=Error(std::errc::bad_message);return {};}
      rows.push_back(std::move(row));
    }
    const auto n=r.U32();
    if(!n || n>vfs::StfsCanonicalMetadataProof::kMaximumProofBytes) {
      error=Error(std::errc::bad_message);return {};
    }
    const auto encoded=r.Take(n);
    if(!r.good || !r.bytes.empty()){error=Error(std::errc::bad_message);return {};}
    constexpr auto offset=offsetof(vfs::XContentContainerHeader,content_metadata)+
        offsetof(vfs::XContentMetadata,volume_descriptor);
    const auto proof=vfs::StfsCanonicalMetadataProof::Decode(encoded,bytes.subspan(offset,36),error);
    if(!proof || proof->rows().size()!=rows.size()) {
      if(!error)error=Error(std::errc::bad_message);return {};
    }
    // The compact map follows the source census (parents then descendants).
    // The signed FileTable sorts full native paths. A sibling such as
    // AvatarAssets-old can therefore precede AvatarAssets/child only there.
    std::vector<bool> seen(rows.size());
    for(const auto& a:rows) {
      const auto* b=proof->Find(a.path);
      if(!b || a.path!=b->relative || b->entry_index>=seen.size() ||
          seen[b->entry_index] || a.directory!=b->directory || a.size!=b->size ||
          a.time.create_date!=b->metadata.create_date || a.time.create_time!=b->metadata.create_time ||
          a.time.modified_date!=b->metadata.modified_date || a.time.modified_time!=b->metadata.modified_time ||
          a.layout.entry_index!=b->entry_index || a.layout.start_block!=b->start_block ||
          a.layout.block_count!=b->block_count) {error=Error(std::errc::bad_message);return {};}
      seen[b->entry_index]=true;
    }
    return proof;
  }catch(const std::bad_alloc&){error=Error(std::errc::not_enough_memory);return {};}
}
std::error_code con::NativeFolderHeaderFormat::ValidateCanonicalReplay(
    const fs::ManagedDeviceIdentity& identity, const std::filesystem::path& package,
    std::span<const uint8_t> before, std::span<const uint8_t> intended,
    fs::ContentPackageStreamSource& successor) const {
  if (auto error = ValidateCurrent(package, before)) return error;
  if (auto error = ValidateCurrent(package, intended)) return error;
  if (auto error = ValidateCanonicalNativeDelta(before, intended)) return error;
  std::error_code error;
  const auto proof = FreshProfileConEpoch::ReadMetadataProof(intended, identity, package, error);
  if (!proof) return error;

  if (before.size() < kAligned + 32 || !FreshProfileConEpoch::HasCanonicalMapMarker(before)) {
    return Error(std::errc::bad_message);
  }
  const auto old_tail = before.subspan(kAligned, before.size() - kAligned - 32);
  Reader old{old_tail};
  Reader next{intended.subspan(kAligned, intended.size() - kAligned - 32)};
  const auto old_magic = old.Take(8);
  const auto next_magic = next.Take(8);
  if (Same(old_magic, kFreshMagic) != Same(next_magic, kFreshMagic)) {
    return Error(std::errc::bad_message);
  }
  const bool legacy = Same(old_magic, kLegacyMagic);
  if (legacy) {
    // 001 was fully checked before the journal was issued. It carries no
    // detached proof, and the physical tree may already be partly published.
    const auto digest = wire::Digest(old_tail, error);
    if (error || !Same(digest, before.last(32))) return error ? error : Error(std::errc::bad_message);
  } else if (!FreshProfileConEpoch::ReadMetadataProof(before, identity, package, error)) {
    return error;
  }
  // Layout version, managed identity, exact package coordinate, creation
  // provenance and original legacy bytes never change during a member edit.
  constexpr size_t source_binding_size = 4 + 16 + 8 + 8;
  if (!Same(old.Take(source_binding_size), next.Take(source_binding_size)) ||
      old.Path() != next.Path() || old.U64() != next.U64()) {
    return Error(std::errc::bad_message);
  }
  old.U32();
  next.U32();
  const auto old_legacy = old.Take(old.U32());
  const auto next_legacy = next.Take(next.U32());
  if (!old.good || !next.good || !Same(old_legacy, next_legacy) ||
      proof->rows().size() != successor.members().size()) {
    return Error(std::errc::bad_message);
  }

  // Startup recovery must prove the complete intended tree before publishing
  // any journal member. File blocks come from immutable current or intended
  // bytes. Use the signed hash tables without materializing another image.
  uint64_t extent = 0;
  std::vector<bool> checked(proof->rows().size());
  for (size_t i = 0; i < successor.members().size(); ++i) {
    const auto& member = successor.members()[i];
    const auto* row = proof->Find(member.relative);
    if (!row || row->relative != member.relative || row->size != member.size ||
        row->directory != member.directory || row->entry_index >= checked.size() ||
        checked[row->entry_index]) {
      return Error(std::errc::bad_message);
    }
    checked[row->entry_index] = true;
    if (row->directory) continue;
    extent += uint64_t(row->block_count) * 4096;
    for (uint32_t block = 0; block < row->block_count; ++block) {
      const auto offset = uint64_t(block) * 4096;
      std::array<uint8_t, 4096> bytes{};
      const auto count = size_t(std::min<uint64_t>(bytes.size(), row->size - offset));
      const auto read = successor.Read(i, offset, std::span(bytes).first(count));
      if (read.error) return read.error;
      if (read.bytes != count) return Error(std::errc::io_error);
      if (auto mismatch = proof->VerifyMemberBlock(member.relative, block, bytes)) return mismatch;
    }
  }
  vfs::XContentContainerHeader header{};
  std::memcpy(&header, intended.data(), sizeof(header));
  return uint64_t(header.content_metadata.content_size) <= extent
      ? std::error_code{} : Error(std::errc::bad_message);
}
// A pending canonical source overlays only explicit output members over the
// SAME immutable whole before source. It never recaptures a path, reads a
// mutable File, or treats equal bytes as a write/Flush/time receipt.
struct FreshProfileConEpoch::Pending::Data final:fs::ContentPackageStreamSource {
  struct Row {
    fs::ContentPackageStreamMember member;
    std::optional<size_t> original;
    std::shared_ptr<const std::vector<uint8_t>> output;
  };
  using Rows = std::map<std::filesystem::path, Row>;
  using Times = std::map<std::filesystem::path, vfs::StfsSnapshotMetadata>;
  using Member = fs::ContentMutationOwner::CanonicalProfileMapChange::Member;
  static std::error_code ApplyCacheChanges(const AvatarCacheOverlay&, Rows&,
                                           Times&, std::vector<Member>&);
  std::shared_ptr<Live::Data> parent;
  std::vector<Row> rows;
  std::vector<fs::ContentPackageStreamMember> members_;
  Reopened facts;
  std::vector<uint8_t> map;
  std::shared_ptr<const std::vector<uint8_t>> signed_header;
  std::shared_ptr<const fs::ContentMutationOwner::CanonicalProfileMapChange> change;
  std::shared_ptr<const std::vector<
      fs::ContentMutationOwner::CanonicalProfileMapChange::Member>> writes;
  std::span<const fs::ContentPackageStreamMember> members() const override {
    return members_;
  }
  fs::FileIoResult Read(size_t member,uint64_t offset,
      std::span<uint8_t> output) override {
    if(member>=rows.size())return {Error(std::errc::invalid_argument),0};
    const auto& row=rows[member];
    if(row.original)return parent->snapshot->Read(*row.original,offset,output);
    if(!row.output || row.member.directory)return {Error(std::errc::invalid_argument),0};
    if(offset>=row.output->size())return {};
    const auto count=std::min<uint64_t>(output.size(),row.output->size()-offset);
    std::copy_n(row.output->data()+size_t(offset),size_t(count),output.data());
    return {{},size_t(count)};
  }
  std::error_code CheckCurrent() const override {
    return parent->snapshot->CheckCurrent();
  }
};

std::error_code FreshProfileConEpoch::Pending::Data::ApplyCacheChanges(
    const AvatarCacheOverlay& changes, Rows& rows, Times& times,
    std::vector<Member>& writes) {
  std::error_code error;
  const auto existing = std::ranges::find_if(rows, [](const auto& entry) {
    return !entry.first.has_parent_path() &&
           xe::utf8::equal_case(entry.first.generic_string(), "AvatarAssets");
  });
  const std::filesystem::path directory =
      existing == rows.end() ? std::filesystem::path("AvatarAssets")
                             : existing->first;
  if (changes.created_directory) {
    const auto& metadata = *changes.created_directory;
    if (existing != rows.end()) return Error(std::errc::file_exists);
    if (metadata.relative != directory) return Error(std::errc::invalid_argument);
    if (!metadata.FileTimes(error)) return error;
    rows.emplace(directory, Row{{directory, 0, true}, {}, {}});
    times.emplace(directory, metadata);
    writes.push_back({directory, false, {}, true});
  } else if (existing == rows.end() || !existing->second.member.directory) {
    return Error(std::errc::not_a_directory);
  }

  std::set<std::filesystem::path> edited;
  using Action = AvatarCacheOverlay::FileEdit::Action;
  for (const auto& edit : changes.files) {
    const auto& path = edit.relative;
    if (CacheAssetKey(path, directory).empty() || !edited.insert(path).second) {
      return Error(std::errc::invalid_argument);
    }
    const auto row = rows.find(path);
    if (edit.action == Action::kCreate) {
      if (row != rows.end()) return Error(std::errc::file_exists);
    } else if (row == rows.end() || row->second.member.directory) {
      return Error(std::errc::state_not_recoverable);
    }

    if (edit.action == Action::kDelete) {
      if (edit.bytes || edit.metadata) return Error(std::errc::invalid_argument);
      rows.erase(row);
      times.erase(path);
    } else {
      if (!edit.bytes || !edit.metadata || edit.metadata->relative != path) {
        return Error(std::errc::invalid_argument);
      }
      if (edit.bytes->size() > vfs::StfsLogicalSnapshot::kMaximumPayloadBytes) {
        return Error(std::errc::file_too_large);
      }
      if (!edit.metadata->FileTimes(error)) return error;
      rows.insert_or_assign(path, Row{{path, edit.bytes->size(), false}, {}, edit.bytes});
      times.insert_or_assign(path, *edit.metadata);
    }
    writes.push_back({path, edit.action != Action::kCreate, edit.bytes});
  }
  return {};
}

FreshProfileConEpoch::Pending::Pending(std::unique_ptr<Data> data)
    :data_(std::move(data)) {}
FreshProfileConEpoch::Pending::~Pending()=default;
const FreshProfileConEpoch::Reopened& FreshProfileConEpoch::Pending::facts() const {
  return data_->facts;
}
bool FreshProfileConEpoch::Pending::descriptor_unchanged() const {
  return data_->facts.logical->descriptor()==data_->parent->facts->logical->descriptor();
}
std::shared_ptr<const ::xe::kernel::NativeProfileGpdStageSeedMetadata>
FreshProfileConEpoch::GpdSeedMetadata(const Live& live,
    std::shared_ptr<const fs::HostStorageSnapshotToken> before,std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread() || !live.data_ || !before ||
      !before->exists() || !live.data_->admission ||
      live.data_->admission->members()!=live.data_->source.members ||
      before->root()!=live.data_->source.members->base()) {
    error=Error(std::errc::permission_denied);return {};
  }
  const auto& members=live.data_->admission->expected();
  const auto admitted=std::find_if(members.begin(),members.end(),[&](const auto& row) {
    return row.kind==fs::ProfileArtifactKind::kGpd && row.token==before;
  });
  const auto& metadata=live.data_->facts->metadata;
  const auto native=std::find_if(metadata.begin(),metadata.end(),[&](const auto& row) {
    return row.relative==before->relative();
  });
  const auto rows=live.data_->snapshot->members();
  const auto row=std::find_if(rows.begin(),rows.end(),[&](const auto& value) {
    return value.relative==before->relative();
  });
  if(admitted==members.end() || native==metadata.end() || row==rows.end() ||
      row->directory || row->size!=before->bytes().size()) {
    error=Error(std::errc::state_not_recoverable);return {};
  }
  const auto times=native->FileTimes(error);if(!times)return {};
  // The source-owned Live already authenticated these complete immutable
  // bytes/FAT words against its signed directory root. Join this exact GPD
  // admission token as well; Stage::Create still performs the real physical
  // before guard before any stage effect. No new path/source read occurs here.
  std::array<uint8_t,65536> bytes;
  for(size_t off=0;off<before->bytes().size();) {
    const auto count=std::min(bytes.size(),before->bytes().size()-off);
    const auto io=live.data_->snapshot->Read(size_t(row-rows.begin()),off,std::span(bytes).first(count));
    if(io.error || io.bytes!=count ||
        !std::equal(bytes.begin(),bytes.begin()+count,before->bytes().begin()+off)) {
      error=io.error?io.error:Error(std::errc::state_not_recoverable);return {};
    }
    off+=count;
  }
  return std::shared_ptr<const ::xe::kernel::NativeProfileGpdStageSeedMetadata>(
      new ::xe::kernel::NativeProfileGpdStageSeedMetadata(std::move(before),(*times)[1],(*times)[0]));
}
std::unique_ptr<FreshProfileConEpoch::Pending> FreshProfileConEpoch::PreparePending(
    const Live& live,std::vector<Overlay> overlays,std::error_code& error) {
  return PreparePending(live, std::move(overlays), nullptr, error);
}

std::unique_ptr<FreshProfileConEpoch::Pending> FreshProfileConEpoch::PreparePending(
    const Live& live,std::vector<Overlay> overlays,const AvatarCacheOverlay* cache,
    std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread() || !live.data_ ||
      !live.data_->admission || !live.data_->header || !live.data_->snapshot ||
      live.data_->admission->members()!=live.data_->source.members ||
      live.data_->admission->header()!=live.data_->header ||
      live.data_->header->expected()!=live.data_->before) {
    error=Error(std::errc::permission_denied);return {};
  }
  try {
    auto data=std::make_unique<Pending::Data>();data->parent=live.data_;
    const auto original=live.data_->snapshot->members();
    if(original.size()!=live.data_->facts->metadata.size()) {
      error=Error(std::errc::state_not_recoverable);return {};
    }
    Pending::Data::Rows rows;
    Pending::Data::Times times;
    for(size_t i=0;i<original.size();++i) {
      rows.emplace(original[i].relative,Pending::Data::Row{original[i],i,{}});
      times.emplace(original[i].relative,live.data_->facts->metadata[i]);
    }
    std::set<std::filesystem::path> changed;
    auto writes = std::make_shared<std::vector<Pending::Data::Member>>();
    writes->reserve(overlays.size());
    for(const auto& edit:overlays) {
      if(!edit.before || edit.before->root()!=live.data_->source.members->base() ||
          edit.before->relative().has_parent_path() ||
          !changed.insert(edit.before->relative()).second ||
          (edit.remove ? bool(edit.bytes) || !edit.before->exists() ||
                             edit.write_time_changed
                       : !edit.bytes || edit.bytes->size() >
                             vfs::StfsLogicalSnapshot::kMaximumPayloadBytes)) {
        error=Error(std::errc::invalid_argument);return {};
      }
      const auto admitted=std::find_if(live.data_->admission->expected().begin(),
          live.data_->admission->expected().end(),[&](const auto& member) {
            return member.kind!=fs::ProfileArtifactKind::kPackageHeader &&
                member.token==edit.before;
          });
      if(admitted==live.data_->admission->expected().end()) {
        error=Error(std::errc::permission_denied);return {};
      }
      auto existing=rows.find(edit.before->relative());
      if(edit.before->exists()) {
        if(existing==rows.end() || existing->second.member.directory ||
            !existing->second.original || edit.new_creation_filetime ||
            existing->second.member.size!=edit.before->bytes().size()) {
          error=Error(std::errc::state_not_recoverable);return {};
        }
        // Exact original immutable bytes join the admitted token. No second
        // filesystem read or sufficiently-large/parseable-file heuristic.
        std::array<uint8_t,65536> buffer;
        for(size_t off=0;off<edit.before->bytes().size();) {
          const auto count=std::min(buffer.size(),edit.before->bytes().size()-off);
          const auto io=live.data_->snapshot->Read(*existing->second.original,off,
              std::span(buffer).first(count));
          if(io.error || io.bytes!=count ||
              !std::equal(buffer.begin(),buffer.begin()+count,edit.before->bytes().begin()+off)) {
            error=io.error?io.error:Error(std::errc::state_not_recoverable);return {};
          }
          off+=count;
        }
        if (edit.remove) {
          rows.erase(existing);
          times.erase(edit.before->relative());
          writes->push_back({edit.before->relative(), true, {}});
          continue;
        }
        if(edit.write_time_changed) {
          const auto updated=times.at(edit.before->relative()).WithModifiedFileTime(
              edit.actual_write_filetime,error);
          if(!updated)return {};
          times.at(edit.before->relative())=*updated;
        }
      } else {
        if(existing!=rows.end() || !edit.new_creation_filetime || !edit.write_time_changed) {
          error=Error(std::errc::operation_not_supported);return {};
        }
        fs::FileInfo actual{};actual.create_timestamp=*edit.new_creation_filetime;
        actual.write_timestamp=edit.actual_write_filetime;
        auto native=vfs::StfsSnapshotMetadata::FromFileInfo(edit.before->relative(),actual,error);
        if(!native)return {};
        times.emplace(edit.before->relative(),*native);
      }
      rows.insert_or_assign(edit.before->relative(),Pending::Data::Row{
          {edit.before->relative(),edit.bytes->size(),false},{},edit.bytes});
      if (!edit.before->exists() || !Same(edit.before->bytes(), *edit.bytes)) {
        writes->push_back({edit.before->relative(), edit.before->exists(), edit.bytes});
      }
    }
    if (cache) {
      if (cache->files.size() > vfs::StfsLogicalSnapshot::kMaximumMembers) {
        error = Error(std::errc::file_too_large);
        return {};
      }
      error = Pending::Data::ApplyCacheChanges(*cache, rows, times, *writes);
      if (error) return {};
    }
    data->writes = std::move(writes);
    data->facts.declared_creation=live.data_->facts->declared_creation;
    data->facts.original_legacy_header=live.data_->facts->original_legacy_header;
    for(auto& [path,row]:rows) {
      data->members_.push_back(row.member);data->rows.push_back(std::move(row));
      data->facts.metadata.push_back(times.at(path));
    }
    data->facts.logical=vfs::StfsLogicalSnapshot::Build(*data,data->facts.metadata,error);
    if(!data->facts.logical)return {};
    // Immutable format work precedes the actual publication/cache/model cut.
    data->facts.proof=vfs::StfsCanonicalMetadataProof::Capture(*data->facts.logical,error);
    if(!data->facts.proof)return {};
    data->map=Map(data->facts,*live.data_->source.volume->identity(),
        live.data_->source.package,*data,error);
    if(error)return {};
    if(data->map.size()>wire::kMaximumMetadataBytes-kAligned) {
      error=Error(std::errc::file_too_large);return {};
    }
    return std::unique_ptr<Pending>(new Pending(std::move(data)));
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);return {};}
}

std::shared_ptr<const std::vector<uint8_t>>
FreshProfileConEpoch::SealOrdinaryMemberChanges(
    const Live& live, std::vector<Overlay> edits,
    const ConsoleSigningIdentity& signer, std::error_code& error) {
  if (!live.data_ ||
      !std::ranges::equal(signer.certificate(), live.data_->trusted)) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  const auto pending = PreparePending(live, std::move(edits), error);
  if (!pending) return {};

  const auto prefix = live.header_before()->bytes().first(kAligned);
  std::vector<uint8_t> signed_header(prefix.begin(), prefix.end());
  constexpr size_t kDescriptorOffset =
      offsetof(vfs::XContentContainerHeader, content_metadata) +
      offsetof(vfs::XContentMetadata, volume_descriptor);
  const auto descriptor = pending->facts().logical->descriptor();
  std::ranges::copy(descriptor, signed_header.begin() + kDescriptorOffset);
  if ((error = con::SignNativeHeader(signed_header, signer))) return {};
  const auto change = pending->BindSignedHeader(signed_header, error);
  if (!change) return {};

  // Only the protected staging file is changed here. The journal will publish
  // its Header and members together. Native SAVE still uses the signed prefix
  // returned by the original guest signer and raw write.
  const auto& header = live.data_->header;
  const auto written = header->Write(0, signed_header);
  if (written.error || written.bytes != signed_header.size()) {
    error = written.error ? written.error : Error(std::errc::io_error);
    return {};
  }
  return header->SealCanonicalMap(change, error);
}
std::shared_ptr<const fs::ContentMutationOwner::CanonicalProfileMapChange>
FreshProfileConEpoch::Pending::BindSignedHeader(std::span<const uint8_t> actual,
    std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread() || actual.size()!=kAligned ||
      !data_->parent || !data_->parent->before) {
    error=Error(std::errc::operation_not_permitted);return {};
  }
  if(data_->change) {
    if(std::equal(actual.begin(),actual.end(),data_->signed_header->begin()))return data_->change;
    error=Error(std::errc::operation_canceled);return {};
  }
  const auto expected=Profile(data_->parent->source.package);
  if(!expected){error=Error(std::errc::invalid_argument);return {};}
  uint64_t extent=0;
  for(const auto& row:data_->members_)if(!row.directory) {
    if(row.size>UINT64_MAX-0xFFF || extent>UINT64_MAX-((row.size+0xFFF)&~uint64_t(0xFFF))) {
      error=Error(std::errc::value_too_large);return {};
    }
    extent+=(row.size+0xFFF)&~uint64_t(0xFFF);
  }
  const auto facts=con::ValidateNativeHeader(actual,*expected,extent,data_->parent->trusted,error);
  if(!facts || facts->descriptor!=data_->facts.logical->descriptor()) {
    if(!error)error=Error(std::errc::bad_message);return {};
  }
  const auto before=data_->parent->before->bytes();
  if(before.size()<kAligned || con::NativeHeaderAlignedSize(before)!=kAligned) {
    error=Error(std::errc::bad_message);return {};
  }
  error = ValidateCanonicalNativeDelta(before, actual);
  if (error) return {};
  try {
    auto bytes=std::make_shared<std::vector<uint8_t>>(actual.begin(),actual.end());
    bytes->insert(bytes->end(),data_->map.begin(),data_->map.end());
    data_->signed_header=std::move(bytes);
    data_->change=std::shared_ptr<const fs::ContentMutationOwner::CanonicalProfileMapChange>(
        new fs::ContentMutationOwner::CanonicalProfileMapChange(data_->parent->before,
            {actual.begin(),actual.end()},data_->signed_header,data_->parent,
            data_->writes,data_->parent->snapshot));
    return data_->change;
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);return {};}
}
std::unique_ptr<FreshProfileConEpoch::Live>
FreshProfileConEpoch::Pending::PrepareSuccessor(
    const fs::ProfilePublicationIntentStore::PreparedContinuation& storage,
    std::error_code& error) const {
  error.clear();
  if(global_critical_region::is_held_by_current_thread() || !data_->change ||
      !data_->signed_header || !storage.batch() ||
      storage.predecessor()!=data_->parent->admission || !storage.successor() ||
      !storage.successor()->header() || !storage.successor()->members() ||
      storage.successor()->members()->base()!=data_->parent->source.members->base()) {
    error=Error(std::errc::permission_denied);return {};
  }
  const auto before=storage.successor()->header()->expected();
  if(!before || !before->exists() || before->root()!=data_->parent->before->root() ||
      before->relative()!=data_->parent->before->relative() ||
      !Same(before->bytes(),*data_->signed_header)) {
    error=Error(std::errc::state_not_recoverable);return {};
  }
  try {
    auto next=std::make_shared<Live::Data>();
    next->source=data_->parent->source;
    next->source.members=storage.successor()->members();
    next->admission=storage.successor();next->header=storage.successor()->header();
    next->before=before;next->trusted=data_->parent->trusted;
    next->facts=std::make_unique<Reopened>(data_->facts);
    next->snapshot=storage.CaptureSuccessorSnapshot(error);
    if(!next->snapshot)return {};
    const auto actual=next->snapshot->members();
    if(actual.size()!=data_->members_.size()) {
      error=Error(std::errc::state_not_recoverable);return {};
    }
    // Join the canonical map producer and actual completed PIS after-set by
    // their complete immutable bytes. No second physical census/read/hash or
    // source lookup is performed beneath this already-held native guard.
    std::array<uint8_t,65536> wanted{},found{};
    for(size_t i=0;i<actual.size();++i) {
      const auto& member=actual[i];const auto& planned=data_->members_[i];
      if(member.relative!=planned.relative || member.size!=planned.size ||
          member.directory!=planned.directory) {
        error=Error(std::errc::state_not_recoverable);return {};
      }
      for(uint64_t off=0;off<member.size;) {
        const auto count=size_t(std::min<uint64_t>(wanted.size(),member.size-off));
        const auto a=data_->Read(i,off,std::span(wanted).first(count));
        const auto b=next->snapshot->Read(i,off,std::span(found).first(count));
        if(a.error || b.error || a.bytes!=count || b.bytes!=count ||
            !std::equal(wanted.begin(),wanted.begin()+count,found.begin())) {
          error=a.error?a.error:b.error?b.error:Error(std::errc::state_not_recoverable);return {};
        }
        off+=count;
      }
    }
    next->metadata=vfs::StfsCanonicalMetadataView::Bind(next->facts->proof,
        next->source.volume->content(),next->source.package,*next->snapshot,
        *storage.batch(),next->before,error);
    if(!next->metadata)return {};
    return std::unique_ptr<Live>(new Live(std::move(next)));
  } catch(const std::bad_alloc&) {error=Error(std::errc::not_enough_memory);return {};}
}
const fs::HostStorageContentSnapshot& FreshProfileConEpoch::Live::complete_before() const {
  return *data_->snapshot;
}
std::shared_ptr<const vfs::StfsCanonicalMetadataView>
FreshProfileConEpoch::Pending::PrepareFinalMetadata(const fs::HostStorageSnapshotBatch& batch,
    std::shared_ptr<const fs::HostStorageSnapshotToken> committed,std::error_code& error) const {
  error.clear();
  if(!data_->parent || !data_->change || !data_->signed_header || !committed ||
      !committed->exists() || committed->root()!=data_->parent->before->root() ||
      committed->relative()!=data_->parent->before->relative() ||
      !Same(committed->bytes(),*data_->signed_header)) {
    error=Error(std::errc::permission_denied);return {};
  }
  return vfs::StfsCanonicalMetadataView::Bind(data_->facts.proof,
      data_->parent->source.volume->content(),data_->parent->source.package,
      batch,std::move(committed),error);
}
const std::shared_ptr<const vfs::StfsCanonicalMetadataView>&
FreshProfileConEpoch::Live::metadata_view() const {return data_->metadata;}
FreshProfileConEpoch::Live::Live(std::shared_ptr<Data> data)
    : data_(std::move(data)) {}
FreshProfileConEpoch::Live::~Live() = default;
const FreshProfileConEpoch::Reopened& FreshProfileConEpoch::Live::facts() const {
  return *data_->facts;
}
const std::shared_ptr<const fs::HostStorageSnapshotToken>&
FreshProfileConEpoch::Live::header_before() const { return data_->before; }
std::unique_ptr<FreshProfileConEpoch::Live::Guard>
FreshProfileConEpoch::Live::Validate(std::error_code& error) const {
  return FreshProfileConEpoch::ValidateLive(*this, error);
}
std::unique_ptr<FreshProfileConEpoch::Live::Guard> FreshProfileConEpoch::ValidateLive(
    const Live& live, std::error_code& error, bool retain_mount_census) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_would_block); return {};
  }
  // Allocate retained custody BEFORE acquiring the actual native guard.
  auto joined = std::unique_ptr<Live::Guard>(new Live::Guard(live.data_));
  const auto& data = *live.data_;
  // Never reserve or recapture an external Header beneath its own live
  // participant. The exact retained before token and complete member census
  // are checked under the SAME actual final batch/native mutation guard.
  auto batch = data.source.members->ValidateContentSnapshot(
      *data.snapshot, error, retain_mount_census);
  if (!batch) { return {}; }
  error = data.header->CheckWithSnapshotGuard(*data.source.members, *batch,
                                             data.before);
  if (error) { return {}; }
  joined->batch_ = std::move(batch);
  return joined;
}
bool FreshProfileConEpoch::HasCanonicalMapMarker(
    std::span<const uint8_t> header) noexcept {
  if(header.size()<kAligned+kMagic.size())return false;
  const auto marker=header.subspan(kAligned,kMagic.size());
  return Same(marker,kLegacyMagic) || ProofMap(marker);
}
bool FreshProfileConEpoch::HasCanonicalProofMarker(
    std::span<const uint8_t> header) noexcept {
  return header.size() >= kAligned + kMagic.size() &&
      ProofMap(header.subspan(kAligned, kMagic.size()));
}
std::unique_ptr<FreshProfileConEpoch::Live> FreshProfileConEpoch::BindCurrent(
    Source source,
    std::shared_ptr<fs::ProfileArtifactAdmission> admission,
    std::span<const uint8_t> trusted, std::error_code& error,
    std::shared_ptr<const vfs::StfsCanonicalMetadataView> reusable_metadata) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread() || !source.volume ||
      source.volume->error() || !source.volume->identity() ||
      !source.volume->mutations() || !source.members || !source.members->base() ||
      !source.members->base()->directory_identity() || !admission ||
      !admission->header() || !admission->members()) {
    error = Error(std::errc::invalid_argument); return {};
  }
  const auto& header = admission->header();
  const auto identity = Profile(source.package);
  const auto owner = source.volume->mutations();
  if (!identity || owner->identity_ != source.volume->identity() ||
      admission->members() != source.members ||
      admission->members().owner_before(source.members) ||
      source.members.owner_before(admission->members()) ||
      header->package() != source.package ||
      !owner->content_->directory_identity()->SameEntry(
          source.package, *source.members->base()->directory_identity(), {})) {
    error = Error(std::errc::permission_denied); return {};
  }
  error = header->CheckCurrent(*source.members);
  if (error) { return {}; }
  auto data = std::make_shared<Live::Data>();
  data->trusted.assign(trusted.begin(),trusted.end());
  data->source = std::move(source); data->header = header;
  data->admission = std::move(admission);
  data->before = data->header->expected();
  if (!data->before || !data->before->exists()) {
    error = Error(std::errc::operation_not_supported); return {};
  }
  const auto bytes = data->before->bytes();
  if (bytes.size() < kAligned + 32 ||
      con::NativeHeaderAlignedSize(bytes) != kAligned) {
    error = Error(std::errc::bad_message); return {};
  }
  data->snapshot = data->header->CaptureMemberSnapshot(error);
  if (!data->snapshot) { return {}; }
  data->facts = DecodeCanonical(bytes,
      *data->source.volume->identity(), data->source.package, *identity,
      *data->snapshot, trusted, error);
  if (!data->facts) { return {}; }
  auto live = std::unique_ptr<Live>(new Live(std::move(data)));
  // A coherent baseline is issued only after BOTH external Header and every
  // complete immutable member token remain current in the same source cut.
  // Returned facts still contain no staged revision, native ACK or writer.
  const auto guard = ValidateLive(*live, error, true);
  if (!guard) return {};
  auto& baseline = *live->data_;
  // The first epoch needs the same source-bound mount view as a successor.
  // Bind it from the already-joined Header and census under this guard.
  baseline.metadata = vfs::StfsCanonicalMetadataView::Bind(
      baseline.facts->proof, baseline.source.volume->content(), baseline.source.package,
      guard->batch(), baseline.before, error);
  // Keep the mounted member and the writer on the same immutable metadata
  // object after the signed Header and the physical census have been joined.
  if (baseline.metadata && reusable_metadata &&
      reusable_metadata->MatchesRevision(*baseline.metadata,
                                         *baseline.source.members->base())) {
    baseline.metadata = std::move(reusable_metadata);
  }
  return baseline.metadata ? std::move(live) : nullptr;
}
}  // namespace xe::kernel::xam
