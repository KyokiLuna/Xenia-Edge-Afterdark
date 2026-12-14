/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_CONTENT_MANAGER_H_
#define XENIA_KERNEL_XAM_CONTENT_MANAGER_H_

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "xenia/base/content_mutation_owner.h"
#include "xenia/base/host_storage.h"
#include "xenia/base/managed_volume_authority.h"
#include "xenia/base/media_reference_store.h"
#include "xenia/base/managed_media_copy_owner.h"
#include "xenia/base/memory.h"
#include "xenia/base/mutex.h"
#include "xenia/kernel/util/crypto_utils.h"
#include "xenia/base/profile_intent_owner.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/base/string_key.h"
#include "xenia/base/string_util.h"
#include "xenia/kernel/xam/content_source.h"
#include "xenia/kernel/xam/profile_account_snapshot.h"
#include "xenia/title_catalog.h"
#include "xenia/vfs/entry.h"
#include "xenia/xbox.h"

#include "xenia/base/content_package_tree.h"

namespace xe {
namespace kernel {
class KernelState;
}  // namespace kernel
namespace vfs {
class XContentReadBacking;
class Device;
class SymbolicLinkToken;
enum class DeviceRetirementPolicy;
class XContentContainerDevice;
class ManagedFileService;
}  // namespace vfs
}  // namespace xe

namespace xe {
namespace kernel {
class NativeContentTransferStorage;
namespace xam {

class ProfileManager;
class ProfileAccountSnapshot;
namespace test {
class ProfileSettingsReadTestAccess;
class InitialPackagePublicationTestAccess;
}  // namespace test
// Issued only by the actual CM/source selection. Retains the package admission
// through the caller's cache handoff. Destruction only releases owned claims;
// it never retries, publishes, cancels or invokes a callback.
class ProfilePackageDeletion final {
 public:
  struct Outcome {
    std::error_code error;
    bool complete = false, genuinely_absent = false, durable_pending = false;
  };
  ~ProfilePackageDeletion();
  Outcome Advance() noexcept;
  const ContentSourceState& source() const noexcept;
  uint64_t xuid() const noexcept;
 private:
  friend class ContentManager;
  struct Data;
  explicit ProfilePackageDeletion(std::shared_ptr<Data>);
  std::shared_ptr<Data> data_;
};

// If set in XCONTENT_AGGREGATE_DATA, will be substituted with the running
// titles ID
// TODO: check if actual x360 kernel/xam has a value similar to this
constexpr uint32_t kCurrentlyRunningTitleId = 0xFFFFFFFF;

// This bit of a content file name's first byte marks content shared under XUID
// 0, stored under the name without it.
constexpr uint8_t kSharedContentFileNameBit = 0x80;

struct XCONTENT_DATA {
  be<uint32_t> device_id;         // 0x0 sz:0x4
  be<XContentType> content_type;  // 0x4 sz:0x4
  union {
    // this should be be<uint16_t>, but that stops copy constructor being
    // generated...
    uint16_t uint[128];
    char16_t chars[128];
  } display_name_raw;  // 0x8 sz:0x100

  char file_name_raw[42];  // 0x108 sz:0x2A

  // Some games use this padding field as a null-terminator, as eg.
  // DLC packages usually fill the entire file_name_raw array
  // Not every game sets it to 0 though, so make sure any file_name_raw reads
  // only go up to 42 chars!
  uint8_t padding[2];  // 0x132 sz: 0x2

  bool operator==(const XCONTENT_DATA& other) const {
    // Package is located via device_id/content_type/file_name, so only need to
    // compare those
    return device_id == other.device_id && content_type == other.content_type &&
           file_name() == other.file_name();
  }

  std::u16string display_name() const {
    return load_and_swap<std::u16string>(display_name_raw.uint);
  }

  std::string file_name() const {
    std::string value;
    value.assign(file_name_raw, strnlen(file_name_raw, countof(file_name_raw)));
    return value;
  }

  void set_display_name(const std::u16string_view value) {
    // Some games (e.g. 584108A9) require multiple null-terminators for it to
    // read the string properly, blanking the array should take care of that

    std::fill_n(display_name_raw.chars, countof(display_name_raw.chars), 0);
    string_util::copy_and_swap_truncating(display_name_raw.chars, value,
                                          countof(display_name_raw.chars));
  }

  void set_file_name(const std::string_view value) {
    std::fill_n(file_name_raw, countof(file_name_raw), 0);
    string_util::copy_maybe_truncating<string_util::Safety::IKnowWhatIAmDoing>(
        file_name_raw, value, xe::countof(file_name_raw));

    // Some games rely on padding field acting as a null-terminator...
    padding[0] = padding[1] = 0;
  }
};
static_assert_size(XCONTENT_DATA, 0x134);

struct XCONTENT_AGGREGATE_DATA : XCONTENT_DATA {
  be<uint64_t> xuid;  // some titles store XUID here?
  be<uint32_t> title_id;

  XCONTENT_AGGREGATE_DATA() = default;
  XCONTENT_AGGREGATE_DATA(const XCONTENT_DATA& other) {
    device_id = other.device_id;
    content_type = other.content_type;
    set_display_name(other.display_name());
    set_file_name(other.file_name());
    padding[0] = padding[1] = 0;
    xuid = 0;
    title_id = kCurrentlyRunningTitleId;
  }

  bool operator==(const XCONTENT_AGGREGATE_DATA& other) const {
    // Package is located via device_id/title_id/content_type/file_name, so only
    // need to compare those
    return device_id == other.device_id && title_id == other.title_id &&
           content_type == other.content_type &&
           file_name() == other.file_name();
  }
};
static_assert_size(XCONTENT_AGGREGATE_DATA, 0x148);

struct XCONTENT_DATA_MEDIA {
  be<uint8_t> series_id[0x10];  // 0x0 sz:0x10
  be<uint8_t> seasonid[0x10];   // 0x10 sz:0x10
  be<uint16_t> season_number;   // 0x20 sz:0x2
  be<uint16_t> episode_number;  // 0x22 sz:0x2
};
static_assert_size(XCONTENT_DATA_MEDIA, 0x24);

struct XCONTENT_DATA_AVATAR_ASSET {
  be<uint32_t> subcategory;           // 0x0 sz:0x4
  be<int32_t> colorizable;            // 0x4 sz:0x4
  be<uint8_t> asset_id[0x10];         // 0x8 sz:0x10
  be<uint8_t> skeleton_version_mask;  // 0x18 sz:0x1
};
static_assert_size(XCONTENT_DATA_AVATAR_ASSET, 0x1C);

enum XCONTENT_INTERNAL_FLAGS : uint32_t {
  Partial = 0x00000001,
  Corrupt = 0x00000002,
  KinectEnabled = 0x00000004,
  DeepLinkSupported = 0x00000008,
  DisableNetworkStorage = 0x00000010,
  MoveOnlyTransfer = 0x00000020,
  DeviceTransfer = 0x00000040,
  ProfileTransfer = 0x00000080,
};

struct XCONTENT_DATA_INTERNAL : XCONTENT_DATA {  // 0x0 sz:0x134
  be<uint32_t> category;                         // 0x134 sz:0x4
  be<uint64_t> xuid;                             // 0x138 sz:0x8
  be<uint32_t> title_id;                         // 0x140 sz:0x4
  be<uint32_t> license_mask;                     // 0x144 sz:0x4

  // added in V4532 0x148
  be<uint64_t> content_size;  // 0x148 sz:0x8

  // added in NXE
  be<uint64_t> creation_time;  // 0x150 sz:0x8 FILETIME
  char16_t title_name[0x40];   // 0x158 sz:0x80

  // compiler does not like
  // union {
  // XCONTENT_DATA_AVATAR_ASSET avatar_content_data;  // 0x1D8 sz:0x1C
  // XCONTENT_DATA_MEDIA media_content_data;          // 0x1D8 sz:0x24
  //};
  be<uint8_t> padding[0x24];                  // 0x1D8 sz:0x1C
  be<XCONTENT_INTERNAL_FLAGS> xcontent_flag;  // 0x1FC sz:0x04

  XCONTENT_DATA_INTERNAL() = default;
  XCONTENT_DATA_INTERNAL(const XCONTENT_DATA& other) {
    device_id = other.device_id;
    content_type = other.content_type;
    set_display_name(other.display_name());
    set_file_name(other.file_name());
    padding[0] = padding[1] = 0;
    xuid = 0;
    title_id = kCurrentlyRunningTitleId;
  }

  bool operator==(const XCONTENT_DATA_INTERNAL& other) const {
    // Package is located via device_id/title_id/content_type/file_name, so only
    // need to compare those
    return device_id == other.device_id && title_id == other.title_id &&
           content_type == other.content_type &&
           file_name() == other.file_name();
  }
};
static_assert_size(XCONTENT_DATA_INTERNAL, 0x200);

inline XCONTENT_AGGREGATE_DATA ProjectInternalContentIdentity(
    const XCONTENT_DATA_INTERNAL& source) {
  XCONTENT_AGGREGATE_DATA result{};
  static_cast<XCONTENT_DATA&>(result) = source;
  result.xuid = source.xuid;
  result.title_id = source.title_id;
  return result;
}

// FILETIMEs and the size in bytes.
struct ContentAttributes {
  uint64_t creation_time;
  uint64_t last_access_time;
  uint64_t last_write_time;
  uint64_t size;
};

// Immutable catalog presentation plus a weak source-generation proof. A UI
// row must never retain an MVA/source flock across a title/Kernel restart.
struct ContentCatalogLocation {
  XCONTENT_AGGREGATE_DATA descriptor{};
  std::string source_id;
  std::u16string source_name;
  uint32_t device_id = 0;
  uint64_t source_generation = 0;
  std::filesystem::path package_path;
  bool directory = false, read_only = true;
  ContentAttributes attributes{};
 private:
  friend class ContentManager;
  std::weak_ptr<const filesystem::ConsoleStorageVolume> volume_identity_;
};

// Optional host UI filter, checked against the original opened header.
struct ContentImportTarget {
  uint32_t device_id = 1;
  uint32_t title_id = 0;
  uint64_t owner_xuid = 0;
  std::vector<XContentType> content_types;
  std::optional<uint32_t> expected_title_version;
};

struct ContentImportSummary {
  XCONTENT_AGGREGATE_DATA descriptor{};
  std::filesystem::path package_path, header_path;
  std::string source_id;
  std::u16string source_name;
  uint64_t bytes = 0;
  std::vector<uint8_t> icon;
};

// One actual borrowed-mount call only. Copied after its real joined work;
// numeric owner tokens are observations, never retained pointers/authority.
struct BorrowedContentMountDiagnostic {
  enum Stage : uint32_t { kEntry=1,kRootClaim,kCaptureSource,kCaptureClaim,
    kCaptureDirectory,kCaptureFile,kCaptureHeader,kCaptureCurrent,kPrepare,
    kContainerBind,kContainerParse,kPublishVolume,kPrepareParent,kRegistration,kCommit };
  uint32_t stage=0,failure_stage=0,line=0,failure_result=0,result=0;
  uint32_t available=0,evaluated=0,predicate_true=0,readonly=0,native_status=0;
  uint64_t transferred=0;
  uint64_t readers=0,source_generation=0,source=0,volume=0,parent=0,certificate=0;
  filesystem::HostStorageFailureObservation storage;
  void At(Stage value) noexcept {stage=value;}
  void Fail(uint32_t at,uint32_t value) noexcept {
    if(failure_stage || !value)return;
    failure_stage=stage;line=at;failure_result=value;
  }
  uint32_t Returned(uint32_t at,uint32_t value) noexcept {
    result=value;available|=256;Fail(at,value);return value;
  }
};
class ContentPackage {
 public:
  // root_path is a directory inside the package to mount at, empty for the
  // package root.
  ContentPackage(KernelState* kernel_state, const std::string_view root_name,
                 const XCONTENT_AGGREGATE_DATA& data,
                 const std::filesystem::path& package_path,
                 const std::string_view root_path, bool read_only,
                 std::shared_ptr<filesystem::HostStorageRoot> storage,
                 std::shared_ptr<const filesystem::ConsoleStorageVolume> volume);
  ~ContentPackage();

  void LoadPackageLicenseMask(const std::filesystem::path header_path);

  const XCONTENT_AGGREGATE_DATA& GetPackageContentData() const {
    return content_data_;
  }

  const uint32_t GetPackageLicense() const { return license_; }

  bool is_mounted() const { return mounted_; }
  bool is_prepared() const;

  // Ends in a separator, so it prefixes only this package's entries.
  const std::string& device_path() const { return device_path_; }

  const std::filesystem::path& package_path() const { return package_path_; }

 private:
  ContentPackage(KernelState* kernel_state, const std::string_view root_name,
                 const XCONTENT_AGGREGATE_DATA& data,
                 const std::string_view root_path,
                 std::shared_ptr<const filesystem::ConsoleStorageVolume> volume);

  friend class ContentManager;
  ContentPackage(KernelState*, std::string_view, const XCONTENT_AGGREGATE_DATA&,
      const std::filesystem::path&, std::string_view,
      std::unique_ptr<vfs::XContentReadBacking>,
      std::shared_ptr<const filesystem::ConsoleStorageVolume> volume);
  void MountHostPath(const std::filesystem::path& package_path, bool read_only,
                     std::shared_ptr<filesystem::HostStorageRoot> storage = {});
  void MountContainer(std::unique_ptr<vfs::XContentContainerDevice> device,
                      const std::string_view name);

  // Outlives storage release/unmount and owns only cached admission metadata.
  // Its state is independent of the manager wrapper (no raw-owner callback).
  std::shared_ptr<void> package_admission_;
  KernelState* kernel_state_;
  std::string root_name_;
  std::string device_path_;
  std::filesystem::path package_path_;
  XCONTENT_AGGREGATE_DATA content_data_;
  uint32_t license_;
  bool mounted_ = false, link_owned_ = false;
  // Owned borrowed-source identity, captured before any host I/O. Prepared
  // mounts are not public until the manager commits device/link/map together.
  std::shared_ptr<vfs::Device> mount_parent_;
  std::shared_ptr<const filesystem::HostStorageRoot> mount_source_certificate_;
  bool closing_ = false, close_draining_ = false, handles_released_ = false;
  std::string root_path_;
  std::shared_ptr<const vfs::SymbolicLinkToken> published_link_;
  std::weak_ptr<vfs::Device> registered_device_;
  void PublishMount(std::unique_ptr<vfs::Device>);
  struct PreparedMount;
  std::unique_ptr<PreparedMount> prepared_;
  // Parser failure is the default; successful preparation requires the capsule.
  X_RESULT prepare_result_ = X_ERROR_FILE_CORRUPT;
  // Non-owning only inside PrepareBorrowedPackage's joined host closure.
  BorrowedContentMountDiagnostic* mount_diagnostic_ = nullptr;
  std::shared_ptr<const filesystem::ConsoleStorageVolume> volume_;
  std::optional<ContentSourceState> source_;
};

class InitialProfileStfsMount;
class ContentManager {
  struct PackageAdmission;
  struct PackageSelection;

 public:
  bool RegisterManagedSource(ContentSource);
  bool RegisterRequiredManagedSource(ContentSource);
  // Publish the actual managed volume and its Content child as one namespace
  // transaction. Exact source/MVA identity, explicit guest roots and prepared
  // parent ownership are captured before commit; no guest path chooses a root.
  X_STATUS MountManagedSourceDevices(const std::string& source_id);
  std::error_code RenameStorageDevice(uint32_t device_id, std::u16string_view);
  // Rebuild one idle managed Content child through the same actual source and
  // registered volume edge. Busy/foreign/replaced views remain unchanged.
  X_STATUS RefreshManagedContentView(const std::string& source_id);
  bool managed_sources_ready() const;
  std::shared_ptr<const filesystem::ProfileIntentOwner> ProfileIntents(
      const std::string& source_id) const;
  std::shared_ptr<const filesystem::ManagedVolumeAuthority> Volume(
      const std::string& source_id) const;
  // Owned synchronous backend operation. No guest Task, overlap, scheduler or
  // native FE raw formatter is manufactured here. Dropped handles remain
  // recoverable from this manager's pending map until explicit completion.
  class ManagedFormat final {
   public:
    ~ManagedFormat();
    ManagedFormat(const ManagedFormat&) = delete;
    ManagedFormat& operator=(const ManagedFormat&) = delete;
    filesystem::ManagedDeviceFormatReceipt Execute();
    std::error_code Resume();
    void Cancel();
   private:
    friend class ContentManager;
    struct Impl;
    struct Owners;
    ManagedFormat(std::shared_ptr<Impl>, std::shared_ptr<Owners>);
    std::error_code PublishReady();
    std::shared_ptr<Impl> impl_;
    std::shared_ptr<Owners> owners_;
  };
  // Requires the runtime's actual ProfileManager to reserve an idle namespace.
  // A storage-only manager has no guest/profile runtime by construction.
  std::unique_ptr<ManagedFormat> BeginIdleManagedFormat(
      const std::string& source_id, std::error_code&);
  // Exact expected registry generation, retained through final admission.
  std::unique_ptr<ManagedFormat> BeginIdleManagedFormat(
      std::shared_ptr<const ManagedFormatSourceProof>, std::error_code&);
  std::unique_ptr<ManagedFormat> CapturePendingManagedFormat(
      const std::string& source_id, std::error_code&);
  // Explicit restart recovery of an already registered producer configuration;
  // does not create roots, recover silently or publish an unfinished owner.
  std::unique_ptr<ManagedFormat> InspectManagedFormatRecovery(
      const std::string& source_id, std::error_code&);
  struct ReadOnlyCatalogTag {};
  // Exact-ID physical discovery only. No managed marker, private owner or
  // native physical-volume publication is created by this mode.
  ContentManager(ReadOnlyCatalogTag, const std::filesystem::path& root_path);
  // Storage authority and optional guest execution context are independent.
  // A null/invalid storage context fails required managed-source admission.
  ContentManager(
      std::shared_ptr<const filesystem::ManagedStorageContext> storage_context,
      const std::filesystem::path& root_path,
      KernelState* guest_runtime = nullptr);
  ~ContentManager();

  struct MediaReferenceInfo {
    std::string id, name;
    bool folder = false, active = false;
    std::error_code error;
    bool managed_copy = false;
  };
  struct MediaReferenceResult {
    std::string id;
    bool persisted = false, durable = false, active = false, removed = false;
    std::error_code error;
    bool pending = false;
  };
  // Actual host lifecycle Producer must retain this manager while these
  // synchronous operations run. Never call under GCRC or a guest callback.
  std::vector<MediaReferenceInfo> RestoreMediaReferences(
      vfs::VirtualFileSystem&, std::error_code&);
  MediaReferenceResult AddMediaReference(
      const std::vector<std::filesystem::path>&, bool folder,
      vfs::VirtualFileSystem&);
  MediaReferenceResult RemoveMediaReference(std::string_view id,
                                            vfs::VirtualFileSystem&);
  MediaReferenceResult AddMediaCopy(
      const std::vector<std::filesystem::path>&, bool folder,
      vfs::VirtualFileSystem&, const std::atomic<bool>* canceled);
  MediaReferenceResult RemoveMediaCopy(std::string_view id,
                                       vfs::VirtualFileSystem&);
  ContentSourceRegistry& sources() { return sources_; }
  const ContentSourceRegistry& sources() const { return sources_; }

  std::vector<XCONTENT_AGGREGATE_DATA> ListContent(
      const uint32_t device_id, const uint64_t xuid, const uint32_t title_id,
      const XContentType content_type) const;

  // The users with content stored on the hard drive, the titles with content
  // stored on the device for a user and the content types a title has there,
  // for listing content across titles.
  std::vector<uint64_t> ListContentXuids(uint32_t device_id = 1) const;
  std::vector<uint32_t> ListContentTitleIds(const uint32_t device_id,
                                            const uint64_t xuid) const;
  std::vector<XContentType> ListContentTypes(const uint32_t device_id,
                                             const uint64_t xuid,
                                             const uint32_t title_id) const;
  struct LibraryContentProjection {
    std::shared_ptr<const std::vector<TitleCatalogVariant>> catalog;
    std::vector<XCONTENT_AGGREGATE_DATA> rows;
    std::unordered_set<std::string> represented_families;
  };
  LibraryContentProjection ListLibraryContent(
      std::optional<XContentType> content_type = std::nullopt) const;
  // Success with no variant denotes an ordinary package. An invalid or stale
  // XLIB record returns an error before any ordinary path is considered.
  X_RESULT ResolveLibraryContent(const XCONTENT_AGGREGATE_DATA& data,
                                 std::optional<TitleCatalogVariant>& variant) const;
  // Matches exact physical variants already resolved by the UI snapshot.
  // Neither config state nor source package bytes are modified here.
  std::optional<TitleCatalogVariant>
  LibraryContentVariant(uint64_t xuid, const XCONTENT_AGGREGATE_DATA &data);
  bool LibraryReplacesPhysicalContent(uint64_t xuid,
                                      const XCONTENT_AGGREGATE_DATA& data,
                                      const LibraryContentProjection& projection);
  X_RESULT ResolveGuestContentPath(uint64_t xuid,
                                    const XCONTENT_AGGREGATE_DATA& data,
                                    bool for_write, std::string& path);

  std::vector<XCONTENT_AGGREGATE_DATA> ListContentODD(
      const uint32_t device_id, const uint64_t xuid, const uint32_t title_id,
      const XContentType content_type) const;

  std::unique_ptr<ContentPackage> ResolvePackage(
      const std::string_view root_name, const uint64_t xuid,
      const XCONTENT_AGGREGATE_DATA& data, const uint32_t disc_number = -1);

  // What any request for the content fails with because of its file name.
  X_RESULT CheckPackageName(const uint64_t xuid,
                            const XCONTENT_AGGREGATE_DATA& data);
  bool ContentExists(const uint64_t xuid, const XCONTENT_AGGREGATE_DATA& data);
  X_RESULT FlushContent(std::string_view root_name);
  X_RESULT WriteContentHeaderFile(const uint64_t xuid,
                                  XCONTENT_AGGREGATE_DATA data);
  X_RESULT ReadContentHeaderFile(const std::filesystem::path& package_path,
                                 const uint64_t xuid, const uint32_t title_id,
                                 XContentType content_type,
                                 XCONTENT_AGGREGATE_DATA& data) const;
  // Makes the package without mounting it.
  X_RESULT CreatePackage(const uint64_t xuid,
                         const XCONTENT_AGGREGATE_DATA& data);
  X_RESULT CreatePackage(uint64_t xuid, const XCONTENT_AGGREGATE_DATA& data,
                         std::optional<uint32_t> create_flags);
  // Complete initial tree and Header share the same durable creation owner.
  // No member is exposed through an empty public package before completion.
  // The original profile creation task retains this exact transaction before
  // its directory operations. The claim outlives the backing and source.
  class NativeInitialProfileCreation final {
   public:
    std::shared_ptr<InitialProfileStfsMount> backing() const;
   private:
    friend class ContentManager;
    NativeInitialProfileCreation(std::shared_ptr<PackageAdmission>, ContentSourceState,
        std::filesystem::path, std::shared_ptr<vfs::Device>, uint64_t xuid,
        std::vector<filesystem::ContentPackageInitialMember>, uint64_t declared_creation,
        std::optional<util::AccountPayload> expected_account);
    const std::shared_ptr<PackageAdmission> claim_;
    const ContentSourceState source_;
    const std::filesystem::path relative_;
    const std::shared_ptr<vfs::Device> parent_;
    const uint64_t xuid_, declared_creation_;
    const std::optional<util::AccountPayload> expected_account_;
    mutable std::mutex mutex_;
    std::vector<filesystem::ContentPackageInitialMember> members_;
    std::shared_ptr<InitialProfileStfsMount> backing_;
    std::shared_ptr<vfs::ManagedFileService> raw_policy_;
  };
  std::shared_ptr<NativeInitialProfileCreation> PrepareNativeInitialProfile(
      const ContentSourceState&, uint64_t xuid,
      std::vector<filesystem::ContentPackageInitialMember>,
      uint64_t declared_creation, X_STATUS&,
      std::optional<util::AccountPayload> expected_account = {});
  // Called by the original raw open while its real guest directory
  // operations are visible. The returned context travels into ordinary VFS.
  X_STATUS AdmitNativeInitialRawOpen(NativeInitialProfileCreation&, vfs::FileOpenContext&);
  X_STATUS PublishNativeInitialProfile(NativeInitialProfileCreation&, bool* durable);
  X_RESULT CreateInitialPackage(
      uint64_t xuid, const XCONTENT_AGGREGATE_DATA& data,
      std::span<const filesystem::ContentPackageInitialMember> members,
      std::optional<ContentSourceState> expected_source = {},
      bool* durable = nullptr);
  X_RESULT CreateContent(const std::string_view root_name, const uint64_t xuid,
                         const XCONTENT_AGGREGATE_DATA& data);
  X_RESULT CreateContent(std::string_view root_name, uint64_t xuid,
                         const XCONTENT_AGGREGATE_DATA& data,
                         uint32_t create_flags);
  // Empties the package but for its thumbnail.
  X_RESULT TruncateContent(const uint64_t xuid,
                           const XCONTENT_AGGREGATE_DATA& data);
  X_RESULT OpenContent(const std::string_view root_name, const uint64_t xuid,
                       const XCONTENT_AGGREGATE_DATA& data,
                       uint32_t& content_license,
                       const uint32_t disc_number = -1);
  // Examine an update's exact backing before publishing the title's UPDATE:.
  // Rejected candidates never appear in the guest namespace.
  class PreparedTitleUpdate {
   public:
    ~PreparedTitleUpdate();
    vfs::Entry* ResolveMember(std::string_view path) const;
    uint32_t media_id() const { return media_id_; }

   private:
    friend class ContentManager;
    PreparedTitleUpdate();
    std::unique_ptr<PackageSelection> selection_;
    std::shared_ptr<ContentPackage> package_;
    std::shared_ptr<vfs::Device> device_;
    std::string relative_root_;
    uint32_t media_id_ = 0;
  };
  std::unique_ptr<PreparedTitleUpdate> PrepareTitleUpdate(
      const XCONTENT_AGGREGATE_DATA&, uint32_t disc_number);
  std::vector<std::string> ListCachedTitleUpdates(uint32_t device_id) const;
  struct CachedTitleUpdate {
    XCONTENT_AGGREGATE_DATA descriptor{};
    std::string guest_path;
    std::u16string source_name;
    uint64_t revision = 0;
    uint32_t size = 0;
  };
  std::vector<CachedTitleUpdate> ListCachedTitleUpdateDetails(uint32_t title_id);
  // The guest descriptor address is meaningful only in its owning process.
  X_RESULT OpenCachedTitleUpdate(uint32_t process, uint32_t descriptor,
      uint32_t title_id, uint64_t key, CachedTitleUpdate&);
  X_RESULT CloseCachedTitleUpdate(uint32_t process, uint32_t descriptor,
                                   bool invalidate);
  bool ResetCachedTitleUpdates(bool all_types);
  std::unique_ptr<PreparedTitleUpdate> PrepareCachedTitleUpdate(
      std::string_view guest_path, uint32_t disc_number);
  X_RESULT MountTitleUpdate(std::unique_ptr<PreparedTitleUpdate>,
                            std::shared_ptr<vfs::Device>& device,
                            std::string& relative_root);
  // Mounts the package stored in a file under root_name, on the host or inside
  // another device such as the disc.
  X_RESULT OpenContentFile(std::string_view root_name, std::string_view path,
                           const ContentSourceState* expected_source = nullptr,
                           uint32_t overlapped = 0,
                           std::shared_ptr<vfs::Device>* opened_device = nullptr,
                           BorrowedContentMountDiagnostic* diagnostic = nullptr);
  X_RESULT CloseContent(const std::string_view root_name,
                        const vfs::Device* expected_device = nullptr);
  // No result means this alias is outside ContentManager ownership. An error
  // from a retained package still belongs to the host close operation.
  std::optional<X_RESULT> TryCloseContent(
      std::string_view root_name, const vfs::Device* expected_device = nullptr);
  // Closes the packages mounted from files on |device| before it goes away.
  X_RESULT ClosePackagesMountedFrom(const vfs::Device* device);
  // One VFS graph transaction for native/HLE/eject/runtime shutdown.
  X_STATUS RetireMountedDeviceTree(const std::shared_ptr<vfs::Device>&, bool include_root);
  X_RESULT GetContentThumbnail(const uint64_t xuid,
                               const XCONTENT_AGGREGATE_DATA& data,
                               std::vector<uint8_t>* buffer);
  // The package header's metadata, an XContentMetadata. Enumeration can
  // skip projecting embedded artwork because its row has no image fields.
  struct ContentListingMetadata {
    std::optional<uint32_t> catalog_effective;
    std::optional<uint32_t> installed_unrestricted;
    std::optional<ContentAttributes> projected_attributes;
  };
  X_RESULT GetContentMetadata(const uint64_t xuid,
                              const XCONTENT_AGGREGATE_DATA& data,
                              std::vector<uint8_t>* buffer,
                              bool include_catalog_artwork = true,
                              ContentListingMetadata* listing = nullptr);
  // The package's file times and size. A game's size includes its data files.
  X_RESULT GetContentAttributes(const uint64_t xuid,
                                const XCONTENT_AGGREGATE_DATA& data,
                                ContentAttributes* attributes);
  // Same physical read selection as the native catalog. Metadata is not write,
  // mount or format permission; action-time validation cannot remint identity.
  X_RESULT CaptureContentLocation(uint64_t xuid,
      const XCONTENT_AGGREGATE_DATA& data, ContentCatalogLocation& output);
  // For a selector whose original processing already chose one physical
  // source. Interpret the row in that generation without catalog overlays.
  X_RESULT CaptureRegisteredContentLocation(const ContentSourceState&,
      const XCONTENT_AGGREGATE_DATA&, ContentCatalogLocation&) const;
  bool IsContentLocationCurrent(const ContentCatalogLocation&) const;
  std::optional<uint8_t> ReadLegacySaveTransferFlags(
      const ContentCatalogLocation&) const;
  // Copy the captured physical record to the exact selected managed device.
  // The caller owns UI policy, task cancellation and the result delivery.
  X_RESULT CopyManagedContent(const ContentCatalogLocation&,
      const ContentSourceState& selected_destination,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      filesystem::ContentPackageTransferObserver* observer = nullptr);
  X_RESULT MoveManagedContent(const ContentCatalogLocation&,
      const ContentSourceState& selected_destination,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      filesystem::ContentPackageTransferObserver* observer = nullptr);
  // Owns only opened native input and exact managed destination authorities;
  // never retains this manager or a Kernel pointer after preparation.
  class PreparedImport final {
   public:
    ~PreparedImport();
    const ContentImportSummary& summary() const;
    std::error_code Execute(const std::atomic<bool>* canceled,
                            std::atomic<uint64_t>* progress);
    bool complete() const;
    bool recovery_pending() const;
   private:
    friend class ContentManager;
    struct State;
    explicit PreparedImport(std::unique_ptr<State>);
    std::unique_ptr<State> state_;
  };
  std::unique_ptr<PreparedImport> PrepareHostImport(
      const std::filesystem::path& input,
      const std::optional<ContentImportTarget>&,
      std::error_code&,
      filesystem::RetainedFileInput retained = {});
  X_RESULT SetContentThumbnail(const uint64_t xuid,
                               const XCONTENT_AGGREGATE_DATA& data,
                               std::vector<uint8_t> buffer);
  X_RESULT DeleteContent(const uint64_t xuid,
                         const XCONTENT_AGGREGATE_DATA& data);
  X_RESULT DeleteContent(uint64_t xuid, const XCONTENT_AGGREGATE_DATA& data,
                         std::optional<XCONTENT_DATA_INTERNAL>* removed);
  std::filesystem::path ResolveGameUserContentPath(const uint64_t xuid);
  // Includes prepare-only and closing roots, before namespace publication.
  bool IsRootTaken(std::string_view root_name) const;
  bool IsContentOpen(const std::filesystem::path& package_path) const;
  void CloseOpenedFilesFromContent(const ContentPackage& package);

  uint64_t GetContentTotalSpace() const;
  uint64_t GetContentFreeSpace() const;

 private:
  friend class ContentPackage;
  friend class ProfileManager;
  friend class ProfilePackageDeletion;
  friend class test::ProfileSettingsReadTestAccess;
  friend class test::InitialPackagePublicationTestAccess;
  std::error_code RepairLooseProfileHeader(const ProfileAccountSnapshot&);
  X_STATUS RepairLegacyProfileForNativeRead(
      const ContentSourceState&, const ProfileAccountSnapshot&,
      const LegacyProfileMetadataProducer&);
  std::shared_ptr<ProfilePackageDeletion> PrepareProfilePackageDeletion(
      const ContentSourceState&, uint64_t xuid, std::error_code&);
  std::shared_ptr<ProfilePackageDeletion> PrepareProfilePackageDeletion(
      const ContentSourceState&, uint64_t xuid, const std::filesystem::path&,
      std::error_code&);
  X_RESULT PreparePackageMount(ContentPackage&, std::unique_ptr<vfs::Device>);
  std::unique_ptr<ManagedFormat> BeginIdleManagedFormatExpected(
      const std::string&, std::shared_ptr<const ManagedFormatSourceProof>,
      std::error_code&);
  struct PackageMutationTarget {
    // Retain the exact volume, projection and source generation, not a new
    // writable source chosen after resolving an existing package elsewhere.
    ContentSourceState source;
    std::filesystem::path relative;
  };
  X_RESULT MutateContentPackage(uint64_t, const XCONTENT_AGGREGATE_DATA&, bool truncate,
                               std::optional<XCONTENT_DATA_INTERNAL>* removed = nullptr);
  X_RESULT ResolvePackageMutation(uint64_t xuid,
                                   const XCONTENT_AGGREGATE_DATA&,
                                   PackageMutationTarget&, bool retain_source = false);
  // Cached exact physical-path claims close the mount-publication race with
  // package retirement. Only resolved retained source paths enter this map;
  // no filesystem observation/provider callback occurs under GCRC.
  friend class ContentPackageSelectionTestAccess;
  struct PackageSelection {
    // Release the cached claim LAST, after all retained storage/FDs are gone.
    std::shared_ptr<PackageAdmission> claim;
    std::filesystem::path path;
    bool library = false, read_only = false;
    std::optional<ContentSourceState> source;
    std::shared_ptr<filesystem::HostStorageRoot> directory;
    std::unique_ptr<filesystem::FileHandle> file;
    std::optional<filesystem::FileHandleInfo> file_info;
  };
  std::unique_ptr<PackageSelection> CapturePackageSelection(
      uint64_t, const XCONTENT_AGGREGATE_DATA&, X_RESULT&);
  X_RESULT SelectPackageAt(PackageSelection&, std::filesystem::path, bool library,
      bool read_only, std::optional<ContentSourceState>);
  bool ValidatePackageSelection(const PackageSelection&) const;
  std::unique_ptr<ContentPackage> MountPackageSelection(
      std::string_view, const XCONTENT_AGGREGATE_DATA&, PackageSelection&, uint32_t);
  std::shared_ptr<vfs::HostPathDevice> CaptureTitleCacheVolume(
      const ContentSourceState&) const;
  struct PackageAdmissionState;
  std::shared_ptr<PackageAdmissionState> package_admissions_;
  std::shared_ptr<PackageAdmission> ClaimPackagePath(
      const std::filesystem::path&, bool mutation,
      BorrowedContentMountDiagnostic* diagnostic = nullptr);
  bool CanClaimPackagePath(const PackageAdmission&,
                           BorrowedContentMountDiagnostic*) const;
  friend class xe::kernel::NativeContentTransferStorage;
  X_RESULT TransferManagedContent(const ContentCatalogLocation&,
      const ContentSourceState&, bool move, const std::atomic<bool>*,
      std::atomic<uint64_t>*, filesystem::ContentPackageTransferObserver*,
      std::optional<uint8_t> probed_flags = {});
  std::array<std::shared_ptr<PackageAdmission>, 2> ClaimTransferPackages(
      const std::filesystem::path& source,
      const std::filesystem::path& destination, bool move);
  struct RootAdmission;
  std::unique_ptr<RootAdmission> ClaimRootName(std::string_view,
      BorrowedContentMountDiagnostic* diagnostic = nullptr);
  struct BorrowedPackageSelection;
  std::vector<std::string> ListVolumeCache(uint32_t device_id,
                                           bool all_types) const;
  X_RESULT InvalidateCachedTitleUpdate(const BorrowedPackageSelection&);
  void RetireCachedTitleUpdateDescriptors();
  std::unique_ptr<BorrowedPackageSelection> CaptureBorrowedPackage(
      std::string_view, X_RESULT&, const ContentSourceState* = nullptr,
      BorrowedContentMountDiagnostic* diagnostic = nullptr);
  std::unique_ptr<ContentPackage> PrepareBorrowedPackage(
      std::string_view, const XCONTENT_AGGREGATE_DATA&,
      BorrowedPackageSelection&, X_RESULT&, std::string_view root_path = {},
      BorrowedContentMountDiagnostic* diagnostic = nullptr);
  X_RESULT CommitPreparedContent(const RootAdmission&,
                                 const std::shared_ptr<ContentPackage>&,
      BorrowedContentMountDiagnostic* diagnostic = nullptr);
  X_RESULT ClosePackageTree(const std::shared_ptr<ContentPackage>&);
  X_STATUS RetireMountedDeviceTreeWithPolicy(
      const std::shared_ptr<vfs::Device>&, bool include_root,
      vfs::DeviceRetirementPolicy);
  std::optional<std::vector<uint8_t>> CaptureSpaData(
      const std::shared_ptr<vfs::Device>&);
  void ApplySpaData(std::span<uint8_t>);
  std::unordered_set<string_key_insensitive> pending_package_roots_;
  struct ContentFlush;
  // Entries with abandoned guest waiters remain bounded event/status records
  // until manager teardown. Completed entries retain no filesystem owner.
  std::mutex content_flush_mutex_;
  std::map<uint64_t, std::shared_ptr<ContentFlush>> content_flushes_;
  uint64_t next_content_flush_ = 1;
  X_STATUS PrepareNativeFolderPolicies(const ContentSourceState&,
      std::vector<std::shared_ptr<vfs::ManagedFileService>>&);
  std::shared_ptr<const filesystem::HostStorageSnapshotToken> AdoptCopiedProfile(
      const ContentSourceState&, const std::filesystem::path& package,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,
      std::error_code&);
  X_STATUS PrepareNativeFolderPolicy(const ContentSourceState&,
      const std::filesystem::path&,
      const std::shared_ptr<const filesystem::HostStorageSnapshotToken>&,
      const std::shared_ptr<const filesystem::HostStorageDirectoryIdentity>&,
      std::shared_ptr<vfs::ManagedFileService>&, bool allow_unsupported);
  X_STATUS PublishCommittedInitialPackage(const ContentSourceState&,
      const std::filesystem::path&, bool signed_folder,
      const filesystem::ContentMutationOwner::StreamPublicationCustody* = nullptr);
  X_RESULT PublishContentHeader(uint64_t, XCONTENT_AGGREGATE_DATA, bool create,
                               PackageSelection* created_selection = nullptr,
                               std::span<const filesystem::ContentPackageInitialMember>
                                   initial_members = {},
                               std::optional<ContentSourceState> expected_source = {},
                               bool* durable = nullptr,
                               std::optional<uint32_t> create_flags = {});
  // Resolve an auxiliary file through the same live source as its package.
  // Both paths are checked, including symlinks in Headers or thumbnail names.
  std::optional<std::filesystem::path> ResolveSourcePath(
      const std::filesystem::path& package_path,
      const std::filesystem::path& target_path, bool for_write,
      std::string_view source_id = {}) const;
  bool ReadPhysicalContentData(const std::filesystem::path& package_path,
                               uint64_t xuid, uint32_t title_id,
                               XContentType content_type,
                               XCONTENT_AGGREGATE_DATA& data,
                               std::string_view source_id) const;
  X_RESULT CreateMountedContent(std::string_view root_name, uint64_t xuid,
      const XCONTENT_AGGREGATE_DATA&, std::optional<uint32_t> create_flags);
  X_RESULT DescribeContentLocation(const ContentSourceState&,
      std::filesystem::path, XContentType, bool read_only,
      ContentCatalogLocation&) const;
  X_RESULT ReadContentHeaderFileFromSource(
      const std::filesystem::path& package_path, uint64_t xuid,
      uint32_t title_id, XContentType content_type,
      XCONTENT_AGGREGATE_DATA& data, std::string_view source_id,
      std::optional<uint8_t>* save_transfer_flags = nullptr) const;
  struct PackageSourcePath {
    std::string source_id;
    std::filesystem::path path;
  };
  std::vector<PackageSourcePath> ReadPackageRoots(
      uint32_t device_id, uint64_t xuid, uint32_t title_id,
      XContentType content_type) const;
  // X_ERROR_INVALID_NAME for a file name the file system refuses and
  // X_ERROR_PATH_NOT_FOUND for one that names no package.
  X_RESULT ResolvePackagePath(const uint64_t xuid,
                              const XCONTENT_AGGREGATE_DATA& data,
                              std::filesystem::path& path,
                              std::string* source_id = nullptr,
                              ContentSourceState* retained = nullptr,
                              // Original leaf under the SAME resolved parent,
                              // before final-link following; metadata only.
                              std::filesystem::path* relative_target = nullptr);
  X_RESULT ResolveWritePath(uint64_t xuid, const XCONTENT_AGGREGATE_DATA& data,
                            std::filesystem::path& path,
                            std::string* source_id = nullptr,
                            ContentSourceState* retained = nullptr);
  // Where a package is read from, which is the game library's release for a
  // record of ListLibraryContent.
  X_RESULT ResolveReadPath(const uint64_t xuid,
                           const XCONTENT_AGGREGATE_DATA& data,
                           std::filesystem::path& path, bool* library = nullptr,
                           bool* read_only = nullptr,
                           std::string* source_id = nullptr,
                           ContentSourceState* retained = nullptr,
                           PackageSelection* selecting = nullptr,
                           XCONTENT_AGGREGATE_DATA* resolved_record = nullptr);
  std::optional<ContentAttributes> ReadFolderProjectionAttributes(
      const ContentSourceState& source,
      const std::filesystem::path& package_path) const;
  std::string ResolveDiscPackageRoot(const uint64_t xuid, uint32_t title_id,
                                     const XContentType content_type) const;
  vfs::Entry* ResolveDiscPackage(const XCONTENT_AGGREGATE_DATA& data) const;
  // The folders named by 8 hex digits in the user's content folder on the
  // device, or in its folder for |title_id|, as title IDs and content types
  // are.
  std::vector<uint32_t> ListHexFolders(
      const uint32_t device_id, const uint64_t xuid,
      const std::optional<uint32_t> title_id) const;
  // Closes |package| and the packages mounted from files in it.

  std::unordered_set<uint32_t> FindPublisherTitleIds(
      const uint64_t xuid,
      uint32_t base_title_id = kCurrentlyRunningTitleId,
      uint32_t device_id = 1) const;


  bool ResolveTitleId(uint32_t& title_id) const;
  KernelState* kernel_state_ = nullptr;
  std::shared_ptr<const filesystem::ManagedStorageContext> storage_context_;
  std::filesystem::path root_path_;
  // Shared storage authority, independent of the ContentManager/Kernel wrapper.
  // Pending owned operations retain uncertainty but never borrow guest runtime.
  std::shared_ptr<ManagedFormat::Owners> managed_owners_;
  struct MediaOwner;
  bool EnsureMediaCopyRegistration(bool create, std::error_code&);
  std::unique_ptr<filesystem::ManagedMediaCopyOwner> OpenMediaCopyOwner(
      std::shared_ptr<const filesystem::MediaReferenceStore::WriterLease>,
      bool create, std::error_code&);
  MediaReferenceResult AddMediaSource(
      const std::vector<std::filesystem::path>&, bool folder,
      vfs::VirtualFileSystem&, bool managed_copy,
      const std::atomic<bool>* canceled);
  enum class MediaSourceRundown { kComplete, kBusy, kForeign };
  MediaSourceRundown RetireOwnedMediaSource(const std::string& id,
                                             vfs::VirtualFileSystem&);
  // Declared before the registry: actual source/device owners retire before
  // private metadata protection or uncertain publication receipts are dropped.
  std::shared_ptr<MediaOwner> media_owner_;
  bool InitializeMediaMetadata(vfs::VirtualFileSystem&, std::error_code&);
  void CleanupRemovedMediaReferences(
      vfs::VirtualFileSystem&, const std::vector<filesystem::MediaCatalogRecord>&);
  std::vector<MediaReferenceInfo> RestoreMediaReferencesOwned(
      vfs::VirtualFileSystem&, std::error_code&);
  ContentSourceRegistry sources_;

  // TODO(benvanik): remove use of global lock, it's bad here!
  xe::global_critical_region global_critical_region_;
  std::unordered_map<string_key_insensitive, std::shared_ptr<ContentPackage>>
      open_packages_, closing_packages_;
};

}  // namespace xam
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XAM_CONTENT_MANAGER_H_
