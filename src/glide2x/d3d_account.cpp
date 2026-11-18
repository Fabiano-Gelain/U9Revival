#include "glide2x/d3d_account.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/log.h"

namespace u9r::d3d_account {
namespace {

// Per-creator cost of live D3D11 resources: ID3D11Device CreateBuffer/CreateTexture1D/2D/3D (vtable
// slots 3-6 of our own device) are wrapped; each resource carries a tracker in its private data, so
// its bytes are subtracted when D3D destroys it. VRAM = DEFAULT/IMMUTABLE usage; "system" = DYNAMIC
// and STAGING, which the driver backs with mappable memory in the 2 GB address space.
struct Entry {
  uint32_t caller = 0;  // return address of the Create call
  uint64_t vram = 0, system = 0;
  uint32_t live = 0, created = 0;
};
constexpr int kEntries = 512;
Entry g_entries[kEntries];
int g_used = 0;
SRWLOCK g_lock = SRWLOCK_INIT;

const GUID kTrackerGuid = {0x7d4a1f30, 0x5b2c, 0x4e8f, {0x9a, 0x61, 0x75, 0x39, 0x72, 0x00, 0x00, 0x01}};

Entry* entry_for(uint32_t caller) {
  for (int i = 0; i < g_used; ++i)
    if (g_entries[i].caller == caller) return &g_entries[i];
  if (g_used == kEntries) return &g_entries[kEntries - 1];  // overflow bucket
  g_entries[g_used].caller = caller;
  return &g_entries[g_used++];
}

class Tracker final : public IUnknown {
 public:
  Tracker(uint32_t caller, uint64_t bytes, bool vram) : caller_(caller), bytes_(bytes), vram_(vram) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (id == __uuidof(IUnknown)) {
      *out = this;
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG r = InterlockedDecrement(&refs_);
    if (r == 0) {
      AcquireSRWLockExclusive(&g_lock);
      Entry* e = entry_for(caller_);
      (vram_ ? e->vram : e->system) -= bytes_;
      --e->live;
      ReleaseSRWLockExclusive(&g_lock);
      delete this;
    }
    return ULONG(r);
  }

 private:
  LONG refs_ = 1;
  uint32_t caller_;
  uint64_t bytes_;
  bool vram_;
};

void track(ID3D11DeviceChild* res, uint32_t caller, uint64_t bytes, D3D11_USAGE usage) {
  if (!res) return;
  const bool vram = usage == D3D11_USAGE_DEFAULT || usage == D3D11_USAGE_IMMUTABLE;
  AcquireSRWLockExclusive(&g_lock);
  Entry* e = entry_for(caller);
  (vram ? e->vram : e->system) += bytes;
  ++e->live;
  ++e->created;
  ReleaseSRWLockExclusive(&g_lock);
  auto* t = new Tracker(caller, bytes, vram);
  res->SetPrivateDataInterface(kTrackerGuid, t);  // the resource holds it until destruction
  t->Release();
}

// Bits per texel of the formats this renderer and its libraries create; block formats per 4x4 block.
uint32_t bits(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT:
      return 128;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return 64;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM: case DXGI_FORMAT_B4G4R4A4_UNORM:
      return 16;
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_A8_UNORM:
      return 8;
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC4_UNORM:
      return 4;
    case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC7_UNORM:
      return 8;
    default:
      return 32;  // RGBA8/BGRA8, R32, R11G11B10, R10G10B10A2, D24S8, R32 depth/typeless
  }
}

uint64_t texture_bytes(uint32_t w, uint32_t h, uint32_t d, uint32_t mips, uint32_t array, uint32_t samples,
                       DXGI_FORMAT f) {
  if (mips == 0) {
    mips = 1;
    for (uint32_t m = (std::max)({w, h, d}); m > 1; m >>= 1) ++mips;
  }
  uint64_t total = 0;
  for (uint32_t m = 0; m < mips; ++m) {
    const uint64_t mw = (std::max)(w >> m, 1u), mh = (std::max)(h >> m, 1u), md = (std::max)(d >> m, 1u);
    total += mw * mh * md * bits(f) / 8;
  }
  return total * array * (std::max)(samples, 1u);
}

using CreateBufferFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                     ID3D11Buffer**);
using CreateTex1DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE1D_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                    ID3D11Texture1D**);
using CreateTex2DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                    ID3D11Texture2D**);
using CreateTex3DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE3D_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                    ID3D11Texture3D**);
CreateBufferFn g_buffer = nullptr;
CreateTex1DFn g_tex1d = nullptr;
CreateTex2DFn g_tex2d = nullptr;
CreateTex3DFn g_tex3d = nullptr;

uint32_t caller() { return uint32_t(reinterpret_cast<uintptr_t>(_ReturnAddress())); }

HRESULT STDMETHODCALLTYPE hk_buffer(ID3D11Device* d, const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                    ID3D11Buffer** out) {
  const uint32_t who = caller();
  const HRESULT hr = g_buffer(d, desc, init, out);
  if (SUCCEEDED(hr) && out && desc) track(*out, who, desc->ByteWidth, desc->Usage);
  return hr;
}
HRESULT STDMETHODCALLTYPE hk_tex1d(ID3D11Device* d, const D3D11_TEXTURE1D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                   ID3D11Texture1D** out) {
  const uint32_t who = caller();
  const HRESULT hr = g_tex1d(d, desc, init, out);
  if (SUCCEEDED(hr) && out && desc)
    track(*out, who, texture_bytes(desc->Width, 1, 1, desc->MipLevels, desc->ArraySize, 1, desc->Format), desc->Usage);
  return hr;
}
HRESULT STDMETHODCALLTYPE hk_tex2d(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                   ID3D11Texture2D** out) {
  const uint32_t who = caller();
  const HRESULT hr = g_tex2d(d, desc, init, out);
  if (SUCCEEDED(hr) && out && desc)
    track(*out, who,
          texture_bytes(desc->Width, desc->Height, 1, desc->MipLevels, desc->ArraySize, desc->SampleDesc.Count, desc->Format),
          desc->Usage);
  return hr;
}
HRESULT STDMETHODCALLTYPE hk_tex3d(ID3D11Device* d, const D3D11_TEXTURE3D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                   ID3D11Texture3D** out) {
  const uint32_t who = caller();
  const HRESULT hr = g_tex3d(d, desc, init, out);
  if (SUCCEEDED(hr) && out && desc)
    track(*out, who, texture_bytes(desc->Width, desc->Height, desc->Depth, desc->MipLevels, 1, 1, desc->Format), desc->Usage);
  return hr;
}

template <class T>
void swap_slot(void** vtbl, int index, void* hook, T& original) {
  DWORD old = 0;
  VirtualProtect(&vtbl[index], sizeof(void*), PAGE_READWRITE, &old);
  original = reinterpret_cast<T>(vtbl[index]);
  vtbl[index] = hook;
  VirtualProtect(&vtbl[index], sizeof(void*), old, &old);
}

}  // namespace

void install(ID3D11Device* device) {
  if (!device || g_tex2d) return;
  void** vtbl = *reinterpret_cast<void***>(device);
  swap_slot(vtbl, 3, reinterpret_cast<void*>(&hk_buffer), g_buffer);
  swap_slot(vtbl, 4, reinterpret_cast<void*>(&hk_tex1d), g_tex1d);
  swap_slot(vtbl, 5, reinterpret_cast<void*>(&hk_tex2d), g_tex2d);
  swap_slot(vtbl, 6, reinterpret_cast<void*>(&hk_tex3d), g_tex3d);
  U9R_LOG("d3d account: device resource creation tracked");
}

void log() {
  if (!g_tex2d) return;
  AcquireSRWLockShared(&g_lock);
  std::vector<Entry> v(g_entries, g_entries + g_used);
  ReleaseSRWLockShared(&g_lock);
  std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.vram + a.system > b.vram + b.system; });
  constexpr double kMB = 1.0 / (1024.0 * 1024.0);
  uint64_t vram = 0, sys = 0;
  for (const Entry& e : v) vram += e.vram, sys += e.system;
  U9R_LOG("d3d resources: %.1f MB video, %.1f MB dynamic/staging (address space); by creator (glide2x offsets: "
          "symbolize with tools/logcheck.py):", vram * kMB, sys * kMB);
  for (size_t i = 0; i < v.size() && i < 20; ++i) {
    if (v[i].vram + v[i].system < 64 * 1024) break;
    HMODULE m = nullptr;
    char path[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(uintptr_t(v[i].caller)), &m);
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* name = std::strrchr(path, '\\');
    U9R_LOG("  %7.1f + %6.1f MB  %5u live / %6u created  %s+%x", v[i].vram * kMB, v[i].system * kMB, v[i].live,
            v[i].created, name ? name + 1 : path, unsigned(v[i].caller - uint32_t(uintptr_t(m))));
  }
}

}  // namespace u9r::d3d_account
