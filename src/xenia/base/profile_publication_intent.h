/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_BASE_PROFILE_PUBLICATION_INTENT_H_
#define XENIA_BASE_PROFILE_PUBLICATION_INTENT_H_
#include "xenia/base/profile_intent_owner.h"
#include "xenia/base/profile_gpd_snapshot.h"
#include <array>
#include <span>
#include <string>
#include "xenia/base/content_mutation_owner.h"
#include "xenia/base/snapshot_publication_set.h"
namespace xe::filesystem {
namespace detail {
std::error_code AdmitProfileIntentCompletion(size_t occupied, size_t unfinished);
}
enum class GpdIntentAction : uint64_t {
  kReplace = 1,
  kCreate = 2,
  kDelete = 3
};
struct GpdManagedSourceIdentity {
  ManagedDeviceIdentity::Uuid uuid{};
  uint64_t content_epoch = 0, directory = 0;
  bool operator==(const GpdManagedSourceIdentity&) const = default;
};
struct GpdIntentBinding {
  std::string source_id;
  uint32_t device_id = 0;
  uint64_t xuid = 0, source_generation = 0;
  std::filesystem::path profile_relative;
  GpdManagedSourceIdentity managed_source;
};
struct GpdIntentMutation {
  GpdIntentAction action = GpdIntentAction::kReplace;
  ProfileGpdSnapshotLoad before;
  std::vector<uint8_t> intended;
};
struct GpdIntentSummary {
  std::error_code error;
  std::filesystem::path journal;
  GpdIntentBinding binding;
  // Historical valid done record; does not assert current target bytes or
  // which process published them. Invalid/foreign/unknown records block load.
  bool done_record_valid = false;
  uint32_t format_version = 3;
};
struct GpdIntentFileReceipt {
  enum class State { kUnobserved, kBefore, kIntended, kConflict };
  State state = State::kUnobserved;
  std::error_code error;
  SnapshotPublicationReceipt publication;
  HostStorageRoot::ReplaceResult retry;
  HostStorageDurableObservation observation;
};
struct GpdIntentAttempt {
  std::error_code error;
  std::filesystem::path journal, done;
  bool intent_durable = false, done_durable = false;
  bool historically_complete = false;
  bool all_durable_sequentially_observed = false;
  std::vector<GpdIntentFileReceipt> files;
};
enum class ProfileArtifactKind : uint64_t {
  kGpd = 1, kPublic64 = 2, kPublic32 = 3, kPersonal64 = 4,
  kPersonal32 = 5, kAvatar64 = 6, kAvatar32 = 7, kThumbnail = 8,
  // External signed package Header; admitted only by the explicit05 path.
  kPackageHeader = 9, kAvatarAsset = 10
};
enum class ProfileArtifactAction : uint64_t {
  kReplace = 1, kCreate = 2, kDelete = 3, kObserve = 4
};
struct ProfileArtifactExpected {
  ProfileArtifactKind kind = ProfileArtifactKind::kGpd;
  uint32_t title_id = 0;
  std::shared_ptr<const HostStorageSnapshotToken> token;
};
struct ProfileArtifactMutation {
  ProfileArtifactKind kind = ProfileArtifactKind::kGpd;
  uint32_t title_id = 0;
  ProfileArtifactAction action = ProfileArtifactAction::kObserve;
  std::vector<uint8_t> intended;
};
// One issued actual source/profile/member admission, prepared before native
// staging. Values alone do not reconstruct its reservations or CM participant.
class ProfileArtifactAdmission final {
 public:
  ~ProfileArtifactAdmission();
  const std::vector<ProfileArtifactExpected>& expected() const;
  // Composition capability issued by actual admission, not a caller-filled
  // before/done flag. Retain through exact model/VFS publication or recovery.
  const std::shared_ptr<SnapshotPublicationSet>& members() const;
  // Metadata-only identity intersection for a retained early admission. It
  // grants no new source or IO rights and never reacquires reservations.
  bool Matches(const std::shared_ptr<const ProfileIntentOwner>&,
      const std::shared_ptr<const SnapshotRecoveryOwner>&,
      const GpdIntentBinding&) const;
  // Issued by the SAME admission before genuine raw-header staging. Empty
  // for legacy03/04 and ordinary PNG requests; never reconstructed from paths.
  const std::shared_ptr<ContentMutationOwner::ProfileHeaderPublication>& header() const;
 private:
  friend class ProfilePublicationIntentStore;
  struct Data;
  explicit ProfileArtifactAdmission(std::shared_ptr<Data>);
  std::shared_ptr<Data> data_;
};
struct ProfilePublicationIntentRecord;
// Explicit storage-only owner. Caller MUST gate every profile model/guest
// mutator and retain its actual ProfileStorageLease for Prepare/Advance.
// Startup Scan/Recover must precede profile model loading/default fallback.
// No manager/device callback, native completion or model/cache publication.
// Legacy03 remains GPD-only. Explicit04 adds the closed fixed-PNG/thumbnail
// family and same-guard Done; neither format is physical cross-file atomicity.
// Explicit05 joins one existing external package Header through the actual
// CM-issued session and SAME guard;03/04 bytes/grammar remain unchanged.
// Explicit06 uses the same keyed profile and member records with a separately
// authenticated signed-map replacement. Its compact Header length may change.
// Explicit07 adds the exact avatar cache directory identity and a bounded
// set of direct asset actions authenticated by the same signed map.
// Flat envelopes hold 1..16 actions. Aggregate raw payload stays <=256MiB.
// Replace, explicit observed-absent Create, and existing validated Delete are
// distinct typed actions. Delete retains raw before bytes in the durable intent
// and a protected recovery copy; empty intended bytes never authorize a write.
// Restart authority is the genuine managed UUID+format epoch and source/profile
// directory file-IDs. Runtime filesystem/mount IDs remain live admission pins.
class ProfilePublicationIntentStore final {
 public:
  ~ProfilePublicationIntentStore();
  static std::unique_ptr<ProfilePublicationIntentStore>
  Prepare(std::shared_ptr<const ProfileIntentOwner>,
          std::shared_ptr<const SnapshotRecoveryOwner>,
          GpdIntentBinding, std::vector<GpdIntentMutation>, std::error_code &,
          std::filesystem::path &attempted_journal,
          std::span<
              const std::shared_ptr<const HostStorageSnapshotToken>>
              model_dependencies = {});
  static std::shared_ptr<ProfileArtifactAdmission> AcquireArtifacts(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      std::shared_ptr<ContentMutationOwner>, GpdIntentBinding,
      std::vector<ProfileArtifactExpected> main_members, bool include_thumbnail,
      std::error_code&);
  // A non-null admission may accompany a later Header-stage initialization
  // error. Caller MUST retain it for exact artifact/rundown; no use/commit is
  // admitted until initialization succeeds. It never deletes that artifact.
  static std::shared_ptr<ProfileArtifactAdmission> AcquireHeaderArtifacts(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      std::shared_ptr<ContentMutationOwner>, GpdIntentBinding,
      std::vector<ProfileArtifactExpected> main_members,
      std::shared_ptr<const HostStorageSnapshotToken> actual_source_header,
      std::error_code&,std::shared_ptr<const std::atomic<bool>> original_mutation_open={});
  // The genuine whole producer supplies IO quiescence; only the SAME issued
  // admission can seal its CM-owned Header. This neither writes a journal nor
  // claims native/cache completion, and never exposes CM canonical commit.
  static std::shared_ptr<const std::vector<uint8_t>> SealAdmittedHeader(
      const std::shared_ptr<ProfileArtifactAdmission>&, std::error_code&);
  static std::unique_ptr<ProfilePublicationIntentStore> PrepareArtifacts(
      std::shared_ptr<ProfileArtifactAdmission>,
      std::vector<ProfileArtifactMutation>, std::error_code&,
      std::filesystem::path& attempted_journal,
      std::span<const std::shared_ptr<const HostStorageSnapshotToken>> dependencies = {});
  // One actual completed 05/06 epoch's SAME target/Header/member custody. No
  // journal is deleted or rolled back, and no new target lease is acquired.
  // Artifacts are prepared outside the final native guard; Join then retains
  // that guard and every existing metadata lock through whole no-fail Apply.
  class PreparedContinuation final {
   public:
    ~PreparedContinuation();
    std::error_code Join(const HostStorageContentSnapshot& complete_before);
    const std::shared_ptr<ProfileArtifactAdmission>& predecessor() const;
    const std::shared_ptr<ProfileArtifactAdmission>& successor() const;
    const HostStorageSnapshotBatch* batch() const;
    std::unique_ptr<HostStorageContentSnapshot> CaptureSuccessorSnapshot(
        std::error_code&) const;

    bool Apply() noexcept;
    void ReleaseLocksAfterApply() noexcept;
    // Retry only an actually released, unapplied preparation. Reuses the exact
    // next Header artifact/admission/target lease and own durable receipts;
    // creates no stage, reservation, journal, filesystem effect or authority.
    // Caller keeps this prior holder until ALL aggregate locks have left.
    std::unique_ptr<PreparedContinuation> RetryAfterReleasedAttempt(
        std::error_code&) const;
   private:
    friend class ProfilePublicationIntentStore;
    struct Data;
    explicit PreparedContinuation(std::unique_ptr<Data>);
    std::unique_ptr<Data> data_;
  };
  // A nonnull result+error retains real next Header artifacts. It grants no
  // active next admission until the whole caller completes Join and Apply.
  std::unique_ptr<PreparedContinuation> PrepareContinuationArtifacts(std::error_code&);
  // Exact own member tokens retained at THIS store's actual successful Done,
  // including its latest genuine durability retry. Observed unchanged rows
  // and the external Header are excluded. No equal recapture/currentness grant;
  // caller must join these under the real complete-after snapshot guard.
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>>
  CompletedOwnMemberTokens(std::error_code&) const;
  // Pure canonical profile-name derivation, never storage authority.
  static std::filesystem::path ProfileRelative(uint64_t xuid);
  // Called with actual owners before MVA guest admission. Canonical04 replays
  // without a profile slot/default model. Legacy03 retains lease-driven replay;
  // unknown/foreign records of either version fail without adoption.
  static std::error_code ReplayBeforeGuestAdmission(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      std::shared_ptr<ContentMutationOwner>);
  static std::vector<GpdIntentSummary> Scan(
      const ProfileIntentOwner&, std::error_code&);
  // Explicit stable binding supplied by real device/profile authority, never
  // resolved from an intent path/alias. Runtime source generation may differ
  // after restart; the journal retains its original generation as provenance.
  static std::unique_ptr<ProfilePublicationIntentStore> Recover(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      const std::filesystem::path& journal, GpdIntentBinding current_binding,
      std::shared_ptr<const HostStorageRoot> exact_profile,
      std::error_code&, std::shared_ptr<ContentMutationOwner> metadata_owner = {});
  GpdIntentAttempt Advance();
  std::unique_ptr<HostStorageSnapshotBatch> ValidatePublishedModelBatch(
      std::vector<std::shared_ptr<const HostStorageSnapshotToken>>, std::error_code&) const;
  // Join external artifacts to the caller's actual final model/VFS guard.
  // Call only after the SAME store's successful durable attempt; this is not
  // a replacement Done, completion flag, native cache or source authority.
  // The retained session/receipt checks its real committed Header under the
  // ALREADY-owned guard, without recursively acquiring the filesystem lock.
  std::error_code CheckPublishedArtifactsWithSnapshotGuard(
      const HostStorageSnapshotBatch&) const;
  const std::filesystem::path& journal() const { return journal_; }

 private:
  friend class ProfilePublicationIntentTestAccess;
  friend class xe::kernel::xam::FreshProfileConEpochTestAccess;
  ProfilePublicationIntentStore() = default;
  struct ArtifactState;
  static std::shared_ptr<ProfileArtifactAdmission> AcquireArtifactsInternal(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>,
      std::shared_ptr<ContentMutationOwner>, GpdIntentBinding,
      std::vector<ProfileArtifactExpected>, bool, std::error_code&,
      const std::filesystem::path& recovering_journal = {},
      std::shared_ptr<const HostStorageSnapshotToken> actual_source_header = {},
      std::shared_ptr<const std::atomic<bool>> original_mutation_open={});
  static std::unique_ptr<ProfilePublicationIntentStore> RecoverArtifacts(
      std::shared_ptr<const ProfileIntentOwner>,
      std::shared_ptr<const SnapshotRecoveryOwner>, std::shared_ptr<ContentMutationOwner>,
      const std::filesystem::path&, GpdIntentBinding,
      std::shared_ptr<const HostStorageRoot>, std::error_code&);
  // Deny-only controlled interruption for the existing private lifecycle
  // fixture, after an actual durable member step. Production never selects it;
  // it is not a native Cancel, failed backend receipt or completion grant.
  GpdIntentAttempt AdvanceArtifacts(size_t stop_after_real_members = 0,
                                    bool stop_during_avatar_asset_write = false);
  std::unique_ptr<ArtifactState> artifacts_;

  static std::vector<GpdIntentSummary> ScanLocked(
      const ProfileIntentOwner&, std::error_code&);
  std::shared_ptr<const ProfileIntentOwner> owner_;
  std::shared_ptr<const SnapshotRecoveryOwner> recovery_;
  std::shared_ptr<const HostStorageRoot> view_;
  std::shared_ptr<const HostStorageSnapshotToken> journal_token_;
  std::filesystem::path journal_;
  std::unique_ptr<ProfilePublicationIntentRecord> record_;
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>>
      published_;
  // Filled only at the successful actual joined Done path, not by an old Done
  // record or sequential observations. Currentness is still checked at Join.
  std::vector<std::shared_ptr<const HostStorageSnapshotToken>> completed_current_;

  std::shared_ptr<const HostStorageIntentLease> target_lease_;
  bool recovered_ = false;
};
}  // namespace xe::filesystem
#endif
