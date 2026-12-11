/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "xenia/base/host_storage.h"
#include "xenia/kernel/xam/profile_gpd_transaction.h"
namespace xe::vfs { class HostPathDevice; class File; }
namespace xe::kernel {
namespace xam { class FreshProfileConEpoch; }
namespace xam::test { class NativeProfileSavePublicationTestAccess; }
class NativeProfileSaveOwner;
class NativeProfileSaveManagedGpd;
class NativeProfileSavePublication;
class NativeProfileSaveManagedGpdFile;
class NativeProfileGpdReadFile;
class NativeProfileGpdReadView;
class NativeProfileSaveGpdStage;
class NativeProfileGpdFlushedCheckpoint;
class NativeProfileGpdCheckpointCustody;
// Same-Live canonical FAT receipt; no arbitrary FileInfo or birth inference.
class NativeProfileGpdStageSeedMetadata final {
 private:
  friend class xam::FreshProfileConEpoch;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  friend class NativeProfileSaveGpdStage;
  friend class NativeProfileSaveManagedGpd;
  NativeProfileGpdStageSeedMetadata(
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> before,
      uint64_t modified,std::optional<uint64_t> creation={})
      : before_(std::move(before)), canonical_modified_filetime_(modified),
        canonical_creation_filetime_(creation) {}
  const std::shared_ptr<const filesystem::HostStorageSnapshotToken> before_;
  // Authentic native unknown0 is not a backend SetTimes(0) restore.
  const uint64_t canonical_modified_filetime_;
  // Present only from the same authenticated native FAT row, including its
  // real unknown0. Legacy host metadata never supplies a historical birth.
  const std::optional<uint64_t> canonical_creation_filetime_;
};
// Immutable observation of one completed stage/table image OR the exact still
// pristine bound-before File. The latter owns no stage/write/flush receipt.
// This is byte-image ownership, never a per-setting permission or native completion.
// A later actual byte mutation invalidates currentness while old owned bytes
// remain readable. Only the real DB/IO owner can interpret its native cut.
class NativeProfileGpdCheckpoint final {
 private:
  friend class NativeProfileSaveGpdStage;
  friend class NativeProfileGpdFlushedCheckpoint;
  friend class NativeProfileSaveManagedGpd;
  friend class NativeProfileSavePublication;
  friend class NativeProfileSaveOwner;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  enum class Kind { kStagedWrite, kPristineBoundBefore };
  NativeProfileGpdCheckpoint(std::weak_ptr<NativeProfileSaveGpdStage> stage,
                             uint64_t revision, std::vector<uint8_t> bytes,
                             std::vector<uint8_t> index)
      : kind_(Kind::kStagedWrite), stage_(std::move(stage)),
        revision_(revision),
        bytes_(std::move(bytes)),
        index_(std::move(index)) {}
  NativeProfileGpdCheckpoint(const vfs::File* file,
      std::weak_ptr<NativeProfileGpdReadView> view,
      std::weak_ptr<NativeProfileSavePublication> publication,
      std::weak_ptr<NativeProfileSaveManagedGpd> service,
      std::vector<uint8_t> bytes, std::vector<uint8_t> index)
      : kind_(Kind::kPristineBoundBefore), revision_(0),
        bytes_(std::move(bytes)), index_(std::move(index)), before_file_(file),
        before_view_(std::move(view)), before_publication_(std::move(publication)),
        before_service_(std::move(service)) {}
  const Kind kind_;
  const std::weak_ptr<NativeProfileSaveGpdStage> stage_;
  const uint64_t revision_;
  const std::vector<uint8_t> bytes_, index_;
  // Compared only against the caller's retained actual File, never dereferenced.
  // The independently locked unique ReadView prevents address-reuse aliasing.
  const vfs::File* const before_file_ = nullptr;
  const std::weak_ptr<NativeProfileGpdReadView> before_view_;
  const std::weak_ptr<NativeProfileSavePublication> before_publication_;
  const std::weak_ptr<NativeProfileSaveManagedGpd> before_service_;
};
// Staged-only nonterminal Flush observation. Native DB completion and pristine
// before-cache authority remain separate. Shares already-owned complete bytes.
class NativeProfileGpdFlushedCheckpoint final {
 private:
  friend class NativeProfileSaveGpdStage;
  friend class NativeProfileSaveManagedGpd;
  friend class NativeProfileSavePublication;
  friend class NativeProfileGpdCheckpointCustody;
  friend class xam::FreshProfileConEpoch;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  NativeProfileGpdFlushedCheckpoint(std::weak_ptr<NativeProfileSaveGpdStage> stage,
      std::shared_ptr<const NativeProfileGpdCheckpoint> bytes,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> before,
      uint64_t effect,uint64_t byte_effect,bool changed,
      filesystem::RetainedFileMetadata metadata)
      : stage_(std::move(stage)),bytes_(std::move(bytes)),before_(std::move(before)),
        effect_revision_(effect),byte_revision_(byte_effect),
        write_time_changed_(changed),metadata_(metadata) {}
  const auto& bytes() const { return bytes_->bytes_; }
  const auto& native_index() const { return bytes_->index_; }
  const std::weak_ptr<NativeProfileSaveGpdStage> stage_;
  const std::shared_ptr<const NativeProfileGpdCheckpoint> bytes_;
  const std::shared_ptr<const filesystem::HostStorageSnapshotToken> before_;
  const uint64_t effect_revision_,byte_revision_;
  // False requires preserving canonical native modified FAT words. True is an
  // entered byte/resize/nonzero-write-time effect, including uncertain failure.
  const bool write_time_changed_;
  // Real retained observation only; no creation or native mutation grant.
  const filesystem::RetainedFileMetadata metadata_;
};
// Short host-publication custody, never across PPC. Parent still owns serial,
// final physical/source/native IO joins and model/publication authority.
class NativeProfileGpdCheckpointCustody final {
 private:
  friend class NativeProfileSaveGpdStage;
  friend class NativeProfileSaveManagedGpd;
  friend class NativeProfileSavePublication;
  friend class xam::FreshProfileConEpoch;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  NativeProfileGpdCheckpointCustody(std::shared_ptr<NativeProfileSaveGpdStage> stage,
      std::shared_ptr<const NativeProfileGpdFlushedCheckpoint> checkpoint,
      std::unique_lock<std::mutex> lock)
      : stage_(std::move(stage)),checkpoint_(std::move(checkpoint)),lock_(std::move(lock)) {}
  bool Current() const noexcept;
  // Aggregate cleanup may release physical locks, then model guards, then
  // these retained old holders. No native completion or publication occurs.
  void ReleaseLockBeforeOwnerRelease() noexcept {
    if(lock_.owns_lock())lock_.unlock();
  }
  const std::shared_ptr<NativeProfileSaveGpdStage> stage_;
  const std::shared_ptr<const NativeProfileGpdFlushedCheckpoint> checkpoint_;
  // Last declaration: unlock before dropping any owner/token/bytes.
  std::unique_lock<std::mutex> lock_;
};
// ONE actual bounded physical staged native GPD view. The existing recovery
// owner supplies the protected directory and normal HostStorage IO preserves
// reserve/admission/short-write/fsync behavior. The file is never the target;
// cancellation/failure preserves its explicit artifact instead of truncating
// original content. No path/name/parseable payload creates this capability.
class NativeProfileSaveGpdStage final
    : public std::enable_shared_from_this<NativeProfileSaveGpdStage> {
 private:
  friend class NativeProfileSaveOwner;
  friend class NativeProfileGpdCheckpointCustody;
  friend class NativeProfileSaveManagedGpd;
  friend class NativeProfileSavePublication;
  friend class NativeProfileSaveManagedGpdFile;
  friend class NativeProfileGpdReadFile;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  static std::shared_ptr<NativeProfileSaveGpdStage> Create(
      std::shared_ptr<NativeProfileSavePublication>,
      xam::GpdSnapshotLoad, std::error_code&,
      std::shared_ptr<const NativeProfileGpdStageSeedMetadata> seed = {});
  // Called only by the exact issued managed-open context/factory, before
  // any raw disposition effect. Normal VFS paths do not infer this permission.
  std::error_code ValidateRequestedView(const std::shared_ptr<vfs::HostPathDevice>&,
      const std::string& actual_path) const;
  uint32_t OpenManagedView(std::shared_ptr<vfs::HostPathDevice> actual_requested,
      std::string actual_path,uint32_t access,vfs::File**);
  filesystem::FileIoResult Read(size_t,std::span<uint8_t>);
  filesystem::FileIoResult Write(size_t,std::span<const uint8_t>);
  std::error_code Resize(size_t);
  std::error_code SetTimes(uint64_t creation,uint64_t access,uint64_t write,
      bool* effect_entered = nullptr);
  std::error_code Flush();
  std::optional<filesystem::RetainedFileMetadata> Query(std::error_code&,
      uint64_t* logical_write_timestamp = nullptr);
  std::shared_ptr<const NativeProfileGpdFlushedCheckpoint> CaptureFlushedCheckpoint(
      const std::shared_ptr<const NativeProfileGpdCheckpoint>&,std::error_code&);
  std::unique_ptr<NativeProfileGpdCheckpointCustody> HoldFlushedCheckpoint(
      std::shared_ptr<const NativeProfileGpdFlushedCheckpoint>,std::error_code&);
  // Exact completed byte-write observation. It leaves native write admission
  // OPEN; only the real whole operation may later Seal and publish it.
  std::optional<std::vector<uint8_t>> SnapshotAtActualWriteCheckpoint(std::error_code&);
  std::shared_ptr<const NativeProfileGpdCheckpoint> CaptureWriteCheckpoint(
      std::span<const uint8_t> actual_native_index,std::error_code&);
  std::optional<std::vector<uint8_t>> ReadSnapshotLocked(bool flush,std::error_code&);
  // Final-only exact already-Flushed epoch. No second read/fsync is needed:
  // the real original data cut and issued complete-byte revision are joined
  // independently by the whole caller; retained readers are not retired.
  std::error_code SealFlushedForActualFinalEpoch(
      const std::shared_ptr<const NativeProfileGpdFlushedCheckpoint>&);
  std::optional<std::vector<uint8_t>> Seal(std::error_code&);
  // Called only by the real DB-use owner at proved clean actual quiescence.
  // A model-version change/failed parse/host filename is never this boundary.
  void RetireAtActualQuiescence();
  bool retired() const { return retired_.load(std::memory_order_acquire); }
  std::error_code ReadAvailable() const;
  std::error_code WriteAvailable() const;
  NativeProfileSaveGpdStage() = default;
  static constexpr uint64_t kMaximumBytes = xam::GpdSnapshotStore::kMaximumBytes;
  std::mutex mutex_;
  std::weak_ptr<NativeProfileSavePublication> publication_;
  std::shared_ptr<xam::ProfileStorageLease> storage_;
  xam::GpdSnapshotLoad before_;
  std::filesystem::path relative_; // Immutable same-member coordinate across own epochs.
  std::shared_ptr<const filesystem::SnapshotRecoveryOwner> recovery_;
  std::unique_ptr<filesystem::HostStorageSnapshotStage> stage_;
  // Real created stage stays identifiable even if a later write/flush fails.
  std::filesystem::path artifact_;
  bool created_ = false, sealed_ = false;
  // Actual completed seal receipt retained for exact header-validation/retry;
  // it never permits later staged writes or a different source generation.
  std::vector<uint8_t> sealed_bytes_;
  // Last XFile release can run under ObjectTable's GCRC. Retirement must not
  // acquire the stage IO mutex (Open takes that mutex before namespace GCRC).
  // A File enters destruction only after its real IO owners have drained.
  std::atomic<size_t> managed_views_{0};
  // Protected by mutex_. A native cached File claims a pristine seeded stage
  // exclusively before its first mutation; ordinary additional stage opens
  // then refuse rather than introducing an untracked second cache writer.
  bool mutation_attempted_ = false, cache_view_claimed_ = false;
  // Entered byte/resize/nonzero-time operations advance this epoch. It is
  // needed because two original key helpers may use one still-open File and
  // its native cached index while the enclosing transaction remains pending.
  uint64_t data_revision_ = 1;
  uint64_t last_byte_revision_ = 1,flushed_revision_ = 0;
  bool write_time_changed_ = false;
  std::shared_ptr<const NativeProfileGpdStageSeedMetadata> seed_metadata_;
  uint64_t creation_timestamp_ = 0;
  std::error_code initialization_error_;
  std::atomic<bool> retired_{false};
};
}  // namespace xe::kernel
