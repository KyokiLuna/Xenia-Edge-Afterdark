/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/vfs/stfs_transfer_source.h"

#include <charconv>
#include <iterator>
#include <utility>

#include "xenia/base/math.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/host_storage_errors.h"

namespace xe::vfs {
namespace {

using RawPackageInput = filesystem::ContentMutationOwner::RawPackageInput;

// Let the existing native header parser read this same owned byte source. No
// VFS mount is published and no pathname or contained file is reopened.
class TransferHeaderBacking final : public XContentReadBacking {
 public:
  explicit TransferHeaderBacking(const RawPackageInput& input)
      : XContentReadBacking(input.size()), input_(input) {}

  std::optional<std::vector<filesystem::GuestHostBacking>> GuestBackings()
      const override {
    return std::nullopt;
  }

  std::error_code error() const { return error_; }

 protected:
  X_STATUS ReadPartial(size_t offset, std::span<uint8_t> output,
                       size_t* transferred) const override {
    const auto result = input_.Read(offset, output);
    *transferred = result.bytes;
    error_ = result.error;
    return error_ ? HostStorageError(error_) : X_STATUS_SUCCESS;
  }

 private:
  const RawPackageInput& input_;
  mutable std::error_code error_;
};

// Match the destination owner's one private staged primary, while borrowing the
// same authenticated source read for the full synchronous transaction.
class PackedTransferInput final : public filesystem::ContentPackageStreamSource,
                                  public filesystem::ContentPackageTransferReader {
 public:
  explicit PackedTransferInput(const StfsTransferSource& source)
      : source_(source), row_{filesystem::content_mutation_wire::kPackedStageMember,
                              source.size(), false} {}
  std::span<const filesystem::ContentPackageStreamMember> members() const override {
    return {&row_, 1};
  }
  filesystem::FileIoResult Read(size_t member, uint64_t offset,
                                std::span<uint8_t> output) override {
    if (member) {
      return {std::make_error_code(std::errc::invalid_argument), 0};
    }
    return source_.Read(offset, output);
  }
  std::error_code CheckCurrent() const override { return source_.CheckCurrent(); }
  filesystem::FileHandle* BorrowTransferMember(
      size_t member, std::error_code& error) override {
    if (member) {
      error = std::make_error_code(std::errc::invalid_argument);
      return nullptr;
    }
    return source_.BorrowPrimaryForProgress(error);
  }

 private:
  const StfsTransferSource& source_;
  const filesystem::ContentPackageStreamMember row_;
};

bool MatchesPhysicalIdentity(const std::filesystem::path& package,
                             const XContentMetadata& metadata) {
  if (std::distance(package.begin(), package.end()) != 4) {
    return false;
  }
  auto field = package.begin();
  const auto matches = [&](auto expected) {
    const auto text = (field++)->string();
    decltype(expected) value = 0;
    const auto read =
        std::from_chars(text.data(), text.data() + text.size(), value, 16);
    return read.ec == std::errc{} && read.ptr == text.data() + text.size() &&
           value == expected;
  };
  return matches(metadata.profile_id.get()) &&
         matches(metadata.execution_info.title_id.get()) &&
         matches(uint32_t(metadata.content_type.get()));
}

}  // namespace

StfsTransferSource::StfsTransferSource(std::unique_ptr<RawPackageInput> input)
    : input_(std::move(input)) {}

StfsTransferSource::~StfsTransferSource() = default;

std::unique_ptr<StfsTransferSource> StfsTransferSource::Open(
    filesystem::ContentMutationOwner& source,
    std::shared_ptr<const filesystem::HostStorageRoot> selected_root,
    const std::filesystem::path& package, std::error_code& error) {
  auto input =
      source.CaptureRawPackageInput(package, std::move(selected_root), error);
  if (!input) {
    return {};
  }
  const TransferHeaderBacking backing(*input);
  const auto header = XContentContainerDevice::ReadContainerHeader(backing);
  if (!header || !header->content_header.is_magic_valid()) {
    error = backing.error() ? backing.error()
                            : std::make_error_code(std::errc::bad_message);
    return {};
  }

  const auto& metadata = header->content_metadata;
  if (metadata.volume_type != XContentVolumeType::kStfs ||
      metadata.data_file_count || metadata.data_file_size) {
    error = std::make_error_code(std::errc::operation_not_supported);
    return {};
  }
  const uint64_t header_size = header->content_header.header_size;
  constexpr uint64_t kBlock = XContentContainerDevice::kBlockSize;
  const auto header_extent = xe::round_up(header_size, kBlock);
  const auto& descriptor = metadata.volume_descriptor.stfs;
  const uint32_t blocks = descriptor.total_block_count;
  const uint32_t table = descriptor.file_table_block_count;
  if (!MatchesPhysicalIdentity(input->package(), metadata) ||
      header_size < sizeof(*header) || header_extent >= input->size() ||
      descriptor.descriptor_length != sizeof(descriptor) || !table ||
      table > blocks || descriptor.file_table_block_number() >= blocks ||
      blocks > (input->size() - header_extent) / kBlock) {
    error = std::make_error_code(std::errc::bad_message);
    return {};
  }
  if ((error = input->CheckCurrent())) {
    return {};
  }
  return std::unique_ptr<StfsTransferSource>(
      new StfsTransferSource(std::move(input)));
}

const filesystem::content_mutation_wire::Identity&
StfsTransferSource::source_identity() const {
  return input_->source_identity();
}

const std::filesystem::path& StfsTransferSource::package() const {
  return input_->package();
}

uint64_t StfsTransferSource::source_file() const {
  return input_->primary_file();
}

uint64_t StfsTransferSource::size() const { return input_->size(); }

StfsTransferSource::CopyPublication StfsTransferSource::CopyTo(
    filesystem::ContentMutationOwner& destination,
    std::shared_ptr<const filesystem::HostStorageRoot> selected_destination,
    const std::atomic<bool>* canceled, std::atomic<uint64_t>* progress,
    filesystem::ContentPackageTransferObserver* observer) const {
  if (destination.wire_identity_ == source_identity()) {
    CopyPublication refused;
    refused.receipt.error = std::make_error_code(std::errc::file_exists);
    return refused;
  }
  PackedTransferInput input(*this);
  return destination.CreatePackedStreamWithCustody(
      package(), input, std::move(selected_destination), canceled, progress,
      UINT64_MAX, 0, observer);
}

std::error_code StfsTransferSource::CheckCurrent() const {
  return input_->CheckCurrent();
}

filesystem::FileHandle* StfsTransferSource::BorrowPrimaryForProgress(
    std::error_code& error) const {
  error = input_->CheckCurrent();
  return error ? nullptr : input_->file_.get();
}

filesystem::FileIoResult StfsTransferSource::Read(
    uint64_t offset, std::span<uint8_t> output) const {
  return input_->Read(offset, output);
}

}  // namespace xe::vfs
