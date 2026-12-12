/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_XAM_INITIAL_PROFILE_CON_HEADER_H_
#define XENIA_KERNEL_XAM_INITIAL_PROFILE_CON_HEADER_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <system_error>
#include <vector>

#include "xenia/kernel/xam/folder_content_header.h"
#include "xenia/vfs/folder_content_package.h"

namespace xe::kernel::xam {

// Bounded byte lane for the installed 17559 profile creator's raw File. The
// caller retains the creation owner, exact File, native mount and I/O receipts,
// and serializes access. This is no authority to mount or checkpoint a device.
// The original constructor has no extra Header in this profile-only path.
class InitialProfileConHeader final {
 public:
  static constexpr size_t kDeclaredBytes = sizeof(vfs::XContentContainerHeader);
  static constexpr size_t kPrefixBytes = sizeof(vfs::XContentHeader);
  static constexpr size_t kMetadataBytes = sizeof(vfs::XContentMetadata);
  static constexpr size_t kAlignedBytes = 0xA000;
  static constexpr size_t kDescriptorPrefixBytes =
      kPrefixBytes + offsetof(vfs::XContentMetadata, volume_descriptor) +
      sizeof(vfs::StfsVolumeDescriptor);
  static_assert(kDescriptorPrefixBytes == 0x39D);

  InitialProfileConHeader(uint64_t xuid, std::array<uint8_t, 5> console_id)
      : expected_{xuid, kProfileTitle, XContentType::kProfile},
        console_id_(console_id) {}
  InitialProfileConHeader(const InitialProfileConHeader&) = delete;
  InitialProfileConHeader& operator=(const InitialProfileConHeader&) = delete;

  filesystem::FileIoResult Write(size_t offset, std::span<const uint8_t> bytes) {
    if (phase_ == Phase::kInitial) {
      // The constructor writes the prefix, metadata and its actual zero
      // padding separately. A skipped pad is not a successful complete write.
      const auto required = initial_next_ == 0 ? kPrefixBytes
          : initial_next_ == kPrefixBytes ? kMetadataBytes
          : initial_next_ == kDeclaredBytes ? kAlignedBytes - kDeclaredBytes : 0;
      if (!required || offset != initial_next_ || bytes.size() != required ||
          (initial_next_ == kDeclaredBytes &&
           !std::ranges::all_of(bytes, [](uint8_t value) { return value == 0; }))) {
        return {Error(std::errc::invalid_argument), 0};
      }
      initial_next_ += bytes.size();
    } else if (phase_ == Phase::kMounted || phase_ == Phase::kCheckpoint) {
      // E60 dirties through the STFS descriptor, so C628 writes the signed
      // 0x39D prefix. With a full dirty Header it writes the declared size.
      // Retain the remaining original metadata and alignment.
      if (offset ||
          (bytes.size() != kDescriptorPrefixBytes && bytes.size() != kDeclaredBytes)) {
        return {Error(std::errc::invalid_argument), 0};
      }
      phase_ = Phase::kCheckpoint;
    } else {
      return {Error(std::errc::operation_canceled), 0};
    }
    std::ranges::copy(bytes, bytes_.begin() + offset);
    return {{}, bytes.size()};
  }

  bool CanMount(const vfs::FolderContentPackage::MountRequest& request) const {
    if (phase_ != Phase::kInitial || initial_next_ != bytes_.size()) {
      return false;
    }
    const auto header = Decode();
    if (!MatchesProfile(header) || header.content_header.licenses[0].licensee_id != UINT64_MAX) {
      return false;
    }
    const auto& metadata = header.content_metadata;
    const uint64_t content = metadata.content_size;
    if (content > UINT64_MAX - 0xFFFFF) {
      return false;
    }
    const uint64_t geometry =
        ((content ? content : uint64_t(0xFFFFF000)) + 0xFFFFF) & ~uint64_t(0xFFFFF);
    // Class 2 here is the kernel create operation. It is not an
    // authentication result on the provisional, possibly zero descriptor.
    return request.signature_class == 2 && request.owner_option <= 1 &&
        request.data_offset == kAlignedBytes &&
        request.context_bytes == kAlignedBytes + 0x192 &&
        request.logical_geometry == geometry && request.content_nonzero == (content != 0) &&
        !std::memcmp(request.descriptor.data(), &metadata.volume_descriptor.stfs,
                    request.descriptor.size());
  }

  // Consume only at successful publication of the actual device and outputs.
  // Prepare failure leaves the exact original raw File staged.
  bool PublishMount(const vfs::FolderContentPackage::MountRequest& request) {
    if (!CanMount(request)) { return false; }
    phase_ = Phase::kMounted;
    return true;
  }

  // Device preparation failed before any checkpoint writes were admitted.
  void AbandonUnpublishedMount() {
    if (phase_ == Phase::kMounted) { phase_ = Phase::kInitial; }
  }

  // The allocation validates the actual bytes and its own extent before
  // binding the signed header. The returned span cannot outlive this handle.
  std::span<const uint8_t> CheckpointBytes(std::error_code& error) const {
    error.clear();
    if (phase_ != Phase::kCheckpoint || !MatchesProfile(Decode())) {
      error = Error(std::errc::operation_not_permitted);
      return {};
    }
    return bytes_;
  }

  // The caller still owes Control 4, raw Flush and final dismount proof. No
  // success is inferred from a CRC, a mount POST, or a single Header write.
  std::vector<uint8_t> CaptureSignedCheckpoint(
      uint64_t data_extent, const ConsoleSigningIdentity::Certificate& trust,
      std::error_code& error) const try {
    const auto checkpoint = CheckpointBytes(error);
    if (checkpoint.empty() || !folder_content_detail::ValidateNativeHeader(
        checkpoint, expected_, data_extent, trust, error)) {
      return {};
    }
    return {checkpoint.begin(), checkpoint.end()};
  } catch (const std::bad_alloc&) {
    error = Error(std::errc::not_enough_memory);
    return {};
  }

  void Cancel() { phase_ = Phase::kCanceled; }

 private:
  enum class Phase { kInitial, kMounted, kCheckpoint, kCanceled };
  static constexpr uint32_t kProfileTitle = 0xFFFE07D1;
  static std::error_code Error(std::errc error) { return std::make_error_code(error); }

  vfs::XContentContainerHeader Decode() const {
    vfs::XContentContainerHeader result{};
    std::memcpy(&result, bytes_.data(), sizeof(result));
    return result;
  }

  bool MatchesProfile(const vfs::XContentContainerHeader& header) const {
    const auto& metadata = header.content_metadata;
    return expected_.xuid && header.content_header.magic == vfs::XContentPackageType::kCon &&
        header.content_header.header_size == kDeclaredBytes &&
        metadata.profile_id == expected_.xuid &&
        metadata.execution_info.title_id == expected_.title_id &&
        metadata.content_type == expected_.content_type && metadata.metadata_version == 2 &&
        metadata.volume_type == vfs::XContentVolumeType::kStfs &&
        std::ranges::equal(metadata.console_id, console_id_);
  }

  const folder_content_detail::PackageIdentity expected_;
  const std::array<uint8_t, 5> console_id_;
  std::array<uint8_t, kAlignedBytes> bytes_{};
  size_t initial_next_ = 0;
  Phase phase_ = Phase::kInitial;
};

}  // namespace xe::kernel::xam
#endif
