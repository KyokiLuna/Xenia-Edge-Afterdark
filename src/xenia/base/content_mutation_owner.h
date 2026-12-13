/**
 * Xenia : Xbox 360 Emulator Research Project
 * Released under the BSD license - see LICENSE in the root for details.
 */
#ifndef XENIA_BASE_CONTENT_MUTATION_OWNER_H_
#define XENIA_BASE_CONTENT_MUTATION_OWNER_H_
#include <atomic>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include "xenia/base/content_mutation_wire.h"
#include "xenia/base/content_package_mutation_wire.h"
#include "xenia/base/managed_device_identity.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/base/snapshot_publisher.h"
namespace xe::vfs {
class StfsTransferSource;
}
namespace xe::kernel { class NativeProfileSavePublication; }
namespace xe::kernel::xam { class ContentManager; class ProfilePackageDeletion; class NativeFolderContent; class NativeFolderContentTestAccess; class FreshProfileConEpoch; class FreshProfileConEpochTestAccess; }
namespace xe::filesystem {
class ManagedVolumeAuthority;
class ManagedStorageBootstrap;
class ManagedBootstrapCreationPermit;
class SnapshotPublicationSet;
class ProfilePublicationIntentStore;
class ProfilePublicationIntentTestAccess;
// One exact managed Content epoch. Factory admission and restart recovery run
// before catalog/guest publication. This is a separate journal purpose from
// profile intents, format phases and single-file backup storage.
class ContentMutationOwner final : public std::enable_shared_from_this<ContentMutationOwner> {
  struct PackageDeletionRecord;
 public:
  using Kind = content_mutation_wire::Kind;
  struct Receipt {
    std::error_code error;
    std::string nonce;
    bool prepared_durable = false, metadata_published = false;
    bool directory_published = false, observed = false, durable = false;
    bool complete = false, stream_admitted_durable = false;
    bool packed_file_published = false;
    SnapshotPublicationReceipt metadata;
    bool aborted_before_publication = false;
    std::vector<std::filesystem::path> preserved_artifacts;
  };
  // Portable fallback for an already admitted Cache leaf. The callback owns
  // the stream only; the volume owns custody, publication, and rollback.
  HostStorageRoot::ReplaceResult PublishNamedCacheImport(
      const HostStorageRoot& cache, const std::filesystem::path& leaf,
      const FileHandle& input, const RetainedFileMetadata& metadata,
      const std::function<std::error_code(FileHandle&)>& write,
      const std::atomic<bool>* canceled, bool& recovery_pending);
  const std::error_code& error() const { return error_; }
  // Cached only: safe for registry/catalog admission. Not an observing proof.
  bool ready() const {
    return !error_ && !blocked_.load(std::memory_order_acquire) && identity_ &&
           !identity_->retiring();
  }
  bool idle() const {
    return ready() && active_.load(std::memory_order_acquire) == 0;
  }
  bool has_pending_move() const {
    return pending_move_.load(std::memory_order_acquire);
  }
  struct PackageReceipt {
    std::error_code error;
    std::string nonce;
    bool prepared_durable = false, quarantined = false;
    bool header_removed = false, retirement_durable = false;
    bool space_retired = false, observed = false, complete = false;
   private:
    friend class ContentMutationOwner;
    friend class xe::kernel::xam::ContentManager;
    friend class xe::kernel::xam::ProfilePackageDeletion;
    // Only the actual Delete producer can mint this exact owner/record. Public
    // booleans, a nonce or current absence alone are not completion authority.
    std::shared_ptr<PackageDeletionRecord> deletion_;
  };
  // Consumes the genuine retained-tree proof. No guest path/ID or ordinary
  // absent token can authorize retirement; all member leases must be drained.
  PackageReceipt Delete(std::unique_ptr<HostStorageContentTree>,
      std::shared_ptr<const HostStorageSnapshotToken> exact_header,
      const std::atomic<bool>* canceled = nullptr);
  // Directory projection only: keeps the exact package inode, complete raw
  // Header and actual metadata-thumbnail inode. Packed containers need a real
  // writer/format adapter and are refused before any stage or public change.
  PackageReceipt Truncate(std::unique_ptr<HostStorageContentTree>,
      std::shared_ptr<const HostStorageSnapshotToken> exact_header,
      const std::atomic<bool>* canceled = nullptr);

  // One owner-issued regular primary input with exact namespace and FD custody.
  // This is raw byte access only. A format owner validates the retained bytes
  // before a paired operation can identify the source as a particular format.
  class RawPackageInput final {
   public:
    ~RawPackageInput();
    RawPackageInput(const RawPackageInput&) = delete;
    uint64_t size() const;
    const content_mutation_wire::Identity& source_identity() const;
    const std::filesystem::path& package() const;
    uint64_t primary_file() const;
    // Recheck at actual transfer admission and before complete preparation.
    // Reads themselves use the one retained policy handle, never a pathname.
    std::error_code CheckCurrent() const;
    FileIoResult Read(uint64_t offset, std::span<uint8_t> output) const;

   private:
    friend class ContentMutationOwner;
    friend class xe::vfs::StfsTransferSource;
    RawPackageInput() = default;
    std::shared_ptr<ContentMutationOwner> owner_;
    std::shared_ptr<const HostStorageRoot> admission_root_;
    std::shared_ptr<HostStorageRoot> package_view_, companion_view_;
    std::unique_ptr<HostStorageContentTree> tree_;
    std::unique_ptr<FileHandle> file_;
    RetainedFileMetadata before_;
  };
  bool Visible(const std::filesystem::path& package) const;
  std::unique_ptr<HostStorageContentTree> CapturePackage(
      const std::filesystem::path&, std::error_code&,
      std::shared_ptr<const HostStorageRoot> admission_root = {}) const;
  enum class HeaderParents { kPrepareIfMissing, kExistingOnly };
  std::shared_ptr<const HostStorageSnapshotToken> CaptureMetadata(
      Kind, const std::filesystem::path& package,
      const std::filesystem::path& exact_target, std::error_code&,
      HeaderParents = HeaderParents::kPrepareIfMissing) const;
  // expected is a real complete load from this exact epoch. It is rechecked
  // under the common namespace reservation before creating any journal/stage.
  // The caller merges format fields into its complete bytes; tails/padding
  // are never synthesized or discarded by this format-neutral owner.
  Receipt WriteMetadata(Kind, const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> expected,
      std::span<const uint8_t> intended,
      const std::atomic<bool>* canceled = nullptr);
  // Creates the header plus ONE initially empty package directory. A genuine
  // orphan Header may already exist: its exact supplied before snapshot and
  // full raw bytes remain under the existing publisher/backup contract. Header and
  // directory can be physically published at different crash points, but are
  // hidden/reserved until durable Done. Restart reconciles exact identities.
  Receipt Create(const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> expected_header,
      std::span<const uint8_t> header,
      const std::atomic<bool>* canceled = nullptr);
  // Publish a complete bounded initial tree and its Header through this SAME
  // journal/namespace engine. No public empty directory is filled afterward.
  // Members are detached bytes, never authority; target/header must be absent.
  Receipt CreateInitial(const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> expected_header,
      std::span<const uint8_t> header,
      std::span<const ContentPackageInitialMember> members,
      const std::atomic<bool>* canceled = nullptr);
  // Retain both absent public leaves while the producer assembles a private,
  // bounded initial tree. Only Commit supplies the complete raw Header.
  // One stage per owner. Use and destroy outside GCRC after its producer has
  // stopped. Abandonment enters existing opaque private-stage recovery.
  class InitialCreateStage final {
   private:
    struct Data;

   public:
    ~InitialCreateStage();
    InitialCreateStage(const InitialCreateStage&) = delete;
    InitialCreateStage& operator=(const InitialCreateStage&) = delete;
    // Stock fresh creation creates Account and writes its entire authenticated
    // envelope in one File write. The caller proves the actual native request
    // and envelope semantics. This writer keeps both public leaves fenced,
    // holds only the private Account file and requires an explicit close.
    class AccountWriter final {
     public:
      ~AccountWriter();
      AccountWriter(const AccountWriter&) = delete;
      AccountWriter& operator=(const AccountWriter&) = delete;
      FileIoResult Write(size_t offset, std::span<const uint8_t>);
      std::error_code Close();

     private:
      friend class InitialCreateStage;
      explicit AccountWriter(std::shared_ptr<Data>);
      const std::weak_ptr<Data> stage_;
      std::shared_ptr<Data> live_stage_;
      std::unique_ptr<FileHandle> file_;
      bool wrote_ = false;
    };
    std::unique_ptr<AccountWriter> OpenAccountWriter(std::error_code&);
    bool MatchesDestination(const ManagedDeviceIdentity&,
                            const std::filesystem::path&) const;
    // The original initial allocation reads from this immutable set. Recipe
    // bytes are moved in and matched to the actual written stage. The retained
    // source grants no file-open, native allocation or publication authority.
    class MemberSource final : public ContentPackageStreamSource {
     public:
      std::span<const ContentPackageStreamMember> members() const override;
      FileIoResult Read(size_t, uint64_t, std::span<uint8_t>) override;
      std::error_code CheckCurrent() const override;
      std::span<const ContentPackageInitialEntry> entries() const { return entries_; }
      bool MatchesDestination(const ManagedDeviceIdentity&,
                              const std::filesystem::path&) const;

     private:
      friend class InitialCreateStage;
      explicit MemberSource(const std::shared_ptr<Data>&);
      std::weak_ptr<Data> stage_;
      std::vector<ContentPackageStreamMember> members_;
      std::vector<ContentPackageInitialEntry> entries_;
      std::vector<std::vector<uint8_t>> bytes_;
    };
    std::unique_ptr<MemberSource> SealAllocationMembers(
        std::vector<ContentPackageInitialMember>&&, std::error_code&,
        const std::atomic<bool>* canceled = nullptr);
    std::error_code PutMembers(
        std::span<const ContentPackageInitialMember>,
        const std::atomic<bool>* canceled = nullptr);
    // Make the exact Header snapshot durable in the existing private
    // preparation journal. A later Commit can publish this same prepared
    // file without writing it a second time. Destruction before Commit
    // remains an unpublished preparation that ordinary recovery can abort.
    std::error_code PrepareHeaderForFlush(std::span<const uint8_t> header,
        const std::atomic<bool>* canceled = nullptr);
    Receipt Commit(std::span<const uint8_t> header,
                   const std::atomic<bool>* canceled = nullptr);

   private:
    friend class ContentMutationOwner;
    explicit InitialCreateStage(std::shared_ptr<Data>);
    std::error_code PutMembersLocked(std::span<const ContentPackageInitialMember>,
        const std::atomic<bool>*);
    std::shared_ptr<Data> data_;
  };
  std::unique_ptr<InitialCreateStage> BeginInitialCreateStage(
      const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> expected_header,
      std::error_code&);
  // Bounded native-host reads into the same owned journal/staging engine.
  // The source is borrowed only for this synchronous call and is never queued.
  Receipt CreateStream(const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> expected_header,
      std::span<const uint8_t> header, ContentPackageStreamSource& source,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr);
  // Reconcile authenticated publication duties and preparation-only aborts.
  // Partial control bytes/private setup are preserved, never adopted. Foreign
  // identities and irreconcilable third states still deny availability. A Done
  // or abort marks its recorded duty, never a fresh UI success receipt.
  std::error_code Recover();
  // Owned metadata only, never retained storage authority. Includes opaque
  // private control temps and preservation destinations from actual recovery.
  std::vector<std::filesystem::path> PreservedArtifacts() const;
  class FlushReservation final {
   public:
    ~FlushReservation();
    FlushReservation(const FlushReservation&) = delete;
    FlushReservation& operator=(const FlushReservation&) = delete;
   private:
    friend class ContentMutationOwner;
    FlushReservation(std::shared_ptr<ContentMutationOwner> owner,
        std::shared_ptr<HostStorageRoot> view, std::filesystem::path package)
        : owner_(std::move(owner)), view_(std::move(view)), package_(std::move(package)) {}
    std::shared_ptr<ContentMutationOwner> owner_;
    std::shared_ptr<HostStorageRoot> view_;
    std::filesystem::path package_;
  };
  std::unique_ptr<FlushReservation> BeginFlush(
      const std::filesystem::path& package, std::error_code&);
  // Caller first drains actual queued package I/O. This performs real common
  // file + directory barriers and the separate metadata parent barrier.
  std::error_code Flush(FlushReservation&,
                        const std::filesystem::path& exact_header);
  // Opaque joined metadata admission. Only the common profile publication
  // store may prepare it; the real CM epoch owns its flat thumbnail namespace
  // and active-operation count until the complete outer scope/batch drains.
  class ProfileThumbnailParticipant final {
   public:
    ~ProfileThumbnailParticipant();
   private:
    friend class ContentMutationOwner;
    friend class ProfilePublicationIntentStore;
    struct Data;
    explicit ProfileThumbnailParticipant(std::shared_ptr<Data>);
    const std::shared_ptr<const HostStorageSnapshotToken>& expected() const;
    std::error_code CheckCurrent(const SnapshotPublicationSet&) const;
    std::shared_ptr<Data> data_;
  };


  // Pure source-owned format policy. This contains public verification data
  // only, invokes no native/guest/IO callbacks, and supplies no source/writer
  // authority by itself. CM installs it before native worker admission.
  class NativeHeaderFormat {
   public:
    virtual ~NativeHeaderFormat() = default;
    virtual bool SameBinding(const NativeHeaderFormat&) const noexcept = 0;
    virtual std::error_code ValidateCurrent(const std::filesystem::path& package,
        std::span<const uint8_t> complete_header) const = 0;
    virtual std::error_code ValidateNativeChange(const std::filesystem::path& package,
        std::span<const uint8_t> before, std::span<const uint8_t> intended) const = 0;
    virtual std::error_code ValidateCanonicalReplay(
        const ManagedDeviceIdentity&, const std::filesystem::path&,
        std::span<const uint8_t>, std::span<const uint8_t>,
        ContentPackageStreamSource&) const {
      return std::make_error_code(std::errc::operation_not_supported);
    }
   protected:
    NativeHeaderFormat() = default;
  };
  class ProfileHeaderPublication;
  // The live journal supplies only its actual namespace/payload changes.
  // The signed map's producer independently supplies the immutable expected changes.
  struct CanonicalMemberMutation {
    std::filesystem::path relative;
    bool existed;
    std::optional<std::span<const uint8_t>> output;
    bool directory = false;
  };
  // Source-owned canonical-map format proof, issued only by the existing
  // FreshProfileConEpoch producer after validating its same live baseline,
  // complete overlay and REAL native signed aligned Header. This owns no
  // writer/Task/IO completion and is not constructible from detached spans.
  class CanonicalProfileMapChange final {
   private:
    friend class xe::kernel::xam::FreshProfileConEpoch;
    friend class ProfileHeaderPublication;
    struct Member {
      std::filesystem::path relative;
      bool existed;
      std::shared_ptr<const std::vector<uint8_t>> output;
      bool directory = false;
    };
    CanonicalProfileMapChange(
        std::shared_ptr<const HostStorageSnapshotToken> before,
        std::vector<uint8_t> actual_native,
        std::shared_ptr<const std::vector<uint8_t>> intended,
        std::shared_ptr<const void> source,
        std::shared_ptr<const std::vector<Member>> members,
        std::shared_ptr<HostStorageContentSnapshot> snapshot)
        :before_(std::move(before)),actual_native_(std::move(actual_native)),
         intended_(std::move(intended)),source_(std::move(source)),
         members_(std::move(members)), snapshot_(std::move(snapshot)) {}
    const std::shared_ptr<const HostStorageSnapshotToken> before_;
    const std::vector<uint8_t> actual_native_;
    const std::shared_ptr<const std::vector<uint8_t>> intended_;
    const std::shared_ptr<const void> source_;
    const std::shared_ptr<const std::vector<Member>> members_;
    const std::shared_ptr<HostStorageContentSnapshot> snapshot_;
  };
  // ONE external signed Header participant of the SAME profile transaction.
  // Issued only by the complete store after source/profile/members admission;
  // neither a guest path nor a native packet can construct this authority.
  // Destruction releases views only and NEVER publishes or cancels a journal.
  // Retire/destroy the last operation owner outside GCRC/metadata locks.
  class ProfileHeaderPublication final {
   public:
    ~ProfileHeaderPublication();
    ProfileHeaderPublication(const ProfileHeaderPublication&) = delete;
    FileIoResult Read(size_t, std::span<uint8_t>);
    FileIoResult Write(size_t, std::span<const uint8_t>);
    std::error_code Resize(size_t);
    std::error_code Flush();
    std::optional<RetainedFileMetadata> Query(std::error_code&);
    // Metadata only through this SAME actual member admission. Returned
    // layout keeps independent native pins, not the member reservation scope.
    std::unique_ptr<HostStorageContentLayout> CaptureMemberLayout(std::error_code&) const;
    // Complete flat bytes through this same source/member admission. The
    // caller must separately join actual native IO/session quiescence and
    // native FAT metadata before deriving/persisting an STFS descriptor.
    std::unique_ptr<HostStorageContentSnapshot>
    CaptureMemberSnapshot(std::error_code &) const;
    // Deny future writes without taking a lock, waiting or implying native
    // cancellation/completion. A real already-entered IO owner may drain.
    void CloseMutation() noexcept;
    const std::filesystem::path& package() const;
    const std::filesystem::path& target() const;
    const std::filesystem::path& stage_artifact() const;
    const std::shared_ptr<const HostStorageSnapshotToken>& expected() const;
   private:
    friend class ContentMutationOwner;
    friend class ProfilePublicationIntentStore;
    friend class xe::kernel::NativeProfileSavePublication;
    // The existing canonical-epoch producer may join this exact issued
    // Header with its complete member batch; it gains no raw write policy.
    friend class xe::kernel::xam::FreshProfileConEpoch;
    friend class ContentMutationOwnerTestAccess;
    friend class xe::kernel::xam::FreshProfileConEpochTestAccess;
    friend class xe::kernel::xam::NativeFolderContentTestAccess;
    struct Data;
    explicit ProfileHeaderPublication(std::shared_ptr<Data>);
    // Only the whole owner, after the actual native IO quiescence, may seal.
    // The stable cached File need not be destroyed. Seal closes mutation on
    // its first attempt, drains our IO mutex, flushes and retains exact bytes.
    // The CM/native header parser must validate the COMPLETE signed output
    // before it records this role. Parseability alone is not write authority.
    std::shared_ptr<const std::vector<uint8_t>> Seal(std::error_code&);
    // Prove and remove the exact unpublished before-image stage after the
    // parent has closed byte admission without issuing a File authority.
    std::error_code DiscardUnissuedBeforeImage();
    // Actual native signer/write/count receipt is supplied by the whole owner;
    // this format proof only authorizes the compact host-translation map tail.
    // Its source-owned factory already validates native crypto/allowed fields;
    // the generic thumbnail-only change policy is never broadened.
    std::shared_ptr<const std::vector<uint8_t>> SealCanonicalMap(
        std::shared_ptr<const CanonicalProfileMapChange>,std::error_code&);
    bool HasSealedCanonicalMap() const;
    std::error_code CheckSealedCanonicalMembers(
        std::span<const CanonicalMemberMutation>) const;
    std::shared_ptr<HostStorageContentSnapshot> GetSealedAvatarCacheEdits(
        std::vector<CanonicalMemberMutation>&) const;
    // Only the typed durable journal can reconstruct this exact transition.
    std::error_code SealRecoveredCanonicalMap(std::span<const uint8_t> before,
                                             std::span<const uint8_t> intended,
                                             ContentPackageStreamSource& successor);
    std::error_code FinishSealingMap(const FileHandleInfo&,
        std::shared_ptr<const std::vector<uint8_t>>, std::optional<size_t> write_offset);

    std::error_code CheckCurrent(const SnapshotPublicationSet&) const;
    std::error_code CheckWithSnapshotGuard(const SnapshotPublicationSet&,
        const HostStorageSnapshotBatch&,
        const std::shared_ptr<const HostStorageSnapshotToken>&) const;
    // Transfers the ONE actual native stage into the common CAS publisher;
    // the PIS must durably record the complete joined intent BEFORE Commit.
    const PreparedSnapshotPublication* PrepareCanonical(
        const SnapshotPublicationSet&, std::error_code&);
    SnapshotPublicationReceipt CommitCanonical(const SnapshotPublicationSet&);
    // Metadata-only actual retained publication receipt. No new path capture,
    // source/writer/cache authority or durable native completion. The caller
    // must already own the SAME committed whole transaction and validate this
    // token in its real prepared cache participant before a stable swap.
    std::shared_ptr<const HostStorageSnapshotToken> RetainedPublishedCacheToken(
        std::error_code&) const;
    // A next Header stage is prepared on the SAME existing reserved namespace
    // after actual durable publication, never by re-reserving a public path.
    // A nonnull result plus error owns a real created/uncertain artifact and
    // must remain with the parent; abandoning it never claims cancellation.
    std::shared_ptr<ProfileHeaderPublication> PrepareSuccessorArtifacts(
        std::shared_ptr<const HostStorageSnapshotToken>,std::error_code&);
    class PreparedContinuation final {
     public:
      ~PreparedContinuation();
      void Apply() noexcept;
      void ReleaseLocksAfterApply() noexcept;
     private:
      friend class ProfileHeaderPublication;
      struct State;
      explicit PreparedContinuation(std::unique_ptr<State>);
      std::unique_ptr<State> state_;
    };
    std::unique_ptr<PreparedContinuation> PrepareContinuation(
        const SnapshotPublicationSet&,std::shared_ptr<SnapshotPublicationSet>,
        const HostStorageSnapshotBatch&,
        std::shared_ptr<ProfileHeaderPublication>,std::error_code&);

    std::shared_ptr<Data> data_;
  };

 private:
  friend class xe::kernel::xam::FreshProfileConEpoch;
  friend class SnapshotPublicationSet;
  friend class xe::kernel::xam::ContentManager;
  friend class xe::vfs::StfsTransferSource;
  friend class xe::kernel::xam::ProfilePackageDeletion;
  friend class xe::kernel::xam::NativeFolderContent;
  friend class ProfilePublicationIntentTestAccess;
  bool InstallNativeHeaderFormat(std::shared_ptr<const NativeHeaderFormat>, std::error_code&);
  friend class ProfilePublicationIntentStore;
  std::error_code RepairEmptyProfileHeader(
      const std::filesystem::path& package,
      const std::filesystem::path& target,
      std::shared_ptr<const HostStorageSnapshotToken> account,
      std::span<const uint8_t> descriptor, const std::atomic<bool>* canceled);
  std::shared_ptr<ProfileThumbnailParticipant> PrepareProfileThumbnail(
      const std::filesystem::path& exact_package,
      const std::shared_ptr<SnapshotPublicationSet>&, std::error_code&);
  std::shared_ptr<ProfileHeaderPublication> PrepareProfileHeader(
      const std::filesystem::path& exact_package,
      std::shared_ptr<const HostStorageSnapshotToken> actual_source_header,
      const std::shared_ptr<SnapshotPublicationSet>&, std::error_code&,
      std::shared_ptr<const std::atomic<bool>> original_mutation_open={});
  friend class ManagedVolumeAuthority;
  friend class ManagedStorageBootstrap;
  friend class ContentMutationOwnerTestAccess;
  friend class InitialCreateStageTestAccess;
  friend class xe::kernel::xam::NativeFolderContentTestAccess;
  ContentMutationOwner() = default;
  static std::shared_ptr<ContentMutationOwner> OpenInternal(
      std::shared_ptr<HostStorageRoot> content,
      std::shared_ptr<const ManagedDeviceIdentity>,
      std::shared_ptr<HostStorageRoot> private_parent,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      std::shared_ptr<const HostStorageIntentLease> source_lease,
      bool allow_initialize,
      ManagedBootstrapCreationPermit* creation = nullptr);
  // Detached existing XCMOWN1 bytes plus actual native root IDs; no authority.
  static std::vector<uint8_t> BootstrapMarker(
      const ManagedDeviceIdentity&, const HostStorageRoot& root,
      const HostStorageRoot& records, const HostStorageRoot& staging,
      std::error_code&);
  Receipt Mutate(Kind, const std::filesystem::path&,
      std::shared_ptr<const HostStorageSnapshotToken>, std::span<const uint8_t>,
      const std::atomic<bool>*, std::error_code post_stage_parent_error = {},
      std::span<const ContentPackageInitialMember> initial = {},
      unsigned stop_boundary = 0,
      // Private deny-only fault ceiling, applied after the genuine native
      // capacity observation. Never increases capacity or grants authority.
      std::optional<uint64_t> initial_space_ceiling = {});
  class FolderTransferSource final : public ContentPackageStreamSource,
                                     public ContentPackageTransferReader {
   public:
    ~FolderTransferSource() override;
    std::span<const ContentPackageStreamMember> members() const override;
    FileIoResult Read(size_t member, uint64_t offset, std::span<uint8_t>) override;
    FileHandle* BorrowTransferMember(size_t, std::error_code&) override;
    std::error_code CheckCurrent() const override;
    std::error_code CheckCompleteRead() override;
    std::span<const uint8_t> header() const;

   private:
    friend class ContentMutationOwner;
    FolderTransferSource() = default;
    std::shared_ptr<ContentMutationOwner> owner_;
    std::shared_ptr<const uint8_t> transfer_;
    std::unique_ptr<HostStorageContentTree> tree_;
    std::shared_ptr<HostStorageRoot> package_view_, header_view_;
    std::shared_ptr<const HostStorageSnapshotToken> header_;
    std::vector<ContentPackageStreamMember> members_;
    size_t open_member_ = SIZE_MAX;
    std::unique_ptr<FileHandle> file_;
  };
  std::unique_ptr<FolderTransferSource> BeginFolderTransfer(
      const std::filesystem::path& package, const std::filesystem::path& header,
      std::shared_ptr<const HostStorageRoot> admission, std::error_code&,
      bool reserve_retirement = false);
  // Value key retained by the paired operation. Only the actual destination
  // owner can join it to current physical publication custody.
  struct StreamPublicationKey {
    content_mutation_wire::Identity identity;
    std::filesystem::path package;
    std::string nonce;
    std::array<uint8_t, 32> done_digest{};
    bool operator==(const StreamPublicationKey&) const = default;
  };
  class StreamPublicationCustody final {
   public:
    ~StreamPublicationCustody();
    StreamPublicationCustody(const StreamPublicationCustody&) = delete;
    const StreamPublicationKey& key() const { return key_; }
    // Destination evidence only. The paired owner must separately authenticate
    // the original input, its source claims and the linked retirement intent.
    std::error_code CheckCurrent(const StreamPublicationKey&) const;
    struct InitialLayout {
      std::unique_ptr<HostStorageContentLayout::Guard> layout;
      RetainedFileMetadata header;
    };
    // Consume the existing exact reservations and return a short metadata
    // guard. The bound metadata belongs to the ordinary source, so it can
    // outlive the reservations when the live entry is attached.
    std::optional<InitialLayout> CaptureInitialLayout(
        const StreamPublicationKey&, std::error_code&) const;
    bool IsInitialDestination(const ContentMutationOwner&,
        const HostStorageRoot&, const std::filesystem::path&) const;

   private:
    friend class ContentMutationOwner;
    StreamPublicationCustody() = default;
    StreamPublicationKey key_;
    std::shared_ptr<ContentMutationOwner> owner_;
    std::weak_ptr<const uint8_t> transfer_;
    std::shared_ptr<const HostStorageRoot> admission_root_;
    std::shared_ptr<HostStorageRoot> package_view_, header_view_;
    struct InitialPublication {
      std::filesystem::path header;
      uint64_t package_file = 0, header_file = 0;
      std::vector<uint8_t> header_bytes;
      std::vector<ContentPackageTreeEntry> members;
    };
    std::optional<InitialPublication> initial_;
    // The native stamps were collected during the existing byte proof.
    // Revalidate them before deleting the source without rehashing the copy.
    struct MovePublication {
      InitialPublication published;
      std::vector<ContentPackageChangeTime> change_times;
    };
    std::optional<MovePublication> move_;
    std::error_code CheckRetirementPeer(const StreamPublicationKey&) const;
  };
  struct HeldStreamPublication {
    Receipt receipt;
    std::unique_ptr<StreamPublicationCustody> custody;
  };
  PackageReceipt RetireTransferredFolder(FolderTransferSource& source,
      const StreamPublicationCustody& destination, const std::atomic<bool>* canceled,
      bool stop_after_prepared = false, bool stop_after_retire = false);
  std::error_code PrepareInitialHeaderLocked(InitialCreateStage::Data&,
      std::span<const uint8_t> header, const std::atomic<bool>* canceled);
  Receipt CommitInitial(InitialCreateStage&, std::span<const uint8_t>,
      const std::atomic<bool>*, StreamPublicationCustody*);
  // Retain the same completed namespace permits as streamed publication.
  // The caller performs the exact source/package activation before release.
  HeldStreamPublication CommitInitialWithCustody(InitialCreateStage&,
      std::span<const uint8_t>, std::shared_ptr<const HostStorageRoot> admission_root,
      const std::atomic<bool>* canceled = nullptr);
  HeldStreamPublication CreateStreamWithCustody(
      const std::filesystem::path& package,
      std::shared_ptr<const HostStorageSnapshotToken> header_before,
      std::span<const uint8_t> header, ContentPackageStreamSource& source,
      std::shared_ptr<const HostStorageRoot> admission_root,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      ContentPackageTransferObserver* observer = nullptr);
  // Only the native transfer owner constructs the format-verified raw byte
  // source. This is an absent-destination copy, with no retirement semantics.
  HeldStreamPublication CreatePackedStreamWithCustody(
      const std::filesystem::path& package, ContentPackageStreamSource&,
      std::shared_ptr<const HostStorageRoot> admission_root,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      uint64_t stop_after_bytes = UINT64_MAX, unsigned stop_publication = 0,
      ContentPackageTransferObserver* observer = nullptr);
  std::unique_ptr<StreamPublicationCustody> ReobserveStreamPublication(
      const StreamPublicationKey&,
      std::shared_ptr<const HostStorageRoot> admission_root, std::error_code&);
  std::unique_ptr<RawPackageInput> CaptureRawPackageInput(
      const std::filesystem::path& package,
      std::shared_ptr<const HostStorageRoot> admission_root, std::error_code&);
  std::error_code CheckStreamAdmissionRoot(const HostStorageRoot&) const;
  void HoldStreamPublication(StreamPublicationCustody&,
                             std::shared_ptr<HostStorageRoot> package,
                             std::shared_ptr<HostStorageRoot> header);
  Receipt StreamInternal(
      const std::filesystem::path&,
      std::shared_ptr<const HostStorageSnapshotToken>, std::span<const uint8_t>,
      ContentPackageStreamSource&, const std::atomic<bool>*,
      std::atomic<uint64_t>*, uint64_t stop_after_bytes = UINT64_MAX,
      std::optional<uint64_t> space_ceiling = {},
      std::atomic<bool>* cancel_after_authentication = nullptr,
      unsigned preparation_boundary = 0,
      StreamPublicationCustody* custody = nullptr, bool packed = false,
      unsigned stop_publication = 0,
      ContentPackageTransferObserver* observer = nullptr);
  std::error_code RollbackStream(const content_mutation_wire::Record&,
      std::span<const uint8_t>, const std::shared_ptr<HostStorageRoot>&,
      const std::shared_ptr<HostStorageRoot>&);
  enum class PackageBoundary { kNone, kQuarantined, kHeaderCommitted };
  PackageReceipt DeleteInternal(std::unique_ptr<HostStorageContentTree>,
      std::shared_ptr<const HostStorageSnapshotToken>, const std::atomic<bool>*,
      bool stop_after_prepared, bool stop_after_retire = false,
      content_package_mutation_wire::Kind kind = content_package_mutation_wire::Kind::kDelete,
      PackageBoundary boundary = PackageBoundary::kNone);
  // Retains the SAME original tree on a pre-preparation refusal. The ordinary
  // consuming API above remains unchanged; the issued profile capsule must
  // never recapture a new expected tree/Header merely because a retry is busy.
  PackageReceipt DeleteRetainedInternal(std::unique_ptr<HostStorageContentTree>&,
      std::shared_ptr<const HostStorageSnapshotToken>, const std::atomic<bool>*,
      bool stop_after_prepared, bool stop_after_retire = false,
      content_package_mutation_wire::Kind kind = content_package_mutation_wire::Kind::kDelete,
      PackageBoundary boundary = PackageBoundary::kNone, bool retain_outcome = true,
      PackageReceipt* retained_progress = nullptr,
      const StreamPublicationCustody* move_destination = nullptr,
      FolderTransferSource* move_source = nullptr);
  PackageReceipt ObservePackageDeletion(const PackageReceipt&);
  // Metadata-only terminal evidence for the SAME retired operation. This is
  // neither current path absence nor permission to touch a replacement source.
  bool IsSealedPackageDeletion(const PackageReceipt&) const;
  PackageReceipt CaptureAbsentPackageDeletion(const std::filesystem::path&,
      std::shared_ptr<const HostStorageSnapshotToken>);
  PackageReceipt AdvancePackage(const content_package_mutation_wire::Record&,
      std::span<const uint8_t>, std::shared_ptr<HostStorageRoot> package_reserved,
      std::shared_ptr<HostStorageRoot> header_reserved, bool recovering,
      bool stop_after_retire = false, PackageBoundary boundary = PackageBoundary::kNone,
      std::shared_ptr<PackageDeletionRecord> retained_delete = {},
      const StreamPublicationCustody* move_destination = nullptr);
  std::error_code RecoverPackageIntent(
      const content_package_mutation_wire::Record&, std::span<const uint8_t>,
      const std::set<std::filesystem::path>& present,
      std::map<std::filesystem::path, uint64_t>& known_directories,
      const StreamPublicationCustody* move_destination = nullptr);
  // The registry supplies actual configured peers after local replay. A
  // serialized identity alone cannot authorize opening another volume.
  std::error_code ResumeMoveRetirements(ContentMutationOwner& destination,
      const std::shared_ptr<const HostStorageRoot>& destination_root);
  void ForgetMoveRetirement(const std::string& nonce);
  std::error_code AppendRecord(const std::filesystem::path&, std::span<const uint8_t>);
  // Actual Header and package permits obtained from the same managed epoch.
  // Namespace admission does not depend on the final Header bytes and grants
  // no publication authority by itself.
  struct MutationNamespace {
    std::shared_ptr<HostStorageRoot> metadata;
    std::shared_ptr<HostStorageRoot> package;
    std::shared_ptr<const HostStorageSnapshotToken> before;
    void Release() const;
  };
  std::optional<MutationNamespace> ReserveMutationNamespace(
      const content_mutation_wire::Record&, const HostStorageSnapshotToken&,
      std::error_code&);
  void RetainMutationNamespace(const content_mutation_wire::Record&,
      const MutationNamespace&, std::shared_ptr<const HostStorageRoot> initial_stage = {});
  struct InitialPreparationHandoff {
    std::shared_ptr<const HostStorageRoot> stage;
    bool& retained;
  };
  std::error_code BeginPreparation(content_mutation_wire::Record&,
      const MutationNamespace&, std::span<const uint8_t>, std::vector<uint8_t>&,
      const InitialPreparationHandoff* private_stage = nullptr);
  std::error_code AbortPreparation(const content_mutation_wire::Preparation&,
      std::span<const uint8_t>, const std::shared_ptr<HostStorageRoot>&,
      const std::shared_ptr<HostStorageRoot>&, unsigned stop_boundary = 0);
  uint64_t RetainedInitialStageDirectory(std::string_view nonce) const;
  std::error_code PreserveArtifact(content_mutation_wire::Preservation,
      const std::shared_ptr<HostStorageRoot>&, unsigned stop_boundary = 0);
  std::error_code ObservePreparationBackup(const content_mutation_wire::Preparation&);
  std::error_code CheckPreparationBefore(const content_mutation_wire::Preparation&,
                                       const HostStorageSnapshotToken&) const;
  std::error_code RecoverPreparations(const std::vector<std::filesystem::path>&,
      const std::set<std::filesystem::path>&,
      std::map<std::filesystem::path, uint64_t>&);
  std::error_code RecoverLocked();
  std::vector<uint8_t> CacheImportMarker(uint64_t file) const;
  Receipt Advance(const content_mutation_wire::Record&,
                  std::span<const uint8_t> encoded,
                  std::shared_ptr<HostStorageRoot> reserved,
                  std::shared_ptr<HostStorageRoot> package_reserved,
                  std::unique_ptr<PreparedSnapshotPublication>, bool recovery,
                  unsigned stop_boundary = 0,
                  StreamPublicationCustody* custody = nullptr);
  std::error_code CheckCurrent() const;
  std::error_code EnsureParents(const std::filesystem::path&,
                               const HostStorageRoot&) const;
  content_mutation_wire::Identity wire_identity_;
  std::shared_ptr<const HostStorageIntentLease> source_lease_;
  std::shared_ptr<HostStorageRoot> content_, parent_, records_, staging_;
  std::shared_ptr<const ManagedDeviceIdentity> identity_;
  std::shared_ptr<const SnapshotRecoveryOwner> recovery_;
  // Installed once for this actual CM epoch, before native source publication.
  std::shared_ptr<const NativeHeaderFormat> native_header_format_;
  // Serializes actual host operations, never held by native/GCRC/model locks
  // and never across guest/UI callbacks. StreamSource is synchronous native
  // host I/O, not an emulated provider dispatch. Cached state uses atomics only.
  mutable std::mutex operation_mutex_;
  std::atomic<uint64_t> active_{0};
  std::atomic<bool> blocked_{true};
  // Preserve pending reservations on error; explicit Recover reuses/replaces
  // them outside catalog locks. No owner/operation strong-reference cycle.
  struct PendingReservation {
    std::string nonce;
    std::shared_ptr<HostStorageRoot> view;
    std::weak_ptr<PackageDeletionRecord> deletion;
    // Before a canonical plan, recovery must preserve this exact private
    // directory inode before releasing either initial-create claim.
    uint64_t initial_stage_directory = 0;
    std::shared_ptr<const HostStorageRoot> initial_stage_pin;
  };
  std::map<std::filesystem::path, PendingReservation> pending_reservations_;
  // Production bound reserves canonical/temporary/abort phases together
  // (create12, metadata4, retirement6). Tests may lower this
  // private budget to exercise the real filesystem path without huge trees.
  size_t maximum_records_ = 8192;
  // Deny-only source-test interruption after real private writes/rename.
  std::string record_stop_suffix_;
  unsigned record_stop_boundary_ = 0;
  std::optional<uint64_t> preparation_space_ceiling_;
  std::error_code error_;
  std::vector<std::filesystem::path> preserved_artifacts_;
  std::atomic<bool> initial_create_live_{false};
  std::map<std::string, StreamPublicationKey> deferred_moves_;
  std::atomic<bool> pending_move_{false};
  // Guarded by operation_mutex_. Recovery cannot consume the durable pending
  // stream while its original caller is using the two borrowed Files.
  bool transfer_callback_live_ = false;
};
}  // namespace xe::filesystem
#endif
