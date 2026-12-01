#pragma once

#include <d3dcommon.h>

// Drop-in for D3DCompile with a disk cache (<game>\u9revival\shader_cache\<key>.cso). Compiling our
// HLSL took ~85% of the time from glide2x.dll load to the first frame (TraceStartup 2026-12-01), and the
// game re-opens the renderer after the startup save load and on every Alt+Tab. The key hashes every
// input of the compile, so an edited shader never reuses an old blob. include != nullptr skips the cache.
namespace u9r::shader_cache {

HRESULT compile(const void* src, SIZE_T len, const char* name, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                const char* entry, const char* target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** errors);

}  // namespace u9r::shader_cache
