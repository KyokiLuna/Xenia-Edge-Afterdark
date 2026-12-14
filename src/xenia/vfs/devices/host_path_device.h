/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_VFS_DEVICES_HOST_PATH_DEVICE_H_
#define XENIA_VFS_DEVICES_HOST_PATH_DEVICE_H_

#include <filesystem>
#include <set>
#include <string>
#include <vector>
#include "xenia/vfs/device.h"
#include "xenia/vfs/file.h"
#include "xenia/base/host_storage.h"

namespace xe::kernel {class NativeProfileSavePublication;}
namespace xe::kernel::xam {
class ContentManager;
class FreshProfileConEpoch;
class NativeFolderContent;
}

namespace xe {
namespace vfs {

// Xenia keeps a package thumbnail as a file inside the package directory.
// The console holds it in the STFS header, so the guest never sees it.
inline constexpr char kPackageThumbnailFileName[] = "__thumbnail.png";

class HostPathEntry;
class HostPathFile;
class StfsCanonicalMetadataView;
class StfsCanonicalMetadataTestAccess;
enum class FileAction;
enum class FileDisposition;

class HostPathDevice : public Device {
 public:
  class AvatarCacheWorkspace {
   public:
    virtual ~AvatarCacheWorkspace() = default;
    virtual X_STATUS Open(const std::shared_ptr<HostPathDevice>&,
        const std::filesystem::path&, FileDisposition, uint32_t access,
        bool directory, bool non_directory, File**, FileAction*) = 0;
    virtual void Cancel() noexcept = 0;
    virtual bool AcceptsSuccessor(const StfsCanonicalMetadataView&) const noexcept = 0;
  };
  class PreparedSnapshotCache;
  class SnapshotCacheCommit;
  enum class SnapshotCacheRefusal : uint8_t {
    kNone,kNamespaceBusy,kCapacityChanged,kActiveEntry
  };
  enum class SnapshotCachePreparation {
    kTryNamespace,
    kWaitForNamespace,
    kDeferNamespace,
  };
  // Flat managed leaves only. Detached entries are staged before storage
  // currentness admission. Neither method creates or opens a host file.
  std::shared_ptr<PreparedSnapshotCache> PrepareSnapshotCache(
      std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>>,
      std::error_code&);
  // Waiting preparation requires a caller with no filesystem or model guard.
  // Deferred preparation stages only detached entries. It reserves any
  // needed child capacity at the real cache join before Apply.
  std::shared_ptr<PreparedSnapshotCache> PrepareSnapshotCache(
      std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>>,
      std::error_code&, SnapshotCachePreparation);
  // Holds GCRC only after a nonwaiting acquisition. No filesystem/provider IO.
  // The genuine common batch remains owned through cache/model publication.
  std::unique_ptr<SnapshotCacheCommit> TryCommitSnapshotCache(
      std::shared_ptr<PreparedSnapshotCache>,
      std::shared_ptr<const filesystem::HostStorageSnapshotBatch>,
      std::error_code&,SnapshotCacheRefusal* refusal=nullptr);
  // Only a caller registering a whole virtual folder volume may grant disk
  // geometry controls. Content/package/system roots are not volumes by name.
  enum class ControlRole { kNone, kFolderVolume };
  // |name| is the file system the directory stands in for.
  HostPathDevice(
      const std::string_view mount_path, const std::filesystem::path& host_path,
      bool read_only, bool collapse_content_packages = false,
      const std::string_view name = "FATX",
      std::shared_ptr<filesystem::HostStorageRoot> storage = {},
      std::shared_ptr<const filesystem::HostStorageRoot> geometry = {},
      ControlRole control_role = ControlRole::kNone);
  ~HostPathDevice() override;

  bool Initialize() override;
  std::optional<std::vector<filesystem::GuestHostBacking>> GuestBackings()
      const override {
    return std::vector<filesystem::GuestHostBacking>{
        storage_ ? storage_->GuestBacking()
                 : filesystem::GuestHostBacking{host_path_, true}};
  }
  void Dump(StringBuffer* string_buffer) override;
  Entry* ResolvePath(const std::string_view path) override;

  bool is_read_only() const override { return read_only_; }
  bool has_open_files() const override;
  void Retire() override;
  // Pre-registration only, with the actual child capability from the current
  // owned view. No observing IO, path adoption or arbitrary permit injection.
  bool InstallSnapshotReservation(std::shared_ptr<filesystem::HostStorageRoot>);
  filesystem::HostStorageSnapshot storage_space() const override;
  const std::shared_ptr<filesystem::HostStorageRoot>& storage() const {
    return storage_;
  }
  std::shared_ptr<const filesystem::HostStorageDirectoryIdentity>
  ManagedDirectoryIdentity() const override {
    return storage_ ? storage_->directory_identity() : nullptr;
  }
  ControlRole control_role() const { return control_role_; }

  bool supports_concurrent_io() const override { return true; }

  bool queues_all_requests() const override { return name_ == "STFS"; }
  // Immutable mount kind, issued only by the real pre-mount Header owner.
  // Ordinary path mutations/mappings cannot alter an authenticated epoch.
  bool canonical_metadata_mount() const noexcept { return canonical_mount_; }
  bool UsesCanonicalView(const StfsCanonicalMetadataView&) const;

  const std::string& name() const override { return name_; }
  uint32_t attributes() const override { return 0; }
  uint32_t component_name_max_length() const override { return 255; }

  uint32_t total_allocation_units() const override;
  uint32_t available_allocation_units() const override;
  uint32_t sectors_per_allocation_unit() const override { return 1; }
  uint32_t bytes_per_sector() const override { return 0x200; }

 protected:
  void OnManagedFileRundown() override;
  friend class HostPathEntry;
  std::filesystem::path host_path() const { return host_path_; }

 private:
  friend class HostPathFile;
  friend class VirtualFileSystem;
  friend class xe::kernel::xam::ContentManager;
  friend class xe::kernel::xam::FreshProfileConEpoch;
  friend class xe::kernel::xam::NativeFolderContent;
  friend class xe::kernel::NativeProfileSavePublication;
  friend class StfsCanonicalMetadataTestAccess;
  class PreparedCanonicalMetadata;
  bool InstallCanonicalMetadataForMount(std::shared_ptr<const StfsCanonicalMetadataView>);
  bool InstallAvatarCacheWorkspace(std::shared_ptr<AvatarCacheWorkspace>);
  bool CanPublishAvatarCacheWorkspace() const noexcept;
  bool CanAttachAvatarCacheWorkspace(const StfsCanonicalMetadataView&) const noexcept;
  void PublishAvatarCacheWorkspace(std::shared_ptr<AvatarCacheWorkspace>) noexcept;
  std::shared_ptr<AvatarCacheWorkspace> WorkingAvatarCache(std::string_view relative) const;
  X_STATUS PublishAvatarCacheEntry(const AvatarCacheWorkspace&,
      const std::filesystem::path&, const File::Information&, HostPathEntry** retained = nullptr);
  X_STATUS WithdrawAvatarCacheFile(const AvatarCacheWorkspace&, const std::filesystem::path&);
  std::shared_ptr<PreparedCanonicalMetadata> PrepareCanonicalMetadata(
      std::shared_ptr<const StfsCanonicalMetadataView>, std::error_code&,
      bool* namespace_contended = nullptr);
  std::shared_ptr<PreparedCanonicalMetadata> PrepareCanonicalMetadataChange(
      std::shared_ptr<const StfsCanonicalMetadataView>, std::error_code&,
      bool* namespace_contended, const AvatarCacheWorkspace* aborting);
  std::error_code RestoreAvatarCacheNamespace(const AvatarCacheWorkspace&);
  bool PopulateCanonicalEntries();
  // Committed namespace lookup under the existing VFS lock. Alias validation
  // does not repeat file-open logging or touch the host filesystem.
  HostPathEntry* ResolveCanonicalEntry(std::string_view relative) const;
  bool CanonicalInformation(const std::filesystem::path&,File::Information&,std::error_code&) const;
  std::unique_ptr<Entry> ReleaseClosedCanonicalTree(HostPathEntry&);
  struct CanonicalNamespace {
    std::shared_ptr<const StfsCanonicalMetadataView> view;
    // The last actual reader close releases each detached tree.
    std::vector<std::unique_ptr<Entry>> retired;
    std::shared_ptr<AvatarCacheWorkspace> avatar_cache;
    std::set<std::filesystem::path> avatar_cache_withdrawn;
  };
  // Only canonical mounts allocate this state. Changes hold the namespace lock.
  std::shared_ptr<CanonicalNamespace> canonical_namespace_;
  bool canonical_mount_=false;
  void ApplySnapshotCache(SnapshotCacheCommit&) noexcept;
  // Publish a committed managed path without replacing the mount or any
  // existing prefix entries. A verified signed projection can promote its
  // own drained folder leaf in place.
  X_STATUS PublishCreatedPath(const std::filesystem::path& relative,
      const std::shared_ptr<ManagedFileService>& raw_policy,
      bool packed_leaf = false);
  X_STATUS RemoveRetainedFile(const std::filesystem::path&,
      const std::shared_ptr<const filesystem::HostStorageFileLease>&);
  std::unique_ptr<HostPathEntry> PopulateChild(HostPathEntry& parent,
      const filesystem::FileInfo& info, bool& descend);
  void PopulateEntry(HostPathEntry* parent_entry);
  // Canonical paths on the recursion stack, so a directory symlink cycle ends.
  void PopulateEntry(HostPathEntry* parent_entry,
                     std::vector<std::filesystem::path>& ancestors);

  std::shared_ptr<filesystem::HostStorageRoot> storage_;
  std::shared_ptr<const filesystem::HostStorageRoot> geometry_;
  std::string name_;
  std::filesystem::path host_path_;
  std::unique_ptr<Entry> root_entry_;
  bool read_only_;
  bool collapse_content_packages_;
  const ControlRole control_role_;
  bool snapshot_reservation_ = false;
};

// One actual device/tree successor. Preparation owns all allocations; TryLock
// acquires only the existing GCRC without waiting. Apply changes pointers and
// preallocated entries only, after the whole Header/PIS/model commit qualifies.
class HostPathDevice::PreparedCanonicalMetadata final {
 public:
  ~PreparedCanonicalMetadata();
  // Report only contention on the namespace lock. Live Entry or workspace
  // conflicts can also return Busy and do not invite a namespace handoff.
  bool TryLock(std::error_code&, bool* namespace_contended = nullptr);
  void Apply() noexcept;
  void ReleaseLocksAfterApply() noexcept;
 private:
  friend class HostPathDevice;
  struct Row {
    std::filesystem::path relative;
    File::Information information{};
    std::unique_ptr<HostPathEntry> candidate;
    HostPathEntry *entry=nullptr,*parent=nullptr;
    bool added=false;
  };
  std::shared_ptr<HostPathDevice> device_;
  std::shared_ptr<const StfsCanonicalMetadataView> expected_,next_,old_;
  std::shared_ptr<AvatarCacheWorkspace> previous_cache_;
  std::shared_ptr<AvatarCacheWorkspace> aborting_cache_;
  std::set<std::filesystem::path> previous_cache_withdrawn_;
  std::vector<Row> rows_;
  std::vector<std::pair<HostPathEntry*,size_t>> additions_;
  std::vector<HostPathEntry*> removals_;
  std::vector<std::unique_ptr<Entry>> discarded_;
  HostPathEntry* root_=nullptr;
  xe::global_unique_lock_type namespace_lock_;
  bool applied_=false,released_=false;
};

class HostPathDevice::PreparedSnapshotCache final {
 public:
  ~PreparedSnapshotCache();

 private:
  friend class HostPathDevice;
  friend class SnapshotCacheCommit;
  struct Row {
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> token;
    std::unique_ptr<HostPathEntry> new_leaf;
  };
  std::shared_ptr<HostPathDevice> device;
  std::vector<Row> rows;
  bool deferred_namespace = false;
  bool consumed = false;
};
class HostPathDevice::SnapshotCacheCommit final {
 public:
  ~SnapshotCacheCommit();
  SnapshotCacheCommit(const SnapshotCacheCommit&) = delete;
  // All checks/allocation happened before this point. Preserves existing
  // Entry identity, removes only absent leaves, adopts only prepared children.
  void Apply() noexcept;

 private:
  friend class HostPathDevice;
  SnapshotCacheCommit() = default;
  std::shared_ptr<PreparedSnapshotCache> prepared_;
  std::shared_ptr<const filesystem::HostStorageSnapshotBatch> batch_;
  std::vector<HostPathEntry*> existing_;
  xe::global_unique_lock_type namespace_lock_;
  bool applied_ = false;
};

}  // namespace vfs
}  // namespace xe

#endif  // XENIA_VFS_DEVICES_HOST_PATH_DEVICE_H_
