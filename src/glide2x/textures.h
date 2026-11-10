#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "glide2x/glide_types.h"

namespace u9r::glide {

inline constexpr int kNumTmus = 2;

uint32_t tex_mem_required(int small_lod, int large_lod, int aspect, int format);

// Download bookkeeping for diagnostics (pop_trace): a download replacing a texture at another start
// address means two game slots overlap in TMU memory.
struct TexStats {
  uint64_t downloads = 0, same_addr = 0, overlaps = 0;
  uint32_t max_end[kNumTmus] = {};
};
const TexStats& tex_stats();

// Emulates TMU texture memory: textures are keyed by the start address the game downloaded them
// to; a download evicts every texture whose address range it overlaps.
class TextureMemory {
 public:
  void init(ID3D11Device* device);
  void reset();

  void download(int tmu, uint32_t addr, const GrTexInfo& info);
  void download_table(int tmu, int type, const void* data, int start, int end);

  // Returns null when nothing was downloaded at addr. Palettized textures are decoded with the
  // TMU's current palette (a few palette variants are cached per texture).
  ID3D11ShaderResourceView* resolve(int tmu, uint32_t addr);

 private:
  struct Variant {
    uint64_t table_hash;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  };
  struct Texture {
    uint32_t size;
    GrTexInfo info;
    std::vector<uint8_t> raw;  // Kept only for formats that depend on a palette/NCC table.
    std::vector<Variant> variants;
  };
  struct Tmu {
    std::map<uint32_t, Texture> textures;  // Ordered for the overlap eviction in download().
    std::unordered_map<uint32_t, Texture*> by_addr;  // resolve() runs per draw-state snapshot.
    uint32_t palette[256] = {};
    uint8_t ncc[2][112] = {};  // GuNccTable: yRGB[16], iRGB[4][3] (int16), qRGB[4][3] (int16), packed
    uint64_t palette_hash = 0;
    uint64_t ncc_hash = 0;
  };

  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> create(const Tmu& t, const GrTexInfo& info, const uint8_t* data);

  ID3D11Device* device_ = nullptr;
  bool native16_[3] = {};  // DXGI B5G6R5 / B5G5R5A1 / B4G4R4A4 usable for Glide 565 / 1555 / 4444.
  Tmu tmus_[kNumTmus];
};

}  // namespace u9r::glide
