/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_XAM_FRESH_PROFILE_CON_EPOCH_H_
#define XENIA_KERNEL_XAM_FRESH_PROFILE_CON_EPOCH_H_
#include <memory>
#include <mutex>
#include <span>
#include <system_error>
#include <vector>
#include "xenia/base/managed_volume_authority.h"
#include "xenia/base/snapshot_publication_set.h"
#include "xenia/kernel/console_signing_identity.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/stfs_metadata_proof.h"
namespace xe::filesystem { class ProfileArtifactAdmission; }
#include "xenia/base/profile_publication_intent.h"
namespace xe::kernel { class NativeProfileSavePublication; class NativeProfileGpdStageSeedMetadata; }
namespace xe::vfs { class HostPathDevice; }
namespace xe::kernel::xam {
class ContentManager;
class NativeFolderContent;
class ProfileGpdTransaction;
class FreshProfileConEpochTestAccess;
namespace folder_content_detail { class NativeFolderHeaderFormat; }
// Explicit LEGACY profile transition, not an existing native-map importer or
// the native 86DA0 create/close protocol. Native metadata must be copied from
// its actual complete 93D6 producer before that buffer is freed. This operation
// owns no guest pointer, key, Task, callback, sign-in or STFS control
// completion.
//
// The new canonical map's directory FAT creation is DECLARED NEW at this epoch,
// never recovered from host ctime/birth or an old aggregate. Original member
// files, identities, bytes and host metadata are not changed. The exact old
// aggregate (including license/unknown tail) is retained in the compact map
// and in the publisher's durable changed-metadata recovery copy.
class FreshProfileConEpoch final {
  class Pending;
  class AvatarCacheStage;
 public:
  ~FreshProfileConEpoch();
  FreshProfileConEpoch(const FreshProfileConEpoch&) = delete;
  filesystem::SnapshotPublicationReceipt Commit(
      const std::atomic<bool>* canceled = nullptr);
  const filesystem::SnapshotPublicationReceipt& receipt() const;
  // Format/layout facts only, not a native Session or mutable allocation grant.
  struct Reopened {
    std::shared_ptr<const vfs::StfsLogicalSnapshot> logical;
    // Actual native root->hash-table->FileTable proof for this exact epoch.
    // This owns no source/writer permission or regular member payload bytes.
    std::shared_ptr<const vfs::StfsCanonicalMetadataProof> proof;
    std::vector<vfs::StfsSnapshotMetadata> metadata;
    std::vector<uint8_t> original_legacy_header;
    uint64_t declared_creation = 0;
  };

  // One allocation for the exact new profile stage. Its canonical map carries
  // an absent origin, and it only binds the signed checkpoint with its own
  // descriptor and source. The caller still owns native Control 4 and close,
  // and publishes through the stage's original durable create transaction.
  class InitialAllocation final {
   public:
    const std::array<uint8_t, 36>& descriptor() const { return descriptor_; }
    std::vector<uint8_t> BindSignedHeader(std::span<const uint8_t>,
        const ConsoleSigningIdentity::Certificate&, std::error_code&) const;

   private:
    friend class FreshProfileConEpoch;
    InitialAllocation() = default;
    InitialAllocation(const InitialAllocation&) = delete;
    using MemberSource = filesystem::ContentMutationOwner::InitialCreateStage::MemberSource;
    std::unique_ptr<MemberSource> source_;
    uint64_t xuid_ = 0, extent_ = 0;
    std::array<uint8_t, 36> descriptor_{};
    std::vector<uint8_t> map_;
  };
  static std::unique_ptr<InitialAllocation> PrepareInitialAllocation(
      std::unique_ptr<InitialAllocation::MemberSource>,
      const filesystem::ManagedDeviceIdentity&, const std::filesystem::path&,
      uint64_t declared_creation, std::error_code&);

  // A canonical baseline bound to the SAME already-issued Header/member
  // session. It is not detached Reopened data, a stage overlay, an imported
  // native map, a descriptor ACK, or an intermediate-flush publication.
  // Old immutable logical bytes survive loss of currentness; they never
  // become permission for another Header/session or a successor writer.
  class Live final {
    struct Data;
   public:
    class Guard final {
     public:
      ~Guard() = default;
      Guard(const Guard&) = delete;
      const filesystem::HostStorageSnapshotBatch& batch() const { return *batch_; }
     private:
      friend class FreshProfileConEpoch;
      explicit Guard(std::shared_ptr<const Data> owner) : owner_(std::move(owner)) {}
      // Release the SAME real filesystem guard BEFORE dropping external
      // Header/PIS/session/admission owners. No bare batch can escape custody.
      const std::shared_ptr<const Data> owner_;
      std::unique_ptr<filesystem::HostStorageSnapshotBatch> batch_;
    };
    ~Live();
    Live(const Live&) = delete;
    const Reopened& facts() const;
    const std::shared_ptr<const filesystem::HostStorageSnapshotToken>& header_before() const;
    // Complete physical member and exact external Header join under ONE
    // existing native batch. Genuine IO carrier only, outside GCRC/metadata
    // locks. No path recapture, stage write, publication or native completion.
    std::unique_ptr<Guard> Validate(std::error_code&) const;
   private:
    friend class FreshProfileConEpoch;
    friend class Pending;
    friend class AvatarCacheStage;
    friend class ::xe::kernel::NativeProfileSavePublication;
    const filesystem::HostStorageContentSnapshot& complete_before() const;
    const std::shared_ptr<const vfs::StfsCanonicalMetadataView>& metadata_view() const;
    explicit Live(std::shared_ptr<Data>);
    std::shared_ptr<Data> data_;
  };

 private:
  // Detached output values are accepted only from the genuine whole SAVE
  // owner, after its actual typed stage/table/Flush checkpoint. This is a
  // format bridge, not a source or native-control capability. That owner must
  // retain each original typed checkpoint and its revision custody through
  // the real publication cut; this class never invents a byte/IO receipt.
  struct Overlay {
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> before;
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    std::optional<uint64_t> new_creation_filetime;
    uint64_t actual_write_filetime=0;
    bool write_time_changed=false;
    bool remove = false;
  };
  // Net results of the stock cache mount's file operations. The caller must
  // retain the exact completed cache stage and admit those changes separately.
  // These values carry no write, mount, or close authority.
  struct AvatarCacheOverlay {
    struct FileEdit {
      enum class Action { kCreate, kReplace, kDelete };
      Action action;
      std::filesystem::path relative;
      std::shared_ptr<const std::vector<uint8_t>> bytes;
      std::optional<vfs::StfsSnapshotMetadata> metadata;
    };
    std::optional<vfs::StfsSnapshotMetadata> created_directory;
    std::vector<FileEdit> files;
  };
  class Pending final {
    struct Data;
   public:
    ~Pending();
    const Reopened& facts() const;
    bool descriptor_unchanged() const;
    // Exactly the real native aligned Header output, including native signer
    // results. Produces only a compact canonical tail+signed Header candidate;
    // the SAME CM/PIS participant must still validate/publish it. No host sign.
    std::shared_ptr<const filesystem::ContentMutationOwner::CanonicalProfileMapChange> BindSignedHeader(
        std::span<const uint8_t>,std::error_code&);
    std::unique_ptr<Live> PrepareSuccessor(
        const filesystem::ProfilePublicationIntentStore::PreparedContinuation&,
        std::error_code&) const;
    std::shared_ptr<const vfs::StfsCanonicalMetadataView> PrepareFinalMetadata(
        const filesystem::HostStorageSnapshotBatch&,
        std::shared_ptr<const filesystem::HostStorageSnapshotToken>,std::error_code&) const;

   private:
    friend class FreshProfileConEpoch;
    friend class ::xe::kernel::NativeProfileSavePublication;
    explicit Pending(std::unique_ptr<Data>);
    std::unique_ptr<Data> data_;
  };
  static std::unique_ptr<Pending> PreparePending(
      const Live&,std::vector<Overlay>,std::error_code&);
  static std::unique_ptr<Pending> PreparePending(
      const Live&,std::vector<Overlay>,const AvatarCacheOverlay*,std::error_code&);
  // Ordinary HLE profile writes own their member bytes at the settings
  // service. Seal their local CON header in the same admitted journal.
  static std::shared_ptr<const std::vector<uint8_t>> SealOrdinaryMemberChanges(
      const Live&, std::vector<Overlay>, const ConsoleSigningIdentity&,
      std::error_code&);
  static std::unique_ptr<Pending> PrepareMemberAllocation(
      const Live&, const std::shared_ptr<vfs::HostPathDevice>&,
      std::vector<Overlay>, bool closing, std::error_code&,
      const std::shared_ptr<AvatarCacheStage>& expected_cache = {});
  // Working files occupy the managed volume's protected snapshot storage.
  // The mounted cache owner must present the retained writer to guest I/O and
  // separately join the resulting map to the original native close.
  class AvatarCacheStage final : public vfs::HostPathDevice::AvatarCacheWorkspace,
                                 public std::enable_shared_from_this<AvatarCacheStage> {
    struct State;
    struct Slot;
    class GuestAssetFile;
   public:
    class AssetFile final {
     public:
      AssetFile(const AssetFile&) = delete;
      AssetFile& operator=(const AssetFile&) = delete;
      filesystem::FileIoResult Read(size_t, std::span<uint8_t>);
      filesystem::FileIoResult Write(size_t, std::span<const uint8_t>, uint64_t written_at);
      std::error_code Resize(size_t, uint64_t written_at);
      std::error_code SetTimes(uint64_t creation, uint64_t access, uint64_t write);
      std::error_code DeleteOnClose(bool);
      std::error_code Flush();
      std::error_code Query(vfs::File::Information&) const;
     private:
      friend class AvatarCacheStage;
      AssetFile(std::shared_ptr<State>, std::shared_ptr<Slot>);
      std::shared_ptr<State> state_;
      std::shared_ptr<Slot> slot_;
    };
    AvatarCacheStage(const AvatarCacheStage&) = delete;
    ~AvatarCacheStage();
    std::error_code CreateDirectory(uint64_t created_at);
    std::unique_ptr<AssetFile> OverwriteAsset(const std::filesystem::path&,
                                              uint64_t opened_at, std::error_code&);
    std::unique_ptr<vfs::File> OpenGuestAsset(
        const std::shared_ptr<vfs::HostPathDevice>&, const std::filesystem::path&,
        uint32_t access, std::error_code&);
    std::error_code Prune(const std::filesystem::path&);
    std::unique_ptr<Pending> PrepareClose(std::error_code&,
                                          std::vector<Overlay> overlays = {});
    void Cancel() noexcept override;
    bool AcceptsSuccessor(const vfs::StfsCanonicalMetadataView&) const noexcept override;
    X_STATUS Open(const std::shared_ptr<vfs::HostPathDevice>&,
        const std::filesystem::path&, vfs::FileDisposition, uint32_t access,
        bool directory, bool non_directory, vfs::File**, vfs::FileAction*) override;
   private:
    friend class FreshProfileConEpoch;
    explicit AvatarCacheStage(std::shared_ptr<State>);
    std::error_code AdmitGuestMount(const std::shared_ptr<vfs::HostPathDevice>&);
    std::shared_ptr<State> state_;
  };
  static std::unique_ptr<AvatarCacheStage> BeginAvatarCache(const Live&, std::error_code&);
  static bool InstallAvatarMemberView(const Live&, vfs::HostPathDevice&,
                                      std::shared_ptr<AvatarCacheStage> = {});
  static bool PrepareAvatarMemberView(
      const std::shared_ptr<AvatarCacheStage>&,
      const filesystem::ContentMutationOwner::ProfileHeaderPublication&,
      vfs::HostPathDevice&);
  static std::shared_ptr<const ::xe::kernel::NativeProfileGpdStageSeedMetadata> GpdSeedMetadata(
      const Live&,std::shared_ptr<const filesystem::HostStorageSnapshotToken>,std::error_code&);

  friend class ContentManager;
  friend class NativeFolderContent;
  friend class ProfileGpdTransaction;
  friend class ::xe::kernel::NativeProfileSavePublication;
  friend class FreshProfileConEpochTestAccess;
  friend class folder_content_detail::NativeFolderHeaderFormat;
  // Only CM's real selected source/profile ownership may supply this binding.
  // TestAccess uses an actual isolated MVA/member reservation, never raw roots.
  struct Source {
    std::shared_ptr<const filesystem::ManagedVolumeAuthority> volume;
    std::shared_ptr<filesystem::SnapshotPublicationSet> members;
    std::filesystem::path package;
  };
  static std::error_code ValidateLegacyHeader(
      std::span<const uint8_t>, const std::filesystem::path& package);
  // Cold repair/reopen take the exact relative Header coordinate already
  // resolved on this source. Validate it against the package role and the
  // retained root before capturing it. These paths only use existing files.
  static std::unique_ptr<FreshProfileConEpoch> Prepare(
      Source, const std::filesystem::path& physical_header,
      std::span<const uint8_t> actual_complete_native_metadata,
      uint64_t declared_new_creation_filetime, const ConsoleSigningIdentity&,
      std::error_code&, const std::atomic<bool>* canceled = nullptr);
  static std::unique_ptr<FreshProfileConEpoch> Prepare(
      Source, const std::filesystem::path& physical_header,
      std::span<const uint8_t> actual_complete_native_metadata,
      uint64_t declared_new_creation_filetime, const ConsoleSigningIdentity&,
      std::error_code&, const std::atomic<bool>* canceled,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> metadata_account);
  // Adopt an authentic copy into the selected volume. Only the host binding
  // in the canonical tail changes. The signed native Header and members stay
  // byte-identical, and the source Header remains in recovery.
  static std::unique_ptr<FreshProfileConEpoch> PrepareCopied(
      Source, std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,
      std::span<const uint8_t> trusted_public_certificate, std::error_code&);
  static std::unique_ptr<Reopened> Open(
      Source, const std::filesystem::path& physical_header,
      std::span<const uint8_t> trusted_public_certificate, std::error_code&);
  // The caller supplies its actual CM/MVA/admission tuple, never a raw
  // Reopened/span. Header CheckWithSnapshotGuard proves exact set/session.
  // Format routing only. BindCurrent still authenticates the entire live map.
  static bool HasCanonicalMapMarker(std::span<const uint8_t>) noexcept;
  static bool HasCanonicalProofMarker(std::span<const uint8_t>) noexcept;
  static std::unique_ptr<Live> BindCurrent(
      Source, std::shared_ptr<filesystem::ProfileArtifactAdmission>,
      std::span<const uint8_t> trusted_public_certificate, std::error_code&,
      std::shared_ptr<const vfs::StfsCanonicalMetadataView> reusable_metadata = {});
  static std::unique_ptr<Live::Guard> ValidateLive(
      const Live&, std::error_code&, bool retain_mount_census = false);
  // Format-only metadata extraction from the exact proof-bearing canonical Header.
  // Actual caller MUST authenticate its signed Header, then Bind under its
  // genuine one-census/Header Guard. No member payload is opened/hashed here.
  // Old001 remains proof-less and retains its existing full Open path.
  static std::shared_ptr<const vfs::StfsCanonicalMetadataProof> ReadMetadataProof(
      std::span<const uint8_t> complete_header,
      const filesystem::ManagedDeviceIdentity&,const std::filesystem::path&,
      std::error_code&);
  struct Data;
  static std::unique_ptr<Data> ReserveColdHeader(
      Source, const std::filesystem::path& physical_header,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> metadata_account,
      std::error_code&);
  explicit FreshProfileConEpoch(std::unique_ptr<Data>);
  std::unique_ptr<Data> data_;
};
}  // namespace xe::kernel::xam
#endif
