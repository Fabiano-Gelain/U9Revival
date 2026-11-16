#pragma once

// Replacement for u9.exe's per-triangle mesh path (camera vtable +0x14, 0x5624e0): opaque triangles
// that need no near-plane clipping go straight to the D3D11 renderer; the rest keep the engine's code.
#include <cstdint>

namespace u9r::mesh_path {

void install();  // From DllMain.

}  // namespace u9r::mesh_path
