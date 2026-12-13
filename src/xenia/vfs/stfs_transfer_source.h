/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_VFS_STFS_TRANSFER_SOURCE_H_
#define XENIA_VFS_STFS_TRANSFER_SOURCE_H_

#include "xenia/base/content_mutation_owner.h"

namespace xe::vfs {

// Typed read-only input for one raw, single-file managed STFS. It is consumed
// by a physical package transaction, never by loose-file installation. The
// signed bytes remain unchanged. This input does not grant source retirement.
class StfsTransferSource final {
 public:
  static std::unique_ptr<StfsTransferSource> Open(
      filesystem::ContentMutationOwner& source,
      std::shared_ptr<const filesystem::HostStorageRoot> selected_root,
      const std::filesystem::path& package, std::error_code&);
  ~StfsTransferSource();
  StfsTransferSource(const StfsTransferSource&) = delete;

  const filesystem::content_mutation_wire::Identity& source_identity() const;
  const std::filesystem::path& package() const;
  uint64_t source_file() const;
  uint64_t size() const;
  // Device-to-device raw Copy preserves the same physical XUID/title/type
  // and name. Neither a Move nor a metadata/ownership transformation is
  // available at this boundary.
  using CopyPublication = filesystem::ContentMutationOwner::HeldStreamPublication;
  CopyPublication CopyTo(
      filesystem::ContentMutationOwner& destination,
      std::shared_ptr<const filesystem::HostStorageRoot> selected_destination,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      filesystem::ContentPackageTransferObserver* observer = nullptr) const;
  std::error_code CheckCurrent() const;
  filesystem::FileHandle* BorrowPrimaryForProgress(std::error_code&) const;
  filesystem::FileIoResult Read(uint64_t offset,
                                std::span<uint8_t> output) const;

 private:
  explicit StfsTransferSource(
      std::unique_ptr<filesystem::ContentMutationOwner::RawPackageInput>);
  std::unique_ptr<filesystem::ContentMutationOwner::RawPackageInput> input_;
};

}  // namespace xe::vfs

#endif  // XENIA_VFS_STFS_TRANSFER_SOURCE_H_
