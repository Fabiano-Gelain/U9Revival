#include "glide2x/cpu_patches.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::cpu_patches {

void install() {
  if (!config().fast_ftol) return;
  if (!IsProcessorFeaturePresent(PF_SSE3_INSTRUCTIONS_AVAILABLE)) {
    U9R_LOG("cpu patches: no SSE3, __ftol left as is");
    return;
  }
  // MSVC __ftol at 0x710e40: saves the x87 control word, forces truncation, fistp qword, restores
  // (two fldcw per call; the software transform calls it per vertex). fisttp truncates regardless
  // of the rounding mode and pops ST0 the same way; out-of-range values give the same 0x80000000:00000000.
  static const uint8_t k_ftol[] = {0x55, 0x8b, 0xec, 0x83, 0xc4, 0xf4, 0x9b, 0xd9, 0x7d, 0xfe, 0x9b,
                                   0x66, 0x8b, 0x45, 0xfe, 0x80, 0xcc, 0x0c};
  static const uint8_t k_fast[] = {
      0x83, 0xec, 0x08,        // sub esp, 8
      0xdd, 0x0c, 0x24,        // fisttp qword ptr [esp]
      0x8b, 0x04, 0x24,        // mov eax, [esp]
      0x8b, 0x54, 0x24, 0x04,  // mov edx, [esp+4]
      0x83, 0xc4, 0x08,        // add esp, 8
      0xc3,                    // ret
  };
  hook::patch(0x710e40, k_ftol, k_fast, "__ftol -> fisttp");
}

}  // namespace u9r::cpu_patches
