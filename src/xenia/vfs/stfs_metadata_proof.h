/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_VFS_STFS_METADATA_PROOF_H_
#define XENIA_VFS_STFS_METADATA_PROOF_H_
#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <system_error>
#include <vector>
#include "xenia/vfs/stfs_metadata.h"
namespace xe::vfs {
class HostPathDevice;
class StfsCanonicalMetadataTestAccess;
// Format proof only. The expected descriptor MUST come from the owner's
// authenticated signed Header. Neither decoding nor equal bytes admit a
// source, import an arbitrary native layout, or grant publication/control.
class StfsCanonicalMetadataProof final {
 public:
  struct Row {
    std::filesystem::path relative;
    bool directory=false;
    uint32_t size=0,entry_index=0,start_block=0,block_count=0;
    StfsSnapshotMetadata metadata;
  };
  static constexpr size_t kMaximumProofBytes=2*1024*1024;
  static std::shared_ptr<const StfsCanonicalMetadataProof> Capture(
      const StfsLogicalSnapshot&,std::error_code&);
  static std::shared_ptr<const StfsCanonicalMetadataProof> Decode(
      std::span<const uint8_t> encoded,
      std::span<const uint8_t> authenticated_descriptor,std::error_code&);
  std::vector<uint8_t> Encode() const;
  const auto& rows() const {return rows_;}
  const auto& descriptor() const {return descriptor_;}
  const Row* Find(const std::filesystem::path&) const;
  // Lazy integrity of one SAME-epoch logical data block, including the final
  // block's actual zero padding. Caller owns the file/read/source lifetime.
  // This neither reads the backing nor changes a guest IO result.
  std::error_code VerifyMemberBlock(const std::filesystem::path&,uint32_t,
                                   std::span<const uint8_t> padded_block) const;
 private:
  struct Block {uint32_t physical=0;std::array<uint8_t,4096> bytes{};};
  StfsCanonicalMetadataProof()=default;
  bool Verify(std::error_code&);
  const Block* BlockAt(uint64_t) const;
  std::array<uint8_t,36> descriptor_{};
  std::vector<Block> blocks_;
  std::vector<Row> rows_;
  std::map<std::string,size_t,std::less<>> by_name_;
};

// One source/Header epoch's read-only metadata. The short source binding has
// already joined the complete census and Header under one real native guard.
// Long custody contains ordinary source/pins and immutable values only: no
// Header/member/CM reservations. Actual device epoch Apply replaces/revokes
// this view; queries perform no stat, payload hash, census or source lookup.
class StfsCanonicalMetadataView final {
 public:
  const StfsCanonicalMetadataProof::Row* Find(const std::filesystem::path&) const;
  bool MatchesMemberSource(const filesystem::HostStorageRoot&) const;
  bool MatchesRevision(const StfsCanonicalMetadataView&,
                       const filesystem::HostStorageRoot& member) const;
  // Cached identity from the admitted whole census, compared with this actual
  // retained descriptor observation. Equal bytes or a pathname are insufficient.
  bool MatchesMemberFile(const std::filesystem::path&,
                         const filesystem::FileHandleInfo&) const;
  const auto& proof() const {return proof_;}
 private:
  friend class xe::kernel::xam::FreshProfileConEpoch;
  friend class xe::kernel::xam::NativeFolderContent;
  friend class HostPathDevice;
  friend class StfsCanonicalMetadataTestAccess;
  static std::shared_ptr<const StfsCanonicalMetadataView> Bind(
      std::shared_ptr<const StfsCanonicalMetadataProof>,
      const filesystem::HostStorageContentLayout::Guard&,std::error_code&);
  // Actual warm PIS after-batch only; no second physical census or payload
  // pass beneath its held guard. The whole owner still proves the native
  // signed Header and exact immutable output revisions before calling.
  static std::shared_ptr<const StfsCanonicalMetadataView> Bind(
      std::shared_ptr<const StfsCanonicalMetadataProof>,
      std::shared_ptr<const filesystem::HostStorageRoot> ordinary_source,
      const std::filesystem::path& exact_package,
      const filesystem::HostStorageContentSnapshot& successor,
      const filesystem::HostStorageSnapshotBatch&,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken>,std::error_code&);
  static std::shared_ptr<const StfsCanonicalMetadataView> BindSource(
      std::shared_ptr<const StfsCanonicalMetadataProof>,
      std::shared_ptr<const filesystem::HostStorageContentLayout::Binding>,std::error_code&);
  // Final actual whole-after batch, with no artificial next Header stage or
  // inactive member successor created only to obtain metadata proof.
  static std::shared_ptr<const StfsCanonicalMetadataView> Bind(
      std::shared_ptr<const StfsCanonicalMetadataProof>,
      std::shared_ptr<const filesystem::HostStorageRoot>,const std::filesystem::path&,
      const filesystem::HostStorageSnapshotBatch&,
      std::shared_ptr<const filesystem::HostStorageSnapshotToken>,std::error_code&);
  StfsCanonicalMetadataView()=default;
  std::shared_ptr<const StfsCanonicalMetadataProof> proof_;
  std::shared_ptr<const filesystem::HostStorageContentLayout::Binding> binding_;
};
} // namespace xe::vfs
#endif
