/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#pragma once
#include "xenia/kernel/xam/fresh_profile_con_epoch.h"
#include "xenia/kernel/xam/folder_content_header.h"
// The same existing private production factory seam is shared by the real
// canonical-epoch and whole-SAVE persistence fixtures. No cloned policy.
namespace xe::kernel::xam {
class FreshProfileConEpochTestAccess {
 public:
  using AvatarCacheOverlay = FreshProfileConEpoch::AvatarCacheOverlay;
  static auto BeginAvatarCache(const FreshProfileConEpoch::Live& live,
                               std::error_code& error) {
    return FreshProfileConEpoch::BeginAvatarCache(live, error);
  }
  static bool InstallAvatarMemberView(const FreshProfileConEpoch::Live& live,
                                      vfs::HostPathDevice& mount,
                                      std::shared_ptr<FreshProfileConEpoch::AvatarCacheStage> workspace = {}) {
    return FreshProfileConEpoch::InstallAvatarMemberView(live, mount, std::move(workspace));
  }
  static auto PrepareAvatarCache(const FreshProfileConEpoch::Live& live,
                                 const AvatarCacheOverlay& changes,
                                 std::error_code& error) {
    return FreshProfileConEpoch::PreparePending(live, {}, &changes, error);
  }
  static auto PrepareMemberAllocation(const FreshProfileConEpoch::Live& live,
      const std::shared_ptr<vfs::HostPathDevice>& member, bool closing,
      const filesystem::ProfileArtifactAdmission& admission,
      std::shared_ptr<const std::vector<uint8_t>> gpd, std::error_code& error) {
    return FreshProfileConEpoch::PrepareMemberAllocation(live, member,
        {{admission.expected().front().token, std::move(gpd), {}, 0, false}}, closing, error);
  }
  // Exercise the real compact-map producer with a fixture-signed native
  // prefix and the real CM stage. This is a storage test without guest PPC.
  static std::shared_ptr<const std::vector<uint8_t>> StageGpdChange(
      const FreshProfileConEpoch::Live& live,
      filesystem::ProfileArtifactAdmission& admission,
      std::shared_ptr<const std::vector<uint8_t>> gpd,
      const ConsoleSigningIdentity& signer, std::error_code& error) {
    auto pending = FreshProfileConEpoch::PreparePending(live,
        {{admission.expected().front().token, std::move(gpd), {}, 0, false}}, error);
    if (!pending) return {};
    return StageMapChange(live, *pending, admission, signer, error);
  }
  static std::shared_ptr<const std::vector<uint8_t>> StageMapChange(
      const FreshProfileConEpoch::Live& live,
      FreshProfileConEpoch::Pending& pending,
      filesystem::ProfileArtifactAdmission& admission,
      const ConsoleSigningIdentity& signer, std::error_code& error) {
    const auto old = live.header_before()->bytes().first(0xA000);
    std::vector<uint8_t> next(old.begin(), old.end());
    constexpr size_t descriptor_at = offsetof(vfs::XContentContainerHeader, content_metadata) +
        offsetof(vfs::XContentMetadata, volume_descriptor);
    const auto descriptor = pending.facts().logical->descriptor();
    std::copy(descriptor.begin(), descriptor.end(), next.begin() + descriptor_at);
    error = folder_content_detail::SignNativeHeader(next, signer);
    if (error) return {};
    const auto write = admission.header()->Write(0, next);
    if (write.error || write.bytes != next.size()) {
      error = write.error ? write.error : std::make_error_code(std::errc::io_error);
      return {};
    }
    auto change = pending.BindSignedHeader(next, error);
    return change ? admission.header()->SealCanonicalMap(std::move(change), error) : nullptr;
  }
  static filesystem::GpdIntentAttempt StopAfterPublications(
      filesystem::ProfilePublicationIntentStore& store, size_t count) {
    return store.AdvanceArtifacts(count);
  }
  static filesystem::GpdIntentAttempt StopDuringAvatarAssetWrite(
      filesystem::ProfilePublicationIntentStore& store) {
    return store.AdvanceArtifacts(0, true);
  }
  static std::shared_ptr<const vfs::StfsCanonicalMetadataProof> ReadProof(
      std::span<const uint8_t> header,
      const filesystem::ManagedDeviceIdentity& identity,
      const std::filesystem::path& package, std::error_code& error) {
    return FreshProfileConEpoch::ReadMetadataProof(header, identity, package,
                                                   error);
  }
  static std::unique_ptr<FreshProfileConEpoch> Prepare(
      std::shared_ptr<const filesystem::ManagedVolumeAuthority> volume,
      std::shared_ptr<filesystem::SnapshotPublicationSet> members,
      std::filesystem::path package, const std::filesystem::path& physical_header,
      std::span<const uint8_t> metadata, uint64_t birth,
      const ConsoleSigningIdentity& signer, std::error_code& error) {
    return FreshProfileConEpoch::Prepare(
        {std::move(volume), std::move(members), std::move(package)},
        physical_header, metadata, birth, signer, error);
  }
  static std::unique_ptr<FreshProfileConEpoch::Reopened> Open(
      std::shared_ptr<const filesystem::ManagedVolumeAuthority> volume,
      std::shared_ptr<filesystem::SnapshotPublicationSet> members,
      std::filesystem::path package, const std::filesystem::path& physical_header,
      std::span<const uint8_t> certificate, std::error_code& error) {
    return FreshProfileConEpoch::Open(
        {std::move(volume), std::move(members), std::move(package)},
        physical_header, certificate, error);
  }
  static std::unique_ptr<FreshProfileConEpoch::Live> Bind(
      std::shared_ptr<const filesystem::ManagedVolumeAuthority> volume,
      std::shared_ptr<filesystem::SnapshotPublicationSet> members,
      std::filesystem::path package,
      std::shared_ptr<filesystem::ProfileArtifactAdmission> admission,
      std::span<const uint8_t> certificate,std::error_code& error) {
    return FreshProfileConEpoch::BindCurrent(
        {std::move(volume),std::move(members),std::move(package)},
        std::move(admission),certificate,error);
  }
};
} // namespace xe::kernel::xam
