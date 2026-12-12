/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/base/profile_publication_intent.h"
#include "xenia/base/mutex.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include <new>
#include <random>
#include <set>
#include <string_view>
#include "third_party/mbedtls/include/mbedtls/sha256.h"
namespace xe::filesystem {
namespace detail {
std::error_code AdmitProfileIntentCompletion(size_t occupied, size_t unfinished) {
  // Existing pending completions PLUS this new intent/completion pair. Check
  // subtraction bounds before additions; the immutable grammar cap stays8192.
  constexpr size_t kMaximum = 8192;
  if (occupied > kMaximum || unfinished > kMaximum - occupied ||
      kMaximum - occupied - unfinished < 2) {
    return std::make_error_code(std::errc::no_space_on_device);
  }
  return {};
}
}  // namespace detail
namespace {
constexpr uint64_t kMaximumJournal =
    4 * ProfileGpdSnapshotStore::kMaximumBytes + 16384;
constexpr std::string_view kMagic = "XPGDI03\n", kDoneMagic = "XPGDD03\n";
using Digest = std::array<uint8_t, 32>;
std::error_code Bad() { return std::make_error_code(std::errc::bad_message); }
std::error_code Conflict() {
  return std::make_error_code(std::errc::state_not_recoverable);
}
bool Equal(std::span<const uint8_t> a, std::span<const uint8_t> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}
Digest Hash(std::span<const uint8_t> bytes, std::error_code& error) {
  Digest result{};
  if (mbedtls_sha256(bytes.data(), bytes.size(), result.data(), 0)) {
    error = std::make_error_code(std::errc::io_error);
  }
  return result;
}
bool Relative(const std::filesystem::path& p) {
  if (p.empty() || p.is_absolute() || p.has_root_name()) {
    return false;
  }
  for (const auto& part : p) {
    if (part == "." || part == ".." || part.empty()) {
      return false;
    }
  }
  return p.generic_string().size() <= 4096 &&
         p.generic_string().find('\0') == std::string::npos;
}
bool BindingValid(const GpdIntentBinding& b) {
  return !b.source_id.empty() && b.source_id.size() <= 256 && b.device_id &&
         b.xuid && b.source_generation && b.managed_source.directory &&
         b.managed_source.content_epoch &&
         std::any_of(b.managed_source.uuid.begin(), b.managed_source.uuid.end(),
                     [](auto v) { return v != 0; }) &&
         Relative(b.profile_relative) &&
         b.source_id.find('\0') == std::string::npos;
}
bool BindingOwnedBy(const GpdIntentBinding& binding,
                    const ManagedDeviceIdentity& identity) {
  return binding.source_id == identity.source_id() &&
         binding.device_id == identity.device_id() &&
         binding.managed_source ==
             GpdManagedSourceIdentity{identity.uuid(), identity.content_epoch(),
                                      identity.directory_file_id()};
}
// Durable namespace identity survives changes to the live source generation.
bool SameBinding(const GpdIntentBinding& a, const GpdIntentBinding& b) {
  return a.source_id == b.source_id && a.device_id == b.device_id &&
         a.xuid == b.xuid && a.profile_relative == b.profile_relative &&
         a.managed_source == b.managed_source;
}
std::string Hex(std::span<const uint8_t> bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  for (uint8_t c : bytes) {
    result += digits[c >> 4];
    result += digits[c & 15];
  }
  return result;
}
std::string Leaf(uint32_t title) {
  char result[13];
  std::snprintf(result, sizeof(result), "%08X.gpd", title);
  return result;
}
bool SameLeaf(const std::filesystem::path& leaf, uint32_t title) {
  if (leaf.has_parent_path()) {
    return false;
  }
  auto s = leaf.string();
  for (char& c : s) {
    if (c >= 'a' && c <= 'z') {
      c -= 'a' - 'A';
    }
  }
  auto expected = Leaf(title);
  for (char& c : expected) {
    if (c >= 'a' && c <= 'z') {
      c -= 'a' - 'A';
    }
  }
  return s == expected;
}
struct Writer {
  std::vector<uint8_t> bytes;
  void U64(uint64_t n) {
    for (int i = 7; i >= 0; --i) {
      bytes.push_back(uint8_t(n >> (i * 8)));
    }
  }
  void Raw(std::span<const uint8_t> p) {
    bytes.insert(bytes.end(), p.begin(), p.end());
  }
  void Text(std::string_view p) {
    U64(p.size());
    Raw({reinterpret_cast<const uint8_t*>(p.data()), p.size()});
  }
  void Blob(std::span<const uint8_t> p, std::error_code& error) {
    U64(p.size());
    Raw(Hash(p, error));
    Raw(p);
  }
};
struct Reader {
  std::span<const uint8_t> bytes;
  std::error_code error;
  std::span<const uint8_t> Take(size_t n) {
    if (n > bytes.size()) {
      error = Bad();
      return {};
    }
    auto result = bytes.first(n);
    bytes = bytes.subspan(n);
    return result;
  }
  uint64_t U64() {
    auto b = Take(8);
    uint64_t n = 0;
    for (uint8_t c : b) {
      n = n << 8 | c;
    }
    return n;
  }
  std::string Text(size_t maximum) {
    uint64_t n = U64();
    if (n > maximum) {
      error = Bad();
      return {};
    }
    auto b = Take(size_t(n));
    return {b.begin(), b.end()};
  }
  std::vector<uint8_t> Blob() {
    uint64_t n = U64();
    if (n > ProfileGpdSnapshotStore::kMaximumBytes) {
      error = Bad();
      return {};
    }
    auto hash = Take(32), b = Take(size_t(n));
    if (!error && !Equal(hash, Hash(b, error))) {
      error = Bad();
    }
    return {b.begin(), b.end()};
  }
};
}  // namespace
struct ProfilePublicationIntentRecord {
  std::array<uint8_t, 16> id{};
  GpdIntentBinding binding;
  HostStorageRootIdentity root;
  struct File {
    GpdIntentAction action = GpdIntentAction::kReplace;
    uint32_t title = 0;
    std::filesystem::path leaf;
    FileHandleInfo before_info;
    std::vector<uint8_t> before, intended;
  };
  std::vector<File> files;
  Digest journal_hash{};
};
namespace {
constexpr std::string_view kArtifactMagic = "XPGDI04\n", kArtifactDoneMagic = "XPGDD04\n";
constexpr std::string_view kHeaderArtifactMagic = "XPGDI05\n", kHeaderArtifactDoneMagic = "XPGDD05\n";
constexpr std::string_view kCanonicalArtifactMagic = "XPGDI06\n", kCanonicalArtifactDoneMagic = "XPGDD06\n";
constexpr std::string_view kCacheArtifactMagic = "XPGDI07\n", kCacheArtifactDoneMagic = "XPGDD07\n";
constexpr uint64_t kMaximumArtifactPayload = 256ull << 20;
std::string Fold(std::string value) {
  for (auto& c : value) { if (c >= 'A' && c <= 'Z') { c += 'a' - 'A'; } }
  return value;
}
std::filesystem::path CanonicalProfile(uint64_t xuid) {
  if (!xuid) { return {}; }
  char value[17]; std::snprintf(value, sizeof(value), "%016llX", static_cast<unsigned long long>(xuid));
  return std::filesystem::path(value) / "FFFE07D1" / "00010000" / value;
}
bool CanonicalBinding(const GpdIntentBinding& binding) {
  return BindingValid(binding) &&
      Fold(binding.profile_relative.generic_string()) == Fold(CanonicalProfile(binding.xuid).generic_string());
}
std::filesystem::path ArtifactLeaf(ProfileArtifactKind kind, uint32_t title) {
  if (kind == ProfileArtifactKind::kGpd) { return title ? std::filesystem::path{Leaf(title)} : std::filesystem::path{}; }
  if (title) { return {}; }
  switch (kind) {
    case ProfileArtifactKind::kPublic64: return "tile_64.png";
    case ProfileArtifactKind::kPublic32: return "tile_32.png";
    case ProfileArtifactKind::kPersonal64: return "pp_64.png";
    case ProfileArtifactKind::kPersonal32: return "pp_32.png";
    case ProfileArtifactKind::kAvatar64: return "avtr_64.png";
    case ProfileArtifactKind::kAvatar32: return "avtr_32.png";
    case ProfileArtifactKind::kThumbnail: return "__thumbnail.png";
    default: return {};
  }
}
bool ArtifactLeafMatches(ProfileArtifactKind kind, uint32_t title,
                         const std::filesystem::path& actual) {
  const auto expected = ArtifactLeaf(kind, title);
  return !expected.empty() && !actual.has_parent_path() &&
      Fold(actual.generic_string()) == Fold(expected.generic_string());
}
bool HeaderTargetMatches(const GpdIntentBinding& binding,
                         const std::filesystem::path& target) {
  if (!CanonicalBinding(binding)) return false;
  content_mutation_wire::Record slot;
  slot.kind = content_mutation_wire::Kind::kHeader;
  slot.package = binding.profile_relative;
  slot.target = target;
  // Existing CM grammar independently derives Headers/type/package.header
  // from the exact canonical profile package. Text alone grants no source.
  return !target.empty() && content_mutation_wire::Target(slot) == target;
}
bool ArtifactTargetMatches(ProfileArtifactKind kind, uint32_t title,
    const std::filesystem::path& target, uint32_t version,
    const GpdIntentBinding& binding) {
  return kind == ProfileArtifactKind::kPackageHeader
      ? version >= 5 && !title && HeaderTargetMatches(binding, target)
      : ArtifactLeafMatches(kind, title, target);
}
bool CacheAssetMatches(const std::filesystem::path& path,
                       const std::filesystem::path& directory) {
  if (path.parent_path() != directory) return false;
  const auto key = Fold(path.filename().generic_string());
  return key.size() == 32 && std::ranges::all_of(key, [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}
uint64_t ArtifactMaximum(ProfileArtifactKind kind) {
  return kind == ProfileArtifactKind::kThumbnail || kind == ProfileArtifactKind::kPackageHeader
      ? content_mutation_wire::kMaximumMetadataBytes : ProfileGpdSnapshotStore::kMaximumBytes;
}
std::error_code ArtifactBytes(ProfileArtifactKind kind, std::span<const uint8_t> bytes) {
  if (bytes.size() > ArtifactMaximum(kind)) { return std::make_error_code(std::errc::file_too_large); }
  // Format-neutral storage never fabricates signing/parse success. Actual
  // CM/native producer validates complete signed metadata before submission.
  if (kind == ProfileArtifactKind::kPackageHeader && bytes.size() < 0x971A) return Bad();
  return kind == ProfileArtifactKind::kGpd ? ValidateProfileGpdSnapshot(bytes) : std::error_code{};
}
bool HasMagic(std::span<const uint8_t> bytes, std::string_view magic) {
  return bytes.size() >= magic.size() && Equal(bytes.first(magic.size()),
      {reinterpret_cast<const uint8_t*>(magic.data()), magic.size()});
}
uint32_t ArtifactVersion(std::span<const uint8_t> bytes) {
  if (HasMagic(bytes, kCacheArtifactMagic)) return 7;
  if (HasMagic(bytes, kCanonicalArtifactMagic)) return 6;
  if (HasMagic(bytes, kHeaderArtifactMagic)) return 5;
  return HasMagic(bytes, kArtifactMagic) ? 4 : 0;
}
struct ArtifactRecord {
  uint32_t version = 4;
  std::array<uint8_t, 16> id{};
  GpdIntentBinding binding;
  HostStorageRootIdentity root;
  std::filesystem::path cache_directory;
  uint64_t cache_file = 0;
  bool create_cache = false;
  struct File {
    ProfileArtifactKind kind = ProfileArtifactKind::kGpd;
    ProfileArtifactAction action = ProfileArtifactAction::kObserve;
    uint32_t title = 0;
    std::filesystem::path leaf;
    bool before_exists = false;
    FileHandleInfo before_info{};
    std::vector<uint8_t> before, intended;
  };
  std::vector<File> files;
  Digest journal_hash{};
};

class CanonicalRecoveryMembers final : public ContentPackageStreamSource {
 public:
  CanonicalRecoveryMembers(HostStorageContentSnapshot& observed,
                           const ArtifactRecord& record) : observed_(observed) {
    const auto existing = observed_.members();
    std::map<std::filesystem::path, Payload> tree;
    for (size_t i = 0; i < existing.size(); ++i) {
      tree.emplace(existing[i].relative, Payload{i, {}});
    }
    if (record.create_cache) tree.try_emplace(record.cache_directory, Payload{{}, {}, true});
    for (const auto& file : record.files) {
      if (file.kind == ProfileArtifactKind::kPackageHeader ||
          file.action == ProfileArtifactAction::kObserve) continue;
      if (file.action == ProfileArtifactAction::kDelete) {
        tree.erase(file.leaf);
      } else {
        tree.insert_or_assign(file.leaf, Payload{{}, file.intended});
      }
    }
    members_.reserve(tree.size());
    payloads_.reserve(tree.size());
    for (const auto& [path, payload] : tree) {
      if (payload.observed_index) {
        members_.push_back(existing[*payload.observed_index]);
      } else {
        members_.push_back({path, payload.bytes.size(), payload.directory});
      }
      payloads_.push_back(payload);
    }
  }

  std::span<const ContentPackageStreamMember> members() const override { return members_; }
  FileIoResult Read(size_t index, uint64_t offset, std::span<uint8_t> output) override {
    if (index >= payloads_.size() || members_[index].directory || offset > members_[index].size) {
      return {std::make_error_code(std::errc::invalid_argument), 0};
    }
    const auto& payload = payloads_[index];
    if (payload.observed_index) return observed_.Read(*payload.observed_index, offset, output);
    const auto available = payload.bytes.subspan(size_t(offset));
    const auto count = std::min(available.size(), output.size());
    std::copy_n(available.begin(), count, output.begin());
    return {{}, count};
  }
  std::error_code CheckCurrent() const override { return observed_.CheckCurrent(); }

 private:
  struct Payload {
    std::optional<size_t> observed_index;
    std::span<const uint8_t> bytes;
    bool directory = false;
  };
  HostStorageContentSnapshot& observed_;
  std::vector<ContentPackageStreamMember> members_;
  std::vector<Payload> payloads_;
};
std::vector<uint8_t> EncodeArtifact(const ArtifactRecord& r, std::error_code& error) {
  const auto magic = r.version == 7 ? kCacheArtifactMagic :
                     r.version == 6 ? kCanonicalArtifactMagic :
                     r.version == 5 ? kHeaderArtifactMagic : kArtifactMagic;
  Writer w; w.Raw({reinterpret_cast<const uint8_t*>(magic.data()), 8}); w.Raw(r.id);
  w.Text(r.binding.source_id); w.U64(r.binding.device_id); w.U64(r.binding.xuid);
  w.U64(r.binding.source_generation); w.Text(r.binding.profile_relative.generic_string());
  w.Raw(r.binding.managed_source.uuid); w.U64(r.binding.managed_source.content_epoch);
  w.U64(r.binding.managed_source.directory); w.U64(r.files.size());
  w.U64(r.root.filesystem); w.U64(r.root.directory); w.U64(r.root.mount);
  if (r.version == 7) {
    w.Text(r.cache_directory.generic_string());
    w.U64(r.cache_file);
    w.U64(r.create_cache ? 1 : 0);
  }
  for (const auto& f : r.files) {
    w.U64(uint64_t(f.kind)); w.U64(uint64_t(f.action)); w.U64(f.title);
    w.Text(f.leaf.generic_string()); w.U64(f.before_exists ? 1 : 0);
    w.U64(f.before_info.filesystem_id); w.U64(f.before_info.file_id); w.U64(f.before_info.size);
    w.Blob(f.before, error); w.Blob(f.intended, error);
  }
  w.Raw(Hash(w.bytes, error)); return std::move(w.bytes);
}
std::vector<uint8_t> ReadArtifactBlob(Reader& in, uint64_t maximum) {
  const auto n = in.U64();
  if (n > maximum) { in.error = Bad(); return {}; }
  const auto hash = in.Take(32), bytes = in.Take(size_t(n));
  if (!in.error && !Equal(hash, Hash(bytes, in.error))) { in.error = Bad(); }
  return {bytes.begin(), bytes.end()};
}
std::unique_ptr<ArtifactRecord> DecodeArtifact(std::span<const uint8_t> bytes,
    const std::filesystem::path& journal, std::error_code& error) {
  const auto version = ArtifactVersion(bytes);
  const bool header_format = version >= 5;
  const bool cache_format = version == 7;
  if (bytes.size() < 56 || bytes.size() > kMaximumJournal || !version) {
    error = Bad(); return {};
  }
  const auto body = bytes.first(bytes.size() - 32);
  const auto hash = Hash(body, error);
  if (error || !Equal(hash, bytes.last(32))) { error = Bad(); return {}; }
  Reader in{body, {}}; in.Take(8); auto r = std::make_unique<ArtifactRecord>();
  r->version = version;
  const auto id = in.Take(16); std::copy(id.begin(), id.end(), r->id.begin());
  r->binding.source_id = in.Text(256); const auto device = in.U64();
  r->binding.device_id = uint32_t(device); r->binding.xuid = in.U64();
  r->binding.source_generation = in.U64(); r->binding.profile_relative = in.Text(4096);
  const auto uuid = in.Take(16);
  if (uuid.size() == 16) { std::copy(uuid.begin(), uuid.end(), r->binding.managed_source.uuid.begin()); }
  r->binding.managed_source.content_epoch = in.U64(); r->binding.managed_source.directory = in.U64();
  const auto count = in.U64();
  if (in.error || count < 1 ||
      count > (cache_format ? HostStorageRoot::kMaximumSnapshotBatchTokens : 16)) {
    error = Bad(); return {};
  }
  r->root = {in.U64(), in.U64(), in.U64()};
  if (cache_format) {
    r->cache_directory = in.Text(12);
    r->cache_file = in.U64();
    const auto create = in.U64();
    r->create_cache = create == 1;
    if (create > 1 || !r->cache_file ||
        Fold(r->cache_directory.generic_string()) != "avatarassets" ||
        (r->create_cache && r->cache_directory != "AvatarAssets") ||
        !content_mutation_wire::ValidNonce(Hex(r->id))) {
      error = Bad(); return {};
    }
  }
  r->files.resize(size_t(count));
  std::set<std::string> leaves; uint64_t total = 0; size_t main_members = 0, gpd_members = 0, headers = 0, thumbnails = 0, assets = 0;
  for (auto& f : r->files) {
    const auto kind = in.U64(), action = in.U64(), title = in.U64();
    f.kind = ProfileArtifactKind(kind); f.action = ProfileArtifactAction(action);
    f.title = uint32_t(title);
    const bool cache_asset = cache_format && f.kind == ProfileArtifactKind::kAvatarAsset;
    f.leaf = in.Text(header_format && f.kind == ProfileArtifactKind::kPackageHeader ? 4096
                     : cache_asset ? 45 : 32);
    const auto exists = in.U64();
    f.before_exists = exists == 1; f.before_info.filesystem_id = in.U64();
    f.before_info.file_id = in.U64(); f.before_info.size = in.U64();
    f.before_info.regular = f.before_exists; f.before_info.links = f.before_exists ? 1 : 0;
    f.before = ReadArtifactBlob(in, ArtifactMaximum(f.kind));
    f.intended = ReadArtifactBlob(in, ArtifactMaximum(f.kind));
    const bool valid_target = cache_asset
        ? !title && CacheAssetMatches(f.leaf, r->cache_directory) &&
              f.action != ProfileArtifactAction::kObserve &&
              (!r->create_cache || f.action == ProfileArtifactAction::kCreate)
        : ArtifactTargetMatches(f.kind, f.title, f.leaf, r->version, r->binding);
    if (kind < 1 || kind > (cache_format ? 10u : header_format ? 9u : 8u) ||
        action < 1 || action > 4 || title > UINT32_MAX || exists > 1 || !valid_target ||
        !leaves.insert(Fold(f.leaf.generic_string())).second ||
        f.before_info.size != f.before.size() ||
        (f.before_exists ? !f.before_info.file_id :
          (!f.before.empty() || f.before_info.file_id || f.before_info.filesystem_id || f.before_info.size))) {
      in.error = Bad();
    }
    if (f.kind == ProfileArtifactKind::kPackageHeader) {
      ++headers;
      if (!f.before_exists || (f.action != ProfileArtifactAction::kReplace &&
          f.action != ProfileArtifactAction::kObserve) ||
          (f.action == ProfileArtifactAction::kReplace && version == 5 &&
           f.before.size() != f.intended.size()) ||
          (version >= 6 && f.action != ProfileArtifactAction::kReplace)) in.error = Bad();
    } else if (f.kind == ProfileArtifactKind::kThumbnail) { ++thumbnails; }
    else if (cache_asset) { ++assets; }
    else { ++main_members; if (f.kind == ProfileArtifactKind::kGpd) ++gpd_members; }
    if (f.before_exists && ArtifactBytes(f.kind, f.before)) { in.error = Bad(); }
    if (f.action == ProfileArtifactAction::kObserve) {
      if (!f.intended.empty()) { in.error = Bad(); }
    } else if (f.action == ProfileArtifactAction::kDelete) {
      if (!f.before_exists || !f.intended.empty()) { in.error = Bad(); }
    } else {
      if ((f.action == ProfileArtifactAction::kCreate) == f.before_exists ||
          ArtifactBytes(f.kind, f.intended)) { in.error = Bad(); }
    }
    if (f.before.size() > kMaximumArtifactPayload - total) { in.error = Bad(); }
    else { total += f.before.size(); }
    if (f.intended.size() > kMaximumArtifactPayload - total) { in.error = Bad(); }
    else { total += f.intended.size(); }
  }
  if (in.error || !in.bytes.empty() || !main_members ||
      (cache_format && ((!assets && !r->create_cache) ||
                       r->files.back().kind != ProfileArtifactKind::kPackageHeader)) ||
      (header_format ? headers != 1 || thumbnails != 0 || !gpd_members : headers != 0) || device > UINT32_MAX ||
      !CanonicalBinding(r->binding) || !r->root.directory || !r->root.mount ||
      journal != "intent-" + Hex(r->id) + ".bin") { error = Bad(); return {}; }
  r->journal_hash = Hash(bytes, error); return error ? nullptr : std::move(r);
}
std::vector<uint8_t> ArtifactDone(const ArtifactRecord& r) {
  const auto magic = r.version == 7 ? kCacheArtifactDoneMagic :
                     r.version == 6 ? kCanonicalArtifactDoneMagic :
                     r.version == 5 ? kHeaderArtifactDoneMagic : kArtifactDoneMagic;
  Writer w; w.Raw({reinterpret_cast<const uint8_t*>(magic.data()), 8});
  w.Raw(r.id); w.Raw(r.journal_hash); return std::move(w.bytes);
}
std::filesystem::path ArtifactDoneLeaf(const ArtifactRecord& r) {
  return "done-" + Hex(r.id) + ".bin";
}
std::vector<uint8_t> Encode(const ProfilePublicationIntentRecord& r,
                            std::error_code& error) {
  Writer w;
  w.Raw({reinterpret_cast<const uint8_t*>(kMagic.data()), kMagic.size()});
  w.Raw(r.id);
  w.Text(r.binding.source_id);
  w.U64(r.binding.device_id);
  w.U64(r.binding.xuid);
  w.U64(r.binding.source_generation);
  w.Text(r.binding.profile_relative.generic_string());
  w.Raw(r.binding.managed_source.uuid);
  w.U64(r.binding.managed_source.content_epoch);
  w.U64(r.binding.managed_source.directory);
  w.U64(r.files.size());
  w.U64(r.root.filesystem);
  w.U64(r.root.directory);
  w.U64(r.root.mount);
  for (const auto& f : r.files) {
    w.U64(uint64_t(f.action));
    w.U64(f.title);
    w.Text(f.leaf.generic_string());
    w.U64(f.before_info.filesystem_id);
    w.U64(f.before_info.file_id);
    w.U64(f.before_info.size);
    w.Blob(f.before, error);
    w.Blob(f.intended, error);
  }
  w.Raw(Hash(w.bytes, error));
  return std::move(w.bytes);
}
std::unique_ptr<ProfilePublicationIntentRecord> Decode(
    std::span<const uint8_t> bytes, const std::filesystem::path& journal,
    std::error_code& error) {
  if (bytes.size() < 56 || bytes.size() > kMaximumJournal) {
    error = Bad();
    return {};
  }
  const auto body = bytes.first(bytes.size() - 32);
  auto digest = Hash(body, error);
  if (error || !Equal(digest, bytes.last(32))) {
    error = Bad();
    return {};
  }
  Reader in{body, {}};
  if (!Equal(in.Take(8),
             {reinterpret_cast<const uint8_t*>(kMagic.data()), 8})) {
    error = Bad();
    return {};
  }
  auto r = std::make_unique<ProfilePublicationIntentRecord>();
  auto id = in.Take(16);
  std::copy(id.begin(), id.end(), r->id.begin());
  r->binding.source_id = in.Text(256);
  const uint64_t device = in.U64();
  r->binding.device_id = uint32_t(device);
  r->binding.xuid = in.U64();
  r->binding.source_generation = in.U64();
  r->binding.profile_relative = in.Text(4096);
  {
    auto uuid = in.Take(16);
    if (uuid.size() == 16) {
      std::copy(uuid.begin(), uuid.end(),
                r->binding.managed_source.uuid.begin());
    }
    r->binding.managed_source.content_epoch = in.U64();
    r->binding.managed_source.directory = in.U64();
  }
  const uint64_t count = in.U64();
  if (in.error || count < 1 || count > 16) {
    error = Bad();
    return {};
  }
  r->files.resize(size_t(count));
  r->root = {in.U64(), in.U64(), in.U64()};
  std::set<uint32_t> titles;
  for (auto& f : r->files) {
    const uint64_t action = in.U64();
    f.action = GpdIntentAction(action);
    const uint64_t title = in.U64();
    f.title = uint32_t(title);
    f.leaf = in.Text(12);
    f.before_info.filesystem_id = in.U64();
    f.before_info.file_id = in.U64();
    f.before_info.size = in.U64();
    f.before_info.regular = true;
    f.before_info.links = 1;
    f.before = in.Blob();
    f.intended = in.Blob();
    if (title > UINT32_MAX || !f.title || !SameLeaf(f.leaf, f.title) ||
        !titles.insert(f.title).second || action < 1 || action > 3 ||
        f.before_info.size != f.before.size()) {
      in.error = Bad();
    }
    if (f.action == GpdIntentAction::kCreate) {
      if (!f.before.empty() || f.before_info.file_id ||
          f.before_info.filesystem_id || ValidateProfileGpdSnapshot(f.intended)) {
        in.error = Bad();
      }
    } else {
      if (!f.before_info.file_id || ValidateProfileGpdSnapshot(f.before) ||
          (f.action == GpdIntentAction::kDelete
               ? !f.intended.empty()
               : bool(ValidateProfileGpdSnapshot(f.intended)))) {
        in.error = Bad();
      }
    }
  }
  if (in.error || !in.bytes.empty() || device > UINT32_MAX ||
      !BindingValid(r->binding) || !r->root.directory || !r->root.mount ||
      journal != "intent-" + Hex(r->id) + ".bin") {
    error = Bad();
    return {};
  }
  r->journal_hash = Hash(bytes, error);
  return error ? nullptr : std::move(r);
}
std::vector<uint8_t> DoneBytes(const ProfilePublicationIntentRecord& r) {
  Writer w;
  w.Raw(
      {reinterpret_cast<const uint8_t*>(kDoneMagic.data()), kDoneMagic.size()});
  w.Raw(r.id);
  w.Raw(r.journal_hash);
  return std::move(w.bytes);
}
std::filesystem::path DoneLeaf(const ProfilePublicationIntentRecord& r) {
  return "done-" + Hex(r.id) + ".bin";
}
std::shared_ptr<const HostStorageSnapshotToken> Capture(
    const ProfileIntentOwner& owner,
    const std::filesystem::path& leaf, uint64_t maximum,
    std::error_code& error) {
  auto token = owner.root()->CaptureSnapshot(leaf, maximum, error);
  if (!error && !token->exists()) {
    error = Bad();
  }
  return token;
}
}  // namespace
struct ProfileArtifactAdmission::Data {
  std::shared_ptr<const ProfileIntentOwner> owner;
  std::shared_ptr<const SnapshotRecoveryOwner> recovery;
  std::shared_ptr<ContentMutationOwner> metadata_owner;
  GpdIntentBinding binding;
  // The actual independent target flock outlives every member reservation.
  std::shared_ptr<const HostStorageIntentLease> target;
  std::shared_ptr<SnapshotPublicationSet> members;
  std::shared_ptr<ContentMutationOwner::ProfileThumbnailParticipant> thumbnail;
  std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication> header;
  std::error_code initialization_error;
  std::atomic<bool> accepting{true};
  std::vector<ProfileArtifactExpected> expected;
};
ProfileArtifactAdmission::ProfileArtifactAdmission(std::shared_ptr<Data> data) : data_(std::move(data)) {}
ProfileArtifactAdmission::~ProfileArtifactAdmission() = default;
const std::vector<ProfileArtifactExpected>& ProfileArtifactAdmission::expected() const { return data_->expected; }
const std::shared_ptr<SnapshotPublicationSet>& ProfileArtifactAdmission::members() const { return data_->members; }
bool ProfileArtifactAdmission::Matches(
    const std::shared_ptr<const ProfileIntentOwner>& owner,
    const std::shared_ptr<const SnapshotRecoveryOwner>& recovery,
    const GpdIntentBinding& binding) const {
  return data_ && data_->accepting.load(std::memory_order_acquire) &&
      data_->owner == owner && data_->recovery == recovery &&
      data_->binding.source_generation == binding.source_generation &&
      SameBinding(data_->binding, binding);
}
const std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication>& ProfileArtifactAdmission::header() const { return data_->header; }
struct ProfilePublicationIntentStore::ArtifactState {
  std::unique_ptr<ArtifactRecord> record;
  std::shared_ptr<ProfileArtifactAdmission> admission;
  // Issued stage is owned by admission.header(); never borrowed from native
  // memory. PIS/CM serial ownership keeps this prepared object stable.
  const PreparedSnapshotPublication* header_prepared = nullptr;
  // The startup producer verified this baseline plus the actual journal
  // edits against the signed map. Retain it through the common Done guard.
  std::shared_ptr<HostStorageContentSnapshot> recovery_tree;
  std::vector<std::filesystem::path> cache_paths;
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> cache_expected;
  bool cache_directory_durable = false;
};
std::filesystem::path ProfilePublicationIntentStore::ProfileRelative(uint64_t xuid) {
  return CanonicalProfile(xuid);
}
ProfilePublicationIntentStore::~ProfilePublicationIntentStore() = default;
std::vector<GpdIntentSummary> ProfilePublicationIntentStore::Scan(
    const ProfileIntentOwner& owner, std::error_code& error) {
  error = owner.error();
  if (error) {
    return {};
  }
  if (!owner.managed_identity()) {
    error = Bad();
    return {};
  }
  error = owner.managed_identity()->CheckCurrent();
  if (error) {
    return {};
  }
  std::unique_lock lock(owner.mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  return ScanLocked(owner, error);
}
std::vector<GpdIntentSummary> ProfilePublicationIntentStore::ScanLocked(
    const ProfileIntentOwner& owner, std::error_code& error) {
  auto leaves = owner.List(error);
  if (error) {
    return {};
  }
  std::vector<GpdIntentSummary> result;
  std::set<std::filesystem::path> done_seen;
  for (const auto& leaf : leaves) {
    if (!leaf.string().starts_with("intent-")) {
      continue;
    }
    GpdIntentSummary row;
    row.journal = leaf;
    const auto token = Capture(owner, leaf, kMaximumJournal, row.error);
    bool decoded = false; std::filesystem::path done_leaf; std::vector<uint8_t> expected_done;
    if (token && !row.error && ArtifactVersion(token->bytes())) {
      auto record = DecodeArtifact(token->bytes(), leaf, row.error);
      if (record) {
        decoded = true; row.format_version = record->version; row.binding = record->binding;
        done_leaf = ArtifactDoneLeaf(*record); expected_done = ArtifactDone(*record);
      }
    } else {
      auto record = token && !row.error ? Decode(token->bytes(), leaf, row.error) : nullptr;
      if (record) {
        decoded = true; row.binding = record->binding;
        done_leaf = DoneLeaf(*record); expected_done = DoneBytes(*record);
      }
    }
    if (decoded) {
      if (!BindingOwnedBy(row.binding, *owner.managed_identity())) { row.error = Conflict(); }
      std::error_code done_error;
      auto done = owner.root()->CaptureSnapshot(done_leaf, 56, done_error);
      if (done_error) { row.error = done_error; }
      else if (done->exists()) {
        done_seen.insert(done_leaf);
        if (!Equal(done->bytes(), expected_done)) { row.error = Bad(); }
        else { row.done_record_valid = true; }
      }
    }
    if (row.error && !error) {
      error = row.error;
    }
    result.push_back(std::move(row));
  }
  // An orphan done receipt cannot authorize a missing/invalid intent.
  for (const auto& leaf : leaves) {
    if (leaf.string().starts_with("done-") && !done_seen.contains(leaf)) {
      result.push_back({Bad(), leaf, {}, false});
      if (!error) {
        error = Bad();
      }
    }
  }
  return result;
}
std::unique_ptr<ProfilePublicationIntentStore> ProfilePublicationIntentStore::Prepare(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    GpdIntentBinding binding, std::vector<GpdIntentMutation> mutations,
    std::error_code &error, std::filesystem::path &attempted_journal,
    std::span<const std::shared_ptr<const HostStorageSnapshotToken>>
        model_dependencies) {
  error.clear();
  attempted_journal.clear();
  if (!owner || !recovery) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (owner->error() || recovery->error()) {
    error = owner->error() ? owner->error() : recovery->error();
    return {};
  }
  if (!owner->managed_identity()) {
    error = Bad();
    return {};
  }
  if (auto identity_error = owner->managed_identity()->CheckCurrent()) {
    error = identity_error;
    return {};
  }
  if (!BindingValid(binding) || mutations.empty() || mutations.size() > 16 ||
      model_dependencies.size() >
          HostStorageRoot::kMaximumSnapshotBatchTokens) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (!BindingOwnedBy(binding, *owner->managed_identity())) {
    error = Conflict();
    return {};
  }
  const auto first = mutations.front().before.token;
  if (!first) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  const auto view = first->root();
  error = recovery->CheckTarget(*view);
  if (error) { return {}; }
  if (view->path().lexically_relative(owner->source()->path()) !=
          binding.profile_relative ||
      view->read_only() || view->is_guest_private()) {
    error = std::make_error_code(std::errc::permission_denied);
    return {};
  }
  std::unique_lock lock(owner->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  auto target_lease = owner->AcquireTarget(*view, error);
  if (!target_lease) {
    return {};
  }
  auto rows = ScanLocked(*owner, error);
  if (error) {
    return {};
  }
  for (const auto& row : rows) {
    if (!row.done_record_valid &&
        (SameBinding(row.binding, binding) ||
         row.binding.profile_relative == binding.profile_relative)) {
      error = std::make_error_code(std::errc::device_or_resource_busy);
      return {};
    }
  }
  // C includes the actual owner/intent/done leaves; U includes every valid
  // unfinished journal, including OTHER profiles. Their completion slots
  // remain reserved across owner reconstruction because journals persist.
  const auto occupied = owner->List(error);
  if (error) {
    return {};
  }
  const size_t unfinished =
      size_t(std::count_if(rows.begin(), rows.end(), [](const auto& row) {
        return !row.done_record_valid;
      }));
  error = detail::AdmitProfileIntentCompletion(occupied.size(), unfinished);
  if (error) {
    return {};
  }
  auto result =
      std::unique_ptr<ProfilePublicationIntentStore>(new ProfilePublicationIntentStore);
  result->owner_ = owner;
  result->recovery_ = recovery;
  result->view_ = view;
  result->target_lease_ = std::move(target_lease);
  result->record_ = std::make_unique<ProfilePublicationIntentRecord>();
  auto& r = *result->record_;
  r.binding = std::move(binding);
  r.root = owner->Identity(*view, error);
  if (error) {
    return {};
  }
  r.files.resize(mutations.size());
  result->published_.resize(mutations.size());
  uint64_t total_bytes = 0;
  std::set<uint32_t> titles;
  for (size_t i = 0; i != mutations.size(); ++i) {
    auto& m = mutations[i];
    const auto& l = m.before;
    auto& f = r.files[i];
    if (l.error) {
      error = l.error;
      return {};
    }
    if (m.action == GpdIntentAction::kDelete) {
      if (!m.intended.empty()) {
        error = Bad();
        return {};
      }
    } else {
      error = ValidateProfileGpdSnapshot(m.intended);
      if (error) {
        return {};
      }
    }
    if (!l.token || l.token->root() != view ||
        l.identity.xuid != r.binding.xuid ||
        l.identity.source_generation != r.binding.source_generation ||
        !l.identity.title_id || !titles.insert(l.identity.title_id).second ||
        !l.token->ascii_folded_leaf() ||
        !SameLeaf(l.token->relative(), l.identity.title_id) ||
        (m.action == GpdIntentAction::kCreate
             ? !l.missing()
             : (m.action != GpdIntentAction::kReplace &&
                m.action != GpdIntentAction::kDelete) ||
                   !l.readable() ||
                   bool(ValidateProfileGpdSnapshot(l.token->bytes())))) {
      error = Bad();
      return {};
    }
    total_bytes += l.token->bytes().size() + m.intended.size();
    if (total_bytes > (256ull << 20)) {
      error = std::make_error_code(std::errc::file_too_large);
      return {};
    }
    f.action = m.action;
    f.title = l.identity.title_id;
    f.leaf = l.token->relative();
    f.before_info = l.token->info();
    f.before.assign(l.token->bytes().begin(), l.token->bytes().end());
    f.intended = std::move(m.intended);
  }
  std::random_device random;
  for (auto& byte : r.id) {
    byte = uint8_t(random());
  }
  result->journal_ = "intent-" + Hex(r.id) + ".bin";
  auto wire = Encode(r, error);
  if (error) {
    return {};
  }
  r.journal_hash = Hash(wire, error);
  if (error) {
    return {};
  }
  // Exclusive new immutable file; complete durable intent precedes ALL target
  // calls. A partial/uncertain attempt is named and preserved, never adopted.
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>>
      checked_tokens(model_dependencies.begin(), model_dependencies.end());
  for (const auto &mutation : mutations) {
    if (std::find(checked_tokens.begin(), checked_tokens.end(),
                  mutation.before.token) == checked_tokens.end()) {
      checked_tokens.push_back(mutation.before.token);
    }
  }
  // Native/VFS writers use this same filesystem admission. Validation remains
  // owned through the durable intent write, closing the check-to-journal race.
  // No model/GCRC lock or provider callback is held across these native calls.
  {
    auto batch = view->ValidateSnapshotBatch(std::move(checked_tokens), error);
    if (!batch) {
      return {};
    } // No persistent intent on stale baselines.
    attempted_journal = result->journal_;
    const auto write = owner->root()->WriteNewIntentWithSnapshotGuard(
        *batch, result->journal_, wire);
    error = write.error;
    if (!write.created) {
      attempted_journal.clear();
    }
    if (!error && (!write.durable || write.bytes != wire.size())) {
      error = std::make_error_code(std::errc::io_error);
    }
    if (error) {
      return {};
    }
  } // Drop native admission before CaptureSnapshot reacquires it.
  result->journal_token_ =
      Capture(*owner, result->journal_, kMaximumJournal, error);
  if (!error && !Equal(result->journal_token_->bytes(), wire)) {
    error = Conflict();
  }
  if (error) {
    return {};
  }
  return result;
}
std::shared_ptr<ProfileArtifactAdmission> ProfilePublicationIntentStore::AcquireArtifacts(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::shared_ptr<ContentMutationOwner> metadata, GpdIntentBinding binding,
    std::vector<ProfileArtifactExpected> main, bool thumbnail, std::error_code& error) {
  return AcquireArtifactsInternal(std::move(owner), std::move(recovery), std::move(metadata),
      std::move(binding), std::move(main), thumbnail, error);
}
std::shared_ptr<ProfileArtifactAdmission> ProfilePublicationIntentStore::AcquireHeaderArtifacts(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::shared_ptr<ContentMutationOwner> metadata, GpdIntentBinding binding,
    std::vector<ProfileArtifactExpected> main,
    std::shared_ptr<const HostStorageSnapshotToken> actual_header,
    std::error_code& error,std::shared_ptr<const std::atomic<bool>> original_mutation_open) {
  if (!actual_header) { error = Bad(); return {}; }
  return AcquireArtifactsInternal(std::move(owner), std::move(recovery), std::move(metadata),
      std::move(binding), std::move(main), false, error, {}, std::move(actual_header),
      std::move(original_mutation_open));
}
std::shared_ptr<ProfileArtifactAdmission> ProfilePublicationIntentStore::AcquireArtifactsInternal(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::shared_ptr<ContentMutationOwner> metadata, GpdIntentBinding binding,
    std::vector<ProfileArtifactExpected> main, bool thumbnail, std::error_code& error,
    const std::filesystem::path& recovering,
    std::shared_ptr<const HostStorageSnapshotToken> actual_header,
    std::shared_ptr<const std::atomic<bool>> original_mutation_open) {
  error.clear();
  if (!owner || !recovery || owner->error() || recovery->error()) {
    error = owner && owner->error() ? owner->error() : recovery && recovery->error()
        ? recovery->error() : std::make_error_code(std::errc::invalid_argument); return {};
  }
  if (!CanonicalBinding(binding) || !owner->managed_identity() ||
      !BindingOwnedBy(binding, *owner->managed_identity()) || main.empty() ||
      main.size() > (thumbnail || actual_header ? 15u : 16u) || (thumbnail && actual_header) ||
      (actual_header && std::none_of(main.begin(),main.end(),[](const auto& member) {
        return member.kind==ProfileArtifactKind::kGpd;
      }))) { error = Bad(); return {}; }
  error = owner->managed_identity()->CheckCurrent(); if (error) { return {}; }
  if ((thumbnail || actual_header) && (!metadata || metadata->identity_ != owner->managed_identity() ||
      metadata->content_ != owner->source() || metadata->source_lease_ != owner->source_lease_)) {
    error = std::make_error_code(std::errc::permission_denied); return {};
  }
  const auto view = main.front().token ? main.front().token->root() : nullptr;
  if (!view || view->read_only() || view->is_guest_private() ||
      view->path().lexically_relative(owner->source()->path()) != binding.profile_relative ||
      !SnapshotPublicationSet::RootDescendsFrom(view, owner->source())) {
    error = std::make_error_code(std::errc::permission_denied); return {};
  }
  error = recovery->CheckTarget(*view); if (error) { return {}; }
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> tokens;
  std::set<std::string> leaves; uint64_t bytes = 0;
  for (const auto& expected : main) {
    const auto& token = expected.token;
    if (expected.kind == ProfileArtifactKind::kThumbnail || expected.kind == ProfileArtifactKind::kPackageHeader ||
        !token || token->root() != view ||
        !token->ascii_folded_leaf() || !ArtifactLeafMatches(expected.kind, expected.title_id, token->relative()) ||
        !leaves.insert(Fold(token->relative().generic_string())).second ||
        (token->exists() && ArtifactBytes(expected.kind, token->bytes()))) { error = Bad(); return {}; }
    if (token->bytes().size() > kMaximumArtifactPayload - bytes) {
      error = std::make_error_code(std::errc::file_too_large); return {};
    }
    bytes += token->bytes().size(); tokens.push_back(token);
  }
  std::unique_lock lock(owner->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) { error = std::make_error_code(std::errc::device_or_resource_busy); return {}; }
  auto data = std::make_shared<ProfileArtifactAdmission::Data>();
  data->owner = std::move(owner); data->recovery = std::move(recovery);
  data->metadata_owner = std::move(metadata); data->binding = std::move(binding);
  data->target = data->owner->AcquireTarget(*view, error); if (!data->target) { return {}; }
  const auto rows = ScanLocked(*data->owner, error); if (error) { return {}; }
  for (const auto& row : rows) {
    if (!row.done_record_valid && row.journal != recovering &&
        (SameBinding(row.binding, data->binding) ||
         row.binding.profile_relative == data->binding.profile_relative)) {
      error = std::make_error_code(std::errc::device_or_resource_busy); return {};
    }
  }
  data->members = SnapshotPublicationSet::Reserve(view, std::move(tokens), error);
  if (!data->members) { return {}; }
  data->expected = std::move(main);
  // All output/control-block/vector allocation precedes a Header factory that
  // can create a real uncertain artifact. A returned session+error must have
  // this already-owned exact retention slot; no post-IO allocation can lose it.
  data->expected.reserve(data->expected.size() + (thumbnail || actual_header ? 1u : 0u));
  auto issued = std::shared_ptr<ProfileArtifactAdmission>(new ProfileArtifactAdmission(data));
  if (thumbnail) {
    data->thumbnail = data->metadata_owner->PrepareProfileThumbnail(data->binding.profile_relative,
                                                                   data->members, error);
    if (!data->thumbnail) { return {}; }
    data->expected.push_back({ProfileArtifactKind::kThumbnail, 0, data->thumbnail->expected()});
  }
  if (actual_header) {
    if (actual_header->root() != data->owner->source() ||
        !HeaderTargetMatches(data->binding, actual_header->relative())) { error = Bad(); return {}; }
    data->header = data->metadata_owner->PrepareProfileHeader(data->binding.profile_relative,
        std::move(actual_header), data->members, error,std::move(original_mutation_open));
    if (!data->header) return {};
    data->initialization_error = error;
    data->expected.push_back({ProfileArtifactKind::kPackageHeader, 0, data->header->expected()});
  }
  return issued;
}
std::shared_ptr<const std::vector<uint8_t>> ProfilePublicationIntentStore::SealAdmittedHeader(
    const std::shared_ptr<ProfileArtifactAdmission>& admission, std::error_code& error) {
  error.clear();
  if (!admission || !admission->data_ || !admission->data_->header || !admission->data_->members) {
    error=Bad(); return {};
  }
  auto& data=*admission->data_;
  error=data.accepting.load(std::memory_order_acquire)?data.initialization_error:
      std::make_error_code(std::errc::operation_canceled);
  if (!error) error=data.header->CheckCurrent(*data.members);
  return error ? nullptr : data.header->Seal(error);
}
std::unique_ptr<ProfilePublicationIntentStore> ProfilePublicationIntentStore::PrepareArtifacts(
    std::shared_ptr<ProfileArtifactAdmission> admission,
    std::vector<ProfileArtifactMutation> mutations, std::error_code& error,
    std::filesystem::path& attempted,
    std::span<const std::shared_ptr<const HostStorageSnapshotToken>> dependencies) {
  error.clear(); attempted.clear();
  if (!admission || !admission->data_ || mutations.empty() || mutations.size() > 16 ||
      dependencies.size() > HostStorageRoot::kMaximumSnapshotBatchTokens) { error = Bad(); return {}; }
  auto& data = *admission->data_;
  if(!data.accepting.load(std::memory_order_acquire)){error=std::make_error_code(std::errc::operation_canceled);return {};}
  if (!data.owner || !data.members || !data.target || mutations.size() != data.expected.size()) {
    error = Bad(); return {};
  }
  error = data.initialization_error;
  if (!error) error = data.owner->managed_identity()->CheckCurrent();
  if (!error && data.thumbnail) { error = data.thumbnail->CheckCurrent(*data.members); }
  if (!error && data.header) { error = data.header->CheckCurrent(*data.members); }
  if (error) { return {}; }
  // This call is the real outer producer's IO-quiescent submission boundary.
  // Closing/serializing the ONE retained Header stage does not imply native
  // request/DB completion; those duties remain with the authenticated caller.
  const auto header_bytes = data.header ? SealAdmittedHeader(admission,error) : nullptr;
  if (data.header && (!header_bytes || error)) return {};
  std::unique_lock lock(data.owner->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) { error = std::make_error_code(std::errc::device_or_resource_busy); return {}; }
  const auto rows = ScanLocked(*data.owner, error); if (error) { return {}; }
  for (const auto& row : rows) {
    if (!row.done_record_valid && row.binding.profile_relative == data.binding.profile_relative) {
      error = std::make_error_code(std::errc::device_or_resource_busy); return {};
    }
  }
  const auto occupied = data.owner->List(error); if (error) { return {}; }
  const auto unfinished = size_t(std::count_if(rows.begin(), rows.end(),
      [](const auto& row) { return !row.done_record_valid; }));
  error = detail::AdmitProfileIntentCompletion(occupied.size(), unfinished); if (error) { return {}; }
  auto result = std::unique_ptr<ProfilePublicationIntentStore>(new ProfilePublicationIntentStore);
  result->owner_ = data.owner; result->recovery_ = data.recovery; result->view_ = data.members->base();
  result->target_lease_ = data.target; result->artifacts_ = std::make_unique<ArtifactState>();
  result->artifacts_->admission = std::move(admission);
  result->artifacts_->record = std::make_unique<ArtifactRecord>(); auto& record = *result->artifacts_->record;
  record.version = data.header ? 5 : 4;
  record.binding = data.binding; record.root = data.owner->Identity(*result->view_, error);
  if (error) { return {}; }
  std::set<std::pair<uint64_t, uint32_t>> seen; uint64_t total = 0;
  for (auto& mutation : mutations) {
    const auto key = std::pair{uint64_t(mutation.kind), mutation.title_id};
    const auto before = std::find_if(data.expected.begin(), data.expected.end(), [&](const auto& item) {
      return item.kind == mutation.kind && item.title_id == mutation.title_id;
    });
    if (before == data.expected.end() || !seen.insert(key).second) { error = Bad(); return {}; }
    ArtifactRecord::File file; file.kind = mutation.kind; file.title = mutation.title_id;
    file.action = mutation.action;
    file.leaf = mutation.kind == ProfileArtifactKind::kPackageHeader && data.header
        ? data.header->target() : before->token->relative();
    file.before_exists = before->token->exists();
    if (file.before_exists) { file.before_info = before->token->info(); }
    file.before.assign(before->token->bytes().begin(), before->token->bytes().end());
    file.intended = std::move(mutation.intended);
    const auto action = uint64_t(file.action);
    if (action < 1 || action > 4 ||
        !ArtifactTargetMatches(file.kind, file.title, file.leaf, record.version, record.binding) ||
        (file.before_exists && ArtifactBytes(file.kind, file.before))) { error = Bad(); return {}; }
    if (file.kind == ProfileArtifactKind::kPackageHeader) {
      if (data.header && file.action == ProfileArtifactAction::kReplace &&
          data.header->HasSealedCanonicalMap()) record.version = 6;
      if (!data.header || !header_bytes || !file.before_exists ||
          (file.action != ProfileArtifactAction::kObserve && file.action != ProfileArtifactAction::kReplace) ||
          !Equal(*header_bytes, file.action == ProfileArtifactAction::kObserve
              ? std::span<const uint8_t>(file.before) : std::span<const uint8_t>(file.intended)) ||
          (file.action == ProfileArtifactAction::kReplace && record.version == 5 &&
           file.intended.size() != file.before.size())) {
        error = Bad(); return {};
      }
    }
    if (file.action == ProfileArtifactAction::kObserve || file.action == ProfileArtifactAction::kDelete) {
      if (!file.intended.empty() || (file.action == ProfileArtifactAction::kDelete && !file.before_exists)) {
        error = Bad(); return {};
      }
    } else if ((file.action == ProfileArtifactAction::kCreate) == file.before_exists ||
               ArtifactBytes(file.kind, file.intended)) { error = Bad(); return {}; }
    if (file.before.size() > kMaximumArtifactPayload - total) { error = Bad(); return {}; }
    total += file.before.size();
    if (file.intended.size() > kMaximumArtifactPayload - total) { error = Bad(); return {}; }
    total += file.intended.size(); record.files.push_back(std::move(file));
  }
  std::random_device random; for (auto& byte : record.id) { byte = uint8_t(random()); }
  if (data.header) {
    const auto header = std::find_if(record.files.begin(), record.files.end(), [](const auto& file) {
      return file.kind == ProfileArtifactKind::kPackageHeader;
    });
    if (header == record.files.end()) { error = Bad(); return {}; }
    const bool replaces_header = header->action == ProfileArtifactAction::kReplace;
    if (data.header->HasSealedCanonicalMap()) {
      std::vector<ContentMutationOwner::CanonicalMemberMutation> writes;
      for (const auto& file : record.files) {
        if (file.kind == ProfileArtifactKind::kPackageHeader ||
            file.action == ProfileArtifactAction::kObserve) continue;
        auto& edit = writes.emplace_back(
            ContentMutationOwner::CanonicalMemberMutation{file.leaf, file.before_exists, {}});
        if (file.action != ProfileArtifactAction::kDelete) edit.output = file.intended;
      }
      std::vector<ContentMutationOwner::CanonicalMemberMutation> cache_edits;
      auto cache_before = data.header->GetSealedAvatarCacheEdits(cache_edits);
      writes.insert(writes.end(), cache_edits.begin(), cache_edits.end());
      error = data.header->CheckSealedCanonicalMembers(writes);
      if (error) return {};
      if (!cache_edits.empty()) {
        if (!replaces_header || !cache_before || !data.metadata_owner) {
          error = Bad(); return {};
        }
        auto& state = *result->artifacts_;
        state.recovery_tree = std::move(cache_before);
        record.version = 7;
        for (const auto& edit : cache_edits) {
          if (edit.directory) {
            if (record.create_cache || edit.relative != "AvatarAssets" ||
                edit.existed || edit.output) {
              error = Bad(); return {};
            }
            record.create_cache = true;
            continue;
          }
          const auto parent = edit.relative.parent_path();
          if (Fold(parent.generic_string()) != "avatarassets" ||
              !CacheAssetMatches(edit.relative, parent)) {
            error = Bad(); return {};
          }
          state.cache_paths.push_back(edit.relative);
        }
        record.cache_directory = record.create_cache ? std::filesystem::path("AvatarAssets")
            : state.cache_paths.front().parent_path();
        if (state.cache_paths.size() + record.files.size() >
            HostStorageRoot::kMaximumSnapshotBatchTokens) {
          error = std::make_error_code(std::errc::file_too_large); return {};
        }
        for (const auto& path : state.cache_paths) {
          if (!CacheAssetMatches(path, record.cache_directory)) { error = Bad(); return {}; }
        }
        if (record.create_cache) {
          record.cache_file = data.members->PrepareAvatarCacheDirectory(
              *state.recovery_tree, *data.metadata_owner, Hex(record.id), 0, error);
          if (!record.cache_file || error) return {};
        } else {
          const auto entries = state.recovery_tree->layout().entries();
          const auto dir = std::ranges::find(entries, record.cache_directory,
                                            &ContentPackageTreeEntry::relative);
          if (dir == entries.end() || !dir->directory) { error = Conflict(); return {}; }
          record.cache_file = dir->file;
          state.cache_expected = data.members->AttachAvatarCacheFiles(
              *state.recovery_tree, state.cache_paths, error);
          if (error) return {};
          if (state.cache_expected.size() != state.cache_paths.size()) { error = Conflict(); return {}; }
        }
        size_t asset = 0;
        for (const auto& edit : cache_edits) {
          if (edit.directory) continue;
          const auto before = record.create_cache ? nullptr : state.cache_expected[asset];
          ++asset;
          if ((before && before->exists()) != edit.existed || (!edit.existed && !edit.output)) {
            error = Conflict(); return {};
          }
          ArtifactRecord::File file;
          file.kind = ProfileArtifactKind::kAvatarAsset;
          file.action = edit.existed
              ? (edit.output ? ProfileArtifactAction::kReplace : ProfileArtifactAction::kDelete)
              : ProfileArtifactAction::kCreate;
          file.leaf = edit.relative;
          file.before_exists = edit.existed;
          if (edit.existed) {
            file.before_info = before->info();
            file.before.assign(before->bytes().begin(), before->bytes().end());
          }
          if (edit.output) {
            if ((error = ArtifactBytes(file.kind, *edit.output))) return {};
            file.intended.assign(edit.output->begin(), edit.output->end());
          }
          if (file.before.size() + file.intended.size() > kMaximumArtifactPayload - total) {
            error = std::make_error_code(std::errc::file_too_large); return {};
          }
          total += file.before.size() + file.intended.size();
          record.files.push_back(std::move(file));
        }
        // The namespace and asset effects precede the signed Header.
        auto home = std::ranges::find(record.files, ProfileArtifactKind::kPackageHeader,
                                     &ArtifactRecord::File::kind);
        std::rotate(home, std::next(home), record.files.end());
      }
    }
    if (replaces_header) {
      // Transfer the actual native stage; never create a second image of it.
      result->artifacts_->header_prepared = data.header->PrepareCanonical(*data.members, error);
      if (!result->artifacts_->header_prepared || error) return {};
    }
  }
  result->journal_ = "intent-" + Hex(record.id) + ".bin";
  auto encoded = EncodeArtifact(record, error); if (error) { return {}; }
  // Reuse the EXACT decoder before any journal mutation. It closes every new
  // typed action/name/absence rule;03 remains a separate unchanged grammar.
  auto decoded = DecodeArtifact(encoded, result->journal_, error); if (!decoded) { return {}; }
  record.journal_hash = decoded->journal_hash;
  result->published_.resize(record.files.size());
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> checked(dependencies.begin(), dependencies.end());
  for (const auto& item : data.expected) {
    // External Header owns its separate reservation and joins this same guard
    // explicitly; main SnapshotPublicationSet remains one profile directory.
    if (item.kind == ProfileArtifactKind::kPackageHeader) continue;
    const auto previous = std::find_if(checked.begin(), checked.end(), [&](const auto& token) {
      return token && token->root() == item.token->root() &&
          Fold(token->relative().generic_string()) == Fold(item.token->relative().generic_string());
    });
    if (previous == checked.end()) { checked.push_back(item.token); continue; }
    // CM issues a new original-view thumbnail projection, while the model's
    // original dependency may already own the same exact observation. Do not
    // submit duplicate leaves to the strict common batch or silently replace
    // a conflicting dependency with the newer admission observation.
    const auto& left = **previous; const auto& right = *item.token;
    if (left.relative() != right.relative() || left.ascii_folded_leaf() != right.ascii_folded_leaf() ||
        left.exists() != right.exists() || !Equal(left.bytes(), right.bytes()) ||
        (left.exists() && (left.info().filesystem_id != right.info().filesystem_id ||
                          left.info().file_id != right.info().file_id ||
                          left.info().size != right.info().size || left.info().links != right.info().links))) {
      error = Conflict(); return {};
    }
  }
  {
    const auto& complete = result->artifacts_->recovery_tree;
    auto batch = complete ? complete->Validate(error) : data.members->Validate(std::move(checked), error);
    if (!batch) return {};
    if (complete) {
      for (const auto& token : checked) {
        if (!token || token->root() != batch->root()) { error = Bad(); return {}; }
        const auto current = std::ranges::find_if(batch->tokens(), [&](const auto& row) {
          return Fold(row->relative().generic_string()) == Fold(token->relative().generic_string());
        });
        if (current == batch->tokens().end()) {
          if (!token->exists()) continue;
          error = Conflict(); return {};
        }
        const auto& actual = **current;
        if (actual.relative() != token->relative() || actual.exists() != token->exists() ||
            actual.info().file_id != token->info().file_id ||
            actual.info().filesystem_id != token->info().filesystem_id ||
            !Equal(actual.bytes(), token->bytes())) { error = Conflict(); return {}; }
      }
    }
    if (data.header && (error = data.header->CheckWithSnapshotGuard(*data.members, *batch, data.header->expected()))) return {};
    attempted = result->journal_;
    const auto write = data.owner->root()->WriteNewIntentWithSnapshotGuard(*batch, result->journal_, encoded);
    error = write.error; if (!write.created) { attempted.clear(); }
    if (!error && (!write.durable || write.bytes != encoded.size())) { error = std::make_error_code(std::errc::io_error); }
    if (error) { return {}; }
  }
  result->journal_token_ = Capture(*data.owner, result->journal_, kMaximumJournal, error);
  if (!error && !Equal(result->journal_token_->bytes(), encoded)) { error = Conflict(); }
  return error ? nullptr : std::move(result);
}
std::unique_ptr<ProfilePublicationIntentStore> ProfilePublicationIntentStore::Recover(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    const std::filesystem::path& journal, GpdIntentBinding binding,
    std::shared_ptr<const HostStorageRoot> view,
    std::error_code& error, std::shared_ptr<ContentMutationOwner> metadata_owner) {
  error.clear();
  if (owner && !owner->error()) {
    const auto probe = Capture(*owner, journal, kMaximumJournal, error);
    if (!probe) { return {}; }
    if (ArtifactVersion(probe->bytes())) {
      return RecoverArtifacts(std::move(owner), std::move(recovery), std::move(metadata_owner),
                              journal, std::move(binding), std::move(view), error);
    }
  }
  if (!owner || !recovery || !view) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (owner->error() || recovery->error()) {
    error = owner->error() ? owner->error() : recovery->error();
    return {};
  }
  if (!owner->managed_identity()) {
    error = Bad();
    return {};
  }
  if (auto identity_error = owner->managed_identity()->CheckCurrent()) {
    error = identity_error;
    return {};
  }
  if (!BindingValid(binding) || view->read_only() || view->is_guest_private()) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (!BindingOwnedBy(binding, *owner->managed_identity())) {
    error = Conflict();
    return {};
  }
  error = recovery->CheckTarget(*view);
  if (error) { return {}; }
  std::unique_lock lock(owner->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  auto result =
      std::unique_ptr<ProfilePublicationIntentStore>(new ProfilePublicationIntentStore);
  result->owner_ = owner;
  result->recovery_ = recovery;
  result->view_ = view;
  result->journal_ = journal;
  result->target_lease_ = owner->AcquireTarget(*view, error);
  if (!result->target_lease_) {
    return {};
  }
  result->journal_token_ = Capture(*owner, journal, kMaximumJournal, error);
  if (error) {
    return {};
  }
  result->record_ = Decode(result->journal_token_->bytes(), journal, error);
  if (error) {
    return {};
  }
  // Every unknown or malformed record must be surfaced before profile load;
  // opening a selected valid record cannot bypass another unresolved journal.
  const auto rows = ScanLocked(*owner, error);
  if (error) {
    return {};
  }
  for (const auto& row : rows) {
    if (row.journal != journal && !row.done_record_valid &&
        row.binding.profile_relative == binding.profile_relative) {
      error = std::make_error_code(std::errc::device_or_resource_busy);
      return {};
    }
  }
  if (!SameBinding(result->record_->binding, binding) ||
      view->path().lexically_relative(owner->source()->path()) !=
          binding.profile_relative ||
      owner->Identity(*view, error).directory !=
          result->record_->root.directory) {
    if (!error) {
      error = Conflict();
    }
    return {};
  }
  result->record_->root = owner->Identity(*view, error);
  if (error) {
    return {};
  }
  result->recovered_ = true;
  result->published_.resize(result->record_->files.size());
  return result;
}
std::unique_ptr<ProfilePublicationIntentStore> ProfilePublicationIntentStore::RecoverArtifacts(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery, std::shared_ptr<ContentMutationOwner> metadata,
    const std::filesystem::path& journal, GpdIntentBinding binding,
    std::shared_ptr<const HostStorageRoot> view, std::error_code& error) {
  error.clear();
  if (!owner || !recovery || !view || owner->error() || recovery->error() ||
      !owner->managed_identity() || !CanonicalBinding(binding) ||
      !BindingOwnedBy(binding, *owner->managed_identity()) ||
      !SnapshotPublicationSet::RootDescendsFrom(view, owner->source()) ||
      view->path().lexically_relative(owner->source()->path()) != binding.profile_relative) {
    error = std::make_error_code(std::errc::permission_denied); return {};
  }
  error = owner->managed_identity()->CheckCurrent(); if (error) { return {}; }
  error = recovery->CheckTarget(*view); if (error) { return {}; }
  auto token = Capture(*owner, journal, kMaximumJournal, error); if (!token) { return {}; }
  auto record = DecodeArtifact(token->bytes(), journal, error); if (!record) { return {}; }
  const auto native = owner->Identity(*view, error);
  if (error || !SameBinding(record->binding, binding) || native.directory != record->root.directory) {
    if (!error) { error = Conflict(); } return {};
  }
  auto result = std::unique_ptr<ProfilePublicationIntentStore>(new ProfilePublicationIntentStore);
  result->owner_ = owner; result->recovery_ = recovery; result->view_ = view;
  result->journal_ = journal; result->journal_token_ = token; result->recovered_ = true;
  result->artifacts_ = std::make_unique<ArtifactState>(); result->artifacts_->record = std::move(record);
  auto& saved = *result->artifacts_->record; saved.root = native;
  // A genuine historical completion never reacquires old before members or
  // overwrites later ordinary data. Verify its exact record before returning.
  const auto done = owner->root()->CaptureSnapshot(ArtifactDoneLeaf(saved), 56, error);
  if (!done) { return {}; }
  if (done->exists()) {
    if (!Equal(done->bytes(), ArtifactDone(saved))) { error = Bad(); return {}; }
    return result;
  }
  std::vector<ProfileArtifactExpected> main; bool thumbnail = false;
  std::shared_ptr<const HostStorageSnapshotToken> source_header;
  const ArtifactRecord::File* header_record = nullptr;
  bool header_was_before = false;
  for (const auto& file : saved.files) {
    if (file.kind == ProfileArtifactKind::kAvatarAsset) {
      result->artifacts_->cache_paths.push_back(file.leaf);
      continue;
    }
    if (file.kind == ProfileArtifactKind::kThumbnail) { thumbnail = true; continue; }
    if (file.kind == ProfileArtifactKind::kPackageHeader) {
      // The closed role/managed binding was decoded first. Actual CM source
      // resolution and issued token, never journal text, owns this access.
      if (!metadata || !HeaderTargetMatches(binding, file.leaf)) { error = Bad(); return {}; }
      // Read through actual registered filesystem authority; do not invoke a
      // metadata producer that creates missing Header parents on a conflict.
      // The actual CM issuer below still independently validates this token.
      source_header = owner->source()->CaptureSnapshot(file.leaf,
          ArtifactMaximum(file.kind), error, true);
      if (!source_header || error || source_header->root() != owner->source() ||
          !source_header->exists() || (error = ArtifactBytes(file.kind, source_header->bytes()))) return {};
      header_record = &file;
      header_was_before = Equal(source_header->bytes(), file.before) &&
          source_header->info().file_id == file.before_info.file_id;
      if (!header_was_before && (file.action == ProfileArtifactAction::kObserve ||
          !Equal(source_header->bytes(), file.intended))) { error = Conflict(); return {}; }
      continue;
    }
    auto current = view->CaptureSnapshot(file.leaf, ArtifactMaximum(file.kind), error, true);
    if (!current || (current->exists() && (error = ArtifactBytes(file.kind, current->bytes())))) { return {}; }
    main.push_back({file.kind, file.title, std::move(current)});
  }
  auto admission = AcquireArtifactsInternal(owner, recovery, std::move(metadata), std::move(binding),
      std::move(main), thumbnail, error, journal, std::move(source_header));
  if (!admission || error) { return {}; }
  result->target_lease_ = admission->data_->target;
  result->artifacts_->admission = std::move(admission); result->published_.resize(saved.files.size());
  if (header_record) {
    auto& held = *result->artifacts_->admission->data_;
    if (!held.header) { error = Bad(); return {}; }
    if (saved.version >= 6) {
      auto before = held.header->CaptureMemberSnapshot(error);
      if (!before) return {};
      try {
        CanonicalRecoveryMembers pending(*before, saved);
        error = held.header->SealRecoveredCanonicalMap(header_record->before,
                                                       header_record->intended, pending);
        if (error) return {};
      } catch (const std::bad_alloc&) {
        error = std::make_error_code(std::errc::not_enough_memory);
        return {};
      }
      if (saved.version == 7) {
        auto& state = *result->artifacts_;
        if (saved.create_cache) {
          if (!held.members->PrepareAvatarCacheDirectory(
                  *before, *held.metadata_owner, Hex(saved.id), saved.cache_file, error)) {
            return {};
          }
        } else {
          const auto entries = before->layout().entries();
          const auto directory = std::ranges::find(entries, saved.cache_directory,
                                                    &ContentPackageTreeEntry::relative);
          if (directory == entries.end() || !directory->directory ||
              directory->file != saved.cache_file) { error = Conflict(); return {}; }
          state.cache_expected = held.members->AttachAvatarCacheFiles(
              *before, state.cache_paths, error);
          if (error) return {};
          if (state.cache_expected.size() != state.cache_paths.size()) { error = Conflict(); return {}; }
        }
      }
      result->artifacts_->recovery_tree = std::move(before);
    } else if (header_record->action == ProfileArtifactAction::kReplace && header_was_before) {
      // Recovery has no live native producer. Recreate only the SAME journal's
      // intended image in the ONE CM-issued stage; no standalone publication.
      for (size_t done = 0; done < header_record->intended.size();) {
        const auto part = std::span<const uint8_t>(header_record->intended).subspan(done,
            std::min(size_t(1 << 20), header_record->intended.size() - done));
        const auto wrote = held.header->Write(done, part);
        if (wrote.bytes > part.size() || wrote.error || wrote.bytes != part.size()) {
          error = wrote.error ? wrote.error : Conflict(); return {};
        }
        done += wrote.bytes;
      }
    }
    const auto sealed = held.header->Seal(error);
    const auto& required = header_record->action == ProfileArtifactAction::kObserve
        ? header_record->before : header_record->intended;
    if (!sealed || error || !Equal(*sealed, required)) {
      if (!error) error = Conflict(); return {};
    }
    if (header_record->action == ProfileArtifactAction::kReplace && header_was_before) {
      result->artifacts_->header_prepared = held.header->PrepareCanonical(*held.members, error);
      if (!result->artifacts_->header_prepared || error) return {};
    }
  }
  return result;
}
GpdIntentAttempt ProfilePublicationIntentStore::AdvanceArtifacts(
    size_t stop_after_real_members, bool stop_during_avatar_asset_write) {
  GpdIntentAttempt attempt;
  if (!artifacts_ || !artifacts_->record || !owner_ || !journal_token_) {
    attempt.error = Bad(); return attempt;
  }
  auto& record = *artifacts_->record; attempt.journal = journal_; attempt.done = ArtifactDoneLeaf(record);
  attempt.files.resize(record.files.size());
  std::unique_lock lock(owner_->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) { attempt.error = std::make_error_code(std::errc::device_or_resource_busy); return attempt; }
  attempt.error = owner_->managed_identity()->CheckCurrent(); if (attempt.error) { return attempt; }
  const auto journal = Capture(*owner_, journal_, kMaximumJournal, attempt.error);
  if (!journal || !Equal(journal->bytes(), journal_token_->bytes()) ||
      journal->info().file_id != journal_token_->info().file_id) {
    if (!attempt.error) { attempt.error = Conflict(); } return attempt;
  }
  const auto intent = owner_->Observe(*journal); attempt.error = intent.error;
  attempt.intent_durable = intent.durable; if (attempt.error) { return attempt; }
  const auto done = owner_->root()->CaptureSnapshot(attempt.done, 56, attempt.error);
  if (!done) { return attempt; }
  if (done->exists()) {
    if (!Equal(done->bytes(), ArtifactDone(record))) { attempt.error = Bad(); return attempt; }
    const auto observed = owner_->Observe(*done); attempt.error = observed.error;
    attempt.done_durable = observed.durable; attempt.historically_complete = true; return attempt;
  }
  if (!artifacts_->admission || !artifacts_->admission->data_) { attempt.error = Bad(); return attempt; }
  auto& data = *artifacts_->admission->data_;
  if(!data.accepting.load(std::memory_order_acquire)){attempt.error=std::make_error_code(std::errc::operation_canceled);return attempt;}
  if (data.owner != owner_ || data.members->base() != view_ || !SameBinding(data.binding, record.binding)) {
    attempt.error = Conflict(); return attempt;
  }
  if (data.initialization_error) { attempt.error = data.initialization_error; return attempt; }
  if (data.thumbnail && (attempt.error = data.thumbnail->CheckCurrent(*data.members))) { return attempt; }
  if (data.header && (attempt.error = data.header->CheckCurrent(*data.members))) { return attempt; }
  if ((record.version >= 5) != bool(data.header)) { attempt.error = Conflict(); return attempt; }
  const auto& recovery_tree = artifacts_->recovery_tree;
  // Recheck the authenticated, complete baseline before allowing a new
  // directory or any member write. After an entered directory publication
  // its exact receipt can already be part of this previously absent tree.
  if (recovery_tree && std::none_of(published_.begin(), published_.end(),
                                   [](const auto& token) { return bool(token); }) &&
      !recovery_tree->ValidateAfterOwnPublications({}, attempt.error)) return attempt;
  const size_t directory_step = record.create_cache ? 1 : 0;
  if (record.create_cache) {
    if (!artifacts_->cache_directory_durable) {
      const auto directory = data.members->PublishAvatarCacheDirectory();
      attempt.error = directory.error;
      if (!attempt.error && (!directory.matched || !directory.durable)) attempt.error = Conflict();
      if (attempt.error) return attempt;
      artifacts_->cache_directory_durable = true;
    }
    if (stop_after_real_members == 1) {
      attempt.error = std::make_error_code(std::errc::operation_canceled); return attempt;
    }
    if (artifacts_->cache_expected.empty() && !artifacts_->cache_paths.empty()) {
      artifacts_->cache_expected = data.members->AttachAvatarCacheFiles(
          *recovery_tree, artifacts_->cache_paths, attempt.error);
      if (attempt.error) return attempt;
    }
  }
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> current(record.files.size());
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> expected(record.files.size());
  size_t asset = 0;
  for (size_t i = 0; i != record.files.size(); ++i) {
    const auto& file = record.files[i]; auto& out = attempt.files[i];
    const bool cache_asset = file.kind == ProfileArtifactKind::kAvatarAsset;
    if (cache_asset) {
      if (asset < artifacts_->cache_expected.size()) expected[i] = artifacts_->cache_expected[asset++];
    } else {
      const auto before = std::find_if(data.expected.begin(), data.expected.end(), [&](const auto& item) {
        return item.kind == file.kind && item.title_id == file.title;
      });
      if (before != data.expected.end()) expected[i] = before->token;
    }
    if (!expected[i]) out.error = Bad();
    if (!out.error) {
      if (file.kind == ProfileArtifactKind::kPackageHeader) {
        if (!data.header || file.leaf != data.header->target() ||
            !HeaderTargetMatches(record.binding, file.leaf)) out.error = Conflict();
        else {
          const auto* prepared = artifacts_->header_prepared;
          current[i] = prepared && prepared->receipt().current
              ? prepared->receipt().current : data.header->expected();
        }
      } else current[i] = data.members->Capture(file.leaf, ArtifactMaximum(file.kind), out.error, true);
    }
    if (!out.error && (!current[i] || (current[i]->exists() &&
        (out.error = ArtifactBytes(file.kind, current[i]->bytes()))))) {
      if (!out.error) out.error = Conflict();
    }
    if (!out.error && file.kind != ProfileArtifactKind::kPackageHeader) {
      const bool matches = cache_asset
          ? current[i]->relative() == file.leaf
          : ArtifactLeafMatches(file.kind, file.title, current[i]->relative());
      if (!matches) out.error = Conflict();
    }
    if (!out.error) {
      const auto& token = current[i];
      const bool before_matches = token->exists() == file.before_exists &&
          Equal(token->bytes(), file.before) && (!file.before_exists ||
            (token->info().file_id == file.before_info.file_id &&
             (recovered_ || token->info().filesystem_id == file.before_info.filesystem_id)));
      if (file.action == ProfileArtifactAction::kObserve) {
        if (before_matches) { out.state = GpdIntentFileReceipt::State::kIntended; }
        else { out.error = Conflict(); }
      } else if ((file.action == ProfileArtifactAction::kDelete && !token->exists()) ||
          (file.action != ProfileArtifactAction::kDelete && token->exists() && Equal(token->bytes(), file.intended))) {
        out.state = GpdIntentFileReceipt::State::kIntended;
      } else if (before_matches) { out.state = GpdIntentFileReceipt::State::kBefore; }
      else { out.error = Conflict(); }
    }
    if (out.error) {
      out.state = GpdIntentFileReceipt::State::kConflict;
      if (!attempt.error) { attempt.error = out.error; }
    }
  }
  if (attempt.error) { return attempt; } // All members preflight before mutation.
  const auto guard_recovery_tree = [&] {
    std::vector<std::shared_ptr<const HostStorageSnapshotToken>> receipts;
    for (size_t i = 0; i < published_.size(); ++i) {
      if (record.files[i].kind != ProfileArtifactKind::kPackageHeader && published_[i]) {
        receipts.push_back(published_[i]);
      }
    }
    return record.version == 7
        ? recovery_tree->ValidateOwnPublicationsForMetadata(receipts, attempt.error)
        : recovery_tree->ValidateAfterOwnPublications(receipts, attempt.error);
  };
  bool observed_prior_asset_move = false;
  for (size_t i = 0; i != record.files.size(); ++i) {
    const auto& file = record.files[i]; auto& out = attempt.files[i];
    const bool cache_write = file.kind == ProfileArtifactKind::kAvatarAsset &&
                             file.action != ProfileArtifactAction::kDelete;
    if (out.state == GpdIntentFileReceipt::State::kBefore) {
      out.publication = file.kind == ProfileArtifactKind::kPackageHeader
          ? data.header->CommitCanonical(*data.members)
          : file.action == ProfileArtifactAction::kDelete
              ? data.members->Delete(*recovery_, expected[i])
              : data.members->PublishInternal(*recovery_, expected[i], file.intended, nullptr,
                                               cache_write && stop_during_avatar_asset_write);
      if (out.publication.published && out.publication.current) { published_[i] = out.publication.current; }
      out.error = out.publication.error;
      if (!out.error && !out.publication.durable) { out.error = Conflict(); }
      if (out.publication.current) { current[i] = out.publication.current; }
    } else if (published_[i]) {
      out.retry = file.kind == ProfileArtifactKind::kPackageHeader
          ? published_[i]->root()->RetrySnapshotDurability(published_[i])
          : data.members->RetryDurability(published_[i]);
      out.error = out.retry.error;
      if (out.retry.current) {
        current[i] = out.retry.current;
        // Keep the exact latest SAME-set retry projection. Slot.last advances
        // its actual current token too; retaining the old projection would
        // make a second retry/real continuation falsely conflict with itself.
        published_[i] = out.retry.current;
      }
    } else {
      out.observation = file.kind == ProfileArtifactKind::kPackageHeader
          ? current[i]->root()->ObserveSnapshotDurability(*current[i])
          : data.members->ObserveDurability(current[i]);
      out.error = out.observation.error;
      if (!out.error && (!out.observation.matched || !out.observation.durable)) { out.error = Conflict(); }
      observed_prior_asset_move |= recovered_ && cache_write;
    }
    if (out.error) { attempt.error = out.error; return attempt; }
    if(stop_after_real_members && i+1+directory_step==stop_after_real_members) {
      // A fixture can stop only AFTER this genuine effect/observation and its
      // exact own receipt. No flags/receipts are manufactured for later rows.
      attempt.error=std::make_error_code(std::errc::operation_canceled);return attempt;
    }
  }
  // A prior process may have entered the cross-directory rename before its
  // source-parent barrier. Reconcile that parent once for the replayed set.
  if (observed_prior_asset_move && (attempt.error = recovery_->root()->FlushDirectory())) return attempt;
  attempt.all_durable_sequentially_observed = true;
  // The typed CM member and all main members are rechecked under the SAME
  // genuine guard through Done publication, not only sequentially observed.
  {
    std::unique_ptr<HostStorageSnapshotBatch> batch;
    if (recovery_tree) {
      batch = guard_recovery_tree();
    } else {
      std::vector<std::shared_ptr<const HostStorageSnapshotToken>> main_current;
      main_current.reserve(current.size());
      for (size_t i = 0; i != current.size(); ++i) {
        if (record.files[i].kind != ProfileArtifactKind::kPackageHeader) main_current.push_back(current[i]);
      }
      batch = data.members->Validate(std::move(main_current), attempt.error);
    }
    if (!batch) return attempt;
    if ((attempt.error = CheckPublishedArtifactsWithSnapshotGuard(*batch))) return attempt;
    const auto bytes = ArtifactDone(record);
    const auto written = owner_->root()->WriteNewProfileDoneWithSnapshotGuard(*batch, attempt.done, bytes);
    attempt.error = written.error;
    if (!attempt.error && (!written.durable || written.bytes != bytes.size())) {
      attempt.error = std::make_error_code(std::errc::io_error);
    }
    if (attempt.error) { return attempt; }
  }
  const auto verified = Capture(*owner_, attempt.done, 56, attempt.error);
  if (!attempt.error && !Equal(verified->bytes(), ArtifactDone(record))) { attempt.error = Conflict(); }
  attempt.done_durable = !attempt.error;
  if(attempt.done_durable)completed_current_=std::move(current);
  return attempt;
}
std::unique_ptr<HostStorageSnapshotBatch> ProfilePublicationIntentStore::ValidatePublishedModelBatch(
    std::vector<std::shared_ptr<const HostStorageSnapshotToken>> tokens, std::error_code& error) const {
  if (!artifacts_) return view_->ValidateSnapshotBatch(std::move(tokens), error);
  const auto& members = artifacts_->admission->members();
  if (artifacts_->record->version != 7) return members->Validate(std::move(tokens), error);
  if (!artifacts_->recovery_tree) {
    error = Conflict();
    return {};
  }
  const auto receipts = CompletedOwnMemberTokens(error);
  if (error) return {};
  auto complete = artifacts_->recovery_tree->ValidateOwnPublicationsForMetadata(receipts, error);
  if (!complete) return {};
  return members->ProjectAvatarCacheModelBatch(std::move(complete), std::move(tokens), error);
}

std::error_code ProfilePublicationIntentStore::CheckPublishedArtifactsWithSnapshotGuard(
    const HostStorageSnapshotBatch& batch) const {
  if (!artifacts_) return {}; // Exact03 has no external artifact participant.
  if (!artifacts_->record || !artifacts_->admission || !artifacts_->admission->data_) return Bad();
  const auto& data = *artifacts_->admission->data_;
  const auto& record = *artifacts_->record;
  if (!data.owner || data.owner != owner_ || !data.members ||
      data.members->base() != view_ || !SameBinding(data.binding, record.binding) ||
      data.initialization_error) return data.initialization_error ? data.initialization_error : Bad();
  if (!data.header) return record.version == 4 ? std::error_code{} : Bad();
  if (record.version < 5) return Bad();
  if (record.version == 7) {
    if (!batch.whole_snapshot_) return Conflict();
    const auto entries = batch.whole_snapshot_->layout().entries();
    const auto directory = std::ranges::find(entries, record.cache_directory,
                                              &ContentPackageTreeEntry::relative);
    if (directory == entries.end() || !directory->directory ||
        directory->file != record.cache_file) return Conflict();
  }
  const auto found = std::find_if(record.files.begin(), record.files.end(), [](const auto& file) {
    return file.kind == ProfileArtifactKind::kPackageHeader;
  });
  if (found == record.files.end() || found->leaf != data.header->target()) return Bad();
  const auto* prepared = artifacts_->header_prepared;
  const auto current = prepared && prepared->receipt().current
      ? prepared->receipt().current : data.header->expected();
  const auto required = found->action == ProfileArtifactAction::kObserve
      ? std::span<const uint8_t>(found->before) : std::span<const uint8_t>(found->intended);
  if (!current || !current->exists() || !Equal(current->bytes(), required))
    return std::make_error_code(std::errc::operation_in_progress);
  return data.header->CheckWithSnapshotGuard(*data.members, batch, current);
}
struct ProfilePublicationIntentStore::PreparedContinuation::Data {
  std::shared_ptr<ProfileArtifactAdmission> old,next;
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> own_current;
  std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication> next_header;
  std::unique_ptr<SnapshotPublicationSet::PreparedContinuation> members;
  std::unique_ptr<ContentMutationOwner::ProfileHeaderPublication::PreparedContinuation> header;
  // Release metadata locks before native guard and all real admission holders.
  std::unique_lock<std::mutex> owner_lock;
  bool applied=false,released=false;
};
ProfilePublicationIntentStore::PreparedContinuation::PreparedContinuation(
    std::unique_ptr<Data> data):data_(std::move(data)) {}
ProfilePublicationIntentStore::PreparedContinuation::~PreparedContinuation() {
  ReleaseLocksAfterApply();
}
const std::shared_ptr<ProfileArtifactAdmission>&
ProfilePublicationIntentStore::PreparedContinuation::predecessor() const {return data_->old;}
const std::shared_ptr<ProfileArtifactAdmission>&
ProfilePublicationIntentStore::PreparedContinuation::successor() const {return data_->next;}
const HostStorageSnapshotBatch*
ProfilePublicationIntentStore::PreparedContinuation::batch() const {
  return data_->members?&data_->members->batch():nullptr;
}
std::unique_ptr<HostStorageContentSnapshot>
ProfilePublicationIntentStore::PreparedContinuation::CaptureSuccessorSnapshot(
    std::error_code& error) const {
  error.clear();
  if(data_->applied || data_->released || !data_->members || !data_->header ||
      !data_->owner_lock.owns_lock()) {
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  return data_->members->CaptureSuccessorSnapshot(error);
}
std::error_code ProfilePublicationIntentStore::PreparedContinuation::Join(
    const HostStorageContentSnapshot& captured) {
  if(global_critical_region::is_held_by_current_thread())return std::make_error_code(std::errc::operation_would_block);
  if(data_->applied || data_->released || data_->members || !data_->old || !data_->next ||
      !data_->next_header || data_->next->data_->initialization_error)
    return std::make_error_code(std::errc::operation_not_permitted);
  std::error_code error;
  auto members=data_->old->members()->PrepareContinuation(captured,data_->own_current,error);
  if(!members)return error;
  auto header=data_->old->header()->PrepareContinuation(*data_->old->members(),
      members->successor(),members->batch(),data_->next_header,error);
  if(!header)return error;
  std::unique_lock owner(data_->old->data_->owner->mutex_,std::try_to_lock);
  if(!owner.owns_lock())return std::make_error_code(std::errc::device_or_resource_busy);
  if(!data_->old->data_->accepting.load(std::memory_order_acquire) ||
      data_->next->data_->accepting.load(std::memory_order_acquire) ||
      data_->old->data_->initialization_error || data_->next->data_->initialization_error)
    return std::make_error_code(std::errc::operation_canceled);
  // All storage IO/creation preceded this actual batch. Rebind only exact
  // projection tokens minted by its SAME owned member continuation.
  auto& next=*data_->next->data_;
  for(auto& expected:next.expected) {
    if(expected.kind==ProfileArtifactKind::kPackageHeader) {
      expected.token=data_->next_header->expected();continue;
    }
    const auto found=std::find_if(members->before().begin(),members->before().end(),
        [&](const auto& token){return token->relative()==expected.token->relative();});
    if(found==members->before().end())return Bad();
    expected.token=*found;
  }
  next.members=members->successor();next.header=data_->next_header;
  data_->members=std::move(members);data_->header=std::move(header);
  data_->owner_lock=std::move(owner);return {};
}
bool ProfilePublicationIntentStore::PreparedContinuation::Apply() noexcept {
  if(data_->applied || data_->released || !data_->members || !data_->header ||
      !data_->owner_lock.owns_lock())return false;
  // This first actual custody cut is the only remaining refusal. A failure
  // transfers nothing; the later participant swaps have no fallible step.
  if(!data_->members->Apply())return false;
  data_->header->Apply();
  data_->old->data_->accepting.store(false,std::memory_order_release);
  data_->next->data_->accepting.store(true,std::memory_order_release);
  data_->applied=true;return true;
}
void ProfilePublicationIntentStore::PreparedContinuation::ReleaseLocksAfterApply() noexcept {
  if(data_->released)return;
  if(data_->owner_lock.owns_lock())data_->owner_lock.unlock();
  if(data_->header)data_->header->ReleaseLocksAfterApply();
  if(data_->members)data_->members->ReleaseLocksAfterApply();
  data_->released=true;
}
std::unique_ptr<ProfilePublicationIntentStore::PreparedContinuation>
ProfilePublicationIntentStore::PreparedContinuation::RetryAfterReleasedAttempt(
    std::error_code& error) const {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=std::make_error_code(std::errc::operation_would_block);return {};
  }
  if(!data_->released || data_->applied || !data_->old || !data_->next ||
      !data_->old->data_ || !data_->next->data_ || !data_->next_header ||
      !data_->old->data_->accepting.load(std::memory_order_acquire) ||
      data_->next->data_->accepting.load(std::memory_order_acquire)) {
    error=std::make_error_code(std::errc::operation_not_permitted);return {};
  }
  // A real partial stage/initialization failure stays factual. Rejoining an
  // abandoned metadata preparation cannot normalize or recreate that artifact.
  if(data_->old->data_->initialization_error || data_->next->data_->initialization_error) {
    error=data_->old->data_->initialization_error?data_->old->data_->initialization_error:
        data_->next->data_->initialization_error;return {};
  }
  try {
    auto next=std::make_unique<Data>();next->old=data_->old;next->next=data_->next;
    next->next_header=data_->next_header;next->own_current=data_->own_current;
    return std::unique_ptr<PreparedContinuation>(new PreparedContinuation(std::move(next)));
  }catch(const std::bad_alloc&){error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
std::vector<std::shared_ptr<const HostStorageSnapshotToken>>
ProfilePublicationIntentStore::CompletedOwnMemberTokens(std::error_code& error) const {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=std::make_error_code(std::errc::operation_would_block);return {};
  }
  if(!owner_ || !artifacts_ || !artifacts_->record || !artifacts_->admission ||
      !artifacts_->admission->data_) {
    error=std::make_error_code(std::errc::operation_in_progress);return {};
  }
  std::unique_lock held(owner_->mutex_,std::try_to_lock);
  if(!held.owns_lock()){error=std::make_error_code(std::errc::device_or_resource_busy);return {};}
  const auto& admission=*artifacts_->admission->data_;
  const auto& files=artifacts_->record->files;
  if(!admission.accepting.load(std::memory_order_acquire) || admission.initialization_error ||
      completed_current_.size()!=files.size() || completed_current_.empty() ||
      published_.size()!=files.size()) {
    error=admission.initialization_error?admission.initialization_error:
        std::make_error_code(std::errc::operation_in_progress);return {};
  }
  try {
    std::vector<std::shared_ptr<const HostStorageSnapshotToken>> out;
    out.reserve(files.size());
    for(size_t i=0;i<files.size();++i) {
      if(!completed_current_[i]){error=Bad();return {};}
      if(files[i].kind==ProfileArtifactKind::kPackageHeader || !published_[i])continue;
      const bool matches = files[i].kind == ProfileArtifactKind::kAvatarAsset
          ? published_[i]->relative() == files[i].leaf
          : ArtifactLeafMatches(files[i].kind, files[i].title, published_[i]->relative());
      if(published_[i]!=completed_current_[i] || files[i].action==ProfileArtifactAction::kObserve ||
          !matches) {
        error=Conflict();return {};
      }
      out.push_back(published_[i]);
    }
    return out;
  }catch(const std::bad_alloc&){error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
std::unique_ptr<ProfilePublicationIntentStore::PreparedContinuation>
ProfilePublicationIntentStore::PrepareContinuationArtifacts(std::error_code& error) {
  error.clear();
  if(global_critical_region::is_held_by_current_thread()) {
    error=std::make_error_code(std::errc::operation_would_block);return {};
  }
  if(!artifacts_ || !artifacts_->record || artifacts_->record->version<5 ||
      !artifacts_->admission || !artifacts_->admission->data_ ||
      completed_current_.size()!=artifacts_->record->files.size() || completed_current_.empty()) {
    error=std::make_error_code(std::errc::operation_in_progress);return {};
  }
  const auto& old=artifacts_->admission;
  if(!old->data_->accepting.load(std::memory_order_acquire) || old->data_->initialization_error ||
      !old->header() || !old->members() || !old->data_->target || old->data_->thumbnail) {
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  auto own_current=CompletedOwnMemberTokens(error);
  if(error)return {};
  try {
    auto data=std::make_unique<PreparedContinuation::Data>();data->old=old;
    data->own_current=std::move(own_current);
    auto next=std::make_shared<ProfileArtifactAdmission::Data>();
    next->accepting.store(false,std::memory_order_relaxed);
    next->owner=old->data_->owner;next->recovery=old->data_->recovery;
    next->metadata_owner=old->data_->metadata_owner;next->binding=old->data_->binding;
    next->target=old->data_->target; // SAME actual flock, never AcquireTarget.
    next->expected=old->expected();
    data->next=std::shared_ptr<ProfileArtifactAdmission>(new ProfileArtifactAdmission(next));
    std::shared_ptr<const HostStorageSnapshotToken> header;
    for(size_t i=0;i<artifacts_->record->files.size();++i) {
      if(!completed_current_[i]){error=Bad();return {};}
      if(artifacts_->record->files[i].kind==ProfileArtifactKind::kPackageHeader)header=completed_current_[i];
    }
    if(!header){error=Bad();return {};}
    // A genuine durability retry may return another observation token for
    // the same physical Header. Its issued CM participant retains the exact
    // original CAS token used by its external-header join; use that token,
    // not an arbitrary equal path recapture or a caller-supplied replacement.
    const auto retained=old->header()->RetainedPublishedCacheToken(error);
    if(!retained)return {};
    if(retained->info().file_id!=header->info().file_id ||
        retained->info().filesystem_id!=header->info().filesystem_id ||
        !Equal(retained->bytes(),header->bytes())){error=Conflict();return {};}
    header=retained;
    auto issued=std::unique_ptr<PreparedContinuation>(new PreparedContinuation(std::move(data)));
    issued->data_->next_header=old->header()->PrepareSuccessorArtifacts(header,error);
    next->header=issued->data_->next_header;
    next->initialization_error=error;
    // Preserve any actually created successor stage even on failure. The
    // existing parent keeps this result until real cleanup/recovery; no abort
    // or completed next epoch is claimed by object destruction.
    return issued;
  } catch(const std::bad_alloc&) {error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
std::error_code ProfilePublicationIntentStore::ReplayBeforeGuestAdmission(
    std::shared_ptr<const ProfileIntentOwner> owner,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::shared_ptr<ContentMutationOwner> metadata) {
  if (!owner || !recovery) { return std::make_error_code(std::errc::invalid_argument); }
  std::error_code error; const auto rows = Scan(*owner, error); if (error) { return error; }
  for (const auto& row : rows) {
    if (row.done_record_valid) { continue; }
    //03 retains its existing explicit ProfileStorageLease-driven recovery.
    // Its older public producer accepted noncanonical relative directories;
    // startup has no authority to reconstruct that lease from journal text.
    // Scan still validates all03 records and rejects malformed/foreign bytes.
    if (row.format_version == 3) { continue; }
    // Logical canonical identity is independently derived; arbitrary paths in
    // old/private records are never adopted as profile-directory authority.
    if (!CanonicalBinding(row.binding) || !BindingOwnedBy(row.binding, *owner->managed_identity())) { return Bad(); }
    auto view = owner->source()->Subroot(row.binding.profile_relative, false, error);
    if (!view) { return error; }
    auto store = Recover(owner, recovery, row.journal, row.binding, view, error, metadata);
    if (!store) { return error ? error : Conflict(); }
    const auto advanced = store->Advance();
    if (advanced.error || !advanced.done_durable) { return advanced.error ? advanced.error : Conflict(); }
  }
  return {};
}
GpdIntentAttempt ProfilePublicationIntentStore::Advance() {
  if (artifacts_) { return AdvanceArtifacts(); }
  GpdIntentAttempt attempt;
  attempt.journal = journal_;
  attempt.done = DoneLeaf(*record_);
  attempt.files.resize(record_->files.size());
  std::unique_lock lock(owner_->mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    attempt.error = std::make_error_code(std::errc::device_or_resource_busy);
    return attempt;
  }
  if (owner_->Identity(*view_, attempt.error) != record_->root) {
    if (!attempt.error) {
      attempt.error = Conflict();
    }
    return attempt;
  }
  attempt.error = owner_->managed_identity()->CheckCurrent();
  if (attempt.error) {
    return attempt;
  }
  auto current_journal =
      Capture(*owner_, journal_, kMaximumJournal, attempt.error);
  if (!attempt.error &&
      (!Equal(current_journal->bytes(), journal_token_->bytes()) ||
       current_journal->info().file_id != journal_token_->info().file_id)) {
    attempt.error = Conflict();
  }
  if (attempt.error) {
    return attempt;
  }
  const auto journal_durable = owner_->Observe(*current_journal);
  attempt.error = journal_durable.error;
  attempt.intent_durable = journal_durable.durable;
  if (attempt.error) {
    return attempt;
  }
  auto done = owner_->root()->CaptureSnapshot(attempt.done, 56, attempt.error);
  if (attempt.error) {
    return attempt;
  }
  if (done->exists()) {
    if (!Equal(done->bytes(), DoneBytes(*record_))) {
      attempt.error = Bad();
      return attempt;
    }
    const auto observed = owner_->Observe(*done);
    attempt.error = observed.error;
    attempt.done_durable = observed.durable;
    attempt.historically_complete = true;
    return attempt;  // Later ordinary profile changes must never be replayed.
  }
  std::vector<ProfileGpdSnapshotLoad> current(record_->files.size());
  // Preflight both members before any target mutation, avoiding a known
  // second-file conflict needlessly publishing the first member.
  for (size_t i = 0; i != record_->files.size(); ++i) {
    const auto& f = record_->files[i];
    auto& out = attempt.files[i];
    current[i] = ProfileGpdSnapshotStore::Load(
        {record_->binding.xuid, record_->binding.source_generation, f.title},
        view_);
    out.error = current[i].error;
    if (!out.error && current[i].token->relative() != f.leaf &&
        !(f.action == GpdIntentAction::kDelete && !current[i].token->exists() &&
          SameLeaf(current[i].token->relative(), f.title))) {
      // A deleted case-folded leaf has no remaining physical spelling. Its
      // canonical missing slot is still the same exact journaled title slot.
      out.error = Conflict();
    }
    if (!out.error) {
      const auto& token = current[i].token;
      if ((f.action == GpdIntentAction::kDelete && !token->exists()) ||
          (f.action != GpdIntentAction::kDelete && token->exists() &&
           Equal(token->bytes(), f.intended))) {
        out.state = GpdIntentFileReceipt::State::kIntended;
      } else if ((f.action == GpdIntentAction::kCreate && !token->exists()) ||
                 ((f.action == GpdIntentAction::kReplace ||
                   f.action == GpdIntentAction::kDelete) &&
                  token->exists() && Equal(token->bytes(), f.before) &&
                  (recovered_ || token->info().filesystem_id ==
                                     f.before_info.filesystem_id) &&
                  token->info().file_id == f.before_info.file_id)) {
        out.state = GpdIntentFileReceipt::State::kBefore;
      } else {
        out.error = Conflict();
      }
    }
    if (out.error) {
      out.state = GpdIntentFileReceipt::State::kConflict;
      if (!attempt.error) {
        attempt.error = out.error;
      }
    }
  }
  if (attempt.error) {
    return attempt;
  }
  for (size_t i = 0; i != record_->files.size(); ++i) {
    auto& out = attempt.files[i];
    if (out.state == GpdIntentFileReceipt::State::kBefore) {
      if (record_->files[i].action == GpdIntentAction::kDelete) {
        auto deleted = ProfileGpdSnapshotStore::Delete(*recovery_, current[i]);
        out.publication = std::move(deleted.storage);
      } else {
        auto written = ProfileGpdSnapshotStore::Publish(*recovery_, current[i],
                                                 record_->files[i].intended);
        out.publication = std::move(written.storage);
      }
      if (out.publication.published) {
        published_[i] = out.publication.current;
      }
      out.error = out.publication.error;
      if (!out.error && !out.publication.durable) {
        out.error = Conflict();
      }
    } else if (published_[i]) {
      // Only an actual prior CAS receipt minted this token. A restart/read
      // token never reaches the publication retry path.
      out.retry = view_->RetrySnapshotDurability(published_[i]);
      out.error = out.retry.error;
    } else {
      // Journal-authorized reconciliation of current intended bytes/absence,
      // not a reconstructed CAS token or proof this process published them.
      out.observation = owner_->Observe(*current[i].token);
      out.error = out.observation.error;
    }
    if (out.error) {
      attempt.error = out.error;
      return attempt;
    }
  }
  attempt.all_durable_sequentially_observed = true;
  // The profile model authority must keep all mutators gated through this
  // marker boundary. Per-member CAS/observations do not lock a two-file view.
  const auto wire = DoneBytes(*record_);
  const auto write = owner_->root()->WriteNewFile(attempt.done, wire);
  attempt.error = write.error;
  if (!attempt.error && write.bytes != wire.size()) {
    attempt.error = std::make_error_code(std::errc::io_error);
  }
  if (attempt.error) {
    return attempt;
  }
  auto verified = Capture(*owner_, attempt.done, 56, attempt.error);
  if (!attempt.error && !Equal(verified->bytes(), wire)) {
    attempt.error = Conflict();
  }
  attempt.done_durable = !attempt.error;
  return attempt;
}
}  // namespace xe::filesystem
