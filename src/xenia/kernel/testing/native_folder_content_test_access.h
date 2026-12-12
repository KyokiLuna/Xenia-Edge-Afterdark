/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_TESTING_NATIVE_FOLDER_CONTENT_TEST_ACCESS_H_
#define XENIA_KERNEL_TESTING_NATIVE_FOLDER_CONTENT_TEST_ACCESS_H_

#include "xenia/kernel/xam/content_source.h"
#include "xenia/kernel/xam/native_folder_content.h"

namespace xe::kernel::xam {
class NativeFolderContentTestAccess final {
 public:
  using Session = filesystem::ContentMutationOwner::ProfileHeaderPublication;
  static std::shared_ptr<NativeFolderContent> Prepare(const ContentSourceState& source,
      std::filesystem::path package,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> actual,
      const ConsoleSigningIdentity::Certificate& certificate,
      folder_content_detail::PackageIdentity expected, std::error_code& error) {
    return NativeFolderContent::Prepare({source.storage, source.volume,
        source.storage_volume, certificate}, std::move(package), std::move(actual), expected, error);
  }
  static std::shared_ptr<Session> Issue(filesystem::ContentMutationOwner& cm,
      const std::filesystem::path& package,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,
      const std::shared_ptr<filesystem::SnapshotPublicationSet>& members,
      std::error_code& error) { return cm.PrepareProfileHeader(package, std::move(header), members, error); }
  static auto Seal(Session& session, std::error_code& error) { return session.Seal(error); }
  static auto RetainedCacheToken(const Session& session,std::error_code& error) {
    return session.RetainedPublishedCacheToken(error);
  }
  static auto PrepareCommit(Session& session,
      const filesystem::SnapshotPublicationSet& members, std::error_code& error) {
    return session.PrepareCanonical(members, error);
  }
  static auto Commit(Session& session, const filesystem::SnapshotPublicationSet& members) {
    return session.CommitCanonical(members);
  }
  static auto CaptureHeader(vfs::FolderContentPackage& file,
      std::span<const uint8_t> actual_before, std::error_code& error) {
    return file.CaptureHeaderBefore(actual_before, error);
  }
  static X_STATUS Adopt(vfs::FolderContentPackage& file, std::shared_ptr<Session> session,
      std::span<const uint8_t> owned_native_before) {
    return file.AdoptHeaderPublication(std::move(session), owned_native_before);
  }
  static X_STATUS Promote(vfs::FolderContentPackage& file, const std::shared_ptr<Session>& session,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> current) {
    return file.PromoteCommittedHeader(session, std::move(current));
  }
  static auto PreparePromotion(vfs::FolderContentPackage& file,const std::shared_ptr<Session>& session,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken> current,X_STATUS& status) {
    return file.PrepareCommittedHeader(session,std::move(current),status);
  }
  static bool StillAdopted(vfs::FolderContentPackage& file,const std::shared_ptr<Session>& exact) {
    auto* state=dynamic_cast<NativeFolderContent::State*>(&file);if(!state)return false;
    std::lock_guard held(state->mutex);return state->publication==exact && state->mutation_adopted;
  }
  using InitialCustody = filesystem::ContentMutationOwner::StreamPublicationCustody;
  static bool InstallHeaderFormat(filesystem::ContentMutationOwner& owner,
      const ConsoleSigningIdentity::Certificate& certificate, std::error_code& error) {
    return owner.InstallNativeHeaderFormat(
        std::make_shared<const folder_content_detail::NativeFolderHeaderFormat>(certificate), error);
  }
  static auto CommitInitial(filesystem::ContentMutationOwner& owner,
      filesystem::ContentMutationOwner::InitialCreateStage& stage,
      std::span<const uint8_t> header,
      const std::shared_ptr<const filesystem::HostStorageRoot>& source) {
    return owner.CommitInitialWithCustody(stage, header, source);
  }
};
}  // namespace xe::kernel::xam

#endif  // XENIA_KERNEL_TESTING_NATIVE_FOLDER_CONTENT_TEST_ACCESS_H_
