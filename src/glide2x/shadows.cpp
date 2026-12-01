#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/shader_cache.h"
#include "glide2x/gpu_mesh.h"
#include "glide2x/renderer.h"
#include "glide2x/shaders.h"

// Sun shadows (M11). u9.exe draws a translucent octagon under each actor (a separate object of type
// 4981, RE_NOTES "Actors and blob shadows") and has no other sun shadowing (daylight is a flat
// ambient). mesh_path.cpp hands over the actors' resident meshes every frame and notes which groups
// of the scenery and terrain cast (opaque states); all of them are world-space (RE_NOTES mesh census),
// so they are drawn from the sun straight from the resident pool into three camera-centered cascades,
// including geometry seen in the last seconds but now off screen (shadows from behind the camera).
namespace u9r::glide {
namespace {

constexpr UINT kMaxActorMeshes = 4096;
constexpr UINT kMaxListVerts = 1u << 21;
// Depth range of the light view on each side of the camera, along the sun direction: casters lie
// above their receivers, so this only bounds terrain the shadow can still reach.
constexpr float kDepthRange = 8000.0f;  // Renderer::kShadowDepthRange (post.cpp uses it for the self-shadow bias).

bool invert3x3(const float m[12], float out[9]) {
  const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (!(std::fabs(det) > 1e-12f)) return false;
  const float r = 1.0f / det;
  const float v[9] = {(e * i - f * h) * r, (c * h - b * i) * r, (b * f - c * e) * r,
                      (f * g - d * i) * r, (a * i - c * g) * r, (c * d - a * f) * r,
                      (d * h - e * g) * r, (b * g - a * h) * r, (a * e - b * d) * r};
  std::memcpy(out, v, sizeof(v));
  return true;
}

// out = a * b for 3x4 affine matrices (implicit last row 0 0 0 1).
void mul34(const float a[12], const float b[12], float out[12]) {
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) {
      float v = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
      if (c == 3) v += a[r * 4 + 3];
      out[r * 4 + c] = v;
    }
  }
}

}  // namespace

void Renderer::shadow_caster(uint32_t tri_base, uint32_t ntri, const float m[12]) {
  if (!ntri || shadow_casters_.size() >= kMaxActorMeshes) return;
  ShadowCaster c;
  c.base = tri_base, c.ntri = ntri;
  std::memcpy(c.m, m, sizeof(c.m));
  shadow_casters_.push_back(c);
}

bool Renderer::shadows_on() const {
  return config().actor_shadows > 0.0f && !shadow_failed_ && res_ok_ && post_active() && sun_valid_ &&
         sun_strength() >= 0.5f && sun_direct() > 0.0f && !underwater_;
}

void Renderer::shadow_view_fallback() {
  if (view_valid_ || shadow_casters_.empty()) return;
  const float* m = shadow_casters_[0].m;
  float rinv[9];
  if (!invert3x3(m, rinv)) return;
  std::memcpy(view_.m, m, sizeof(view_.m));
  for (int i = 0; i < 3; ++i) view_.pos[i] = -(rinv[i * 3] * m[3] + rinv[i * 3 + 1] * m[7] + rinv[i * 3 + 2] * m[11]);
  view_valid_ = true;
  ++shadow_fallbacks_;
}


bool Renderer::shadow_ready() {
  if (shadow_ok_) return true;
  if (shadow_failed_ || !device_ || !res_ok_) return false;
  shadow_failed_ = true;
  Com<ID3DBlob> code, errors;
  if (FAILED(u9r::shader_cache::compile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "vs_shadow", "vs_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
    U9R_LOG("shadows: vs_shadow failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return false;
  }
  const D3D11_INPUT_ELEMENT_DESC le[] = {{"LIST", 0, DXGI_FORMAT_R32G32_UINT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  shadow_size_ = config().shadow_map_size;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = td.Height = UINT(shadow_size_);
  td.MipLevels = 1;
  td.ArraySize = kShadowCascades;
  td.Format = DXGI_FORMAT_R32_TYPELESS;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
  D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = DXGI_FORMAT_R32_FLOAT;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
  sv.Texture2DArray.MipLevels = 1;
  sv.Texture2DArray.ArraySize = kShadowCascades;
  D3D11_BUFFER_DESC lb{kMaxListVerts * 8, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  D3D11_BUFFER_DESC cb{64, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  // Both faces: actor parts are thin and open, and walls are seen from either side by the sun. The
  // slope bias keeps grazing faces off themselves.
  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.SlopeScaledDepthBias = 1.5f;
  rd.DepthClipEnable = FALSE;
  D3D11_DEPTH_STENCIL_DESC dd{};
  dd.DepthEnable = TRUE;
  dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  dd.DepthFunc = D3D11_COMPARISON_LESS;
  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
  sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 1.0f;
  sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  bool ok = SUCCEEDED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_shadow_)) &&
            SUCCEEDED(device_->CreateInputLayout(le, 1, code->GetBufferPointer(), code->GetBufferSize(), &shadow_layout_)) &&
            SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &shadow_tex_)) &&
            SUCCEEDED(device_->CreateShaderResourceView(shadow_tex_.Get(), &sv, &shadow_srv_)) &&
            SUCCEEDED(device_->CreateBuffer(&lb, nullptr, &shadow_list_)) &&
            SUCCEEDED(device_->CreateBuffer(&cb, nullptr, &cb_shadow_)) &&
            SUCCEEDED(device_->CreateRasterizerState(&rd, &shadow_raster_)) &&
            SUCCEEDED(device_->CreateDepthStencilState(&dd, &shadow_depth_)) &&
            SUCCEEDED(device_->CreateSamplerState(&sd, &shadow_cmp_));
  for (UINT i = 0; ok && i < kShadowCascades; ++i) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    dv.Texture2DArray.FirstArraySlice = i;
    dv.Texture2DArray.ArraySize = 1;
    ok = SUCCEEDED(device_->CreateDepthStencilView(shadow_tex_.Get(), &dv, &shadow_dsv_[i]));
  }
  if (!ok) {
    U9R_LOG("shadows: resources failed");
    return false;
  }
  U9R_LOG("shadows: %u cascades of %dx%d", kShadowCascades, shadow_size_, shadow_size_);
  shadow_failed_ = false;
  shadow_ok_ = true;
  return true;
}


// Top-down orthographic view of the terrain corners around the camera, highest surface kept (depth =
// 1 - (z - zmin) / range, LESS). Centered on the camera in whole texels so a still terrain keeps its
// rasterization while the camera moves.


// Cubes for the lights nearest the camera (light_scratch_ is sorted by how far the camera is outside
// their range), with the opaque part of the list the cascades just drew; vertex buffer, resident pool
// SRVs and depth state are still bound.

bool Renderer::shadow_render(float rows[3][4], float casc[kShadowCascades][4], float dir[3]) {
  struct Clear {
    std::vector<ShadowCaster>& v;
    ~Clear() { v.clear(); }
  } clear{shadow_casters_};
  const Config& cfg = config();
  static DWORD last_log = 0;
  const bool trace = cfg.trace_shadows && GetTickCount() - last_log >= 2000;
  if (trace) last_log = GetTickCount();
  if (shadow_casters_.empty() || !view_valid_ || !shadows_on() || !shadow_ready()) {
    if (trace)
      U9R_LOG("shadows: off: actor meshes %zu view %d post %d sun %d (strength %.2f) underwater %d res %d failed %d",
              shadow_casters_.size(), view_valid_, post_active(), sun_valid_, sun_valid_ ? sun_strength() : 0.0f,
              underwater_, res_ok_, shadow_failed_);
    return false;
  }

  // World -> camera is view_.m (x right, y depth, z up); sun_world_ points at the sun.
  float rinv[9];
  if (!invert3x3(view_.m, rinv)) return false;
  const float* s = sun_world_;
  const float f[3] = {-s[0], -s[1], -s[2]};
  float a[3] = {s[1], -s[0], 0.0f};  // cross(s, up): horizontal, unless the sun is at the zenith.
  float al = std::sqrt(a[0] * a[0] + a[1] * a[1]);
  if (al < 1e-3f) a[0] = 1.0f, a[1] = 0.0f, al = 1.0f;
  a[0] /= al, a[1] /= al;
  const float b[3] = {a[1] * f[2] - a[2] * f[1], a[2] * f[0] - a[0] * f[2], a[0] * f[1] - a[1] * f[0]};
  auto dot3 = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };

  // Camera world position from the view matrix (w = Rinv (0 - t)).
  const float t[3] = {view_.m[3], view_.m[7], view_.m[11]};
  float cpos[3];
  for (int i = 0; i < 3; ++i) cpos[i] = -(rinv[i * 3] * t[0] + rinv[i * 3 + 1] * t[1] + rinv[i * 3 + 2] * t[2]);

  // Light basis rows (world units for x/y, 0..1 depth): camera -> light for the composite, which
  // applies each cascade's center and scale itself.
  const float world_light[12] = {a[0], a[1], a[2], 0.0f, b[0], b[1], b[2], 0.0f,
                                 f[0] / (2.0f * kDepthRange), f[1] / (2.0f * kDepthRange), f[2] / (2.0f * kDepthRange),
                                 0.5f - dot3(f, cpos) / (2.0f * kDepthRange)};
  float cam_world[12];
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) cam_world[r * 4 + c] = rinv[r * 3 + c];
    cam_world[r * 4 + 3] = cpos[r];
  }
  mul34(world_light, cam_world, &rows[0][0]);
  for (int i = 0; i < 3; ++i) dir[i] = view_.m[i * 4] * s[0] + view_.m[i * 4 + 1] * s[1] + view_.m[i * 4 + 2] * s[2];
  const float dl = std::sqrt(dot3(dir, dir));
  if (dl > 0.0f) dir[0] /= dl, dir[1] /= dl, dir[2] /= dl;

  // Cascade half-sizes: near detail, mid range, then the configured reach of the actors' shadows.
  // The outer cascade ends where the shadows themselves end (they fade out before the object fade-in,
  // post.cpp): beyond it a 5000-unit cascade only spread its texels thin, and distant shadows were
  // blurry (user 2026-11-14). The middle one splits the range logarithmically.
  float outer = cfg.shadow_distance + 300.0f;
  if (object_fade_start_ > 0.0f) outer = std::min(outer, std::max(object_fade_start_ * 1.05f, 1200.0f));
  const float near_half = std::min(600.0f, outer);
  const float half[kShadowCascades] = {near_half, std::min(std::sqrt(near_half * outer), outer), outer};
  float light_cascade[kShadowCascades][12];
  for (UINT i = 0; i < kShadowCascades; ++i) {
    // The center moves in whole texels so a still caster keeps its rasterization while the camera
    // moves (no shimmering edges).
    const float texel = 2.0f * half[i] / float(shadow_size_);
    const float ca = std::floor(dot3(a, cpos) / texel) * texel, cb = std::floor(dot3(b, cpos) / texel) * texel;
    casc[i][0] = ca, casc[i][1] = cb, casc[i][2] = 1.0f / half[i], casc[i][3] = texel;
    float* m = light_cascade[i];
    for (int c = 0; c < 3; ++c) m[c] = a[c] / half[i], m[4 + c] = b[c] / half[i], m[8 + c] = world_light[8 + c];
    m[3] = -ca / half[i], m[7] = -cb / half[i], m[11] = world_light[11];
  }

  D3D11_MAPPED_SUBRESOURCE ml;
  if (FAILED(ctx_->Map(shadow_list_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ml))) return false;
  auto* list = static_cast<uint32_t*>(ml.pData);
  UINT n = 0;
  bool full = false;
  auto add = [&](uint32_t first, uint32_t count) {
    if (n + count * 3 > kMaxListVerts) {
      full = true;
      return;
    }
    for (uint32_t k = first; k < first + count; ++k)
      for (uint32_t j = 0; j < 3; ++j, ++n) list[n * 2] = (k << 2) | j, list[n * 2 + 1] = 0;
  };
  // Actor meshes are world-space too (their camera +0x44 is the view itself), so the pool positions
  // are drawn with the cascade matrix like everything else.
  for (const ShadowCaster& c : shadow_casters_) add(c.base, c.ntri);
  ctx_->Unmap(shadow_list_.Get(), 0);
  if (trace)
    U9R_LOG("shadows: actor meshes %zu (%u corners), list %s, cascades %.0f/%.0f/%.0f, view fallbacks %u, sun continuous %u "
            "/ formula mismatch %u frames",
            shadow_casters_.size(), n, full ? "FULL" : "ok", half[0], half[1], half[2], shadow_fallbacks_,
            sun_smooth_frames_, sun_mismatch_frames_);
  if (!n) return false;

  const UINT stride = 8, offset = 0;
  ctx_->IASetInputLayout(shadow_layout_.Get());
  ctx_->IASetVertexBuffers(0, 1, shadow_list_.GetAddressOf(), &stride, &offset);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_shadow_.Get(), nullptr, 0);
  ID3D11ShaderResourceView* vsrv[2] = {res_srv_[0].Get(), res_srv_[1].Get()};
  ctx_->VSSetShaderResources(8, 2, vsrv);
  ctx_->VSSetConstantBuffers(6, 1, cb_shadow_.GetAddressOf());
  ctx_->PSSetShader(nullptr, nullptr, 0);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(18, 1, &none);
  ctx_->OMSetDepthStencilState(shadow_depth_.Get(), 0);
  ctx_->RSSetState(shadow_raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(shadow_size_), float(shadow_size_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  auto set_cb = [&](UINT cascade) {
    D3D11_MAPPED_SUBRESOURCE mc;
    if (FAILED(ctx_->Map(cb_shadow_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) return false;
    std::memcpy(mc.pData, light_cascade[cascade], sizeof(light_cascade[cascade]));
    ctx_->Unmap(cb_shadow_.Get(), 0);
    return true;
  };
  for (UINT i = 0; i < kShadowCascades; ++i) {
    ctx_->OMSetRenderTargets(0, nullptr, shadow_dsv_[i].Get());
    ctx_->ClearDepthStencilView(shadow_dsv_[i].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    if (!set_cb(i)) return false;
    ctx_->Draw(n, 0);
  }
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  pipeline_bound_ = false;
  res_bound_ = false;
  bound_target_ = 0;
  return true;
}

}  // namespace u9r::glide
