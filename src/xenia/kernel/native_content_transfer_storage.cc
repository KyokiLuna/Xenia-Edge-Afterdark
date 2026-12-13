/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_content_transfer_storage.h"

#include <cstring>
#include <type_traits>
#include <utility>

#include "xenia/base/mutex.h"

namespace xe::kernel {
namespace {

X_RESULT LookupResult(const std::error_code& error) {
  return error == std::errc::device_or_resource_busy
             ? X_ERROR_BUSY
             : X_ERROR_DEVICE_NOT_CONNECTED;
}

bool SupportsManagedTransfer(const xam::ContentSourceState& state) {
  return state.source.kind == xam::ContentSourceKind::kManaged &&
         !state.source.read_only && state.storage && state.volume &&
         state.volume->identity() == state.managed_identity;
}

}  // namespace

NativeContentTransferStorage::NativeContentTransferStorage(
    std::weak_ptr<NativeContentStorageDriver> driver,
    Processing source_receipt, Processing destination_receipt,
    xam::ContentSourceState source, xam::ContentSourceState destination,
    xam::ContentCatalogLocation location, NativeContentTransferKind kind,
    bool changes_owner, bool requires_source_preparation, uint32_t forwarded_word)
    : driver_(std::move(driver)),
      source_receipt_(std::move(source_receipt)),
      destination_receipt_(std::move(destination_receipt)),
      source_(std::move(source)),
      destination_(std::move(destination)),
      location_(std::move(location)),
      kind_(kind),
      changes_owner_(changes_owner),
      requires_source_preparation_(requires_source_preparation),
      forwarded_word_(forwarded_word) {}

std::unique_ptr<NativeContentTransferStorage> NativeContentTransferStorage::Capture(
    const std::shared_ptr<NativeContentStorageDriver>& driver,
    xam::ContentManager& content, const NativeContentTransferRequest& request,
    uint8_t effective_source_attributes, X_RESULT& status) try {
  if (global_critical_region::is_held_by_current_thread()) {
    status = X_ERROR_BUSY;
    return {};
  }
  const auto target =
      SelectNativeContentTransferTarget(request, effective_source_attributes);
  if (!target) {
    status = X_ERROR_ACCESS_DENIED;
    return {};
  }
  if (!driver) {
    status = X_ERROR_DEVICE_NOT_CONNECTED;
    return {};
  }
  auto source_receipt = driver->CaptureContentProcessing(request.source_device());
  auto destination_receipt = driver->CaptureContentProcessing(target->device);
  if (!source_receipt || !destination_receipt) {
    status = X_ERROR_DEVICE_NOT_CONNECTED;
    return {};
  }
  if (source_receipt->optical_source() || destination_receipt->optical_source()) {
    status = X_ERROR_NOT_SUPPORTED;
    return {};
  }
  auto& registry = content.sources();
  std::error_code error;
  auto source = registry.CaptureSourceCached(source_receipt->volume(), error);
  if (!source) {
    status = LookupResult(error);
    return {};
  }
  auto destination =
      registry.CaptureSourceCached(destination_receipt->volume(), error);
  if (!destination) {
    status = LookupResult(error);
    return {};
  }
  if (!SupportsManagedTransfer(*source) || !SupportsManagedTransfer(*destination)) {
    status = X_ERROR_ACCESS_DENIED;
    return {};
  }

  static_assert(std::is_trivially_copyable_v<xam::XCONTENT_DATA_INTERNAL>);
  xam::XCONTENT_DATA_INTERNAL row{};
  static_assert(sizeof(row) == NativeContentTransferRequest::kSourceBytes);
  std::memcpy(&row, request.source_row.data(), sizeof(row));
  auto descriptor = xam::ProjectInternalContentIdentity(row);
  descriptor.device_id = source->source.device_id;
  xam::ContentCatalogLocation location;
  status = content.CaptureRegisteredContentLocation(*source, descriptor, location);
  if (status != X_ERROR_SUCCESS) { return {}; }
  if (!driver->ContentProcessingCurrent(*source_receipt) ||
      !driver->ContentProcessingCurrent(*destination_receipt) ||
      !registry.CaptureStorageVolume(*destination)) {
    status = X_ERROR_DEVICE_NOT_CONNECTED;
    return {};
  }
  const bool changes_owner = request.destination_xuid &&
                             target->xuid != location.descriptor.xuid;
  return std::unique_ptr<NativeContentTransferStorage>(new NativeContentTransferStorage(
      driver, std::move(*source_receipt), std::move(*destination_receipt),
      std::move(*source), std::move(*destination), std::move(location), request.kind,
      changes_owner, target->requires_native_source_preparation,
      request.forwarded_word));
} catch (const std::bad_alloc&) {
  status = X_ERROR_NOT_ENOUGH_MEMORY;
  return {};
}

X_RESULT NativeContentTransferStorage::Execute(
    xam::ContentManager& content, const std::atomic<bool>* canceled,
    std::atomic<uint64_t>* progress) const {
  if (global_critical_region::is_held_by_current_thread()) { return X_ERROR_BUSY; }
  if (changes_owner_ || requires_source_preparation_ || forwarded_word_) {
    return X_ERROR_NOT_SUPPORTED;
  }
  const auto driver = driver_.lock();
  if (!driver || !driver->ContentProcessingCurrent(source_receipt_) ||
      !driver->ContentProcessingCurrent(destination_receipt_) ||
      !content.sources().CaptureStorageVolume(source_)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (kind_ == NativeContentTransferKind::kMove) {
    return content.MoveManagedContent(location_, destination_, canceled, progress);
  }
  return content.CopyManagedContent(location_, destination_, canceled, progress);
}

}  // namespace xe::kernel
