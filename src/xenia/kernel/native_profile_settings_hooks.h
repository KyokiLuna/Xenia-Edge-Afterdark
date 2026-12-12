/** Xenia : Xbox 360 Emulator Research Project; BSD license, see LICENSE. */
#ifndef XENIA_KERNEL_NATIVE_PROFILE_SETTINGS_HOOKS_H_
#define XENIA_KERNEL_NATIVE_PROFILE_SETTINGS_HOOKS_H_

#include <cstdint>

namespace xe::cpu {
class XexModule;
}

namespace xe::kernel {

bool IsNativeSettingsRoot(const cpu::XexModule* image);

inline constexpr uint32_t kNativeSettingsExport = 0x816B1968;
inline constexpr uint32_t kNativeAvatarSettingsReturn = 0x8198285C;
inline constexpr uint32_t kNativeSettingsProducer = 0x816B19D4;
inline constexpr uint32_t kNativeSettingsProducerWord = 0x4BFF15AD;

struct NativeSettingsInstruction {
  uint32_t function, address, word;
};

// Original 17559 settings DB mutations and the FE flush/retirement cuts.
// Pairs at callers of shared restore helpers observe the original result and
// restored frame. FE 81683038 is the dispatch worker's own return.
inline constexpr NativeSettingsInstruction kNativeSettingsInstructions[] = {
    {0x8167C628, 0x8167C628, 0x7D8802A6},
    {0x81680E60, 0x81680E60, 0x7D8802A6},
    {0x81680E60, 0x81680F40, 0x7C7E1B79},
    {0x81682FB8, 0x81682FB8, 0x7D8802A6},
    {0x81682FB8, 0x81683000, 0x81610050},
    {0x81682FB8, 0x81683018, 0x807F0000},
    {0x81682FB8, 0x81683038, 0x4E800020},
    {0x816A29C0, 0x816A2A24, 0x7C7F1B78},
    {0x816EEC38, 0x816EECA4, 0x4BFB4525},
    {0x81908430, 0x819084E0, 0x7C7B1B78},
    {0x81908430, 0x819084EC, 0xFBC10050},
    {0x8190AAC0, 0x8190ACCC, 0x48000818},
    {0x8190EDF0, 0x8190EDF0, 0x7D8802A6},
    {0x8190EDF0, 0x8190EE08, 0x40820054},
    {0x8190EDF0, 0x8190EE18, 0x419A0044},
    {0x8190EDF0, 0x8190EE28, 0x41800034},
    {0x8190EDF0, 0x8190EE34, 0x419A000C},
    {0x8190EDF0, 0x8190EE4C, 0x2F1D0001},
    {0x8190F1C0, 0x8190F1C0, 0x7D8802A6},
    {0x8190F1C0, 0x8190F238, 0x39600000},
    {0x81911D48, 0x81911D48, 0x7D8802A6},
    {0x81912580, 0x819125E8, 0x83410054},
    {0x81912580, 0x81912618, 0x7C791B79},
    {0x81912580, 0x81912678, 0x2C030000},
    {0x81912580, 0x819126B4, 0x2B170000},
    {0x81912580, 0x8191273C, 0x38A00000},
    {0x81912580, 0x81912750, 0x419A000C},
    {0x81912580, 0x8191275C, 0x7F23CB78},
    {0x81916158, 0x81916158, 0x7D8802A6},
    {0x81916158, 0x81916258, 0x7C7D1B79},
    {0x819235F0, 0x819235F0, 0x7D8802A6},
    {0x819235F0, 0x81923628, 0x4815008D},
    {0x819235F0, 0x8192362C, 0x2B030001},
    {0x81923670, 0x81923670, 0x80630004},
    {0x819237F8, 0x819237F8, 0x7D8802A6},
    {0x81923900, 0x81923900, 0x7D8802A6},
    {0x81924010, 0x81924010, 0x7D8802A6},
    {0x81924010, 0x819240BC, 0x7C7F1B79},
    {0x81925248, 0x81925248, 0x7D8802A6},
    {0x81925248, 0x81925374, 0x7C7E1B78},
    {0x81925AC0, 0x81925AC0, 0x7D8802A6},
    {0x81925AC0, 0x81925B44, 0x7C7F1B79},
    {0x81925AC0, 0x81925BC4, 0x7C7F1B79},
    {0x81925AC0, 0x81925C1C, 0x7C7F1B78},
    {0x81925AC0, 0x81925C5C, 0x7C7F1B78},
    {0x81925EF8, 0x81925F38, 0x38210070},
    {0x81928418, 0x81928434, 0x7C7C1B79},
    {0x819286B8, 0x81928738, 0x382100B0},
    {0x81928750, 0x81928750, 0x7D8802A6},
};

inline constexpr bool HooksNativeSettingsFrame(uint32_t function,
                                               bool returning) {
  switch (function) {
    case kNativeSettingsExport:
      return returning;
    case 0x8190AAC0:
    case 0x81908430:
    case 0x8190E310:
    case 0x819114B8:
    case 0x81907D00:
    case 0x81912580:
      return true;
  }
  return false;
}
}  // namespace xe::kernel

#endif  // XENIA_KERNEL_NATIVE_PROFILE_SETTINGS_HOOKS_H_
