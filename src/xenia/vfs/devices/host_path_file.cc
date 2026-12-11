/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/vfs/devices/host_path_file.h"

#include <algorithm>
#include <array>
#include <limits>

#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/host_path_entry.h"
#include "xenia/vfs/folder_volume_control.h"
#include "xenia/base/retained_file_metadata.h"
#include "xenia/vfs/host_storage_errors.h"
#include "xenia/vfs/stfs_metadata_proof.h"

namespace xe {
namespace vfs {

HostPathFile::HostPathFile(
    uint32_t file_access, HostPathEntry* entry,
    std::unique_ptr<xe::filesystem::FileHandle> file_handle)
    : File(file_access, entry),
      device_owner_(entry->device()->weak_from_this().lock()),
      file_handle_(std::move(file_handle)),canonical_file_(bool(entry->canonical_view_)),
      retained_canonical_view_(entry->canonical_view_),
      retained_canonical_information_(entry->canonical_information_),
      canonical_relative_(canonical_file_?entry->host_path().lexically_relative(
          static_cast<HostPathDevice*>(entry->device())->storage()->path()):std::filesystem::path{}) {
  entry->RetainFile();
}

HostPathFile::~HostPathFile() {
  static_cast<HostPathEntry*>(entry_)->FinishOverwrite(file_handle_);
  // Capture the real pending-close scalar BEFORE ReleaseFile can remove this
  // child Entry. XFile consumes it only after this genuine destructor returns.
  if (checkpoint_close_) {
    checkpoint_close_->data_status.store(
        HasPendingCheckpointClose() ? X_STATUS_UNSUCCESSFUL : X_STATUS_SUCCESS,
        std::memory_order_release);
  }
  // Closed first, or a delete on Windows can leave the name in place until
  // this handle closes.
  file_handle_.reset();
  entry_->ReleaseFile();
}

void HostPathFile::Destroy() { delete this; }

std::optional<filesystem::FileHandleInfo> HostPathFile::QueryBackingInfo(
    std::error_code& error) const {
  return file_handle_->QueryInfo(error);
}

// Snapshots use only the existing namespace lock. No backend call or old-view
// destruction occurs beneath it. Publication exchanges all Entry facts there.
X_STATUS HostPathFile::CaptureCanonicalState(CanonicalState& state) const {
  if (global_critical_region::is_held_by_current_thread())
    return X_STATUS_INVALID_DEVICE_REQUEST;
  auto held = global_critical_region::AcquireDirect();
  const auto* entry = static_cast<const HostPathEntry*>(entry_);
  const auto* device = static_cast<const HostPathDevice*>(device_owner_.get());
  if (!entry || !device || entry->device() != device || !file_handle_)
    return X_STATUS_INVALID_HANDLE;
  state.retained_view = retained_canonical_view_;
  state.retained_information = retained_canonical_information_;
  // Closing a namespace cannot revoke an already-owned immutable reader.
  // Real backend/source retirement is checked by the actual descriptor IO.
  if (device->canonical_namespace_->view &&
      entry->canonical_view_ == device->canonical_namespace_->view &&
      device->canonical_namespace_->view->MatchesMemberSource(*device->storage())) {
    state.view = entry->canonical_view_;
    state.information = entry->canonical_information_;
  } else {
    state.view = retained_canonical_view_;
    state.information = retained_canonical_information_;
  }
  return X_STATUS_SUCCESS;
}
X_STATUS HostPathFile::CheckCanonicalHandle(CanonicalState& state) const {
  std::error_code error;
  const auto actual = file_handle_->QueryInfo(error);
  if (error) return HostStorageError(error);
  if (!actual) return HostStorageError(
      std::make_error_code(std::errc::io_error));
  if (!state.view->MatchesMemberFile(canonical_relative_, *actual)) {
    // PIS may replace a member name while this retained descriptor remains a
    // valid reader. Never reinterpret it as the new inode or reopen by path.
    if (!state.retained_view->MatchesMemberFile(canonical_relative_, *actual))
      return X_STATUS(0xC000003E);  // DATA_ERROR: neither admitted epoch fits.
    state.view = state.retained_view;
    state.information = state.retained_information;
  }
  if (state.view == state.retained_view) return X_STATUS_SUCCESS;
  std::shared_ptr<const StfsCanonicalMetadataView> retired;
  {
    auto held = global_critical_region::AcquireDirect();
    const auto* entry = static_cast<const HostPathEntry*>(entry_);
    const auto* device = static_cast<const HostPathDevice*>(device_owner_.get());
    if (entry->canonical_view_ != state.view ||
        device->canonical_namespace_->view != state.view)
      return X_STATUS(0xC000022D);  // RETRY: changed before read admission.
    retired = std::move(retained_canonical_view_);
    retained_canonical_view_ = state.view;
    retained_canonical_information_ = state.information;
  }
  // Destruction of old ordinary source/read pins occurs outside GCRC.
  return X_STATUS_SUCCESS;
}

X_STATUS HostPathFile::QueryInformation(Information* output) const {
  if (!output) return X_STATUS_INVALID_PARAMETER;
  if (global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  if (canonical_file_) {
    CanonicalState state;
    auto status = CaptureCanonicalState(state);
    if (XFAILED(status)) return status;
    status = CheckCanonicalHandle(state);
    if (XFAILED(status)) return status;
    *output = state.information;
    return X_STATUS_SUCCESS;
  }
  Information result{};
  const auto status = File::QueryInformation(&result);
  if (XFAILED(status)) return status;
  if (!file_handle_) return X_STATUS_INVALID_HANDLE;
  const auto* entry = static_cast<const HostPathEntry*>(entry_);
  if (entry->overwritten_ && entry->overwrite_metadata_error_) {
    return HostStorageError(entry->overwrite_metadata_error_);
  }
  std::error_code error;
  const auto actual = filesystem::QueryRetainedFileMetadata(*file_handle_, error);
  if (!actual) {
    if (error == std::errc::value_too_large) return X_STATUS(0xC0000095);
    return HostStorageError(error);
  }
  result.access_timestamp = actual->access_timestamp;
  result.write_timestamp = actual->write_timestamp;
  result.change_timestamp = actual->change_timestamp;
  // Preserve deliberate guest views: directories and collapsed package
  // headers have logical sizes; an exclusive overwrite owns its logical EOF
  // even while its old physical FATX tail is retained. Never publish tail EOF.
  if (!entry->reported_size_fixed_ &&
      !(result.attributes & kFileAttributeDirectory)) {
    if (!entry->overwritten_) result.end_of_file = actual->size;
    const uint64_t unit = uint64_t(entry->sectors_per_allocation_unit()) *
                          retained_device()->bytes_per_sector();
    const auto allocation = RoundFileAllocationSize(actual->allocated_bytes,
                                                    unit, &result.allocation_size);
    if (XFAILED(allocation)) return allocation;
  }
  *output = result;
  return X_STATUS_SUCCESS;
}

X_STATUS HostPathFile::QueryAllocationSize(uint64_t* output) const {
  if (!output) {
    return X_STATUS_INVALID_PARAMETER;
  }
  if (global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  if (canonical_file_) {
    CanonicalState state;
    auto status = CaptureCanonicalState(state);
    if (XFAILED(status)) return status;
    status = CheckCanonicalHandle(state);
    if (XFAILED(status)) return status;
    *output = state.information.allocation_size;
    return X_STATUS_SUCCESS;
  }
  // The real opened file retains this tree. Never reselect a device/path or
  // refresh Entry metadata after a rename, replacement or logical overwrite.
  const auto& device = retained_device();
  if (!entry_ || !device || device.get() != entry_->device() || !file_handle_) {
    return X_STATUS_INVALID_HANDLE;
  }
  const uint64_t unit = uint64_t(entry_->sectors_per_allocation_unit()) *
                        device->bytes_per_sector();
  // Validate geometry before entering the native backend.
  uint64_t zero = 0;
  auto status = RoundFileAllocationSize(0, unit, &zero);
  if (XFAILED(status)) {
    return status;
  }
  std::error_code error;
  const auto bytes = file_handle_->QueryAllocatedBytes(error);
  if (error == std::errc::value_too_large) {
    return X_STATUS(0xC0000095);  // STATUS_INTEGER_OVERFLOW
  }
  if (error) {
    return HostStorageError(error);
  }
  if (!bytes) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return RoundFileAllocationSize(*bytes, unit, output);
}

bool HostPathFile::HasPendingCheckpointClose() const {
  auto lock = global_critical_region::AcquireDirect();
  const auto* entry = static_cast<const HostPathEntry*>(entry_);
  return entry->delete_on_close() || entry->overwrite_handle_ ||
         entry->overwrite_tail_retained_ ||
         entry->overwrite_durability_pending_ ||
         bool(entry->overwrite_metadata_error_);
}

bool HostPathFile::HasMutatingClose() const {
  return EntryHasMutatingClose(entry_);
}

bool HostPathFile::EntryHasMutatingClose(const Entry* value) {
  auto global_lock = global_critical_region::AcquireDirect();
  if (!value || value->delete_on_close()) { return true; }
  const auto* entry = dynamic_cast<const HostPathEntry*>(value);
  return entry && (entry->overwritten_ || entry->overwrite_opened_ ||
                   entry->overwrite_lease_ || entry->overwrite_handle_ ||
                   entry->overwrite_metadata_error_ ||
                   entry->overwrite_tail_retained_ ||
                   entry->overwrite_durability_pending_);
}

X_STATUS HostPathFile::ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                                size_t* out_bytes_read) {
  *out_bytes_read = 0;
  if (!(file_access_ &
        (FileAccess::kGenericRead | FileAccess::kFileReadData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  auto* owned_entry = static_cast<HostPathEntry*>(entry_);
  if (owned_entry->overwritten_ && owned_entry->overwrite_metadata_error_) {
    return HostStorageError(owned_entry->overwrite_metadata_error_);
  }
  if(canonical_file_) {
    CanonicalState state;
    auto status = CaptureCanonicalState(state);
    if (XFAILED(status)) return status;
    if(state.information.attributes&kFileAttributeDirectory)return X_STATUS_FILE_IS_A_DIRECTORY;
    status = CheckCanonicalHandle(state);
    if (XFAILED(status)) return status;
    const uint64_t size=state.information.end_of_file;
    if(buffer.empty() || byte_offset>=size)return X_STATUS_SUCCESS;
    const size_t length=size_t(std::min<uint64_t>(buffer.size(),size-byte_offset));
    size_t copied=0;
    while(copied<length) {
      const uint64_t position=uint64_t(byte_offset)+copied;
      const uint32_t block_index=uint32_t(position/4096);
      const uint64_t block_start=uint64_t(block_index)*4096;
      const size_t expected=size_t(std::min<uint64_t>(4096,size-block_start));
      std::array<uint8_t,4096> block{};
      // Exactly this retained handle, with the real native logical-block
      // translation. This is not a pathname reopen or a readback hash pass.
      const auto io=file_handle_->ReadResult(size_t(block_start),std::span(block).first(expected));
      if(io.bytes!=expected)return io.error?HostStorageError(io.error):X_STATUS(0xC000003E); // DATA_ERROR
      const auto proof=state.view->proof()->VerifyMemberBlock(canonical_relative_,block_index,block);
      if(proof)return X_STATUS(0xC000003E); // Never expose an unverified byte.
      // This operation owns the admitted immutable read view. A later PIS
      // rename cannot revoke its descriptor; each returned block still must
      // match that SAME view, including during a concurrent publication.
      const size_t skip=size_t(position-block_start),part=std::min(length-copied,expected-skip);
      std::copy_n(block.data()+skip,part,buffer.data()+copied);
      copied+=part;*out_bytes_read=copied;
      // A completed valid block can supply a verified prefix, but the real
      // backend failure still wins over format success at this exact cut.
      if(io.error)return HostStorageError(io.error);
    }
    return X_STATUS_SUCCESS;
  }
  // An exclusive overwrite session owns logical EOF until actual close,
  // including after explicit Flush has discarded its retained physical tail.
  size_t length = buffer.size();
  auto entry = static_cast<HostPathEntry*>(entry_);
  if (entry->overwritten_) {
    length = byte_offset < entry->size_
                 ? std::min(length, entry->size_ - byte_offset)
                 : 0;
  }
  const auto result =
      file_handle_->ReadResult(byte_offset, buffer.first(length));
  *out_bytes_read = result.bytes;
  return HostStorageError(result.error);
}

X_STATUS HostPathFile::WriteSync(std::span<const uint8_t> buffer,
                                 size_t byte_offset,
                                 size_t* out_bytes_written) {
  CheckpointEffectKnown();
  *out_bytes_written = 0;
  if(canonical_file_)return X_STATUS_ACCESS_DENIED;
  if (!(file_access_ & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                        FileAccess::kFileAppendData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  *out_bytes_written = 0;
  if (entry_->is_read_only()) {
    return X_STATUS_ACCESS_DENIED;
  }
  auto* entry = static_cast<HostPathEntry*>(entry_);
  if (entry->overwritten_ && entry->overwrite_metadata_error_) {
    // In particular do not recover here: XFile may already have computed an
    // append offset from the last-known metadata before this backend call.
    return HostStorageError(entry->overwrite_metadata_error_);
  }
  CheckpointEffectEntered();
  const auto result = file_handle_->WriteAllResult(byte_offset, buffer);
  *out_bytes_written = result.bytes;
  if (entry->overwritten_ && result.bytes &&
      byte_offset <= SIZE_MAX - result.bytes &&
      byte_offset + result.bytes > entry->size_) {
    entry->SetOverwrittenSize(byte_offset + result.bytes);
  }
  if (entry->overwritten_ && result.bytes) {
    entry->overwrite_durability_pending_ = true;
  }
  return HostStorageError(result.error);
}

X_STATUS HostPathFile::SetAllocationSize(uint64_t length) {
  CheckpointEffectKnown();
  if(canonical_file_)return X_STATUS_ACCESS_DENIED;
  if(!(file_access_&(FileAccess::kGenericWrite|FileAccess::kFileWriteData)))return X_STATUS_ACCESS_DENIED;
  if(length>std::numeric_limits<size_t>::max())return X_STATUS(0xC0000095);
  Information before{};const auto observed=QueryInformation(&before);
  if(XFAILED(observed))return observed;
  // Preserve the legacy no-reservation no-op, but still reconcile metadata
  // from this actual descriptor after a prior failed observation.
  const auto resized=length<before.end_of_file ? SetLength(size_t(length)) : X_STATUS_SUCCESS;
  // A failing resize may have changed backing EOF. Reobserve the actual owned
  // descriptor in either case; preserve the original mutation error if present.
  // A later metadata failure does not claim rollback of successful shrink.
  std::error_code error;const auto actual=filesystem::QueryRetainedFileMetadata(*file_handle_,error);
  const auto refreshed=actual ? static_cast<HostPathEntry*>(entry_)->PublishRetainedFileMetadata(*actual)
                              : HostStorageError(error ? error : std::make_error_code(std::errc::io_error));
  return XFAILED(resized) ? resized : refreshed;
}
X_STATUS HostPathFile::SetLength(size_t length) {
  CheckpointEffectKnown();
  if(canonical_file_)return X_STATUS_ACCESS_DENIED;
  if (!(file_access_ &
        (FileAccess::kGenericWrite | FileAccess::kFileWriteData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  if (entry_->is_read_only()) {
    return X_STATUS_ACCESS_DENIED;
  }
  auto entry = static_cast<HostPathEntry*>(entry_);
  if (entry->overwritten_ && entry->overwrite_metadata_error_) {
    return HostStorageError(entry->overwrite_metadata_error_);
  }
  std::error_code error;
  if (entry->overwritten_ && entry->overwrite_tail_retained_) {
    const auto info = file_handle_->QueryInfo(error);
    if (!info) {
      return HostStorageError(error);
    }
    // FATX releases clusters without clearing them. Explicit EOF changes may
    // reclaim those retained bytes too; only growth beyond the physical high
    // water mark needs a real guarded allocation. The exclusive reservation
    // keeps aliases from observing the difference until exact final trim.
    CheckpointEffectEntered();
    if (length > info->size) {
      error = file_handle_->ResizeResult(length);
    }
    if (!error) {
      entry->SetOverwrittenSize(length);
      entry->overwrite_durability_pending_ = true;
    }
  } else {
    CheckpointEffectEntered();
    error = file_handle_->ResizeResult(length);
    if (entry->overwritten_) {
      // The active exclusive owner keeps metadata coherent for the real
      // Entry size/allocation consumers even after retained tail is gone.
      if (!error) {
        entry->SetOverwrittenSize(length);
      } else {
        // Failure does not prove EOF was unchanged. Latch uncertainty before
        // observation; preserve the original resize status for this request.
        entry->overwrite_metadata_error_ = error;
        (void)entry->ReconcileOverwriteEof(*file_handle_);
      }
      entry->overwrite_durability_pending_ = true;
    }
  }
  return HostStorageError(error);
}

X_STATUS HostPathFile::Flush() {
  CheckpointEffectKnown();
  // The native SAVE transaction owns canonical member bytes. An ordinary
  // File flush cannot perform its publication or claim synthetic success.
  if (canonical_file_) return X_STATUS_ACCESS_DENIED;
  if (!(file_access_ &
        (FileAccess::kFileWriteData | FileAccess::kFileAppendData |
         FileAccess::kGenericWrite | FileAccess::kGenericAll))) {
    return X_STATUS_ACCESS_DENIED;
  }
  auto* entry = static_cast<HostPathEntry*>(entry_);
  if (entry->overwritten_ || entry->overwrite_lease_) {
    // The exact overwrite owner marks the actual trim/fsync effect only
    // after its retained-identity/EOF observation has succeeded.
    return HostStorageError(
        entry->CompleteOverwrite(*file_handle_, effect_entered_));
  }
  CheckpointEffectEntered();
  return HostStorageError(file_handle_->FlushResult());
}

std::optional<File::DeviceControlLayout> HostPathFile::DescribeDeviceControl(
    uint32_t code) const {
  const auto* device = static_cast<const HostPathDevice*>(entry_->device());
  if (entry_->parent() || !(entry_->attributes() & kFileAttributeDirectory) ||
      device->control_role() != HostPathDevice::ControlRole::kFolderVolume) {
    return {};
  }
  return DescribeFolderVolumeControl(code);
}

X_STATUS HostPathFile::DeviceControl(uint32_t code,
                                     std::span<const uint8_t> input,
                                     std::span<uint8_t> output,
                                     uint32_t* transferred) {
  // These fixed folder-volume controls only encode retained metadata. The
  // actual supported implementation has no persistence/namespace effect.
  CheckpointEffectKnown();
  *transferred = 0;
  if (!DescribeDeviceControl(code)) {
    return X_STATUS_INVALID_DEVICE_REQUEST;
  }
  const auto access = CheckDeviceControlAccess(code);
  if (XFAILED(access)) {
    return access;
  }
  // The opened handle retains this exact mount/tree; retirement cannot be
  // bypassed by resolving a new path or querying another filesystem.
  return EncodeFolderVolumeControl(code, entry_->device()->storage_space(),
                                   entry_->device()->bytes_per_sector(), input,
                                   output, transferred);
}

X_STATUS HostPathFile::SetTimes(uint64_t create_timestamp,
                                uint64_t access_timestamp,
                                uint64_t write_timestamp) {
  CheckpointEffectKnown();
  if(canonical_file_)return X_STATUS_ACCESS_DENIED;
  if (entry_->is_read_only()) {
    return X_STATUS_ACCESS_DENIED;
  }
  // Set through this handle, since a host file system can restamp a file when
  // a handle that wrote it closes, unless the times were set through it.
  CheckpointEffectEntered();
  if (static_cast<HostPathEntry*>(entry_)->SetTimes(
          *file_handle_, create_timestamp, access_timestamp, write_timestamp)) {
    return X_STATUS_SUCCESS;
  } else {
    return HostStorageError(file_handle_->LastError());
  }
}

}  // namespace vfs
}  // namespace xe
