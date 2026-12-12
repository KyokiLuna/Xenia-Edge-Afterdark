/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_PROFILE_CREATION_WORKER_H_
#define XENIA_KERNEL_NATIVE_PROFILE_CREATION_WORKER_H_

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>

#include "xenia/xbox.h"

namespace xe::vfs {
struct FileOpenContext;
}
namespace xe::kernel {
class KernelState;
class XThread;
namespace xam {
class ProfileManager;
}

// The original local profile callback owns the native Task and its result.
// This scope attaches the writable package, without scheduling another Task.
class NativeProfileCreationWorker final {
public:
  explicit NativeProfileCreationWorker(xam::ProfileManager &profiles)
      : profiles_(profiles) {}
  ~NativeProfileCreationWorker();

  static constexpr uint32_t kAccountWorker = 0x81686978;
  static constexpr uint32_t kCreateCallback = 0x816DC2B0;
  static constexpr uint32_t kStorageReturn = 0x816DC454;
  static constexpr uint32_t kStorageReturnWord = 0x7C7E1B78;
  static constexpr uint32_t kStatusFunction = 0x816D78A0;
  static constexpr uint32_t kStatusFree = 0x816D78E4;
  static constexpr uint32_t kStatusFreeWord = 0x4800F1CD;
  static constexpr uint32_t kScheduleReturn = 0x816DC570;
  static std::optional<uint32_t> TryCreate(KernelState *,
                                           std::span<const uint64_t>) noexcept;
  static std::optional<uint32_t> TryConsume(KernelState *, uint32_t packet,
                                            uint32_t xuid) noexcept;
  static uint64_t GuardSchedule(void *actual_context) noexcept;
  static void BeforeStatusFree(void *actual_context) noexcept;
  static uint64_t GuardEntry(void *actual_context) noexcept;
  static void FinishOriginalStorage(void *actual_context) noexcept;
  static std::optional<X_STATUS> CaptureOpen(KernelState *,
                                             vfs::FileOpenContext &) noexcept;

private:
  struct Operation;
  struct Result;
  static NativeProfileCreationWorker *Get(KernelState *);
  std::shared_ptr<Operation> Find(XThread &);
  void Drop(XThread *, const std::shared_ptr<Operation> &);
  xam::ProfileManager &profiles_;
  std::mutex mutex_;
  std::map<XThread *, std::shared_ptr<Operation>> active_;
  std::map<XThread *, std::shared_ptr<Result>> producers_;
  std::map<uint32_t, std::shared_ptr<Result>> results_;
};
} // namespace xe::kernel
#endif // XENIA_KERNEL_NATIVE_PROFILE_CREATION_WORKER_H_
