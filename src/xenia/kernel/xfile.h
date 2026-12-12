/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XFILE_H_
#define XENIA_KERNEL_XFILE_H_

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/util/host_call_outcome.h"
#include "xenia/kernel/util/io_request_completion.h"
#include "xenia/kernel/xiocompletion.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/xbox.h"

namespace xe::vfs {class FileWriteCheckpointAuthority;class FileWriteCheckpointUse;}
namespace xe::vfs { class FileFlushCheckpointAuthority; }
namespace xe {
namespace kernel {
struct XFileIoState;
struct XFileIoOperation;
class XFileIoCheckpoint;
class NativeProfileSaveOwner;

// https://docs.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ns-wdm-_io_status_block
struct X_IO_STATUS_BLOCK {
  union {
    be<uint32_t> status;
    be<uint32_t> pointer;
  };
  be<uint32_t> information;
};

// https://docs.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_directory_information
class X_FILE_DIRECTORY_INFORMATION {
 public:
  // FILE_DIRECTORY_INFORMATION
  be<uint32_t> next_entry_offset;  // 0x0
  be<uint32_t> file_index;         // 0x4
  be<uint64_t> creation_time;      // 0x8
  be<uint64_t> last_access_time;   // 0x10
  be<uint64_t> last_write_time;    // 0x18
  be<uint64_t> change_time;        // 0x20
  be<uint64_t> end_of_file;        // 0x28 size in bytes
  be<uint64_t> allocation_size;    // 0x30
  be<uint32_t> attributes;         // 0x38 X_FILE_ATTRIBUTES
  be<uint32_t> file_name_length;   // 0x3C
  char file_name[1];               // 0x40

  void Write(uint8_t* base, uint32_t p) {
    uint8_t* dst = base + p;
    uint8_t* src = reinterpret_cast<uint8_t*>(this);
    X_FILE_DIRECTORY_INFORMATION* right;
    do {
      auto left = reinterpret_cast<X_FILE_DIRECTORY_INFORMATION*>(dst);
      right = reinterpret_cast<X_FILE_DIRECTORY_INFORMATION*>(src);
      left->next_entry_offset = right->next_entry_offset;
      left->file_index = right->file_index;
      left->creation_time = right->creation_time;
      left->last_access_time = right->last_access_time;
      left->last_write_time = right->last_write_time;
      left->change_time = right->change_time;
      left->end_of_file = right->end_of_file;
      left->allocation_size = right->allocation_size;
      left->attributes = right->attributes;
      left->file_name_length = right->file_name_length;
      std::memcpy(left->file_name, right->file_name, right->file_name_length);

      dst += right->next_entry_offset;
      src += right->next_entry_offset;
    } while (right->next_entry_offset != 0);
  }
};

static bool IsValidPath(const std::string_view s, bool is_pattern) {
  // TODO(gibbed): validate path components individually
  bool got_asterisk = false;
  for (const auto& c : s) {
    if (c <= 31 || c >= 127) {
      return false;
    }
    if (got_asterisk) {
      // * must be followed by a . (*.)
      //
      // 4D530819 has a bug in its game code where it attempts to
      // FindFirstFile() with filters of "Game:\\*_X3.rkv", "Game:\\m*_X3.rkv",
      // and "Game:\\w*_X3.rkv" and will infinite loop if the path filter is
      // allowed.
      if (c != '.') {
        return false;
      }
      got_asterisk = false;
    }
    switch (c) {
      case '"':
      // case '*':
      case '+':
      case ',':
      // case ':':
      // case ';':
      case '<':
      // case '=':
      case '>':
      // case '?':
      case '|': {
        return false;
      }
      case '*': {
        // Pattern-specific (for NtQueryDirectoryFile)
        if (!is_pattern) {
          return false;
        }
        got_asterisk = true;
        break;
      }
      case '?': {
        // Pattern-specific (for NtQueryDirectoryFile)
        if (!is_pattern) {
          return false;
        }
        break;
      }
      default: {
        break;
      }
    }
  }
  return true;
}

class XFile : public XObject {
 public:
  static const XObject::Type kObjectType = XObject::Type::File;

  // |alertable| is FILE_SYNCHRONOUS_IO_ALERT: a user APC can interrupt the
  // wait. |buffered| is the absence of FILE_NO_INTERMEDIATE_BUFFERING.
  XFile(KernelState* kernel_state, vfs::File* file, bool synchronous,
        bool alertable, bool buffered);
  ~XFile() override;

  vfs::Device* device() const { return file_->entry()->device(); }
  vfs::Entry* entry() const { return file_->entry(); }
  vfs::File* file() const { return file_; }
  uint32_t file_access() const { return file_->file_access(); }

  const std::string& path() const { return file_->entry()->path(); }
  const std::string& name() const { return file_->entry()->name(); }

  // Host-only package IO cut. It grants no File, native STFS or source
  // authority: the caller still owns its exact source/CM reservation.
  static std::shared_ptr<XFileIoCheckpoint> CaptureIoCheckpoint(
      KernelState&, const filesystem::HostStorageRoot& package, X_STATUS&);

  uint64_t position() const;
  void set_position(uint64_t value);

  X_STATUS QueryDirectory(X_FILE_DIRECTORY_INFORMATION* out_info, size_t length,
                          const std::string_view file_name, bool restart);

  // Don't do within the global critical region because invalidation callbacks
  // may be triggered (as per the usual rule of not doing I/O within the global
  // critical region).
  X_STATUS Read(uint32_t buffer_guess_address, uint32_t buffer_length,
                uint64_t byte_offset, uint32_t* out_bytes_read,
                uint32_t apc_context, bool notify_completion = true,
                util::IoTransferReceipt* receipt = nullptr);

  X_STATUS ReadScatter(uint32_t segments_guest_address, uint32_t length,
                       uint64_t byte_offset, uint32_t* out_bytes_read,
                       uint32_t apc_context, bool notify_completion = true,
                util::IoTransferReceipt* receipt = nullptr);

  // Clears the handle's wait state, as every new request does.
  void ResetWaitState() { async_event_->Reset(); }
  // Runs |fn| on an I/O worker without waiting, after every request posted
  // before it. |thread| issued the request. |fn| is told whether it was
  // cancelled instead. Optional on_drop settles only unstarted work discarded
  // by shutdown, outside queue locks. Default queued shutdown stays silent
  // destruction: legacy fn may hold an expired raw guest IOSB. After-stop
  // admission executes default fn(false) inline as before. CancelPostedIo
  // still invokes fn(true), including for callers supplying on_drop.
  void PostIo(XThread *thread, std::function<void(bool cancelled)> fn,
              std::function<void()> on_drop = {},
              std::function<void()> on_resource_failure = {},
              std::function<X_STATUS()> observed_result = {},
              bool may_mutate = true);
  // Cancels the requests |thread| posted that have yet to start.
  void CancelPostedIo(XThread* thread);
  // True while a request |thread| posted has yet to complete.
  bool HasPostedIo(XThread* thread);
  // Signals this file's wait handle. Posts to its completion port only for a
  // request with an APC context.
  HostCallOutcome NotifyCompletion(X_STATUS status, uint32_t num_bytes,
                        uint32_t apc_context,
                        util::IoNotificationReceipt* receipt = nullptr);

  // Write() appends when given this offset.
  static constexpr uint64_t kEndOfFile = uint64_t(1) << 63;
  X_STATUS Write(uint32_t buffer_guess_address, uint32_t buffer_length,
                 uint64_t byte_offset, uint32_t* out_bytes_written,
                 uint32_t apc_context, bool notify_completion = true,
                util::IoTransferReceipt* receipt = nullptr,
                std::shared_ptr<const vfs::FileWriteCheckpointAuthority> write_checkpoint = {});

  X_STATUS QueryInformation(vfs::File::Information* output);
  X_STATUS SetLength(size_t length);
  X_STATUS SetAllocationSize(uint64_t length);
  X_STATUS Flush(util::IoTransferReceipt* receipt = nullptr,
      std::shared_ptr<vfs::FileFlushCheckpointAuthority> checkpoint = {});
  // Async HostPath queue barrier. Failure rejects WITHOUT completion. After
  // SUCCESS, completion runs exactly once (possibly inline): genuine backend
  // Flush for writable handles, ordered drain-only for readonly, CANCELLED on
  // normal cancellation or shutdown drop. Never waits or signals guest file
  // completion/APC state. Caller prevents new submissions and later FlushTree
  // supplies all regular-file barriers. Completion owns its state and is safe
  // during shutdown without borrowed guest buffers; it must not throw.
  // Call outside GCRC; completion may run inline before admission returns.
  X_STATUS FlushQueued(std::function<void(X_STATUS)> completion);
  std::optional<vfs::File::DeviceControlLayout> DescribeDeviceControl(
      uint32_t code) const;
  X_STATUS DeviceControl(uint32_t code, uint32_t input_address,
                         uint32_t input_length, uint32_t output_address,
                         uint32_t output_length, uint32_t* transferred,
                         util::IoTransferReceipt* receipt = nullptr);
  // Sets the FILETIMEs that aren't 0.
  X_STATUS SetTimes(uint64_t create_timestamp, uint64_t access_timestamp,
                    uint64_t write_timestamp);
  X_STATUS SetDisposition(bool delete_on_close);
  X_STATUS Rename(const std::filesystem::path file_path, bool replace_existing);

  // False when the handle already has a port.
  bool RegisterIOCompletionPort(uint32_t key, object_ref<XIOCompletion> port);
  bool HasCompletionPort();
  void RemoveIOCompletionPort(uint32_t key);

  bool Save(ByteStream* stream) override;
  static object_ref<XFile> Restore(KernelState* kernel_state,
                                   ByteStream* stream);

  bool is_synchronous() const { return is_synchronous_; }
  bool is_buffered() const { return is_buffered_; }

 protected:
  HostCallOutcome NotifyIOCompletionPorts(
      XIOCompletion::IONotification& notification,
      util::IoNotificationReceipt* receipt);

  xe::threading::WaitHandle* GetWaitHandle() override {
    return async_event_.get();
  }

 private:
  friend class NativeProfileSaveOwner;
  XFile();

  // Concurrency class this file's device allows for its offloaded calls.
  GuestScheduler::BlockingCallClass io_call_class() const;

  // Runs |fn| as a synchronous request on this file's device. See
  // KernelState::RunBlockingIo.
  template <typename Fn>
  [[nodiscard]] HostCallOutcome RunSynchronousIo(Fn&& fn) {
    std::function<void()> owned;
    if (InvokeHostCall([&] { owned = std::forward<Fn>(fn); }) !=
        HostCallOutcome::kReturned) {
      return HostCallOutcome::kAdmissionFailed;
    }
    return RunSynchronousIoOwned(std::move(owned));
  }
  [[nodiscard]] HostCallOutcome RunSynchronousIoOwned(std::function<void()> fn);

  // Runs the requests PostIo queued until none are left.
  struct PostedIoRelease {
    std::function<void()> complete;
    std::shared_ptr<PostedIoRelease> next;
  };
  static void CompleteReleased(std::shared_ptr<PostedIoRelease>);
  std::shared_ptr<PostedIoRelease> RunPostedIo(bool admission_shutdown = false);
  // Unstarted runner only. Queued shutdown drops legacy closures silently;
  // admission shutdown preserves their inline serial execution. Both settle
  // explicit owned drop handlers as cancelled, outside queue locks.
  std::shared_ptr<PostedIoRelease> DropPostedIo(
      GuestScheduler::HostCallDropReason);
  void FailPostedIoAdmission();

  // Books this read on the medium and returns when it would be delivered, or
  // 0 for a read this does not model.
  uint64_t ReserveDriveTime(uint64_t byte_offset, uint32_t length);

  // Holds the request open until |deadline_ms| by parking the calling fiber.
  void AwaitDriveTime(uint64_t deadline_ms);

  // Bodies run on an I/O worker via RunSynchronousIo. All take file_lock_
  // themselves except ReadInternal, which runs under one its caller holds.
  X_STATUS ReadInternal(uint32_t buffer_guest_address, uint32_t buffer_length,
                        uint64_t byte_offset, uint32_t* out_bytes_read,
                        uint32_t apc_context, bool notify_completion,
                        util::IoTransferReceipt* receipt);
  X_STATUS QueryDirectoryInternal(X_FILE_DIRECTORY_INFORMATION* out_info,
                                  size_t length,
                                  const std::string_view file_name,
                                  bool restart);
  X_STATUS ReadScatterInternal(uint32_t segments_guest_address, uint32_t length,
                               uint64_t byte_offset, uint32_t* out_bytes_read,
                               uint32_t apc_context, bool notify_completion,
                        util::IoTransferReceipt* receipt);
  X_STATUS WriteInternal(uint32_t buffer_guest_address, uint32_t buffer_length,
                         uint64_t byte_offset, uint32_t* out_bytes_written,
                         uint32_t apc_context, bool notify_completion,
                        util::IoTransferReceipt* receipt,
                        vfs::FileWriteCheckpointUse* write_checkpoint = nullptr);

  friend class XFileIoCheckpoint;
  X_STATUS FlushQueuedInternal(std::function<void(X_STATUS)>,
                               bool release_join);
  void PostIoInternal(XThread*, std::function<void(bool)>,
                      std::function<void()>, std::function<void()>,
                      std::function<X_STATUS()>, bool track_checkpoint,
                      std::shared_ptr<PostedIoRelease> release = {});
  std::shared_ptr<XFileIoOperation> BeginCheckpointIo();
  void RegisterCheckpointIo();
  std::shared_ptr<XFileIoState> checkpoint_io_;
  vfs::File* file_ = nullptr;
  // The handle's wait state. Manual reset like NT's file object event, so every
  // wait after a completion returns until the next request clears it.
  std::unique_ptr<threading::Event> async_event_ = nullptr;

  mutable std::mutex file_lock_;
  // Requests PostIo queued, with the thread that issued each. One worker at a
  // time runs them in order.
  std::mutex posted_lock_;
  struct PostedIo {
    XThread* thread;
    std::function<void(bool)> complete;
    std::function<void()> on_drop;
    std::function<void()> on_resource_failure;
    std::function<X_STATUS()> observed_result;
    std::shared_ptr<XFileIoOperation> checkpoint;
    std::shared_ptr<PostedIoRelease> release;
  };
  std::deque<PostedIo> posted_;
  bool posted_running_ = false;
  bool posted_executing_ = false;  // nullptr is also a valid host issuer.
  // The thread that issued the request running now.
  XThread* posted_running_thread_ = nullptr;
  std::mutex completion_port_lock_;
  std::vector<std::pair<uint32_t, object_ref<XIOCompletion>>> completion_ports_;

  // TODO(benvanik): create flags, open state, etc.

  // Atomic rather than under file_lock_, so querying the position while a read
  // is offloaded does not stall the calling fiber's dispatch thread.
  std::atomic<uint64_t> position_ = 0;

  xe::filesystem::WildcardEngine find_engine_;
  size_t find_index_ = 0;

  bool is_synchronous_ = false;
  bool is_alertable_ = false;
  bool is_buffered_ = false;
};

// Complete owned member/IO cut. Retains actual files (including a final-handle
// closed file still owned by PostIo) until their genuine FIFO flush returns.
// This is not a member-byte/STFS descriptor snapshot or a native control2 ACK.
class XFileIoCheckpoint final
    : public std::enable_shared_from_this<XFileIoCheckpoint> {
 public:
  X_STATUS Drain(std::function<void(X_STATUS)> completion);
  X_STATUS Status() const;
  // Called only after the caller's real FlushTree/Header durability barrier.
  // Failing or still-pending cuts are never acknowledged; later IO survives.
  bool AcknowledgeSuccessful();
  size_t member_count() const { return rows_.size(); }
  size_t live_file_count() const { return captured_live_files_; }

 private:
  friend class XFile;
  friend class NativeProfileSaveOwner;
  friend class GuestSchedulerIoTestAccess;
  // The genuine checked native IO carrier already performed its real stage/
  // raw Flush. Release capture-only pins without queueing another flush behind
  // that carrier, then observe actual last-handle overwrite/close outcomes.
  X_STATUS ReleasePinnedFilesOnOriginalIo();
  struct Row {
    std::shared_ptr<XFileIoState> state;
    uint64_t generation;
    bool close_required = false;
  };
  explicit XFileIoCheckpoint(KernelState& kernel) : kernel_(kernel) {}
  KernelState& kernel_;
  std::shared_ptr<const filesystem::HostStorageRoot> source_;
  std::vector<Row> rows_;
  std::vector<object_ref<XFile>> files_;
  size_t captured_live_files_ = 0;
  std::atomic<bool> drain_started_{false};
  std::atomic<bool> drain_completed_{false};
  std::atomic<X_STATUS> drain_result_{X_STATUS_PENDING};
};
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XFILE_H_
