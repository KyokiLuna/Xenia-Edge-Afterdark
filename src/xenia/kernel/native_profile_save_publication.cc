/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_profile_save_publication.h"
#include <algorithm>
#include <cstdio>
#include <set>
#include "xenia/base/string.h"
#include "xenia/base/byte_order.h"
#include <new>
#include <utility>
#include "xenia/base/mutex.h"
#include "xenia/kernel/native_profile_save_serialization.h"
#include "xenia/kernel/native_profile_save_gpd_stage.h"
#include "xenia/kernel/native_profile_save_picture_stage.h"
#include "xenia/kernel/native_profile_gpd_read_view.h"
#include "xenia/kernel/xam/xdbf/gpd_snapshot.h"
#include "xenia/vfs/folder_content_package.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/kernel/xam/native_folder_content.h"
#include "xenia/vfs/host_storage_errors.h"
namespace xe::kernel {
namespace {
std::error_code Error(std::errc value) { return std::make_error_code(value); }
template<class T>
bool SameOwner(const std::shared_ptr<T>& a,const std::shared_ptr<T>& b) noexcept {
  return a==b && !a.owner_before(b) && !b.owner_before(a);
}
}
struct NativeProfileSavePublication::WorkingEpoch {
  NativeFlushPoint point=NativeFlushPoint::kFinal;
  std::shared_ptr<const NativeProfileGpdFlushedCheckpoint> gpd;
  std::map<filesystem::ProfileArtifactKind,
      std::shared_ptr<const NativeProfilePictureCheckpoint>> pictures;
  std::unique_ptr<xam::FreshProfileConEpoch::Pending> map;
  std::shared_ptr<const filesystem::ContentMutationOwner::CanonicalProfileMapChange> header_change;
  std::vector<uint8_t> actual_native_header;
  std::shared_ptr<const std::vector<uint8_t>> header_bytes;
  // This exact epoch completed its model commit with a durable Done receipt.
  // A later namespace refusal leaves only cache preparation to resume.
  bool durable_commit_observed = false;
  // Created successor artifacts remain owned even if a later physical/cache
  // admission refuses. A destructor is never a successful abort or recovery.
  std::unique_ptr<filesystem::ProfilePublicationIntentStore::PreparedContinuation> storage;
};
std::shared_ptr<NativeProfileSavePublication::CanonicalControlSession>
NativeProfileSavePublication::BeginCanonicalControlOnOriginalIo(X_STATUS& status,CanonicalControlRole role) {
  const bool native_header=role==CanonicalControlRole::kHeaderWrite;
  status=X_STATUS_NOT_SUPPORTED;
  if(global_critical_region::is_held_by_current_thread()) {
    status=X_STATUS_INVALID_DEVICE_REQUEST;return {};
  }
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()){status=vfs::HostStorageError(Error(std::errc::device_or_resource_busy));return {};}
  std::error_code error;
  if(!parent_operation_ || !header_issuer_ || !joined_artifacts_ || !joined_artifacts_->header() ||
      !header_issuer_->actual_backing_file || !header_issuer_->actual_package ||
      canceled_ || sealed_ || committed_ || transaction_ ||
      (system_issuer_ && system_issuer_->avatar_cache_request && native_header &&
       !working_epoch_) ||
      (!native_header && working_epoch_) || !CurrentForStage(error)) {
    if(error)status=vfs::HostStorageError(error);return {};
  }
  if(!canonical_live_ && (error=EnsureCanonicalLiveWithSerialHeld())) {
    status=vfs::HostStorageError(error);return {};
  }
  if(canonical_live_->header_before()!=joined_artifacts_->header()->expected() ||
      !canonical_live_->facts().proof)return {};
  // This owner has the genuine native raw XFile/Header and selected parent.
  // Bind the console's bracket to THIS already-authenticated canonical map.
  // Neither a cold descriptor nor logical serialization alone issues it.
  return native_header?
      header_issuer_->actual_package->BeginCanonicalHeaderControls(joined_artifacts_->header(),
          canonical_live_->header_before(),canonical_live_->facts().proof,status):
      header_issuer_->actual_package->BeginCanonicalControls(joined_artifacts_->header(),
          canonical_live_->header_before(),canonical_live_->facts().proof,status);
}
X_STATUS NativeProfileSavePublication::AllocateCanonicalControlOnOriginalIo(
    const std::shared_ptr<CanonicalControlSession>& session,NativeFlushPoint point,
    std::shared_ptr<const NativeProfileGpdCheckpoint> native_gpd,
    const std::shared_ptr<vfs::HostPathDevice>& member) {
  {
    std::unique_lock serial(mutex_,std::try_to_lock);
    if(!serial.owns_lock())return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
    if(!session || !session->allocation_bracket_ || !joined_artifacts_ || !header_issuer_ ||
        session->backend_.lock()!=header_issuer_->actual_package ||
        session->header_.lock()!=joined_artifacts_->header())return X_STATUS_ACCESS_DENIED;
  }
  if(const auto error=PrepareWorkingEpochAtOriginalAllocation(point,std::move(native_gpd),member))
    return vfs::HostStorageError(error);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
  if(!session || !working_epoch_ || !working_epoch_->map || !working_epoch_->map->facts().proof ||
      !canonical_live_ || !header_issuer_ || !header_issuer_->actual_package || !joined_artifacts_)
    return X_STATUS_NOT_SUPPORTED;
  // Actual owned before bytes/FAT and real mutable stage Flush revisions have
  // produced this Pending map. Its source-bound backend now installs the
  // allocation candidate. Signed Header/PIS/cache durability remains later.
  return header_issuer_->actual_package->AllocateCanonicalControls(session,joined_artifacts_->header(),
      canonical_live_->header_before(),working_epoch_->map->facts().proof);
}
X_STATUS NativeProfileSavePublication::AssociateCanonicalControlOnOriginalIo(
    const std::shared_ptr<CanonicalControlSession>& session,std::span<const uint8_t> descriptor,
    std::span<const uint8_t> actual_native_header) {
  if(const auto error=BindWorkingSignedHeaderAtActualNativeCut(actual_native_header))
    return vfs::HostStorageError(error);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
  if(!header_issuer_ || !header_issuer_->actual_package || !joined_artifacts_)
    return X_STATUS_NOT_SUPPORTED;
  return header_issuer_->actual_package->AssociateCanonicalHeader(session,joined_artifacts_->header(),
      descriptor,actual_native_header);
}
X_STATUS NativeProfileSavePublication::EndCanonicalControlOnOriginalIo(
    const std::shared_ptr<CanonicalControlSession>& session,CanonicalControlRole role) {
  // An intermediate Apply changes header_issuer_, but the authentic bracket
  // belongs to its ORIGINAL raw File. The caller retains that File; use its
  // source-issued backend identity rather than selecting a new File by path.
  const auto backend=session?session->backend_.lock():nullptr;
  if(!backend)return X_STATUS_INVALID_HANDLE;
  return role==CanonicalControlRole::kHeaderWrite?
      backend->EndCanonicalHeaderControls(session):backend->EndCanonicalControls(session);
}
std::error_code NativeProfileSavePublication::PrepareWorkingEpochAtOriginalAllocation(
    NativeFlushPoint point,std::shared_ptr<const NativeProfileGpdCheckpoint> native_gpd,
    const std::shared_ptr<vfs::HostPathDevice>& member) {
  if(global_critical_region::is_held_by_current_thread())return Error(std::errc::operation_would_block);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  std::error_code error;
  if(!parent_operation_ || !system_issuer_ || !joined_artifacts_ ||
      !joined_artifacts_->header() || !header_issuer_ ||
      joined_artifact_error_ || canceled_ || sealed_ || committed_ || transaction_ ||
      working_epoch_ || data_byte_use_open_.load(std::memory_order_acquire))
    return joined_artifact_error_?joined_artifact_error_:Error(std::errc::operation_not_permitted);
  if(!CurrentForStage(error))return error;
  if(!canonical_live_ && (error=EnsureCanonicalLiveWithSerialHeld()))return error;
  const auto expected_cache = avatar_cache_ ? avatar_cache_->lock() : nullptr;
  if ((avatar_cache_ || system_issuer_->avatar_cache_request) &&
      (!expected_cache || point != NativeFlushPoint::kFinal))
    return Error(std::errc::operation_canceled);
  const bool before_keys=point==NativeFlushPoint::kPreKeyThumbnail;
  const bool native_skipped_gpd=system_issuer_->gpd_mode==SystemGpdMode::kNativeUnchangedNoWrite;
  if(native_skipped_gpd && !before_keys && point!=NativeFlushPoint::kFinal)
    return Error(std::errc::operation_not_permitted);
  if(before_keys || native_skipped_gpd) {
    if(native_gpd || !stages_.empty() || system_file_input_.load(std::memory_order_acquire))
      return Error(std::errc::operation_not_permitted);
  } else if(!native_gpd || native_gpd->kind_!=NativeProfileGpdCheckpoint::Kind::kStagedWrite ||
      stages_.size()!=1 || !stages_.contains(system_issuer_->title) ||
      native_gpd->stage_.lock()!=stages_.at(system_issuer_->title)) {
    return Error(std::errc::operation_not_permitted);
  }
  try {
    auto epoch=std::make_shared<WorkingEpoch>();epoch->point=point;
    std::vector<xam::FreshProfileConEpoch::Overlay> overlays;
    if(native_gpd) {
      const auto stage=stages_.at(system_issuer_->title);
      // This is the actual retained-stage Flush on the original Control2 IO
      // carrier. No fake NtFlushFile call or native DB/table completion is made.
      if(const auto flushed=stage->Flush())return flushed;
      epoch->gpd=stage->CaptureFlushedCheckpoint(native_gpd,error);
      if(!epoch->gpd)return error;
      const auto& checkpoint=*epoch->gpd;
      overlays.push_back({checkpoint.before_,
          std::shared_ptr<const std::vector<uint8_t>>(epoch->gpd,&checkpoint.bytes_->bytes_),
          {},checkpoint.metadata_.write_timestamp,checkpoint.write_time_changed_});
    }
    using Kind=filesystem::ProfileArtifactKind;
    for(const auto kind:system_issuer_->required_artifacts) {
      if(kind==Kind::kPackageHeader)continue;
      const auto found=picture_stages_.find(kind);
      if(found==picture_stages_.end() || !found->second)
        return Error(std::errc::operation_not_supported);
      const auto stage=found->second;
      if(const auto flushed=stage->Flush())return flushed;
      auto checkpoint=stage->CaptureWriteCheckpoint(error);if(!checkpoint)return error;
      // A once-issued first creation remains a historical stage fact. Only
      // an actually absent before token needs it for THIS native map epoch.
      const auto creation=checkpoint->before_->exists()?std::optional<uint64_t>{}:
          checkpoint->new_creation_filetime_;
      overlays.push_back({checkpoint->before_,
          std::shared_ptr<const std::vector<uint8_t>>(checkpoint,&checkpoint->bytes_),
          creation,checkpoint->metadata_.write_timestamp,true});
      if(!epoch->pictures.emplace(kind,std::move(checkpoint)).second)
        return Error(std::errc::invalid_argument);
    }
    if(epoch->pictures.size()!=picture_stages_.size())
      return Error(std::errc::operation_not_supported);
    epoch->map=xam::FreshProfileConEpoch::PrepareMemberAllocation(*canonical_live_,member,
        std::move(overlays),point==NativeFlushPoint::kFinal,error,expected_cache);
    if(!epoch->map)return error;
    working_epoch_=std::move(epoch);return {};
  } catch(const std::bad_alloc&) {return Error(std::errc::not_enough_memory);}
}
std::optional<NativeProfileSavePublication::WorkingDescriptor>
NativeProfileSavePublication::CaptureWorkingDescriptorAtOriginalAllocation(std::error_code& error) {
  error.clear();std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
  if(!working_epoch_ || !working_epoch_->map || canceled_ || sealed_ || transaction_ ||
      data_byte_use_open_.load(std::memory_order_acquire)) {
    error=Error(std::errc::operation_not_permitted);return {};
  }
  if(!CurrentForStage(error))return {};
  return WorkingDescriptor{working_epoch_->map->facts().logical->descriptor(),
      working_epoch_->map->descriptor_unchanged()};
}
std::error_code NativeProfileSavePublication::BindWorkingSignedHeaderAtActualNativeCut(
    std::span<const uint8_t> actual_native_header) {
  if(global_critical_region::is_held_by_current_thread())return Error(std::errc::operation_would_block);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if(!working_epoch_ || !working_epoch_->map || canceled_ || sealed_ || transaction_)
    return Error(std::errc::operation_not_permitted);
  std::error_code error;if(!CurrentForStage(error))return error;
  // The real native signer/WriteFile/status/count owner supplies this prefix.
  // This consumer verifies the exact signed root/allowed native delta; it
  // neither signs on the host nor infers a signer from its absent second call.
  auto bound=working_epoch_->map->BindSignedHeader(actual_native_header,error);
  if(!bound)return error;
  working_epoch_->actual_native_header.assign(actual_native_header.begin(),actual_native_header.end());
  working_epoch_->header_change=std::move(bound);return {};
}
std::error_code NativeProfileSavePublication::SealWorkingEpochPlanAtOriginalCheckpoint() {
  if(global_critical_region::is_held_by_current_thread())return Error(std::errc::operation_would_block);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if(!working_epoch_ || !working_epoch_->map || !working_epoch_->header_change ||
      !system_issuer_ || !joined_artifacts_ || !joined_artifacts_->header() ||
      canceled_ || sealed_ || transaction_ ||
      data_byte_use_open_.load(std::memory_order_acquire))
    return Error(std::errc::operation_not_permitted);
  std::error_code error;if(!CurrentForStage(error))return error;
  if(working_epoch_->point==NativeFlushPoint::kFinal) {
    if(working_epoch_->gpd) {
      const auto stage=working_epoch_->gpd->stage_.lock();
      if(!stage)return Error(std::errc::operation_canceled);
      if(const auto sealed=stage->SealFlushedForActualFinalEpoch(working_epoch_->gpd))return sealed;
    }
    for(const auto& [kind,checkpoint]:working_epoch_->pictures) {
      const auto stage=checkpoint->stage_.lock();
      if(!stage || stage->kind_!=kind)return Error(std::errc::operation_canceled);
      if(const auto sealed=stage->SealFlushedForActualFinalEpoch(checkpoint))return sealed;
    }
  }
  auto header_bytes=joined_artifacts_->header()->SealCanonicalMap(working_epoch_->header_change,error);
  if(!header_bytes)return error;
  working_epoch_->header_bytes=header_bytes;
  const auto baseline=pending_->BuildPlan(error);if(!baseline)return error;
  auto native=std::make_shared<xam::ProfileGpdModelPlan>(*baseline);
  const auto found=native->files.find(system_issuer_->title);
  if(found==native->files.end() || !found->second.before.readable())
    return Error(std::errc::operation_not_supported);
  auto& file=found->second;
  if(working_epoch_->gpd) {
    const auto& checkpoint=*working_epoch_->gpd;
    if(checkpoint.before_!=file.before.token)return Error(std::errc::operation_canceled);
    error=save_detail::ValidateNativeGpdSerialization(checkpoint.bytes(),checkpoint.bytes(),checkpoint.native_index());
    if(error)return error;
    const auto before=file.before.token->bytes();const auto& output=checkpoint.bytes();
    const bool same=before.size()==output.size() && std::equal(before.begin(),before.end(),output.begin());
    file.action=same?xam::ProfileGpdFileAction::kUnchanged:xam::ProfileGpdFileAction::kReplace;
    file.intended=same?std::vector<uint8_t>{}:output;
  } else {
    if(working_epoch_->point!=NativeFlushPoint::kPreKeyThumbnail &&
        system_issuer_->gpd_mode!=SystemGpdMode::kNativeUnchangedNoWrite)
      return Error(std::errc::operation_not_permitted);
    file.action=xam::ProfileGpdFileAction::kUnchanged;file.intended.clear();
  }
  native->pictures.clear();
  for(const auto& [kind,checkpoint]:working_epoch_->pictures) {
    const auto old=checkpoint->before_->bytes();const auto output=checkpoint->bytes();
    const bool same=checkpoint->before_->exists() && old.size()==output.size() &&
        std::equal(old.begin(),old.end(),output.begin());
    native->pictures.push_back({kind,0,!checkpoint->before_->exists()?
        filesystem::ProfileArtifactAction::kCreate:same?
        filesystem::ProfileArtifactAction::kObserve:filesystem::ProfileArtifactAction::kReplace,
        same?std::vector<uint8_t>{}:std::vector<uint8_t>(output.begin(),output.end())});
  }
  const auto before=joined_artifacts_->header()->expected()->bytes();
  const bool same=before.size()==header_bytes->size() &&
      std::equal(before.begin(),before.end(),header_bytes->begin());
  native->package_header=filesystem::ProfileArtifactMutation{
      filesystem::ProfileArtifactKind::kPackageHeader,0,same?
      filesystem::ProfileArtifactAction::kObserve:filesystem::ProfileArtifactAction::kReplace,
      same?std::vector<uint8_t>{}:*header_bytes};
  native->native_artifacts=joined_artifacts_;native->two_existing_replacements=false;
  error=Source()->writer().model->AdoptNativePlan(pending_,shared_from_this(),std::move(native));
  if(!error)sealed_=true;
  return error;
}
std::shared_ptr<NativeProfileSavePublication> NativeProfileSavePublication::Prepare(
    std::shared_ptr<xam::ProfileRosterNativeWriter> source,
    xam::ProfileGpdMutation command, std::error_code& error) {
  error.clear();
  using Kind = xam::ProfileGpdMutationKind;
  if (!source || (command.kind != Kind::kUpsertImage &&
      command.kind != Kind::kDeleteImage && command.kind != Kind::kSetPictures)) {
    error = Error(std::errc::invalid_argument); return {};
  }
  if (!source->Current(error)) { return {}; }
  auto owner = std::shared_ptr<NativeProfileSavePublication>(new NativeProfileSavePublication);
  owner->source_ = std::move(source);
  bool retry = false;
  const auto& writer = owner->Source()->writer();
  owner->pending_ = writer.model->BeginNative(std::move(command), retry, error,
                                             owner->Source()->origin().stamp, owner);
  if (!owner->pending_) { return {}; }
  return owner;
}
bool NativeProfileSavePublication::CheckSystemOperation(const SystemFileIssuer& issuer,std::error_code& error) {
  error.clear();
  if(!issuer.source || !issuer.NativeUseCurrent() ||
      !issuer.domain || !issuer.root_generation || !issuer.invocation || !issuer.title ||
      (issuer.gpd_mode!=SystemGpdMode::kNativeWriteRequired && issuer.gpd_mode!=SystemGpdMode::kNativeUnchangedNoWrite) ||
      issuer.required_artifacts.size()>7 || (!issuer.required_artifacts.empty() && issuer.title!=0xFFFE07D1)) {
    error=Error(std::errc::invalid_argument);return false;
  }
  if (issuer.avatar_cache_request &&
      (issuer.gpd_mode != SystemGpdMode::kNativeUnchangedNoWrite ||
       issuer.actual_before_file || issuer.requested_device ||
       issuer.title != 0xFFFE07D1 || issuer.required_artifacts.size() != 1 ||
       issuer.required_artifacts.front() != filesystem::ProfileArtifactKind::kPackageHeader)) {
    error = Error(std::errc::invalid_argument);
    return false;
  }
  if(!issuer.source->Current(error))return false;
  std::set<uint64_t> kinds;
  for(const auto kind:issuer.required_artifacts) {
    const auto value=uint64_t(kind);
    if(value<uint64_t(filesystem::ProfileArtifactKind::kPublic64) ||
        value>uint64_t(filesystem::ProfileArtifactKind::kPackageHeader) || !kinds.insert(value).second) {
      error=Error(std::errc::invalid_argument);return false;
    }
  }
  return true;
}
bool NativeProfileSavePublication::FinishSystemPreparation(
    const std::shared_ptr<NativeProfileSavePublication>& owner,std::error_code& error) {
  if(!owner || !owner->system_issuer_ || !owner->Source()) {
    error=Error(std::errc::invalid_argument);return false;
  }
  const auto& issuer=*owner->system_issuer_;const auto& writer=owner->Source()->writer();
  if(!writer.model || !writer.owner || !writer.recovery || !writer.metadata ||
      !writer.model->storage() || !writer.owner->managed_identity()) {
    error=Error(std::errc::no_such_device);return false;
  }
  const auto loads=writer.model->CaptureLoads(error);if(!loads)return false;
  auto baseline=std::make_shared<xam::ProfileGpdModelPlan>();
  for(const auto& [title,load]:*loads) {
    if(!load.token){error=Error(std::errc::bad_message);return false;}
    xam::ProfileGpdPlannedFile member;member.before=load;baseline->files.emplace(title,std::move(member));
  }
  const auto actual=baseline->files.find(issuer.title);
  if(actual==baseline->files.end() || !actual->second.before.readable()) {
    error=Error(std::errc::operation_not_supported);return false;
  }
  // Baseline is the actual original raw tuple, never a HOST kFlush rewrite.
  // Every retained binding/control block is installed before native pending.
  xam::ProfileGpdMutation command;command.kind=xam::ProfileGpdMutationKind::kFlush;
  command.title_id=issuer.title;command.request_id=writer.model->AllocateRequestId(error);
  if(error)return false;
  bool retry=false;owner->pending_=writer.model->BeginNative(std::move(command),retry,error,
      owner->Source()->origin().stamp,owner,std::move(baseline));
  return bool(owner->pending_);
}
std::shared_ptr<NativeProfileSavePublication> NativeProfileSavePublication::PrepareSystemFile(
    SystemFileIssuer issuer,std::error_code& error) {
  if(!CheckSystemOperation(issuer,error))return {};
  if(issuer.gpd_mode!=SystemGpdMode::kNativeWriteRequired || !issuer.actual_before_file || !issuer.requested_device) {
    error=Error(std::errc::invalid_argument);return {};
  }
  if(issuer.actual_before_file->retired_.load(std::memory_order_acquire)) {
    error=Error(std::errc::operation_canceled);return {};
  }
  const auto& writer=issuer.source->writer();const auto& read=issuer.actual_before_file->read_;
  if(!writer.model || read.origin.owner.lock()!=writer.model || read.origin.storage!=writer.model->storage() ||
      !writer.model->IsCurrent(read.origin) || !issuer.actual_before_file->token_ || !issuer.actual_before_file->token_->exists()) {
    error=Error(std::errc::operation_canceled);return {};
  }
  char expected[13];std::snprintf(expected,sizeof(expected),"%08X.gpd",issuer.title);
  const auto& token=issuer.actual_before_file->token_;
  if(token->root()!=read.origin.storage->view() || token->relative().has_parent_path() ||
      !token->ascii_folded_leaf() || !xe::utf8::equal_case(token->relative().generic_string(),expected)) {
    error=Error(std::errc::invalid_argument);return {};
  }
  auto input=std::make_shared<const SystemGpdFileInput>(SystemGpdFileInput{issuer.actual_before_file,issuer.requested_device});
  auto owner=std::shared_ptr<NativeProfileSavePublication>(new NativeProfileSavePublication);
  owner->source_=issuer.source;owner->system_issuer_=std::move(issuer);
  owner->system_file_input_.store(std::move(input),std::memory_order_release);
  return FinishSystemPreparation(owner,error)?owner:nullptr;
}
std::shared_ptr<NativeProfileSavePublication> NativeProfileSavePublication::PrepareSystemParentOperation(
    SystemFileIssuer issuer,std::error_code& error) {
  if(!CheckSystemOperation(issuer,error))return {};
  if(issuer.actual_before_file || issuer.requested_device || issuer.title!=0xFFFE07D1 ||
      std::find(issuer.required_artifacts.begin(),issuer.required_artifacts.end(),
          filesystem::ProfileArtifactKind::kPackageHeader)==issuer.required_artifacts.end()) {
    error=Error(std::errc::invalid_argument);return {};
  }
  issuer.defer_until_whole_checkpoint=true;
  auto owner=std::shared_ptr<NativeProfileSavePublication>(new NativeProfileSavePublication);
  owner->source_=issuer.source;owner->system_issuer_=std::move(issuer);owner->parent_operation_=true;
  return FinishSystemPreparation(owner,error)?owner:nullptr;
}
std::shared_ptr<NativeProfileSavePublication>
NativeProfileSavePublication::PrepareAvatarCacheOperation(
    std::shared_ptr<xam::ProfileRosterNativeWriter> source,
    std::shared_ptr<const std::atomic<bool>> current_request, uint64_t domain,
    uint64_t root_generation, uint64_t invocation, std::error_code& error) {
  SystemFileIssuer issuer;
  issuer.source = std::move(source);
  issuer.avatar_cache_request = std::move(current_request);
  issuer.domain = domain;
  issuer.root_generation = root_generation;
  issuer.invocation = invocation;
  issuer.title = 0xFFFE07D1;
  issuer.gpd_mode = SystemGpdMode::kNativeUnchangedNoWrite;
  issuer.required_artifacts = {filesystem::ProfileArtifactKind::kPackageHeader};
  return PrepareSystemParentOperation(std::move(issuer), error);
}
std::error_code NativeProfileSavePublication::PrepareParentArtifactsAtOriginalIo() {
  if(global_critical_region::is_held_by_current_thread())return Error(std::errc::operation_would_block);
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  return PrepareParentArtifactsWithSerialHeld();
}
std::error_code NativeProfileSavePublication::PrepareParentArtifactsWithSerialHeld() {
  if(!parent_operation_ || !system_issuer_ || canceled_ || sealed_ || transaction_)
    return Error(std::errc::operation_not_permitted);
  std::error_code error;if(!CurrentForStage(error))return error;
  if(parent_admission_attempted_)return joined_artifacts_ && !joined_artifact_error_ ?
      std::error_code{}:joined_artifact_error_?joined_artifact_error_:Error(std::errc::operation_canceled);
  if(!stages_.empty() || !picture_stages_.empty())return Error(std::errc::operation_not_permitted);
  const auto storage=Source()->writer().model->storage();
  if(!storage || !storage->device())return Error(std::errc::no_such_device);
  // This is a lookup of the existing CM-issued policy, followed by exact
  // source/profile/physical identity checks. The pathname grants NO authority.
  auto policy=std::dynamic_pointer_cast<xam::NativeFolderContent>(
      storage->device()->ManagedFile(storage->view()->path()));
  if(!policy)return Error(std::errc::operation_not_supported);
  auto before=policy->CaptureForParentAdmission(*storage,error);if(!before)return error;
  // The real parent can skip C628/NtFlush when its descriptor is unchanged.
  // Reserve the SAME model/cache milestone BEFORE the Header factory's first
  // physical effect. A transient model try-lock refusal consumes no admission
  // and can be retried by the original caller without orphaning a stage.
  if(const auto cache=RequireActualCacheCheckpoint())return cache;
  parent_header_policy_=std::move(policy);header_before_at_io_=before;
  // Mark before the factory's first physical effect. An uncertain factory
  // result is retained and cannot be retried as a fresh before tuple.
  parent_admission_attempted_=true;
  const auto header=AcquireHeaderWithSerialHeld(std::move(before),error);
  // Shape dispatch only, never authority. Existing staged/unknown-native-map
  // paths keep their truthful old behavior; actual Control2 still MUST obtain
  // authenticated canonical Live (or a separate real native-map importer).
  if(header && !error &&
      xam::FreshProfileConEpoch::HasCanonicalMapMarker(header->expected()->bytes()))
    error=EnsureCanonicalLiveWithSerialHeld();
  if(error)joined_artifact_error_=error;
  return header && !error?std::error_code{}:error?error:Error(std::errc::io_error);
}
std::error_code NativeProfileSavePublication::EnsureCanonicalLiveWithSerialHeld() {
  if(canonical_live_)return {};
  if(!parent_operation_ || !parent_header_policy_ || !joined_artifacts_ ||
      !joined_artifacts_->header() || !joined_artifacts_->members())
    return Error(std::errc::operation_not_supported);
  const auto& policy=*parent_header_policy_;
  xam::FreshProfileConEpoch::Source source{policy.source_.managed,
      joined_artifacts_->members(),policy.package_};
  std::error_code error;
  const auto reusable_metadata =
      system_issuer_->avatar_cache_request
          ? policy.metadata_.load(std::memory_order_acquire)
          : nullptr;
  canonical_live_=xam::FreshProfileConEpoch::BindCurrent(std::move(source),joined_artifacts_,
      policy.source_.certificate,error,reusable_metadata);
  return canonical_live_?std::error_code{}:error?error:Error(std::errc::operation_not_supported);
}
std::pair<std::shared_ptr<xam::NativeFolderContent>,std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>>
NativeProfileSavePublication::CaptureParentHeaderRead(std::error_code& error) {
  error.clear();std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
  if(!parent_operation_ || !parent_admission_attempted_ || !joined_artifacts_ ||
      !joined_artifacts_->header() || joined_artifact_error_ || !parent_header_policy_ || canceled_ ||
      !CurrentForStage(error)) {
    if(!error)error=joined_artifact_error_?joined_artifact_error_:Error(std::errc::operation_canceled);return {};
  }
  return {parent_header_policy_,joined_artifacts_->header()};
}
std::shared_ptr<const vfs::ManagedFileOpenAuthority>
NativeProfileSavePublication::IssueParentHeaderReadForActualOpen(std::shared_ptr<vfs::Device> device,
    std::string path,std::shared_ptr<void> duty,std::error_code& error) {
  const auto [policy,issued]=CaptureParentHeaderRead(error);
  return policy && issued ? policy->IssueParentReadForActualOpen(
      issued,std::move(device),std::move(path),std::move(duty),error):nullptr;
}
std::shared_ptr<const vfs::ManagedFileOpenAuthority>
NativeProfileSavePublication::IssueAvatarCacheReadOnOriginalIo(std::shared_ptr<vfs::Device> device,
    std::string path, std::shared_ptr<void> duty, std::error_code& error) {
  if (global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::operation_would_block);
    return {};
  }
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  if (!system_issuer_ || avatar_cache_ || header_issuer_ || working_epoch_ ||
      canceled_ || sealed_ || transaction_) {
    error = Error(std::errc::operation_not_permitted);
    return {};
  }

  // A stock F3 request reserves the profile before issuing the original raw
  // open. Keep that reservation and issuance under one owner so a refused
  // File authority cannot leave a pending profile behind a successful retry.
  const auto refuse = [&]() -> std::shared_ptr<const vfs::ManagedFileOpenAuthority> {
    if (system_issuer_->avatar_cache_request) {
      if (const auto cleanup = CancelUnissuedAvatarCacheWithSerialHeld()) {
        error = cleanup;
      }
    }
    return {};
  };
  try {
    error = PrepareParentArtifactsWithSerialHeld();
    if (error) return refuse();
    if (!CurrentForDataStage(error)) return refuse();
    if (!canonical_live_) {
      error = Error(std::errc::operation_not_supported);
      return refuse();
    }
    auto cache = std::shared_ptr(xam::FreshProfileConEpoch::BeginAvatarCache(*canonical_live_, error));
    if (!cache) return refuse();
    auto authority = parent_header_policy_->IssueParentReadForActualOpen(
        joined_artifacts_->header(), std::move(device), std::move(path),
        std::move(duty), error, cache);
    if (!authority) return refuse();
    avatar_cache_ = cache;
    return authority;
  } catch (const std::bad_alloc&) {
    error = Error(std::errc::not_enough_memory);
    return refuse();
  }
}

std::error_code NativeProfileSavePublication::AttachAvatarCacheOnOriginalIo(
    const std::shared_ptr<vfs::HostPathDevice>& member) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_would_block);
  }
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) return Error(std::errc::device_or_resource_busy);
  if (!member || !system_issuer_ || !system_issuer_->avatar_cache_request ||
      avatar_cache_ || header_issuer_ || working_epoch_ || canceled_ ||
      sealed_ || transaction_) {
    return Error(std::errc::operation_not_permitted);
  }
  const auto refuse = [&](std::error_code reason) {
    const auto cleanup = CancelUnissuedAvatarCacheWithSerialHeld();
    return cleanup ? cleanup : reason;
  };
  try {
    if (const auto error = PrepareParentArtifactsWithSerialHeld()) return refuse(error);
    std::error_code error;
    if (!CurrentForDataStage(error)) return refuse(error);
    if (!canonical_live_) return refuse(Error(std::errc::operation_not_supported));
    auto workspace = std::shared_ptr(
        xam::FreshProfileConEpoch::BeginAvatarCache(*canonical_live_, error));
    if (!workspace) return refuse(error);
    {
      auto held = global_critical_region::AcquireDirect();
      if (member->CanAttachAvatarCacheWorkspace(*canonical_live_->metadata_view())) {
        avatar_cache_ = workspace;
        member->PublishAvatarCacheWorkspace(std::move(workspace));
        return {};
      }
    }
    return refuse(Error(std::errc::permission_denied));
  } catch (const std::bad_alloc&) {
    return refuse(Error(std::errc::not_enough_memory));
  }
}

std::error_code NativeProfileSavePublication::CancelReusedAvatarCacheOnOriginalIo(
    vfs::HostPathDevice& member) {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_would_block);
  }
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) return Error(std::errc::device_or_resource_busy);
  if (committed_ || canceled_) return {};
  if (!avatar_cache_ || working_epoch_ || sealed_ || transaction_) {
    return Error(std::errc::operation_not_permitted);
  }
  auto workspace = avatar_cache_->lock();
  if (workspace) workspace->Cancel();
  if (header_issuer_) return Error(std::errc::operation_not_permitted);
  if (workspace) {
    if (const auto error = member.RestoreAvatarCacheNamespace(*workspace)) return error;
    workspace.reset();
  }
  avatar_cache_.reset();
  return CancelUnissuedAvatarCacheWithSerialHeld();
}

std::error_code NativeProfileSavePublication::CancelRefusedAvatarCacheOpenOnOriginalIo() {
  if (global_critical_region::is_held_by_current_thread()) {
    return Error(std::errc::operation_would_block);
  }
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) return Error(std::errc::device_or_resource_busy);
  // The original failed OpenFile returned no File and surrendered its
  // authority. A live raw File or mounted workspace prevents this abort.
  if (!avatar_cache_ || !avatar_cache_->expired() || header_issuer_ || working_epoch_) {
    return Error(std::errc::operation_not_permitted);
  }
  avatar_cache_.reset();
  return CancelUnissuedAvatarCacheWithSerialHeld();
}

std::error_code NativeProfileSavePublication::CancelUnissuedAvatarCacheWithSerialHeld() {
  if (!system_issuer_ || !system_issuer_->avatar_cache_request ||
      avatar_cache_ || header_issuer_ || working_epoch_ || sealed_ || transaction_) {
    return Error(std::errc::operation_not_permitted);
  }
  CloseOriginalByteMutation();
  if (joined_artifacts_) {
    const auto& header = joined_artifacts_->header();
    if (!header) return Error(std::errc::state_not_recoverable);
    if (const auto error = header->DiscardUnissuedBeforeImage()) return error;
  }
  const auto error = Source()->writer().model->CancelUnpublishedNative(pending_, shared_from_this());
  if (!error) {
    canonical_live_.reset();
    header_mutation_session_.store(nullptr, std::memory_order_release);
    joined_artifacts_.reset();
    canceled_ = true;
  }
  return error;
}

std::shared_ptr<const filesystem::SnapshotPublicationSet>
NativeProfileSavePublication::CaptureParentReadMembers(const xam::ProfileGpdReadCapture& read,
    std::error_code& error) {
  error.clear();std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()){error=Error(std::errc::device_or_resource_busy);return {};}
  if(!parent_operation_ || !parent_admission_attempted_ || !joined_artifacts_ ||
      joined_artifact_error_ || !joined_artifacts_->members() || !system_issuer_ ||
      system_issuer_->gpd_mode!=SystemGpdMode::kNativeWriteRequired || canceled_ || sealed_ || transaction_ ||
      read.origin.owner.lock()!=Source()->writer().model || read.origin.storage!=pending_->origin().storage ||
      read.origin.xuid!=pending_->origin().xuid || read.origin.user_slot!=pending_->origin().user_slot ||
      read.origin.stamp.sign_in_generation!=pending_->origin().stamp.sign_in_generation ||
      read.origin.stamp.model_version!=pending_->origin().stamp.model_version || !CurrentForStage(error)) {
    if(!error)error=joined_artifact_error_?joined_artifact_error_:Error(std::errc::operation_canceled);return {};
  }
  // The operation already owns the real full member reservation. Retained
  // immutable before reads use that authority; a public snapshot recapture
  // would conflict with our OWN admission. No stage or writer is issued.
  const auto plan=pending_->BuildPlan(error);if(!plan)return {};
  for(const auto& [title,member]:plan->files) {
    if(!member.before.token || std::find(read.tokens.begin(),read.tokens.end(),member.before.token)==read.tokens.end()) {
      error=Error(std::errc::permission_denied);return {};
    }
  }
  return joined_artifacts_->members();
}
std::error_code NativeProfileSavePublication::BindSystemHeaderInputAtOriginalEdit(SystemHeaderIssuer issuer) {
  // Genuine old native File/session holders drop AFTER serial on all paths.
  std::optional<SystemHeaderIssuer> dropped_issuer;
  std::shared_ptr<HeaderMutationSession> dropped_publication;
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if(!parent_operation_ || !parent_admission_attempted_ || !joined_artifacts_ ||
      joined_artifact_error_ || !joined_artifacts_->header() || !system_issuer_ ||
      issuer.operation.source!=Source() || issuer.operation.invocation!=system_issuer_->invocation ||
      issuer.operation.domain!=system_issuer_->domain || issuer.operation.root_generation!=system_issuer_->root_generation ||
      !issuer.actual_backing_file || !issuer.actual_backing_file->file() || !issuer.actual_package ||
      issuer.actual_package!=issuer.actual_backing_file->file()->folder_content_package() ||
      issuer.actual_native_before_header.size()!=0xA000 || !header_before_at_io_ ||
      header_before_at_io_->bytes().size()<0xA000 ||
      !std::equal(issuer.actual_native_before_header.begin(),issuer.actual_native_before_header.end(),
          header_before_at_io_->bytes().begin()))return Error(std::errc::permission_denied);
  std::error_code error;if(!CurrentForStage(error))return error;
  if(header_issuer_ && header_issuer_->actual_backing_file.get()==issuer.actual_backing_file.get())
    return header_issuer_->actual_package==issuer.actual_package &&
        header_issuer_->actual_native_before_header==issuer.actual_native_before_header
        ?std::error_code{}:Error(std::errc::operation_not_permitted);
  // Allocation and all exact new-input preparation precede old-scope release.
  issuer.operation=*system_issuer_;
  issuer.operation.requested_device=issuer.actual_backing_file->file()->retained_device();
  if(header_issuer_) {
    if(sealed_ || committed_ || transaction_ || working_epoch_)
      return Error(std::errc::operation_not_permitted);
    // The actual old raw package itself holds the positive81144 close cut and
    // last fully committed cache. No void-return/absence/handle-number waiver.
    dropped_publication=header_issuer_->actual_package->ReleaseClosedNativeRawPublication(joined_artifacts_->header(),error);
    if(!dropped_publication)return error?error:Error(std::errc::operation_not_permitted);
    dropped_issuer=std::move(header_issuer_);
    header_adopted_=false; // SAME Header/session, new actual raw input only.
  }
  system_issuer_->requested_device=issuer.operation.requested_device;
  header_issuer_=std::move(issuer);
  return {};
}

std::shared_ptr<NativeProfileSavePublication> NativeProfileSavePublication::PrepareSystemHeaderOperation(
    SystemHeaderIssuer issuer,std::error_code& error) {
  if(!CheckSystemOperation(issuer.operation,error))return {};
  const auto& operation=issuer.operation;
  const auto* file=issuer.actual_backing_file?issuer.actual_backing_file->file():nullptr;
  if(operation.gpd_mode!=SystemGpdMode::kNativeWriteRequired || operation.actual_before_file ||
      operation.title!=0xFFFE07D1 || !file || !issuer.actual_package ||
      issuer.actual_package->retiring() || !SameOwner(file->folder_content_package(),issuer.actual_package) ||
      !file->retained_device() || file->retained_device()->namespace_retiring() ||
      (operation.requested_device && !SameOwner(operation.requested_device,file->retained_device())) ||
      issuer.actual_native_before_header.size()!=0xA000 ||
      xe::load_and_swap<uint32_t>(issuer.actual_native_before_header.data())!=0x434F4E20 ||
      xe::load_and_swap<uint32_t>(issuer.actual_native_before_header.data()+0x340)!=0x971A ||
      std::find(operation.required_artifacts.begin(),operation.required_artifacts.end(),
          filesystem::ProfileArtifactKind::kPackageHeader)==operation.required_artifacts.end()) {
    error=Error(std::errc::invalid_argument);return {};
  }
  // Exact CM/raw File source is physically intersected on the real IO lane
  // before stage effects. No path/cached address/generic Task grants it here.
  issuer.operation.requested_device=file->retained_device();
  issuer.operation.defer_until_whole_checkpoint=true;
  auto owner=std::shared_ptr<NativeProfileSavePublication>(new NativeProfileSavePublication);
  owner->source_=issuer.operation.source;owner->system_issuer_=issuer.operation;
  owner->header_issuer_=std::move(issuer);
  return FinishSystemPreparation(owner,error)?owner:nullptr;
}
std::error_code NativeProfileSavePublication::BindSystemGpdInputAtOriginalEdit(
    std::shared_ptr<NativeProfileGpdReadView> view,std::shared_ptr<vfs::Device> requested) {
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if((!header_issuer_ && !parent_operation_) || !system_issuer_ ||
      system_issuer_->gpd_mode!=SystemGpdMode::kNativeWriteRequired || !view || !requested || canceled_ || sealed_ || transaction_)
    return Error(std::errc::operation_not_permitted);
  std::error_code error;if(!CurrentForStage(error))return error;
  const auto& writer=Source()->writer();const auto& read=view->read_;
  if(view->retired_.load(std::memory_order_acquire) || read.origin.owner.lock()!=writer.model ||
      read.origin.storage!=writer.model->storage() || !writer.model->IsCurrent(read.origin))
    return Error(std::errc::operation_canceled);
  const auto plan=pending_->BuildPlan(error);if(!plan)return error;
  const auto found=plan->files.find(system_issuer_->title);
  if(found==plan->files.end() || !view->token_ || found->second.before.token!=view->token_)
    return Error(std::errc::operation_canceled);
  const auto old=system_file_input_.load(std::memory_order_acquire);
  if(old)return SameOwner(old->actual_before_file,view) && SameOwner(old->requested_device,requested)
      ?std::error_code{}:Error(std::errc::operation_not_permitted);
  auto input=std::make_shared<const SystemGpdFileInput>(SystemGpdFileInput{std::move(view),std::move(requested)});
  system_file_input_.store(std::move(input),std::memory_order_release);
  return {}; // Exact later binding of an already independently issued writer.
}
std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>
NativeProfileSavePublication::AcquireHeaderAtOriginalIo(
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> actual_header, std::error_code& error) {
  error.clear();
  if (global_critical_region::is_held_by_current_thread()) {
    error=Error(std::errc::operation_would_block); return {};
  }
  std::unique_lock serial(mutex_,std::try_to_lock);
  if (!serial.owns_lock()) { error=Error(std::errc::device_or_resource_busy); return {}; }
  return AcquireHeaderWithSerialHeld(std::move(actual_header),error);
}
std::shared_ptr<filesystem::ContentMutationOwner::ProfileHeaderPublication>
NativeProfileSavePublication::AcquireHeaderWithSerialHeld(
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> actual_header,std::error_code& error) {
  error.clear();
  using Kind=filesystem::ProfileArtifactKind;
  if (!system_issuer_ || canceled_ || sealed_ || transaction_ || !actual_header ||
      std::find(system_issuer_->required_artifacts.begin(),system_issuer_->required_artifacts.end(),
          Kind::kPackageHeader)==system_issuer_->required_artifacts.end()) {
    error=Error(std::errc::operation_not_permitted); return {};
  }
  if (!CurrentForStage(error)) return {};
  if (joined_artifacts_) {
    const auto header=joined_artifacts_->header();
    const auto before=header ? header->expected() : nullptr;
    const auto& writer=Source()->writer();
    // Whole-epoch Apply retains the exact CM successor token. Its Header
    // reservation has a leaf coordinate; the initial source token uses the
    // full target coordinate. Only the retained current owner joins them.
    const bool retained_successor = parent_operation_ &&
        SameOwner(actual_header, header_before_at_io_) &&
        SameOwner(actual_header, before);
    if (!before || !writer.owner ||
        (!retained_successor && (actual_header->root()!=writer.owner->source() ||
            actual_header->relative()!=header->target())) ||
        !actual_header->ascii_folded_leaf() ||
        !actual_header->exists() || actual_header->info().filesystem_id!=before->info().filesystem_id ||
        actual_header->info().file_id!=before->info().file_id ||
        actual_header->bytes().size()!=before->bytes().size() ||
        !std::equal(actual_header->bytes().begin(),actual_header->bytes().end(),before->bytes().begin())) {
      error=Error(std::errc::operation_canceled); return {};
    }
    error=joined_artifact_error_; return error ? nullptr : header;
  }
  if (!stages_.empty() || !picture_stages_.empty()) {
    error=Error(std::errc::device_or_resource_busy); return {};
  }
  const auto plan=pending_->BuildPlan(error); if (!plan) return {};
  const auto& writer=Source()->writer(); const auto storage=pending_->origin().storage;
  if (!writer.owner || !writer.recovery || !writer.metadata || !storage ||
      !plan->files.contains(system_issuer_->title)) {
    error=Error(std::errc::no_such_device); return {};
  }
  std::vector<filesystem::ProfileArtifactExpected> expected;
  expected.push_back({Kind::kGpd,system_issuer_->title,plan->files.at(system_issuer_->title).before.token});
  for (const auto kind:system_issuer_->required_artifacts) {
    if (kind==Kind::kPackageHeader) continue;
    const auto* leaf=NativeProfileSavePictureStage::Leaf(kind);
    if (!leaf || !pending_->pictures_before() || !pending_->pictures_before()->contains(leaf)) {
      error=Error(std::errc::operation_not_supported); return {};
    }
    expected.push_back({kind,0,pending_->pictures_before()->at(leaf)});
  }
  filesystem::GpdIntentBinding binding{storage->source_id(),storage->device_id(),storage->xuid(),
      storage->source_generation(),storage->view()->path().lexically_relative(storage->source()->path()),
      {writer.owner->managed_identity()->uuid(),writer.owner->managed_identity()->content_epoch(),
       writer.owner->managed_identity()->directory_file_id()}};
  // The factory itself preallocates before physical effects. Assignment is
  // nonthrowing and keeps an issued failed/uncertain stage rather than losing
  // its original session or attempting a new one after a caller failure.
  joined_artifacts_=filesystem::ProfilePublicationIntentStore::AcquireHeaderArtifacts(
      writer.owner,writer.recovery,writer.metadata,std::move(binding),std::move(expected),
      std::move(actual_header),error,original_byte_use_open_);
  if (joined_artifacts_) {
    joined_artifact_error_=error;
    if(const auto header=joined_artifacts_->header()) {
      // Retention was installed first and is never reset/replaced. Cover both
      // orderings of actual own-return racing the first IO issuance without
      // an observer mutex, shared_ptr load/final-owner release or lost close.
      header_mutation_session_.store(header.get(),std::memory_order_seq_cst);
      if(!original_byte_use_open_->load(std::memory_order_seq_cst))header->CloseMutation();
    }
  }
  return joined_artifacts_ && !error ? joined_artifacts_->header() : nullptr;
}
X_STATUS NativeProfileSavePublication::PrepareHeaderAtOriginalWrite(vfs::File& actual) {
  if(global_critical_region::is_held_by_current_thread())return X_STATUS_INVALID_DEVICE_REQUEST;
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
  if(!header_issuer_ || !system_issuer_ || !header_issuer_->actual_backing_file ||
      header_issuer_->actual_backing_file->file()!=&actual ||
      !SameOwner(actual.folder_content_package(),header_issuer_->actual_package) ||
      !SameOwner(actual.retained_device(),system_issuer_->requested_device) ||
      canceled_ || sealed_ || transaction_)return X_STATUS_ACCESS_DENIED;
  std::error_code error;if(!CurrentForStage(error))return vfs::HostStorageError(error);
  if(header_adopted_) {
    // Only the same actual backend/session may service a repeated native raw
    // write. Its normal Write independently validates the issued stage/source.
    return joined_artifacts_ && !joined_artifact_error_ && joined_artifacts_->header()
        ?X_STATUS_SUCCESS:X_STATUS_ACCESS_DENIED;
  }
  if(!header_before_at_io_) {
    // This real File-owned IO lane supplies the missing physical observation;
    // the native observer supplied only owned before bytes and exact owners.
    // Retain the original token before any stage/admission effect, never learn
    // a different canonical tuple on retry after another participant changed.
    auto before=header_issuer_->actual_package->CaptureHeaderBefore(
        header_issuer_->actual_native_before_header,error);
    if(!before)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
    header_before_at_io_=std::move(before);
  }
  const auto header=AcquireHeaderWithSerialHeld(header_before_at_io_,error);
  if(!header)return error?vfs::HostStorageError(error):X_STATUS_UNSUCCESSFUL;
  if(!CurrentForStage(error)) {
    header->CloseMutation();return vfs::HostStorageError(error);
  }
  if(const auto error=RequireActualCacheCheckpoint())return vfs::HostStorageError(error);
  // Adoption changes only the retained raw backend's byte view. Destroy,
  // Write and Flush cannot commit; the later genuine whole checkpoint owns
  // sealing/typed journal/model/namespace/cache and original result duties.
  const auto status=header_issuer_->actual_package->AdoptHeaderPublication(
      header,header_issuer_->actual_native_before_header);
  if(XSUCCEEDED(status))header_adopted_=true;
  return status;
}
std::error_code NativeProfileSavePublication::ObserveJoinedGpdAtOriginalWrite(
    uint32_t title,std::span<const uint8_t> native_header_index) {
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if(!RequiresWholeOperationCheckpoint() || canceled_ || sealed_ || transaction_ ||
      title!=system_issuer_->title)return Error(std::errc::operation_not_permitted);
  std::error_code error;if(!CurrentForStage(error))return error;
  const auto stage=stages_.find(title);if(stage==stages_.end() || !stage->second)return Error(std::errc::bad_file_descriptor);
  auto owned=stage->second->CaptureWriteCheckpoint(native_header_index,error);if(!owned)return error;
  staged_checkpoints_.insert_or_assign(title,std::move(owned));
  return {}; // Stage remains mutable. No journal, model, cache or native success.
}
std::error_code NativeProfileSavePublication::SealJoinedSystemAtOriginalWholeCheckpoint() {
  std::map<uint32_t,std::shared_ptr<const NativeProfileGpdCheckpoint>> issued_checkpoints;
  std::map<uint32_t,SealedGpd> checkpoints;
  std::map<uint32_t,std::shared_ptr<NativeProfileSaveGpdStage>> stages;
  {
    std::unique_lock serial(mutex_,std::try_to_lock);
    if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
    if(!RequiresWholeOperationCheckpoint() || canceled_ || sealed_ || transaction_)
      return Error(std::errc::operation_not_permitted);
    const bool no_write=system_issuer_->gpd_mode==SystemGpdMode::kNativeUnchangedNoWrite;
    if(no_write ? (!parent_operation_ || !stages_.empty() || !staged_checkpoints_.empty() ||
                     system_file_input_.load(std::memory_order_acquire)!=nullptr)
                : (staged_checkpoints_.empty() || staged_checkpoints_.size()!=stages_.size()))
      return Error(std::errc::operation_not_permitted);
    std::error_code error;if(!CurrentForStage(error))return error;
    for(const auto& [title,checkpoint]:staged_checkpoints_) {
      const auto stage=stages_.find(title);
      if(!checkpoint || stage==stages_.end() || checkpoint->stage_.lock()!=stage->second)
        return Error(std::errc::state_not_recoverable);
      // Seal below independently reads/fsyncs the actual stage and compares
      // complete bytes; this retained prefix is not a cached success flag.
      checkpoints.emplace(title,SealedGpd{checkpoint->bytes_,checkpoint->index_});
    }
    issued_checkpoints=staged_checkpoints_;stages=stages_;
  }
  // This is an existing real owned IO lane, not a new observer wait. Closing
  // each actual stage serializes queued byte calls; a late/unknown changed
  // stage fails the exact comparison and never publishes an older snapshot.
  for(const auto& [title,stage]:stages) {
    std::error_code error;const auto bytes=stage->Seal(error);if(!bytes)return error;
    {
      std::unique_lock serial(mutex_,std::try_to_lock);
      if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
      const auto issued=issued_checkpoints.find(title),recorded=staged_checkpoints_.find(title);
      std::unique_lock physical(stage->mutex_,std::try_to_lock);
      if(!physical.owns_lock())return Error(std::errc::device_or_resource_busy);
      // Compare the epoch actually captured before Seal as well as current
      // publication metadata. A newer completed write-away/back checkpoint
      // cannot make this older whole cut current merely by restoring bytes.
      if(issued==issued_checkpoints.end() || !issued->second ||
          recorded==staged_checkpoints_.end() || !recorded->second ||
          issued->second->stage_.lock()!=stage || recorded->second->stage_.lock()!=stage ||
          issued->second->kind_!=NativeProfileGpdCheckpoint::Kind::kStagedWrite ||
          issued->second->revision_<stage->last_byte_revision_ ||
          issued->second->revision_>stage->data_revision_ ||
          recorded->second->revision_!=issued->second->revision_)
        return Error(std::errc::state_not_recoverable);
    }
    const auto checkpoint=checkpoints.find(title);
    if(checkpoint==checkpoints.end() || *bytes!=checkpoint->second.bytes)
      return Error(std::errc::state_not_recoverable);
  }
  return SealSystemOutputAtOriginalCheckpoint(std::move(checkpoints));
}
std::error_code NativeProfileSavePublication::SealSystemOutputAtOriginalCheckpoint(std::map<uint32_t,SealedGpd> staged) {
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  if(!system_issuer_ || canceled_ || sealed_ || transaction_)return Error(std::errc::operation_canceled);
  std::error_code error;if(!CurrentForStage(error))return error;
  using Kind=filesystem::ProfileArtifactKind;
  using Action=filesystem::ProfileArtifactAction;
  std::vector<filesystem::ProfileArtifactMutation> pictures;
  std::optional<filesystem::ProfileArtifactMutation> header;
  const bool needs_header=std::find(system_issuer_->required_artifacts.begin(),system_issuer_->required_artifacts.end(),
      Kind::kPackageHeader)!=system_issuer_->required_artifacts.end();
  if (needs_header && (!joined_artifacts_ || joined_artifact_error_ || !joined_artifacts_->header()))
    return joined_artifact_error_ ? joined_artifact_error_ : Error(std::errc::operation_not_supported);
  size_t required_pictures=0;
  for (const auto kind:system_issuer_->required_artifacts) {
    if (kind==Kind::kPackageHeader) {
      // The one actual CM session validates format/source/delta before giving
      // its immutable seal; native request/DB/IO quiescence is a separate duty.
      auto bytes=filesystem::ProfilePublicationIntentStore::SealAdmittedHeader(joined_artifacts_,error);
      if (!bytes || error) return error ? error : Error(std::errc::io_error);
      const auto before=joined_artifacts_->header()->expected()->bytes();
      const bool unchanged=before.size()==bytes->size() && std::equal(before.begin(),before.end(),bytes->begin());
      header=filesystem::ProfileArtifactMutation{Kind::kPackageHeader,0,
          unchanged?Action::kObserve:Action::kReplace,unchanged?std::vector<uint8_t>{}:*bytes};
      continue;
    }
    const auto* leaf=NativeProfileSavePictureStage::Leaf(kind);
    const auto found=picture_seals_.find(kind);
    if (!leaf || found==picture_seals_.end() || !pending_->pictures_before() ||
        !pending_->pictures_before()->contains(leaf)) return Error(std::errc::operation_not_supported);
    const auto token=pending_->pictures_before()->at(leaf);
    pictures.push_back({kind,0,token->exists()?Action::kReplace:Action::kCreate,found->second});
    ++required_pictures;
  }
  if (picture_stages_.size()!=required_pictures || picture_seals_.size()!=required_pictures)
    return Error(std::errc::operation_not_supported);
  const auto title=system_issuer_->title;
  const bool no_write=system_issuer_->gpd_mode==SystemGpdMode::kNativeUnchangedNoWrite;
  if(no_write ? (!parent_operation_ || !staged.empty() || !stages_.empty() ||
                  system_file_input_.load(std::memory_order_acquire)!=nullptr)
              : (staged.size()!=1 || !staged.contains(title)))return Error(std::errc::invalid_argument);
  const auto baseline=pending_->BuildPlan(error);if(!baseline)return error;
  const auto found=baseline->files.find(title);
  if(found==baseline->files.end() || !found->second.before.readable())return Error(std::errc::operation_not_supported);
  auto native=std::make_shared<xam::ProfileGpdModelPlan>(*baseline);auto& member=native->files.at(title);
  if(no_write) {
    // Native C4D8 did not acquire/mutate a GPD on this proven branch. Its
    // original validated before token participates as Observe in the SAME05
    // guard/journal; no synthetic File write, index or native serialization
    // receipt is invented merely to satisfy the writer-required lane.
    member.action=xam::ProfileGpdFileAction::kUnchanged;member.intended.clear();
  }else {
  const auto& actual=staged.at(title);
  if(actual.bytes.size()>xam::GpdSnapshotStore::kMaximumBytes)return Error(std::errc::file_too_large);
  error=xam::ValidateGpdSnapshot(actual.bytes);if(error)return error;
  error=xam::ValidateProfileGpdRecords(actual.bytes,title==0xFFFE07D1);if(error)return error;
  // The authentic SYSTEM producer's complete valid records are authoritative.
  // Keep its exact raw bytes, unknown valid records and native layout. No
  // image-only HOST delta or partial native table substitutes for that output.
  error=save_detail::ValidateNativeGpdSerialization(actual.bytes,actual.bytes,actual.native_header_index);
  if(error)return error;
  const auto before=member.before.token->bytes();
  const bool unchanged=before.size()==actual.bytes.size() && std::equal(before.begin(),before.end(),actual.bytes.begin());
  member.action=unchanged?xam::ProfileGpdFileAction::kUnchanged:xam::ProfileGpdFileAction::kReplace;
  member.intended=unchanged?std::vector<uint8_t>{}:actual.bytes;
  }
  native->two_existing_replacements=false;
  native->pictures=std::move(pictures);native->native_artifacts=joined_artifacts_;native->package_header=std::move(header);
  error=Source()->writer().model->AdoptNativePlan(pending_,shared_from_this(),std::move(native));
  if(!error)sealed_=true;
  return error;
}
std::shared_ptr<NativeProfileSaveGpdStage> NativeProfileSavePublication::CreateManagedGpdStage(
    uint32_t title,std::error_code& error) {
  error.clear(); std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()) {error=Error(std::errc::device_or_resource_busy);return {};}
  if(canceled_ || sealed_ || transaction_ || title!=pending_->command().title_id ||
      (system_issuer_ && system_issuer_->gpd_mode!=SystemGpdMode::kNativeWriteRequired)) {
    error=Error(std::errc::operation_canceled);return {};
  }
  if(const auto old=stages_.find(title);old!=stages_.end()) {
    error=old->second->initialization_error_; return old->second;
  }
  if (parent_operation_ && !parent_admission_attempted_) {
    // A settings batch reaches the bound GPD before FE flush reaches the
    // retained Header. Give its first actual byte I/O the joint reservation
    // that picture requests establish on their first managed output open.
    using Artifact = filesystem::ProfileArtifactKind;
    if (!system_issuer_ || system_issuer_->required_artifacts.size() != 1 ||
        system_issuer_->required_artifacts.front() != Artifact::kPackageHeader ||
        !system_file_input_.load(std::memory_order_acquire)) {
      error = Error(std::errc::operation_not_permitted);
      return {};
    }
    if ((error = PrepareParentArtifactsWithSerialHeld())) return {};
  }
  if (joined_artifact_error_) {
    error = joined_artifact_error_;
    return {};
  }
  const auto plan=pending_->BuildPlan(error);if(!plan) {return {};}
  const auto member=plan->files.find(title);
  if(member==plan->files.end()) {error=Error(std::errc::invalid_argument);return {};}
  // Allocate the actual retention node BEFORE any physical stage effect.
  // Post-create allocation failure must not lose a created/uncertain artifact.
  std::shared_ptr<const NativeProfileGpdStageSeedMetadata> seed;
  uint64_t native_creation=0;
  if(parent_operation_ && canonical_live_) {
    seed=xam::FreshProfileConEpoch::GpdSeedMetadata(*canonical_live_,member->second.before.token,error);
    if(!seed)return {};
    const auto& rows=canonical_live_->facts().metadata;
    const auto row=std::find_if(rows.begin(),rows.end(),[&](const auto& value) {
      return value.relative==member->second.before.token->relative();
    });
    if(row==rows.end()){error=Error(std::errc::state_not_recoverable);return {};}
    const auto times=row->FileTimes(error);if(!times)return {};
    native_creation=(*times)[0];
  }
  const auto where=stages_.try_emplace(title).first;
  try {where->second=NativeProfileSaveGpdStage::Create(shared_from_this(),member->second.before,error,std::move(seed));}
  catch(...) {stages_.erase(where);throw;} // Stage::Create catches every post-IO failure.
  auto stage=where->second;
  // Before first File exposure only. This is the authenticated existing FAT
  // word, including true unknown0, never host ctime or a new GPD birth.
  if(stage && parent_operation_ && canonical_live_)stage->creation_timestamp_=native_creation;
  // Retain failed/uncertain CREATED stages too; no retry can forget them or
  // switch to raw original bytes. Exact cancellation/rundown reports artifacts.
  if(!stage) {stages_.erase(where);} // definite before-creation rejection only
  return stage;
}
std::shared_ptr<NativeProfileSavePictureStage> NativeProfileSavePublication::CreateManagedPictureStage(
    filesystem::ProfileArtifactKind kind,std::error_code& error) {
  error.clear();std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()) {error=Error(std::errc::device_or_resource_busy);return {};}
  if(canceled_ || sealed_ || transaction_) {error=Error(std::errc::operation_canceled);return {};}
  if(const auto old=picture_stages_.find(kind);old!=picture_stages_.end()) {
    error=old->second->initialization_error_;return old->second;
  }
  // Preallocate the request's retention node before any created/uncertain IO.
  const auto where=picture_stages_.try_emplace(kind).first;
  try {where->second=NativeProfileSavePictureStage::Create(shared_from_this(),kind,error);}
  catch(...) {picture_stages_.erase(where);throw;}
  const auto stage=where->second;if(!stage) {picture_stages_.erase(where);}return stage;
}
std::error_code NativeProfileSavePublication::SealManagedPicturesAtOriginalFileCut() {
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock()) {return Error(std::errc::device_or_resource_busy);}
  if(canceled_ || sealed_ || transaction_) {return Error(std::errc::operation_canceled);}
  std::error_code error;if(!Source()->Current(error)) {return error;}
  const auto plan=pending_->BuildPlan(error);if(!plan) {return error;}
  std::vector<filesystem::ProfileArtifactKind> required;
  if (system_issuer_) {
    for (const auto kind:system_issuer_->required_artifacts) {
      if (kind==filesystem::ProfileArtifactKind::kPackageHeader) continue;
      if (!NativeProfileSavePictureStage::Leaf(kind)) return Error(std::errc::operation_not_supported);
      required.push_back(kind);
    }
  } else for (const auto& member:plan->pictures) required.push_back(member.kind);
  if(picture_stages_.size()!=required.size()) {return Error(std::errc::operation_not_supported);}
  for(const auto kind:required) {
    if(!NativeProfileSavePictureStage::Leaf(kind)) return Error(std::errc::operation_not_supported);
    const auto found=picture_stages_.find(kind);
    if(found==picture_stages_.end()) {return Error(std::errc::operation_not_supported);}
    if(picture_seals_.contains(kind)) {continue;}
    const auto where=picture_seals_.try_emplace(kind).first;
    try {
      auto bytes=found->second->Seal(error);
      if(!bytes) {picture_seals_.erase(where);return error;}
      where->second=std::move(*bytes);
    }catch(...) {picture_seals_.erase(where);throw;} // Stage keeps its actual receipt.
  }
  return {};
}
std::error_code NativeProfileSavePublication::SealManagedGpdAtOriginalDbCut(
    uint32_t title,std::span<const uint8_t> actual_native_header_index) {
  std::shared_ptr<NativeProfileSaveGpdStage> stage;
  {
    std::unique_lock serial(mutex_,std::try_to_lock);
    if(!serial.owns_lock()) {return Error(std::errc::device_or_resource_busy);}
    if(canceled_ || sealed_ || transaction_) {return Error(std::errc::operation_canceled);}
    const auto found=stages_.find(title);
    if(found==stages_.end()) {return Error(std::errc::invalid_argument);}
    stage=found->second;
  }
  std::error_code error; auto bytes=stage->Seal(error);if(!bytes) {return error;}
  std::map<uint32_t,SealedGpd> packet;
  packet.emplace(title,SealedGpd{std::move(*bytes),
      std::vector<uint8_t>(actual_native_header_index.begin(),actual_native_header_index.end())});
  return system_issuer_ ? SealSystemOutputAtOriginalCheckpoint(std::move(packet)) : SealAtOriginalDbCut(std::move(packet));
}
std::error_code NativeProfileSavePublication::SealAtOriginalDbCut(
    std::map<uint32_t, SealedGpd> staged) {
  // Called after the concrete request owner excluded all genuine staged IO;
  // that native lifetime check cannot be inferred from these byte vectors.
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) { return Error(std::errc::device_or_resource_busy); }
  if (canceled_) { return Error(std::errc::operation_canceled); }
  if (sealed_ || transaction_) { return Error(std::errc::device_or_resource_busy); }
  std::error_code error;
  if (!Source()->Current(error)) { return error; }
  auto plan = pending_->BuildPlan(error);
  if (!plan || error) { return error; }
  // Intended HOST plan bytes alone cannot stand in for original native PNG
  // outputs. Require every actual closed/fsynced/validated stage receipt. CM
  // thumbnail and delete/observe native producers remain explicitly unjoined.
  if(picture_seals_.size()!=plan->pictures.size() || picture_stages_.size()!=plan->pictures.size()) {
    return Error(std::errc::operation_not_supported);
  }
  for(const auto& member:plan->pictures) {
    const auto found=picture_seals_.find(member.kind);
    if(member.kind==filesystem::ProfileArtifactKind::kThumbnail || found==picture_seals_.end() ||
        found->second!=member.intended ||
        (member.action!=filesystem::ProfileArtifactAction::kCreate && member.action!=filesystem::ProfileArtifactAction::kReplace)) {
      return Error(std::errc::operation_not_supported);
    }
  }
  const auto title = pending_->command().title_id;
  // Current recovered 2F1/2FB publication families mutate one actual DB.
  // Do not turn a caller-selected map into authority for another title.
  if (staged.size() != 1 || !staged.contains(title) || !plan->files.contains(title)) {
    return Error(std::errc::invalid_argument);
  }
  auto native = std::make_shared<xam::ProfileGpdModelPlan>(*plan);
  for (auto& [id, file] : native->files) {
    if (id != title) {
      if (file.action != xam::ProfileGpdFileAction::kUnchanged) {
        return Error(std::errc::operation_not_supported);
      }
      continue;
    }
    if (file.action == xam::ProfileGpdFileAction::kDelete) {
      // Native image NULL deletes an image RECORD, never the whole GPD.
      return Error(std::errc::operation_not_supported);
    }
    const auto intended = file.action == xam::ProfileGpdFileAction::kUnchanged
        ? file.before.token->bytes() : std::span<const uint8_t>(file.intended);
    const auto& actual = staged.at(id);
    error = save_detail::ValidateNativeGpdSerialization(
        intended, actual.bytes, actual.native_header_index);
    if (error) { return error; }
    if (file.before.missing()) { file.action = xam::ProfileGpdFileAction::kCreate; }
    else if (actual.bytes.size() == file.before.token->bytes().size() &&
        std::equal(actual.bytes.begin(),actual.bytes.end(),file.before.token->bytes().begin())) {
      file.action = xam::ProfileGpdFileAction::kUnchanged;
    } else { file.action = xam::ProfileGpdFileAction::kReplace; }
    file.intended = file.action == xam::ProfileGpdFileAction::kUnchanged
        ? std::vector<uint8_t>{} : actual.bytes;
  }
  native->two_existing_replacements = false; // generic typed journal path
  error = Source()->writer().model->AdoptNativePlan(pending_, shared_from_this(), std::move(native));
  if (!error) { sealed_ = true; }
  return error;
}
xam::ProfileGpdTransactionAttempt NativeProfileSavePublication::PublishAtOriginalCommitCut() {
  xam::ProfileGpdTransactionAttempt out;
  if (xe::global_critical_region::is_held_by_current_thread()) {
    out.error = Error(std::errc::operation_would_block); return out;
  }
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) { out.error = Error(std::errc::device_or_resource_busy); return out; }
  return PublishWithSerialHeld();
}
xam::ProfileGpdTransactionAttempt NativeProfileSavePublication::PublishWithSerialHeld() {
  xam::ProfileGpdTransactionAttempt out;
  if (canceled_) { out.error = Error(std::errc::operation_canceled); return out; }
  if (!sealed_) { out.error = Error(std::errc::device_or_resource_busy); return out; }
  if (!transaction_) {
    if (!Source()->Current(out.error)) { return out; }
    const auto& writer = Source()->writer();
    transaction_ = writer.model->AcquireNativeTransaction(writer.owner, writer.recovery,
        out.error, writer.metadata, shared_from_this());
    if (!transaction_) { return out; }
  }
  // Exact transaction retry retains original intent and layout. After commit
  // the old source stamp is intentionally stale; do not rebind by XUID/model.
  auto result=transaction_->AttemptNative(shared_from_this());
  using State=xam::ProfileGpdTransactionAttempt::State;
  if(!result.error && (result.state==State::kCommitted || result.state==State::kAlreadyCommitted)) {
    committed_=true; // Actual SAME transaction model+VFS commit, never done-only.
  }
  return result;
}
xam::ProfileGpdTransactionAttempt NativeProfileSavePublication::RecoverAttemptedAtActualRundown() {
  xam::ProfileGpdTransactionAttempt out;
  if (global_critical_region::is_held_by_current_thread()) {
    out.error=Error(std::errc::operation_would_block);return out;
  }
  std::unique_lock serial(mutex_,std::try_to_lock);
  if (!serial.owns_lock()) {out.error=Error(std::errc::device_or_resource_busy);return out;}
  if (original_byte_use_open_->load(std::memory_order_acquire) || canceled_ || !sealed_ || !transaction_) {
    out.error=Error(std::errc::operation_not_permitted);return out;
  }
  // No CurrentForStage/new issuer: this is the retained recovery duty of the
  // exact already-attempted intent. Transaction validates its real remaining
  // epoch and preserves partial/uncertain state; it refuses an unstarted one.
  out=transaction_->AttemptNativeRecovery(shared_from_this());
  using State=xam::ProfileGpdTransactionAttempt::State;
  if (!out.error && (out.state==State::kCommitted || out.state==State::kAlreadyCommitted)) committed_=true;
  return out; // Native cache checkpoint and original failed HRESULT unchanged.
}
std::error_code NativeProfileSavePublication::RequireActualCacheCheckpoint() {
  // The policy already owns the exact stage/File admission; model try-lock
  // refusal is truthful and causes no File attachment or backing mutation.
  return Source()->writer().model->RequireNativeCacheCheckpoint(pending_,shared_from_this());
}
NativeProfileSavePublication::CacheCheckpoint::~CacheCheckpoint()=default;
void NativeProfileSavePublication::CacheCheckpoint::Apply() noexcept {guard_->Apply();}
void NativeProfileSavePublication::ReleaseCacheCommittedMembers() {
  std::shared_ptr<xam::ProfileGpdTransaction> transaction;
  {
    std::lock_guard lock(mutex_);
    assert_true(cache_checkpoint_complete_ && transaction_);
    transaction = transaction_;
  }
  transaction->ReleaseCacheCommittedMembers();
}
std::unique_ptr<NativeProfileSavePublication::CacheCheckpoint>
NativeProfileSavePublication::PrepareActualCacheCheckpoint(
    uint32_t title,const std::shared_ptr<NativeProfileSaveGpdStage>& stage,std::error_code& error) {
  error.clear();const auto found=stages_.find(title);
  if(cache_checkpoint_complete_ || !committed_ || !sealed_ || canceled_ || !transaction_ || !stage ||
      found==stages_.end() || found->second!=stage || stage->publication_.lock().get()!=this ||
      !stage->cache_view_claimed_ || stage->retired()){error=Error(std::errc::operation_canceled);return {};}
  if (joined_artifacts_ && joined_artifacts_->header()) {
    // The actual stable raw Header/971A promotion receipt is not wired yet.
    // Never let one GPD File alone declare the whole multi-artifact cache ready.
    error=Error(std::errc::operation_not_supported);return {};
  }
  auto guard=Source()->writer().model->PrepareNativeCacheCheckpoint(pending_,shared_from_this(),transaction_.get(),error);
  if(!guard)return {};
  return std::unique_ptr<CacheCheckpoint>(new CacheCheckpoint(std::move(guard)));
}
X_STATUS NativeProfileSavePublication::PromoteJoinedAtActualNativeCheckpoint(
    object_ref<XFile> raw,object_ref<XFile> gpd,
    const std::shared_ptr<NativeProfileSaveManagedGpd>& service,std::span<const uint8_t> native_index) {
  if(global_critical_region::is_held_by_current_thread())return X_STATUS_INVALID_DEVICE_REQUEST;
  // Declare every holder outside the serial interval. On ANY pre-Apply failure,
  // that interval ends before the prepared cache locks/owned views are dropped.
  std::unique_ptr<vfs::FolderContentPackage::HeaderCacheCheckpoint> header;
  std::unique_ptr<NativeProfileSaveManagedGpd::PreparedCachePromotion> data;
  std::unique_ptr<xam::ProfileGpdModelAuthority::NativeCacheCheckpointGuard> model;
  {
    std::unique_lock serial(mutex_,std::try_to_lock);
    if(!serial.owns_lock())return vfs::HostStorageError(Error(std::errc::device_or_resource_busy));
    if(!parent_operation_ || !system_issuer_ || !header_issuer_ || !joined_artifacts_ ||
        !joined_artifacts_->header() || !committed_ || !sealed_ || canceled_ || !transaction_ ||
        cache_checkpoint_complete_ || !raw || !raw->file() || raw.get()!=header_issuer_->actual_backing_file.get() ||
        raw->file()->folder_content_package()!=header_issuer_->actual_package)
      return X_STATUS_ACCESS_DENIED;
    const bool no_gpd=system_issuer_->gpd_mode==SystemGpdMode::kNativeUnchangedNoWrite;
    if(no_gpd ? (gpd || service || !native_index.empty() || !stages_.empty() ||
                    system_file_input_.load(std::memory_order_acquire)!=nullptr)
               : (!gpd || !gpd->file() || !service || native_index.empty()))return X_STATUS_ACCESS_DENIED;
    std::error_code error;
    const auto actual_header=joined_artifacts_->header()->RetainedPublishedCacheToken(error);
    if(!actual_header)return vfs::HostStorageError(error);
    X_STATUS status=X_STATUS_UNSUCCESSFUL;
    header=header_issuer_->actual_package->PrepareCommittedHeader(
        joined_artifacts_->header(),actual_header,status);
    if(!header)return status;
    if(!header->MatchesPublication(joined_artifacts_->header()))return X_STATUS_ACCESS_DENIED;
    if(!no_gpd) {
      const auto stage=stages_.find(system_issuer_->title);
      if(stage==stages_.end() || !stage->second)return X_STATUS_ACCESS_DENIED;
      data=service->PrepareCommittedCacheWithSerialHeld(*gpd->file(),shared_from_this(),native_index,error);
      if(!data)return vfs::HostStorageError(error);
      if(!data->MatchesPublication(shared_from_this(),system_issuer_->title,stage->second))return X_STATUS_ACCESS_DENIED;
    }
    model=Source()->writer().model->PrepareNativeCacheCheckpoint(pending_,shared_from_this(),transaction_.get(),error);
    if(!model)return vfs::HostStorageError(error);
    // No allocation, IO, source lookup, native call, wait or fallible admission
    // follows. Both physical cache locks remain held through every swap; only
    // then does the exact model pending/cache milestone leave under its guard.
    header->Apply();if(data)data->Apply();model->Apply();cache_checkpoint_complete_=true;
  }
  // Let ordinary cached readers see the completely switched tuple before
  // releasing model admission. Retain all old views/stages/session holders
  // until AFTER the model guard and every publication/File/stage lock leave.
  header->ReleaseLocksAfterApply();if(data)data->ReleaseLocksAfterApply();
  model.reset();header.reset();data.reset();
  ReleaseCacheCommittedMembers();
  return X_STATUS_SUCCESS;
}
// One real durable epoch followed by a guarded SAME-parent cache/source cut.
// This object is returned only to the original native IO participant, which
// must compare its exact Request/content operation under requests_mutex before
// Apply. No callback, XUID lookup or unrelated File may consume it.
struct NativeProfileSavePublication::PreparedWorkingEpoch::Data {
  struct Picture {
    std::shared_ptr<NativeProfileSavePictureStage> stage;
    std::shared_ptr<const NativeProfilePictureCheckpoint> checkpoint;
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> next_before,old_before;
    uint64_t creation=0;
    std::unique_lock<std::mutex> lock;
  };
  std::shared_ptr<NativeProfileSavePublication> owner;
  std::shared_ptr<WorkingEpoch> epoch,old_epoch;
  object_ref<XFile> raw,gpd; // Keep the actual backend File pointers alive.
  std::shared_ptr<NativeProfileSaveManagedGpd> service;
  // The original native child owns this mounted member Device. It is distinct
  // from the raw Header File's parent Device and the model's storage source.
  std::shared_ptr<vfs::HostPathDevice> member;
  std::shared_ptr<vfs::HostPathDevice::PreparedCanonicalMetadata> member_metadata;
  std::unique_ptr<vfs::FolderContentPackage::HeaderCacheCheckpoint> header;
  std::unique_ptr<NativeProfileSaveManagedGpd::PreparedMutableCache> mutable_gpd;
  std::unique_ptr<NativeProfileSaveManagedGpd::PreparedCachePromotion> final_gpd;
  std::vector<Picture> pictures;
  std::unique_ptr<xam::ProfileGpdModelAuthority::NativeCacheCheckpointGuard> model;
  std::shared_ptr<const xam::ProfileGpdNativeContinuation> model_next;
  std::unique_ptr<xam::ProfileRosterNativeWriter::PreparedContinuation> roster;
  std::shared_ptr<xam::ProfileRosterNativeWriter> next_source,old_source;
  std::shared_ptr<NativeProfileGpdReadView> next_view;
  std::shared_ptr<const SystemGpdFileInput> next_input,old_input;
  std::unique_ptr<xam::FreshProfileConEpoch::Live> next_live,old_live;
  // Prior released preparation may still own an inactive member scope. Keep
  // it through ALL current physical/model locks; it never rolls back Done.
  std::unique_ptr<filesystem::ProfilePublicationIntentStore::PreparedContinuation> abandoned_storage;
  std::shared_ptr<const NativeProfileGpdStageSeedMetadata> next_seed;
  std::shared_ptr<const vfs::StfsCanonicalMetadataView> metadata;
  std::shared_ptr<const filesystem::HostStorageSnapshotToken> next_seed_before;
  std::shared_ptr<filesystem::ProfileArtifactAdmission> next_admission,old_admission;
  std::shared_ptr<xam::ProfileGpdPendingMutation> old_pending;
  std::shared_ptr<xam::ProfileGpdTransaction> old_transaction;
  std::optional<SystemFileIssuer> next_issuer,old_issuer;
  std::optional<SystemHeaderIssuer> next_header_issuer,old_header_issuer;
  std::shared_ptr<const filesystem::HostStorageSnapshotToken> old_header_before;
  std::map<filesystem::ProfileArtifactKind,std::vector<uint8_t>> old_picture_seals;
  std::unique_ptr<filesystem::HostStorageSnapshotBatch> final_batch;
  bool terminal=false,applied=false,released=false;
  std::unique_lock<std::mutex> serial;
  ~Data() {
    // Locks leave before ANY old native File/source/namespace holder. This
    // order also applies to a real post-Done refusal: durability stays factual.
    if(member_metadata)member_metadata->ReleaseLocksAfterApply();
    if(mutable_gpd)mutable_gpd->ReleaseLocksBeforeOwnerRelease();
    if(final_gpd)final_gpd->ReleaseLocksBeforeOwnerRelease();
    for(auto& picture:pictures)if(picture.lock.owns_lock())picture.lock.unlock();
    if(header)header->ReleaseLocksBeforeOwnerRelease();
    if(epoch && epoch->storage)epoch->storage->ReleaseLocksAfterApply();
    final_batch.reset();
    if(roster)roster->ReleaseLocksAfterApply();
    if(serial.owns_lock())serial.unlock();
    model.reset();
  }
};
NativeProfileSavePublication::PreparedWorkingEpoch::PreparedWorkingEpoch(
    std::unique_ptr<Data> data):data_(std::move(data)) {}
NativeProfileSavePublication::PreparedWorkingEpoch::~PreparedWorkingEpoch()=default;
const std::shared_ptr<xam::ProfileRosterNativeWriter>&
NativeProfileSavePublication::PreparedWorkingEpoch::successor() const {return data_->next_source;}
const std::shared_ptr<NativeProfileGpdReadView>&
NativeProfileSavePublication::PreparedWorkingEpoch::successor_gpd_view() const {return data_->next_view;}
bool NativeProfileSavePublication::PreparedWorkingEpoch::final() const noexcept {return data_->terminal;}
void NativeProfileSavePublication::PreparedWorkingEpoch::ReleaseLocksBeforeOwnerRelease() noexcept {
  if(!data_ || data_->released)return;
  auto& d=*data_;
  if(d.member_metadata)d.member_metadata->ReleaseLocksAfterApply();
  if(d.mutable_gpd)d.mutable_gpd->ReleaseLocksBeforeOwnerRelease();
  if(d.final_gpd)d.final_gpd->ReleaseLocksBeforeOwnerRelease();
  for(auto& picture:d.pictures)if(picture.lock.owns_lock())picture.lock.unlock();
  if(d.header)d.header->ReleaseLocksBeforeOwnerRelease();
  if(d.epoch && d.epoch->storage)d.epoch->storage->ReleaseLocksAfterApply();
  d.final_batch.reset();
  if(d.roster)d.roster->ReleaseLocksAfterApply();
  if(d.serial.owns_lock())d.serial.unlock();
  d.model.reset();
  d.released=true;
}
bool NativeProfileSavePublication::PreparedWorkingEpoch::Apply() noexcept {
  auto& d=*data_;auto& p=*d.owner;
  if(d.applied || d.released || !d.serial.owns_lock() || !d.model || !d.header ||
      !d.member_metadata ||
      p.working_epoch_!=d.epoch || !p.committed_ || !p.sealed_ || p.canceled_)
    return false;
  if(!d.terminal) {
    // The existing member-scope custody transfer is the sole remaining
    // refusal. No File/model/source swap has occurred if this returns false.
    if(!d.epoch->storage || !d.epoch->storage->Apply())return false;
  }
  d.header->Apply();
  d.member_metadata->Apply();
  if(d.mutable_gpd)d.mutable_gpd->Apply();
  if(d.final_gpd)d.final_gpd->Apply();
  for(auto& picture:d.pictures) {
    if(d.terminal)picture.stage->retired_.store(true,std::memory_order_release);
    else {
      picture.old_before=std::move(picture.stage->before_);
      picture.stage->before_=std::move(picture.next_before);
      picture.stage->creation_timestamp_=picture.creation;
      // SAME mutable stage/Files/inode, actual revisions and Flush stamp.
      // Historical first-create proof is not reminted for an existing row.
    }
  }
  if(d.terminal) {
    // The original allocation bracket still owns Control3 through its end
    // and raw input close. The canonical parent retains its member scope
    // through that rundown. Standalone cache completion has no such bracket.
    d.model->Apply();p.cache_checkpoint_complete_=true;
  } else {
    d.model->ApplyContinuation();d.roster->Apply();
    d.old_source=p.source_.exchange(d.next_source,std::memory_order_acq_rel);
    d.old_pending=std::move(p.pending_);p.pending_=d.model_next->next_pending_;
    d.old_transaction=std::move(p.transaction_);
    d.old_admission=std::move(p.joined_artifacts_);p.joined_artifacts_=d.next_admission;
    d.old_live=std::move(p.canonical_live_);p.canonical_live_=std::move(d.next_live);
    d.old_input=p.system_file_input_.exchange(d.next_input,std::memory_order_acq_rel);
    d.old_issuer=std::move(p.system_issuer_);p.system_issuer_=std::move(d.next_issuer);
    d.old_header_issuer=std::move(p.header_issuer_);p.header_issuer_=std::move(d.next_header_issuer);
    d.old_header_before=std::move(p.header_before_at_io_);
    p.header_before_at_io_=p.joined_artifacts_->header()->expected();
    d.old_picture_seals=std::move(p.picture_seals_);
    d.old_epoch=std::move(p.working_epoch_);
    p.sealed_=false;p.committed_=false;p.cache_checkpoint_complete_=false;
    // Original parent admission may have closed concurrently. Its shared
    // monotonic flag still refuses all new bytes, including this next stage.
    p.data_byte_use_open_.store(true,std::memory_order_release);
  }
  d.applied=true;return true;
}
std::unique_ptr<NativeProfileSavePublication::PreparedWorkingEpoch>
NativeProfileSavePublication::PrepareDurableWorkingEpochOnOriginalIo(
    object_ref<XFile> raw,object_ref<XFile> gpd,
    std::shared_ptr<NativeProfileSaveManagedGpd> service,
    std::shared_ptr<vfs::HostPathDevice> member,
    xam::ProfileGpdTransactionAttempt& attempt,X_STATUS& actual_cache_status,std::error_code& error) {
  error.clear();attempt={};actual_cache_status=X_STATUS_SUCCESS;
  if(global_critical_region::is_held_by_current_thread()) {
    error=Error(std::errc::operation_would_block);return {};
  }
  auto data=std::make_unique<PreparedWorkingEpoch::Data>();
  data->owner=shared_from_this();data->raw=std::move(raw);data->gpd=std::move(gpd);
  data->member=std::move(member);
  data->service=std::move(service);data->serial=std::unique_lock(mutex_,std::try_to_lock);
  const auto fail=[&](std::errc reason)->std::unique_ptr<PreparedWorkingEpoch> {
    if(!error)error=Error(reason);return {};
  };
  if(!data->serial.owns_lock())return fail(std::errc::device_or_resource_busy);
  if(!parent_operation_ || !system_issuer_ || !header_issuer_ || !canonical_live_ ||
      !joined_artifacts_ || !joined_artifacts_->header() || !working_epoch_ ||
      !working_epoch_->map || !working_epoch_->header_change || !sealed_ || canceled_ ||
      cache_checkpoint_complete_ || data_byte_use_open_.load(std::memory_order_acquire) ||
      !data->member || !data->member->canonical_metadata_mount() ||
      !data->raw || !data->raw->file() || data->raw.get()!=header_issuer_->actual_backing_file.get() ||
      data->raw->file()->folder_content_package()!=header_issuer_->actual_package)
    return fail(std::errc::operation_not_permitted);
  data->epoch=working_epoch_;data->terminal=data->epoch->point==NativeFlushPoint::kFinal;
  const auto old_source=Source();
  if(!old_source)return fail(std::errc::operation_canceled);
  if(bool(data->epoch->gpd)!=bool(data->gpd) || bool(data->gpd)!=bool(data->service))
    return fail(std::errc::operation_not_permitted);
  X_STATUS status=X_STATUS_UNSUCCESSFUL;
  data->header=header_adopted_?
      header_issuer_->actual_package->BeginHeaderCacheCheckpoint(joined_artifacts_->header(),status):
      data->epoch->header_bytes?header_issuer_->actual_package->BeginUnchangedObservedHeaderCheckpoint(
          joined_artifacts_->header(),*data->epoch->header_bytes,status):nullptr;
  if(!data->header) {actual_cache_status=status;return fail(std::errc::io_error);}
  if(data->epoch->gpd && !data->terminal) {
    data->mutable_gpd=data->service->PrepareMutableCacheWithSerialHeld(
        *data->gpd->file(),shared_from_this(),data->epoch->gpd,error);
    if(!data->mutable_gpd)return fail(std::errc::operation_canceled);
  }
  data->pictures.reserve(data->epoch->pictures.size());
  for(const auto& [kind,checkpoint]:data->epoch->pictures) {
    const auto found=picture_stages_.find(kind);
    if(found==picture_stages_.end() || !checkpoint || checkpoint->stage_.lock()!=found->second)
      return fail(std::errc::operation_canceled);
    PreparedWorkingEpoch::Data::Picture picture;picture.stage=found->second;
    picture.checkpoint=checkpoint;picture.lock=std::unique_lock(picture.stage->mutex_,std::try_to_lock);
    if(!picture.lock.owns_lock())return fail(std::errc::device_or_resource_busy);
    if(picture.stage->retired() || !picture.stage->stage_ ||
        picture.stage->before_!=checkpoint->before_ ||
        picture.stage->output_revision_!=checkpoint->revision_ ||
        picture.stage->flushed_revision_!=checkpoint->revision_ ||
        picture.stage->sealed_!=data->terminal || !picture.stage->logical_exists_ ||
        !picture.stage->produced_)return fail(std::errc::operation_canceled);
    data->pictures.push_back(std::move(picture));
  }
  using Phase=xam::ProfileGpdTransactionAttempt::State;
  if (!data->epoch->durable_commit_observed) {
    // Physical cache/revision locks precede the CAS. Only the original
    // transaction can report that its bytes, Done and model were committed.
    attempt = PublishWithSerialHeld();
    if (attempt.error || !attempt.storage.done_durable ||
        attempt.state != Phase::kCommitted) {
      error = attempt.error;
      return fail(std::errc::io_error);
    }
    data->epoch->durable_commit_observed = true;
  } else {
    // The original carrier retains the real first receipt for rundown.
    // Revalidate the same Header, members and caches below without replaying
    // their journal or claiming a new durable write on this attempt.
    if (!committed_ || !transaction_) return fail(std::errc::state_not_recoverable);
    attempt.state = Phase::kAlreadyCommitted;
  }
  const auto current_header=joined_artifacts_->header()->RetainedPublishedCacheToken(error);
  if(!current_header)return fail(std::errc::state_not_recoverable);
  if(data->terminal) {
    status=data->header->CompletePublished(current_header,{});
    if(XFAILED(status)){actual_cache_status=status;return fail(std::errc::io_error);}
    if(data->epoch->gpd) {
      data->final_gpd=data->service->PrepareCommittedCacheWithSerialHeld(
          *data->gpd->file(),shared_from_this(),data->epoch->gpd->native_index(),error);
      if(!data->final_gpd)return fail(std::errc::operation_canceled);
    }
    std::vector<std::shared_ptr<const filesystem::HostStorageSnapshotToken>> own;
    {
      std::unique_lock transaction(transaction_->mutex_,std::try_to_lock);
      if(!transaction.owns_lock())return fail(std::errc::device_or_resource_busy);
      if(!transaction_->store_)return fail(std::errc::state_not_recoverable);
      own=transaction_->store_->CompletedOwnMemberTokens(error);
    }
    if(error)return {};
    data->final_batch=canonical_live_->complete_before().ValidateOwnPublicationsForMetadata(own,error);
    if(!data->final_batch)return fail(std::errc::operation_canceled);
    error=joined_artifacts_->header()->CheckWithSnapshotGuard(
        *joined_artifacts_->members(),*data->final_batch,current_header);
    if(error)return {};
    data->metadata=data->epoch->map->PrepareFinalMetadata(*data->final_batch,current_header,error);
    if(!data->metadata)return fail(std::errc::operation_canceled);
    status=data->header->BindCanonicalMetadata(data->metadata);
    if(XFAILED(status)){actual_cache_status=status;return fail(std::errc::operation_canceled);}
    data->member_metadata=data->member->PrepareCanonicalMetadata(
        data->metadata,error,&attempt.namespace_contended);
    if(!data->member_metadata)return fail(std::errc::operation_canceled);
    data->model=old_source->writer().model->PrepareNativeCacheCheckpoint(
        pending_,shared_from_this(),transaction_.get(),error);
    if(!data->model)return fail(std::errc::operation_canceled);
  } else {
    if(data->epoch->storage) {
      auto retry=data->epoch->storage->RetryAfterReleasedAttempt(error);
      if(!retry)return {};
      data->abandoned_storage=std::move(data->epoch->storage);
      data->epoch->storage=std::move(retry);
    } else {
      std::unique_lock transaction(transaction_->mutex_,std::try_to_lock);
      if(!transaction.owns_lock())return fail(std::errc::device_or_resource_busy);
      if(!transaction_->store_)return fail(std::errc::state_not_recoverable);
      data->epoch->storage=transaction_->store_->PrepareContinuationArtifacts(error);
    }
    if(!data->epoch->storage || error)return fail(std::errc::state_not_recoverable);
    data->next_admission=data->epoch->storage->successor();
    status=data->header->CompletePublished(current_header,data->next_admission->header());
    if(XFAILED(status)){actual_cache_status=status;return fail(std::errc::io_error);}
    // CompleteHeaderCache performs its actual after-CAS metadata observation
    // BEFORE this final native batch, avoiding a recursive filesystem guard.
    error=data->epoch->storage->Join(canonical_live_->complete_before());
    if(error)return {};
    data->next_live=data->epoch->map->PrepareSuccessor(*data->epoch->storage,error);
    if(!data->next_live)return fail(std::errc::operation_canceled);
    data->metadata=data->next_live->metadata_view();
    status=data->header->BindCanonicalMetadata(data->metadata);
    if(XFAILED(status)){actual_cache_status=status;return fail(std::errc::operation_canceled);}
    data->member_metadata=data->member->PrepareCanonicalMetadata(
        data->metadata,error,&attempt.namespace_contended);
    if(!data->member_metadata)return fail(std::errc::operation_canceled);
    if(data->epoch->gpd) {
      const auto& expected=data->next_admission->expected();
      const auto found=std::find_if(expected.begin(),expected.end(),[&](const auto& member) {
        return member.kind==filesystem::ProfileArtifactKind::kGpd && member.title_id==system_issuer_->title;
      });
      if(found==expected.end() || !found->token)return fail(std::errc::bad_message);
      data->next_seed_before=found->token;
      // Full immutable seed-byte/FAT comparison belongs BEFORE model guard.
      data->next_seed=xam::FreshProfileConEpoch::GpdSeedMetadata(
          *data->next_live,data->next_seed_before,error);
      if(!data->next_seed)return fail(std::errc::bad_message);
    }
    data->model=old_source->writer().model->PrepareNativeCacheCheckpoint(
        pending_,shared_from_this(),transaction_.get(),error);
    if(!data->model)return fail(std::errc::operation_canceled);
    data->model_next=data->model->PrepareContinuation(*data->epoch->storage,error);
    if(!data->model_next)return fail(std::errc::operation_canceled);
    data->roster=old_source->PrepareContinuation(data->model_next,error);
    if(!data->roster)return fail(std::errc::operation_canceled);
    data->next_source=data->roster->successor();
    data->next_issuer=*system_issuer_;data->next_issuer->source=data->next_source;
    if(data->epoch->gpd) {
      const auto& loads=*data->model_next->next_pending_->baselines_;
      const auto found=loads.find(system_issuer_->title);
      if(found==loads.end() || !found->second.readable())return fail(std::errc::bad_message);
      const auto& load=found->second;
      if(load.token!=data->next_seed_before || !data->next_seed)return fail(std::errc::bad_message);
      auto view=std::shared_ptr<NativeProfileGpdReadView>(new NativeProfileGpdReadView);
      view->read_=data->model_next->read_;view->token_=load.token;
      const auto& rows=data->next_live->facts().metadata;
      const auto row=std::find_if(rows.begin(),rows.end(),[&](const auto& value) {
        return value.relative==load.token->relative();
      });
      if(row==rows.end())return fail(std::errc::bad_message);
      const auto times=row->FileTimes(error);if(!times)return fail(std::errc::bad_message);
      view->information_.attributes=vfs::kFileAttributeNormal;
      view->information_.end_of_file=load.token->bytes().size();
      view->information_.create_timestamp=(*times)[0];view->information_.write_timestamp=(*times)[1];
      view->information_.access_timestamp=data->epoch->gpd->metadata_.access_timestamp;
      view->information_.change_timestamp=data->epoch->gpd->metadata_.change_timestamp;
      const auto& layout=data->next_live->facts().logical->member_layout();
      const auto entry=std::find_if(layout.begin(),layout.end(),[&](const auto& value) {
        return value.relative==load.token->relative();
      });
      if(entry==layout.end())return fail(std::errc::bad_message);
      view->native_allocated_bytes_=uint64_t(entry->block_count)*0x1000;
      error=data->mutable_gpd->BindPreparedSuccessor(view,load,data->next_seed);
      if(error)return {};
      data->next_view=std::move(view);
      const auto old_input=system_file_input_.load(std::memory_order_acquire);
      if(!old_input || !old_input->actual_before_file || !old_input->requested_device)
        return fail(std::errc::operation_canceled);
      data->next_input=std::make_shared<const SystemGpdFileInput>(SystemGpdFileInput{
          data->next_view,old_input->requested_device});
      data->next_issuer->actual_before_file=data->next_view;
    }
    for(auto& picture:data->pictures) {
      const auto& expected=data->next_admission->expected();
      const auto next=std::find_if(expected.begin(),expected.end(),[&](const auto& member) {
        return member.kind==picture.checkpoint->kind_;
      });
      if(next==expected.end() || !next->token || !next->token->exists())return fail(std::errc::bad_message);
      picture.next_before=next->token;
      const auto& rows=data->next_live->facts().metadata;
      const auto row=std::find_if(rows.begin(),rows.end(),[&](const auto& value) {
        return value.relative==picture.next_before->relative();
      });
      if(row==rows.end())return fail(std::errc::bad_message);
      const auto times=row->FileTimes(error);if(!times)return fail(std::errc::bad_message);
      picture.creation=(*times)[0];
    }
    data->next_header_issuer=*header_issuer_;
    data->next_header_issuer->operation=*data->next_issuer;
    data->next_header_issuer->actual_native_before_header=data->epoch->actual_native_header;
  }
  // All source/model preparation and allocations precede this namespace cut.
  // Keep the exact mounted Entry tree stable through the original request's
  // no-fail cache/source/Device swap; perform no IO or renewed lookup under it.
  if(!data->member_metadata)return fail(std::errc::operation_canceled);
  auto prepared=std::unique_ptr<PreparedWorkingEpoch>(new PreparedWorkingEpoch(std::move(data)));
  if(!prepared->data_->member_metadata->TryLock(error,&attempt.namespace_contended))return {};
  return prepared;
}

std::error_code NativeProfileSavePublication::CancelPristineAtActualNoopWithSerialHeld() {
  if(original_byte_use_open_->load(std::memory_order_acquire) || !system_issuer_ ||
      canceled_ || sealed_ || committed_ || transaction_ || !stages_.empty() ||
      !picture_stages_.empty() || !picture_seals_.empty() || joined_artifacts_ || header_issuer_)
    return Error(std::errc::operation_not_permitted);
  const auto error=Source()->writer().model->CancelUnpublishedNative(pending_,shared_from_this());
  if(!error)canceled_=true;
  return error;
}
std::error_code NativeProfileSavePublication::CancelUnboundAtActualRundown() {
  std::unique_lock serial(mutex_,std::try_to_lock);
  if(!serial.owns_lock())return Error(std::errc::device_or_resource_busy);
  // Family authenticates the actual failed bind/whole original rundown.
  // Shared predicate proves no stage, transaction, journal or byte owner can
  // be discarded; original immutable File/model bytes were never replaced.
  return CancelPristineAtActualNoopWithSerialHeld();
}
std::error_code NativeProfileSavePublication::CancelAtOriginalQuiescence() {
  std::unique_lock serial(mutex_, std::try_to_lock);
  if (!serial.owns_lock()) { return Error(std::errc::device_or_resource_busy); }
  if (canceled_) { return {}; }
  if(header_issuer_ || (joined_artifacts_ && joined_artifacts_->header())) {
    // Byte admission can close without waiting, but that is not proof that
    // original cached971A/actual raw File has restored its canonical tuple.
    // Keep the issued stage/model closed until the genuine Header abort or
    // cache-close participant is joined; never clear pending on guessed drain.
    return Error(std::errc::operation_not_supported);
  }
  for(const auto& [title,stage]:stages_) {
    if(!stage->retired()) {return Error(std::errc::device_or_resource_busy);}
  }
  for(const auto& [kind,stage]:picture_stages_) {
    if(!stage->retired()) {return Error(std::errc::device_or_resource_busy);}
  }
  // Native quiescence ends this publication's byte use before the model
  // releases its pending slot. An already-issued but unconsumed transfer
  // still has to pass CurrentForStage before it can touch its backing file.
  CloseOriginalByteMutation();
  // Issued but never-prepared transactions can still cancel under their real
  // serial guard. A journal attempt/uncertain/partial publication cannot.
  auto error = transaction_ ? transaction_->CancelNativeUnpublished(shared_from_this())
      : Source()->writer().model->CancelUnpublishedNative(pending_,shared_from_this());
  if (!error) { canceled_ = true; }
  return error;
}
}  // namespace xe::kernel
