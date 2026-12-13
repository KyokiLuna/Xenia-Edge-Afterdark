/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#include "xenia/kernel/native_media_contract.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <limits>
#include <utility>
#include "xenia/base/byte_order.h"
#include "xenia/base/memory.h"
#include "xenia/base/string.h"
namespace xe::kernel {
namespace {
constexpr NativeMediaQueryFamily kQueryFamilies[] = {
    {kNativeMediaQueryInit, kNativeMediaQueryRead, kNativeMediaQueryClose,
     kNativeMediaQueryBytes, kNativeMediaRowBytes, 8},
    {kNativeMediaPictureQueryInit, kNativeMediaPictureQueryRead,
     kNativeMediaPictureQueryClose, kNativeMediaPictureQueryBytes,
     kNativeMediaPictureRowBytes, 7},
};
constexpr NativeMediaQueryFamily kVideoFamily{
    NativeMediaDashVideoQuery::kInit, NativeMediaDashVideoQuery::kRead,
    NativeMediaDashVideoQuery::kClose, NativeMediaDashVideoQuery::kWorkspaceBytes,
    NativeMediaDashVideoQuery::kRowBytes, 7};
using MusicQuery = NativeMediaDashMusicQuery;
constexpr NativeMediaQueryFamily kSongFamily{
    MusicQuery::kSongInit, MusicQuery::kSongRead, MusicQuery::kSongClose,
    MusicQuery::kSongWorkspaceBytes, MusicQuery::kSongRowBytes, 7};
using MusicPlaylist = NativeMediaDashMusicPlaylist;
constexpr NativeMediaQueryFamily kMusicPlaylistFamily{
    MusicPlaylist::kInit, MusicPlaylist::kRead, MusicPlaylist::kClose,
    MusicPlaylist::kWorkspaceBytes, MusicPlaylist::kRowBytes, 3};
constexpr NativeMediaCodeProfile kCode[]={
    {0x819CF4A0,12,"b626c3d67264c6d5eeb83b7ce2777211415982a7c53e0b883e43eb1e9ae1ee67"},
    {0x819CF4D8,124,"87cf2614d7cfc68f9a85a38358b3fbb7d2b4771a24c5f146feff01ccbd1c303d"},
    {0x819D69B0,68,"545a8a8c44d74f287616935bf54c6f0152220b2b4ed0f4191951888d52c219e2"},
    {0x81860E98,192,"58c160ae1228ab6770707af653320ded7300de020bca44510dbcc042c25614f3"},
    {0x818613D0,32,"05a1643db51ca9e7dbae753d5e9f974b7c38629977f9eb6d83a02e79f0b8140c"},
    {0x81861750,32,"1f044a6c2d0212cc0199221e326a081595b353be0f0938db55f4f800cd631f0e"},
    {0x819CF4C0,20,"43ac24d1bbb326ce7ef34c8b20d1d6084fe55df1f51cf81172fe8c6d081be6ca"},
    {0x818610E8,192,"2f958a656d21250af3d8ec2858b641973c9e012e7dc73377e6945c86eef1994e"},
    {0x818611A8,96,"438346058b919c575100b7281ac6426a298e57dd60a4560f8bc80452553c1025"},
    {0x81863130,196,"8878bb9afc180f84cd03b8b1eef3029a8e8445cf9e70f00d54dfe7cb833f1ac7"},
    {0x81863508,96,"6b2e044c010ac3eb91691b7ed545cfa3c2892960ac6fde6600e0b7f9462662a6"},
    {0x8187A5D8,196,"bf451e9c4cde8f1089d949115f329461b894feb36ac6d35c241df02dab1da531"},
    {0x8187F310,176,"b6f3904e127ab42bb42eebfe03f266ed270e6371af3d38be3759539d1bae8990"},
    {0x8187F3C0,76,"25b17dd563baaada3c8c538b93200061e56424283ac77ed3504cc74469b79133"},
    {0x81880538,204,"c64ceac12279092100120b58d79c0aec7d26d1e5e01666da4ce39ff2fb070a81"},
    {0x81885DD0,100,"651f05c93daeb77ce676f5097c7b74a4cec906f15a6b83e9ef5468042b79ace7"},
    {0x819CF630,236,"008006569ab66ff7143b4e0f7d418de7bc9495bf79a378eff2ee58d9c19e1ebc"},
    {0x819CF7E8,276,"dcd84c30ae43636f0ea4fea143b0f42dacd634b7ffa6e794a359a0c3af2e1e1d"},
    {0x819CF900,188,"ce0f72337fbd431d002a42062162f47b1f09e20a2d399d8522681fe7f16dcbeb"},
    {0x819CFB80,64,"f3334c3b47b4f9c3bc36f48806678ea5d047f65351a0eaf0303d7086f8cea99d"},
    {0x819D6A30,116,"47d0f4e62e153cdb8547f4ef690ddeacd2411be89eacd4ef3a250c8faa5d78c5"},
    {0x816F0F78,200,"7845482a8c323e655b579879e48561d1a076a01c8327ceee3928b4c8de083e9f"},
    {0x816F1040,48,"afbb46e42943a25e0349b6c2ed591918284e1efb0bc7e60eec1ce83274cb7dba"},
    {0x816F1070,396,"a74b6069229dd63dd3d4f7bfe6b47c97fea3ae4760c6b1c420b4d5a76c17684f"},
    {0x816F1200,184,"82ff73cdeb1bd4af925740a938ebc5c9aef65ee95f43cd5dbc5493a07376de77"},
    {0x816F0F30,72,"3549385979932232442376c3bb07fc90c061b3e43dec7ade36f42930026f0748"},
    {0x816E6B10,4,"daed2a4b8232a23602e84aac7b72cde141e560de5686da79b721bb5dcbfd41ff"},
    {0x816E6CE0,100,"4d84cea1d88a6f3fea39a8a38744a5148615e2a54ec20c53ec67ef66d8a8db88"},
    {0x816A2FF8,300,"ba25abae13eded052f59a02e329eba7add73e847ea975cc67b2eeac809fd9754"},
    {0x816A2F88,108,"54aa9344cb2e1d5b8b6999a513a4356308f1b87452aefe73d1ad574b4b2b3e74"},
    {0x816A2B90,116,"3dfc6fc1d67c11edbebfa7dbcf4a547ac510bb742d6c567fc6ef5a00d70b0bf8"},
    {0x816A29C0,136,"c2eba3f74a1f3c6c838caf8c35345c5dd68f63e3bb20335c06dad73dcaf8c1ce"},
    {0x818C97F8,252,"3ede835b749be139396bbd94de575598ab964f3e6a7f29a03bc9e4f7f66e01e1"},
    {0x81706700,56,"0a048c63701ca690fcdab9b6568f497ed24152eeb4b0ecf4959a5c665b26b485"},
    {0x816A2F80,8,"63324809f1fc1f0af90fe10acf82eb80b80f5852144749f4a1341a5a4890a292"},
    {0x816A2CF0,656,"e00dfeaa77f3f52c68a5f89f5bea3f6a259c38f2fb3e15ae02f922803f75339a"},
    {0x816A26F8,352,"b1af64f353766148e34db02ed938743371561d2ff3d694bb5a8209e5c205051a"},
    {0x816A2588,364,"cb8e83d7817263c223f0ac9719175540bbd78746a39ce1b5a38221550bf953d1"},
    {0x816A2A48,128,"7ebaa0f5422b037352ac5cfb6a5bd2a3954d4e6fdc3901d5e00a9f0d3c4f053d"},
    {0x816A2C80,108,"21da95341366e83781ab2e46696f0c04afa43d71ae7c11f91dc8e108d1b1db94"},
    {0x8187AE98,500,"10719a8a199fab0c595e7988fa8b1f9db53914a569c2d08cc76e4d056b384e80"},
    {0x818621F0,80,"cad803dfa465aeb989dbaba032b13734845d90b63f4cfc69e6983d09c36b4395"},
    {0x81862318,140,"ee8019541a28620a4d2de9c2b4029a502eca9732f3628c4fcffcfe84eabc4ffd"},
    {0x81862240,216,"dbc0c523cb13528347eac9edda81e53b0e7007f6adc7921d9b10d9b119282605"},
    {0x8187EA98,52,"d17381aa046360712db992bc3053a894e803db48b2d99f008b41afed2872fdc5"},
    {0x818625A0,96,"457c56609db2e1890fb2e8d49c23f9dd1368eaf783c1fba4a1a33487d7474f12"},
    {0x81703410,328,"b66a1f979cef85a62d0733dbab132330da58e2892a8b5c367b3408033c1f0a35"},
    {0x81706738,120,"7c29ce339ccfe8aaf8c7f4cfbc18229162c5136032046cb0163ca1cd4fb6f6fc"},
    {0x816FF868,316,"93a4a1f1350a2eb9e9a79b51fb6ea38b0bc4ac35bfb323d821e3523f31c2c8fc"},
    {0x81706478,644,"ca6b952d86f37408cf0128888b5dcde25ff08dac43abf751b4042fc336866c66"},
    {0x81703738,1476,"534ae4c07ee31f4885e5c296c657aaaea8a0fe3b0fa8c85f2939c6370bc1c37f"},
    {0x81702370,216,"9c4f75c5a61a8b248bded46ee00c68dae00f733548f5fb0c639f8a8f73b45d9a"},
    {0x81702448,216,"8283412295eae38123ece04385a2472cb0779cf4b3573d8fd638b836ea811624"},
    {0x81865160,200,"76ecaf588eff5ac71a639ca213e65d7791d5181f1e634b637766f8e32850bb77"},
    {0x81865B18,200,"dabc855a518451e0c7a2d5ab9de01bfdb22832b963de76342033dd03700755fc"},
    {0x81865F40,96,"d0cc056c6e20c06cd574c268de42f7d0df8bb41548f16c118cfa6e7ca6b5efa6"},
    {0x81866BD8,192,"a6bd067feed09c464bf321ecd754f23fa2337e7741ae7a91060a725843a929a8"},
    {0x8186AA30,248,"c456ffc4e87679328295eb0c473aca947584f3c921a46470d7578d045c4f49af"},
    {0x81862BB0,108,"f6bd793223f295bf05160b2b6f7196350f50609d3836cd0cdd8a4106bed01a89"},
};
// Additional original bodies used only by the gated TITLE read path.
constexpr NativeMediaCodeProfile kTitleReadCode[] = {
    {0x81705168, 0x3BC, "72d4e0c074e30ecb076316280d52b74611818c67e3ce8904e1b9674eb283607b"},
    {0x816FFC20, 0xD8, "4910255ec0ec2896f9057a3f8fa2b817d466899b3bd7c5cf7ae79bf596b53cc5"},
    {0x81701D48, 0x138, "6d41b63f5d56bb0cc6bc0d0fd436207cb7b2957f8de129f0bbd588a550931c0d"},
    {0x817067B0, 0x14, "b4a8afde1ad96c6c32c4814a4dc3539cce9cef761e07e5e4c663e981a8800259"},
    {0x81704D90, 0x50, "f3cba5c7983a9dda8d6aa97b85fd2c108bbf943b325c698610317c53a789a939"},
    {0x81704900, 0x340, "082b4ede07618d092d02707ac291052f87e1e0e45a909623adace6177d3bee77"},
    {0x817031B0, 0x78, "6d0ed48069ed6ce87e63344c27c6dad244c9bb7b1fa7e65b13e6a87d14c96cc6"},
    {0x81703EB0, 0x58, "5699a341d753a071c2b6306c8a811d49fca4b53876bcef89d3d723086328cbf2"},
    {0x81704010, 0x70, "5bb41334d4d34941b4e584e7682ae1b592abb6e833b749e2519c82e5c09ab34c"},
    {0x81703F10, 0x60, "34b7eb943d5d5f585b6d0020865b2f4588c586ea1aa57bd9982efee35f613d46"},
    {0x81703F70, 0x50, "8751c778c52c5a2629cc358f0e4b5860ec9609c97adcf15297d4ef1ff35a94c7"},
    {0x81703FC0, 0x50, "354a0497acf04b0858b22c7b7be82905bde781f2108fe4b4c8c91d6f59f4cfef"},
    {0x81703E58, 0x58, "0d98d79661aac863890315c628e4f72da015fd45057903c112d3f56a7982d809"},
    {0x817004C8, 0x68, "34b2d8b90842f48834ebea1d18b53900b195a88a318450ddfae52f83141c0e0c"},
    {0x81706090, 0x3E8, "32ac9c748ee605914e982f3466d84cdebc7f736db954bd092327ea4db8f16d85"},
    {0x81706FE0, 0xB8, "24a40e42b0751b4873f0fe73dfaa076e1437f661bd390f1ac9ded42288de8de3"},
    {0x817000B8, 0x8C, "f49620ff7942e01c979c465629fe80118d65da370774f57bc83f1f80a6553eda"},
    {0x81707438, 0x88, "410e01fe71dcf8ea8453103d5348e6e1449d2c6d9d12d0a374e689e322da98cf"},
    {0x816FFF58, 0x60, "bb78750b3bdca74a1666576bb464c7f0ea53d68d3dd94060ab9837e1ff6de19b"},
    {0x81704220, 0x138, "583b3b78efbbdc47d981c9cbdaee1406b9961f318bb2bf0f65a67e03f2bf5264"},
    {0x81700198, 0x7C, "2ca17de83209c471d38438f75c307983f51d431d5a1cba63cfa9793def2c53a4"},
    {0x81700148, 0x48, "e2170e197a863f5c7781a38dd8c60fc4df5d914d495814de04c9b435a5db994a"},
    {0x81702080, 0xA0, "4cbb6033d337c60e2aed5877154b0901265630041bdbfcc43577cf048ca0a0e3"},
    {0x81702120, 0x4C, "d1337ec2e4cbf0ba99829e2779414182f062503be5a15a95cb202f0da90df26c"},
    {0x81861420, 0x18, "495de49f07e776ea13001a669b794e9ae4b3eb133469c0ee09abce0de4f8107e"},
    {0x81704C40, 0x14C, "40a615176c070ac34dc4d4ec9db946675f8e308546102471111da85c04d5b48c"},
    {0x817043C0, 0x148, "968fcade1cb8c79a5dab28a1282b63aedab6156bb15a9e579fd8350ddc29f5f0"},
    {0x81700918, 0x70, "993ce811a473379eff4c9fe30b77bf66fb9045993491899403e9afbc35727e07"},
    {0x81863688, 0x2D4, "90349133aeb8a16c51fddce954aeebe82410efebbbc1119f951b8958e17a4c80"},
    {0x816FFAB0, 0x8C, "fd9a1274a5392a8d48326205b0458ef25643bc9dfbcddd4fedf1a3ca7b799e95"},
    {0x816FFEF0, 0x68, "ecef8b0205fd3f68bb59db3cf385d5eab82a4411429889dc5f5ec6296f5f8f13"},
    {0x81703620, 0x118, "75a61debcac9fb3d97fe920ac0af8d78aa7bbe57d951e3b9732e9dd9711007d4"},
    {0x81702170, 0x50, "8ae8c601df354fb0d1eb1801a5f2b7292f378ccd0fde3c047aff407ba4b6e558"},
    {0x817012B0, 0x78, "20c48e37e8c3d670c5125bf71c8fd58dec7d534113498eab6b9f52f4bd0070db"},
    {0x81863080, 0xB0, "e5c2b10495afcd6e2e3c2e1f846aa3e720be14e07f01081333b308ef6b2cd483"},
    {0x816FFCF8, 0x58, "87ebf5e0ddaed2a5c8e2790721da20b9ef9cc78936bb74717034c5c2c9b6521e"},
    {0x81861570, 0x28, "bc80eea444ab8b013178b853b0ce7acd3fbdc8bc99d4263910e5d6fb54b64aa7"},
    {0x81863330, 0x48, "b62fc0e9ad614ee49a709c9af420b65aa08a000655deb71292076c3239d3a203"},
    {0x818615C0, 0x10, "2e820131892d0ecfad54045844dc9cd7e22044d04f89bfa655454a9ac697afcc"},
    {0x81863378, 0x0C, "de7d408ec89fd143fe1d29d46f928cebb92af04fc2045ff2c1d62e7c6939cadc"},
    {0x81701E80, 0xD8, "7e893e2bc9773663d7bde10431e5ffdd4ee84d6de18f1d25b1b4033b7e986b5e"},
    {0x81861598, 0x28, "4c9b1b3b888315cc1d107e1ba2f6e7ae09be9152ce4b8cd3c32f8ce2a8e8e7a6"},
    {0x81867BE0, 0x20, "128d4354f1fd81c5f8a4f42cf1f33aa3a745535d0c79364e195e6311074fdc82"},
    {0x81866B18, 0xC0, "626ee1e1a74251eefe08975c2d561b09c65e11b954fd5869e8fca45e0de33ff0"},
    {0x81862C20, 0xA0, "2e7a2ef8ccb1ea644a7069476008724370c2f4fe1e3808497ec5a0d1ec70e4be"},
    {0x818617B0, 0x20, "45c26241257d9ac3e89a0f6dfc260ad80674881dbc1c806c49858c65b82c4cc7"},
    {0x81863628, 0x60, "e9bfbf326a66b27bba18ded14a267ebe4701d93fe16835c5f37dddf2eb8d4fc8"},
    {0x8187A6A0, 0xC4, "00cab06b621e981d0883f41d4ba79136672da8dfc8019db75744bb372240b1d6"},
    {0x8187EE90, 0x60, "de6f3c87380fbe6e972e1153f1a564b5545fc49a6c95f5c845865460583bb122"},
    {0x8187FE90, 0x60, "2d1259bb21d827caae73ca1877bbf2b763a6f96c5cfbcc8bbb15dba2968dd15c"},
    {0x81702520, 0xD8, "67c48d6a8f7da5ef5343adeeb96f28efde75d0f2528ff29468004ed66141d5e9"},
    {0x81861658, 0x24, "1133a7ad07f13e7ab53113175da7debde86f5a77dbc49abc249d39d06521dc0d"},
    {0x81867C20, 0x20, "062c5a9aa7192913a8affd1d8bee35409403c01dff355999060321875af66488"},
    {0x81866C98, 0xC0, "21a6017c726727163bdb562622c2f973a63bd11001c56d2d85ee2f538b8d05a4"},
    {0x817003B0, 0x60, "9c884d99e15fddd734bde291e13ce7ff8199dd45ea97608d734afbb6234552cf"},
    {0x81861630, 0x28, "116ca613fff9cce2b0ce411b6c164b2be06b5ac8404a984353e8a76fef72a892"},
    {0x818633E0, 0x48, "42704ce5b0e12620d656dc1ec8b91cbda1ba4f08c6d17bc507afc9bdfe5f2675"},
    {0x81861680, 0x10, "0855d29bc03debae09e3b28325c40926d1577a2ed27ade3ae24c2675ecf804ef"},
    {0x81863428, 0x10, "19ceecf9d1975cbe7d8b47c204b7cf2ea76dc95f1bf98b6b9aded11fc9801ad3"},
    {0x81862B18, 0x98, "5867ae16090a22d9eea389c0d75ac2b639ef6a4e3d4bb602274905989ebb72a0"},
    {0x81862CC0, 0x50, "e3f67232808b1bd3652ee70788e04addf81fbd5ae0f9d9b328de5938a7087861"},
    {0x81861538, 36, "82cbd330b50683ea748915d845a1d67833d288f078c81ad7f39e6f4fd71efccf"},
    {0x818615F8, 36, "562608aa7547ff98214d7287c8c318c0627f3f4f3b98b52049878e426fe548ac"},
    {0x81867BC0, 32, "06f5496efc976022699c0513ad24e488b6b40300ae112315ebaa4bca121027b4"},
    {0x81867C00, 32, "157f4c2bd7b83ac0a51834f8aa8bcfaf0bea771a036d4e19b36a968c72a26885"},
    {0x81866A58, 192, "0f44c0335aa8d1215f5f54b1b6a7add231021f87c5e4797117ef9aa1524c74b8"},
};
constexpr std::array<NativeMediaOriginalProfile,8> kOriginal{{
    {NativeMediaOriginalCall::kCreate,0x816F0F78,8,false},
    {NativeMediaOriginalCall::kGetPrivate,0x816F1040,2,false},
    {NativeMediaOriginalCall::kEnumerate,0x816F1070,6,false},
    {NativeMediaOriginalCall::kMessage,0x816A2F88,4,false},
    {NativeMediaOriginalCall::kStart,0x816A2F80,5,false},
    {NativeMediaOriginalCall::kStartEx,0x816A2CF0,6,false},
    {NativeMediaOriginalCall::kCancel,0x816A26F8,2,false},
    {NativeMediaOriginalCall::kCloseProcedure,0x816F1200,2,true},
}};
}
std::span<const NativeMediaCodeProfile> NativeMediaCodeProfiles(){return kCode;}
const NativeMediaCodeProfile* NativeMediaCode(uint32_t address){
  for(const auto& code:kCode)if(code.address==address)return &code;
  for (const auto& code : kTitleReadCode)
    if (code.address == address) return &code;
  return nullptr;
}
const NativeMediaOriginalProfile& NativeMediaOriginal(NativeMediaOriginalCall call){
  const auto index=static_cast<size_t>(call);assert(index<kOriginal.size());return kOriginal[index];
}
const NativeMediaQueryFamily* NativeMediaQueryForCreate(
    std::span<const uint32_t> args) noexcept {
  if (args.size() != 8 || args[1] != kNativeMediaApp || !args[7]) return nullptr;
  for (const auto& family : kQueryFamilies)
    if (args[2] == family.read && args[3] == family.close &&
        args[4] == family.workspace_bytes)
      return &family;
  return nullptr;
}

bool NativeMediaCreateArgumentsValid(std::span<const uint32_t> args) noexcept {
  return NativeMediaQueryForCreate(args) != nullptr;
}

std::optional<NativeMediaQueryMessage> NativeMediaQueryForMessage(uint32_t message) noexcept {
  for (const auto& family : kQueryFamilies) {
    if (message == family.init) return NativeMediaQueryMessage{&family, NativeMediaQueryOperation::kInit};
    if (message == family.read) return NativeMediaQueryMessage{&family, NativeMediaQueryOperation::kRead};
    if (message == family.close) return NativeMediaQueryMessage{&family, NativeMediaQueryOperation::kClose};
  }
  return {};
}

uint32_t NativeMediaQueryMessage::input_words() const {
  switch (operation) {
    case NativeMediaQueryOperation::kInit: return family->init_words;
    case NativeMediaQueryOperation::kRead: return 8;
    case NativeMediaQueryOperation::kClose: return 0;
  }
  return 0;
}

uint32_t NativeMediaQueryMessage::Workspace(
    uint32_t payload, std::span<const uint32_t> words) const {
  if (words.size() != input_words()) return 0;
  switch (operation) {
    case NativeMediaQueryOperation::kInit: return words.back();
    case NativeMediaQueryOperation::kRead: return words[2];
    case NativeMediaQueryOperation::kClose: return payload;
  }
  return 0;
}

uint32_t NativeMediaQueryMessage::InitDescriptorBytes(std::span<const uint32_t> words) const {
  if (operation != NativeMediaQueryOperation::kInit || words.size() != input_words() ||
      bool(words[1]) == bool(words[2]))
    return 0;
  return words[1] ? kNativeMediaSourceBytes : kNativeMediaFileIdentityBytes;
}

std::optional<uint32_t> NativeMediaQueryMessage::ReadRowExtent(uint32_t rows) const {
  if (operation != NativeMediaQueryOperation::kRead || !rows ||
      rows > std::numeric_limits<uint32_t>::max() / family->row_bytes)
    return {};
  return rows * family->row_bytes;
}

const NativeMediaQueryFamily& NativeMediaDashVideoQuery::Family() noexcept {
  return kVideoFamily;
}

std::optional<NativeMediaQueryMessage> NativeMediaDashVideoQuery::ForMessage(uint32_t message) noexcept {
  switch (message) {
    case kInit: return NativeMediaQueryMessage{&kVideoFamily, NativeMediaQueryOperation::kInit};
    case kRead: return NativeMediaQueryMessage{&kVideoFamily, NativeMediaQueryOperation::kRead};
    case kClose: return NativeMediaQueryMessage{&kVideoFamily, NativeMediaQueryOperation::kClose};
    default: return {};
  }
}

bool NativeMediaDashVideoQuery::MatchesCreate(std::span<const uint32_t, 8> args) noexcept {
  return args[0] == UINT32_MAX && args[1] == kNativeMediaApp && args[2] == kRead &&
         args[3] == kClose && args[4] == kWorkspaceBytes && args[5] &&
         args[5] <= UINT32_MAX / kRowBytes && args[6] == 0x20000001 &&
         args[7] && !(args[7] & 3);
}

bool NativeMediaDashVideoQuery::MatchesInit(uint32_t workspace,
                                           std::span<const uint32_t, 7> words) noexcept {
  constexpr uint64_t address_limit = uint64_t{1} << 32;
  const NativeMediaQueryMessage query{&kVideoFamily, NativeMediaQueryOperation::kInit};
  const auto source_bytes = query.InitDescriptorBytes(words);
  const auto source = words[1] ? words[1] : words[2];
  return !words[0] && source_bytes && !(source & 3) &&
         uint64_t(source) + source_bytes <= address_limit && !words[3] && words[4] == 1 &&
         (words[5] == 4 || words[5] == 5) && workspace && !(workspace & 3) &&
         words[6] == workspace && uint64_t(workspace) + kWorkspaceBytes <= address_limit;
}

const NativeMediaQueryFamily& MusicQuery::SongFamily() noexcept {
  return kSongFamily;
}
const NativeMediaQueryFamily& MusicPlaylist::Family() noexcept {
  return kMusicPlaylistFamily;
}

std::optional<NativeMediaQueryMessage> MusicQuery::ForMessage(uint32_t message) noexcept {
  switch (message) {
    case kSongInit: return NativeMediaQueryMessage{&kSongFamily, NativeMediaQueryOperation::kInit};
    case kSongRead: return NativeMediaQueryMessage{&kSongFamily, NativeMediaQueryOperation::kRead};
    case kSongClose: return NativeMediaQueryMessage{&kSongFamily, NativeMediaQueryOperation::kClose};
    default: return {};
  }
}

bool MusicQuery::MatchesSongCreate(std::span<const uint32_t, 8> args) noexcept {
  return args[0] == UINT32_MAX && args[1] == kNativeMediaApp && args[2] == kSongRead &&
         args[3] == kSongClose && args[4] == kSongWorkspaceBytes && args[5] &&
         args[5] <= UINT32_MAX / kSongRowBytes && args[6] == 0x20000001 &&
         args[7] && !(args[7] & 3);
}

bool MusicQuery::MatchesSongInit(uint32_t workspace, std::span<const uint32_t, 7> words,
                                Phase phase) noexcept {
  constexpr uint64_t address_limit = uint64_t{1} << 32;
  const NativeMediaQueryMessage query{&kSongFamily, NativeMediaQueryOperation::kInit};
  const auto source_bytes = query.InitDescriptorBytes(words);
  const auto source = words[1] ? words[1] : words[2];
  // The root caller supplies 1. The native folder selector at 92350148
  // can also supply 4, 6 or 7 when enumerating a nested descriptor.
  const auto selector = words[4];
  const bool valid_selector = selector == 1 ||
      (phase == Phase::kPlaybackSongs && !words[2] && selector == 6) ||
      (words[2] && (selector == 4 || selector == 6 || selector == 7));
  return IsSongPhase(phase) && !words[0] && source_bytes && !(source & 3) &&
         uint64_t(source) + source_bytes <= address_limit && !words[3] && valid_selector &&
         words[5] == (phase == Phase::kPlaybackSongs ? 4u : 0xDu) &&
         workspace && !(workspace & 3) && words[6] == workspace &&
         uint64_t(workspace) + kSongWorkspaceBytes <= address_limit;
}

std::optional<NativeMediaDashVideoQuery::RowFields> NativeMediaDashVideoQuery::ReadLocalRow(
    std::span<const uint8_t> row, std::span<const uint8_t, kNativeMediaSourceBytes> identity) noexcept {
  constexpr uint32_t source_kind = 0x28;
  constexpr uint32_t flags = 0x380;
  constexpr uint32_t companion = 0x37C;
  if (row.size() != kRowBytes || std::memcmp(row.data(), identity.data(), identity.size()) ||
      !NativeMediaFileIdentityValid(row.first(kNativeMediaFileIdentityBytes))) {
    return {};
  }
  const auto layout = NativeMediaDashVideoPath::LocalLayout(
      row[NativeMediaDashVideoPath::kFileSubtypeOffset]);
  if (!layout || (!row[layout->name_offset] && !row[layout->name_offset + 1])) {
    return {};
  }
  const auto word_at = [&](uint32_t offset) {
    uint32_t word;
    std::memcpy(&word, row.data() + offset, sizeof(word));
    return xe::byte_swap(word);
  };
  if (word_at(source_kind) != 1) return {};
  return RowFields{word_at(flags), word_at(companion)};
}

NativeMediaDashVideoPath::NativeMediaDashVideoPath(std::string bare_path)
    : bare_path_(std::move(bare_path)) {}

std::optional<NativeMediaDashVideoPath>
NativeMediaDashVideoPath::FromLocalDescriptor(
    std::span<const uint32_t, 5> payload, std::span<const uint8_t> descriptor,
    std::span<const uint8_t, kNativeMediaSourceBytes> attachment,
    std::string_view guest_volume_root) noexcept try {
  constexpr uint32_t kSourceType = 0x28;
  constexpr uint32_t kSourceFlags = 0x28C;
  constexpr uint64_t kGuestEnd = uint64_t{1} << 32;
  const uint32_t descriptor_address = payload[1];
  const uint32_t reply_address = payload[4];
  if (payload[0] || payload[3] || !descriptor_address || !reply_address ||
      ((descriptor_address | reply_address) & 3) ||
      uint64_t(descriptor_address) + kDescriptorBytes > kGuestEnd ||
      uint64_t(reply_address) + kReplyBytes > kGuestEnd ||
      (uint64_t(descriptor_address) < uint64_t(reply_address) + kReplyBytes &&
       uint64_t(reply_address) < uint64_t(descriptor_address) + kDescriptorBytes) ||
      descriptor.size() != kDescriptorBytes ||
      std::memcmp(descriptor.data(), attachment.data(), attachment.size()) ||
      xe::load_and_swap<uint32_t>(descriptor.data() + kSourceType) != 1) {
    return {};
  }
  const auto layout = LocalLayout(descriptor[kFileSubtypeOffset]);
  if (!layout) return {};
  if (!guest_volume_root.starts_with(R"(\Device\Mass)") || guest_volume_root.size() != 13 ||
      guest_volume_root.back() < '0' || guest_volume_root.back() > '9') {
    return {};
  }
  // The original selector consumes these bits in this order.
  const uint32_t flags = xe::load_and_swap<uint32_t>(descriptor.data() + kSourceFlags);
  uint32_t filter = flags & 0x2000;
  if (flags & 0x10000) filter = 0x10000;
  if (flags & 0x10) filter = 0x10;
  if (!filter || filter != payload[2]) return {};

  std::array<char16_t, kNativeMediaFileNameBytes / 2> units{};
  const size_t name_capacity = (kFileSubtypeOffset - layout->name_offset) / 2;
  size_t count = 0;
  for (; count < name_capacity; ++count) {
    const auto word = xe::load_and_swap<uint16_t>(
        descriptor.data() + layout->name_offset + count * 2);
    if (!word) break;
    units[count] = char16_t(word);
  }
  if (!count || count == name_capacity ||
      guest_volume_root.size() + 1 + count * 3 >= kPathBytes) {
    return {};
  }
  // The original converts the name to UTF-8 after copying MassN's separator.
  // Establish a relative path within the selected volume for the later open.
  const auto name = xe::to_utf8(std::u16string_view(units.data(), count));
  const std::string_view relative(name);
  if (relative.empty() || relative.front() == '\\' || relative.front() == '/' ||
      relative.find(':') != relative.npos) return {};
  size_t position = 0;
  do {
    const auto end = relative.find_first_of("\\/", position);
    const auto component = relative.substr(position, end - position);
    if (component.empty() || component == "." || component == "..") return {};
    if (end == relative.npos) break;
    position = end + 1;
  } while (position <= relative.size());

  std::string path(guest_volume_root);
  path += '\\';
  path += relative;
  return NativeMediaDashVideoPath(std::move(path));
} catch (...) { return {}; }

bool NativeMediaDashVideoPath::MatchesLocalReply(std::span<const uint8_t> bytes) const noexcept {
  return bytes.size() == kLocalReplyBytes && xe::load_and_swap<uint32_t>(bytes.data()) == 1 &&
         bare_path_.size() < kPathBytes && bytes[4 + bare_path_.size()] == 0 &&
         std::memcmp(bytes.data() + 4, bare_path_.data(), bare_path_.size()) == 0;
}


bool NativeMediaDashVideoPath::MatchesLocalOpen(
    uint32_t stack, uint32_t handle_output, uint32_t path_address,
    std::span<const uint32_t, 8> arguments,
    std::span<const uint8_t, kLocalOpenFrameBytes> frame,
    std::span<const uint8_t> path_bytes) const noexcept {
  if (!stack || (stack & 15) || stack > UINT32_MAX - kLocalOpenFrameBytes ||
      !handle_output || (handle_output & 3) || !path_address ||
      path_bytes.size() != bare_path_.size() + 1 ||
      uint64_t(path_address) + path_bytes.size() > (uint64_t{1} << 32)) {
    return false;
  }

  // The original NtCreateFile receives OPEN with read and synchronize. From
  // its saved caller, distinguish this bare XMF backend from the other caller
  // of the shared file helper that issues the same kernel argument values.
  const uint32_t name = stack + 0x60;
  const std::array<uint32_t, 8> expected_arguments{
      handle_output, 0x80100000, stack + 0x70, stack + 0x68, 0, 0x80, 3, 1,
  };
  if (!std::equal(arguments.begin(), arguments.end(), expected_arguments.begin())) {
    return false;
  }
  const auto word = [&](size_t offset) {
    return xe::load_and_swap<uint32_t>(frame.data() + offset);
  };
  const auto halfword = [&](size_t offset) {
    return xe::load_and_swap<uint16_t>(frame.data() + offset);
  };
  return word(0) == stack + kLocalOpenFrameBytes &&
         word(0x54) == 0x60 &&
         halfword(0x60) == bare_path_.size() &&
         halfword(0x62) == path_bytes.size() && word(0x64) == path_address &&
         word(0x70) == 0 && word(0x74) == name && word(0x78) == 0x40 &&
         word(0xD8) == kLocalBackendOpenReturn && path_bytes.back() == 0 &&
         std::memcmp(path_bytes.data(), bare_path_.data(), bare_path_.size()) == 0;
}

std::optional<NativeMediaTitleReadRequest>
NativeMediaTitleReadRequest::FromCountedBody(
    const NativeMediaQueryFamily& family, uint32_t body,
    std::span<const uint32_t, 6> header,
    std::span<const uint32_t, 8> factory_arguments,
    std::span<const uint32_t, 6> enumerate_args) noexcept {
  auto read = NativeMediaQueryForMessage(family.read);
  if (&family == &kVideoFamily) read = NativeMediaDashVideoQuery::ForMessage(family.read);
  if (&family == &kSongFamily) read = MusicQuery::ForMessage(family.read);
  constexpr uint64_t address_limit = uint64_t{1} << 32;
  // XAM stores these factory arguments in the CountedBody and copies
  // its client and requested items into the queued read unchanged.
  const std::array expected_header{
      factory_arguments[1], factory_arguments[2], factory_arguments[3],
      factory_arguments[0], factory_arguments[5], factory_arguments[6]};
  if (!read || !read->Matches(family) || !body || (body & 3) ||
      uint64_t(body) + family.body_bytes() > address_limit ||
      header[0] != kNativeMediaApp || header[1] != family.read ||
      header[2] != family.close || header[5] != 0x20000001 ||
      !std::equal(header.begin(), header.end(), expected_header.begin()) ||
      !read->ReadRowExtent(header[4])) {
    return {};
  }
  // The exact browser branches use flags 0 and a null separate count.
  // Preserve a representable short output for native ERROR_INSUFFICIENT_BUFFER.
  if (!enumerate_args[0] || enumerate_args[1] || !enumerate_args[2] ||
      !enumerate_args[3] || enumerate_args[4] || !enumerate_args[5] ||
      (enumerate_args[5] & 3)) {
    return {};
  }
  return NativeMediaTitleReadRequest(family,
      {header[3], 0x80000000, body + kNativeMediaEnumHeaderBytes, enumerate_args[2],
       enumerate_args[3], header[4], 0, enumerate_args[5]});
}

bool NativeMediaTitleReadRequest::MatchesWords(
    std::span<const uint8_t> bytes) const noexcept {
  if (bytes.size() != words_.size() * sizeof(uint32_t)) return false;
  for (size_t i = 0; i < words_.size(); ++i) {
    uint32_t word;
    std::memcpy(&word, bytes.data() + i * sizeof(word), sizeof(word));
    if (xe::byte_swap(word) != words_[i]) return false;
  }
  return true;
}

bool NativeMediaTitleReadRequest::MatchesStart(
    uint32_t ordinal_sp, uint32_t start_lr,
    std::span<const uint32_t, 6> start_args,
    std::span<const uint32_t, 2> options,
    std::span<const uint8_t> original) const noexcept {
  if (ordinal_sp < 0xC0 || (ordinal_sp & 15) || start_lr != 0x816F1188) {
    return false;
  }
  const uint32_t sender_sp = ordinal_sp - 0xC0;
  return start_args[0] == kNativeMediaApp && start_args[1] == family_->read &&
         start_args[2] == overlap() && start_args[3] == sender_sp + 0x60 &&
         start_args[4] == 0x20 && start_args[5] == sender_sp + 0x58 &&
         options[0] == 0x00080002 && !options[1] && MatchesWords(original);
}

bool NativeMediaTitleReadRequest::MatchesCopiedRequest(
    uint32_t envelope, uint32_t copied_address,
    std::span<const uint8_t> bytes) const noexcept {
  // The original copy helper owns an envelope followed by the shallow request.
  constexpr uint32_t header_bytes = 0x1C;
  constexpr uint32_t allocation_bytes = header_bytes + 0x20;
  return envelope && !(envelope & 3) &&
         envelope <= UINT32_MAX - (allocation_bytes - 1) &&
         copied_address == envelope + header_bytes && MatchesWords(bytes);
}

bool NativeMediaTitleReadRequest::MatchesPublishedResult(
    uint32_t provider_result, uint32_t provider_items, uint32_t provider_extended,
    std::span<const uint32_t, 7> published) const noexcept {
  constexpr uint32_t kFunctionFailed = 0x65B;
  const uint32_t status = (provider_result & 0x80000000) ? kFunctionFailed : 0;
  return published[0] == status && published[1] == provider_items &&
         published[6] == provider_extended && MatchesProviderItems(provider_items);
}

bool NativeMediaDirectOriginalArgumentsValid(uint16_t ordinal,
    std::span<const uint32_t> args) noexcept {
  return ordinal==0x1F4 && args.size()==4 && args[0]==kNativeMediaApp &&
      (args[1]==kNativeMediaSourceMetadata || args[1]==kNativeMediaSourceStream);
}
bool NativeMediaDirectPayloadValid(uint32_t message,
                                  std::span<const uint32_t> words) noexcept {
  if(words.size()!=5 || !words[4])return false;
  if(message==kNativeMediaSourceMetadata)return true;
  return message==kNativeMediaSourceStream && words[1];
}
bool NativeMediaFileIdentityValid(std::span<const uint8_t> bytes) noexcept {
  if(bytes.size()!=kNativeMediaFileIdentityBytes)return false;
  constexpr auto subtype_offset = NativeMediaDashVideoPath::kFileSubtypeOffset;
  const auto layout = NativeMediaDashVideoPath::LocalLayout(bytes[subtype_offset]);
  if (!layout) return false;
  for (size_t at = layout->name_offset; at < subtype_offset; at += 2) {
    if (!bytes[at] && !bytes[at + 1]) return true;
  }
  return false;
}
} // namespace xe::kernel
