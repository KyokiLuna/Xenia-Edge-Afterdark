/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_BASE_MANAGED_MEDIA_COPY_OWNER_H_
#define XENIA_BASE_MANAGED_MEDIA_COPY_OWNER_H_

#include "xenia/base/media_reference_store.h"

namespace xe::filesystem {

// Owns a scoped host import/recovery operation. The exact private payload
// root and its nonblocking native owner lease live through the operation.
class ManagedMediaCopyOwner final {
 public:
  class Registration final {
   private:
    friend class ManagedMediaCopyOwner;
    Registration() = default;
    std::shared_ptr<HostStorageRoot> root_;
    std::shared_ptr<const MediaReferenceStore::Metadata> catalog_;
    std::shared_ptr<const SnapshotRecoveryOwner> recovery_;
    std::shared_ptr<const HostStorageSnapshotToken> marker_;
    managed_media_copy::OwnerIdentity identity_;
  };
  struct ImportRequest {
    std::string id;
    std::string name;
    uint32_t device_id;
    uint8_t mass_slot;
    managed_media_copy::InputKind kind;
  };
  struct CatalogResult {
    // Last successfully verified state or the last observed publication in
    // this operation. An uncertain CAS keeps durable=false for that state.
    std::optional<managed_media_copy::Phase> phase;
    bool published = false;  // This call published at least one catalog change.
    bool durable = false;    // Durability of the last indicated catalog state.
    bool erased = false;
  };
  struct Result {
    std::error_code error;
    CatalogResult catalog;
    bool payload_published = false;
    bool ready = false;
    bool payload_removed = false;
  };
  static std::shared_ptr<const Registration> RegisterPayload(
      std::shared_ptr<HostStorageRoot> data_parent,
      std::shared_ptr<const MediaReferenceStore::Metadata> catalog,
      std::shared_ptr<const SnapshotRecoveryOwner> recovery, std::error_code&,
      bool create = true);
  static std::unique_ptr<ManagedMediaCopyOwner> Open(
      std::shared_ptr<const Registration>,
      std::shared_ptr<const MediaReferenceStore::WriterLease>,
      std::error_code&);
  static std::unique_ptr<ManagedMediaCopyOwner> Open(
      std::shared_ptr<HostStorageRoot> data_parent,
      std::shared_ptr<const MediaReferenceStore::Metadata> catalog,
      std::shared_ptr<const SnapshotRecoveryOwner> recovery, std::error_code&);
  ~ManagedMediaCopyOwner();

  // Keep the exact private protection registered independently of this
  // operation's native lock. This handle cannot perform IO.
  std::shared_ptr<const Registration> RetainRegistration() const;

  Result Import(const ImportRequest&, const MediaCopySource&,
                const std::atomic<bool>* canceled = nullptr);
  // Recovery never reads originals or converts a partial stage into success.
  Result Recover(std::string_view id);
  Result Recover(const managed_media_copy::Record& expected);
  // Persist the exact current Ready row as RemovalPending. This operation
  // does not retire a VFS device or remove a payload. A matching already
  // pending row succeeds without rewriting it.
  Result BeginRemoval(const managed_media_copy::Record& expected);
  // Explicit copy removal. Reference rows and unrelated physical paths
  // lack the typed payload owner and cannot reach the deletion path.
  Result Remove(std::string_view id);

  std::shared_ptr<MediaSelection> OpenReadySelection(
      const managed_media_copy::Record& expected, std::error_code&) const;

 private:
  struct State;
  explicit ManagedMediaCopyOwner(std::unique_ptr<State>);
  std::shared_ptr<HostStorageRoot> CaptureReadyPayload(
      const managed_media_copy::Record& expected, std::error_code&) const;
  std::unique_ptr<State> state_;
};
}  // namespace xe::filesystem

#endif  // XENIA_BASE_MANAGED_MEDIA_COPY_OWNER_H_
