#include "glide2x/textures.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"

namespace u9r::glide {
namespace {

constexpr size_t kMaxVariants = 4;

struct Dim {
  int w, h;
};

// GR_LOD_256 = 0 ... GR_LOD_1 = 8; aspect GR_ASPECT_8x1 = 0 ... 1x1 = 3 ... 1x8 = 6 (width:height).
Dim lod_dim(int lod, int aspect) {
  int size = 256 >> lod;
  if (aspect < 3) return {size, std::max(1, size >> (3 - aspect))};
  return {std::max(1, size >> (aspect - 3)), size};
}

int bytes_per_texel(int format) { return format >= GR_TEXFMT_ARGB_8332 ? 2 : 1; }

bool uses_table(int format) {
  return format == GR_TEXFMT_P_8 || format == GR_TEXFMT_AP_88 || format == GR_TEXFMT_YIQ_422 ||
         format == GR_TEXFMT_AYIQ_8422;
}

uint64_t fnv1a(const void* data, size_t n) {
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
  return h;
}

uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | (g << 8) | (b << 16) | (a << 24); }
// Replicates the high bits into the low ones so that full intensity maps to 255.
uint32_t expand(uint32_t v, int bits) {
  uint32_t r = 0;
  for (int s = 8 - bits; s > -bits; s -= bits) r |= s >= 0 ? v << s : v >> -s;
  return r & 0xff;
}

uint32_t palette_texel(const uint32_t* pal, uint8_t index, uint32_t alpha) {
  uint32_t p = pal[index];
  return rgba((p >> 16) & 0xff, (p >> 8) & 0xff, p & 0xff, alpha);
}

uint32_t ncc_texel(const uint8_t* ncc, uint8_t yiq, uint32_t alpha) {
  const auto* i_rgb = reinterpret_cast<const int16_t*>(ncc + 16);
  const auto* q_rgb = reinterpret_cast<const int16_t*>(ncc + 40);
  int y = ncc[yiq >> 4];
  int i = (yiq >> 2) & 3, q = yiq & 3;
  auto ch = [&](int c) { return uint32_t(std::clamp(y + i_rgb[i * 3 + c] + q_rgb[q * 3 + c], 0, 255)); };
  return rgba(ch(0), ch(1), ch(2), alpha);
}

void decode(int format, const uint8_t* src, size_t count, uint32_t* dst, const uint32_t* pal, const uint8_t* ncc) {
  const auto* s16 = reinterpret_cast<const uint16_t*>(src);
  for (size_t i = 0; i < count; ++i) {
    uint32_t out;
    switch (format) {
      case GR_TEXFMT_RGB_332: {
        uint8_t v = src[i];
        out = rgba(expand(v >> 5, 3), expand((v >> 2) & 7, 3), (v & 3) * 85, 255);
        break;
      }
      case GR_TEXFMT_YIQ_422: out = ncc_texel(ncc, src[i], 255); break;
      case GR_TEXFMT_ALPHA_8: out = rgba(src[i], src[i], src[i], src[i]); break;
      case GR_TEXFMT_INTENSITY_8: out = rgba(src[i], src[i], src[i], 255); break;
      case GR_TEXFMT_ALPHA_INTENSITY_44: {
        uint32_t in = (src[i] & 15) * 17;
        out = rgba(in, in, in, (src[i] >> 4) * 17);
        break;
      }
      case GR_TEXFMT_P_8: out = palette_texel(pal, src[i], 255); break;
      case GR_TEXFMT_ARGB_8332: {
        uint16_t v = s16[i];
        out = rgba(expand((v >> 5) & 7, 3), expand((v >> 2) & 7, 3), (v & 3) * 85, v >> 8);
        break;
      }
      case GR_TEXFMT_AYIQ_8422: out = ncc_texel(ncc, s16[i] & 0xff, s16[i] >> 8); break;
      case GR_TEXFMT_RGB_565: {
        uint16_t v = s16[i];
        out = rgba(expand(v >> 11, 5), expand((v >> 5) & 63, 6), expand(v & 31, 5), 255);
        break;
      }
      case GR_TEXFMT_ARGB_1555: {
        uint16_t v = s16[i];
        out = rgba(expand((v >> 10) & 31, 5), expand((v >> 5) & 31, 5), expand(v & 31, 5), (v >> 15) * 255);
        break;
      }
      case GR_TEXFMT_ARGB_4444: {
        uint16_t v = s16[i];
        out = rgba(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, (v >> 12) * 17);
        break;
      }
      case GR_TEXFMT_ALPHA_INTENSITY_88: out = rgba(s16[i] & 0xff, s16[i] & 0xff, s16[i] & 0xff, s16[i] >> 8); break;
      case GR_TEXFMT_AP_88: out = palette_texel(pal, s16[i] & 0xff, s16[i] >> 8); break;
      default: out = rgba(255, 0, 255, 255); break;
    }
    dst[i] = out;
  }
}

}  // namespace

uint32_t tex_mem_required(int small_lod, int large_lod, int aspect, int format) {
  uint32_t texels = 0;
  for (int lod = large_lod; lod <= small_lod; ++lod) {
    Dim d = lod_dim(lod, aspect);
    texels += d.w * d.h;
  }
  return (texels * bytes_per_texel(format) + 7) & ~7u;
}

namespace {

// Glide's 16-bit formats have the same bit layout as these DXGI formats (red in the high bits), so
// they upload without conversion: decoding to RGBA8 was the fixed ~1 ms/MB of every download and
// doubled the allocation size (texbench, M4).
constexpr DXGI_FORMAT kNative16[3] = {DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM};

int native16_index(int format) {
  switch (format) {
    case GR_TEXFMT_RGB_565: return 0;
    case GR_TEXFMT_ARGB_1555: return 1;
    case GR_TEXFMT_ARGB_4444: return 2;
    default: return -1;
  }
}

}  // namespace

void TextureMemory::init(ID3D11Device* device) {
  device_ = device;
  const UINT need = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_MIP;
  for (int i = 0; i < 3; ++i) {
    UINT support = 0;
    native16_[i] = device && SUCCEEDED(device->CheckFormatSupport(kNative16[i], &support)) && (support & need) == need;
  }
  U9R_LOG("d3d11: native 16-bit textures 565=%d 1555=%d 4444=%d", native16_[0], native16_[1], native16_[2]);
}

namespace {
TexStats g_stats;
}
const TexStats& tex_stats() { return g_stats; }

void TextureMemory::reset() {
  for (Tmu& t : tmus_) t.textures.clear(), t.by_addr.clear();
}

void TextureMemory::download(int tmu, uint32_t addr, const GrTexInfo& info) {
  if (tmu < 0 || tmu >= kNumTmus || !info.data) return;
  Tmu& t = tmus_[tmu];
  uint32_t size = tex_mem_required(info.smallLod, info.largeLod, info.aspectRatio, info.format);

  auto it = t.textures.lower_bound(addr);
  if (it != t.textures.begin()) {
    auto prev = std::prev(it);
    if (prev->first + prev->second.size > addr) it = prev;
  }
  ++g_stats.downloads;
  g_stats.max_end[tmu] = std::max(g_stats.max_end[tmu], addr + size);
  while (it != t.textures.end() && it->first < addr + size) {
    ++(it->first == addr ? g_stats.same_addr : g_stats.overlaps);
    t.by_addr.erase(it->first);
    it = t.textures.erase(it);
  }

  Texture tex{size, info, {}, {}};
  const auto* data = static_cast<const uint8_t*>(info.data);
  if (uses_table(info.format)) {
    tex.raw.assign(data, data + size);
    tex.info.data = nullptr;
  } else {
    tex.variants.push_back({0, create(t, info, data)});
  }
  t.by_addr[addr] = &t.textures.emplace(addr, std::move(tex)).first->second;
}

void TextureMemory::download_table(int tmu, int type, const void* data, int start, int end) {
  if (tmu < 0 || tmu >= kNumTmus || !data) return;
  Tmu& t = tmus_[tmu];
  if (type == GR_TEXTABLE_PALETTE) {
    start = std::clamp(start, 0, 255);
    end = std::clamp(end, start, 255);
    // Partial downloads pass the whole table; only [start, end] is updated.
    std::memcpy(t.palette + start, static_cast<const uint32_t*>(data) + start, (end - start + 1) * 4);
    t.palette_hash = fnv1a(t.palette, sizeof(t.palette));
  } else if (type == GR_TEXTABLE_NCC0 || type == GR_TEXTABLE_NCC1) {
    std::memcpy(t.ncc[type], data, sizeof(t.ncc[type]));
    t.ncc_hash = fnv1a(t.ncc[0], sizeof(t.ncc[0]));
  }
}

ID3D11ShaderResourceView* TextureMemory::resolve(int tmu, uint32_t addr) {
  if (tmu < 0 || tmu >= kNumTmus) return nullptr;
  Tmu& t = tmus_[tmu];
  auto it = t.by_addr.find(addr);
  if (it == t.by_addr.end()) return nullptr;
  Texture& tex = *it->second;
  if (tex.raw.empty()) return tex.variants.empty() ? nullptr : tex.variants[0].srv.Get();

  bool yiq = tex.info.format == GR_TEXFMT_YIQ_422 || tex.info.format == GR_TEXFMT_AYIQ_8422;
  uint64_t hash = yiq ? t.ncc_hash : t.palette_hash;
  for (Variant& v : tex.variants) {
    if (v.table_hash == hash) return v.srv.Get();
  }
  if (tex.variants.size() >= kMaxVariants) tex.variants.erase(tex.variants.begin());
  tex.variants.push_back({hash, create(t, tex.info, tex.raw.data())});
  return tex.variants.back().srv.Get();
}

Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> TextureMemory::create(const Tmu& t, const GrTexInfo& info,
                                                                       const uint8_t* data) {
  int levels = std::clamp(info.smallLod - info.largeLod + 1, 1, 9);
  Dim top = lod_dim(info.largeLod, info.aspectRatio);
  int bpp = bytes_per_texel(info.format);
  const int native = native16_index(info.format);
  const bool direct = native >= 0 && native16_[native];

  std::vector<uint32_t> pixels;
  std::vector<D3D11_SUBRESOURCE_DATA> init(levels);
  if (!direct) {
    size_t total = 0;
    for (int l = 0; l < levels; ++l) {
      Dim d = lod_dim(info.largeLod + l, info.aspectRatio);
      total += size_t(d.w) * d.h;
    }
    pixels.resize(total);
  }

  size_t offset = 0;
  const uint8_t* src = data;
  for (int l = 0; l < levels; ++l) {
    Dim d = lod_dim(info.largeLod + l, info.aspectRatio);
    size_t count = size_t(d.w) * d.h;
    if (direct) {
      init[l] = {src, UINT(d.w * 2), 0};
    } else {
      decode(info.format, src, count, pixels.data() + offset, t.palette, t.ncc[0]);
      init[l] = {pixels.data() + offset, UINT(d.w * 4), 0};
    }
    offset += count;
    src += count * bpp;
  }

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = top.w;
  desc.Height = top.h;
  desc.MipLevels = levels;
  desc.ArraySize = 1;
  desc.Format = direct ? kNative16[native] : DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_IMMUTABLE;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  HRESULT hr = device_->CreateTexture2D(&desc, init.data(), &tex);
  if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(tex.Get(), nullptr, &srv);
  if (FAILED(hr)) U9R_LOG("d3d11: texture %dx%d fmt %d failed (0x%08lx)", top.w, top.h, info.format, hr);
  return srv;
}

}  // namespace u9r::glide
