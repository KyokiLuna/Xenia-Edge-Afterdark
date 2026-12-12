/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include "xenia/app/title_metadata_cache.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/filesystem.h"
#include "xenia/base/host_metadata_writer.h"
#include "xenia/base/platform.h"
#include "xenia/base/math.h"
#include "xenia/kernel/util/xex2_info.h"
#include "xenia/vfs/devices/stfs_xbox.h"
#include "xenia/vfs/stfs_metadata.h"

namespace xe::app::test {
namespace {
struct CatalogScratch {
  std::filesystem::path root;
  CatalogScratch() {
    std::random_device rng;
    for (unsigned i = 0; i < 16; ++i) {
      auto candidate = std::filesystem::temp_directory_path() /
                       ("xenia_variant_catalog_" + std::to_string(rng()) + "_" +
                        std::to_string(rng()));
      if (std::filesystem::create_directory(candidate)) {
        root = std::move(candidate);
        break;
      }
    }
    REQUIRE_FALSE(root.empty());
  }
  ~CatalogScratch() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
};

std::vector<uint8_t> SpaExecutable() {
  auto be = [](std::vector<uint8_t> &bytes, size_t at, uint64_t value,
               size_t count = 4) {
    for (size_t i = 0; i < count; ++i) {
      bytes[at + count - i - 1] = uint8_t(value >> (8 * i));
    }
  };
  const uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10, 0,  0,   0,
                         13,  73, 72, 68, 82, 0,  0,  0,  1,  0,   0,
                         0,   1,  8,  6,  0,  0,  0,  31, 21, 196, 137};
  std::vector<uint8_t> spa(24 + 2 * 18 + 44 + sizeof(png));
  be(spa, 0, 0x58444246);
  be(spa, 4, 0x10000);
  be(spa, 8, 2);
  be(spa, 12, 2);
  be(spa, 24, 1, 2);
  be(spa, 26, 0x58544844, 8);
  be(spa, 38, 44);
  be(spa, 42, 2, 2);
  be(spa, 44, 0x8000, 8);
  be(spa, 52, 44);
  be(spa, 56, sizeof(png));
  be(spa, 60, 0x58544844);
  be(spa, 64, 1);
  be(spa, 68, 44);
  be(spa, 72, 0x584111F7);
  be(spa, 76, 5);
  std::memcpy(spa.data() + 104, png, sizeof(png));
  std::vector<uint8_t> xex(0x400);
  be(xex, 0, 0x58455832);
  be(xex, 8, 0x400);
  be(xex, 16, 0x100);
  be(xex, 20, 3);
  be(xex, 24, XEX_HEADER_FILE_FORMAT_INFO);
  be(xex, 28, 0x40);
  be(xex, 32, XEX_HEADER_EXECUTION_INFO);
  be(xex, 36, 0x60);
  be(xex, 40, XEX_HEADER_RESOURCE_INFO);
  be(xex, 44, 0x80);
  be(xex, 0x40, 8);
  be(xex, 0x64, 0x100);
  be(xex, 0x6C, 0x584111F7);
  be(xex, 0x80, 20);
  std::memcpy(xex.data() + 0x84, "584111F7", 8);
  be(xex, 0x8C, 0x82000000);
  be(xex, 0x90, spa.size());
  be(xex, 0x104, spa.size());
  be(xex, 0x210, 0x82000000);
  xex.insert(xex.end(), spa.begin(), spa.end());
  return xex;
}

std::vector<uint8_t> Package(uint32_t mask, uint32_t media = 10,
                             bool has_spa = false, bool has_header_icon = true) {
  auto header = std::make_unique<vfs::XContentContainerHeader>();
  header->content_header.magic = vfs::XContentPackageType::kPirs;
  header->content_header.header_size = sizeof(*header);
  header->content_header.licenses[0].licensee_id = UINT64_MAX;
  header->content_header.licenses[0].license_bits = mask;
  auto &metadata = header->content_metadata;
  metadata.volume_type = vfs::XContentVolumeType::kStfs;
  metadata.metadata_version = 2;
  metadata.content_type = XContentType::kArcadeTitle;
  metadata.execution_info.title_id = 0x584111F7;
  metadata.execution_info.version_value = 0x100;
  metadata.execution_info.media_id = media;
  metadata.category = 17; // Arbitrary raw native value, never inferred.
  metadata.set_display_name(XLanguage::kEnglish, u"Physical title");
  metadata.set_title_name(u"Physical title");
  const uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10, 0,  0,   0,
                         13,  73, 72, 68, 82, 0,  0,  0,  1,  0,   0,
                         0,   1,  8,  6,  0,  0,  0,  31, 21, 196, 137};
  if (has_header_icon) {
    metadata.title_thumbnail_size = sizeof(png);
    std::memcpy(metadata.title_thumbnail, png, sizeof(png));
    metadata.title_thumbnail[sizeof(png) - 1] = uint8_t(media);
  }
  auto &volume = metadata.volume_descriptor.stfs;
  volume.descriptor_length = sizeof(volume);
  volume.flags.bits.read_only_format = 1;
  volume.file_table_block_count = 1;
  volume.set_file_table_block_number(0);
  volume.total_block_count = has_spa ? 2 : 1;
  const size_t base = xe::round_up(sizeof(*header), size_t(0x1000));
  std::vector<uint8_t> bytes(base + (has_spa ? 0x3000 : 0x2000));
  std::memcpy(bytes.data(), header.get(), sizeof(*header));
  vfs::StfsHashTable hash{};
  hash.entries[0].set_level0_next_block(0xFFFFFF);
  std::memcpy(bytes.data() + base, &hash, sizeof(hash));
  if (has_spa) {
    const auto executable = SpaExecutable();
    vfs::StfsDirectoryBlock directory{};
    auto &entry = directory.entries[0];
    std::memcpy(entry.name, "default.xex", 11);
    entry.flags.name_length = 11;
    entry.flags.contiguous = true;
    entry.set_valid_data_blocks(1);
    entry.set_allocated_data_blocks(1);
    entry.set_start_block_number(1);
    entry.directory_index = 0xFFFF;
    entry.length = uint32_t(executable.size());
    std::memcpy(bytes.data() + base + 0x1000, &directory, sizeof(directory));
    std::memcpy(bytes.data() + base + 0x2000, executable.data(),
                executable.size());
  }
  return bytes;
}

void Write(const std::filesystem::path &path,
           const std::vector<uint8_t> &bytes) {
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  REQUIRE(file.good());
}
std::string Text(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}
LibraryEntry Entry(const std::filesystem::path &a,
                   const std::filesystem::path &b) {
  LibraryEntry entry;
  entry.title_id = 0x584111F7;
  entry.version = 0x100;
  entry.name = "Custom name";
  entry.paths = {{a, true}, {b, false}};
  // Deliberately stale release-level metadata must never bleed into a variant.
  entry.content_type = XContentType::kGameDemo;
  entry.package_license_mask = 0xFFFFFFFF;
  entry.title_resources.emplace();
  entry.title_resources->raw_title_type = 0;
  return entry;
}
} // namespace

TEST_CASE("Physical metadata cache survives restart without mixing variants",
          "[title-catalog]") {
  CatalogScratch scratch;
  const auto a = scratch.root / "trial";
  const auto b = scratch.root / "full";
  const auto cache = scratch.root / "cache";
  Write(a, Package(0, 10));
  Write(b, Package(1, 20));
  const auto first_a = ReadCachedPhysicalTitle(cache, a);
  const auto first_b = ReadCachedPhysicalTitle(cache, b);
  REQUIRE(first_a);
  REQUIRE(first_b);
  REQUIRE_FALSE(first_a->from_cache);
  REQUIRE_FALSE(first_b->from_cache);
  const auto again_a = ReadCachedPhysicalTitle(cache, a);
  const auto again_b = ReadCachedPhysicalTitle(cache, b);
  REQUIRE(again_a);
  REQUIRE(again_b);
  REQUIRE(again_a->from_cache);
  REQUIRE(again_b->from_cache);
  REQUIRE(again_a->info.package_license_mask == 0);
  REQUIRE(again_b->info.package_license_mask == 1);
  REQUIRE(again_a->info.media_id == 10);
  REQUIRE(again_b->info.media_id == 20);
  REQUIRE(again_a->icon_path != again_b->icon_path);
  REQUIRE(xe::filesystem::ReadAllBytes(again_a->icon_path) ==
          again_a->info.icon);
  REQUIRE(xe::filesystem::ReadAllBytes(again_b->icon_path) ==
          again_b->info.icon);

  auto entry = Entry(a, b);
  std::vector<TitleCatalogVariant> variants{
      ResolveCatalogVariant(entry, entry.paths[0], &*again_a, 0),
      ResolveCatalogVariant(entry, entry.paths[1], &*again_b, 0)};
  REQUIRE(variants[0].presentation.kind == vfs::TitleSemanticKind::kGame);
  REQUIRE(variants[0].presentation.entitlement ==
          vfs::TitleEntitlement::kTrial);
  REQUIRE(variants[1].presentation.entitlement == vfs::TitleEntitlement::kFull);
  REQUIRE(variants[0].content_type == XContentType::kArcadeTitle);
  REQUIRE(variants[0].native_category == 17);
  REQUIRE(PreferredCatalogVariants(variants) == std::vector<size_t>{1});
  const auto manifest = again_a->icon_path.parent_path() / "metadata.toml";
  const auto intrinsic = Text(manifest);
  variants[0] = ResolveCatalogVariant(entry, entry.paths[0], &*again_a, 1);
  REQUIRE(variants[0].presentation.entitlement == vfs::TitleEntitlement::kFull);
  REQUIRE(PreferredCatalogVariants(variants) == std::vector<size_t>{0});
  REQUIRE(Text(manifest) == intrinsic);
  REQUIRE(intrinsic.find("effective_license_mask") == std::string::npos);
  REQUIRE(intrinsic.find("family_id") == std::string::npos);
  const auto foreign =
      ResolveCatalogVariant(entry, entry.paths[1], &*again_a, 1);
  REQUIRE_FALSE(foreign.metadata_valid);
  REQUIRE(foreign.icon_path.empty());
  REQUIRE(foreign.presentation.kind == vfs::TitleSemanticKind::kUnknown);
}

TEST_CASE("Catalog entitlements grant only unconditional package license bits",
          "[title-catalog][entitlement]") {
  CatalogScratch scratch;
  const auto cache = scratch.root / "cache";
  const auto restricted = scratch.root / "profile-licensed";
  const auto unrestricted = scratch.root / "wildcard-licensed";
  const auto demo = scratch.root / "standalone-demo";

  auto restricted_bytes = Package(1, 10);
  auto* restricted_header =
      reinterpret_cast<vfs::XContentContainerHeader*>(restricted_bytes.data());
  restricted_header->content_header.licenses[0].licensee_id = 0x0009000000000001ull;
  Write(restricted, restricted_bytes);

  auto wildcard_bytes = Package(1, 20);
  auto* wildcard_header =
      reinterpret_cast<vfs::XContentContainerHeader*>(wildcard_bytes.data());
  auto& limited = wildcard_header->content_header.licenses[1];
  limited.licensee_id = 0x0009000000000001ull;
  limited.license_bits = 4;
  Write(unrestricted, wildcard_bytes);

  auto demo_bytes = Package(1, 30);
  auto* demo_header =
      reinterpret_cast<vfs::XContentContainerHeader*>(demo_bytes.data());
  demo_header->content_metadata.content_type = XContentType::kGameDemo;
  Write(demo, demo_bytes);
  auto entry = Entry(restricted, unrestricted);
  const auto a = ReadCachedPhysicalTitle(cache, restricted);
  const auto b = ReadCachedPhysicalTitle(cache, unrestricted);
  const auto c = ReadCachedPhysicalTitle(cache, demo);
  REQUIRE(a);
  REQUIRE(b);
  REQUIRE(c);
  REQUIRE(a->info.package_license_mask == 1);
  REQUIRE(a->info.unrestricted_package_license_mask == 0);
  REQUIRE(b->info.package_license_mask == 5);
  REQUIRE(b->info.unrestricted_package_license_mask == 1);

  auto limited_title = ResolveCatalogVariant(entry, entry.paths[0], &*a, 0);
  REQUIRE(limited_title.presentation.entitlement == vfs::TitleEntitlement::kTrial);
  REQUIRE(limited_title.presentation.effective_license_mask == 0);
  limited_title = ResolveCatalogVariant(entry, entry.paths[0], &*a, 1);
  REQUIRE(limited_title.presentation.entitlement == vfs::TitleEntitlement::kFull);
  REQUIRE(limited_title.presentation.effective_license_mask == 1);

  const auto wildcard_title = ResolveCatalogVariant(entry, entry.paths[1], &*b, 0);
  REQUIRE(wildcard_title.presentation.entitlement == vfs::TitleEntitlement::kFull);
  REQUIRE(wildcard_title.presentation.effective_license_mask == 1);
  const auto non_purchase = ResolveCatalogVariant(entry, entry.paths[0], &*a, 4);
  REQUIRE(non_purchase.presentation.entitlement == vfs::TitleEntitlement::kTrial);
  REQUIRE(non_purchase.presentation.effective_license_mask == 4);

  const auto demo_entry = Entry(demo, restricted);
  const auto physical_demo = ResolveCatalogVariant(demo_entry, demo_entry.paths[0], &*c, 1);
  REQUIRE(physical_demo.content_type == XContentType::kGameDemo);
  REQUIRE(physical_demo.presentation.entitlement == vfs::TitleEntitlement::kTrial);
  const auto restored = ReadCachedPhysicalTitle(cache, unrestricted);
  REQUIRE(restored);
  REQUIRE(restored->from_cache);
  REQUIRE(restored->info.package_license_mask == 5);
  REQUIRE(restored->info.unrestricted_package_license_mask == 1);
  REQUIRE(xe::filesystem::ReadAllBytes(restricted) == restricted_bytes);
  REQUIRE(xe::filesystem::ReadAllBytes(unrestricted) == wildcard_bytes);
  REQUIRE(xe::filesystem::ReadAllBytes(demo) == demo_bytes);
}

TEST_CASE("Persistent variant art preserves distinct package and SPA images",
          "[title-catalog]") {
  CatalogScratch scratch;
  const auto path = scratch.root / "with-spa";
  const auto cache = scratch.root / "cache";
  Write(path, Package(1, 10, true));
  const auto first = ReadCachedPhysicalTitle(cache, path);
  REQUIRE(first);
  REQUIRE(first->info.title_resources);
  REQUIRE(first->info.title_resources->raw_title_type == 5);
  REQUIRE_FALSE(first->info.title_resources->icon_png.empty());
  REQUIRE(first->info.title_resources->icon_png != first->info.icon);
  const auto again = ReadCachedPhysicalTitle(cache, path);
  REQUIRE(again);
  REQUIRE(again->from_cache);
  REQUIRE(again->info.title_resources);
  REQUIRE(again->info.icon == first->info.icon);
  REQUIRE(again->info.title_resources->icon_png ==
          first->info.title_resources->icon_png);
  const auto variant = ResolveCatalogVariant(
      Entry(path, path), LibraryPath{path, true}, &*again, 0);
  REQUIRE(variant.presentation.kind == vfs::TitleSemanticKind::kApplication);
  REQUIRE(variant.presentation.entitlement == vfs::TitleEntitlement::kUnknown);
  REQUIRE(variant.native_category == 17); // Raw field, not derived from SPA5.
}

TEST_CASE("Only the container reader supplies a native category",
          "[title-catalog][embedded_artwork]") {
  CatalogScratch scratch;
  const auto executable = scratch.root / "default.xex";
  const auto installed_disc = scratch.root / "installed-disc";
  Write(executable, SpaExecutable());
  auto payload = Package(1);
  auto& metadata = reinterpret_cast<vfs::XContentContainerHeader*>(payload.data())
                       ->content_metadata;
  metadata.volume_type = vfs::XContentVolumeType::kSvod;
  metadata.content_type = XContentType::kXbox360Title;
  metadata.category = 0;
  Write(installed_disc, payload);
  const auto disc = ReadGameFileInfo(installed_disc, false);
  const auto loose = ReadGameFileInfo(executable, false);
  REQUIRE(disc);
  REQUIRE(loose);
  CHECK(disc->content_type == loose->content_type);
  CHECK(loose->content_type == XContentType::kXbox360Title);
  CHECK(disc->native_category == 0);
  CHECK_FALSE(loose->native_category);
}

TEST_CASE("A title icon from embedded SPA remains bound to its physical variant",
          "[title-catalog][embedded_artwork]") {
  CatalogScratch scratch;
  const auto path = scratch.root / "without-header-thumbnail";
  const auto other = scratch.root / "other-release";
  const auto cache = scratch.root / "cache";
  Write(path, Package(1, 10, true, false));
  Write(other, Package(1, 20));
  const auto first = ReadCachedPhysicalTitle(cache, path);
  REQUIRE(first);
  REQUIRE(first->embedded_artwork);
  REQUIRE(first->info.title_resources);
  CHECK(*first->embedded_artwork == first->info.title_resources->icon_png);
  const auto resumed = ReadCachedPhysicalTitle(cache, path);
  REQUIRE(resumed);
  REQUIRE(resumed->from_cache);
  REQUIRE(resumed->embedded_artwork);
  CHECK(*resumed->embedded_artwork == *first->embedded_artwork);
  const auto entry = Entry(path, other);
  const auto selected = ResolveCatalogVariant(
      entry, LibraryPath{path, true}, &*resumed, 0);
  REQUIRE(selected.embedded_artwork == resumed->embedded_artwork);
  CHECK_FALSE(ResolveCatalogVariant(entry, LibraryPath{other, true}, &*resumed,
                                    0).embedded_artwork);
  REQUIRE_FALSE(resumed->icon_path.empty());
  std::ofstream(resumed->icon_path) << "replacement";
  CHECK(*selected.embedded_artwork == *first->embedded_artwork);
  CHECK(xe::filesystem::ReadAllBytes(path) == Package(1, 10, true, false));
}

TEST_CASE("Corrupt or displaced persistent metadata is a cache miss",
          "[title-catalog]") {
  CatalogScratch scratch;
  const auto a = scratch.root / "a";
  const auto b = scratch.root / "b";
  const auto cache = scratch.root / "cache";
  Write(a, Package(0, 10));
  Write(b, Package(1, 20));
  const auto ma = ReadCachedPhysicalTitle(cache, a);
  const auto mb = ReadCachedPhysicalTitle(cache, b);
  REQUIRE(ma);
  REQUIRE(mb);
  const auto a_manifest = ma->icon_path.parent_path() / "metadata.toml";
  const auto b_manifest = mb->icon_path.parent_path() / "metadata.toml";
  SECTION("Wrong source fingerprint cannot cross cache slots") {
    REQUIRE(std::filesystem::copy_file(
        a_manifest, b_manifest,
        std::filesystem::copy_options::overwrite_existing));
    const auto restored = ReadCachedPhysicalTitle(cache, b);
    REQUIRE(restored);
    REQUIRE_FALSE(restored->from_cache);
    REQUIRE(restored->info.media_id == 20);
    REQUIRE(restored->info.package_license_mask == 1);
  }
  SECTION("Corrupt numeric payload cannot replace physical entitlement") {
    auto manifest = toml::parse_file(xe::path_to_utf8(a_manifest));
    manifest["metadata"].as_table()->insert_or_assign("package_license_mask",
                                                      1);
    std::ofstream(a_manifest) << manifest;
    const auto restored = ReadCachedPhysicalTitle(cache, a);
    REQUIRE(restored);
    REQUIRE_FALSE(restored->from_cache);
    REQUIRE(restored->info.package_license_mask == 0);
  }
  SECTION("Truncated cached art is not published") {
    std::ofstream(ma->icon_path) << "broken";
    const auto restored = ReadCachedPhysicalTitle(cache, a);
    REQUIRE(restored);
    REQUIRE_FALSE(restored->from_cache);
    REQUIRE(xe::filesystem::ReadAllBytes(restored->icon_path) ==
            restored->info.icon);
  }
}

TEST_CASE("Fingerprints invalidate changed same-size input and companion files",
          "[title-catalog]") {
  CatalogScratch scratch;
  const auto source = scratch.root / "package";
  const auto cache = scratch.root / "cache";
  Write(source, Package(0));
  const auto first = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(first);
  const auto old_time = std::filesystem::last_write_time(source);
  Write(source, Package(1));
  std::filesystem::last_write_time(source, old_time);
  const auto changed = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(changed);
  REQUIRE_FALSE(changed->from_cache);
  REQUIRE(changed->fingerprint.value != first->fingerprint.value);
  REQUIRE(changed->info.package_license_mask == 1);
  REQUIRE(changed->icon_path != first->icon_path);
  Write(source, Package(3));
  std::filesystem::last_write_time(source, old_time);
  REQUIRE(ReadCachedPhysicalTitle(cache, source));
  size_t icons = 0;
  for (const auto &file :
       std::filesystem::directory_iterator(first->icon_path.parent_path())) {
    icons += file.path().extension() == ".png";
  }
  // No exact retirement/ownership record exists for arbitrary prior names.
  // Keep all three observed generations instead of deleting files by suffix.
  REQUIRE(icons == 3);
  REQUIRE(xe::filesystem::ReadAllBytes(first->icon_path) == first->info.icon);
  const auto data = scratch.root / "package.data";
  REQUIRE(std::filesystem::create_directory(data));
  const auto fragment = data / "Data0000";
  Write(fragment, {1, 2, 3});
  const auto with_data = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(with_data);
  REQUIRE(with_data->fingerprint.files.size() == 2);
  const auto fragment_time = std::filesystem::last_write_time(fragment);
  Write(fragment, {3, 2, 1});
  std::filesystem::last_write_time(fragment, fragment_time);
  const auto changed_data = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(changed_data);
  REQUIRE_FALSE(changed_data->from_cache);
  REQUIRE(changed_data->fingerprint.value != with_data->fingerprint.value);
  REQUIRE(std::filesystem::remove(source));
  REQUIRE_FALSE(ReadCachedPhysicalTitle(cache, source));
}

TEST_CASE("A changed symlink target cannot reuse another physical variant",
          "[title-catalog]") {
  CatalogScratch scratch;
  const auto a = scratch.root / "a", b = scratch.root / "b";
  const auto alias = scratch.root / "alias";
  Write(a, Package(0, 10));
  Write(b, Package(1, 20));
  std::error_code ec;
  std::filesystem::create_symlink(a, alias, ec);
  if (ec) {
    WARN("Host does not permit symlink fixtures");
    return;
  }
  const auto first = ReadCachedPhysicalTitle(scratch.root / "cache", alias);
  REQUIRE(first);
  REQUIRE(std::filesystem::remove(alias));
  std::filesystem::create_symlink(b, alias);
  const auto second = ReadCachedPhysicalTitle(scratch.root / "cache", alias);
  REQUIRE(second);
  REQUIRE_FALSE(second->from_cache);
  REQUIRE(second->info.media_id == 20);
  REQUIRE(second->fingerprint.files[0].physical_path ==
          std::filesystem::canonical(b));
}

TEST_CASE("Native change identity invalidates edits beyond sampled headers",
          "[title-catalog]") {
  CatalogScratch scratch;
  auto executable = SpaExecutable();
  const std::vector<uint8_t> spa(executable.begin() + 0x400, executable.end());
  executable.resize(0x20000);
  executable[8] = 0;
  executable[9] = 2;
  executable[10] = executable[11] = 0;
  executable.insert(executable.end(), spa.begin(), spa.end());
  const auto source = scratch.root / "large-header.xex";
  const auto cache = scratch.root / "cache";
  Write(source, executable);
  const auto first = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(first);
  REQUIRE(first->info.title_resources);
  REQUIRE(first->info.title_resources->raw_title_type == 5);
  if (!first->fingerprint.files[0].native_identity) {
    SUCCEED("Portable cache sampling does not claim full-byte identity");
    return;
  }
  const auto old_time = std::filesystem::last_write_time(source);
  executable[0x20000 + 79] = 1; // SPA TitleType beyond first64KiB.
  bool replaced = false;
  SECTION("In-place edit with restored modification time") {
    Write(source, executable);
    std::filesystem::last_write_time(source, old_time);
  }
  SECTION(
      "Replacement with matching size, sampled header and modification time") {
    replaced = true;
    const auto replacement = scratch.root / "replacement";
    Write(replacement, executable);
    std::filesystem::last_write_time(replacement, old_time);
    std::filesystem::rename(replacement, source);
  }
  const auto second = ReadCachedPhysicalTitle(cache, source);
  REQUIRE(second);
  REQUIRE_FALSE(second->from_cache);
  REQUIRE(second->info.title_resources);
  REQUIRE(second->info.title_resources->raw_title_type == 1);
  const auto &a = first->fingerprint.files[0];
  const auto &b = second->fingerprint.files[0];
  REQUIRE(a.size == b.size);
  REQUIRE(a.mtime == b.mtime);
  REQUIRE(a.header_hash == b.header_hash);
  REQUIRE_FALSE(a == b);
  if (replaced) {
    REQUIRE(a.inode != b.inode);
  }
  const auto old = ResolveCatalogVariant(Entry(source, source),
                                         LibraryPath{source, true}, &*first, 0);
  REQUIRE_FALSE(CatalogVariantMatchesPhysicalFile(old, source));
}

TEST_CASE("Only verified families group distinct title identities",
          "[title-catalog]") {
  TitleCatalogVariant trial, full;
  trial.title_id = 0x584111F7;
  full.title_id = 0x4D530A81;
  trial.name = full.name = "same display name";
  trial.path = "digital";
  full.path = "disc";
  trial.presentation.kind = full.presentation.kind =
      vfs::TitleSemanticKind::kGame;
  trial.available = full.available = true;
  trial.metadata_valid = full.metadata_valid = true;
  trial.presentation.entitlement = vfs::TitleEntitlement::kTrial;
  full.presentation.entitlement = vfs::TitleEntitlement::kFull;
  trial.family_id = full.family_id = 0x4D530A81;
  std::vector<TitleCatalogVariant> variants{trial, full};
  REQUIRE(PreferredCatalogVariants(variants).size() == 2);
  variants[0].verified_family = variants[1].verified_family = true;
  REQUIRE(PreferredCatalogVariants(variants) == std::vector<size_t>{1});
  REQUIRE(variants[1].title_id == 0x4D530A81);
  REQUIRE(variants[1].path == "disc");
  variants[0].title_id = variants[1].title_id = 0x584E07D2;
  REQUIRE(PreferredCatalogVariants(variants).size() == 2);
  variants[0].title_id = variants[1].title_id = 0;
  REQUIRE(PreferredCatalogVariants(variants).size() == 2);
}

TEST_CASE("Native catalog names round-trip exact variants within the ABI field",
          "[title-catalog]") {
  TitleCatalogVariant variant;
  variant.title_id = 0x584111F7;
  variant.version = 0xFFFFFFFF;
  variant.variant_id = 0xFEDCBA9876543210;
  const auto name = CatalogVariantFileName(variant);
  REQUIRE(name.size() == 36);
  REQUIRE(name.size() <= 42);
  const auto parsed = ParseCatalogVariantFileName(name);
  REQUIRE(parsed);
  REQUIRE(parsed->title_id == variant.title_id);
  REQUIRE(parsed->version == variant.version);
  REQUIRE(parsed->variant_id == variant.variant_id);
  const auto legacy = ParseCatalogVariantFileName(name.substr(0, 20));
  REQUIRE(legacy);
  REQUIRE_FALSE(legacy->variant_id);
  auto collision = variant;
  collision.path = "another-file";
  std::vector<TitleCatalogVariant> variants{variant, collision};
  REQUIRE_FALSE(UniqueCatalogVariantIndex(variants, *parsed));
  variants[1].variant_id ^= 1;
  REQUIRE(UniqueCatalogVariantIndex(variants, *parsed) == 0);
  REQUIRE_FALSE(UniqueCatalogVariantIndex(variants, *legacy));
  REQUIRE_FALSE(ParseCatalogVariantFileName(""));
  REQUIRE_FALSE(ParseCatalogVariantFileName(name + "extra"));
  auto bad = name;
  bad.back() = 'G';
  REQUIRE_FALSE(ParseCatalogVariantFileName(bad));
}

TEST_CASE("STFS display reads bound strings and preserve raw numeric metadata",
          "[title-catalog]") {
  CatalogScratch scratch;
  auto bytes = Package(1);
  auto *header = reinterpret_cast<vfs::XContentContainerHeader *>(bytes.data());
  auto &display = header->content_metadata;
  for (auto &name : display.display_name_raw.uint) {
    std::fill(std::begin(name), std::end(name), uint16_t('d'));
  }
  display.description_raw.uint[0][0] = 0xD800;
  for (auto &value : display.title_name_raw.uint) {
    value = uint16_t('t');
  }
  const auto path = scratch.root / "unterminated";
  Write(path, bytes);
  const auto metadata =
      vfs::ExtractStfsMetadata(path, XLanguage::kEnglish, false);
  REQUIRE(metadata);
  REQUIRE(metadata->display_name == std::string(127, 'd'));
  REQUIRE(metadata->title_name == std::string(63, 't'));
  REQUIRE(metadata->description == "\xEF\xBF\xBD");
  REQUIRE(metadata->title_id == 0x584111F7);
  REQUIRE(metadata->version == 0x100);
  REQUIRE(metadata->native_category == 17);
  REQUIRE(metadata->package_license_mask == 1);
  REQUIRE(xe::filesystem::ReadAllBytes(path) == bytes);
}

TEST_CASE("Native package category identifies installed apps without SPA",
          "[title-catalog]") {
  uint32_t title_id = 0, media_id = 0;
  SECTION("Twitch package identity") {
    title_id = 0x334A07D1;
    media_id = 0x176CD276;
  }
  SECTION("YouTube package identity") {
    title_id = 0x423607D1;
    media_id = 0x1FDD7045;
  }
  CatalogScratch scratch;
  const auto path = scratch.root / "content";
  auto bytes = Package(0, media_id);
  auto* header = reinterpret_cast<vfs::XContentContainerHeader*>(bytes.data());
  header->content_metadata.content_type = XContentType::kXbox360Title;
  header->content_metadata.category = 5;
  header->content_metadata.execution_info.title_id = title_id;
  Write(path, bytes);
  const auto metadata = ReadCachedPhysicalTitle(scratch.root / "cache", path);
  REQUIRE(metadata);
  REQUIRE(metadata->info.title_resources_status ==
          vfs::TitleResourcesStatus::kAbsent);
  REQUIRE_FALSE(metadata->info.title_resources);
  auto entry = Entry(path, path);
  entry.title_id = title_id;
  entry.name = "Unrelated custom display name";
  entry.content_type =
      XContentType::kGameDemo;  // Stale UI metadata is not input.
  const auto resolved =
      ResolveCatalogVariant(entry, entry.paths[0], &*metadata, 1);
  REQUIRE(resolved.metadata_valid);
  CHECK(resolved.presentation.kind == vfs::TitleSemanticKind::kApplication);
  CHECK(resolved.presentation.entitlement == vfs::TitleEntitlement::kUnknown);
  CHECK(resolved.presentation.effective_license_mask == 1);
  CHECK(resolved.native_category == 5);
  CHECK(resolved.content_type == XContentType::kXbox360Title);
  CHECK(resolved.title_id == title_id);
  CHECK(resolved.media_id == media_id);
  CHECK(resolved.version == 0x100);
  CHECK(resolved.path == path);
  CHECK(resolved.name == entry.name);
  CHECK_FALSE(resolved.icon_path.empty());
  CHECK(xe::filesystem::ReadAllBytes(resolved.icon_path) ==
        metadata->info.icon);
  const auto cached = ReadCachedPhysicalTitle(scratch.root / "cache", path);
  REQUIRE(cached);
  REQUIRE(cached->from_cache);
  CHECK(ResolveCatalogVariant(entry, entry.paths[0], &*cached, 0)
            .presentation.kind == vfs::TitleSemanticKind::kApplication);
  CHECK(xe::filesystem::ReadAllBytes(path) == bytes);
}

TEST_CASE("Native app category is scoped to its physical type and authority",
          "[title-catalog]") {
  XContentType physical_type = XContentType::kXbox360Title;
  uint32_t category = 0;
  bool invalid_spa = false;
  auto expected = vfs::TitleSemanticKind::kGame;
  SECTION("zero category stays a game") {}
  SECTION("nonzero is a predicate not an invented category enum") {
    category = 1;
    expected = vfs::TitleSemanticKind::kApplication;
  }
  SECTION("installed disc 4000 is distinct from package 7000") {
    physical_type = XContentType::kInstalledGame;
    category = 5;
  }
  SECTION("Arcade retains its trial full license semantics") {
    physical_type = XContentType::kArcadeTitle;
    category = 5;
  }
  SECTION("real category survives failed optional SPA decode") {
    category = 5;
    invalid_spa = true;
    expected = vfs::TitleSemanticKind::kApplication;
  }
  SECTION("invalid SPA without app category remains unknown") {
    invalid_spa = true;
    expected = vfs::TitleSemanticKind::kUnknown;
  }
  CatalogScratch scratch;
  const auto path = scratch.root / "content";
  auto bytes = Package(0, 10, invalid_spa);
  auto* header = reinterpret_cast<vfs::XContentContainerHeader*>(bytes.data());
  header->content_metadata.content_type = physical_type;
  header->content_metadata.category = category;
  if (invalid_spa) {
    const auto base = xe::round_up(sizeof(*header), size_t(0x1000));
    bytes[base + 0x2000] =
        0;  // Actual malformed nested executable, not a mock.
  }
  Write(path, bytes);
  const auto metadata = ReadCachedPhysicalTitle(scratch.root / "cache", path);
  REQUIRE(metadata);
  CHECK(metadata->info.title_resources_status ==
        (invalid_spa ? vfs::TitleResourcesStatus::kInvalid
                     : vfs::TitleResourcesStatus::kAbsent));
  const auto entry = Entry(path, path);
  const auto trial =
      ResolveCatalogVariant(entry, entry.paths[0], &*metadata, 0);
  const auto full = ResolveCatalogVariant(entry, entry.paths[0], &*metadata, 1);
  REQUIRE(trial.metadata_valid);
  CHECK(trial.presentation.kind == expected);
  CHECK(full.presentation.kind == expected);
  CHECK(trial.native_category == category);
  CHECK(full.content_type == physical_type);
  CHECK(full.title_id == entry.title_id);
  CHECK(full.media_id == 10);
  CHECK(full.path == path);
  if (physical_type == XContentType::kArcadeTitle) {
    CHECK(trial.presentation.entitlement == vfs::TitleEntitlement::kTrial);
    CHECK(full.presentation.entitlement == vfs::TitleEntitlement::kFull);
  } else if (expected == vfs::TitleSemanticKind::kApplication) {
    CHECK(full.presentation.entitlement == vfs::TitleEntitlement::kUnknown);
  }
  CHECK(xe::filesystem::ReadAllBytes(path) == bytes);
}


#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
namespace {
std::vector<uint8_t> ReleasePackage(uint32_t version,uint32_t media) {
  auto bytes=Package(0,media);
  auto* header=reinterpret_cast<vfs::XContentContainerHeader*>(bytes.data());
  header->content_metadata.execution_info.version_value=version;
  return bytes;
}
void SeedLegacy(const std::filesystem::path& root,
                std::vector<LibraryPath> paths) {
  GameLibrary seed(root);LibraryEntry legacy;
  legacy.title_id=0x584111F7;legacy.name="Legacy original";
  legacy.paths=std::move(paths);
  REQUIRE(seed.Upsert(legacy));
  const auto title=root/"584111F7";
  std::filesystem::rename(title/VersionToString(0)/"game.toml",title/"game.toml");
}
}
TEST_CASE("Library migration retries missing parts while preserving canonical edits and originals",
          "[title-catalog][host_metadata][library_migration]") {
  CatalogScratch scratch;const auto root=scratch.root/"library";
  const auto a=scratch.root/"a";const auto b=scratch.root/"b";
  Write(a,ReleasePackage(0x100,10));Write(b,ReleasePackage(0x200,20));
  SeedLegacy(root,{{a,true},{b,false}});
  const auto legacy=root/"584111F7"/"game.toml";
  const auto original=Text(legacy);
  const auto title=root/"584111F7";
  {GameLibrary current(root);LibraryEntry edited;edited.title_id=0x584111F7;
   edited.version=0x100;edited.name="User-edited canonical";edited.paths={{a,true}};
   REQUIRE(current.Upsert(edited));}
  const auto canonical_a=title/VersionToString(0x100)/"game.toml";
  const auto edited_bytes=Text(canonical_a);
  const auto blocked=title/VersionToString(0x200);std::filesystem::create_directory(blocked);
  Write(blocked/"game.toml",{'u','n','k','n','o','w','n',0});
  const auto unknown=xe::filesystem::ReadAllBytes(blocked/"game.toml");
  {GameLibrary partial(root);partial.Load();
   REQUIRE(partial.Find({0x584111F7,0x100}));
   REQUIRE(partial.Find({0x584111F7,0x100})->name=="User-edited canonical");
   REQUIRE_FALSE(partial.Find({0x584111F7,0x200}));
   REQUIRE(xe::filesystem::ReadAllBytes(blocked/"game.toml")==unknown);
   REQUIRE(Text(legacy)==original);REQUIRE(Text(canonical_a)==edited_bytes);}
  // A real owner repairs its own test fixture; production never deletes or
  // adopts this unknown canonical record. The next Load must resume the gap.
  std::filesystem::rename(blocked/"game.toml",blocked/"preserved-unknown.bin");
  {GameLibrary resumed(root);resumed.Load();
   const auto* release=resumed.Find({0x584111F7,0x200});REQUIRE(release);
   REQUIRE_FALSE(release->transient_legacy);
   REQUIRE(release->paths.size()==1);REQUIRE(release->paths[0].path==b);
   REQUIRE(Text(canonical_a)==edited_bytes);REQUIRE(Text(legacy)==original);
   REQUIRE(xe::filesystem::ReadAllBytes(blocked/"preserved-unknown.bin")==unknown);}
}
TEST_CASE("Library migration keeps transient originals across real publication failure and restart",
          "[title-catalog][host_metadata][library_migration]") {
  CatalogScratch scratch;const auto root=scratch.root/"library";
  const auto a=scratch.root/"a";const auto b=scratch.root/"b";
  Write(a,ReleasePackage(0x100,10));Write(b,ReleasePackage(0x200,20));
  SeedLegacy(root,{{a,true},{b,false}});
  {GameLibrary current(root);LibraryEntry kept;kept.title_id=0x584111F7;
   kept.version=0x100;kept.name="Already published";kept.paths={{a,true}};
   REQUIRE(current.Upsert(kept));}
  const auto title=root/"584111F7";
  const auto original=Text(title/"game.toml");
  const auto blocked=title/VersionToString(0x200);std::filesystem::create_directory(blocked);
  struct Restore {
    std::filesystem::path path;
    ~Restore(){std::error_code error;std::filesystem::permissions(path,
        std::filesystem::perms::owner_all,std::filesystem::perm_options::add,error);}
  } restore{blocked};
  std::filesystem::permissions(blocked,std::filesystem::perms::owner_read|
      std::filesystem::perms::owner_exec,std::filesystem::perm_options::replace);
  {GameLibrary failed(root);failed.Load();
   const auto* release=failed.Find({0x584111F7,0x200});REQUIRE(release);
   if(!release->transient_legacy){
     WARN("OS privilege bypasses mode-bit write refusal; persistence path still exercised");
     return;
   }
   REQUIRE_FALSE(std::filesystem::exists(blocked/"game.toml"));
   REQUIRE(Text(title/"game.toml")==original);}
  std::filesystem::permissions(blocked,std::filesystem::perms::owner_all,
      std::filesystem::perm_options::add);
  {GameLibrary retry(root);retry.Load();
   const auto* release=retry.Find({0x584111F7,0x200});REQUIRE(release);
   REQUIRE_FALSE(release->transient_legacy);
   REQUIRE(retry.Find({0x584111F7,0x100})->name=="Already published");
   REQUIRE(Text(title/"game.toml")==original);}
}

TEST_CASE("Library removal retains unreadable legacy paths without later version resurrection",
          "[title-catalog][host_metadata][library_migration]") {
  CatalogScratch scratch;const auto root=scratch.root/"library";
  const auto later=scratch.root/"later";const auto unrelated=scratch.root/"unrelated";
  SeedLegacy(root,{{later,true}});
  const auto legacy=root/"584111F7"/"game.toml";const auto original=Text(legacy);
  {GameLibrary library(root);library.Load();
   const auto* fallback=library.Find({0x584111F7,0});REQUIRE(fallback);
   REQUIRE(fallback->transient_legacy);
   REQUIRE(library.Remove({0x584111F7,0}));REQUIRE(library.entries().empty());}
  Write(later,ReleasePackage(0x200,20));Write(unrelated,ReleasePackage(0x300,30));
  {GameLibrary library(root);library.Load();
   REQUIRE_FALSE(library.FindByPath(0x584111F7,later));
   REQUIRE(library.AddDisc(0x584111F7,"Other actual release",unrelated));}
  {GameLibrary library(root);library.Load();
   REQUIRE_FALSE(library.FindByPath(0x584111F7,later));
   REQUIRE(library.Find({0x584111F7,0x300}));
   // Explicit user re-add publishes a real new canonical record. Its physical
   // release does not inherit the old transient version0 or stale name.
   REQUIRE(library.AddDisc(0x584111F7,"Explicit re-add",later));}
  {GameLibrary library(root);library.Load();
   REQUIRE(library.Find({0x584111F7,0x200}));
   REQUIRE(library.Find({0x584111F7,0x300}));
   REQUIRE_FALSE(library.Find({0x584111F7,0}));
   REQUIRE(Text(legacy)==original);}
}
TEST_CASE("Library remove and re-add preserve original artwork and unknown folder content",
          "[title-catalog][host_metadata][library_migration]") {
  CatalogScratch scratch;const auto root=scratch.root/"library";
  GameLibrary library(root);LibraryEntry entry;
  entry.title_id=0x584111F7;entry.version=0x100;entry.name="Original";
  entry.paths={{scratch.root/"offline",true}};
  REQUIRE(library.Upsert(entry));const std::vector<uint8_t> art{1,2,3,4};
  REQUIRE(library.SetIcon(entry.key(),art));
  const auto folder=library.IconPath(entry.key()).parent_path();
  Write(folder/"unknown.user",{9,8,7});const auto before=Text(folder/"game.toml");
  REQUIRE(library.Remove(entry.key()));REQUIRE(library.entries().empty());
  REQUIRE(xe::filesystem::ReadAllBytes(folder/"icon.png")==art);
  REQUIRE(xe::filesystem::ReadAllBytes(folder/"unknown.user")==std::vector<uint8_t>{9,8,7});
  {GameLibrary reopened(root);reopened.Load();REQUIRE(reopened.entries().empty());
   entry.name="Explicit new name";REQUIRE(reopened.Upsert(entry));}
  {GameLibrary reopened(root);reopened.Load();REQUIRE(reopened.Find(entry.key()));
   REQUIRE(reopened.Find(entry.key())->name=="Explicit new name");}
  REQUIRE(Text(folder/"game.toml")!=before);
  REQUIRE(xe::filesystem::ReadAllBytes(folder/"icon.png")==art);
  REQUIRE(xe::filesystem::ReadAllBytes(folder/"unknown.user")==std::vector<uint8_t>{9,8,7});
}
TEST_CASE("Physical metadata publication failure keeps source and exact prior cache owners",
          "[title-catalog][host_metadata]") {
  CatalogScratch scratch;const auto source=scratch.root/"package";
  const auto cache=scratch.root/"cache";Write(source,Package(1));
  std::error_code error;auto writer=filesystem::HostMetadataWriter::Open(cache,error);
  REQUIRE(writer);REQUIRE_FALSE(error);
  auto first=ReadCachedPhysicalTitle(cache,source,writer);REQUIRE(first);
  REQUIRE_FALSE(first->icon_path.empty());const auto old_icon=first->icon_path;
  const auto old_bytes=xe::filesystem::ReadAllBytes(old_icon);
  const auto displaced=scratch.root/"preserved-old-cache";
  std::filesystem::rename(cache,displaced);std::filesystem::create_directory(cache);
  Write(source,Package(3));const auto physical=xe::filesystem::ReadAllBytes(source);
  const auto failed=ReadCachedPhysicalTitle(cache,source,writer);REQUIRE(failed);
  REQUIRE_FALSE(failed->from_cache);REQUIRE(failed->icon_path.empty());
  REQUIRE(failed->publication_owner==writer);
  REQUIRE(writer->last_result().error);
  REQUIRE(xe::filesystem::ReadAllBytes(displaced/old_icon.lexically_relative(cache))==old_bytes);
  REQUIRE(xe::filesystem::ReadAllBytes(source)==physical);
  auto fresh=filesystem::HostMetadataWriter::Open(cache,error);REQUIRE_FALSE(error);
  const auto retried=ReadCachedPhysicalTitle(cache,source,fresh);REQUIRE(retried);
  REQUIRE_FALSE(retried->icon_path.empty());
  REQUIRE(xe::filesystem::ReadAllBytes(retried->icon_path)==retried->info.icon);
  REQUIRE(xe::filesystem::ReadAllBytes(source)==physical);
}
TEST_CASE("Library model mutations retain observed canonical and removal snapshots",
          "[title-catalog][host_metadata][library_migration]") {
  CatalogScratch scratch;const auto root=scratch.root/"library";
  LibraryEntry entry;entry.title_id=0x584111F7;entry.version=0x100;
  entry.name="Originally loaded";entry.paths={{scratch.root/"offline",true}};
  {GameLibrary seed(root);REQUIRE(seed.Upsert(entry));}
  const auto file=root/"584111F7"/VersionToString(entry.version)/"game.toml";
  GameLibrary older(root),newer(root);older.Load();newer.Load();
  REQUIRE(older.Find(entry.key()));REQUIRE(newer.Find(entry.key()));
  const auto copied_older_row = *older.Find(entry.key());
  auto changed=*newer.Find(entry.key());changed.name="Newer canonical data";
  REQUIRE(newer.Upsert(changed));const auto newest=Text(file);
  REQUIRE_FALSE(older.MarkPlayed(entry.key(),time_t(123)));
  REQUIRE_FALSE(older.Remove(entry.key()));
  REQUIRE(Text(file)==newest);
  REQUIRE(older.Find(entry.key())->name=="Originally loaded");
  // An unobserved existing record also cannot be overwritten by a new model.
  GameLibrary unobserved(root);entry.name="Blind replacement";
  REQUIRE_FALSE(unobserved.Upsert(entry));REQUIRE(Text(file)==newest);
  older.Load();REQUIRE(older.MarkPlayed(entry.key(),time_t(123)));
  REQUIRE(older.Find(entry.key())->name=="Newer canonical data");
  const auto after_refresh=Text(file);
  REQUIRE_FALSE(older.Upsert(copied_older_row));
  REQUIRE(Text(file)==after_refresh); // DTO copy retained its original token.
  REQUIRE_FALSE(newer.Remove(entry.key()));
  newer.Load();REQUIRE(newer.Remove(entry.key()));const auto removed=Text(file);
  // A formerly loaded regular record cannot resurrect a newer tombstone.
  REQUIRE_FALSE(older.Upsert(*older.Find(entry.key())));REQUIRE(Text(file)==removed);
  GameLibrary readd(root),stale_readd(root);readd.Load();stale_readd.Load();
  REQUIRE(readd.entries().empty());REQUIRE(stale_readd.entries().empty());
  entry.name="Explicit observed re-add";REQUIRE(readd.Upsert(entry));
  const auto readded=Text(file);entry.name="Stale tombstone replacement";
  REQUIRE_FALSE(stale_readd.Upsert(entry));REQUIRE(Text(file)==readded);
  GameLibrary verify(root);verify.Load();REQUIRE(verify.Find(entry.key()));
  REQUIRE(verify.Find(entry.key())->name=="Explicit observed re-add");
  // Two distinct native folders claiming one logical key cannot attach the
  // first row's data to the other row's later observation.
  std::error_code error;
  const auto other_title=root/"584111f7";
  if(std::filesystem::create_directory(other_title,error)) {
    std::filesystem::create_directory(other_title/VersionToString(entry.version));
    const auto other_file=other_title/VersionToString(entry.version)/"game.toml";
    Write(other_file,xe::filesystem::ReadAllBytes(file));
    const auto one=Text(file),two=Text(other_file);
    GameLibrary ambiguous(root);ambiguous.Load();
    REQUIRE_FALSE(ambiguous.MarkPlayed(entry.key(),time_t(456)));
    REQUIRE(Text(file)==one);REQUIRE(Text(other_file)==two);
  } else {
    REQUIRE_FALSE(error); // Case-insensitive filesystem has one actual slot.
  }
}
#endif

} // namespace xe::app::test
