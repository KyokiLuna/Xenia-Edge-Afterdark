/**
 * Xenia : Xbox 360 Emulator Research Project
 * Released under the BSD license - see LICENSE in the root for details.
 */
#ifndef XENIA_BASE_HOST_STORAGE_H_
#define XENIA_BASE_HOST_STORAGE_H_
#include <atomic>
#include <chrono>
#include <stop_token>
#include "xenia/base/content_package_tree.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>
#include "xenia/base/filesystem.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/base/mapped_memory.h"
namespace xe::kernel { class ConsoleDataOwner; }
namespace xe::kernel::xam { class FreshProfileConEpoch; }
namespace xe::vfs { class HostPathEntry; }
namespace xe::filesystem {
namespace content_package_mutation_wire { struct Record; }
inline constexpr uint64_t kHostStorageReserve = 20ull << 30;
struct HostStorageSnapshot {
  bool available = false;
  bool read_only = true;
  uint64_t capacity_bytes = 0, available_bytes = 0, reserve_bytes = 0;
  uint64_t usable_bytes = 0;
  std::error_code error;
};
// One live OS space authority and admission lock per host filesystem. This is
// not a usage ledger. The optional query is an isolated fault-test seam.
class HostStorageGuestProjection;
class ManagedVolumeAuthority;
class ContentMutationOwner;
class HostStorageRoot;
class HostStorageManagedMetadata;
class HostStorageBootstrapDirectory;
class ManagedStorageBootstrap;
class ManagedBootstrapGuestAdmissionPermit;
// Call-local diagnostic scalars only. The caller reads after the real joined
// operation; this receipt owns no resource and grants no storage permission.
struct HostStorageFailureObservation {
  uint32_t operation=0,reason=0,line=0,error_category=0,available=0;
  int32_t error_value=0;
  uint64_t root=0,space=0,filesystem=0,file=0,guard_owner=0,guard_request=0;
  void Capture(uint32_t op,uint32_t why,uint32_t at,
               const std::error_code& error) noexcept {
    if(line || !error)return;
    operation=op;reason=why;line=at;error_value=error.value();
    error_category=&error.category()==&std::generic_category()?1u:
        &error.category()==&std::system_category()?2u:3u;
  }
};
// No destructor/callback, allocation, locking or error-message formatting.
struct HostStorageFailureScope {
  HostStorageFailureObservation* observation;
  const std::error_code& error;
  uint32_t operation,reason=0;
  void At(uint32_t why) noexcept {reason=why;}
  void Capture(uint32_t line) const noexcept {
    if(observation)observation->Capture(operation,reason,line,error);
  }
};
// Synchronous, negative-only cancellation/deadline for host preparation. It
// grants no file, mount or source authority. Link only retained lifetimes and
// destroy after the real host operation returns, never an abandoned IO wait.
class HostStoragePreparationWait final {
 public:
  explicit HostStoragePreparationWait(std::chrono::steady_clock::time_point deadline)
      : deadline_(deadline) {}
  HostStoragePreparationWait(const HostStoragePreparationWait&) = delete;
  HostStoragePreparationWait& operator=(const HostStoragePreparationWait&) = delete;
  bool LinkCancellation(std::stop_token token);
  bool LinkCancellationFlag(std::shared_ptr<const std::atomic<bool>>);
  std::span<const std::stop_token> cancellation_tokens() const { return tokens_; }
  std::span<const std::shared_ptr<const std::atomic<bool>>> cancellation_flags() const { return flags_; }
  std::error_code Check() const;
  std::chrono::steady_clock::time_point deadline() const { return deadline_; }
  std::stop_token token() const { return stop_.get_token(); }
  void PauseForExternalLock() const;
 private:
  struct ForwardStop {
    std::stop_source* target;
    void operator()() const noexcept { target->request_stop(); }
  };
  const std::chrono::steady_clock::time_point deadline_;
  std::stop_source stop_;
  std::vector<std::unique_ptr<std::stop_callback<ForwardStop>>> links_;
  std::vector<std::stop_token> tokens_;
  std::vector<std::shared_ptr<const std::atomic<bool>>> flags_;
};
struct GuestHostBacking {
  std::filesystem::path path;
  bool subtree = false;
  std::optional<FileHandleInfo> opened_file = std::nullopt;
  std::shared_ptr<const HostStorageGuestProjection> projection = {};
  bool requires_projection = false;
  // Call-local exact declared Root, used only for negative lifetime cuts.
  // The resulting mount must not own this (a source may itself own a mount).
  std::shared_ptr<const HostStorageRoot> source;
};
class HostStorageGuestMount {
 public:
  ~HostStorageGuestMount();

 private:
  friend class HostStorageProtection;
  friend class HostStorageRoot;
  struct State;
  explicit HostStorageGuestMount(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
// Minted only by the managed-device initializer. This is a retained native
// source/exclusion capability, never a caller-provided list of ignored names.
class HostStorageGuestProjection final {
 public:
  ~HostStorageGuestProjection();
 private:
  friend class HostStorageRoot;
  friend class HostStorageProtection;
  friend class ManagedVolumeAuthority;
  friend class ContentMutationOwner;
  friend class HostStorageManagedMetadata;
  struct State;
  explicit HostStorageGuestProjection(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
// Read-only namespace coordinates. Every directory identity used below owns a
// genuine nofollow native pin, including ancestors; inode reuse cannot turn an
// expired directory into authority. Mount IDs are intentionally irrelevant to
// physical conflict DENIAL across bind aliases. This grants no IO permission.
// Capture before model/GCRC/namespace locks. Comparisons use metadata only.
class HostStorageDirectoryIdentity final {
 public:
  static std::shared_ptr<const HostStorageDirectoryIdentity> Capture(
      const std::filesystem::path&, std::error_code&);
  ~HostStorageDirectoryIdentity();
  const std::filesystem::path& path() const;
  bool MatchesNativeDirectory(uint64_t filesystem, uint64_t directory) const;
  // Positive routing/permission requires actual rebased entry identity.
  bool SameEntry(const std::filesystem::path& entry,
      const HostStorageDirectoryIdentity& other,
      const std::filesystem::path& other_entry,
      bool ascii_folded_leaf = false) const;
  bool OverlapsKnown(const std::filesystem::path& entry,
      const HostStorageDirectoryIdentity& other,
      const std::filesystem::path& other_entry, bool structural,
      bool ascii_folded_leaf = false) const;
  // Conservative denial also closes unresolved same-FS bind-boundary ancestry.
  bool Overlaps(const std::filesystem::path& entry,
      const HostStorageDirectoryIdentity& other,
      const std::filesystem::path& other_entry, bool structural,
      bool ascii_folded_leaf = false) const;
  // Rebase an observed entry onto this real directory, including physical
  // aliases. Empty means this directory itself; nullopt means outside it.
  std::optional<std::filesystem::path> RelativeEntry(
      const HostStorageDirectoryIdentity& other,
      const std::filesystem::path& other_entry) const;
 private:
  struct State;
  explicit HostStorageDirectoryIdentity(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
class HostStorageSpace : public std::enable_shared_from_this<HostStorageSpace> {
 public:
  using Query = std::function<std::filesystem::space_info(
      const std::filesystem::path&, std::error_code&)>;
  class MutationGuard {
   public:
    ~MutationGuard();
    MutationGuard(const MutationGuard&) = delete;
    MutationGuard& operator=(const MutationGuard&) = delete;
    std::error_code Admit(uint64_t allocation_bound);
    // Metadata-only check; the actual guard must stay on its owning thread.
    bool IsOwnedByCurrentThread() const noexcept;
    std::shared_ptr<const HostStorageFileLease> TrackOpen(
        const std::filesystem::path&, const FileHandleInfo&,
        bool exclusive = false, bool namespace_scope = false,
        std::shared_ptr<const HostStorageFileLease> parent_permit = {},
        bool content_io = false, bool ascii_folded_leaf = false,
        std::shared_ptr<const HostStorageDirectoryIdentity> namespace_origin = {},
        std::filesystem::path namespace_entry = {},
        std::shared_ptr<const HostStorageDirectoryIdentity> namespace_tree = {},
        bool observe_committed_layout = false);
    bool Conflicts(
        const std::filesystem::path&, bool subtree, uint64_t filesystem,
        uint64_t file,
        const std::shared_ptr<const HostStorageFileLease>& permitted = {},
        bool allow_existing_content_io = false,
        std::shared_ptr<const HostStorageDirectoryIdentity> query_identity = {},
        std::filesystem::path query_relative = {},
        bool allow_retained_snapshot_readers = false);
    bool Reserved(const std::filesystem::path&, const FileHandleInfo&,
        const std::shared_ptr<const HostStorageFileLease>& permitted = {},
        bool allow_clean_content_overwrite = false);
    void Moved(const std::shared_ptr<const HostStorageFileLease>&,
               const std::filesystem::path&);

   private:
    friend class HostStorageSpace;
    struct State;
    explicit MutationGuard(std::unique_ptr<State>);
    std::unique_ptr<State> state_;
  };
  static std::shared_ptr<HostStorageSpace> ForPath(const std::filesystem::path&,
                                                   uint64_t reserve,
                                                   std::error_code&,
                                                   Query isolated_query = {});
  HostStorageSnapshot Observe(const std::filesystem::path&) const;
  bool NativeAuthorityFor(uint64_t filesystem_id) const;
  // Cached physical-coordinate denial only. No filesystem observation or
  // mutation-owner lock. Unknown native origin cannot bypass an active claim.
  bool ContentNamespaceReserved(const std::filesystem::path&, bool structural,
      const std::shared_ptr<const HostStorageFileLease>& permitted,
      const std::shared_ptr<const HostStorageDirectoryIdentity>& root_identity,
      const std::filesystem::path& relative,
      const FileHandleInfo* layout_directory = nullptr) const;
  std::unique_ptr<MutationGuard> Begin(const std::filesystem::path&,
      std::error_code&, std::shared_ptr<const HostStorageDirectoryIdentity> = {});
  // Only host preparation outside inherited namespace/model/owner locks.
  // One deadline is shared with every subsequent phase of that preparation.
  std::unique_ptr<MutationGuard> BeginPreparation(const std::filesystem::path&,
      std::error_code&, HostStoragePreparationWait&,
      std::shared_ptr<const HostStorageDirectoryIdentity> identity = {},
      HostStorageFailureObservation* diagnostic = nullptr);
  // Admission cannot wait on another process while a namespace caller owns
  // GCRC. Busy is explicit; no guest-memory/provider callbacks run here.
  std::unique_ptr<MutationGuard> TryBegin(const std::filesystem::path&,
      std::error_code&, std::shared_ptr<const HostStorageDirectoryIdentity> = {},
      HostStorageFailureObservation* diagnostic = nullptr);
  ~HostStorageSpace();

 private:
  friend class HostStorageRoot;
  bool MutationOwnedByCurrentThread() const noexcept;
  struct State;
  explicit HostStorageSpace(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
class PolicyFileHandle;
class HostStorageSnapshotToken;
class HostStorageSnapshotStage;
class HostStorageSnapshotBatch;
class SnapshotPublicationSet;
class HostStorageSnapshotTestAccess;
class HostStorageManagedMetadata;
class ManagedDeviceIdentity;
class ProfileIntentOwner;
class HostStorageIntentLease;
class ManagedFormatGuestAdmissionPermit;
struct HostStorageRootIdentity {
  uint64_t filesystem = 0, directory = 0, mount = 0;
  bool operator==(const HostStorageRootIdentity&) const = default;
};
// A matched current file can be durable without this process having published
// it. This observation intentionally contains no publication token/status.
struct HostStorageDurableObservation {
  std::error_code error;
  bool matched = false, durable = false;
};
struct HostStorageBootstrapPublication {
  std::error_code error;
  bool published = false, durable = false;
  // Native construction root; its exact capsule retains private protection
  // until typed private refinement or atomic public admission has succeeded.
  std::shared_ptr<HostStorageRoot> canonical_root;
};
struct HostStorageBootstrapRecordPublication {
  std::error_code error;
  bool published = false, durable = false;
};
class HostStorageBootstrapDirectory final {
 public:
  ~HostStorageBootstrapDirectory();
  HostStorageBootstrapDirectory(const HostStorageBootstrapDirectory&) = delete;
  HostStorageBootstrapDirectory& operator=(const HostStorageBootstrapDirectory&) = delete;
  const std::shared_ptr<HostStorageRoot>& root() const;
  const std::filesystem::path& target() const;
  const std::filesystem::path& staging() const;
  uint64_t native_directory() const;
 private:
  friend class HostStorageRoot;
  friend class HostStorageProtection;
  friend class ManagedStorageBootstrap;
  friend class SnapshotRecoveryOwner;
  friend class HostStorageBootstrapTestAccess;
  struct State;
  explicit HostStorageBootstrapDirectory(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
// Closed internal operation purposes. No public API accepts this as authority;
// only the typed publisher friends may enter a private snapshot lane.
enum class PrivateSnapshotPurpose { kOrdinary, kMediaReference, kCacheTable };
class HostStorageRoot : public std::enable_shared_from_this<HostStorageRoot> {
 public:
  static constexpr size_t kMaximumSnapshotBatchTokens = 4096;
  static constexpr uint64_t kMaximumSnapshotBatchBytes = 256ull << 20;
  struct IntentWriteResult {
    std::error_code error;
    size_t bytes = 0;
    bool created = false, durable = false;
  };
  struct ReplaceResult {
    std::error_code error;
    bool published = false;
    bool backup_created = false;
    bool durable = false;
    std::shared_ptr<const HostStorageSnapshotToken> current;
  };
  // Native path spellings reject embedded NULs before any OS observation;
  // relative descendants use the same rule before resolving a component.
  static std::shared_ptr<HostStorageRoot> Open(
      const std::filesystem::path&, bool read_only, std::error_code&,
      uint64_t reserve = 0,
      std::shared_ptr<HostStorageSpace> space = {});
  ~HostStorageRoot();
  const std::filesystem::path& path() const;
  const std::shared_ptr<const HostStorageDirectoryIdentity>&
  directory_identity() const;  // retained metadata only
  bool read_only() const;
  bool native_filesystem_authority() const;
  void Retire();
  bool LinkPreparationCancellation(HostStoragePreparationWait&) const;
  // Cached logical cancellation only. Includes owned parent generations; no
  // filesystem observation, metadata lock or guest callback.
  bool retiring() const;
  size_t open_file_count() const;
  HostStorageSnapshot Observe() const;
  // Flat console authority only: max64 regular owner-private files, no
  // directories/symlinks/special entries. Unknown content is preserved and
  // rejected, never repaired/removed. Owned view keeps protection alive.
  std::shared_ptr<HostStorageRoot> ProtectFlat(std::error_code&) const;
  // Separate flat recovery policy: owner-private regular snapshot copies,
  // max8192 entries; never relaxes the console max64 policy. Native authority
  // proof is required; overlap needs a genuine retained exclusion capability.
  std::shared_ptr<HostStorageRoot> ProtectRecovery(std::error_code&) const;
  // Distinct immutable paired-intent/done grammar and owner purpose. This
  // neither expands console max64 nor snapshot recovery grammar.
  std::shared_ptr<HostStorageRoot> ProtectProfileIntents(std::error_code&) const;
  bool is_profile_intent_private() const;
  bool is_recovery_private() const;
  bool is_guest_private() const;
  static bool HasProtectedGuestStorage();
  std::shared_ptr<HostStorageRoot> GuestView(std::error_code&) const;
  GuestHostBacking GuestBacking() const;
  bool has_guest_projection() const;
  bool ContentNamespaceReady(const std::filesystem::path& relative,
                             bool structural = false) const;
  // Also used by catalog namespace resolution before exposing a host path.
  // Structural operations reject ancestors of an exclusion before mutation.
  std::error_code CheckGuestAccess(const std::filesystem::path& relative,
                                  bool structural = false) const;
  bool format_eligible() const;
  // Host launch classification opens only an identity probe, then returns a
  // Subroot of THIS retained authority. A matched denial forbids path fallback.
  std::shared_ptr<HostStorageRoot> CaptureGuestDirectory(
      const std::filesystem::path&, bool force_readonly, bool& matched,
      std::error_code&) const;

  // nullopt declares unknown host provenance; it is denied with active
  // protection and prevents later private admission while that mount lives.
  // Empty declares a genuinely host-free guest device. No guest name resolver.
  // A selected read-only device can use an exact managed-copy backing; the
  // flag alone grants no access to a managed owner or its contents.
  static std::shared_ptr<const HostStorageGuestMount> AdmitGuestMount(
      std::optional<std::vector<GuestHostBacking>>, std::error_code&,
      HostStorageFailureObservation* diagnostic = nullptr,
      HostStoragePreparationWait* preparation = nullptr);
  static std::shared_ptr<const HostStorageGuestMount> AdmitGuestMount(
      std::optional<std::vector<GuestHostBacking>>, std::error_code&,
      HostStorageFailureObservation* diagnostic,
      HostStoragePreparationWait* preparation, bool selected_media_read_only);
  // Rights can only narrow. Missing children are never created implicitly.
  std::shared_ptr<HostStorageRoot> Subroot(const std::filesystem::path&,
                                           bool force_readonly,
                                           std::error_code&,
      HostStorageFailureObservation* diagnostic = nullptr) const;
  // A new local view also depends on a logical source generation. Physical
  // admission remains owned by this root's actual destination filesystem.
  std::shared_ptr<HostStorageRoot> WithDependency(
      std::shared_ptr<const HostStorageRoot>, std::error_code&) const;
  std::unique_ptr<FileHandle> OpenFile(const std::filesystem::path& relative,
                                       uint32_t access, std::error_code&,
                                       bool create_exclusive = false,
      HostStorageFailureObservation* diagnostic = nullptr) const;
  // Writes a newly created staged/journal file only; never truncates a target.
  FileIoResult WriteNewFile(const std::filesystem::path&,
                            std::span<const uint8_t>,
                            bool durable = true,
                            const std::atomic<bool>* canceled = nullptr) const;
  // Reserve exactly one regular file/initiating handle before logical FATX
  // overwrite. Later opens/maps and mutations through aliases fail busy until
  // this owned handle trims, flushes and closes. Old clusters remain reusable.
  std::unique_ptr<FileHandle> ReserveOverwrite(const std::filesystem::path&,
                                               std::error_code&) const;
  // On filesystems that support it, stage bytes on this volume without a
  // directory entry. Loss of the writer closes the inode without recovery I/O.
  std::unique_ptr<FileHandle> OpenUnlinkedStage(
      const std::filesystem::path& leaf, std::error_code&) const;
  // Publish at the exact same leaf, honoring the guest's case-insensitive
  // namespace. A successful link consumes the writer. The caller flushes the
  // parent directory and reports any failure after publication separately.
  std::error_code PublishUnlinkedStage(const std::filesystem::path& leaf,
                                      std::unique_ptr<FileHandle>&) const;
  std::error_code Create(const std::filesystem::path&, bool directory) const;
  std::error_code Remove(const std::filesystem::path&, bool recursive) const;
  // Remove a regular file only while its exact admitted leaf is still held.
  // Other readers and writers retain the ordinary removal conflict rules.
  std::error_code RemoveRetainedFile(
      const std::filesystem::path&,
      const std::shared_ptr<const HostStorageFileLease>&) const;
  // Reset one existing package leaf to an empty directory under the same
  // admission and lease guard. An existing directory keeps its identity and
  // the optional exact flat child name; a regular file becomes a directory.
  // All affected entries are preflighted before removal. This is not a durable
  // package transaction: a later native unlink/mkdir failure may be partial.
  std::error_code ResetDirectory(
      const std::filesystem::path&,
      const std::filesystem::path& preserved_leaf = {}) const;
  enum class RenameDestinationPolicy { kExact, kGuestAsciiFolded };
  std::error_code Rename(
      const std::filesystem::path& from, const std::filesystem::path& to,
      bool replace_existing,
      std::shared_ptr<const HostStorageFileLease> permitted = {},
      bool* mutation_entered = nullptr,
      RenameDestinationPolicy destination_policy =
          RenameDestinationPolicy::kExact) const;
  // Publish a staged regular file within one parent. Replacing an existing
  // target requires a new backup name; its original inode is retained before
  // the atomic replacement. A flush error
  // after rename has published=true and must never be treated as no mutation.
  ReplaceResult AtomicReplaceFile(
      const std::filesystem::path& staged, const std::filesystem::path& target,
      const std::filesystem::path& backup = {}) const;
  // Protected profile backups use an owned vault outside every guest mount.
  // Existing backup names fail unchanged; target/vault must share one actual
  // filesystem and its single admission owner.
  ReplaceResult AtomicReplaceFile(
      const std::filesystem::path& staged, const std::filesystem::path& target,
      std::shared_ptr<const HostStorageRoot> backup_root,
      const std::filesystem::path& backup) const;
  // Complete immutable load tokens, not a success-shaped empty fallback.
  // Missing returns a valid absent token; any unreadable/short/oversize payload
  // returns error and no token. All CAS operations share Mutation/Conflicts.
  // ASCII-folded final leaves resolve one exact spelling or reject ambiguity;
  // CAS rechecks that logical slot, including an originally absent target.
  std::shared_ptr<const HostStorageSnapshotToken> CaptureSnapshot(
      const std::filesystem::path&, uint64_t maximum, std::error_code&,
      bool ascii_folded_leaf = false) const;
  // The leaf is created exclusively and reserved against other opens/maps.
  // created can be true on later failure: preserve that uncertain file.
  std::unique_ptr<HostStorageSnapshotStage> CreateSnapshotStage(
      const std::filesystem::path&, bool& created, std::error_code&) const;
  ReplaceResult CompareAndPublishSnapshot(
      const HostStorageSnapshotToken& expected, HostStorageSnapshotStage& stage,
      std::span<const uint8_t> intended,
      std::shared_ptr<const HostStorageSnapshotToken> recovery = {}) const;
  // Delete exactly one existing flat snapshot leaf only after revalidating its
  // complete raw bytes/identity AND its separate durable protected backup under
  // the same Mutation/Conflicts authority. Publication means actual unlink,
  // not an empty write. A successful unlink mints an absent publication token.
  ReplaceResult CompareAndDeleteSnapshot(
      const HostStorageSnapshotToken& expected,
      std::shared_ptr<const HostStorageSnapshotToken> recovery) const;
  // After published=true/durable=false, reconcile exact new bytes/identity or
  // an actually deleted slot's absence before retrying fsync. Ordinary read
  // tokens (including missing files) never convey publication authority.
  ReplaceResult RetrySnapshotDurability(
      std::shared_ptr<const HostStorageSnapshotToken>) const;
  // Revalidate an immutable observed token and sync its real file and parent.
  // This is observation, not publication or authority to retry a replacement.
  // No metadata/namespace lock may be held by the caller.
  HostStorageDurableObservation ObserveSnapshotDurability(
      const HostStorageSnapshotToken&) const;
  // Actual target-namespace reservation, revalidated against this immutable
  // flat token before return. All later IO must use the returned owned view.
  // It exempts only its real permit; foreign file/tree aliases still conflict.
  // A lifetime fence for a committed regular file may additionally allow a
  // read-only, guarded census of its exact owning directory. The observer
  // gains neither file-open permission nor ownership of the reservation.
  enum class SnapshotLayoutVisibility { kExclusive, kCommittedMetadata };
  std::shared_ptr<HostStorageRoot> ReserveSnapshotFile(
      std::shared_ptr<const HostStorageSnapshotToken>, std::error_code&,
      SnapshotLayoutVisibility = SnapshotLayoutVisibility::kExclusive) const;
  bool IsSnapshotReservationOf(const HostStorageRoot&) const;
  // Metadata-only release after the view was retired and its actual consumers
  // drained. Retiring the view permanently prevents old callers resuming IO.
  std::error_code ReleaseRetiredSnapshotReservation() const;
  // Validate all exact current snapshots under ONE actual filesystem mutation
  // owner. The returned guard keeps that owner until destruction. It mints no
  // publication/retry authority. Acquire outside GCRC/model locks; consumers
  // may only TRY their metadata locks while retaining it, never wait for them.
  std::unique_ptr<HostStorageSnapshotBatch> ValidateSnapshotBatch(
      std::vector<std::shared_ptr<const HostStorageSnapshotToken>>,
      std::error_code&) const;
  // A protected immutable intent may be created only while this genuine batch
  // still owns the SAME native filesystem admission. No callbacks or nested
  // Mutation occur. Errors after exclusive creation preserve the partial file.
  IntentWriteResult
  WriteNewIntentWithSnapshotGuard(const HostStorageSnapshotBatch &,
                                  const std::filesystem::path &,
                                  std::span<const uint8_t>) const;
  std::error_code FlushDirectory(
      const std::filesystem::path& relative = {}) const;
  // Flush one existing directory subtree under the common Mutation authority.
  // Inventory is bounded to 4096 entries (including the selected directory),
  // depth 64, and retained native descriptors; OS limits/errors are preserved.
  // Every single-link regular file is synced before child-first directories.
  // Symlinks, special/multi-link files, mount crossings, protected overlaps and
  // exclusive overwrite reservations fail. Existing ordinary handles may stay
  // open, but their cooperating writes are excluded for the entire operation.
  // No data/namespace writes, capacity admission or guest/provider callbacks.
  // The caller must not hold GCRC. Unrelated host writers are outside this
  // authority. A later error can follow partial successful syncs.
  std::error_code FlushTree(
      const std::filesystem::path& relative = {}) const;
  // Relative empty observes this exact retained root. Otherwise retain a
  // bounded, source-confined native directory/member census without
  // reading payloads or adopting the DELETE/TRUNCATE operation's authority.
  // Read-only roots and compatible live Files are allowed. Namespace/private
  // protection, actual root generation, real mount and nofollow checks remain.
  // The caller must own a host-I/O scope outside GCRC; later use revalidates.
  std::unique_ptr<HostStorageContentLayout> CaptureContentLayout(
      const std::filesystem::path&, std::error_code&) const;
  std::error_code ReadFile(const std::filesystem::path&, uint64_t maximum,
                           std::vector<uint8_t>& output) const;
  std::unique_ptr<MappedMemory> MapRead(const std::filesystem::path&,
                                        size_t offset, size_t length,
                                        std::error_code&) const;

 private:
  friend class PolicyFileHandle;
  friend class HostStorageProtection;
  friend class ProfileIntentOwner;
  friend class SnapshotRecoveryOwner;
  friend class SnapshotPublisher;
  friend class xe::kernel::ConsoleDataOwner;
  friend class ContentMutationOwner;
  friend class xe::vfs::HostPathEntry;
  // Bound only to a read-only regular member opened by the signed VFS view.
  // Snapshot CAS can replace its name while its actual descriptor is retained.
  std::unique_ptr<FileHandle> OpenRetainedSnapshotReader(
      const std::filesystem::path&, uint32_t access, std::error_code&) const;
  friend class xe::kernel::xam::FreshProfileConEpoch;
  // Closed CM external-header join only. This reservation is over the real
  // Header parent, separate from the profile-root batch. Never projects its
  // token into that profile root or grants ../ / arbitrary multi-root IO.
  // Requires the SAME actually held native filesystem guard, outside GCRC.
  std::error_code ValidateExternalContentHeaderWithSnapshotGuard(
      const HostStorageSnapshotBatch&, const HostStorageRoot& content_source,
      const std::filesystem::path& exact_package,
      const std::filesystem::path& exact_header_target,
      const HostStorageSnapshotToken& actual_header) const;
  static std::error_code ValidateContentMetadataHeaderCoordinate(
      const HostStorageRoot&,const std::filesystem::path&,
      const HostStorageSnapshotToken&,HostStorageSpace::MutationGuard&);
  // Physical Header token comparison only. Both closed callers prove the
  // SAME source/space/native guard and namespace role before this helper.
  std::error_code ValidateContentHeaderTokenWithBorrowedGuard(
      HostStorageSpace::MutationGuard&, const HostStorageSnapshotToken&) const;
  friend class CacheStorageOwner;
  friend class MediaReferenceStore;
  friend class ManagedMediaCopyOwner;
  // The copy owner calls this only after validating its durable Ready row.
  // The view carries one exact backing and no private mutation rights.
  std::shared_ptr<HostStorageRoot> CaptureManagedMediaGuestRoot(
      const std::shared_ptr<HostStorageRoot>& exact_copy,
      std::error_code&) const;
  friend class HostStorageSnapshotTestAccess;
  friend class SnapshotPublicationSet;
  friend class HostStorageManagedMetadata;
  friend class ManagedDeviceIdentity;
  friend class ManagedVolumeAuthority;
  friend class ManagedVolumeAuthorityTestAccess;
  friend class ManagedStorageContext;
  friend class ManagedStorageBootstrap;
  friend class HostStorageBootstrapDirectory;
  friend class HostStorageBootstrapTestAccess;
  // Issued scoped/typed participants only. Distinct actual reservations must
  // describe the same retained native directory/space as the original view.
  // One real MutationGuard validates all bytes and projects only observations;
  // callers cannot construct a rebased token or supply this authority list.
  static std::unique_ptr<HostStorageSnapshotBatch> ValidateJoinedSnapshotBatch(
      std::shared_ptr<const HostStorageRoot> original,
      std::span<const std::shared_ptr<const HostStorageSnapshotToken>> actual,
      std::vector<std::shared_ptr<const HostStorageSnapshotToken>> projected,
      std::error_code&);
  friend class HostStorageContentLayout;
  std::error_code RemoveInternal(
      const std::filesystem::path&, bool recursive,
      const std::shared_ptr<const HostStorageFileLease>& permitted) const;
  // Exact CM/profile scope only: metadata/FD observation through the SAME
  // existing member permits. Returned layout is rebound to this ordinary CM
  // source and retains NO publication namespace permits or payload rights.
  std::unique_ptr<HostStorageContentLayout> CaptureAdmittedContentLayout(
      const std::filesystem::path& exact_package,
      std::shared_ptr<const HostStorageRoot> exact_profile_scope,
      std::error_code&) const;
  std::unique_ptr<HostStorageContentLayout> CaptureContentLayoutInternal(
      const std::filesystem::path &, bool exact_current_root, std::error_code &,
      HostStorageSpace::MutationGuard *borrowed_guard = nullptr) const;
  friend class ProfilePublicationIntentStore;
  IntentWriteResult WriteNewProfileDoneWithSnapshotGuard(
      const HostStorageSnapshotBatch&, const std::filesystem::path&,
      std::span<const uint8_t>) const;
  IntentWriteResult WriteNewProfileRecordWithSnapshotGuard(
      const HostStorageSnapshotBatch&, const std::filesystem::path&,
      std::span<const uint8_t>, bool completion) const;
  std::shared_ptr<HostStorageRoot> MountedFilesystemRoot(std::error_code&) const;
  std::shared_ptr<HostStorageRoot> IndependentNamespaceView(std::error_code&) const;
  // Physical bootstrap parents outlive a logical source generation. Issued
  // only from this current source's actual EX lease; no guest/format role.
  std::shared_ptr<HostStorageRoot> RetainBootstrapNamespace(
      const HostStorageIntentLease&, std::error_code&) const;
  // Internal physical copy only; callers retain the typed native admission.
  std::shared_ptr<HostStorageRoot> CloneNativeLineage(std::error_code&) const;
  std::error_code PrivateDirectory() const;
  // Cache bootstrap only: before any guest admission, the source may contain
  // only its exact retained private binding and already-decoded marker inode.
  // This observes names/IDs; it neither adopts nor removes unknown payloads.
  std::error_code CheckCacheBootstrapSource(
      const HostStorageRoot* exact_binding,uint64_t exact_marker_file,
      std::span<const std::shared_ptr<const HostStorageRoot>> preserved = {}) const;
  void SetFormatEligibility(bool allow);
  std::error_code CheckStateContainer(bool public_shell) const;
  std::shared_ptr<const HostStorageGuestProjection> Projection() const;
  bool PublicProjectionScope() const;
  std::shared_ptr<const HostStorageGuestProjection> InstallProjection(
      std::vector<std::shared_ptr<const HostStorageRoot>> private_roots,
      std::vector<std::shared_ptr<const HostStorageRoot>> namespace_roots,
      bool allow_format, std::error_code&);
  // Exact settled native capsules only, after the typed initializer has proved
  // their final binding roles. Ordinary projection callers transfer nothing.
  std::shared_ptr<const HostStorageGuestProjection> InstallBootstrapProjection(
      std::vector<std::shared_ptr<const HostStorageRoot>> private_roots,
      std::vector<std::shared_ptr<const HostStorageRoot>> namespace_roots,
      bool allow_format,
      std::span<HostStorageBootstrapDirectory* const> settled_private,
      HostStorageBootstrapDirectory* exact_public_or_null, std::error_code&);
  std::shared_ptr<const HostStorageGuestProjection> InstallFormatProjection(
      const std::shared_ptr<const HostStorageGuestProjection>& previous,
      std::vector<std::shared_ptr<const HostStorageRoot>> private_roots,
      std::vector<std::shared_ptr<const HostStorageRoot>> namespace_roots,
      bool allow_format, std::error_code&);
  enum class ProjectionAdmissionRole {
    kOrdinary, kBootstrapSourceUnadmitted, kOwnedFormatSourceUnadmitted
  };
  std::shared_ptr<const HostStorageGuestProjection> InstallProjectionInternal(
      std::vector<std::shared_ptr<const HostStorageRoot>> private_roots,
      std::vector<std::shared_ptr<const HostStorageRoot>> namespace_roots,
      bool allow_format,
      std::span<HostStorageBootstrapDirectory* const> settled_private,
      HostStorageBootstrapDirectory* exact_public_or_null,
      ProjectionAdmissionRole, std::error_code&,
      const HostStorageGuestProjection* exact_previous_format = nullptr);
  // Release only this exact bootstrap generation after its actual coordinator
  // has durably committed and ordinarily recovered the retained typed owners.
  std::error_code AdmitBootstrapProjection(ManagedBootstrapGuestAdmissionPermit&);
  std::error_code AdmitFormatProjection(ManagedFormatGuestAdmissionPermit&);
  std::error_code PrivateExcludedFrom(const HostStorageRoot&) const;
  std::error_code AttachPublicProjection(const HostStorageRoot& source,
      HostStorageBootstrapDirectory* exact_public = nullptr);
  enum class ManagedMetadataOpen {
    kCreate, kExisting, kProbeExisting, kCreatePending, kExistingPending
  };
  // All modes defer GuestView until the identity producer validates its full
  // source/binding wire. A non-null result may accompany a post-rename error;
  // retain it and reconcile rather than describing uncertain creation as absent.
  std::shared_ptr<HostStorageManagedMetadata> OpenManagedMetadata(
      const std::filesystem::path&, std::error_code&,
      ManagedMetadataOpen = ManagedMetadataOpen::kCreate,
      std::span<const uint8_t> complete_initial = {},
      std::string_view initializer_nonce = {},
      std::shared_ptr<const HostStorageIntentLease> same_source_lease = {}) const;
  std::error_code AdmitManagedMetadata(HostStorageManagedMetadata&) const;
  // Ordinary browse structure only: same actual source directory or empty;
  // no ownership, payload adoption, creation or format permission is minted.
  std::error_code CheckBootstrapBrowseDirectory(const HostStorageRoot& actual_source) const;
  static std::filesystem::path MetadataBootstrapTemporary(std::string_view nonce);
  static std::filesystem::path DirectoryBootstrapTemporary(
      const std::filesystem::path& target_leaf, std::string_view nonce);
  std::vector<std::filesystem::path> ListBootstrapRecords(std::error_code&) const;
  std::shared_ptr<HostStorageRoot> ProtectBootstrap(std::error_code&) const;
  std::shared_ptr<HostStorageRoot> RebaseBootstrapRoot(
      const HostStorageRoot&, const std::filesystem::path&, std::error_code&) const;
  mutable std::atomic<unsigned> bootstrap_test_boundary_{0};
  std::unique_ptr<HostStorageBootstrapDirectory> BeginBootstrapDirectory(
      const std::filesystem::path& target_leaf, std::string_view nonce,
      std::error_code&, std::shared_ptr<const HostStorageIntentLease> = {}) const;
  std::unique_ptr<HostStorageBootstrapDirectory> ResumeBootstrapDirectory(
      const std::filesystem::path& target_leaf,
      const std::filesystem::path& staging_leaf, uint64_t expected_native_directory,
      std::error_code&, std::shared_ptr<const HostStorageIntentLease> = {}) const;
  // A complete typed owner or validated committed public shell may reclaim an
  // existing in-process receipt; never discover/adopt an unknown staging name.
  std::unique_ptr<HostStorageBootstrapDirectory> ResumeRetainedBootstrapDirectory(
      const std::filesystem::path& target_leaf,
      const HostStorageRoot& canonical, std::error_code&,
      std::shared_ptr<const HostStorageIntentLease> same_parent_lease = {}) const;
  HostStorageBootstrapPublication PublishBootstrapDirectory(
      HostStorageBootstrapDirectory&) const;
  HostStorageBootstrapRecordPublication PublishBootstrapRecord(
      const std::filesystem::path&, std::span<const uint8_t>,
      std::string_view nonce) const;
  std::shared_ptr<HostStorageRoot> AdmitBootstrapPublicDirectory(
      HostStorageBootstrapDirectory&, std::error_code&,
      const HostStorageRoot* source_projection = nullptr) const;
  // Native FD inventory only; matching names confer no access permission.
  uint32_t ManagedVolumeEntries(std::string_view key, std::error_code&) const;
  bool IntentLeaseMatches(const HostStorageIntentLease&) const;
  // Validated MVA handoffs may bind a new unpublished namespace to the exact
  // retained public scope. Sealed exclusions/scopes are never reset or moved.
  std::error_code AttachRetainedPublicProjection(
      const HostStorageRoot& source,
      const HostStorageGuestProjection& retained);
  std::shared_ptr<const HostStorageIntentLease> RebindFormatLease(
      const HostStorageIntentLease&, std::error_code&) const;
  // Friend-only host intent lane. Ordinary snapshot APIs retain their private
  // target denials; only a direct flat protector and media digest leaf qualify.
  bool IsFlatSnapshotTarget() const;
  bool IsMediaReferenceSnapshotTarget(const std::filesystem::path&) const;
  // Typed host reference metadata only; no guest namespace or file permission.
  std::error_code EnsureMediaReferenceReserve() const;
  // Complete, durable media owner only. Generic ProtectFlat cannot consume a
  // bootstrap receipt; this exact capsule transfers its registered lineage.
  std::shared_ptr<HostStorageRoot> ProtectMediaReferenceDirectory(
      HostStorageBootstrapDirectory&, std::error_code&) const;
  std::vector<std::filesystem::path> ListMediaReferenceFiles(
      std::error_code&) const;
  // Cache-only irreversible cached DENIAL, attached to an actual GuestView
  // before publication. The atoms own no Root/FD/lease and cannot mint access.
  bool BindCacheCancellation(std::shared_ptr<const std::atomic<bool>> owner,
      std::shared_ptr<const std::atomic<bool>> slot);
  bool IsCacheSnapshotTarget(const std::filesystem::path&) const;
  bool IsPrivateSnapshotTarget(const std::filesystem::path&, PrivateSnapshotPurpose) const;
  bool AllowsSnapshotDeletion(const std::filesystem::path&) const;
  bool IsAdmittedAvatarAsset(const std::filesystem::path&) const;
  std::error_code CheckAvatarAssetStageTarget(const std::filesystem::path&,
                                              const HostStorageRoot& staging) const;
  std::error_code CheckAttachedCacheDirectory(const std::filesystem::path&,
                                               int descriptor) const;
  ReplaceResult CompareAndPublishSnapshotInternal(
      const HostStorageSnapshotToken&, HostStorageSnapshotStage&,
      std::span<const uint8_t>,
      std::shared_ptr<const HostStorageSnapshotToken>, PrivateSnapshotPurpose purpose,
      const HostStorageSnapshotBatch* borrowed = nullptr) const;
  ReplaceResult CompareAndDeleteSnapshotInternal(
      const HostStorageSnapshotToken& expected,
      std::shared_ptr<const HostStorageSnapshotToken> recovery,
      std::error_code post_flush_error, PrivateSnapshotPurpose purpose = PrivateSnapshotPurpose::kOrdinary) const;
  HostStorageRootIdentity IntentRootIdentity(std::error_code&) const;
  std::error_code IntentDisjointFrom(const HostStorageRoot&) const;
  std::shared_ptr<const HostStorageIntentLease> AcquireIntentLease(
      std::error_code&, bool profile_target = false) const;
  std::shared_ptr<const HostStorageIntentLease> AcquireMediaCatalogLease(
      std::error_code&) const;
  std::shared_ptr<const HostStorageIntentLease> AcquireNativeDirectoryLease(
      std::error_code&) const;
  std::vector<std::filesystem::path> ListIntentFiles(std::error_code&) const;
  HostStorageDurableObservation ObserveIntentSnapshot(
      const HostStorageSnapshotToken&) const;
  std::unique_ptr<HostStorageContentTree> CaptureContentTree(
      const std::filesystem::path&, std::error_code&) const;
  // Read through the exclusive namespace for this exact retained tree.
  // The whole-tree check brackets staging. Each regular file opens against
  // its original descriptor and metadata without a second namespace scan
  // or an independent copy of the payload. Neither API gives delete rights.
  std::error_code CheckTransferSource(const HostStorageContentTree&) const;
  std::unique_ptr<FileHandle> OpenTransferSourceFile(
      const HostStorageContentTree&, size_t member, std::error_code&) const;
  std::error_code CheckTransferSourceAdmission(const HostStorageContentTree&) const;
  // Private content-owner phases. Records are admitted by the actual managed
  // owner/journal, never by guest paths or caller-filled wire structures.
  std::error_code QuarantineContentPackage(
      const content_package_mutation_wire::Record&,
      const HostStorageRoot& operation) const;
  std::error_code RetireContentPackage(
      const content_package_mutation_wire::Record&,
      const HostStorageRoot& operation) const;
  std::error_code QuarantineContentTruncate(
      const content_package_mutation_wire::Record&,
      const HostStorageRoot& operation) const;
  std::error_code RetireContentTruncate(
      const content_package_mutation_wire::Record&,
      const HostStorageRoot& operation) const;
  std::error_code ContentTruncateInternal(
      const content_package_mutation_wire::Record&,
      const HostStorageRoot& operation, bool retire) const;
  std::error_code CheckContentPathCase(const std::filesystem::path&) const;
  bool ContentNamespaceReadyFor(const std::filesystem::path&, bool structural,
                                const FileHandleInfo* layout_directory) const;
  std::error_code CheckGuestAccessFor(const std::filesystem::path&,
      bool structural, FileHandleInfo* layout_directory) const;
  std::shared_ptr<HostStorageRoot> ReserveContentNamespace(
      const std::filesystem::path&, const std::optional<FileHandleInfo>&,
      bool subtree, std::error_code&, bool ascii_folded_leaf = false,
      bool observe_committed_layout = false,
      bool allow_retained_snapshot_readers = false) const;
  std::shared_ptr<HostStorageRoot> ReserveContentIo(
      const std::filesystem::path&, std::error_code&) const;
  // Read-only, parent-aware confirmation for an already held raw source.
  // This never opens the raw primary or claims a second source.
  std::error_code CheckReservedRawPackage(const std::filesystem::path& package,
                                          const FileHandleInfo& expected) const;
  void ReleaseContentNamespace() const;
  std::vector<ContentPackageInitialEntry> CaptureInitialContentTree(
      const std::filesystem::path&, std::error_code&) const;
  std::vector<ContentPackageInitialEntry> CaptureInitialContentTree(
      const std::filesystem::path&, std::error_code&,
      std::vector<ContentPackageChangeTime>* change_times) const;
  // Only an authenticated stream-start record from ContentMutationOwner may
  // authorize this cleanup. Unknown/replaced members are preserved/refused.
  std::error_code DiscardStreamContentDirectory(
      const std::filesystem::path&, uint64_t,
      std::span<const ContentPackageInitialEntry>) const;
  std::error_code DiscardStreamHeaderStage(const std::filesystem::path&,
      uint64_t, std::span<const uint8_t>) const;
  HostStorageDurableObservation ObserveInitialContentDirectory(
      const std::filesystem::path&, uint64_t,
      std::span<const ContentPackageInitialEntry>) const;
  HostStorageDurableObservation ObserveInitialContentDirectory(
      const std::filesystem::path&, uint64_t,
      std::span<const ContentPackageInitialEntry>,
      std::vector<ContentPackageChangeTime>* change_times) const;
  std::error_code PublishInitialContentDirectory(
      const HostStorageRoot&, uint64_t, const std::filesystem::path&, bool&,
      std::span<const ContentPackageInitialEntry>) const;
  std::error_code PublishContentDirectoryImpl(
      const HostStorageRoot&, uint64_t, const std::filesystem::path&, bool&,
      std::span<const ContentPackageInitialEntry>) const;
  // For a packed create, publish the original regular stage child or reobserve
  // an already published exact file. The companion permit remains absent.
  HostStorageDurableObservation CommitPackedContent(
      const HostStorageRoot& companion, const HostStorageRoot& staged,
      const std::filesystem::path& package,
      std::span<const ContentPackageInitialEntry> initial, bool allow_publish,
      bool& published) const;
  HostStorageDurableObservation ObserveContentDirectory(
      const std::filesystem::path&, uint64_t directory,
      bool require_empty = true) const;
  std::error_code PublishContentDirectory(
      const HostStorageRoot& staged, uint64_t expected_directory,
      const std::filesystem::path& target, bool& published) const;
  std::unique_ptr<HostStorageSnapshotStage> RecoverContentSnapshotStage(
      const std::filesystem::path&, uint64_t file_id,
      std::span<const uint8_t>, std::error_code&) const;
  std::shared_ptr<HostStorageRoot> ProtectContentMutations(std::error_code&) const;
  bool is_content_mutation_private() const;
  std::vector<std::filesystem::path> ListContentMutationFiles(std::error_code&) const;
  // Atomic append under the existing protected records root. Partial writes
  // stay noncanonical private evidence and authorize no dependent effects.
  std::error_code AppendContentRecord(const std::filesystem::path&,
      std::span<const uint8_t>, std::string_view temporary_nonce,
      unsigned stop_boundary = 0) const;
  std::error_code CheckContentPreparationPeer(const HostStorageRoot&) const;
  static bool IsCacheImportStage(std::string_view leaf);
  std::error_code MarkCacheImportStage(const FileHandle&,
                                      std::span<const uint8_t>) const;
  std::error_code RecoverCacheImportStage(const std::filesystem::path&,
      uint64_t file, std::span<const uint8_t> marker) const;
  std::error_code RenameTo(const HostStorageRoot& destination,
      const std::filesystem::path& from, const std::filesystem::path& to,
      bool replace_existing, std::shared_ptr<const HostStorageFileLease>,
      bool* mutation_entered, RenameDestinationPolicy) const;
  // Exact no-follow observations and preservation-only CAS rename. These
  // private methods never unlink, edit payloads or grant publication authority.
  std::optional<FileHandleInfo> ObservePreparationArtifact(
      const std::filesystem::path&, std::error_code&) const;
  std::error_code PreservePreparationArtifact(const std::filesystem::path&,
      uint64_t observed_file, bool directory, const HostStorageRoot& staging,
      const std::filesystem::path& destination) const;
  std::vector<std::pair<std::filesystem::path, uint64_t>> ListContentStageDirectories(
      std::error_code&) const;
  const std::shared_ptr<const HostStorageFileLease>& ContentPermit() const;
  struct SnapshotReplacement;
  struct State;
  explicit HostStorageRoot(std::unique_ptr<State>);
  ReplaceResult ReplaceFile(const std::filesystem::path& staged,
                            const std::filesystem::path& target,
                            const HostStorageRoot& backup_root,
                            const std::filesystem::path& backup,
                            bool reuse_original,
                            const SnapshotReplacement* checked = nullptr,
                            const HostStorageSnapshotBatch* borrowed = nullptr) const;
  std::unique_ptr<FileHandle> OpenFileInternal(
      const std::filesystem::path&, uint32_t, std::error_code&,
      bool create_exclusive, bool overwrite,
      bool nonwaiting_admission = false, bool stage = false,
      bool* created = nullptr,
      HostStorageFailureObservation* diagnostic = nullptr,
      HostStoragePreparationWait* preparation = nullptr,
      bool retained_snapshot_reader = false, bool unlinked_stage = false) const;
  std::error_code Validate() const;
  void RetainHandle() const;
  void ReleaseHandle() const;
  std::unique_ptr<HostStorageSpace::MutationGuard> Mutation(
      std::error_code&) const;
  std::unique_ptr<State> state_;
};
// Tokens retain the exact source view. They cannot be constructed from an
// alias/path guess, and expose only immutable raw bytes and stable identity.
class HostStorageSnapshotToken final {
 public:
  bool exists() const { return exists_; }
  bool ascii_folded_leaf() const { return ascii_folded_leaf_; }
  std::span<const uint8_t> bytes() const { return bytes_; }
  const FileHandleInfo& info() const { return info_; }
  const std::filesystem::path& relative() const { return relative_; }
  const std::shared_ptr<const HostStorageRoot>& root() const { return root_; }
 private:
  friend class HostStorageRoot;
  friend class SnapshotPublicationSet;
  HostStorageSnapshotToken(std::shared_ptr<const HostStorageRoot> root,
      std::filesystem::path relative, bool exists, FileHandleInfo info,
      std::vector<uint8_t> bytes, bool ascii_folded_leaf = false,
      bool publication_observed = false)
      : root_(std::move(root)), relative_(std::move(relative)), exists_(exists),
        info_(info), bytes_(std::move(bytes)),
        ascii_folded_leaf_(ascii_folded_leaf),
        publication_observed_(publication_observed) {}
  std::shared_ptr<const HostStorageRoot> root_;
  std::filesystem::path relative_;
  bool exists_;
  FileHandleInfo info_;
  std::vector<uint8_t> bytes_;
  bool ascii_folded_leaf_;
  // Opaque authority minted only for a successful CAS publication receipt.
  // Ordinary load tokens can never assert that this publisher changed a file.
  bool publication_observed_;
};
// Source-owned marker file only. No raw descriptor or mutation authority is
// exposed outside the opaque managed identity producer. The retained exclusive
// name/inode lease protects the marker without excluding its whole guest tree.
class HostStorageManagedMetadata final {
 public:
  ~HostStorageManagedMetadata();

 private:
  friend class HostStorageRoot;
  friend class ManagedDeviceIdentity;
  friend class ManagedStorageBootstrap;
  friend class HostStorageBootstrapTestAccess;
  struct BootstrapWriteResult {
    std::error_code error;
    size_t bytes = 0;
    bool published = false, durable = false;
    std::filesystem::path previous;
    uint64_t previous_file = 0;
  };
  struct WriteResult {
    std::error_code error;
    size_t bytes = 0;
    bool durable = false;
  };
  struct FormatResult {
    std::error_code error;
    bool epoch_published = false, epoch_observed = false, epoch_durable = false;
    bool data_started = false, complete = false;
    uint64_t removed_entries = 0;
    std::shared_ptr<const HostStorageRoot> fresh_source;
    std::shared_ptr<const HostStorageGuestProjection> fresh_projection;
    std::shared_ptr<const HostStorageIntentLease> fresh_source_lease;
  };
  HostStorageManagedMetadata(std::shared_ptr<const HostStorageRoot>,
                             std::filesystem::path, int, FileHandleInfo,
                             std::shared_ptr<const HostStorageFileLease>, bool,
                             std::vector<uint8_t>,
                             std::shared_ptr<HostStorageRoot>);
  std::error_code Check() const;
  WriteResult Initialize(std::span<const uint8_t>);
  WriteResult Append(std::span<const uint8_t>);
  // A new locked inode replaces the exact old marker; previous names the
  // unchanged old inode, never an unlinkable scratch file. published uncertainty
  // must be reconciled by the coordinator before admitting this object.
  BootstrapWriteResult AppendBootstrapAtomically(
      std::span<const uint8_t> suffix,
      std::shared_ptr<const HostStorageIntentLease> same_source_lease,
      std::string_view nonce);
  std::error_code Synchronize() const;
  std::shared_ptr<const HostStorageIntentLease> ReserveFormatSource(
      std::error_code&) const;
  // Already-complete owned-format recovery: clone only the native generation,
  // retaining pending guest admission; no epoch append or data deletion.
  FormatResult PrepareFormatRecoveryGeneration(
      std::shared_ptr<const HostStorageIntentLease>);
  FormatResult Format(std::span<const uint8_t> pending_record,
                      std::span<const uint8_t> complete_record,
                      bool already_pending, std::atomic<bool>& old_cancellation,
                      std::error_code after_epoch_error,
                      std::shared_ptr<const HostStorageIntentLease> = {});
  void Close();
  const std::shared_ptr<const HostStorageRoot> root_;
  const std::filesystem::path leaf_;
  int fd_ = -1;
  FileHandleInfo info_;
  std::shared_ptr<const HostStorageFileLease> lease_;
  const bool created_;
  std::vector<uint8_t> bytes_;
  std::shared_ptr<HostStorageRoot> guest_view_;
};
// Move-only operation owner. Destruction closes its lease, never deletes a
// staged/uncertain file. Caller records the leaf in its recovery receipt.
class HostStorageSnapshotStage final {
 public:
  // Owned physical staging view; no raw native handle escapes. As with Write,
  // reads/resizes/metadata fail after the first real CAS sealing attempt.
  FileIoResult ReadResult(size_t, std::span<uint8_t>);
  FileIoResult WriteAllResult(size_t, std::span<const uint8_t>);
  std::error_code ResizeResult(size_t);
  // Existing retained stage handle only. This supplies real access/write
  // metadata; it deliberately has no native creation-time producer.
  std::error_code SetTimesResult(uint64_t access,uint64_t write);
  std::optional<RetainedFileMetadata> QueryMetadata(std::error_code&);
  FileIoResult WriteResult(size_t, std::span<const uint8_t>);
  // Verification happens again under the common CAS mutation guard. No raw
  // native handle escapes and writes are refused after the first CAS attempt.
  std::error_code FlushResult();
  std::optional<FileHandleInfo> QueryInfo(std::error_code&);
  const std::filesystem::path& relative() const { return relative_; }
 private:
  friend class HostStorageRoot;
  friend class SnapshotPublisher;
  HostStorageSnapshotStage(std::shared_ptr<const HostStorageRoot> root,
      std::filesystem::path relative, std::unique_ptr<FileHandle> file)
      : root_(std::move(root)), relative_(std::move(relative)),
        file_(std::move(file)) {}
  std::shared_ptr<const HostStorageRoot> root_;
  std::filesystem::path relative_;
  std::unique_ptr<FileHandle> file_;
  std::mutex mutex_;
  bool sealed_ = false;
};
// A genuine, bounded currentness proof, not a caller-filled success receipt.
// Accessors perform no I/O. Destruction releases the actual admission/flock
// owner; consumers must release model/cache/GCRC locks before the last guard.
class HostStorageSnapshotBatch final {
 public:
  ~HostStorageSnapshotBatch() = default;
  HostStorageSnapshotBatch(const HostStorageSnapshotBatch&) = delete;
  HostStorageSnapshotBatch& operator=(const HostStorageSnapshotBatch&) = delete;
  const auto& root() const { return root_; }
  const auto& tokens() const { return tokens_; }
  // Same-index native fstat metadata obtained under this exact guard. Absent
  // tokens have no file metadata. Consumers perform no path-based refresh.
  const auto& metadata() const { return metadata_; }
 private:
  friend class HostStorageRoot;
  friend class ManagedMediaCopyOwner;
  friend class SnapshotPublicationSet;
  friend class HostStorageContentLayout;
  friend class ProfilePublicationIntentStore;
  HostStorageSnapshotBatch(std::shared_ptr<const HostStorageRoot> root,
      std::vector<std::shared_ptr<const HostStorageSnapshotToken>> tokens,
      std::vector<std::optional<FileInfo>> metadata,
      std::unique_ptr<HostStorageSpace::MutationGuard> guard)
      : root_(std::move(root)), tokens_(std::move(tokens)),
        metadata_(std::move(metadata)), guard_(std::move(guard)) {}
  const std::shared_ptr<const HostStorageRoot> root_;
  const std::vector<std::shared_ptr<const HostStorageSnapshotToken>> tokens_;
  const std::vector<std::optional<FileInfo>> metadata_;
  // Only continuation preparation asks the full-source validator to retain
  // its already-completed census/token tuple. Ordinary Validate does not
  // allocate another snapshot or perform another traversal/hash pass.
  std::shared_ptr<const HostStorageContentSnapshot> whole_snapshot_;
  // Destroy the real filesystem guard before the private scoped-access owner.
  std::shared_ptr<const void> access_owner_;
  std::unique_ptr<HostStorageSpace::MutationGuard> guard_;
};
}  // namespace xe::filesystem
#endif
