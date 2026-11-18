#pragma once

#include <d3d11.h>

namespace u9r::d3d_account {

// [Debug] MemoryMap: tracks the live size of every buffer/texture our D3D11 device creates, per
// creating call site (cost table, M13).
void install(ID3D11Device* device);

// Writes the table (video vs dynamic/staging bytes per creator) to u9remaster.log.
void log();

}  // namespace u9r::d3d_account
