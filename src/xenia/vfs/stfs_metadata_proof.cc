/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/vfs/stfs_metadata_proof.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <set>
#include "third_party/mbedtls/include/mbedtls/sha1.h"
#include "xenia/base/host_storage.h"
#include "xenia/vfs/devices/stfs_xbox.h"
namespace xe::vfs {
namespace {
constexpr uint32_t kEnd=0xFFFFFF;
// Each file can consume a partial final block independently. The builder
// bounds total bytes and member count, not ceil(sum(bytes)/4096) alone.
constexpr uint64_t kMaximumBlocks=StfsLogicalSnapshot::kMaximumPayloadBytes/4096+
    StfsLogicalSnapshot::kMaximumMembers+(StfsLogicalSnapshot::kMaximumMembers+63)/64;
constexpr std::array<uint32_t,3> kCoverage{170,28900,4913000};
constexpr std::array<uint8_t,8> kMagic{'S','T','F','S','P','F','0','1'};
uint32_t Get32(const uint8_t* p){return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
void Put32(std::vector<uint8_t>& out,uint32_t v){for(int n=24;n>=0;n-=8)out.push_back(uint8_t(v>>n));}
bool HashMatches(std::span<const uint8_t> bytes,const uint8_t* wanted){
 std::array<uint8_t,20> digest{};
 return !mbedtls_sha1(bytes.data(),bytes.size(),digest.data()) && std::equal(digest.begin(),digest.end(),wanted);
}
std::string Fold(std::string key){for(auto& c:key)if(c>='A'&&c<='Z')c+=32;return key;}
bool Zero(std::span<const uint8_t> bytes){return std::all_of(bytes.begin(),bytes.end(),[](auto v){return !v;});}
}
const StfsCanonicalMetadataProof::Block* StfsCanonicalMetadataProof::BlockAt(uint64_t physical) const {
 const auto at=std::lower_bound(blocks_.begin(),blocks_.end(),physical,
     [](const auto& block,uint64_t value){return block.physical<value;});
 return at!=blocks_.end()&&at->physical==physical?&*at:nullptr;
}
std::vector<uint8_t> StfsCanonicalMetadataProof::Encode() const {
 std::vector<uint8_t> out;out.reserve(52+blocks_.size()*4100);
 out.insert(out.end(),kMagic.begin(),kMagic.end());Put32(out,StfsLogicalSnapshot::kLayoutVersion);
 out.insert(out.end(),descriptor_.begin(),descriptor_.end());Put32(out,uint32_t(blocks_.size()));
 for(const auto& block:blocks_){Put32(out,block.physical);out.insert(out.end(),block.bytes.begin(),block.bytes.end());}
 return out;
}
std::shared_ptr<const StfsCanonicalMetadataProof> StfsCanonicalMetadataProof::Capture(
    const StfsLogicalSnapshot& source,std::error_code& error){
 error.clear();
 try {
  auto out=std::shared_ptr<StfsCanonicalMetadataProof>(new StfsCanonicalMetadataProof);
  out->descriptor_=source.descriptor();
  const auto& d=out->descriptor_;const uint32_t total=Get32(d.data()+28),tables=d[3]|uint32_t(d[4])<<8;
  if(!total || total>kMaximumBlocks || !tables || tables>64){
   error=std::make_error_code(std::errc::bad_message);return {};
  }
  const uint32_t highest=total<=170?0:total<=28900?1:2;
  std::set<uint64_t> selected;
  for(uint32_t level=0;level<=highest;++level)
   for(uint32_t index=0;index<total;index+=kCoverage[level])
    selected.insert(StfsLogicalSnapshot::CanonicalHashBlock(index,level));
  for(uint32_t index=0;index<tables;++index)selected.insert(StfsLogicalSnapshot::CanonicalDataBlock(index));
  for(const auto physical:selected){
   if(physical>UINT32_MAX || physical*4096>source.block_image().size() ||
       source.block_image().size()-size_t(physical*4096)<4096){error=std::make_error_code(std::errc::bad_message);return {};}
   Block block;block.physical=uint32_t(physical);
   std::copy_n(source.block_image().data()+physical*4096,4096,block.bytes.data());out->blocks_.push_back(std::move(block));
  }
  if(!out->Verify(error))return {};
  return out;
 }catch(const std::bad_alloc&){error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
std::shared_ptr<const StfsCanonicalMetadataProof> StfsCanonicalMetadataProof::Decode(
    std::span<const uint8_t> encoded,std::span<const uint8_t> descriptor,std::error_code& error){
 error.clear();
 const auto bad=[&](){error=std::make_error_code(std::errc::bad_message);return std::shared_ptr<const StfsCanonicalMetadataProof>{};};
 if(descriptor.size()!=36 || encoded.size()<52 || encoded.size()>kMaximumProofBytes ||
    !std::equal(kMagic.begin(),kMagic.end(),encoded.begin()) || Get32(encoded.data()+8)!=StfsLogicalSnapshot::kLayoutVersion ||
    !std::equal(descriptor.begin(),descriptor.end(),encoded.begin()+12))return bad();
 const uint32_t count=Get32(encoded.data()+48);
 if(count>(kMaximumProofBytes-52)/4100 || encoded.size()!=52+size_t(count)*4100)return bad();
 try {
  auto out=std::shared_ptr<StfsCanonicalMetadataProof>(new StfsCanonicalMetadataProof);
  std::copy(descriptor.begin(),descriptor.end(),out->descriptor_.begin());out->blocks_.reserve(count);
  for(uint32_t i=0;i<count;++i){
   const auto* p=encoded.data()+52+size_t(i)*4100;Block block;block.physical=Get32(p);
   if(i && block.physical<=out->blocks_.back().physical)return bad();
   std::copy_n(p+4,4096,block.bytes.data());out->blocks_.push_back(std::move(block));
  }
  if(!out->Verify(error))return {};
  return out;
 }catch(const std::bad_alloc&){error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
bool StfsCanonicalMetadataProof::Verify(std::error_code& error){
 const auto bad=[&](){error=std::make_error_code(std::errc::bad_message);return false;};
 const auto& d=descriptor_;const uint32_t total=Get32(d.data()+28),tables=d[3]|uint32_t(d[4])<<8;
 if(d[0]!=36 || d[1] || d[2] || load_uint24_le(d.data()+5) || Get32(d.data()+32) ||
    !total || total>kMaximumBlocks || !tables || tables>64 || total<tables)return bad();
 const uint32_t highest=total<=170?0:total<=28900?1:2;
 std::set<uint64_t> selected;
 for(uint32_t level=0;level<=highest;++level)
  for(uint32_t index=0;index<total;index+=kCoverage[level])
   selected.insert(StfsLogicalSnapshot::CanonicalHashBlock(index,level));
 for(uint32_t index=0;index<tables;++index)selected.insert(StfsLogicalSnapshot::CanonicalDataBlock(index));
 if(blocks_.size()!=selected.size())return bad();
 for(const auto block:selected)if(!BlockAt(block))return bad();
 const auto* root=BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(0,highest));
 if(!root || !HashMatches(root->bytes,d.data()+8))return bad();
 // Every carried hash block must be reachable from the authenticated root.
 // Only this serializer's selected copy0 and exact canonical flags are accepted.
 for(uint32_t level=highest;level>0;--level){
  const uint32_t covered=kCoverage[level-1];
  for(uint32_t index=0;index<total;index+=covered){
   const auto* parent=BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(index,level));
   const auto* child=BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(index,level-1));
   StfsHashTable table;std::memcpy(&table,parent->bytes.data(),sizeof(table));
   const auto& entry=table.entries[(index/covered)%170];
   if(uint32_t(entry.info_raw)!=0x80000000u || !HashMatches(child->bytes,entry.sha1))return bad();
  }
  for(uint32_t index=0;index<total;index+=kCoverage[level]){
   StfsHashTable table;std::memcpy(&table,BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(index,level))->bytes.data(),sizeof(table));
   const auto used=std::min<uint32_t>(170,(total-index+covered-1)/covered);
   if(uint32_t(table.num_blocks)!=std::min(kCoverage[level],total-index) || !Zero(table.padding))return bad();
   for(uint32_t j=used;j<170;++j)if(!Zero(std::span(reinterpret_cast<const uint8_t*>(&table.entries[j]),sizeof(StfsHashEntry))))return bad();
  }
 }
 // FileTable block bytes are authenticated by their L0 entries. No regular
 // member block is present or read during metadata decoding.
 for(uint32_t index=0;index<tables;++index){
  StfsHashTable hashes;std::memcpy(&hashes,BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(index,0))->bytes.data(),sizeof(hashes));
  if(!HashMatches(BlockAt(StfsLogicalSnapshot::CanonicalDataBlock(index))->bytes,hashes.entries[index%170].sha1))return bad();
 }
 std::set<std::string> names;uint32_t cursor=tables;uint64_t payload=0;bool ended=false;
 for(uint32_t index=0;index<tables*64;++index){
  const auto* block=BlockAt(StfsLogicalSnapshot::CanonicalDataBlock(index/64));
  StfsDirectoryEntry entry;std::memcpy(&entry,block->bytes.data()+(index%64)*sizeof(entry),sizeof(entry));
  if(!entry.flags.name_length){
   if(!Zero(std::span(reinterpret_cast<const uint8_t*>(&entry),sizeof(entry))))return bad();
   ended=true;continue;
  }
  if(ended || rows_.size()>=StfsLogicalSnapshot::kMaximumMembers || entry.flags.name_length>40 || entry.flags.contiguous)return bad();
  const auto n=entry.flags.name_length;
  if(!Zero(std::span(reinterpret_cast<const uint8_t*>(entry.name)+n,40-n)))return bad();
  std::string name(entry.name,n);
  if(name=="." || name==".." || std::any_of(name.begin(),name.end(),[](unsigned char c){return c<0x20||c>0x7E||c=='/'||c=='\\'||c==':';}))return bad();
  const uint16_t parent=entry.directory_index;
  if(parent!=0xFFFF && (parent>=rows_.size() || !rows_[parent].directory))return bad();
  Row row;row.relative=parent==0xFFFF?std::filesystem::path(name):rows_[parent].relative/name;
  const auto spelling=row.relative.generic_string();
  if(spelling.size()>4096 || (!rows_.empty() && rows_.back().relative.generic_string()>=spelling) || !names.insert(Fold(spelling)).second)return bad();
  row.directory=entry.flags.directory;row.size=entry.length;row.entry_index=index;
  row.block_count=entry.valid_data_blocks();row.start_block=entry.start_block_number();
  row.metadata={row.relative,entry.create_date,entry.create_time,entry.modified_date,entry.modified_time};
  std::error_code time_error;if(!row.metadata.FileTimes(time_error))return bad();
  const uint32_t count=uint32_t((uint64_t(row.size)+4095)/4096);
  if((row.directory&&row.size) || row.block_count!=count || entry.allocated_data_blocks()!=count ||
      row.start_block!=(count?cursor:kEnd) || count>total-cursor)return bad();
  cursor+=count;payload+=row.size;if(payload>StfsLogicalSnapshot::kMaximumPayloadBytes)return bad();
  by_name_.emplace(Fold(spelling),rows_.size());rows_.push_back(std::move(row));
 }
 if(cursor!=total || tables!=std::max<size_t>(1,(rows_.size()+63)/64))return bad();
 // Canonical allocation/next words are authenticated too. Each file owns one
 // finite exact range; unrelated chains or spare allocation refuse.
 std::vector<uint32_t> next(total,kEnd);
 for(uint32_t i=0;i+1<tables;++i)next[i]=i+1;
 for(const auto& row:rows_)for(uint32_t i=0;i+1<row.block_count;++i)next[row.start_block+i]=row.start_block+i+1;
 for(uint32_t start=0;start<total;start+=170){
  StfsHashTable table;std::memcpy(&table,BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(start,0))->bytes.data(),sizeof(table));
  const auto used=std::min<uint32_t>(170,total-start);
  if(uint32_t(table.num_blocks) || !Zero(table.padding))return bad();
  for(uint32_t i=0;i<used;++i)if(uint32_t(table.entries[i].info_raw)!=(0x80000000u|next[start+i]))return bad();
  for(uint32_t i=used;i<170;++i)if(!Zero(std::span(reinterpret_cast<const uint8_t*>(&table.entries[i]),sizeof(StfsHashEntry))))return bad();
 }
 error.clear();return true;
}
const StfsCanonicalMetadataProof::Row* StfsCanonicalMetadataProof::Find(const std::filesystem::path& relative) const {
 // Native lookup folds ASCII only. Do not normalize traversal or guess a root.
 if(relative.empty() || relative.is_absolute() || relative.has_root_name())return nullptr;
 for(const auto& part:relative)if(part=="."||part=="..")return nullptr;
 const auto wanted=Fold(relative.generic_string());
 const auto at=by_name_.find(wanted);
 return at==by_name_.end()?nullptr:&rows_[at->second];
}
std::error_code StfsCanonicalMetadataProof::VerifyMemberBlock(const std::filesystem::path& relative,
    uint32_t ordinal,std::span<const uint8_t> bytes) const {
 const auto* row=Find(relative);
 if(!row || row->directory || ordinal>=row->block_count || bytes.size()!=4096)return std::make_error_code(std::errc::invalid_argument);
 const auto logical=row->start_block+ordinal;StfsHashTable table;
 std::memcpy(&table,BlockAt(StfsLogicalSnapshot::CanonicalHashBlock(logical,0))->bytes.data(),sizeof(table));
 if(!HashMatches(bytes,table.entries[logical%170].sha1) ||
    (ordinal+1==row->block_count && row->size%4096 && !Zero(bytes.subspan(row->size%4096))))
  return std::make_error_code(std::errc::bad_message);
 return {};
}

std::shared_ptr<const StfsCanonicalMetadataView> StfsCanonicalMetadataView::BindSource(
    std::shared_ptr<const StfsCanonicalMetadataProof> proof,
    std::shared_ptr<const filesystem::HostStorageContentLayout::Binding> binding,std::error_code& error){
 error.clear();
 if(!proof || !binding){error=std::make_error_code(std::errc::permission_denied);return {};}
 constexpr size_t offset=offsetof(XContentContainerHeader,content_metadata)+offsetof(XContentMetadata,volume_descriptor);
 const auto header=binding->header_bytes();
 if(header.size()<offset+36 || !std::equal(proof->descriptor().begin(),proof->descriptor().end(),header.begin()+offset)){
  error=std::make_error_code(std::errc::bad_message);return {};
 }
 const auto& entries=binding->entries();size_t row=0;
 for(const auto& entry:entries){
  if(entry.relative.empty())continue;
  const auto* value=proof->Find(entry.relative);
  if(!value || value->relative!=entry.relative || value->directory!=entry.directory || (!entry.directory && value->size!=entry.bytes)){
   error=std::make_error_code(std::errc::state_not_recoverable);return {};
  }
  ++row;
 }
 if(row!=proof->rows().size()){error=std::make_error_code(std::errc::state_not_recoverable);return {};}
 try {auto out=std::shared_ptr<StfsCanonicalMetadataView>(new StfsCanonicalMetadataView);
  out->proof_=std::move(proof);out->binding_=std::move(binding);return out;
 }catch(const std::bad_alloc&){error=std::make_error_code(std::errc::not_enough_memory);return {};}
}
std::shared_ptr<const StfsCanonicalMetadataView> StfsCanonicalMetadataView::Bind(
    std::shared_ptr<const StfsCanonicalMetadataProof> proof,const filesystem::HostStorageContentLayout::Guard& guard,std::error_code& error){
 return BindSource(std::move(proof),guard.binding(),error);
}
std::shared_ptr<const StfsCanonicalMetadataView> StfsCanonicalMetadataView::Bind(
    std::shared_ptr<const StfsCanonicalMetadataProof> proof,std::shared_ptr<const filesystem::HostStorageRoot> source,
    const std::filesystem::path& package,const filesystem::HostStorageContentSnapshot& snapshot,
    const filesystem::HostStorageSnapshotBatch& batch,std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,std::error_code& error){
 auto binding=filesystem::HostStorageContentLayout::BindWithSnapshot(std::move(source),package,snapshot,batch,std::move(header),error);
 return error?nullptr:BindSource(std::move(proof),std::move(binding),error);
}
const StfsCanonicalMetadataProof::Row* StfsCanonicalMetadataView::Find(const std::filesystem::path& relative) const {return proof_->Find(relative);}
std::shared_ptr<const StfsCanonicalMetadataView> StfsCanonicalMetadataView::Bind(
    std::shared_ptr<const StfsCanonicalMetadataProof> proof,std::shared_ptr<const filesystem::HostStorageRoot> source,
    const std::filesystem::path& package,const filesystem::HostStorageSnapshotBatch& batch,
    std::shared_ptr<const filesystem::HostStorageSnapshotToken> header,std::error_code& error) {
 auto binding=filesystem::HostStorageContentLayout::BindWithOwnSnapshot(
     std::move(source),package,batch,std::move(header),error);
 return error?nullptr:BindSource(std::move(proof),std::move(binding),error);
}
bool StfsCanonicalMetadataView::MatchesMemberSource(const filesystem::HostStorageRoot& source) const {return binding_->MatchesMemberSource(source);}
bool StfsCanonicalMetadataView::MatchesRevision(
    const StfsCanonicalMetadataView& other,
    const filesystem::HostStorageRoot& member) const {
  if (!MatchesMemberSource(member) || !other.MatchesMemberSource(member)) {
    return false;
  }
  const auto& header = binding_->header_info();
  const auto& other_header = other.binding_->header_info();
  return header.filesystem_id == other_header.filesystem_id &&
         header.file_id == other_header.file_id &&
         std::ranges::equal(binding_->header_bytes(),
                            other.binding_->header_bytes()) &&
         binding_->entries() == other.binding_->entries();
}
bool StfsCanonicalMetadataView::MatchesMemberFile(
    const std::filesystem::path& relative,
    const filesystem::FileHandleInfo& actual) const {
  if (actual.filesystem_id != binding_->header_info().filesystem_id) return false;
  for (const auto& expected : binding_->entries()) {
    if (expected.relative != relative) continue;
    return expected.file == actual.file_id &&
           expected.directory == actual.directory &&
           (expected.directory ||
            (actual.regular && expected.bytes == actual.size));
  }
  return false;
}
} // namespace xe::vfs
