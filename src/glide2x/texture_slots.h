#pragma once

// Lifts the 2048-node limit of u9.exe's texture manager so more than 32 MB per TMU can be reported.
namespace u9r::texture_slots {

void install();  // From DllMain, before the game queries the hardware.
int memory_mb();  // Texture memory per TMU to report: [Glide] TextureMemoryMB, capped at 32 without the patch.

}  // namespace u9r::texture_slots
