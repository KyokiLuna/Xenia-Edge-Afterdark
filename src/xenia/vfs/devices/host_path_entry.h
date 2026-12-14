/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_VFS_DEVICES_HOST_PATH_ENTRY_H_
#define XENIA_VFS_DEVICES_HOST_PATH_ENTRY_H_

#include <atomic>
#include <memory>
#include <string>

#include "xenia/base/filesystem.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

namespace xe::filesystem {struct RetainedFileMetadata;}
namespace xe {
namespace vfs {

class HostPathDevice;
class ManagedFileNamespaceView;
class StfsCanonicalMetadataView;

class HostPathEntry : public Entry {
 public:
  HostPathEntry(Device* device, Entry* parent, const std::string_view path,
                const std::filesystem::path& host_path);
  ~HostPathEntry() override;

  static HostPathEntry* Create(Device* device, Entry* parent,
                               const std::filesystem::path& full_path,
                               xe::filesystem::FileInfo file_info);

  const std::filesystem::path& host_path() const { return host_path_; }
  using CheckpointCoordinate=Entry::CheckpointCoordinate;
  // Metadata only, protected by the existing GCRC. Retained closed IO follows
  // real Entry/directory renames; this grants no File or native read authority.
  std::shared_ptr<const CheckpointCoordinate> RetainCheckpointCoordinate() override;

  X_STATUS Open(uint32_t desired_access, File** out_file) override;

  bool can_map() const override;
  bool allows_namespace_mutation() const override;
  std::unique_ptr<MappedMemory> OpenMapped(MappedMemory::Mode mode,
                                           size_t offset,
                                           size_t length) override;
  void update() override;
  void RefreshNamespaceMetadata() override;
  // Read the published virtual file attributes under the VFS namespace lock.
  std::shared_ptr<const File::Information> ProjectedFileInformation() const;
  bool has_open_files() const override;
  void RetainFile() override { open_files_.fetch_add(1); }
  void ReleaseFile() override;
  // The namespace lock protects the committed signed membership.
  bool HasCanonicalNamespaceMetadata() const { return bool(canonical_view_); }
  bool MatchesCheckpointCoordinate(const CheckpointCoordinate& expected) const {
    return checkpoint_coordinate_.get() == &expected;
  }
  // Under the existing namespace lock. An opened file can keep this Entry
  // alive after its name has been removed from the signed package view.
  bool IsDetachedCanonicalEntry() const;
  bool Overwrite() override;
  InPlaceOverwriteResult OverwriteInPlace() override;

  // Sets the FILETIMEs that aren't 0 through |file_handle|, one of this
  // entry's.
  bool SetTimes(xe::filesystem::FileHandle& file_handle,
                uint64_t create_timestamp, uint64_t access_timestamp,
                uint64_t write_timestamp);

 private:
  friend class HostPathDevice;
  friend class HostPathFile;

  // Plain value cache only. The actual managed File owns all source, IO and
  // transactional duties; this retained physical directory is never replaced
  // with a payload path or used to bypass the exact managed open policy.
  std::shared_ptr<const ManagedFileNamespaceView> managed_namespace_view_;
  void ApplyManagedNamespaceView();
  // Prepared actual device epoch metadata. Native FAT fields are decoded
  // once at mount/commit, not revalidated or hashed during directory queries.
  std::shared_ptr<const StfsCanonicalMetadataView> canonical_view_;
  File::Information canonical_information_{};
  void ApplyCanonicalInformation(std::shared_ptr<const StfsCanonicalMetadataView>,
                                 const File::Information&) noexcept;
  // Metadata comes from this still-owned FileHandle, not a replaced name.
  // Called outside GCRC; publication itself acquires the normal namespace guard.
  X_STATUS PublishRetainedFileMetadata(const filesystem::RetainedFileMetadata&);
  void SetOverwrittenSize(size_t size);
  void AbortOverwrite();
  std::error_code CompleteOverwrite(filesystem::FileHandle &,
                                    bool *mutation_entered = nullptr);
  std::error_code ReconcileOverwriteEof(filesystem::FileHandle&);
  std::error_code RetryRetainedOverwrite();
  void ReleaseOverwriteOwnership();
  void FinishOverwrite(std::unique_ptr<filesystem::FileHandle>&);

  std::unique_ptr<Entry> CreateEntryInternal(const std::string_view name,
                                             uint32_t attributes) override;
  bool DeleteEntryInternal(Entry* entry) override;
  X_STATUS
  RenameEntryInternal(
      Entry *new_parent, const std::string_view name, bool replace_existing,
      std::shared_ptr<const filesystem::HostStorageFileLease> permitted,
      bool *mutation_entered) override;

  std::filesystem::path host_path_;
  std::shared_ptr<CheckpointCoordinate> checkpoint_coordinate_;
  std::atomic<size_t> open_files_{0};
  // When set, size_ is a synthesized value (e.g. an STFS container size for a
  // collapsed content package) and update() must not overwrite it with the
  // backing file's real size.
  bool reported_size_fixed_ = false;
  // Exclusive metadata owner/session: remains set across explicit Flush until
  // actual successful close, so namespace update cannot replace owned EOF.
  std::atomic<bool> overwritten_{false};
  // Accessed by the serialized XFile consumer, or by GCRC namespace retry
  // only after its last File has closed. Tail publication is not owner release.
  bool overwrite_tail_retained_ = false;
  bool overwrite_durability_pending_ = false;
  // Nonzero means owned EOF is unknown after a failed physical EOF operation.
  // Only explicit Flush/close retry may reconcile before data I/O resumes.
  std::error_code overwrite_metadata_error_;
  uint64_t overwrite_filesystem_id_ = 0, overwrite_file_id_ = 0;
  // Reservation survives any completion error, independently of retained-tail
  // mode. The next Open retries completion without trimming a published EOF.
  std::unique_ptr<filesystem::FileHandle> overwrite_handle_;
  std::shared_ptr<const filesystem::HostStorageFileLease> overwrite_lease_;
  size_t overwrite_original_size_ = 0, overwrite_original_allocation_ = 0;
  bool overwrite_opened_ = false;
};

}  // namespace vfs
}  // namespace xe

#endif  // XENIA_VFS_DEVICES_HOST_PATH_ENTRY_H_
