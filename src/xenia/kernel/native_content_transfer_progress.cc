/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_content_transfer_progress.h"

#include <array>
#include <mutex>
#include <utility>

#include "xenia/base/content_mutation_wire.h"
#include "xenia/base/mutex.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/base/string.h"
#include "xenia/base/utf8.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/guest_io_buffer.h"
#include "xenia/kernel/xfile.h"
#include "xenia/kernel/xthread.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/host_storage_errors.h"

namespace xe::kernel {
namespace {

constexpr uint32_t kDashboardCallback = 0x922FDB00;
constexpr uint32_t kDashboardProgressBytes = 0x11E;
constexpr uint32_t kDashboardOverlapOffset = 0xE0;
constexpr std::array<uint8_t, 32> kDashboardCallbackDigest{
    0xF5, 0x3D, 0x09, 0x24, 0x02, 0xA1, 0x67, 0x5E,
    0xD1, 0xE8, 0x04, 0x32, 0x3F, 0xE9, 0x21, 0xA1,
    0xD4, 0xAD, 0x2C, 0x78, 0x40, 0x03, 0x5D, 0xF0,
    0x7E, 0x24, 0x59, 0x62, 0x2F, 0x14, 0xC9, 0x98};

class TransferMemberEntry final : public vfs::Entry {
 public:
  TransferMemberEntry(vfs::Device& device, const std::filesystem::path& content_path,
                      uint64_t file_bytes)
      : Entry(&device, nullptr,
              xe::utf8::fix_guest_path_separators(xe::path_to_utf8(content_path))) {
    attributes_ = vfs::kFileAttributeNormal;
    size_ = size_t(file_bytes);
  }
  X_STATUS Open(uint32_t, vfs::File**) override { return X_STATUS_ACCESS_DENIED; }
  bool allows_namespace_mutation() const override { return false; }
 private:
  bool DeleteEntryInternal(vfs::Entry*) override { return false; }
};

// This Entry belongs only to the handle. It cannot reopen the staging inode,
// publish an alias or place a temporary path in the VFS device tree.
class BorrowedTransferFile final : public vfs::File {
 public:
  BorrowedTransferFile(std::unique_ptr<TransferMemberEntry> entry,
                       filesystem::FileHandle& file, bool destination)
      : File(destination ? filesystem::FileAccess::kFileWriteData |
                               filesystem::FileAccess::kFileWriteAttributes
                         : filesystem::FileAccess::kFileReadData,
             entry.get()),
        member_(std::move(entry)), file_(&file), destination_(destination) {}

  void Destroy() override { delete this; }

  void Revoke() {
    std::lock_guard lock(mutex_);
    file_ = nullptr;
  }

  X_STATUS ReadSync(std::span<uint8_t> buffer, size_t offset, size_t* bytes) override {
    std::lock_guard lock(mutex_);
    *bytes = 0;
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    if (destination_) { return X_STATUS_ACCESS_DENIED; }
    const auto result = file_->ReadResult(offset, buffer);
    *bytes = result.bytes;
    return result.error ? vfs::HostStorageError(result.error) : X_STATUS_SUCCESS;
  }
  X_STATUS WriteSync(std::span<const uint8_t> buffer, size_t offset,
                     size_t* bytes) override {
    std::lock_guard lock(mutex_);
    *bytes = 0;
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    if (!destination_) { return X_STATUS_ACCESS_DENIED; }
    const auto result = file_->WriteResult(offset, buffer);
    *bytes = result.bytes;
    return result.error ? vfs::HostStorageError(result.error) : X_STATUS_SUCCESS;
  }
  X_STATUS QueryInformation(Information* output) const override {
    if (!output) { return X_STATUS_INVALID_PARAMETER; }
    std::lock_guard lock(mutex_);
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    std::error_code error;
    const auto metadata = filesystem::QueryRetainedFileMetadata(*file_, error);
    if (!metadata) {
      return error ? vfs::HostStorageError(error) : X_STATUS_UNSUCCESSFUL;
    }
    Information info{};
    info.attributes = member_->attributes();
    info.end_of_file = metadata->size;
    info.access_timestamp = metadata->access_timestamp;
    info.write_timestamp = metadata->write_timestamp;
    info.change_timestamp = metadata->change_timestamp;
    const uint64_t unit = uint64_t(member_->sectors_per_allocation_unit()) *
                          retained_device()->bytes_per_sector();
    const auto result = vfs::RoundFileAllocationSize(
        metadata->allocated_bytes, unit, &info.allocation_size);
    if (XSUCCEEDED(result)) { *output = info; }
    return result;
  }
  X_STATUS QueryAllocationSize(uint64_t* output) const override {
    if (!output) { return X_STATUS_INVALID_PARAMETER; }
    Information metadata{};
    const auto status = QueryInformation(&metadata);
    if (XSUCCEEDED(status)) { *output = metadata.allocation_size; }
    return status;
  }
  X_STATUS SetLength(size_t size) override {
    std::lock_guard lock(mutex_);
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    if (!destination_) { return X_STATUS_ACCESS_DENIED; }
    const auto error = file_->ResizeResult(size);
    return error ? vfs::HostStorageError(error) : X_STATUS_SUCCESS;
  }
  X_STATUS Flush() override {
    std::lock_guard lock(mutex_);
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    if (!destination_) { return X_STATUS_ACCESS_DENIED; }
    const auto error = file_->FlushResult();
    return error ? vfs::HostStorageError(error) : X_STATUS_SUCCESS;
  }
  X_STATUS SetTimes(uint64_t created, uint64_t accessed, uint64_t modified) override {
    std::lock_guard lock(mutex_);
    if (!file_) { return X_STATUS_INVALID_HANDLE; }
    if (!destination_) { return X_STATUS_ACCESS_DENIED; }
    return file_->SetTimes(created, accessed, modified)
        ? X_STATUS_SUCCESS : vfs::HostStorageError(file_->LastError());
  }

 private:
  const std::unique_ptr<TransferMemberEntry> member_;
  mutable std::mutex mutex_;
  filesystem::FileHandle* file_;  // Only accessed while the borrow is live.
  const bool destination_;
};

class TransferXFile final : public XFile {
 public:
  TransferXFile(KernelState& kernel, BorrowedTransferFile* file)
      : XFile(&kernel, file, true, false, true) {}
  // The original file is either reserved or still private. Save-state
  // restore cannot reopen this borrowed transaction participant by pathname.
  bool Save(ByteStream*) override { return false; }
};

struct FileSlot {
  object_ref<TransferXFile> object;
  X_HANDLE handle = 0;

  bool Open(KernelState& kernel, vfs::Device& device,
            const std::filesystem::path& content_path, filesystem::FileHandle& file,
            uint64_t size, bool destination) {
    auto entry = std::make_unique<TransferMemberEntry>(device, content_path, size);
    auto backend = std::make_unique<BorrowedTransferFile>(
        std::move(entry), file, destination);
    object = make_object<TransferXFile>(kernel, backend.get());
    backend.release();  // XFile now owns the VFS wrapper.
    auto guard = global_critical_region::AcquireDirect();
    if (object->handles().empty()) { return false; }
    handle = object->handle();
    return true;
  }

  void Revoke() {
    if (object) {
      static_cast<BorrowedTransferFile*>(object->file())->Revoke();
    }
  }

  void Close(KernelState& kernel) {
    if (handle) {
      auto guard = global_critical_region::AcquireDirect();
      auto& table = *kernel.object_table();
      const auto current = table.LookupObject<XFile>(handle, true);
      // A callback can close this slot itself. Only the old object can be
      // released here, even if the numeric handle has since been reused.
      if (current.get() == object.get()) { table.ReleaseHandleInLock(handle); }
      handle = 0;
    }
    object.reset();  // Final VFS wrapper release happens outside GCRC.
  }
};

bool MatchesStockCallback(Memory& memory) {
  std::array<uint8_t, 0x40> code{};
  if (XFAILED(util::ReadGuestIoBuffer(memory, kDashboardCallback, code))) {
    return false;
  }
  std::error_code error;
  return filesystem::content_mutation_wire::Digest(code, error) ==
             kDashboardCallbackDigest && !error;
}

}  // namespace

struct NativeContentTransferProgress::State {
  KernelState& kernel;
  cpu::ThreadState& thread;
  NativeContentTransferRequest request;
  std::shared_ptr<vfs::Device> origin, target;
  std::shared_ptr<KernelState::UserModuleExecutionLease> module;
  XThread* native_thread = nullptr;
  FileSlot source, destination;
  size_t active_member = 0;
  X_RESULT status = X_ERROR_SUCCESS;
};

NativeContentTransferProgress::NativeContentTransferProgress(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

NativeContentTransferProgress::~NativeContentTransferProgress() { CloseFile(); }

std::unique_ptr<NativeContentTransferProgress>
NativeContentTransferProgress::CreateForCallback(
    KernelState& kernel, cpu::ThreadState& thread,
    const NativeContentTransferRequest& request, std::shared_ptr<vfs::Device> source,
    std::shared_ptr<vfs::Device> destination, X_RESULT& status) try {
  status = X_ERROR_INVALID_PARAMETER;
  if (thread.processor() != kernel.processor() || !source || !destination ||
      !request.progress_context || (request.progress_context & 7) ||
      uint64_t(request.progress_context) + kDashboardOverlapOffset !=
          request.original_overlap) {
    return {};
  }
  if (request.progress_callback != kDashboardCallback ||
      !MatchesStockCallback(*kernel.memory())) {
    status = X_ERROR_NOT_SUPPORTED;
    return {};
  }
  auto state = std::make_unique<State>(State{
      kernel, thread, request, std::move(source), std::move(destination)});
  auto result = std::unique_ptr<NativeContentTransferProgress>(
      new NativeContentTransferProgress(std::move(state)));
  status = X_ERROR_SUCCESS;
  return result;
} catch (const std::bad_alloc&) {
  status = X_ERROR_NOT_ENOUGH_MEMORY;
  return {};
}

std::unique_ptr<NativeContentTransferProgress> NativeContentTransferProgress::Create(
    XThread& thread, const NativeContentTransferRequest& request,
    std::shared_ptr<vfs::Device> source, std::shared_ptr<vfs::Device> destination,
    X_RESULT& status) {
  status = X_ERROR_ACCESS_DENIED;
  if (!XThread::IsInThread(&thread) ||
      global_critical_region::is_held_by_current_thread()) {
    return {};
  }
  auto& kernel = *thread.kernel_state();
  const auto module = kernel.GetUserModuleForAddress(kDashboardCallback);
  if (!module || !module->xex_module() || module->title_id() != 0xFFFE07D1 ||
      module.get() != kernel.GetExecutableModule().get()) {
    return {};
  }
  xex2_section_type type;
  if (!module->xex_module()->GetPageSectionType(kDashboardCallback, &type) ||
      type != XEX_SECTION_CODE) {
    return {};
  }
  auto lease = kernel.AcquireUserModuleExecutionLease(module);
  if (!lease) { return {}; }
  auto progress = CreateForCallback(kernel, *thread.thread_state(), request,
                                    std::move(source), std::move(destination), status);
  if (progress) {
    progress->state_->module = std::move(lease);
    progress->state_->native_thread = &thread;
  }
  return progress;
}

NativeContentTransferProgress::Decision NativeContentTransferProgress::Report(
    const filesystem::ContentPackageTransferEvent& event) noexcept try {
  auto& s = *state_;
  using Reason = NativeContentTransferProgressReason;
  if (s.status != X_ERROR_SUCCESS) { return Decision::kAbort; }
  if ((s.native_thread && !XThread::IsInThread(s.native_thread)) ||
      !util::GuestIoRangeValid(*s.kernel.memory(), s.request.progress_context,
                              kDashboardProgressBytes, true)) {
    s.status = X_ERROR_INVALID_PARAMETER;
    return Decision::kAbort;
  }
  const auto reason = event.bytes_transferred ? Reason::kChunkFinished
                                             : Reason::kStreamSwitch;
  if (reason == Reason::kStreamSwitch) {
    if (s.source.object || s.destination.object) {
      s.status = X_ERROR_BUSY;
      return Decision::kAbort;
    }
    if (!s.source.Open(s.kernel, *s.origin, event.content_path, event.source,
                       event.file_bytes, false) ||
        !s.destination.Open(s.kernel, *s.target, event.content_path, event.destination,
                            event.file_bytes, true)) {
      CloseFile();
      s.status = X_ERROR_NOT_ENOUGH_MEMORY;
      return Decision::kAbort;
    }
    s.active_member = event.member;
  }
  if (event.member != s.active_member) {
    s.status = X_ERROR_INVALID_PARAMETER;
    return Decision::kAbort;
  }
  {
    auto guard = global_critical_region::AcquireDirect();
    auto& table = *s.kernel.object_table();
    if (!s.source.object || !s.destination.object ||
        table.LookupObject<XFile>(s.source.handle, true).get() != s.source.object.get() ||
        table.LookupObject<XFile>(s.destination.handle, true).get() !=
            s.destination.object.get()) {
      s.status = X_ERROR_INVALID_HANDLE;
      return Decision::kAbort;
    }
  }
  const auto args = PackNativeContentTransferProgress(s.request, {
      event.file_bytes, event.bytes_transferred, reason, s.source.handle,
      s.destination.handle});
  if (!args) {
    s.status = X_ERROR_INVALID_PARAMETER;
    return Decision::kAbort;
  }
  const auto result = cpu::ExecuteGuestCall(
      s.kernel.processor(), &s.thread, s.request.progress_callback, *args);
  if (!result.executed) {
    s.status = X_ERROR_FUNCTION_FAILED;
    return Decision::kAbort;
  }
  using ProgressDecision = NativeContentTransferProgressDecision;
  switch (DecodeNativeContentTransferProgressResult(uint32_t(result.value))) {
    case ProgressDecision::kContinue: return Decision::kContinue;
    case ProgressDecision::kQuietCurrentFile: return Decision::kQuietCurrentFile;
    case ProgressDecision::kAbort:
      s.status = X_ERROR_ABORTED;
      return Decision::kAbort;
  }
  return Decision::kAbort;
} catch (...) {
  state_->status = X_ERROR_FUNCTION_FAILED;
  return Decision::kAbort;
}

void NativeContentTransferProgress::CloseFile() noexcept {
  auto& s = *state_;
  s.source.Revoke();
  s.destination.Revoke();
  s.source.Close(s.kernel);
  s.destination.Close(s.kernel);
}

X_RESULT NativeContentTransferProgress::status() const { return state_->status; }

}  // namespace xe::kernel
