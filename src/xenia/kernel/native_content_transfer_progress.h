/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_PROGRESS_H_
#define XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_PROGRESS_H_

#include <memory>

#include "xenia/base/content_package_tree.h"
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/xbox.h"

namespace xe::cpu { class ThreadState; }
namespace xe::vfs { class Device; }
namespace xe::kernel {
class KernelState;
class XThread;
namespace test { class NativeContentTransferProgressTestAccess; }

// The owning XMsg worker authenticates its request and retains the progress
// object. This observer runs the pinned Dashboard leaf on the same guest
// thread and represents the existing open files as temporary XFile handles.
class NativeContentTransferProgress final
    : public filesystem::ContentPackageTransferObserver {
 public:
  static std::unique_ptr<NativeContentTransferProgress> Create(
      XThread&, const NativeContentTransferRequest&, std::shared_ptr<vfs::Device> source,
      std::shared_ptr<vfs::Device> destination, X_RESULT&);
  ~NativeContentTransferProgress() override;
  Decision Report(const filesystem::ContentPackageTransferEvent&) noexcept override;
  void CloseFile() noexcept override;
  X_RESULT status() const;

 private:
  friend class test::NativeContentTransferProgressTestAccess;
  struct State;
  explicit NativeContentTransferProgress(std::unique_ptr<State>);
  static std::unique_ptr<NativeContentTransferProgress> CreateForCallback(
      KernelState&, cpu::ThreadState&, const NativeContentTransferRequest&,
      std::shared_ptr<vfs::Device>, std::shared_ptr<vfs::Device>, X_RESULT&);
  std::unique_ptr<State> state_;
};

}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_PROGRESS_H_
