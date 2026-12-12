/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_VFS_FOLDER_CONTENT_PACKAGE_H_
#define XENIA_VFS_FOLDER_CONTENT_PACKAGE_H_
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include "xenia/xbox.h"
#include "xenia/base/content_mutation_owner.h"
namespace xe::kernel { class NativeProfileSaveOwner; class NativeProfileSavePublication; }
namespace xe::kernel::xam { class NativeFolderContent; class NativeFolderContentTestAccess; }
namespace xe::kernel::xam::test { class NativeProfileSavePublicationTestAccess; }
namespace xe::vfs {
class Device;
class File;
class StfsCanonicalMetadataView;
class StfsCanonicalMetadataProof;
// A prepared mount's source lease survives until the kernel publishes its
// outputs. Admit and Release run under the guest-output writer's global lock,
// after range/provider checks. Release commits the admitted transfer after
// the real stores. Destruction without Release cancels preparation.
class FolderMountAdmission {
 public:
  virtual ~FolderMountAdmission() = default;
  virtual X_STATUS Admit() noexcept = 0;
  virtual void Release() noexcept = 0;

 protected:
  FolderMountAdmission() = default;
};

// Native StfsCreate adapter supplied only by an actually opened, CM-issued
// raw folder-package File. This is not constructible from a guest packet,
// path, numeric device ID, catalog description or caller-filled header.
// The exact backing File and this source keep their OWN real lifetimes.
class FolderContentPackage {
 public:
  virtual ~FolderContentPackage() = default;
  struct MountRequest {
    uint64_t data_offset = 0, logical_geometry = 0;
    uint32_t context_bytes = 0;
    std::array<uint8_t, 36> descriptor{};
    uint8_t owner_option = 0, content_nonzero = 0, signature_class = 0;
    uint32_t backing_handle = 0;  // Exact slot captured by StfsCreateDevice.
  };
  using MountAdmission = FolderMountAdmission;
  // Physical source/header/member checks run in the caller's actual owned IO
  // scope, outside GCRC. Creates ONLY an unpublished real member Device. The
  // kernel installs the exact backing-XFile lifetime as the Device mount
  // resource, binds the actual parent's existing storage volume and managed
  // registry, initializes, validates that registered backing parent and
  // exclusively publishes through normal VFS. Preparation MUST leave the
  // Device storage-volume/mount-resource slots unset for this handoff.
  // No raw sectors, guest context/magic, aliases or native outputs are planted.
  virtual X_STATUS PrepareMemberDevice(std::string_view mount_name,
      const MountRequest&, std::shared_ptr<File> exact_backing,
      std::unique_ptr<Device>& output,
      std::unique_ptr<MountAdmission>& admission) = 0;
  // Cached source/owner closure only. Does not prove a physical observation.
  virtual bool retiring() const noexcept = 0;
  // Actual typed folder backend operation in an owned IO scope. Unsupported
  // raw-sector controls must refuse. Output is owned host storage, copied by
  // the kernel only at its real guest-copy boundary; no retained guest pointer.
  virtual X_STATUS Control(uint32_t code, std::span<uint8_t> output,
                            uint32_t* transferred) = 0;
  // One prepared stable raw-File cache swap. All source/format/IO checks and
  // allocations precede Apply. The whole owner must retain this alongside the
  // genuine cached GPD and model guards, then destroy every holder outside
  // those locks. This supplies no native caller, cache or control authority.
  class HeaderCacheCheckpoint {
   public:
    virtual ~HeaderCacheCheckpoint() = default;
    virtual void Apply() noexcept = 0;
   private:
    friend class xe::kernel::NativeProfileSaveOwner;
    virtual void ReleaseLocksAfterApply() noexcept = 0;
    virtual void ReleaseLocksBeforeOwnerRelease() noexcept = 0;
    friend class xe::kernel::NativeProfileSavePublication;
    virtual X_STATUS CompletePublished(
        std::shared_ptr<const filesystem::HostStorageSnapshotToken>,
        std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>) = 0;
    // Whole owner supplies its actual signed Header + retained after-batch
    // view before model guard. This is preparation only, never an install.
    virtual X_STATUS BindCanonicalMetadata(std::shared_ptr<const StfsCanonicalMetadataView>) {
      return X_STATUS_NOT_SUPPORTED;
    }
    virtual bool MatchesPublication(
        const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&) const noexcept = 0;
  };
 private:
  friend class xe::kernel::NativeProfileSaveOwner;
  friend class xe::kernel::NativeProfileSavePublication;
  friend class xe::kernel::xam::NativeFolderContent;
  friend class xe::kernel::xam::NativeFolderContentTestAccess;
  friend class xe::kernel::xam::test::NativeProfileSavePublicationTestAccess;
  // One actual canonical-folder Control0..1 bracket. Only this exact raw
  // backend can issue it from a genuine Header/live-map binding. It retains
  // immutable map facts and a weak Header identity, never a CM/PIS lease.
  // Control2 prepares the host folder's real allocation epoch; this is NOT
  // an imported packed map or permission derived from a descriptor span.
  class CanonicalControlSession final {
   public:
    ~CanonicalControlSession()=default;
   private:
    friend class xe::kernel::xam::NativeFolderContent;
    friend class xe::kernel::NativeProfileSavePublication;
    explicit CanonicalControlSession(std::shared_ptr<FolderContentPackage> backend,
        std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication> header,
        std::shared_ptr<const StfsCanonicalMetadataProof> before,bool allocation)
        :backend_(backend),header_(std::move(header)),before_(std::move(before)),
         allocation_bracket_(allocation),header_entered_(!allocation) {}
    const std::weak_ptr<FolderContentPackage> backend_; // Never extends a File lifetime.
    const std::weak_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication> header_;
    const std::shared_ptr<const StfsCanonicalMetadataProof> before_;
    std::shared_ptr<const StfsCanonicalMetadataProof> allocated_;
    // A genuine C628 owns one Header scope, either inside the actual E60
    // allocation bracket or as the earlier thumbnail Header-only operation.
    const bool allocation_bracket_;
    bool header_entered_=false,associated_=false,ended_=false;
  };
  virtual std::shared_ptr<CanonicalControlSession> BeginCanonicalControls(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      const std::shared_ptr<const filesystem::HostStorageSnapshotToken>&,
      std::shared_ptr<const StfsCanonicalMetadataProof>,X_STATUS& status) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }
  virtual X_STATUS AllocateCanonicalControls(const std::shared_ptr<CanonicalControlSession>&,
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      const std::shared_ptr<const filesystem::HostStorageSnapshotToken>&,
      std::shared_ptr<const StfsCanonicalMetadataProof>) {return X_STATUS_NOT_SUPPORTED;}
  virtual X_STATUS AssociateCanonicalHeader(const std::shared_ptr<CanonicalControlSession>&,
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::span<const uint8_t>,std::span<const uint8_t>) {return X_STATUS_NOT_SUPPORTED;}
  virtual X_STATUS EndCanonicalControls(const std::shared_ptr<CanonicalControlSession>&) {
    return X_STATUS_NOT_SUPPORTED;
  }
  virtual std::shared_ptr<CanonicalControlSession> BeginCanonicalHeaderControls(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      const std::shared_ptr<const filesystem::HostStorageSnapshotToken>&,
      std::shared_ptr<const StfsCanonicalMetadataProof>,X_STATUS& status) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }
  virtual X_STATUS EndCanonicalHeaderControls(const std::shared_ptr<CanonicalControlSession>&) {
    return X_STATUS_NOT_SUPPORTED;
  }
  // Positive original native raw-handle close only. These do not close the
  // whole parent/Header admission or any future epoch. The first operation
  // is atomic-only; the later IO-side retirement releases the old raw cache's
  // scoped session while preserving its immutable owned Header read bytes.
  virtual bool CloseNativeRawInput() noexcept { return false; }
  virtual std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>
  ReleaseClosedNativeRawPublication(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::error_code& error) {
    error=std::make_error_code(std::errc::operation_not_supported);return {};
  }
  // Observation from THIS actually retained raw File, in the real owned IO
  // scope after independent native context/backing/selected-row validation.
  // The span must flatten the complete native [0,align_up(HeaderSize,0x1000))
  // image: context Header/fixed bytes plus its separate ctx+0x98AC remainder,
  // NOT intervening native control fields. H-only data is insufficient.
  // Returns the source-root CM Header token/spelling; no writer, stage,
  // adoption or native request authority is issued by matching bytes.
  virtual std::shared_ptr<const filesystem::HostStorageSnapshotToken> CaptureHeaderBefore(
      std::span<const uint8_t> actual_native_before_header, std::error_code& error) {
    error = std::make_error_code(std::errc::operation_not_supported); return {};
  }
  // Read observation for an already independently issued parent admission.
  // Metadata-only/try-only: no IO, stage creation, write permission or cache
  // commit. Actual reads still validate the same scope on their owned IO lane.
  virtual X_STATUS ObserveHeaderPublication(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&) {
    return X_STATUS_NOT_SUPPORTED;
  }
  // Only the actual native family owner may make this cache transition after
  // authenticating the exact cached backing XFile/context and real IO/DB
  // quiescence. The span contains an owned HOST snapshot, never a deferred
  // translated guest pointer. Stage availability/matching bytes is not that cut.
  virtual X_STATUS AdoptHeaderPublication(
      std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>,
      std::span<const uint8_t> actual_native_before_header) {
    return X_STATUS_NOT_SUPPORTED;
  }
  // Caller owns the genuine SAME joined model/cache checkpoint. A Header CAS
  // receipt alone cannot mint that duty or permit an earlier cache switch.
  virtual X_STATUS PromoteCommittedHeader(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken>) {
    return X_STATUS_NOT_SUPPORTED;
  }
  // Lock this actual stable RawFile cache BEFORE the whole PIS publication.
  // Completing the preparation after genuine durability supplies the real
  // after-token/layout. No new cache or future source is admitted at Begin.
  virtual std::unique_ptr<HeaderCacheCheckpoint> BeginHeaderCacheCheckpoint(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      X_STATUS& status,bool original_nonjoined_wait=false) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }
  // Actual descriptor-unchanged whole epoch with a read-observed raw input.
  // Complete owned Header equality narrows this to an unchanged cache; this
  // never adopts raw write permission. The genuine whole caller still owns
  // every native/source/IO/map/PIS/model duty before Apply.
  virtual std::unique_ptr<HeaderCacheCheckpoint> BeginUnchangedObservedHeaderCheckpoint(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::span<const uint8_t>,X_STATUS& status) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }
  virtual std::unique_ptr<HeaderCacheCheckpoint> PrepareCommittedHeader(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken>,X_STATUS& status,
      bool original_nonjoined_wait=false) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }
  // SAME raw File/context continues after a genuinely completed intermediate
  // epoch. The next CM session is an inactive prepared successor of the exact
  // old one, not an independently opened writer. Whole model/PIS/member/File
  // preparation remains mandatory before this cache cut is applied.
  virtual std::unique_ptr<HeaderCacheCheckpoint> PrepareMutableHeaderSuccessor(
      const std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>&,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken>,
      std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>,
      X_STATUS& status) {
    status=X_STATUS_NOT_SUPPORTED;return {};
  }

 protected:
  FolderContentPackage() = default;
};
}  // namespace xe::vfs
#endif
