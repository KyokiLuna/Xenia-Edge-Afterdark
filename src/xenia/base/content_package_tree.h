/**
 * Xenia : Xbox 360 Emulator Research Project
 * Released under the BSD license - see LICENSE in the root for details.
 */
#ifndef XENIA_BASE_CONTENT_PACKAGE_TREE_H_
#define XENIA_BASE_CONTENT_PACKAGE_TREE_H_
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <system_error>
#include <vector>
#include "xenia/base/filesystem.h"
namespace xe::vfs { class StfsCanonicalMetadataView; class StfsCanonicalMetadataTestAccess; }
namespace xe::kernel::xam { class NativeFolderContent; class FreshProfileConEpoch; }
namespace xe::kernel { class NativeProfileSavePublication; }
namespace xe::filesystem {
class HostStorageRoot;
class HostStorageSnapshotBatch;
class HostStorageContentSnapshot;
class HostStorageSnapshotToken;
class SnapshotPublicationSet;
class ContentMutationOwner;
class ManagedDeviceIdentity;
class HostStorageIntentLease;
// Stable source-local identities for a bounded package tree. Persistent wire
// records deliberately omit volatile st_dev/mount numbers; the real retained
// root/managed UUID/epoch still supplies live filesystem admission.
struct ContentPackageTreeEntry {
  std::filesystem::path relative;
  uint64_t file = 0, bytes = 0;
  int64_t write_seconds = 0;
  uint32_t write_nanoseconds = 0, mode = 0;
  bool directory = false;
  bool operator==(const ContentPackageTreeEntry&) const = default;
};
struct ContentPackageChangeTime {
  int64_t seconds = 0;
  uint32_t nanoseconds = 0;
  bool operator==(const ContentPackageChangeTime&) const = default;
};
// Detached initial bytes, not storage authority. Explicit parents precede
// children; the implicit package root is not a caller-provided member.
struct ContentPackageInitialMember {
  std::filesystem::path relative;
  std::vector<uint8_t> bytes;
  bool directory = false;
};
struct ContentPackageStreamMember {
  std::filesystem::path relative;
  uint64_t size = 0;
  bool directory = false;
};
// Synchronous native-host I/O only. The producer retains the originally opened
// package and its native fragment handles; methods must never reselect a
// pathname or invoke guest/UI callbacks. Metadata is copied before staging.
// This supplies bytes, never destination mutation or publication authority.
class ContentPackageStreamSource {
 public:
  virtual ~ContentPackageStreamSource() = default;
  virtual std::span<const ContentPackageStreamMember> members() const = 0;
  virtual FileIoResult Read(size_t member, uint64_t offset,
                           std::span<uint8_t> output) = 0;
  virtual std::error_code CheckCurrent() const = 0;
  // After the last read, before the destination can record a complete intent.
  // A producer may defer its whole-source proof to this boundary.
  virtual std::error_code CheckCompleteRead() { return CheckCurrent(); }
};
// Optional for managed transfers. A returned pointer borrows the same live
// file used by Read until the next member is opened or reading ends.
class ContentPackageTransferReader {
 public:
  virtual ~ContentPackageTransferReader() = default;
  virtual FileHandle* BorrowTransferMember(size_t, std::error_code&) = 0;
};

struct ContentPackageTransferEvent {
  size_t member;
  uint64_t file_bytes;
  uint64_t bytes_transferred;  // Zero at the initial stream switch.
  const std::filesystem::path& content_path;
  FileHandle& source;
  FileHandle& destination;
};

class ContentPackageTransferObserver {
 public:
  enum class Decision { kContinue, kQuietCurrentFile, kAbort };
  virtual ~ContentPackageTransferObserver() = default;
  // The stream retains its journal and file reservations but releases its
  // operation mutex for this call. The observer must end all borrowed access
  // at CloseFile, before either file can close or the destination can publish.
  virtual Decision Report(const ContentPackageTransferEvent&) noexcept = 0;
  virtual void CloseFile() noexcept = 0;
};
// Authenticated prepared-tree data. Native IDs/stamps come from actual staged
// files; digests bind complete regular bytes, directories have a zero digest.
struct ContentPackageInitialEntry {
  ContentPackageTreeEntry entry;
  std::array<uint8_t, 32> digest{};
  bool operator==(const ContentPackageInitialEntry&) const = default;
};
// Metadata-only native layout of one retained package directory. This opens
// no payload bytes and grants no File read/write, namespace reservation or
// delete/truncate authority. The physical pins prevent inode reuse; consumers
// still revalidate the exact layout and their independent source/open policy
// before using it. Existing compatible owned File views may coexist.
class HostStorageContentLayout final {
 public:
  // Immutable metadata/source binding only. It retains one ordinary source
  // and directory identity, never scoped Header/member/publication tokens.
  class Binding final {
   public:
    ~Binding();
    const std::vector<ContentPackageTreeEntry>& entries() const;
    std::span<const uint8_t> header_bytes() const;
    const FileHandleInfo& header_info() const;
    bool MatchesMemberSource(const HostStorageRoot&) const;
   private:
    friend class HostStorageContentLayout;
    struct Data;
    explicit Binding(std::unique_ptr<Data>);
    std::unique_ptr<Data> data_;
  };
  // Short metadata admission, not a byte-snapshot/publication permission.
  // Its SAME native guard closes the complete census and external Header cut.
  class Guard final {
   public:
    ~Guard();
    Guard(const Guard&) = delete;
    const HostStorageContentLayout& layout() const;
    const std::shared_ptr<const HostStorageSnapshotToken>& header() const;
   private:
    friend class HostStorageContentLayout;
    friend class xe::vfs::StfsCanonicalMetadataView;
    friend class InitialCreateStageTestAccess;
    std::shared_ptr<const Binding> binding() const;
    struct Data;
    explicit Guard(std::unique_ptr<Data>);
    std::unique_ptr<Data> data_;
  };
  ~HostStorageContentLayout();
  HostStorageContentLayout(const HostStorageContentLayout&) = delete;
  HostStorageContentLayout& operator=(const HostStorageContentLayout&) = delete;
  const std::vector<ContentPackageTreeEntry>& entries() const;
  const FileHandleInfo& top_info() const;
  const std::filesystem::path& relative() const;
  struct Statistics {
    uint64_t file_bytes = 0;
    // Each actual retained regular member owns this many virtual 4KiB bytes.
    // This is backing geometry, never source permission or raw read authority.
    uint64_t data_extent = 0;
    // Actual native st_blocks attribution for those SAME retained members.
    uint64_t allocated_bytes = 0;
    bool operator==(const Statistics&) const = default;
  };
  const Statistics& statistics() const;
  // Observing native metadata I/O, only in a real owned host-I/O scope and
  // outside GCRC. This is not a cached liveness check or immutable byte lease.
  std::error_code CheckCurrent() const;
 private:
  friend class HostStorageRoot;
  friend class HostStorageSnapshotTestAccess;
  friend class ContentMutationOwnerTestAccess;
  friend class ContentMutationOwner;
  friend class xe::kernel::xam::NativeFolderContent;
  friend class xe::kernel::xam::FreshProfileConEpoch;
  friend class xe::vfs::StfsCanonicalMetadataView;
  friend class xe::vfs::StfsCanonicalMetadataTestAccess;
  static bool MatchesBinding(const Binding::Data&,const HostStorageRoot&);
  static std::shared_ptr<const Binding> BindWithSnapshot(
      std::shared_ptr<const HostStorageRoot> ordinary_source,
      const std::filesystem::path& exact_package,
      const HostStorageContentSnapshot&,const HostStorageSnapshotBatch&,
      std::shared_ptr<const HostStorageSnapshotToken>,std::error_code&);
  static std::shared_ptr<const Binding> BindWithOwnSnapshot(
      std::shared_ptr<const HostStorageRoot>,const std::filesystem::path&,
      const HostStorageSnapshotBatch&,
      std::shared_ptr<const HostStorageSnapshotToken>,std::error_code&);
  // Only actual package owners supply their already captured Header token.
  // No arbitrary Header path, new reservation, payload read or writer grant.
  std::unique_ptr<Guard> ValidateWithContentHeader(
      std::shared_ptr<const HostStorageSnapshotToken>, std::error_code&,
      std::shared_ptr<const HostStorageRoot> published_source = {}) const;
  struct State;
  explicit HostStorageContentLayout(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};
// Immutable complete flat-member bytes issued only by the SAME native
// profile publication admission. This retains its real scoped source until
// released. It grants no native IO-drain, account/GPD semantic quiescence,
// cold-format, timestamp, Header-signature or descriptor-ACK authority.
// Last destruction releases real scoped reservations/native pins: release it
// outside GCRC/model/cache locks after the genuine native consumers are done.
class HostStorageContentSnapshot final : public ContentPackageStreamSource {
public:
  ~HostStorageContentSnapshot() override;
  HostStorageContentSnapshot(const HostStorageContentSnapshot &) = delete;
  std::span<const ContentPackageStreamMember> members() const override;
  FileIoResult Read(size_t member, uint64_t offset,
                    std::span<uint8_t> output) override;
  // Joins exact bytes and complete membership under ONE genuine snapshot
  // batch guard. Does no guest callbacks and must run outside GCRC.
  std::error_code CheckCurrent() const override;
  // Its generic batch FileInfo creation field retains the existing POSIX
  // ctime convention; it is NOT native FAT birth metadata and must never feed
  // FromFileInfo/native profile creation. Actual native FAT words stay
  // required.
  std::unique_ptr<HostStorageSnapshotBatch> Validate(std::error_code &) const;
  // Final SAME-source full-set proof after this snapshot's own transaction
  // published selected members. Only exact tokens from its publication set's
  // actual durable receipts may replace baseline dependencies. Unchanged
  // members remain byte/identity checked and unexpected names still refuse.
  // Does not publish, import a native map, sign a Header or complete guest IO.
  std::unique_ptr<HostStorageSnapshotBatch> ValidateAfterOwnPublications(
      std::span<const std::shared_ptr<const HostStorageSnapshotToken>>,
      std::error_code&) const;
  // Metadata census only. POSIX write time here is not native FAT birth time;
  // the STFS producer's exact-index creation metadata must come separately.
  const HostStorageContentLayout &layout() const;

private:
  friend class SnapshotPublicationSet;
  friend class HostStorageContentLayout;
  friend class ProfilePublicationIntentStore;
  friend class xe::kernel::NativeProfileSavePublication;
  // Final whole owner retains the SAME already-validated after census for
  // immutable canonical metadata binding. No extra traversal/read/hash or
  // new admission; ordinary Validate keeps its original allocation behavior.
  std::unique_ptr<HostStorageSnapshotBatch> ValidateOwnPublicationsForMetadata(
      std::span<const std::shared_ptr<const HostStorageSnapshotToken>>,
      std::error_code&) const;
  struct State;
  explicit HostStorageContentSnapshot(std::unique_ptr<State>);
  std::unique_ptr<State> state_;
};

// Minted only by the native-FD/common-lease producer. Guest record paths or
// caller-filled entry arrays cannot construct a live mutation authority.
// Destroy outside GCRC/metadata locks: it releases actual native descriptors.
class HostStorageContentTree final {
 public:
  ~HostStorageContentTree();
  HostStorageContentTree(const HostStorageContentTree&) = delete;
  HostStorageContentTree& operator=(const HostStorageContentTree&) = delete;
  const std::vector<ContentPackageTreeEntry>& entries() const;
  const FileHandleInfo& top_info() const;
  const std::filesystem::path& relative() const;
 private:
  friend class HostStorageRoot;
  friend class ContentMutationOwner;
  struct State;
  explicit HostStorageContentTree(std::unique_ptr<State>);
  void BindIdentity(std::shared_ptr<const ManagedDeviceIdentity>,
                    std::shared_ptr<const HostStorageIntentLease>,
                    std::shared_ptr<const HostStorageRoot> admission_root);
  const std::shared_ptr<const ManagedDeviceIdentity>& identity() const;
  bool admission_retired() const;
  std::vector<ContentPackageChangeTime> FileChangeTimes() const;
  std::unique_ptr<State> state_;
};
}  // namespace xe::filesystem
#endif
