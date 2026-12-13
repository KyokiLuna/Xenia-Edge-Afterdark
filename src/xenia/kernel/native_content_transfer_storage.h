/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_STORAGE_H_
#define XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_STORAGE_H_

#include <atomic>
#include <memory>

#include "xenia/kernel/native_content_storage_driver.h"
#include "xenia/kernel/native_content_transfer_contract.h"
#include "xenia/kernel/xam/content_manager.h"

namespace xe::kernel {

class XThread;

// The native Task owner supplies an authenticated request and the effective
// package attributes from its original worker. This object holds only the
// resulting device/catalog selection. It cannot create a Task or complete one.
class NativeContentTransferStorage final {
 public:
  static std::unique_ptr<NativeContentTransferStorage> Capture(
      const std::shared_ptr<NativeContentStorageDriver>&,
      xam::ContentManager&, const NativeContentTransferRequest&,
      uint8_t effective_source_attributes, X_RESULT&);

  NativeContentTransferStorage(const NativeContentTransferStorage&) = delete;
  NativeContentTransferStorage& operator=(const NativeContentTransferStorage&) = delete;

  // Executes the unchanged-owner transfer. The caller handles title lifetime,
  // guest progress and the original native completion after this returns.
  X_RESULT Execute(xam::ContentManager&,
      const std::atomic<bool>* canceled = nullptr,
      std::atomic<uint64_t>* progress = nullptr,
      filesystem::ContentPackageTransferObserver* observer = nullptr) const;
  // Called by the authenticated original XMsg worker. Its progress callbacks
  // run on that same thread and the native provider owns final completion.
  X_RESULT ExecuteNative(XThread&, const std::atomic<bool>* canceled = nullptr) const;

 private:
  using Processing = NativeContentStorageDriver::ContentProcessingReceipt;
  NativeContentTransferStorage(std::weak_ptr<NativeContentStorageDriver>,
      Processing source_receipt, Processing destination_receipt,
      xam::ContentSourceState source, xam::ContentSourceState destination,
      xam::ContentCatalogLocation, NativeContentTransferRequest,
      bool changes_owner, bool requires_source_preparation);

  std::weak_ptr<NativeContentStorageDriver> driver_;
  Processing source_receipt_, destination_receipt_;
  xam::ContentSourceState source_, destination_;
  xam::ContentCatalogLocation location_;
  NativeContentTransferRequest request_;
  bool changes_owner_;
  bool requires_source_preparation_;
};

}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_CONTENT_TRANSFER_STORAGE_H_
