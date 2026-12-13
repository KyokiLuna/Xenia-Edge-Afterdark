/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2023 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "xenia/base/byte_order.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/managed_volume_authority.h"
#include "xenia/base/math.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/null_device.h"
#include "xenia/vfs/devices/stfs_xbox.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/gdfx_util.h"
#include "xenia/vfs/stfs_transfer_source.h"
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/vfs/xbe_metadata.h"
#include "xenia/vfs/xbox_original_data.h"
#include "xenia/vfs/xex_metadata.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::vfs::test {

TEST_CASE("STFS Decode date and time", "[stfs_decode]") {
  SECTION("10 June 2022 19:46:00 UTC - Decode") {
    const uint16_t date = 0x54CA;
    const uint16_t time = 0x9DBD;
    const uint64_t result = 132993639580000000;

    const uint64_t timestamp = decode_fat_timestamp(date, time);

    REQUIRE(timestamp == result);
  }
}

// Writes a directory entry at |offset| in |image|.
static void WriteGdfxEntry(std::vector<uint8_t>& image, size_t offset,
                           uint16_t node_l, uint16_t node_r, uint32_t sector,
                           uint32_t length, const char* name) {
  const uint8_t name_length = uint8_t(std::strlen(name));
  std::memcpy(&image[offset + 0], &node_l, sizeof(node_l));
  std::memcpy(&image[offset + 2], &node_r, sizeof(node_r));
  std::memcpy(&image[offset + 4], &sector, sizeof(sector));
  std::memcpy(&image[offset + 8], &length, sizeof(length));
  image[offset + 12] = 0;
  image[offset + 13] = name_length;
  std::memcpy(&image[offset + 14], name, name_length);
}

TEST_CASE("GDFX directory padding", "[gdfx]") {
  SECTION("Padding that starts a sector stands in for no entry") {
    REQUIRE(GdfxPaddedEntryOrdinal(0) == 0);
    REQUIRE(GdfxPaddedEntryOrdinal(0x200) == 0);
  }

  SECTION("Padding after an entry stands in for the next sector's first") {
    REQUIRE(GdfxPaddedEntryOrdinal(1) == 0x200);
    REQUIRE(GdfxPaddedEntryOrdinal(0x1F0) == 0x200);
    REQUIRE(GdfxPaddedEntryOrdinal(0xFFFF) == 0x10000);
  }

  SECTION("A lookup follows padding to the next sector") {
    // A two sector root directory at sector 1 whose second entry didn't fit
    // in the first sector.
    std::vector<uint8_t> image(8 * kGdfxSectorSize);
    const size_t root = kGdfxSectorSize;
    WriteGdfxEntry(image, root, 0, 0x1F0, 6, 0x10, "a.bin");
    std::memset(&image[root + 0x1F0 * 4], 0xFF, kGdfxSectorSize - 0x1F0 * 4);
    WriteGdfxEntry(image, root + kGdfxSectorSize, 0, 0, 5, 0x100,
                   "default.xex");

    const GdfxPartitionInfo partition = {0, 1, 2 * kGdfxSectorSize};
    auto location =
        GdfxFindFile(image.data(), image.size(), partition, "default.xex");
    REQUIRE(location);
    REQUIRE(location->offset == 5 * kGdfxSectorSize);
    REQUIRE(location->length == 0x100);
  }

  SECTION("A lookup in an empty directory finds nothing") {
    std::vector<uint8_t> image(4 * kGdfxSectorSize);
    std::memset(&image[kGdfxSectorSize], 0xFF, kGdfxSectorSize);
    const GdfxPartitionInfo partition = {0, 1, kGdfxSectorSize};
    REQUIRE(!GdfxFindFile(image.data(), image.size(), partition, "a.bin"));
  }
}

template <typename T>
static void Put(std::vector<uint8_t>& data, size_t offset, T value) {
  std::memcpy(&data[offset], &value, sizeof(value));
}

// An executable with a certificate and a 4x4 title image in |texel_format|.
static std::vector<uint8_t> MakeXbe(uint32_t texel_format) {
  constexpr uint32_t kBase = 0x10000;
  std::vector<uint8_t> xbe(0x1000 + 0x20 + 4 * 4 * 4);
  std::memcpy(&xbe[0], "XBEH", 4);
  Put<uint32_t>(xbe, 0x104, kBase);
  Put<uint32_t>(xbe, 0x108, 0x1000);
  Put<uint32_t>(xbe, 0x118, kBase + 0x200);
  Put<uint32_t>(xbe, 0x11C, 1);
  Put<uint32_t>(xbe, 0x120, kBase + 0x300);
  // The certificate.
  Put<uint32_t>(xbe, 0x200 + 0x8, 0x4C410005);
  const char16_t name[] = u"Jedi";
  std::memcpy(&xbe[0x200 + 0xC], name, sizeof(name));
  Put<uint32_t>(xbe, 0x200 + 0xA8, 1);
  Put<uint32_t>(xbe, 0x200 + 0xAC, 6);
  // The title image section and its name.
  Put<uint32_t>(xbe, 0x300 + 0xC, 0x1000);
  Put<uint32_t>(xbe, 0x300 + 0x10, 0x20 + 4 * 4 * 4);
  Put<uint32_t>(xbe, 0x300 + 0x14, kBase + 0x400);
  std::memcpy(&xbe[0x400], "$$XTIMAGE", 10);
  // One 4x4 texture, its texels right after the bundle's header.
  std::memcpy(&xbe[0x1000], "XPR0", 4);
  Put<uint32_t>(xbe, 0x1004, 0x20 + 4 * 4 * 4);
  Put<uint32_t>(xbe, 0x1008, 0x20);
  Put<uint32_t>(xbe, 0x1000 + 24, (texel_format << 8) | (2 << 20) | (2 << 24));
  std::memset(&xbe[0x1020], 0x80, 4 * 4 * 4);
  return xbe;
}

TEST_CASE("XBE metadata", "[xbe]") {
  SECTION("The certificate describes the game") {
    const auto xbe = MakeXbe(0x12);
    auto m = ExtractXbeMetadata(xbe.data(), xbe.size());
    REQUIRE(m);
    REQUIRE(m->title_id == 0x4C410005);
    REQUIRE(m->title_name == "Jedi");
    REQUIRE(m->disc_number == 1);
    REQUIRE(m->version == 6);
  }

  SECTION("A broken surrogate pair doesn't stop the name being read") {
    auto xbe = MakeXbe(0x12);
    Put<uint16_t>(xbe, 0x200 + 0xC + 3 * 2, 0xD800);
    auto m = ExtractXbeMetadata(xbe.data(), xbe.size());
    REQUIRE(m);
    REQUIRE(m->title_name == "Jed\xEF\xBF\xBD");
  }

  SECTION("The title image comes back as PNG") {
    for (uint32_t format : {0x06u, 0x12u}) {
      const auto xbe = MakeXbe(format);
      auto m = ExtractXbeMetadata(xbe.data(), xbe.size());
      REQUIRE(m);
      REQUIRE(m->icon_png.size() > 8);
      REQUIRE(std::memcmp(m->icon_png.data(), "\x89PNG", 4) == 0);
    }
  }

  SECTION("A format it doesn't decode leaves no icon") {
    const auto xbe = MakeXbe(0x0B);
    auto m = ExtractXbeMetadata(xbe.data(), xbe.size());
    REQUIRE(m);
    REQUIRE(m->icon_png.empty());
  }

  SECTION("Anything else is not an executable") {
    auto xbe = MakeXbe(0x12);
    xbe[0] = 0;
    REQUIRE(!ExtractXbeMetadata(xbe.data(), xbe.size()));
  }
}

// UTF-16 text behind the byte order mark the Xbox writes ahead of it.
static std::vector<uint8_t> Utf16Text(std::u16string_view text) {
  std::vector<uint8_t> bytes = {0xFF, 0xFE};
  for (char16_t c : text) {
    bytes.push_back(uint8_t(c));
    bytes.push_back(uint8_t(c >> 8));
  }
  return bytes;
}

// A ContentMeta.xbx whose first section is |section|.
static std::vector<uint8_t> MakeContentMeta(
    const std::vector<uint8_t>& section) {
  std::vector<uint8_t> meta(0x88);
  std::memcpy(&meta[0x14], "XCSF", 4);
  Put<uint32_t>(meta, 0x34, 0x88);
  Put<uint32_t>(meta, 0x38, uint32_t(section.size()));
  meta.insert(meta.end(), section.begin(), section.end());
  return meta;
}

TEST_CASE("Original Xbox save and content names", "[xbox_original]") {
  SECTION("A save is named by its SaveMeta") {
    const auto meta = Utf16Text(u"Name=PRINCE_01\r\nNoCopy=1\r\n");
    REQUIRE(ReadSaveMetaName(meta) == "PRINCE_01");
  }

  SECTION("A SaveMeta without a name names nothing") {
    REQUIRE(ReadSaveMetaName({}).empty());
    REQUIRE(ReadSaveMetaName(Utf16Text(u"NoCopy=1\r\n")).empty());
  }

  SECTION("The first two bytes are skipped whatever they hold") {
    auto meta = Utf16Text(u"Name=Career\r\n");
    meta[0] = 'X';
    meta[1] = 0;
    REQUIRE(ReadSaveMetaName(meta) == "Career");
  }

  SECTION("A broken surrogate pair doesn't stop the name being read") {
    auto meta = Utf16Text(u"Name=A");
    meta.push_back(0x00);
    meta.push_back(0xD8);
    REQUIRE(ReadSaveMetaName(meta) == "A\xEF\xBF\xBD");
  }

  SECTION("Padding after a name is not part of it") {
    const auto meta = Utf16Text(std::u16string(u"Name=Foo") + u'\0' + u'\0');
    REQUIRE(ReadSaveMetaName(meta) == "Foo");
  }

  const auto packs = MakeContentMeta(
      Utf16Text(u"[Default]\r\nName=Bonus Map Pack\r\n[DE]\r\n"
                u"Name=Bonus-Karten-Paket\r\n[JA]\r\nName=\r\n"));

  SECTION("Content is named in the language asked for") {
    REQUIRE(ReadContentMetaName(packs, XLanguage::kGerman) ==
            "Bonus-Karten-Paket");
  }

  SECTION("A language without a name falls back to the default") {
    REQUIRE(ReadContentMetaName(packs, XLanguage::kJapanese) ==
            "Bonus Map Pack");
    REQUIRE(ReadContentMetaName(packs, XLanguage::kRussian) ==
            "Bonus Map Pack");
  }

  SECTION("Without a default name, English comes before other languages") {
    const auto meta = MakeContentMeta(
        Utf16Text(u"[JA]\r\nName=Japanese\r\n[EN]\r\nName=English\r\n"));
    REQUIRE(ReadContentMetaName(meta, XLanguage::kGerman) == "English");
  }

  SECTION("Quotes around a name are not part of it") {
    const auto meta = MakeContentMeta(
        Utf16Text(u"[default]\r\nName=\"Blastacular Pack\"\r\n"));
    REQUIRE(ReadContentMetaName(meta, XLanguage::kEnglish) ==
            "Blastacular Pack");
  }

  SECTION("A title update's binary section names nothing") {
    const auto meta = MakeContentMeta({1, 0, 0, 0, 0x46, 0, 0, 0});
    REQUIRE(ReadContentMetaName(meta, XLanguage::kEnglish).empty());
  }

  SECTION("Anything else names nothing") {
    auto meta = packs;
    meta[0x14] = 0;
    REQUIRE(ReadContentMetaName(meta, XLanguage::kEnglish).empty());
    meta = packs;
    Put<uint32_t>(meta, 0x34, uint32_t(meta.size()));
    REQUIRE(ReadContentMetaName(meta, XLanguage::kEnglish).empty());
  }
}

TEST_CASE("Original Xbox title data on disk", "[xbox_original]") {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-xbox-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  auto write = [](const std::filesystem::path& path,
                  const std::vector<uint8_t>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  };
  const auto saves_dir = root / "UDATA" / "4D53004B";
  write(saves_dir / "AAAAAAAAAAAA" / "SaveMeta.xbx",
        Utf16Text(u"Name=career\r\n"));
  write(saves_dir / "CCCCCCCCCCCC" / "SaveMeta.xbx",
        Utf16Text(u"Name=Zeta\r\n"));
  write(saves_dir / "12E9194916CD" / "SaveMeta.xbx", {});
  std::filesystem::create_directories(saves_dir / "BBBBBBBBBBBB");
  write(saves_dir / "TitleMeta.xbx", Utf16Text(u"TitleName=PGR2\r\n"));
  const auto title_data = root / "TDATA" / "4d530064";
  write(title_data / "$c" / "4D53006400000001" / "ContentMeta.xbx",
        MakeContentMeta(Utf16Text(u"[Default]\r\nName=Bonus Map Pack\r\n")));
  std::filesystem::create_directories(title_data / "$c" / "4D53006400000002");
  write(title_data / "$u" / "default.xbe", {0});

  SECTION("Folders are found in any case") {
    REQUIRE(FindXboxOriginalPath(root / "UDATA", "4d53004b") == saves_dir);
    REQUIRE(FindXboxOriginalPath(root / "TDATA", "4D530064") == title_data);
    REQUIRE(FindXboxOriginalPath(title_data, "$U") == title_data / "$u");
    REQUIRE(FindXboxOriginalPath(root, "missing").empty());
  }

  SECTION("Only a save folder with a name is a save") {
    const auto saves = ListXboxOriginalSaves(saves_dir);
    REQUIRE(saves.size() == 2);
    REQUIRE(saves[0].name == "career");
    REQUIRE(saves[0].path.filename() == "AAAAAAAAAAAA");
    REQUIRE(saves[1].name == "Zeta");
  }

  SECTION("Each content folder is a package") {
    const auto content =
        ListXboxOriginalContent(title_data / "$c", XLanguage::kEnglish);
    REQUIRE(content.size() == 2);
    REQUIRE(content[0].name == "Bonus Map Pack");
    REQUIRE(content[1].name.empty());
  }

  std::filesystem::remove_all(root);
}

TEST_CASE("Original Xbox saves per profile", "[xbox_original]") {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-xbox-saves-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto shared = root / "Xbox1" / "UDATA";
  const auto save = std::filesystem::path("4D53004B") / "AAAAAAAAAAAA";
  std::filesystem::create_directories(shared / save);
  std::ofstream(shared / save / "SaveMeta.xbx") << "Name=career";
  constexpr uint64_t kFirst = 0xE000000000000001;
  constexpr uint64_t kSecond = 0xE000000000000002;
  const auto first_saves = root / "E000000000000001" / "Xbox1" / "UDATA";
  const auto second_saves = root / "E000000000000002" / "Xbox1" / "UDATA";

  SECTION("No one signed in uses the shared saves") {
    REQUIRE(FindXboxOriginalSaves(root, 0) == shared);
    REQUIRE(PrepareXboxOriginalSaves(root, 0) == shared);
  }

  SECTION("The first profile starts with a copy of the shared saves") {
    REQUIRE(FindXboxOriginalSaves(root, kFirst) == shared);
    REQUIRE(PrepareXboxOriginalSaves(root, kFirst) == first_saves);
    REQUIRE(std::filesystem::exists(first_saves / save / "SaveMeta.xbx"));
    REQUIRE(std::filesystem::exists(shared / save / "SaveMeta.xbx"));
    REQUIRE(FindXboxOriginalSaves(root, kFirst) == first_saves);
  }

  SECTION("Later profiles start empty") {
    PrepareXboxOriginalSaves(root, kFirst);
    REQUIRE(FindXboxOriginalSaves(root, kSecond) == second_saves);
    REQUIRE(PrepareXboxOriginalSaves(root, kSecond) == second_saves);
    REQUIRE(std::filesystem::is_empty(second_saves));
  }

  SECTION("A copy that stopped partway is made again") {
    const auto stale = root / "E000000000000001.copying" / "Xbox1" / "UDATA";
    std::filesystem::create_directories(stale);
    std::ofstream(stale / "stale.bin") << "s";
    REQUIRE(PrepareXboxOriginalSaves(root, kFirst) == first_saves);
    REQUIRE(std::filesystem::exists(first_saves / save / "SaveMeta.xbx"));
    REQUIRE(!std::filesystem::exists(first_saves / "stale.bin"));
    REQUIRE(!std::filesystem::exists(root / "E000000000000001.copying"));
  }

  SECTION("The folder the saves are mounted on is made") {
    std::filesystem::remove_all(root / "Xbox1");
    REQUIRE(PrepareXboxOriginalSaves(root, kFirst) == first_saves);
    REQUIRE(std::filesystem::is_directory(root / "Xbox1"));
  }

  std::filesystem::remove_all(root);
}

// A XEX2 header holding just the security info, which allows |media|.
static std::vector<uint8_t> MakeXex(uint32_t media,
                                    uint32_t header_size = 0x200) {
  std::vector<uint8_t> xex(0x200);
  Put<uint32_t>(xex, 0x0, xe::byte_swap(0x58455832u));
  Put<uint32_t>(xex, 0x8, xe::byte_swap(header_size));
  Put<uint32_t>(xex, 0x10, xe::byte_swap(0x20u));
  Put<uint32_t>(xex, 0x20 + 0x17C, xe::byte_swap(media));
  return xex;
}

TEST_CASE("XEX allowed media", "[xex]") {
  SECTION("An arcade title runs only from a package") {
    const auto xex = MakeXex(0x18000000);
    auto m = ExtractXexMetadata(xex.data(), xex.size());
    REQUIRE(m);
    REQUIRE(m->allowed_media_types == 0x18000000);
    REQUIRE(m->RunsFromPackageOnly());
  }

  SECTION("A disc title, or one converted to Games on Demand, does not") {
    for (uint32_t media : {0x00000004u, 0x00001000u}) {
      const auto xex = MakeXex(media);
      auto m = ExtractXexMetadata(xex.data(), xex.size());
      REQUIRE(m);
      REQUIRE(!m->RunsFromPackageOnly());
    }
  }

  SECTION("Security info past the header allows nothing") {
    const auto xex = MakeXex(0x18000000, 0x100);
    auto m = ExtractXexMetadata(xex.data(), xex.size());
    REQUIRE(m);
    REQUIRE(m->allowed_media_types == 0);
    REQUIRE(!m->RunsFromPackageOnly());
  }
}

TEST_CASE("A device mounted on a host folder", "[vfs]") {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-nested-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(root / "outer" / "Xbox1" / "UDATA");
  std::ofstream(root / "outer" / "Xbox1" / "UDATA" / "shared.bin") << "s";
  std::filesystem::create_directories(root / "inner");
  std::ofstream(root / "inner" / "own.bin") << "o";
  {
    VirtualFileSystem vfs;
    auto outer = std::make_unique<HostPathDevice>("\\Device\\Outer",
                                                  root / "outer", false);
    auto inner = std::make_unique<HostPathDevice>(
        "\\Device\\Outer\\Xbox1\\UDATA", root / "inner", false);
    REQUIRE(outer->Initialize());
    REQUIRE(inner->Initialize());
    const Device* inner_device = inner.get();
    vfs.RegisterDevice(std::move(outer));
    vfs.RegisterDevice(std::move(inner));
    vfs.RegisterSymbolicLink("Y:", "\\Device\\Outer");

    SECTION("The folder's path opens the mounted device") {
      File* file = nullptr;
      FileAction action;
      REQUIRE(vfs.OpenFile(nullptr, "Y:\\Xbox1\\UDATA", FileDisposition::kOpen,
                           xe::filesystem::FileAccess::kFileReadData, true,
                           false, &file, &action) == X_STATUS_SUCCESS);
      REQUIRE(file->entry()->device() == inner_device);
      file->Destroy();
    }

    SECTION("A rename stays on the mounted device") {
      Entry* entry = vfs.ResolvePath("Y:\\Xbox1\\UDATA\\own.bin");
      REQUIRE(entry != nullptr);
      REQUIRE(vfs.RenameEntry(entry, "Y:\\Xbox1\\away.bin", false) ==
              X_STATUS_NOT_SAME_DEVICE);
      REQUIRE(vfs.RenameEntry(entry, "Y:\\Xbox1\\UDATA\\moved.bin", false) ==
              X_STATUS_SUCCESS);
      REQUIRE(std::filesystem::exists(root / "inner" / "moved.bin"));
    }

    SECTION("The folder it is mounted on can go missing on the host") {
      std::filesystem::remove_all(root / "outer" / "Xbox1");
      File* file = nullptr;
      FileAction action;
      REQUIRE(vfs.OpenFile(nullptr, "Y:\\Xbox1\\UDATA", FileDisposition::kOpen,
                           xe::filesystem::FileAccess::kFileReadData, true,
                           false, &file, &action) == X_STATUS_SUCCESS);
      REQUIRE(file->entry()->device() == inner_device);
      file->Destroy();
    }
  }
  std::filesystem::remove_all(root);
}

TEST_CASE("Host path entry found by its new name after a rename",
          "[vfs_rename]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-rename-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "item.tmp") << "data";

  {
    HostPathDevice device("\\Device\\Test", dir, false);
    REQUIRE(device.Initialize());
    Entry* entry = device.ResolvePath("item.tmp");
    REQUIRE(entry != nullptr);

    entry->Rename("cache:\\item.ipk");

    REQUIRE(entry->name() == "item.ipk");
    REQUIRE(device.ResolvePath("item.ipk") == entry);
    REQUIRE(device.ResolvePath("item.tmp") == nullptr);
    REQUIRE(std::filesystem::exists(dir / "item.ipk"));
  }

  std::filesystem::remove_all(dir);
}

TEST_CASE("Host path entry moves into the directory it is renamed into",
          "[vfs_rename]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-rename-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir / "pack");
  std::ofstream(dir / "temp.bin") << "data";

  {
    HostPathDevice device("\\Device\\Test", dir, false);
    REQUIRE(device.Initialize());
    Entry* entry = device.ResolvePath("temp.bin");
    REQUIRE(entry != nullptr);

    SECTION("into an existing directory") {
      entry->Rename("cache:\\pack\\item.arc");

      REQUIRE(device.ResolvePath("pack\\item.arc") == entry);
      REQUIRE(entry->parent() == device.ResolvePath("pack"));
      REQUIRE(entry->path() == "pack\\item.arc");
      REQUIRE(device.ResolvePath("item.arc") == nullptr);
      REQUIRE(device.ResolvePath("temp.bin") == nullptr);
      REQUIRE(std::filesystem::exists(dir / "pack" / "item.arc"));
    }

    SECTION("into a missing directory") {
      entry->Rename("cache:\\missing\\item.arc");

      REQUIRE(device.ResolvePath("temp.bin") == entry);
      REQUIRE(entry->name() == "temp.bin");
      REQUIRE(std::filesystem::exists(dir / "temp.bin"));
    }
  }

  std::filesystem::remove_all(dir);
}

TEST_CASE("Host path device reports host volume space with its allowance",
          "[vfs_space]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-space-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));

  {
    HostPathDevice device("\\Device\\Test", dir, false);
    REQUIRE(device.Initialize());
    const uintmax_t unit_size =
        uintmax_t(device.sectors_per_allocation_unit()) *
        device.bytes_per_sector();
    auto units = [&](uintmax_t bytes) {
      return std::min<uintmax_t>(bytes / unit_size,
                                 std::numeric_limits<uint32_t>::max());
    };

    const auto before = std::filesystem::space(dir);
    const uint32_t total = device.total_allocation_units();
    const uint32_t available = device.available_allocation_units();
    const auto after = std::filesystem::space(dir);

    REQUIRE(total == units(before.capacity));
    // Other processes can move the free space between the queries.
    const auto reserve = device.storage_space().reserve_bytes;
    auto usable = [&](uintmax_t bytes) {
      return bytes > reserve ? bytes - reserve : 0;
    };
    REQUIRE(available >=
            units(usable(std::min(before.available, after.available))));
    REQUIRE(available <=
            units(usable(std::max(before.available, after.available))));
  }

  std::filesystem::remove_all(dir);
}

TEST_CASE("Host path rename checks the target name", "[vfs_rename]") {
  struct TemporaryDirectory {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("xenia-vfs-rename-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ~TemporaryDirectory() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } temporary;
  REQUIRE(std::filesystem::create_directories(temporary.path / "dir"));
  std::ofstream(temporary.path / "new.bin") << "new";
  std::ofstream(temporary.path / "old.bin") << "old";

  HostPathDevice device("test:", temporary.path, false);
  REQUIRE(device.Initialize());
  Entry* entry = device.ResolvePath("new.bin");
  Entry* old_entry = device.ResolvePath("old.bin");
  REQUIRE(entry);
  REQUIRE(old_entry);
  auto read = [&](const char* name) {
    std::string text;
    std::ifstream(temporary.path / name) >> text;
    return text;
  };

  SECTION("A missing directory is reported") {
    REQUIRE(entry->Rename("cache:\\missing\\item.bin") ==
            X_STATUS_OBJECT_PATH_NOT_FOUND);
  }

  SECTION("An existing file is kept without replace") {
    REQUIRE(entry->Rename("cache:\\OLD.BIN") == X_STATUS_OBJECT_NAME_COLLISION);
    REQUIRE(device.ResolvePath("old.bin") == old_entry);
    REQUIRE(device.ResolvePath("new.bin") == entry);
    REQUIRE(read("old.bin") == "old");
  }

  SECTION("An existing file is replaced with replace") {
    REQUIRE(entry->Rename("cache:\\old.bin", true) == X_STATUS_SUCCESS);
    REQUIRE(device.ResolvePath("old.bin") == entry);
    REQUIRE(device.ResolvePath("new.bin") == nullptr);
    REQUIRE(device.ResolvePath("")->child_count() == 2);
    REQUIRE(read("old.bin") == "new");
  }

  SECTION("An open file is not replaced") {
    File* file = nullptr;
    REQUIRE(old_entry->Open(FileAccess::kGenericRead, &file) ==
            X_STATUS_SUCCESS);
    REQUIRE(entry->Rename("cache:\\old.bin", true) == X_STATUS_ACCESS_DENIED);
    file->Destroy();
    REQUIRE(device.ResolvePath("old.bin") == old_entry);
    REQUIRE(read("old.bin") == "old");
  }

  SECTION("A directory is not replaced") {
    REQUIRE(entry->Rename("cache:\\dir", true) ==
            X_STATUS_OBJECT_NAME_COLLISION);
    REQUIRE(std::filesystem::is_directory(temporary.path / "dir"));
  }

  SECTION("Its own name is refused") {
    REQUIRE(entry->Rename("cache:\\NEW.BIN") == X_STATUS_OBJECT_NAME_COLLISION);
    REQUIRE(entry->Rename("cache:\\NEW.BIN", true) == X_STATUS_ACCESS_DENIED);
    REQUIRE(entry->name() == "new.bin");
  }
}

constexpr size_t kStfsBlockSize = 0x1000;

// Where data block |block| of a read-only STFS package below 28900 blocks
// lies, past the level 0 tables and the level 1 table that precede it.
static size_t StfsBlockOffset(size_t block) {
  const size_t base =
      xe::round_up(sizeof(XContentContainerHeader), kStfsBlockSize);
  return base +
         (block + block / 170 + 1 + (block >= 170 ? 1 : 0)) * kStfsBlockSize;
}

struct StfsTestPackage {
  std::vector<uint8_t> bytes;
  // Contiguous in blocks 1 to 172, across two hash tables.
  std::string icon;
  // In blocks 174 then 173.
  std::string data;
};

static StfsTestPackage MakeStfsPackage() {
  auto fill = [](size_t size, uint8_t seed) {
    std::string text(size, '\0');
    for (size_t i = 0; i < size; ++i) {
      text[i] = char(seed + i * 7 + i / kStfsBlockSize);
    }
    return text;
  };
  StfsTestPackage package;
  package.icon = fill(171 * kStfsBlockSize + 100, 1);
  package.data = fill(kStfsBlockSize + 50, 200);
  package.bytes.resize(StfsBlockOffset(175));
  auto write = [&](size_t offset, const void* data, size_t size) {
    std::memcpy(package.bytes.data() + offset, data, size);
  };

  auto header = std::make_unique<XContentContainerHeader>();
  std::memset(header.get(), 0, sizeof(XContentContainerHeader));
  header->content_header.magic = XContentPackageType::kPirs;
  header->content_header.header_size = sizeof(XContentContainerHeader);
  header->content_metadata.volume_type = XContentVolumeType::kStfs;
  auto& stfs = header->content_metadata.volume_descriptor.stfs;
  stfs.descriptor_length = sizeof(StfsVolumeDescriptor);
  stfs.flags.bits.read_only_format = 1;
  stfs.file_table_block_count = 1;
  stfs.set_file_table_block_number(0);
  stfs.total_block_count = 175;
  write(0, header.get(), sizeof(XContentContainerHeader));

  // The contiguous file's hash entries stay empty, it is read without them.
  StfsHashTable hashes;
  std::memset(&hashes, 0, sizeof(hashes));
  hashes.entries[0].set_level0_next_block(0xFFFFFF);
  write(StfsBlockOffset(0) - kStfsBlockSize, &hashes, sizeof(hashes));
  std::memset(&hashes, 0, sizeof(hashes));
  hashes.entries[174 % 170].set_level0_next_block(173);
  hashes.entries[173 % 170].set_level0_next_block(0xFFFFFF);
  write(StfsBlockOffset(170) - kStfsBlockSize, &hashes, sizeof(hashes));

  StfsDirectoryBlock directory;
  std::memset(&directory, 0, sizeof(directory));
  auto add = [&](size_t index, const char* name, bool contiguous,
                 uint32_t start_block, const std::string& contents) {
    auto& entry = directory.entries[index];
    std::memcpy(entry.name, name, std::strlen(name));
    entry.flags.name_length = uint8_t(std::strlen(name));
    entry.flags.contiguous = contiguous;
    const uint32_t blocks = uint32_t(
        xe::round_up(contents.size(), kStfsBlockSize) / kStfsBlockSize);
    entry.set_valid_data_blocks(blocks);
    entry.set_allocated_data_blocks(blocks);
    entry.set_start_block_number(start_block);
    entry.directory_index = 0xFFFF;
    entry.length = uint32_t(contents.size());
  };
  add(0, "icon.png", true, 1, package.icon);
  add(1, "data.bin", false, 174, package.data);
  write(StfsBlockOffset(0), &directory, sizeof(directory));

  for (size_t i = 0; i * kStfsBlockSize < package.icon.size(); ++i) {
    const size_t start = i * kStfsBlockSize;
    write(StfsBlockOffset(1 + i), package.icon.data() + start,
          std::min(kStfsBlockSize, package.icon.size() - start));
  }
  write(StfsBlockOffset(174), package.data.data(), kStfsBlockSize);
  write(StfsBlockOffset(173), package.data.data() + kStfsBlockSize,
        package.data.size() - kStfsBlockSize);
  return package;
}

#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
TEST_CASE("Raw managed STFS transfer reads the original reserved primary",
          "[stfs][managed_stfs_transfer]") {
  struct Scratch {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("xenia-vfs-stfs-transfer-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ~Scratch() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } scratch;
  REQUIRE(std::filesystem::create_directory(scratch.path));
  std::error_code error;
  auto root = filesystem::HostStorageRoot::Open(scratch.path, false, error, 0);
  REQUIRE(root);
  REQUIRE_FALSE(error);
  filesystem::ManagedVolumeAuthority::Options options;
  options.content = root;
  options.state_parent_override = root;
  options.source_id = "stfs-transfer";
  options.device_id = 1;
  auto volume = filesystem::ManagedVolumeAuthority::Open(std::move(options));
  REQUIRE(volume);
  REQUIRE_FALSE(volume->error());
  auto owner = volume->mutations();
  auto selected = volume->content()->GuestView(error);
  REQUIRE(selected);
  REQUIRE_FALSE(error);

  const std::filesystem::path package =
      "0000000000000000/12345678/00000002/transfer";
  const auto primary = scratch.path / package;
  auto companion = primary;
  companion += ".data";
  REQUIRE(std::filesystem::create_directories(primary.parent_path()));
  auto fixture = MakeStfsPackage();
  auto header = std::make_unique<XContentContainerHeader>();
  std::memcpy(header.get(), fixture.bytes.data(), sizeof(*header));
  header->content_metadata.content_type = XContentType::kMarketplaceContent;
  header->content_metadata.execution_info.title_id = 0x12345678;

  // Admission failure sections only change validation inputs. The retained
  // source and all successful reads exercise the real managed owner and FD.
  std::error_code expected_error;
  SECTION("Valid one-file STFS") {}
  SECTION("Header names a different physical title") {
    header->content_metadata.execution_info.title_id = 0x12345679;
    expected_error = std::make_error_code(std::errc::bad_message);
  }
  SECTION("Volume claims companion files") {
    header->content_metadata.data_file_count = 1;
    expected_error = std::make_error_code(std::errc::operation_not_supported);
  }
  SECTION("SVOD requires a different source authority") {
    header->content_metadata.volume_type = XContentVolumeType::kSvod;
    expected_error = std::make_error_code(std::errc::operation_not_supported);
  }
  SECTION("Unexpected physical companion is preserved") {
    REQUIRE(std::filesystem::create_directory(companion));
    const auto original = companion / "Data0000";
    std::ofstream(original, std::ios::binary) << "original";
    REQUIRE(std::filesystem::file_size(original) == 8);
    expected_error = std::make_error_code(std::errc::operation_not_supported);
  }
  SECTION("Declared extent is malformed") {
    header->content_header.header_size = uint32_t(fixture.bytes.size());
    expected_error = std::make_error_code(std::errc::bad_message);
  }
  std::memcpy(fixture.bytes.data(), header.get(), sizeof(*header));
  {
    std::ofstream raw(primary, std::ios::binary);
    REQUIRE(raw);
    raw.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    REQUIRE(raw.good());
  }
  auto source = StfsTransferSource::Open(*owner, selected, package, error);
  if (expected_error) {
    CHECK_FALSE(source);
    CHECK(error == expected_error);
    CHECK(owner->idle());
    CHECK(std::filesystem::file_size(primary) == fixture.bytes.size());
    if (std::filesystem::exists(companion)) {
      CHECK(std::filesystem::file_size(companion / "Data0000") == 8);
    }
    return;
  }

  REQUIRE_FALSE(error);
  REQUIRE(source);
  CHECK(source->source_identity().uuid == volume->identity()->uuid());
  CHECK(source->source_identity().epoch == volume->identity()->content_epoch());
  CHECK(source->package() == package);
  CHECK(source->source_file());
  CHECK(source->size() == fixture.bytes.size());
  CHECK_FALSE(volume->format_eligible());
  CHECK_FALSE(source->CheckCurrent());
  std::vector<uint8_t> copied(fixture.bytes.size());
  const auto complete = source->Read(0, copied);
  REQUIRE_FALSE(complete.error);
  CHECK(complete.bytes == fixture.bytes.size());
  CHECK(copied == fixture.bytes);
  const auto beyond = source->Read(source->size(), std::span(copied).first(1));
  CHECK(beyond.error == std::errc::invalid_argument);
  CHECK(beyond.bytes == 0);

  SECTION("Copy publishes the unchanged raw primary on another managed device") {
    Scratch second;
    REQUIRE(std::filesystem::create_directory(second.path));
    auto another = filesystem::HostStorageRoot::Open(second.path, false, error, 0);
    REQUIRE(another);
    REQUIRE_FALSE(error);
    filesystem::ManagedVolumeAuthority::Options settings;
    settings.content = another;
    settings.state_parent_override = another;
    settings.source_id = "packed-destination";
    settings.device_id = 2;
    auto attached = filesystem::ManagedVolumeAuthority::Open(std::move(settings));
    REQUIRE(attached);
    REQUIRE_FALSE(attached->error());
    auto destination = attached->mutations();
    const auto same = source->CopyTo(*owner, selected);
    CHECK(same.receipt.error == std::errc::file_exists);
    CHECK_FALSE(same.custody);
    std::atomic<bool> canceled{true};
    const auto stopped = source->CopyTo(*destination, attached->content(), &canceled);
    CHECK(stopped.receipt.error == std::errc::operation_canceled);
    CHECK_FALSE(stopped.custody);
    CHECK_FALSE(std::filesystem::exists(second.path / package));

    auto result = source->CopyTo(*destination, attached->content());
    REQUIRE_FALSE(result.receipt.error);
    REQUIRE(result.receipt.complete);
    REQUIRE(result.custody);
    CHECK(result.receipt.packed_file_published);
    CHECK_FALSE(result.custody->CheckCurrent(result.custody->key()));
    CHECK(std::filesystem::is_regular_file(second.path / package));
    CHECK(filesystem::ReadAllBytes(second.path / package) == fixture.bytes);
    CHECK(filesystem::ReadAllBytes(primary) == fixture.bytes);
    CHECK_FALSE(source->CheckCurrent());
  }
  SECTION("Managed writers cannot replace either retained name") {
    const auto conflict = volume->content()->OpenFile(
        package, filesystem::FileAccess::kFileWriteData, error);
    CHECK_FALSE(conflict);
    CHECK(error == std::errc::device_or_resource_busy);
    auto sibling = package;
    sibling += ".data";
    CHECK(volume->content()->Create(sibling, true) ==
          std::errc::device_or_resource_busy);
  }
  SECTION("A new path entry cannot redirect the retained reader") {
    auto original = primary;
    original += ".original";
    std::filesystem::rename(primary, original);
    std::ofstream(primary, std::ios::binary) << "replacement";
    std::array<uint8_t, 4> magic{};
    const auto read = source->Read(0, magic);
    REQUIRE_FALSE(read.error);
    REQUIRE(read.bytes == magic.size());
    CHECK(std::equal(magic.begin(), magic.end(), fixture.bytes.begin()));
    CHECK(source->CheckCurrent() == std::errc::state_not_recoverable);
    CHECK(std::filesystem::file_size(original) == fixture.bytes.size());
    CHECK(std::filesystem::file_size(primary) == 11);
  }
  SECTION("Same-size external modification invalidates commit admission") {
    const auto stamp = std::filesystem::last_write_time(primary);
    {
      std::fstream external(primary,
                            std::ios::in | std::ios::out | std::ios::binary);
      REQUIRE(external.good());
      external.seekp(std::streamoff(fixture.bytes.size() - 1));
      external.put(char(fixture.bytes.back() ^ 0xFF));
      external.flush();
      REQUIRE(external.good());
    }
    std::filesystem::last_write_time(primary, stamp);
    CHECK(source->CheckCurrent() == std::errc::state_not_recoverable);
  }
  SECTION("Logical withdrawal revokes reads without selecting a new root") {
    selected->Retire();
    const auto refused = source->Read(0, copied);
    CHECK(refused.error == std::errc::no_such_device);
    CHECK(refused.bytes == 0);
    CHECK(source->CheckCurrent() == std::errc::no_such_device);
  }
  source.reset();
  CHECK(owner->idle());
}
#endif  // XE_PLATFORM_LINUX || XE_PLATFORM_MAC

TEST_CASE("STFS package mounted from its host file or another device",
          "[stfs]") {
  struct TemporaryDirectory {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("xenia-vfs-stfs-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ~TemporaryDirectory() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } temporary;
  REQUIRE(std::filesystem::create_directories(temporary.path / "dir"));
  const auto package = MakeStfsPackage();
  auto write = [&](const char* name, size_t size) {
    std::ofstream(temporary.path / name, std::ios::binary)
        .write(reinterpret_cast<const char*>(package.bytes.data()), size);
  };
  write("package", package.bytes.size());
  // Ends before the file table block.
  write("short", StfsBlockOffset(0));

  auto read = [](Device& device, const char* name) {
    Entry* entry = device.ResolvePath(name);
    REQUIRE(entry);
    File* file = nullptr;
    REQUIRE(entry->Open(FileAccess::kFileReadData, &file) == X_STATUS_SUCCESS);
    std::string text(entry->size(), '\0');
    size_t bytes_read = 0;
    REQUIRE(
        file->ReadSync({reinterpret_cast<uint8_t*>(text.data()), text.size()},
                       0, &bytes_read) == X_STATUS_SUCCESS);
    file->Destroy();
    REQUIRE(bytes_read == text.size());
    return text;
  };

  SECTION("From its host file") {
    auto device = XContentContainerDevice::CreateContentDevice(
        "\\Device\\Package", temporary.path / "package");
    REQUIRE(device);
    REQUIRE(device->Initialize());
    REQUIRE(read(*device, "icon.png") == package.icon);
    REQUIRE(read(*device, "data.bin") == package.data);
  }

  SECTION("A host file that ends early does not mount") {
    auto device = XContentContainerDevice::CreateContentDevice(
        "\\Device\\Package", temporary.path / "short");
    REQUIRE(device);
    REQUIRE_FALSE(device->Initialize());
  }

  // Nested readers retain their actual parent Device. A stack-local parent
  // cannot provide File::retained_device(), unlike a real registered mount.
  VirtualFileSystem parents;
  auto disc = std::make_unique<HostPathDevice>(
      "\\Device\\Disc", temporary.path, true);
  REQUIRE(disc->Initialize());
  REQUIRE(parents.RegisterDevice(std::move(disc)));

  SECTION("From a file on another device") {
    auto device = XContentContainerDevice::CreateContentDevice(
        "\\Device\\Package", parents.ResolvePath("\\Device\\Disc\\package"));
    REQUIRE(device);
    REQUIRE(device->Initialize());
    REQUIRE(read(*device, "icon.png") == package.icon);
    REQUIRE(read(*device, "data.bin") == package.data);
  }

  SECTION("A file on another device that ends early does not mount") {
    auto device = XContentContainerDevice::CreateContentDevice(
        "\\Device\\Package", parents.ResolvePath("\\Device\\Disc\\short"));
    REQUIRE(device);
    REQUIRE_FALSE(device->Initialize());
  }

  SECTION("A directory on another device is not a package") {
    REQUIRE_FALSE(XContentContainerDevice::CreateContentDevice(
        "\\Device\\Package", parents.ResolvePath("\\Device\\Disc\\dir")));
  }
}

TEST_CASE("Host deletion waits for the last open handle", "[host_file]") {
  struct TemporaryDirectory {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("xenia-vfs-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ~TemporaryDirectory() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } temporary;
  REQUIRE(std::filesystem::create_directories(temporary.path / "dir"));
  std::ofstream(temporary.path / "shared.tmp") << "abc";
  std::ofstream(temporary.path / "dir" / "inner.tmp") << "abc";

  HostPathDevice device("test:", temporary.path, false);
  REQUIRE(device.Initialize());
  auto close = [](File* file) {
    if (file) {
      file->Destroy();
    }
  };
  auto open = [&](Entry* entry) {
    File* file = nullptr;
    REQUIRE(entry->Open(FileAccess::kGenericRead, &file) == X_STATUS_SUCCESS);
    return std::unique_ptr<File, decltype(close)>(file, close);
  };

  SECTION("A file is deleted once its last handle closes") {
    auto* entry = device.ResolvePath("shared.tmp");
    REQUIRE(entry);
    auto first = open(entry);
    auto second = open(entry);
    entry->SetForDeletion(true);
    REQUIRE_FALSE(entry->Delete());
    first.reset();
    REQUIRE(std::filesystem::exists(temporary.path / "shared.tmp"));
    std::array<uint8_t, 3> bytes{};
    size_t read = 0;
    REQUIRE(second->ReadSync(bytes, 0, &read) == X_STATUS_SUCCESS);
    REQUIRE(read == bytes.size());
    REQUIRE(bytes == std::array<uint8_t, 3>{'a', 'b', 'c'});
    second.reset();
    REQUIRE_FALSE(std::filesystem::exists(temporary.path / "shared.tmp"));
    REQUIRE(device.ResolvePath("shared.tmp") == nullptr);
  }

  SECTION("A directory is kept while a file inside it is open") {
    auto* directory = device.ResolvePath("dir");
    REQUIRE(directory);
    auto* inner = directory->GetChild("inner.tmp");
    REQUIRE(inner);
    auto file = open(inner);
    REQUIRE_FALSE(directory->Delete());
    REQUIRE(std::filesystem::exists(temporary.path / "dir" / "inner.tmp"));
    file.reset();
    REQUIRE(directory->Delete());
    REQUIRE_FALSE(std::filesystem::exists(temporary.path / "dir"));
    REQUIRE(device.ResolvePath("dir") == nullptr);
  }
}

}  // namespace xe::vfs::test

#if !XE_PLATFORM_WIN32
namespace xe::vfs::test {
namespace {
struct MountedRootFileCloser {
  void operator()(File* file) const {
    if (file) file->Destroy();
  }
};
using MountedRootFile = std::unique_ptr<File, MountedRootFileCloser>;

struct MountedRootFixture {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      ("xenia-vfs-mount-root-" +
       std::to_string(std::chrono::steady_clock::now()
                          .time_since_epoch().count()));
  VirtualFileSystem fs;
  Device* volume = nullptr;
  Entry* root = nullptr;
  static constexpr const char* kVolume = "\\Device\\Harddisk0\\Partition1";

  explicit MountedRootFixture(bool legacy_partition_placeholder = false) {
    REQUIRE(std::filesystem::create_directories(path / "hdd" / "Cache"));
    std::ofstream(path / "hdd" / "Cache" / "child.bin") << "cache";
    auto raw = legacy_partition_placeholder
                   ? std::make_unique<NullDevice>(
                         "\\Device\\Harddisk0",
                         std::initializer_list<std::string>{
                             "\\Partition0", "\\Cache0", "\\Partition1"})
                   : std::make_unique<NullDevice>(
                         "\\Device\\Harddisk0",
                         std::initializer_list<std::string>{"\\Partition0",
                                                            "\\Cache0"});
    REQUIRE(raw->Initialize());
    REQUIRE(fs.RegisterDevice(std::move(raw)));
    volume = Mount(kVolume, path / "hdd", false);
    root = volume->ResolvePath("");
    REQUIRE(root);
    REQUIRE(fs.RegisterSymbolicLink("HDD:", kVolume));
  }
  ~MountedRootFixture() {
    fs.Clear();
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  Device* Mount(std::string_view name, const std::filesystem::path& host,
                bool read_only) {
    std::error_code error;
    auto storage = filesystem::HostStorageRoot::Open(host, read_only, error, 0);
    REQUIRE(storage);
    auto device = std::make_unique<HostPathDevice>(
        name, host, read_only, false, "FATX", std::move(storage));
    REQUIRE(device->Initialize());
    auto* result = device.get();
    REQUIRE(fs.RegisterDevice(std::move(device)));
    return result;
  }
  MountedRootFile Open(Entry* relative_to, std::string_view name,
                       FileDisposition disposition, uint32_t access,
                       X_STATUS expected, bool directory = true,
                       bool non_directory = false,
                       FileAction expected_action = FileAction::kOpened) {
    File* raw = nullptr;
    FileAction action = FileAction::kSuperseded;
    const auto status = fs.OpenFile(relative_to, name, disposition, access,
                                    directory, non_directory, &raw, &action);
    MountedRootFile file(raw);
    REQUIRE(status == expected);
    if (expected == X_STATUS_SUCCESS) {
      REQUIRE(file);
      CHECK(action == expected_action);
    } else {
      CHECK_FALSE(file);
      if (expected == X_STATUS_OBJECT_NAME_COLLISION) {
        CHECK(action == FileAction::kExists);
      }
    }
    return file;
  }
};
}  // namespace

TEST_CASE("Exact folder roots admit NT and alias names with trailing separators",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  const std::array<std::string, 7> paths{
      f.kVolume, std::string(f.kVolume) + "\\",
      std::string(f.kVolume) + "\\\\", "HDD:", "HDD:\\",
      "\\??\\hdd:\\", "\\DosDevices\\HDD:\\"};
  for (const auto& path : paths) {
    CAPTURE(path);
    auto file = f.Open(nullptr, path, FileDisposition::kOpen,
                       FileAccess::kGenericRead, X_STATUS_SUCCESS);
    CHECK(file->entry() == f.root);
    CHECK(file->retained_device().get() == f.volume);
  }
  auto existing = f.Open(nullptr, f.kVolume, FileDisposition::kOpenIf,
                         FileAccess::kFileReadData, X_STATUS_SUCCESS);
  CHECK(existing->entry() == f.root);
  auto child = f.Open(nullptr, std::string(f.kVolume) + "\\Cache\\child.bin",
                      FileDisposition::kOpen, FileAccess::kGenericRead,
                      X_STATUS_SUCCESS, false, true);
  std::array<uint8_t, 5> data{};
  size_t count = 0;
  CHECK(child->ReadSync(data, 0, &count) == X_STATUS_SUCCESS);
  CHECK(count == data.size());
  CHECK(std::string(data.begin(), data.end()) == "cache");
}

TEST_CASE("Folder roots do not require a guest parent placeholder",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  REQUIRE(std::filesystem::create_directory(f.path / "standalone"));
  auto* standalone = f.Mount("\\Device\\Standalone", f.path / "standalone", false);
  auto file = f.Open(nullptr, "\\Device\\Standalone\\", FileDisposition::kOpen,
                     FileAccess::kFileReadData, X_STATUS_SUCCESS);
  CHECK(file->entry()->device() == standalone);
  // The normal HDD fixture above also proves a root under a NullDevice,
  // unlike the existing nested-host-folder test.
  CHECK(f.root->parent() == nullptr);
  CHECK(f.fs.ResolvePath("\\Device\\Harddisk0")->device() != f.volume);
}

TEST_CASE("Creating an existing folder root reports a collision",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  for (const auto& path : {std::string(f.kVolume),
                           std::string(f.kVolume) + "\\", std::string("HDD:"),
                           std::string("HDD:\\")}) {
    CAPTURE(path);
    auto file = f.Open(nullptr, path, FileDisposition::kCreate,
                       FileAccess::kFileReadData,
                       X_STATUS_OBJECT_NAME_COLLISION);
    CHECK(f.fs.ResolvePath(f.kVolume) == f.root);
    CHECK(std::filesystem::exists(f.path / "hdd" / "Cache" / "child.bin"));
  }
}

TEST_CASE("Replacing a mounted or handle-relative root never destroys it",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  for (auto disposition : {FileDisposition::kSuperscede,
                            FileDisposition::kOverwrite,
                            FileDisposition::kOverwriteIf}) {
    CAPTURE(int(disposition));
    for (const auto& path : {std::string(f.kVolume),
                             std::string(f.kVolume) + "\\", std::string("HDD:"),
                             std::string("HDD:\\")}) {
      CAPTURE(path);
      auto file = f.Open(nullptr, path, disposition, FileAccess::kFileReadData,
                         X_STATUS_ACCESS_DENIED);
    }
    auto file = f.Open(f.root, "", disposition, FileAccess::kFileReadData,
                       X_STATUS_ACCESS_DENIED);
    CHECK(f.fs.ResolvePath(f.kVolume) == f.root);
    CHECK(std::filesystem::is_directory(f.path / "hdd"));
    CHECK(filesystem::ReadAllText(f.path / "hdd" / "Cache" / "child.bin") ==
          "cache");
  }
}

TEST_CASE("Read-only folder roots reject requested write rights without downgrade",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  REQUIRE(std::filesystem::create_directory(f.path / "readonly"));
  auto* readonly = f.Mount("\\Device\\ReadOnly", f.path / "readonly", true);
  REQUIRE(f.fs.RegisterSymbolicLink("RO:", "\\Device\\ReadOnly"));
  auto read = f.Open(nullptr, "RO:\\", FileDisposition::kOpen,
                     FileAccess::kFileReadData, X_STATUS_SUCCESS);
  CHECK(read->entry()->device() == readonly);
  for (uint32_t rights : {FileAccess::kGenericWrite, FileAccess::kGenericAll,
                           FileAccess::kFileWriteData,
                           FileAccess::kFileAppendData,
                           FileAccess::kFileWriteAttributes}) {
    CAPTURE(rights);
    for (const auto* name : {"\\Device\\ReadOnly", "RO:", "RO:\\"}) {
      auto denied = f.Open(nullptr, name, FileDisposition::kOpen, rights,
                           X_STATUS_ACCESS_DENIED);
    }
    auto denied = f.Open(read->entry(), "", FileDisposition::kOpen, rights,
                         X_STATUS_ACCESS_DENIED);
  }
  CHECK(std::filesystem::is_empty(f.path / "readonly"));
}

TEST_CASE("Root-relative reopening and child lookup keep the supplied tree",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  auto root = f.Open(nullptr, "HDD:", FileDisposition::kOpen,
                     FileAccess::kFileReadData, X_STATUS_SUCCESS);
  auto reopened = f.Open(root->entry(), "", FileDisposition::kOpen,
                         FileAccess::kFileReadData, X_STATUS_SUCCESS);
  CHECK(reopened->entry() == root->entry());
  auto child = f.Open(root->entry(), "Cache\\child.bin", FileDisposition::kOpen,
                      FileAccess::kFileReadData, X_STATUS_SUCCESS, false, true);
  CHECK(child->entry()->device() == f.volume);
  auto denied = f.Open(root->entry(), "HDD:", FileDisposition::kOpen,
                       FileAccess::kFileReadData, X_STATUS_OBJECT_NAME_NOT_FOUND);
  auto not_file = f.Open(nullptr, "HDD:", FileDisposition::kOpen,
                         FileAccess::kFileReadData, X_STATUS_FILE_IS_A_DIRECTORY,
                         false, true);
}

TEST_CASE("An opened mounted root pins its device and blocks normal unmount",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  auto file = f.Open(nullptr, std::string(f.kVolume) + "\\",
                     FileDisposition::kOpen, FileAccess::kFileReadData,
                     X_STATUS_SUCCESS);
  std::weak_ptr<Device> owner = file->retained_device();
  REQUIRE_FALSE(owner.expired());
  CHECK_FALSE(f.fs.UnregisterDevice(f.kVolume));
  CHECK(f.fs.ResolvePath(f.kVolume) == file->entry());
  f.fs.Clear();
  CHECK_FALSE(owner.expired());
  CHECK(file->entry()->device() == file->retained_device().get());
  file.reset();
  CHECK(owner.expired());
}

TEST_CASE("An exact folder mount supersedes a legacy raw placeholder",
          "[vfs][mounted_root]") {
  MountedRootFixture f(true);
  auto* raw_parent = f.fs.ResolvePath("\\Device\\Harddisk0");
  REQUIRE(raw_parent);
  auto* placeholder = raw_parent->GetChild("Partition1");
  REQUIRE(placeholder);
  REQUIRE(dynamic_cast<NullDevice*>(placeholder->device()));
  REQUIRE(placeholder != f.root);
  for (const auto& path : {std::string(f.kVolume),
                           std::string(f.kVolume) + "\\", std::string("HDD:"),
                           std::string("HDD:\\")}) {
    CAPTURE(path);
    REQUIRE(f.fs.ResolvePath(path) == f.root);
    auto file = f.Open(nullptr, path, FileDisposition::kOpen,
                       FileAccess::kFileReadData, X_STATUS_SUCCESS);
    CHECK(file->entry() == f.fs.ResolvePath(path));
    CHECK(file->retained_device().get() == f.volume);
  }
  // Namespace authority does not delete or upgrade the old raw tree itself.
  CHECK(raw_parent->GetChild("Partition1") == placeholder);
  auto raw = f.Open(nullptr, "\\Device\\Harddisk0\\Partition0",
                    FileDisposition::kOpen, FileAccess::kFileReadData,
                    X_STATUS_SUCCESS, false, true);
  CHECK(raw->entry() == raw_parent->GetChild("Partition0"));
  CHECK(raw->entry()->device() == raw_parent->device());
  // A relative handle still names its supplied raw tree, not global mounts.
  auto relative = f.Open(raw_parent, "Partition1", FileDisposition::kOpen,
                         FileAccess::kFileReadData, X_STATUS_SUCCESS, false,
                         true);
  CHECK(relative->entry() == placeholder);
}

TEST_CASE("Raw placeholders and missing partitions do not become folder roots",
          "[vfs][mounted_root]") {
  MountedRootFixture f;
  auto raw = f.Open(nullptr, "\\Device\\Harddisk0\\Partition0",
                    FileDisposition::kOpen, FileAccess::kFileReadData,
                    X_STATUS_SUCCESS, false, true);
  CHECK(dynamic_cast<NullDevice*>(raw->entry()->device()) != nullptr);
  std::array<uint8_t, 1> byte{0xA5};
  size_t count = 77;
  CHECK(raw->ReadSync(byte, 0, &count) == X_STATUS_NOT_SUPPORTED);
  CHECK(count == 0);
  CHECK(byte[0] == 0xA5);
  auto missing = f.Open(nullptr, "\\Device\\Harddisk0\\Partition77\\",
                        FileDisposition::kOpen, FileAccess::kFileReadData,
                        X_STATUS_OBJECT_NAME_NOT_FOUND);
  CHECK(f.fs.ResolvePath("\\Device\\Harddisk0\\Partition77") == nullptr);
  CHECK_FALSE(std::filesystem::exists(f.path / "hdd" / "Partition77"));
}
}  // namespace xe::vfs::test
#endif  // !XE_PLATFORM_WIN32
