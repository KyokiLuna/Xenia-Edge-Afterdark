/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/managed_file_service.h"
#include <algorithm>
#include <limits>
#include <map>
#include <system_error>
#include "xenia/base/assert.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/kernel/xfile.h"
#include "xenia/vfs/devices/host_path_entry.h"
#include "xenia/vfs/host_storage_errors.h"
#include "xenia/vfs/stfs_metadata_proof.h"

namespace xe {
namespace vfs {
namespace {
bool IsPackageThumbnail(const std::filesystem::path& leaf) {
  if (leaf.has_parent_path()) { return false; }
  auto name = leaf.generic_string();
  for (auto& c : name) { if (c >= 'A' && c <= 'Z') { c += 'a' - 'A'; } }
  return name == kPackageThumbnailFileName;
}
bool CanonicalRowInformation(const StfsCanonicalMetadataView& view,
    const std::filesystem::path& relative,bool read_only,File::Information& info,
    std::error_code& error) {
  error.clear();info={};
  if(relative.empty()) {
    // The synthetic root has no authenticated FileTable timestamp row.
    info.attributes=kFileAttributeDirectory;return true;
  }
  const auto* row=view.Find(relative);
  if(!row){error=std::make_error_code(std::errc::bad_message);return false;}
  const auto times=row->metadata.FileTimes(error);if(!times)return false;
  info.attributes=row->directory?kFileAttributeDirectory:kFileAttributeNormal;
  if(read_only && !row->directory)info.attributes|=kFileAttributeReadOnly;
  info.end_of_file=row->directory?0:row->size;
  info.allocation_size=uint64_t(row->block_count)*4096;
  info.create_timestamp=(*times)[0];info.write_timestamp=(*times)[1];
  // Match the existing packed STFS view: no access-time word is persisted.
  info.access_timestamp=info.change_timestamp=info.write_timestamp;
  return true;
}
}  // namespace

HostPathDevice::PreparedCanonicalMetadata::~PreparedCanonicalMetadata() {
  ReleaseLocksAfterApply();
}
void HostPathDevice::PreparedCanonicalMetadata::ReleaseLocksAfterApply() noexcept {
  if(namespace_lock_.owns_lock())namespace_lock_.unlock();
  if (!released_ && previous_cache_) previous_cache_->Cancel();
  released_=true;
  // Keep old views/device/tree holders until the whole owner drops this token
  // outside every model, File, stage and physical currentness guard.
}
bool HostPathDevice::InstallCanonicalMetadataForMount(
    std::shared_ptr<const StfsCanonicalMetadataView> view) {
  if(!view || !storage_ || root_entry_ || !weak_from_this().expired() || canonical_mount_ ||
      !view->MatchesMemberSource(*storage_))return false;
  canonical_namespace_ = std::make_shared<CanonicalNamespace>();
  canonical_namespace_->view = std::move(view);
  canonical_mount_ = true;
  return true;
}
bool HostPathDevice::UsesCanonicalView(const StfsCanonicalMetadataView& view) const {
  auto held = global_critical_region::AcquireDirect();
  return !namespace_retiring() && canonical_namespace_ &&
         canonical_namespace_->view.get() == &view;
}
bool HostPathDevice::InstallAvatarCacheWorkspace(std::shared_ptr<AvatarCacheWorkspace> cache) {
  if (!cache || !canonical_namespace_ || canonical_namespace_->avatar_cache ||
      root_entry_ || read_only_ || !weak_from_this().expired()) return false;
  canonical_namespace_->avatar_cache = std::move(cache);
  return true;
}

bool HostPathDevice::CanPublishAvatarCacheWorkspace() const noexcept {
  return root_entry_ && canonical_namespace_ && canonical_namespace_->view &&
         !canonical_namespace_->avatar_cache && !read_only_ && !namespace_retiring();
}

bool HostPathDevice::CanAttachAvatarCacheWorkspace(
    const StfsCanonicalMetadataView& expected) const noexcept {
  return CanPublishAvatarCacheWorkspace() && canonical_namespace_->view.get() == &expected;
}

void HostPathDevice::PublishAvatarCacheWorkspace(
    std::shared_ptr<AvatarCacheWorkspace> cache) noexcept {
  // The guest output writer checked the canonical mount under the same GCRC.
  assert_true(global_critical_region::is_held_by_current_thread());
  assert_true(CanPublishAvatarCacheWorkspace());
  canonical_namespace_->avatar_cache = std::move(cache);
}

std::shared_ptr<HostPathDevice::AvatarCacheWorkspace> HostPathDevice::WorkingAvatarCache(
    std::string_view relative) const {
  if (!canonical_namespace_ || !canonical_namespace_->avatar_cache || namespace_retiring()) return {};
  const auto parts = xe::utf8::split_path(relative);
  return !parts.empty() && xe::utf8::equal_case(parts.front(), "AvatarAssets")
      ? canonical_namespace_->avatar_cache : nullptr;
}

X_STATUS HostPathDevice::PublishAvatarCacheEntry(const AvatarCacheWorkspace& workspace,
    const std::filesystem::path& relative, const File::Information& info,
    HostPathEntry** retained) try {
  auto held = global_critical_region::AcquireDirect();
  if (namespace_retiring() || !canonical_namespace_ || !canonical_namespace_->view ||
      canonical_namespace_->avatar_cache.get() != &workspace || !root_entry_) {
    return X_STATUS_CANCELLED;
  }
  const auto guest = xe::utf8::fix_guest_path_separators(xe::path_to_utf8(relative));
  const auto parts = xe::utf8::split_path(guest);
  const bool directory = (info.attributes & kFileAttributeDirectory) != 0;
  if (parts.empty() || !xe::utf8::equal_case(parts.front(), "AvatarAssets") ||
      parts.size() != (directory ? 1u : 2u)) return X_STATUS_INVALID_PARAMETER;
  auto* parent = static_cast<HostPathEntry*>(root_entry_.get());
  if (!directory) {
    parent = dynamic_cast<HostPathEntry*>(parent->GetChild(parts.front()));
    if (!parent || !(parent->attributes() & kFileAttributeDirectory)) return X_STATUS_NOT_A_DIRECTORY;
  }
  auto* entry = static_cast<HostPathEntry*>(parent->GetChild(parts.back()));
  if (entry) {
    if (bool(entry->attributes() & kFileAttributeDirectory) != directory) {
      return X_STATUS_OBJECT_NAME_COLLISION;
    }
    // Opening the existing cache directory retains its original native times.
    if (!directory) entry->ApplyCanonicalInformation(canonical_namespace_->view, info);
  } else {
    auto prepared = std::make_unique<HostPathEntry>(this, parent, guest, host_path_ / relative);
    prepared->ApplyCanonicalInformation(canonical_namespace_->view, info);
    entry = prepared.get();
    parent->children_.push_back(std::move(prepared));
  }
  if (retained) {
    entry->RetainFile();
    *retained = entry;
  }
  if (!directory && !canonical_namespace_->avatar_cache_withdrawn.empty()) {
    if (const auto* original = canonical_namespace_->view->Find(relative)) {
      canonical_namespace_->avatar_cache_withdrawn.erase(original->relative);
    }
  }
  return X_STATUS_SUCCESS;
} catch (const std::bad_alloc&) {
  return X_STATUS_NO_MEMORY;
}
X_STATUS HostPathDevice::WithdrawAvatarCacheFile(const AvatarCacheWorkspace& workspace,
    const std::filesystem::path& relative) try {
  std::unique_ptr<Entry> released;
  auto held = global_critical_region::AcquireDirect();
  if (namespace_retiring() || !canonical_namespace_ || !root_entry_ ||
      canonical_namespace_->avatar_cache.get() != &workspace) return X_STATUS_CANCELLED;
  if (!xe::utf8::equal_case(relative.parent_path().generic_string(), "AvatarAssets")) {
    return X_STATUS_INVALID_PARAMETER;
  }
  auto* parent = dynamic_cast<HostPathEntry*>(root_entry_->GetChild(
      xe::path_to_utf8(relative.parent_path())));
  if (!parent) return X_STATUS_OBJECT_PATH_NOT_FOUND;
  const auto leaf = xe::path_to_utf8(relative.filename());
  auto& children = parent->children_;
  const auto found = std::ranges::find_if(children, [&](const auto& child) {
    return xe::utf8::equal_case(child->name(), leaf);
  });
  if (found == children.end()) return X_STATUS_SUCCESS;
  if ((*found)->attributes() & kFileAttributeDirectory) return X_STATUS_FILE_IS_A_DIRECTORY;
  const bool retained = (*found)->has_open_files();
  auto& retired = canonical_namespace_->retired;
  if (retained) retired.reserve(retired.size() + 1);
  if (const auto* original = canonical_namespace_->view->Find(relative)) {
    canonical_namespace_->avatar_cache_withdrawn.insert(original->relative);
  }
  if (retained) {
    static_cast<HostPathEntry*>(found->get())->parent_ = nullptr;
    retired.push_back(std::move(*found));
  } else {
    released = std::move(*found);
  }
  children.erase(found);
  return X_STATUS_SUCCESS;
} catch (const std::bad_alloc&) {
  return X_STATUS_NO_MEMORY;
}
bool HostPathDevice::CanonicalInformation(const std::filesystem::path& relative,
    File::Information& info,std::error_code& error) const {
  if (!canonical_namespace_ || !canonical_namespace_->view) {
    error = std::make_error_code(std::errc::operation_canceled);
    return false;
  }
  return CanonicalRowInformation(*canonical_namespace_->view,relative,read_only_,info,error);
}
bool HostPathDevice::PopulateCanonicalEntries() {
  if(!canonical_namespace_ || !canonical_namespace_->view || !storage_ || !canonical_namespace_->view->MatchesMemberSource(*storage_))return false;
  auto* root=static_cast<HostPathEntry*>(root_entry_.get());std::error_code error;
  File::Information root_info{};
  if(!root || !CanonicalInformation({},root_info,error))return false;
  root->ApplyCanonicalInformation(canonical_namespace_->view,root_info);
  for(const auto& row:canonical_namespace_->view->proof()->rows()) {
    auto* parent=static_cast<HostPathEntry*>(root->ResolvePath(xe::path_to_utf8(row.relative.parent_path())));
    File::Information info{};
    if(!parent || !(parent->attributes_&kFileAttributeDirectory) ||
        parent->GetChild(xe::path_to_utf8(row.relative.filename())) ||
        !CanonicalInformation(row.relative,info,error))return false;
    const auto guest_path = xe::utf8::fix_guest_path_separators(
        xe::path_to_utf8(row.relative));
    auto entry = std::make_unique<HostPathEntry>(this, parent, guest_path,
                                                host_path_ / row.relative);
    entry->ApplyCanonicalInformation(canonical_namespace_->view,info);
    parent->children_.push_back(std::move(entry));
  }
  return true;
}
std::shared_ptr<HostPathDevice::PreparedCanonicalMetadata> HostPathDevice::PrepareCanonicalMetadata(
    std::shared_ptr<const StfsCanonicalMetadataView> next, std::error_code& error,
    bool* namespace_contended) {
  return PrepareCanonicalMetadataChange(std::move(next), error, namespace_contended, nullptr);
}

std::shared_ptr<HostPathDevice::PreparedCanonicalMetadata>
HostPathDevice::PrepareCanonicalMetadataChange(
    std::shared_ptr<const StfsCanonicalMetadataView> next, std::error_code& error,
    bool* namespace_contended, const AvatarCacheWorkspace* aborting) {
  error.clear();
  if (namespace_contended) *namespace_contended = false;
  if(!canonical_mount_ || !next || !storage_ || namespace_retiring() ||
      !next->MatchesMemberSource(*storage_)) {
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  auto prepared=std::make_shared<PreparedCanonicalMetadata>();
  prepared->device_=std::dynamic_pointer_cast<HostPathDevice>(shared_from_this());
  prepared->next_=std::move(next);
  const auto& rows=prepared->next_->proof()->rows();prepared->rows_.reserve(rows.size());
  for(const auto& row:rows) {
    PreparedCanonicalMetadata::Row item;item.relative=row.relative;
    if(!CanonicalRowInformation(*prepared->next_,row.relative,read_only_,item.information,error))return {};
    const auto guest_path = xe::utf8::fix_guest_path_separators(
        xe::path_to_utf8(row.relative));
    item.candidate = std::make_unique<HostPathEntry>(
        this, nullptr, guest_path, host_path_ / row.relative);
    // Child rows can resolve a directory that is still a detached candidate.
    // Use its authenticated type before any entry becomes visible.
    item.candidate->attributes_=item.information.attributes;
    prepared->rows_.push_back(std::move(item));
  }
  auto held=global_critical_region::TryAcquire();
  if (!held.owns_lock()) {
    if (namespace_contended) *namespace_contended = true;
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  if(namespace_retiring() || !canonical_namespace_->view || !prepared->device_) {
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  prepared->expected_=canonical_namespace_->view;prepared->root_=static_cast<HostPathEntry*>(root_entry_.get());
  if(!prepared->root_){error=std::make_error_code(std::errc::state_not_recoverable);return {};}
  const auto& workspace = canonical_namespace_->avatar_cache;
  if (aborting) {
    if (workspace.get() != aborting || prepared->next_ != prepared->expected_) {
      error = std::make_error_code(std::errc::operation_canceled);
      return {};
    }
    prepared->aborting_cache_ = workspace;
    // A staged directory or file can exist only in the working namespace.
    // Restore the committed tree while retaining any already-open Entries.
    if (auto* assets = prepared->root_->ResolvePath("AvatarAssets")) {
      if (!prepared->next_->Find("AvatarAssets")) {
        prepared->removals_.push_back(static_cast<HostPathEntry*>(assets));
      } else {
        for (const auto& child : assets->children()) {
          auto* entry = static_cast<HostPathEntry*>(child.get());
          if (!prepared->next_->Find(entry->host_path_.lexically_relative(host_path_))) {
            prepared->removals_.push_back(entry);
          }
        }
      }
    }
  } else if (workspace && !workspace->AcceptsSuccessor(*prepared->next_)) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  for (const auto& path : canonical_namespace_->avatar_cache_withdrawn) {
    if ((!aborting && prepared->next_->Find(path)) ||
        prepared->root_->ResolvePath(xe::path_to_utf8(path))) {
      error = std::make_error_code(std::errc::state_not_recoverable);
      return {};
    }
  }
  // Detach only the roots of removed subtrees. The next proof already
  // guarantees an authenticated parent for every remaining descendant.
  for(const auto& old:canonical_namespace_->view->proof()->rows()) {
    const auto* same=prepared->next_->Find(old.relative);
    if (same) {
      if (same->relative != old.relative || same->directory != old.directory) {
        error = std::make_error_code(std::errc::operation_not_supported);
        return {};
      }
      continue;
    }
    const auto parent_path = old.relative.parent_path();
    if (!parent_path.empty() && !prepared->next_->Find(parent_path)) {
      continue;
    }
    auto* entry = dynamic_cast<HostPathEntry*>(prepared->root_->ResolvePath(
        xe::path_to_utf8(old.relative)));
    if (!entry && canonical_namespace_->avatar_cache_withdrawn.contains(old.relative)) continue;
    if (!entry || !entry->parent() || entry->canonical_view_ != prepared->expected_ ||
        entry->host_path_.lexically_relative(host_path_) != old.relative) {
      error = std::make_error_code(std::errc::state_not_recoverable);
      return {};
    }
    prepared->removals_.push_back(entry);
  }
  prepared->discarded_.reserve(prepared->removals_.size());
  canonical_namespace_->retired.reserve(canonical_namespace_->retired.size() +
                                   prepared->removals_.size());
  std::map<HostPathEntry*,size_t> additions;
  for(auto& item:prepared->rows_) {
    auto* raw=prepared->root_->ResolvePath(xe::path_to_utf8(item.relative));
    item.entry=dynamic_cast<HostPathEntry*>(raw);
    if(raw && (!item.entry || item.entry->host_path_.lexically_relative(host_path_)!=item.relative ||
        bool(item.entry->attributes_&kFileAttributeDirectory)!=bool(item.information.attributes&kFileAttributeDirectory))) {
      error=std::make_error_code(std::errc::state_not_recoverable);return {};
    }
    if(item.entry)continue; // Retained existing Entry/File identity survives.
    auto* parent=prepared->root_->ResolvePath(xe::path_to_utf8(item.relative.parent_path()));
    item.parent=dynamic_cast<HostPathEntry*>(parent);
    if(!item.parent) {
      const auto found=std::find_if(prepared->rows_.begin(),prepared->rows_.end(),[&](const auto& candidate) {
        return candidate.relative==item.relative.parent_path();
      });
      if(found!=prepared->rows_.end())item.parent=found->entry?found->entry:found->candidate.get();
    }
    if(!item.parent || !(item.parent->attributes_&kFileAttributeDirectory)) {
      // The next authenticated tree must supply a directory for this parent.
      error=std::make_error_code(std::errc::operation_not_supported);return {};
    }
    item.added=true;item.entry=item.candidate.get();++additions[item.parent];
  }
  prepared->additions_.reserve(additions.size());
  for(const auto& [parent,count]:additions) {
    parent->children_.reserve(parent->children_.size()+count);prepared->additions_.emplace_back(parent,count);
  }
  return prepared;
}

std::error_code HostPathDevice::RestoreAvatarCacheNamespace(
    const AvatarCacheWorkspace& workspace) {
  std::shared_ptr<const StfsCanonicalMetadataView> view;
  {
    auto lock = global_critical_region::AcquireDirect();
    if (!canonical_namespace_ ||
        canonical_namespace_->avatar_cache.get() != &workspace) {
      return std::make_error_code(std::errc::operation_canceled);
    }
    view = canonical_namespace_->view;
  }
  std::error_code error;
  auto rollback = PrepareCanonicalMetadataChange(std::move(view), error, nullptr, &workspace);
  if (!rollback || !rollback->TryLock(error)) return error;
  rollback->Apply();
  rollback->ReleaseLocksAfterApply();
  return {};
}

bool HostPathDevice::PreparedCanonicalMetadata::TryLock(
    std::error_code& error, bool* namespace_contended) {
  error.clear();
  if (namespace_contended) *namespace_contended = false;
  if(applied_ || released_ || namespace_lock_.owns_lock() || !device_) {
    error=std::make_error_code(std::errc::operation_not_permitted);return false;
  }
  namespace_lock_=global_critical_region::TryAcquire();
  if (!namespace_lock_.owns_lock()) {
    if (namespace_contended) *namespace_contended = true;
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return false;
  }
  const auto fail=[&](std::errc why){error=std::make_error_code(why);namespace_lock_.unlock();return false;};
  if(device_->namespace_retiring() || device_->root_entry_.get()!=root_ ||
      device_->canonical_namespace_->view!=expected_ || !next_->MatchesMemberSource(*device_->storage_))
    return fail(std::errc::operation_canceled);
  const auto& state = *device_->canonical_namespace_;
  if (aborting_cache_ ? state.avatar_cache != aborting_cache_
                      : state.avatar_cache && !state.avatar_cache->AcceptsSuccessor(*next_)) {
    return fail(std::errc::device_or_resource_busy);
  }
  for (const auto& path : state.avatar_cache_withdrawn) {
    if ((!aborting_cache_ && next_->Find(path)) ||
        root_->ResolvePath(xe::path_to_utf8(path))) {
      return fail(std::errc::state_not_recoverable);
    }
  }
  for(const auto& row:rows_) {
    auto* actual=root_->ResolvePath(xe::path_to_utf8(row.relative));
    if(row.added?actual!=nullptr:actual!=row.entry)return fail(std::errc::state_not_recoverable);
  }
  for(const auto& [parent,count]:additions_)if(parent->children_.capacity()-parent->children_.size()<count)
    return fail(std::errc::device_or_resource_busy);
  const auto& retired = device_->canonical_namespace_->retired;
  if (retired.capacity() - retired.size() < removals_.size()) {
    return fail(std::errc::device_or_resource_busy);
  }
  for (const auto* entry : removals_) {
    if (root_->ResolvePath(entry->path()) != entry || !entry->parent()) {
      return fail(std::errc::state_not_recoverable);
    }
  }
  return true;
}
void HostPathDevice::PreparedCanonicalMetadata::Apply() noexcept {
  if(applied_ || released_ || !namespace_lock_.owns_lock())return;
  old_=std::move(device_->canonical_namespace_->view);device_->canonical_namespace_->view=next_;
  previous_cache_ = std::move(device_->canonical_namespace_->avatar_cache);
  previous_cache_withdrawn_.swap(device_->canonical_namespace_->avatar_cache_withdrawn);
  for (auto* entry : removals_) {
    auto& children = static_cast<HostPathEntry*>(entry->parent_)->children_;
    auto slot = std::find_if(children.begin(), children.end(), [entry](const auto& child) {
      return child.get() == entry;
    });
    auto detached = std::move(*slot);
    children.erase(slot);
    entry->parent_ = nullptr;
    auto& owners = entry->has_open_files() ? device_->canonical_namespace_->retired
                                          : discarded_;
    owners.push_back(std::move(detached));
  }
  for(auto& row:rows_) {
    if(row.added) {
      row.candidate->parent_=row.parent;
      row.parent->children_.push_back(std::move(row.candidate));
    }
    row.entry->ApplyCanonicalInformation(next_,row.information);
  }
  File::Information root_info{};root_info.attributes=kFileAttributeDirectory;
  root_->ApplyCanonicalInformation(next_,root_info);applied_=true;
}

std::unique_ptr<Entry> HostPathDevice::ReleaseClosedCanonicalTree(
    HostPathEntry& entry) {
  auto& retired = canonical_namespace_->retired;
  if (retired.empty()) return {};
  Entry* root = &entry;
  while (root->parent()) root = root->parent();
  const auto wanted = std::find_if(retired.begin(), retired.end(),
      [root](const auto& tree) { return tree.get() == root; });
  if (wanted == retired.end() || root->has_open_files()) {
    return {};
  }
  auto released = std::move(*wanted);
  retired.erase(wanted);
  return released;
}

HostPathDevice::HostPathDevice(
    const std::string_view mount_path, const std::filesystem::path& host_path,
    bool read_only, bool collapse_content_packages, const std::string_view name,
    std::shared_ptr<filesystem::HostStorageRoot> storage,
    std::shared_ptr<const filesystem::HostStorageRoot> geometry,
    ControlRole control_role)
    : Device(mount_path),
      storage_(std::move(storage)),
      geometry_(std::move(geometry)),
      name_(name),
      host_path_(host_path),
      read_only_(read_only),
      collapse_content_packages_(collapse_content_packages),
      control_role_(control_role) {}

HostPathDevice::~HostPathDevice() = default;
HostPathDevice::PreparedSnapshotCache::~PreparedSnapshotCache() = default;
HostPathDevice::SnapshotCacheCommit::~SnapshotCacheCommit() = default;

std::shared_ptr<HostPathDevice::PreparedSnapshotCache>
HostPathDevice::PrepareSnapshotCache(
    std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>>
        tokens,
    std::error_code& error) {
  return PrepareSnapshotCache(std::move(tokens), error,
                              SnapshotCachePreparation::kTryNamespace);
}

std::shared_ptr<HostPathDevice::PreparedSnapshotCache>
HostPathDevice::PrepareSnapshotCache(
    std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>>
        tokens,
    std::error_code& error, SnapshotCachePreparation preparation) {
  error.clear();
  if(namespace_retiring()){
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  if (canonical_mount_ || read_only_ || !storage_ || tokens.empty() ||
      tokens.size() >
          filesystem::HostStorageRoot::kMaximumSnapshotBatchTokens) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  auto result = std::make_shared<PreparedSnapshotCache>();
  result->device =
      std::dynamic_pointer_cast<HostPathDevice>(shared_from_this());
  if (!result->device) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  result->rows.reserve(tokens.size());
  uint64_t total = 0;
  for (auto& token : tokens) {
    if (token &&
        token->bytes().size() >
            filesystem::HostStorageRoot::kMaximumSnapshotBatchBytes - total) {
      error = std::make_error_code(std::errc::file_too_large);
      return {};
    }
    if (token) {
      total += token->bytes().size();
    }
    if (!token || token->root() != storage_ || token->relative().empty() ||
        token->relative().has_parent_path() || token->relative() == "." ||
        token->relative() == "..") {
      error = std::make_error_code(std::errc::invalid_argument);
      return {};
    }
    auto leaf = std::make_unique<HostPathEntry>(
        this, nullptr, xe::path_to_utf8(token->relative()),
        host_path_ / token->relative());
    result->rows.push_back({std::move(token), std::move(leaf)});
  }
  if (preparation == SnapshotCachePreparation::kDeferNamespace) {
    result->deferred_namespace = true;
    return result;
  }
  auto lock = preparation == SnapshotCachePreparation::kWaitForNamespace
                  ? xe::global_critical_region::AcquireDirect()
                  : xe::global_critical_region::TryAcquire();
  if (!lock.owns_lock()) {
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  // Withdrawal publishes under this same namespace lock. The pre-lock fast
  // negative alone cannot prevent retirement racing successful admission.
  if(namespace_retiring()){
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  auto* root = static_cast<HostPathEntry*>(root_entry_.get());
  if (!root) {
    error = std::make_error_code(std::errc::no_such_device);
    return {};
  }
  // Allocation is allowed here, before the common currentness guard. Final
  // admission rechecks capacity in case ordinary namespace work consumed it.
  root->children_.reserve(root->children_.size() + result->rows.size());
  return result;
}
std::unique_ptr<HostPathDevice::SnapshotCacheCommit>
HostPathDevice::TryCommitSnapshotCache(
    std::shared_ptr<PreparedSnapshotCache> prepared,
    std::shared_ptr<const filesystem::HostStorageSnapshotBatch> batch,
    std::error_code& error,SnapshotCacheRefusal* refusal) {
  error.clear();if(refusal)*refusal=SnapshotCacheRefusal::kNone;
  if(namespace_retiring()){
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  if (!prepared || prepared->device.get() != this || !batch ||
      batch->root() != storage_ || read_only_ ||
      prepared->rows.size() != batch->tokens().size()) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  auto result = std::unique_ptr<SnapshotCacheCommit>(new SnapshotCacheCommit);
  result->existing_.resize(prepared->rows.size());
  result->prepared_ = std::move(prepared);
  result->batch_ = std::move(batch);
  result->namespace_lock_ = xe::global_critical_region::TryAcquire();
  if (!result->namespace_lock_.owns_lock()) {
    if(refusal)*refusal=SnapshotCacheRefusal::kNamespaceBusy;
    error = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }
  // Withdrawal publishes under this same namespace lock. The pre-lock fast
  // negative alone cannot prevent retirement racing successful admission.
  if(namespace_retiring()){
    error=std::make_error_code(std::errc::operation_canceled);return {};
  }
  auto* root = static_cast<HostPathEntry*>(root_entry_.get());
  if (!root) {
    error = std::make_error_code(std::errc::no_such_device);
    return {};
  }
  if (result->prepared_->consumed) {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  size_t additions = 0;
  for (size_t i = 0; i != result->prepared_->rows.size(); ++i) {
    const auto& row = result->prepared_->rows[i];
    if (!row.new_leaf || row.token != result->batch_->tokens()[i] ||
        bool(result->batch_->metadata()[i]) != row.token->exists()) {
      error = std::make_error_code(std::errc::invalid_argument);
      return {};
    }
    const auto& name = row.new_leaf->name();
    const auto same_ascii = [](std::string_view a, std::string_view b) {
      if (a.size() != b.size()) {
        return false;
      }
      for (size_t n = 0; n != a.size(); ++n) {
        const auto fold = [](char c) {
          return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c;
        };
        if (fold(a[n]) != fold(b[n])) {
          return false;
        }
      }
      return true;
    };
    Entry* raw = nullptr;
    size_t aliases = 0;
    for (const auto& child : root->children_) {
      if (same_ascii(child->name(), name)) {
        ++aliases;
        raw = child.get();
      }
    }
    auto* existing = dynamic_cast<HostPathEntry*>(raw);
    if ((raw && !existing) || (existing && existing->name() != name)) {
      error = std::make_error_code(std::errc::state_not_recoverable);
      return {};
    }
    if (aliases > 1) {
      error = std::make_error_code(std::errc::state_not_recoverable);
      return {};
    }
    if (existing &&
        ((existing->attributes_ & kFileAttributeDirectory) ||
         existing->has_open_files() || existing->overwritten_.load() ||
         existing->overwrite_handle_ || existing->overwrite_lease_ ||
         existing->reported_size_fixed_)) {
      if(refusal)*refusal=SnapshotCacheRefusal::kActiveEntry;
      error = std::make_error_code(std::errc::device_or_resource_busy);
      return {};
    }
    result->existing_[i] = existing;
    additions += row.token->exists() && !existing && !IsPackageThumbnail(row.token->relative());
    if (row.token->exists() && result->batch_->metadata()[i]->total_size >
                                   SIZE_MAX - bytes_per_sector()) {
      error = std::make_error_code(std::errc::value_too_large);
      return {};
    }
  }
  if (root->children_.capacity() - root->children_.size() < additions) {
    if (!result->prepared_->deferred_namespace) {
      if (refusal) *refusal = SnapshotCacheRefusal::kCapacityChanged;
      error = std::make_error_code(std::errc::device_or_resource_busy);
      return {};
    }
    // All entry and batch checks passed under this namespace lock. Reserve
    // exactly what Apply will insert so Apply itself stays nonfallible.
    try {
      root->children_.reserve(root->children_.size() + additions);
    } catch (const std::bad_alloc&) {
      error = std::make_error_code(std::errc::not_enough_memory);
      return {};
    }
  }
  return result;
}
void HostPathDevice::SnapshotCacheCommit::Apply() noexcept {
  prepared_->device->ApplySnapshotCache(*this);
}
void HostPathDevice::ApplySnapshotCache(SnapshotCacheCommit& commit) noexcept {
  if (commit.applied_) {
    return;
  }
  auto& device = *commit.prepared_->device;
  auto* root = static_cast<HostPathEntry*>(device.root_entry_.get());
  for (size_t i = 0; i != commit.prepared_->rows.size(); ++i) {
    auto& row = commit.prepared_->rows[i];
    auto* entry = commit.existing_[i];
    // The genuine metadata token still participates in EXACT batch equality
    // and validation, but package bookkeeping never becomes a guest leaf.
    if (!row.token->exists() || IsPackageThumbnail(row.token->relative())) {
      if (entry) {
        std::erase_if(root->children_, [entry](const auto& child) {
          return child.get() == entry;
        });
      }
      continue;
    }
    const auto& metadata = *commit.batch_->metadata()[i];
    if (!entry) {
      entry = row.new_leaf.get();
      entry->parent_ = root;
      entry->attributes_ = kFileAttributeNormal;
      entry->create_timestamp_ = metadata.create_timestamp;
      root->children_.push_back(std::move(row.new_leaf));
    }
    entry->size_ = metadata.total_size;
    entry->allocation_size_ =
        xe::round_up(metadata.total_size, device.bytes_per_sector());
    entry->access_timestamp_ = metadata.access_timestamp;
    entry->write_timestamp_ = metadata.write_timestamp;
  }
  commit.prepared_->consumed = true;
  commit.applied_ = true;
}

bool HostPathDevice::Initialize() {
  std::error_code admission_error;
  auto pending_admission = filesystem::HostStorageRoot::AdmitGuestMount(
      std::vector<filesystem::GuestHostBacking>{
          storage_ ? storage_->GuestBacking()
                   : filesystem::GuestHostBacking{host_path_, true}},
      admission_error, nullptr, nullptr,
      is_read_only() && is_selected_media_root());
  if (!pending_admission) {
    return false;
  }
  if (storage_) {
    if (!storage_->Observe().available) {
      return false;
    }
    host_path_ = storage_->path();
    read_only_ = read_only_ || storage_->read_only();
  }
  if (!std::filesystem::exists(host_path_)) {
    if (storage_) {
      return false;
    }
    if (!read_only_) {
      // Create the path.
      std::filesystem::create_directories(host_path_);
    } else {
      XELOGE("Host path does not exist");
      return false;
    }
  }

  std::error_code policy_error;
  if (!storage_) {
    storage_ =
        filesystem::HostStorageRoot::Open(host_path_, read_only_, policy_error);
  }
  if (!storage_) {
    return false;
  }
  // Each mount has its own retirement boundary, even when it names the same
  // directory as the source. Package close cannot retire the source/siblings.
  storage_ = storage_->Subroot({}, read_only_, policy_error);
  if (!storage_) {
    return false;
  }
  if (geometry_) {
    storage_ = storage_->WithDependency(geometry_, policy_error);
    if (!storage_) {
      return false;
    }
  }
  storage_ = storage_->GuestView(policy_error);
  if (!storage_) {
    return false;
  }
  host_path_ = storage_->path();
  read_only_ = storage_->read_only();
  auto root_entry = new HostPathEntry(this, nullptr, "", host_path_);
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);
  if(canonical_mount_) {
    if(!PopulateCanonicalEntries())return false;
  }else PopulateEntry(root_entry);

  return true;
}

void HostPathDevice::Dump(StringBuffer* string_buffer) {
  auto global_lock = global_critical_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

Entry* HostPathDevice::ResolvePath(const std::string_view path) {
  // The filesystem will have stripped our prefix off already, so the path will
  // be in the form:
  // some\PATH.foo
  XELOGFS("HostPathDevice::ResolvePath({})", path);
  return root_entry_->ResolvePath(path);
}

HostPathEntry* HostPathDevice::ResolveCanonicalEntry(std::string_view relative) const {
  if (!canonical_mount_ || !root_entry_) return nullptr;
  auto* entry = dynamic_cast<HostPathEntry*>(root_entry_->ResolvePath(relative));
  return entry && entry->HasCanonicalNamespaceMetadata() ? entry : nullptr;
}

namespace {

bool IsHexComponent(std::string_view name, size_t width) {
  return name.size() == width && std::ranges::all_of(name, [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
           (c >= 'a' && c <= 'f');
  });
}

// This device is rooted at Content. Title IDs and content types are both
// eight hex digits. Only the third level can contain package projections.
bool IsContentTypeDirectory(const Entry& type) {
  const auto* title = type.parent();
  const auto* owner = title ? title->parent() : nullptr;
  const auto* root = owner ? owner->parent() : nullptr;
  return root && !root->parent() && IsHexComponent(owner->name(), 16) &&
         IsHexComponent(title->name(), 8) && IsHexComponent(type.name(), 8);
}

// A single-file content package is a directory holding one payload file. The
// thumbnail is Xenia bookkeeping, not game data, so it is ignored. Returns that
// payload's info so the package can be presented as the file itself.
bool ResolveSinglePackagePayload(const std::filesystem::path& package_dir,
                                 xe::filesystem::FileInfo& out_payload) {
  xe::filesystem::FileInfo* payload = nullptr;
  auto entries = xe::filesystem::ListFiles(package_dir);
  for (auto& entry : entries) {
    if (entry.type == xe::filesystem::FileInfo::Type::kDirectory) {
      return false;
    }
    if (entry.name == kPackageThumbnailFileName) {
      continue;
    }
    if (payload) {
      return false;
    }
    payload = &entry;
  }
  if (!payload) {
    return false;
  }
  out_payload = *payload;
  return true;
}

// Size the 360 STFS container would have for a single-file saved-game package.
// Games that stat the raw content path validate this container size, not the
// raw payload. Mirrors the block layout in stfs_container_device.cc.
uint64_t StfsSingleFileContainerSize(uint64_t payload_size) {
  constexpr uint64_t kBlockSize = 0x1000;
  constexpr uint32_t kBlocksPerHash = 2;    // read-write (CON) packages
  constexpr uint64_t kHeaderSize = 0xA000;  // round_up(0x971A metadata, block)
  constexpr uint32_t kLevel[3] = {0xAA, 0xAA * 0xAA, 0xAA * 0xAA * 0xAA};
  const uint32_t data_blocks =
      uint32_t((payload_size + kBlockSize - 1) / kBlockSize);
  // One file-table block, the data blocks, and one spare, matching containers.
  const uint32_t content_blocks = 1 + data_blocks + 1;
  uint64_t block = content_blocks;
  for (int i = 0; i < 3; i++) {
    block += ((content_blocks + kLevel[i]) / kLevel[i]) * kBlocksPerHash;
    if (content_blocks < kLevel[i]) {
      break;
    }
  }
  return kHeaderSize + block * kBlockSize;
}

uint32_t BytesToUnits(uintmax_t bytes, const Device& device) {
  uintmax_t unit_size = uintmax_t(device.sectors_per_allocation_unit()) *
                        device.bytes_per_sector();
  return uint32_t(std::min<uintmax_t>(bytes / unit_size,
                                      std::numeric_limits<uint32_t>::max()));
}

}  // namespace

filesystem::HostStorageSnapshot HostPathDevice::storage_space() const {
  auto result =
      storage_ ? storage_->Observe() : filesystem::HostStorageSnapshot{};
  if (result.available && geometry_) {
    result = geometry_->Observe();
    result.read_only = read_only_;
    if (result.read_only) {
      result.usable_bytes = 0;
    }
  }
  return result;
}
bool HostPathDevice::has_open_files() const {
  if (has_managed_files()) { return true; }
  return (root_entry_ && root_entry_->has_open_files()) ||
         (storage_ && storage_->open_file_count());
}
bool HostPathDevice::InstallSnapshotReservation(
    std::shared_ptr<filesystem::HostStorageRoot> reserved) {
  if (!weak_from_this().expired() || !storage_ || !reserved ||
      reserved->retiring() || reserved->path() != storage_->path() ||
      !reserved->IsSnapshotReservationOf(*storage_)) { return false; }
  storage_ = std::move(reserved);
  snapshot_reservation_ = true;
  return true;
}
void HostPathDevice::Retire() {
  std::shared_ptr<const StfsCanonicalMetadataView> retired;
  std::shared_ptr<AvatarCacheWorkspace> retired_cache;
  {
    auto held = global_critical_region::AcquireDirect();
    if (canonical_namespace_) {
      retired = std::move(canonical_namespace_->view);
      retired_cache = std::move(canonical_namespace_->avatar_cache);
    }
  }
  if (retired_cache) retired_cache->Cancel();
  if (storage_) {
    storage_->Retire();
    if (snapshot_reservation_ && !has_managed_files()) {
      storage_->ReleaseRetiredSnapshotReservation();
    }
  }
}
void HostPathDevice::OnManagedFileRundown() {
  if (snapshot_reservation_ && storage_ && storage_->retiring()) {
    storage_->ReleaseRetiredSnapshotReservation();
  }
}
uint32_t HostPathDevice::total_allocation_units() const {
  return BytesToUnits(storage_space().capacity_bytes, *this);
}

uint32_t HostPathDevice::available_allocation_units() const {
  return BytesToUnits(storage_space().usable_bytes, *this);
}

std::unique_ptr<HostPathEntry> HostPathDevice::PopulateChild(
    HostPathEntry& parent, const filesystem::FileInfo& child_info,
    bool& descend) {
  descend = false;
  // Xenia bookkeeping, never part of the package the console hands out.
  if (child_info.type == xe::filesystem::FileInfo::Type::kFile &&
      IsPackageThumbnail(child_info.name)) {
    return {};
  }

  // Do not populate private aliases (including symlinked directories) into
  // the cached guest tree. Bytes are guarded again at actual open time.
  if (storage_ && (storage_->has_guest_projection() ||
       filesystem::HostStorageRoot::HasProtectedGuestStorage())) {
    std::error_code error;
    auto visible =
        storage_->OpenFile((parent.host_path() / child_info.name)
                               .lexically_relative(storage_->path()),
                           filesystem::FileAccess::kFileReadData, error);
    if (!visible) {
      return {};
    }
  }

  // The existing managed package policy, when present, supplies only cached
  // namespace metadata. Keep its actual directory leaf as the backing path;
  // native raw opens must reach that exact policy before any disposition.
  // Registry binding happens in real unpublished Device preparation, outside
  // GCRC and before this tree is visible. A closed/unknown managed leaf never
  // falls through to legacy payload substitution or child enumeration.
  if (collapse_content_packages_ &&
      child_info.type == xe::filesystem::FileInfo::Type::kDirectory &&
      IsContentTypeDirectory(parent)) {
    const auto package_dir = parent.host_path() / child_info.name;
    if (const auto managed = ManagedFile(package_dir)) {
      const auto view = managed->NamespaceView(*this);
      auto* projected = HostPathEntry::Create(this, &parent, package_dir, child_info);
      projected->managed_namespace_view_ = view;
      if (view) projected->ApplyManagedNamespaceView();
      return std::unique_ptr<HostPathEntry>(projected);
    }

    // Present legacy single-payload saves at the package path. Stat callers
    // use the container size calculated below.
    xe::filesystem::FileInfo payload;
    if (ResolveSinglePackagePayload(package_dir, payload)) {
      const auto payload_host = package_dir / payload.name;
      if (storage_ &&
          (storage_->has_guest_projection() ||
           filesystem::HostStorageRoot::HasProtectedGuestStorage())) {
        std::error_code error;
        auto visible = storage_->OpenFile(
            payload_host.lexically_relative(storage_->path()),
            filesystem::FileAccess::kFileReadData, error);
        if (!visible) {
          return {};
        }
      }
      const uint64_t container_size =
          StfsSingleFileContainerSize(payload.total_size);
      payload.name = child_info.name;
      auto file_entry =
          HostPathEntry::Create(this, &parent, payload_host, payload);
      // Report the STFS container size, not the raw payload size, and keep it
      // pinned so update() does not reset it to the backing file's size.
      file_entry->size_ = container_size;
      file_entry->allocation_size_ =
          xe::round_up(container_size, bytes_per_sector());
      file_entry->reported_size_fixed_ = true;
      return std::unique_ptr<HostPathEntry>(file_entry);
    }
  }

  descend = child_info.type == filesystem::FileInfo::Type::kDirectory;
  return std::unique_ptr<HostPathEntry>(HostPathEntry::Create(
      this, &parent, parent.host_path() / child_info.name, child_info));
}

X_STATUS HostPathDevice::PublishCreatedPath(
    const std::filesystem::path& relative,
    const std::shared_ptr<ManagedFileService>& raw_policy,
    bool packed_leaf) try {
  if (!storage_ || read_only_ || canonical_mount_ ||
      global_critical_region::is_held_by_current_thread()) {
    return X_STATUS_ACCESS_DENIED;
  }
  // The signed policy has already admitted the exact backing layout. An
  // ordinary read of its leaf would conflict with a retained publish fence.
  std::shared_ptr<const ManagedFileNamespaceView> raw_view;
  std::unique_ptr<filesystem::FileHandle> packed;
  if (raw_policy) {
    if (packed_leaf || !collapse_content_packages_ ||
        raw_policy->namespace_role() != ManagedFileService::NamespaceRole::kRawFolderProjection ||
        raw_policy->backing_path() != host_path_ / relative ||
        !(raw_view = raw_policy->NamespaceView(*this))) {
      return X_STATUS_ACCESS_DENIED;
    }
  } else if (packed_leaf) {
    std::error_code error;
    packed = storage_->OpenFile(relative, filesystem::FileAccess::kFileReadData,
                                error);
    if (!packed) { return HostStorageError(error); }
    const auto info = packed->QueryInfo(error);
    if (!info || error || !info->regular || info->directory) {
      return X_STATUS(0xC0000102);  // STATUS_FILE_CORRUPT_ERROR
    }
  } else {
    std::error_code error;
    if (!storage_->CaptureContentLayout(relative, error)) {
      return HostStorageError(error);
    }
  }

  HostPathEntry detached(this, nullptr, "", host_path_);
  auto* parent = &detached;
  auto physical = host_path_;
  for (const auto& component : relative) {
    physical /= component;
    bool descend = false;
    std::unique_ptr<HostPathEntry> child;
    if (raw_view && physical == raw_policy->backing_path()) {
      if (!IsContentTypeDirectory(*parent)) {
        return X_STATUS_ACCESS_DENIED;
      }
      filesystem::FileInfo info{};
      info.name = component;
      info.type = filesystem::FileInfo::Type::kDirectory;
      child.reset(HostPathEntry::Create(this, parent, physical, info));
      child->managed_namespace_view_ = raw_view;
      child->ApplyManagedNamespaceView();
    } else {
      const auto info = filesystem::GetInfo(physical);
      const auto expected_type = packed_leaf && physical == host_path_ / relative
          ? filesystem::FileInfo::Type::kFile
          : filesystem::FileInfo::Type::kDirectory;
      if (!info || info->type != expected_type) {
        return X_STATUS_OBJECT_PATH_NOT_FOUND;
      }
      child = PopulateChild(*parent, *info, descend);
    }
    if (!child) return X_STATUS_ACCESS_DENIED;
    auto* next = child.get();
    parent->children_.emplace_back(std::move(child));
    parent = next;
    if (physical == host_path_ / relative && descend) PopulateEntry(parent);
  }

  if (raw_policy) {
    const auto& view = parent->managed_namespace_view_;
    if (!view || view != raw_view ||
        raw_policy->backing_path() != physical) {
      return X_STATUS_ACCESS_DENIED;
    }
    // The registry holds a weak row. The new entry keeps the exact raw
    // policy and its metadata alive until this branch leaves the namespace.
    struct RawProjection {
      std::shared_ptr<ManagedFileService> policy;
      std::shared_ptr<const ManagedFileNamespaceView> view;
    };
    auto projection = std::make_shared<RawProjection>(RawProjection{raw_policy, view});
    parent->managed_namespace_view_ = {std::move(projection), view.get()};
  }

  // Release any third-party policy only after dropping namespace ownership.
  std::shared_ptr<ManagedFileService> current_policy;
  std::vector<std::unique_ptr<Entry>> retired_children;
  auto lock = global_critical_region_.Acquire();
  if (!root_entry_ || !storage_ || namespace_retiring() || storage_->retiring()) {
    return X_STATUS(0xC000009D);  // STATUS_DEVICE_NOT_CONNECTED
  }
  if (raw_policy) {
    current_policy = ManagedFile(physical);
    if (current_policy != raw_policy || raw_policy->retiring()) {
      return X_STATUS_ACCESS_DENIED;
    }
  }
  // Walk the existing prefixes while holding their namespace. Attach the
  // first missing branch in one operation. Existing File/Entry holders keep
  // their original mount and entry objects.
  auto* current = static_cast<HostPathEntry*>(root_entry_.get());
  auto* prepared = &detached;
  while (prepared != parent) {
    auto& child = prepared->children_.front();
    auto* projected = static_cast<HostPathEntry*>(child.get());
    auto* existing = current->GetChild(projected->name());
    if (!existing) {
      current->children_.reserve(current->children_.size() + 1);
      projected->parent_ = current;
      current->children_.emplace_back(std::move(child));
      return X_STATUS_SUCCESS;
    }
    auto* host = dynamic_cast<HostPathEntry*>(existing);
    if (!host || host->delete_on_close() ||
        host->host_path() != projected->host_path()) {
      return X_STATUS_OBJECT_NAME_COLLISION;
    }
    if (host->attributes() != projected->attributes() ||
        host->managed_namespace_view_ != projected->managed_namespace_view_) {
      // A verified signed projection can take over this physical folder's
      // own leaf. An already open object in that subtree still has the old
      // namespace shape and must finish before the type switch.
      if (!raw_view || projected != parent || host->managed_namespace_view_ ||
          !(host->attributes() & kFileAttributeDirectory) ||
          (projected->attributes() &
           (kFileAttributeDirectory | kFileAttributeDevice))) {
        return X_STATUS_OBJECT_NAME_COLLISION;
      }
      if (host->has_open_files()) {
        return HostStorageError(
            std::make_error_code(std::errc::device_or_resource_busy));
      }
      host->managed_namespace_view_ =
          std::move(projected->managed_namespace_view_);
      host->ApplyManagedNamespaceView();
      if (host->attributes() & kFileAttributeDirectory) {
        projected->managed_namespace_view_ =
            std::move(host->managed_namespace_view_);
        return X_STATUS_ACCESS_DENIED;
      }
      retired_children.swap(host->children_);
    }
    current = host;
    prepared = projected;
  }
  return X_STATUS_SUCCESS;
} catch (const std::bad_alloc&) {
  return X_STATUS_NO_MEMORY;
}

X_STATUS HostPathDevice::RemoveRetainedFile(
    const std::filesystem::path& relative,
    const std::shared_ptr<const filesystem::HostStorageFileLease>& retained) {
  auto lock = global_critical_region_.Acquire();
  if (!root_entry_ || !storage_ || namespace_retiring() || storage_->retiring()) {
    return X_STATUS(0xC000009D);  // STATUS_DEVICE_NOT_CONNECTED
  }
  auto* entry = dynamic_cast<HostPathEntry*>(ResolvePath(xe::path_to_utf8(relative)));
  if (!entry || !entry->parent() || entry->host_path() != host_path_ / relative) {
    return X_STATUS_OBJECT_NAME_NOT_FOUND;
  }
  if (read_only_ || !entry->allows_namespace_mutation() ||
      ProtectsManagedFile(entry->host_path(), true)) {
    return X_STATUS_ACCESS_DENIED;
  }
  if (entry->has_open_files()) {
    return HostStorageError(std::make_error_code(std::errc::device_or_resource_busy));
  }
  if (const auto error = storage_->RemoveRetainedFile(relative, retained)) {
    return HostStorageError(error);
  }
  auto* parent = static_cast<HostPathEntry*>(entry->parent());
  std::erase_if(parent->children_, [entry](const auto& child) {
    return entry == child.get();
  });
  parent->Touch();
  return X_STATUS_SUCCESS;
}

void HostPathDevice::PopulateEntry(HostPathEntry* parent_entry) {
  std::vector<std::filesystem::path> ancestors;
  PopulateEntry(parent_entry, ancestors);
}

void HostPathDevice::PopulateEntry(
    HostPathEntry* parent_entry,
    std::vector<std::filesystem::path>& ancestors) {
  std::error_code ec;
  auto canonical_self =
      std::filesystem::canonical(parent_entry->host_path(), ec);
  if (!ec) {
    for (const auto& seen : ancestors) {
      if (seen == canonical_self) {
        XELOGW(
            "HostPathDevice: {} is already on the path being walked; not "
            "following it again",
            xe::strip_pii(xe::path_to_utf8(parent_entry->host_path())));
        return;
      }
    }
    ancestors.push_back(canonical_self);
  }

  for (const auto& info : filesystem::ListFiles(parent_entry->host_path())) {
    bool descend = false;
    auto child = PopulateChild(*parent_entry, info, descend);
    if (!child) continue;
    if (descend) PopulateEntry(child.get(), ancestors);
    parent_entry->children_.push_back(std::move(child));
  }

  if (!ec) {
    ancestors.pop_back();
  }
}

}  // namespace vfs
}  // namespace xe
