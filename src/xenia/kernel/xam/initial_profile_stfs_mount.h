/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_XAM_INITIAL_PROFILE_STFS_MOUNT_H_
#define XENIA_KERNEL_XAM_INITIAL_PROFILE_STFS_MOUNT_H_

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "xenia/kernel/util/crypto_utils.h"
#include "xenia/kernel/xam/fresh_profile_con_epoch.h"
#include "xenia/kernel/xam/initial_profile_con_header.h"
#include "xenia/vfs/device.h"

namespace xe::kernel::xam {
class InitialProfileStfsMount final : public vfs::FolderContentPackage,
                                     public std::enable_shared_from_this<InitialProfileStfsMount> {
 public:
  using Stage = filesystem::ContentMutationOwner::InitialCreateStage;
  // The original creation owner supplies the actual absent stage and source.
  static std::shared_ptr<InitialProfileStfsMount> Prepare(
      std::shared_ptr<vfs::Device>, std::shared_ptr<const filesystem::ManagedDeviceIdentity>,
      std::filesystem::path package, uint64_t xuid, const ConsoleSigningIdentity&,
      std::unique_ptr<Stage>, std::vector<filesystem::ContentPackageInitialMember>,
      uint64_t declared_creation, std::error_code&,
      std::optional<util::AccountPayload> expected_account = {});
  std::unique_ptr<vfs::File> OpenRaw(uint32_t access, vfs::FileDisposition,
                                    std::error_code&);
  std::shared_ptr<const vfs::ManagedFileOpenAuthority> account_open() const {
    return account_open_;
  }
  bool retiring() const noexcept override;
  bool raw_open_pending() const noexcept;
  X_STATUS PrepareMemberDevice(std::string_view, const MountRequest&,
      std::shared_ptr<vfs::File>, std::unique_ptr<vfs::Device>&,
      std::unique_ptr<MountAdmission>&) override;
  X_STATUS Control(uint32_t, std::span<uint8_t>, uint32_t*) override;
  // These receipts are made at the actual kernel return boundaries. They
  // retain the mounted device and the original raw slot independently.
  static std::shared_ptr<InitialProfileStfsMount> FromRawFile(vfs::File&);
  void ObserveControlReturn(const vfs::Device&, uint32_t code, X_STATUS);
  void ObserveFlushReturn(const vfs::File&, uint32_t handle, X_STATUS);
  void ObserveDismountReturn(const vfs::Device&, X_STATUS);
  void ObserveRawHandleClose(const vfs::File&, uint32_t handle);
  void Cancel();

 private:
  friend class ContentManager;
  friend class NativeFolderContentTestAccess;
  enum class Phase {
    kRaw, kMountPending, kMounted, kDismounted, kClosed, kConsumed, kCanceled
  };
  // Only the creation transaction's content owner can take this cut and join
  // it to its exact source admission. None of the kernel receipts publishes.
  struct ClosedPackage {
    std::unique_ptr<Stage> stage;
    std::vector<uint8_t> header;
  };
  ClosedPackage TakeClosedPackage(const filesystem::ManagedDeviceIdentity&,
                                  const std::filesystem::path&);
  void RawFileDestroyed(const vfs::File&);
  class AccountAuthority final : public vfs::ManagedFileOpenAuthority {};
  class MountRelease;
  class StageEntry;
  class Member;
  class AccountFile;
  class RawFile;
  InitialProfileStfsMount(std::shared_ptr<vfs::Device>,
      std::shared_ptr<const filesystem::ManagedDeviceIdentity>,
      std::filesystem::path, uint64_t, const ConsoleSigningIdentity&,
      std::unique_ptr<Stage>, std::vector<filesystem::ContentPackageInitialMember>,
      uint64_t, std::optional<util::AccountPayload>);
  bool IsMounted(const Member&) const noexcept;
  void AbandonUnpublishedMount() noexcept;

  const std::shared_ptr<vfs::Device> parent_;
  const std::shared_ptr<const filesystem::ManagedDeviceIdentity> identity_;
  const std::filesystem::path package_;
  const ConsoleSigningIdentity::Certificate certificate_;
  const uint64_t declared_creation_;
  const std::optional<util::AccountPayload> expected_account_;
  const std::shared_ptr<const AccountAuthority> account_open_ = std::make_shared<AccountAuthority>();
  std::unique_ptr<Stage> stage_;
  std::vector<filesystem::ContentPackageInitialMember> recipe_;
  InitialProfileConHeader raw_header_;
  std::unique_ptr<FreshProfileConEpoch::InitialAllocation> allocation_;
  std::vector<uint8_t> checkpoint_;
  std::atomic<Phase> phase_{Phase::kRaw};
  std::mutex mutex_;
  const vfs::File* raw_file_ = nullptr;  // Compared only while the real File is retained.
  const Member* member_ = nullptr;      // Identity only. The Device owns its lifetime.
  uint32_t raw_handle_ = 0;
  bool header_staged_ = false;
  bool flush_returned_ = false;
  // The stock E60 allocation operation calls the C628 signer, which opens
  // and closes its own Header control scope on the same mounted device.
  enum class ControlScope { kNone, kAllocation, kHeader };
  ControlScope control_scope_ = ControlScope::kNone;
  bool descriptor_returned_ = false;
};
}  // namespace xe::kernel::xam
#endif
