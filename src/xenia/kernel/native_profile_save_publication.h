/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#pragma once
#include <atomic>
#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>
#include "xenia/kernel/xam/profile_gpd_transaction.h"
#include "xenia/kernel/xam/profile_roster.h"
#include "xenia/kernel/xam/fresh_profile_con_epoch.h"
#include "xenia/kernel/native_profile_save_semantic_uses.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/native_profile_save_managed_gpd.h"
#include "xenia/vfs/folder_content_package.h"
namespace xe::vfs {class Device;class FolderContentPackage;class HostPathDevice;}
namespace xe::kernel::xam {class NativeFolderContent;}
namespace xe::kernel {
class NativeAvatarService;
class NativeProfileSaveOwner;
class NativeProfileSaveManagedGpd;
class NativeProfileSaveManagedPicture;
class NativeProfileGpdReadView;
class NativeProfileSaveGpdStage;
class NativeProfileGpdCheckpoint;
class NativeProfileSavePictureStage;
namespace xam::test { class NativeProfileSavePublicationTestAccess; }
// The storage/model participant of ONE original native SAVE. It does not
// authenticate native ingress, issue a selected-row token, intercept a guest
// operation or declare a native DB clean. The concrete request registry owns
// it through genuine original request/DB/IO/completion/cancel rundown.
//
// Crucially the SAME model pending slot is native-issued from the start. Host
// Flush/Submit/Attempt cannot publish its HOST serialization, even after the
// weak owner expires. Only this actual owner may adopt the sealed native
// layout and execute the genuine existing journal/model/VFS transaction.
class NativeProfileSavePublication final
    : public std::enable_shared_from_this<NativeProfileSavePublication> {
 private:
  friend class NativeAvatarService;
  friend class NativeProfileSaveOwner;
  friend class NativeProfileSaveManagedGpd;
  friend class NativeProfileSaveManagedPicture;
  friend class NativeProfileSaveGpdStage;
  friend class NativeProfileSavePictureStage;
  friend class xam::test::NativeProfileSavePublicationTestAccess;
  // Only the real family owner mints this distinct SYSTEM storage issuer
  // after authenticating domain/operation/getter/File+source. RW bits, read
  // captures, scalars and generic Tasks cannot create this private capability.
  enum class SystemGpdMode {kNativeWriteRequired,kNativeUnchangedNoWrite};
  struct SystemFileIssuer {
    // Exact actual native parent control-flow mode, not a cold byte comparison.
    // No-write covers C4D8's key-skip path and the F3 cache operation after
    // the separate settings writer has committed.
    SystemGpdMode gpd_mode=SystemGpdMode::kNativeWriteRequired;
    std::shared_ptr<xam::ProfileRosterNativeWriter> source;
    std::shared_ptr<NativeProfileGpdReadView> actual_before_file;
    std::shared_ptr<vfs::Device> requested_device;
    std::shared_ptr<const save_detail::SemanticUses::Span> actual_semantic_use;
    // The F3 manifest owner keeps this request current through its FE close.
    // Its GPD write already completed before the cache reopened the profile.
    std::shared_ptr<const std::atomic<bool>> avatar_cache_request;
    uint64_t domain=0,root_generation=0,invocation=0;
    uint32_t title=0;
    std::vector<filesystem::ProfileArtifactKind> required_artifacts;
    // Narrows publication to a later genuine whole-operation checkpoint.
    // This never grants IO/source/writer authority or invents that checkpoint.
    bool defer_until_whole_checkpoint=false;

    bool NativeUseCurrent() const noexcept {
      if (avatar_cache_request) {
        return !actual_semantic_use &&
               avatar_cache_request->load(std::memory_order_acquire);
      }
      return actual_semantic_use && actual_semantic_use->unchanged();
    }
  };
  struct SystemGpdFileInput {
    std::shared_ptr<NativeProfileGpdReadView> actual_before_file;
    std::shared_ptr<vfs::Device> requested_device;
  };
  struct SystemHeaderIssuer;
  // Actual early parent issuer. No physical File is required before its first
  // original open; the selected writer/semantic span and native output roles
  // have already been authenticated. Physical source/one05 admission is made
  // on that SAME existing first File IO lane, before a PNG stage is created.
  static std::shared_ptr<NativeProfileSavePublication> PrepareSystemParentOperation(
      SystemFileIssuer,std::error_code&);
  static std::shared_ptr<NativeProfileSavePublication> PrepareAvatarCacheOperation(
      std::shared_ptr<xam::ProfileRosterNativeWriter>,
      std::shared_ptr<const std::atomic<bool>> current_request, uint64_t domain,
      uint64_t root_generation, uint64_t invocation, std::error_code&);
  std::error_code PrepareParentArtifactsAtOriginalIo();
  std::error_code EnsureCanonicalLiveWithSerialHeld();
  std::error_code PrepareParentArtifactsWithSerialHeld();
  std::error_code CancelUnissuedAvatarCacheWithSerialHeld();
  std::error_code CancelRefusedAvatarCacheOpenOnOriginalIo();
  // Supplied only by the corresponding actual native child/Control2 owner.
  // Pre-key thumbnail is a distinct proved branch; it is never a fallback for
  // a failed required GPD checkpoint or inferred from an absent write hook.
  enum class NativeFlushPoint {kPreKeyThumbnail,kPublicKey,kPersonalKey,kFinal};
  using CanonicalControlSession=vfs::FolderContentPackage::CanonicalControlSession;
  enum class CanonicalControlRole {kAllocation,kHeaderWrite};
  std::shared_ptr<CanonicalControlSession> BeginCanonicalControlOnOriginalIo(
      X_STATUS&,CanonicalControlRole=CanonicalControlRole::kAllocation);
  X_STATUS AllocateCanonicalControlOnOriginalIo(const std::shared_ptr<CanonicalControlSession>&,
      NativeFlushPoint,std::shared_ptr<const NativeProfileGpdCheckpoint>,
      const std::shared_ptr<vfs::HostPathDevice>&);
  X_STATUS AssociateCanonicalControlOnOriginalIo(const std::shared_ptr<CanonicalControlSession>&,
      std::span<const uint8_t> descriptor,std::span<const uint8_t> actual_native_header);
  X_STATUS EndCanonicalControlOnOriginalIo(const std::shared_ptr<CanonicalControlSession>&,
      CanonicalControlRole=CanonicalControlRole::kAllocation);
  struct WorkingEpoch;
  std::error_code PrepareWorkingEpochAtOriginalAllocation(
      NativeFlushPoint,std::shared_ptr<const NativeProfileGpdCheckpoint>,
      const std::shared_ptr<vfs::HostPathDevice>&);
  struct WorkingDescriptor {std::array<uint8_t,36> bytes;bool unchanged=false;};
  std::optional<WorkingDescriptor> CaptureWorkingDescriptorAtOriginalAllocation(std::error_code&);
  std::error_code BindWorkingSignedHeaderAtActualNativeCut(std::span<const uint8_t>);
  std::error_code SealWorkingEpochPlanAtOriginalCheckpoint();
  // The actual checked Control2 (unchanged descriptor) or checked raw Flush
  // (changed descriptor) owns this preparation. It performs genuine PIS/Done
  // durability, then retains all real cache/model/selector/source guards for
  // the SAME parent's final no-fail custody cut. A failed late preparation
  // never rolls back completed bytes or declares the native call successful.
  class PreparedWorkingEpoch final {
   public:
    ~PreparedWorkingEpoch();
   private:
    friend class NativeProfileSavePublication;
    friend class NativeProfileSaveOwner;
    friend class xam::test::NativeProfileSavePublicationTestAccess;
    struct Data;
    explicit PreparedWorkingEpoch(std::unique_ptr<Data>);
    const std::shared_ptr<xam::ProfileRosterNativeWriter>& successor() const;
    const std::shared_ptr<NativeProfileGpdReadView>& successor_gpd_view() const;
    bool final() const noexcept;
    bool Apply() noexcept;
    void ReleaseLocksBeforeOwnerRelease() noexcept;
    std::unique_ptr<Data> data_;
  };
  std::unique_ptr<PreparedWorkingEpoch> PrepareDurableWorkingEpochOnOriginalIo(
      object_ref<XFile> actual_raw,object_ref<XFile> actual_gpd,
      std::shared_ptr<NativeProfileSaveManagedGpd>,
      std::shared_ptr<vfs::HostPathDevice> actual_member,
      xam::ProfileGpdTransactionAttempt&,X_STATUS& actual_cache_status,std::error_code&);
  xam::ProfileGpdTransactionAttempt PublishWithSerialHeld();
  // One current actual Control2 byte/time/map image. It cannot acknowledge a
  // control or publish by itself; the real end-control must durably commit
  // and jointly advance all Header/File/model/roster/Owner source custody.
  std::shared_ptr<WorkingEpoch> working_epoch_;

  std::pair<std::shared_ptr<xam::NativeFolderContent>,std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>>
  CaptureParentHeaderRead(std::error_code&);
  std::error_code BindSystemHeaderInputAtOriginalEdit(SystemHeaderIssuer);
  std::shared_ptr<const vfs::ManagedFileOpenAuthority> IssueParentHeaderReadForActualOpen(
      std::shared_ptr<vfs::Device>,std::string,std::shared_ptr<void>,std::error_code&);
  // The authenticated cache-open IO supplies the selected parent and exact
  // raw File open. The regular Header read never issues a cache workspace.
  std::shared_ptr<const vfs::ManagedFileOpenAuthority> IssueAvatarCacheReadOnOriginalIo(
      std::shared_ptr<vfs::Device>, std::string, std::shared_ptr<void>, std::error_code&);
  std::error_code AttachAvatarCacheOnOriginalIo(const std::shared_ptr<vfs::HostPathDevice>&);
  std::error_code CancelReusedAvatarCacheOnOriginalIo(vfs::HostPathDevice&);
  std::shared_ptr<const filesystem::SnapshotPublicationSet> CaptureParentReadMembers(
      const xam::ProfileGpdReadCapture&,std::error_code&);
  struct SystemHeaderIssuer {
    SystemFileIssuer operation; // GPD input deliberately absent until its real use.
    object_ref<XFile> actual_backing_file;
    std::shared_ptr<vfs::FolderContentPackage> actual_package;
    // Captured on the genuine native971A BEFORE-edit boundary. Neither
    // parseability nor this owned value grants an operation by itself.
    std::vector<uint8_t> actual_native_before_header;
  };
  struct SealedGpd {
    // Owned exact staged file and original native stream table/index prefix.
    // The actual native owner supplies these only after its real DB/IO cut;
    // parseability/this struct itself never grants source or completion rights.
    std::vector<uint8_t> bytes, native_header_index;
  };
  static std::shared_ptr<NativeProfileSavePublication> Prepare(
      std::shared_ptr<xam::ProfileRosterNativeWriter>,
      xam::ProfileGpdMutation, std::error_code&);
  static std::shared_ptr<NativeProfileSavePublication> PrepareSystemFile(SystemFileIssuer,std::error_code&);
  static bool CheckSystemOperation(const SystemFileIssuer&,std::error_code&);
  static bool FinishSystemPreparation(const std::shared_ptr<NativeProfileSavePublication>&,std::error_code&);
  static std::shared_ptr<NativeProfileSavePublication> PrepareSystemHeaderOperation(SystemHeaderIssuer,std::error_code&);
  std::error_code BindSystemGpdInputAtOriginalEdit(
      std::shared_ptr<NativeProfileGpdReadView>,std::shared_ptr<vfs::Device>);
  // Called on the genuine scoped byte-IO lane BEFORE the operation's first
  // stage write. Only the original CM/source-owned Header token may join;
  // keep the returned SAME session for stable raw File adoption, never a
  // second package writer or a post-hoc reacquisition at journal time.
  std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>
  AcquireHeaderAtOriginalIo(std::shared_ptr<const filesystem::HostStorageSnapshotToken>, std::error_code&);
  std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>
  AcquireHeaderWithSerialHeld(std::shared_ptr<const filesystem::HostStorageSnapshotToken>, std::error_code&);
  // Under the SAME actual XFile byte-IO lock, before backend mutation. Captures
  // this raw File's exact CM before token only once, issues the same joined
  // session, and adopts it into the stable backend. This is no commit/flush or
  // native completion and may be called only by the genuine scoped issuer.
  X_STATUS PrepareHeaderAtOriginalWrite(vfs::File&);
  bool RequiresWholeOperationCheckpoint() const noexcept {
    return system_issuer_ && (system_issuer_->defer_until_whole_checkpoint ||
        !system_issuer_->required_artifacts.empty());
  }
  std::error_code ObserveJoinedGpdAtOriginalWrite(uint32_t,std::span<const uint8_t> native_header_index);
  // Real outer native IO/DB/close owner supplies quiescence. Revalidate each
  // last complete write against its actual physical seal; no cached byte
  // snapshot or passed flag alone can turn an intermediate write into commit.
  std::error_code SealJoinedSystemAtOriginalWholeCheckpoint();
  std::error_code SealSystemOutputAtOriginalCheckpoint(std::map<uint32_t,SealedGpd>);
  // Complete packet only: every semantically changed GPD is required; no
  // unrequested title, missing table, changed unknown record or partial pair
  // can publish. Exact native layout survives rather than HOST reserialization.
  std::error_code SealAtOriginalDbCut(std::map<uint32_t, SealedGpd>);
  // Caller must use the genuine outside-host-lock IO carrier and retain this
  // owner. This function does not invent wait permission or run nested PPC.
  xam::ProfileGpdTransactionAttempt PublishAtOriginalCommitCut();
  // HOST recovery only after genuine original request/DB/byte-use rundown.
  // Advances ONLY an actually attempted/uncertain/durable SAME transaction;
  // never starts an unjournaled failure, rewrites native result/notification,
  // or declares native cached File readiness. Unknown cache stays fenced.
  xam::ProfileGpdTransactionAttempt RecoverAttemptedAtActualRundown();
  // Only before a journal preparation was attempted, after actual native
  // views/uses have drained. Failure/expiry/destruction never implies cancel.
  std::error_code CancelAtOriginalQuiescence();
  // Managed File validated same unchanged cache/no-stage tuple; serial held.
  std::error_code CancelPristineAtActualNoopWithSerialHeld();
  // Genuine failed PRE-EDIT File binding plus complete original request/DB
  // rundown. No File was ever adopted and no stage/journal/bytes existed;
  // this releases only the exact unpublished model intent, never a cache.
  std::error_code CancelUnboundAtActualRundown();
  // Called only after the exact stable File actually switched from the sealed
  // stage to its matching committed tuple. Durability alone cannot release a
  // joined native cache milestone or let another HOST layout race promotion.
  std::error_code RequireActualCacheCheckpoint();
  class CacheCheckpoint final {
   public:
    ~CacheCheckpoint();
    void Apply() noexcept;
   private:
    friend class NativeProfileSavePublication;
    explicit CacheCheckpoint(std::unique_ptr<xam::ProfileGpdModelAuthority::NativeCacheCheckpointGuard> guard)
        : guard_(std::move(guard)) {}
    std::unique_ptr<xam::ProfileGpdModelAuthority::NativeCacheCheckpointGuard> guard_;
  };
  // Caller holds this SAME publication and actual File/stage locks. Every
  // try/admission/allocation occurs before its no-fail File readiness cut.
  std::unique_ptr<CacheCheckpoint> PrepareActualCacheCheckpoint(
      uint32_t,const std::shared_ptr<NativeProfileSaveGpdStage>&,std::error_code&);
  // Called after standalone or joined cache Apply and guard release.
  // Canonical allocation retains its own scope through native rundown.
  void ReleaseCacheCommittedMembers();
  // The genuine whole native current-table/IO participant supplies these real
  // stable Files and its owned FINAL native GPD prefix. This private consumer
  // supplies no issuer itself. It prepares BOTH cache swaps and the SAME model
  // release before a no-fail joint Apply; cached DBs/FDs may remain alive.
  X_STATUS PromoteJoinedAtActualNativeCheckpoint(object_ref<XFile> actual_raw,
      object_ref<XFile> actual_gpd,const std::shared_ptr<NativeProfileSaveManagedGpd>&,
      std::span<const uint8_t> actual_native_gpd_index);
  std::shared_ptr<xam::ProfileRosterNativeWriter> Source() const {
    return source_.load(std::memory_order_acquire);
  }
  // Same-parent epochs atomically publish immutable source values. Owned
  // return values prevent a retained stage reader from keeping a dangling
  // reference when the actual joint successor replaces the old source object.
  xam::ProfileGpdWriter WriterForStage() const { return Source()->writer(); }
  xam::ProfileGpdMutationOrigin OriginForStage() const { return Source()->origin(); }
  bool CurrentForStage(std::error_code& error) const {
    if(!original_byte_use_open_->load(std::memory_order_acquire) ||
        (system_issuer_ && !system_issuer_->NativeUseCurrent())) {
      error=std::make_error_code(std::errc::operation_canceled);return false;
    }
    const auto source=Source();
    if(!source){error=std::make_error_code(std::errc::operation_canceled);return false;}
    return source->Current(error);
  }
  // The genuine original allocation/whole-IO cut closes only this epoch's
  // GPD/PNG mutation. Header remains writable for the native descriptor/sign
  // tail. This supplies no IO drain or map/control success by itself.
  void CloseDataByteMutationAtOriginalAllocationCut() noexcept {
    data_byte_use_open_.store(false,std::memory_order_release);
  }
  bool CurrentForDataStage(std::error_code& error) const {
    if(!data_byte_use_open_.load(std::memory_order_acquire)) {
      error=std::make_error_code(std::errc::operation_canceled);return false;
    }
    return CurrentForStage(error);
  }
  // Actual whole-parent final close (or authentic terminal pre-edit refusal)
  // withdraws FUTURE byte mutation in ALL epochs. An intermediate Header/key
  // own-return never invokes this cut. It does not cancel pending storage,
  // retire cache/DB or fabricate success.
  void CloseOriginalByteMutation() noexcept {
    data_byte_use_open_.store(false,std::memory_order_release);
    original_byte_use_open_->store(false,std::memory_order_seq_cst);
    // Every actual Header session inherits this SAME parent flag before its
    // first byte exposure. No replaced raw pointer must be dereferenced here.
    // Retained diagnostic implementation for the old never-replaced session:
    if constexpr(false) {
      if(const auto header=header_mutation_session_.load(std::memory_order_seq_cst))header->CloseMutation();
    }
  }

  std::shared_ptr<NativeProfileSaveGpdStage> CreateManagedGpdStage(uint32_t,std::error_code&);
  std::error_code SealManagedGpdAtOriginalDbCut(uint32_t,std::span<const uint8_t> actual_native_header_index);
  std::shared_ptr<NativeProfileSavePictureStage> CreateManagedPictureStage(
      filesystem::ProfileArtifactKind,std::error_code&);
  // Actual native File owners must have genuinely closed before this cut.
  // Each physical PNG is fsynced/decoded/compared to the same allowed plan;
  // successful individual seals stay owned across a later member failure.
  std::error_code SealManagedPicturesAtOriginalFileCut();
  NativeProfileSavePublication() = default;
  std::mutex mutex_;
  std::atomic<std::shared_ptr<xam::ProfileRosterNativeWriter>> source_;
  std::optional<SystemFileIssuer> system_issuer_;
  // SAME source/session baseline for the current mutable native parent epoch.
  // Canonical compatibility and unknown/imported native allocation remain
  // separate: a valid Header alone never constructs this map authority.
  std::unique_ptr<xam::FreshProfileConEpoch::Live> canonical_live_;
  std::optional<std::weak_ptr<xam::FreshProfileConEpoch::AvatarCacheStage>> avatar_cache_;

  std::optional<SystemHeaderIssuer> header_issuer_;
  // Per-RawFile close belongs to the actual retained FolderContentPackage;
  // the existing CloseChild owns its exact native close witness. No second
  // input registry/owner or shared_ptr load is needed in that observer.
  // Immutable one-time GPD input publication. A Header-first operation binds
  // it only on its genuine later GetDB/CS/File before-edit use; ordinary read
  // captures cannot acquire an independent writer from this metadata.
  std::atomic<std::shared_ptr<const SystemGpdFileInput>> system_file_input_;
  std::shared_ptr<xam::ProfileGpdPendingMutation> pending_;
  std::shared_ptr<xam::ProfileGpdTransaction> transaction_;
  // Actual early stage admission. A session+initialization error is retained
  // for its exact physical artifact; failure/destruction never commits it.
  std::shared_ptr<filesystem::ProfileArtifactAdmission> joined_artifacts_;
  std::error_code joined_artifact_error_;
  std::shared_ptr<const filesystem::HostStorageSnapshotToken> header_before_at_io_;
  bool header_adopted_=false;
  std::shared_ptr<xam::NativeFolderContent> parent_header_policy_;
  bool parent_operation_=false;
  // Guarded by serial: one Header/main reservation is created before first
  // stage effects. Failure retains the same created/uncertain admission.
  bool parent_admission_attempted_=false;
  // Strong lifetime is held by joined_artifacts_, never reset/replaced during
  // this publication. The observer sees only this lock-free pointer and the
  // CM session's own atomic-only CloseMutation cut, never a mutex/ref drop.
  // Disabled original pointer diagnostic retained below. The shared original
  // admission flag now closes every same-parent Header epoch directly; no
  // replaced-session pointer/reclamation or extra retired-history is needed.
  using HeaderMutationSession=filesystem::ContentMutationOwner::ProfileHeaderPublication;
  static_assert(std::atomic<HeaderMutationSession*>::is_always_lock_free);
  std::atomic<HeaderMutationSession*> header_mutation_session_{nullptr};
  std::map<uint32_t,std::shared_ptr<NativeProfileSaveGpdStage>> stages_;
  std::map<uint32_t,std::shared_ptr<const NativeProfileGpdCheckpoint>> staged_checkpoints_;
  std::map<filesystem::ProfileArtifactKind,std::shared_ptr<NativeProfileSavePictureStage>> picture_stages_;
  std::map<filesystem::ProfileArtifactKind,std::vector<uint8_t>> picture_seals_;
  bool sealed_ = false, canceled_ = false, committed_ = false;
  bool cache_checkpoint_complete_=false;
  const std::shared_ptr<std::atomic<bool>> original_byte_use_open_=
      std::make_shared<std::atomic<bool>>(true);
  std::atomic<bool> data_byte_use_open_{true};
};
}  // namespace xe::kernel
