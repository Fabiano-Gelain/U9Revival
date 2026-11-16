#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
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
         sun_strength() >= 0.5f && !underwater_;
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

int Renderer::shadow_cutout_key(float s_scale, float t_scale) {
  const TmuState& t = st_.tmu[0];
  if (st_.alpha_test_func == GR_CMP_ALWAYS || st_.alpha_test_func == GR_CMP_NEVER || !t.sourced ||
      !format_has_alpha(t.format) || !(s_scale > 0.0f) || !(t_scale > 0.0f))
    return -1;
  ID3D11ShaderResourceView* srv = texmem_.resolve(0, t.addr);
  if (!srv) return -1;
  // Same mapping as the scene: Glide s/t (= engine u/v x texture info scale) span 0..256 along the
  // texture's longer side (snapshot's tex_scale).
  const int w = t.aspect <= 3 ? 8 : 8 >> (t.aspect - 3), h = t.aspect >= 3 ? 8 : 8 >> (3 - t.aspect);
  const float uv[2] = {s_scale * 8.0f / (256.0f * float(w)), t_scale * 8.0f / (256.0f * float(h))};
  const float ref = float(st_.alpha_ref) / 255.0f;
  for (size_t i = 0; i < shadow_cutouts_.size(); ++i) {
    const ShadowCutout& c = shadow_cutouts_[i];
    if (c.srv.Get() == srv && c.uv[0] == uv[0] && c.uv[1] == uv[1] && c.ref == ref) return int(i);
  }
  if (shadow_cutouts_.size() >= 4096) return -1;
  ShadowCutout c;
  c.srv = srv;
  c.uv[0] = uv[0], c.uv[1] = uv[1], c.ref = ref;
  shadow_cutouts_.push_back(c);
  if (config().trace_shadows)
    U9R_LOG("shadows: cutout texture %zu: format %d, aspect %d, alpha test func %d ref %d, uv scale %.4f %.4f",
            shadow_cutouts_.size() - 1, t.format, t.aspect, st_.alpha_test_func, st_.alpha_ref, uv[0], uv[1]);
  return int(shadow_cutouts_.size() - 1);
}

bool Renderer::shadow_ready() {
  if (shadow_ok_) return true;
  if (shadow_failed_ || !device_ || !res_ok_) return false;
  shadow_failed_ = true;
  Com<ID3DBlob> code, errors;
  if (FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "vs_shadow", "vs_5_0",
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
  Com<ID3DBlob> vcut, pcut, pcan;
  if (FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "vs_shadow_cut", "vs_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vcut, &errors)) ||
      FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "ps_shadow_cut", "ps_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pcut, &errors)) ||
      FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "ps_shadow_canopy", "ps_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pcan, &errors))) {
    U9R_LOG("shadows: cutout shaders failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return false;
  }
  D3D11_SAMPLER_DESC wd{};
  wd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  wd.AddressU = wd.AddressV = wd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
  wd.MaxLOD = D3D11_FLOAT32_MAX;
  bool ok = SUCCEEDED(device_->CreateVertexShader(vcut->GetBufferPointer(), vcut->GetBufferSize(), nullptr, &vs_shadow_cut_)) &&
            SUCCEEDED(device_->CreatePixelShader(pcut->GetBufferPointer(), pcut->GetBufferSize(), nullptr, &ps_shadow_cut_)) &&
            SUCCEEDED(device_->CreatePixelShader(pcan->GetBufferPointer(), pcan->GetBufferSize(), nullptr, &ps_shadow_canopy_)) &&
            SUCCEEDED(device_->CreateSamplerState(&wd, &shadow_wrap_)) &&
            SUCCEEDED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_shadow_)) &&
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
  point_shadow_init();
  terrain_height_init();
  return true;
}

void Renderer::terrain_height_init() {
  if (!config().terrain_shadows) return;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = td.Height = kHeightSize;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R32_TYPELESS;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
  D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
  dv.Format = DXGI_FORMAT_D32_FLOAT;
  dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = DXGI_FORMAT_R32_FLOAT;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  sv.Texture2D.MipLevels = 1;
  if (FAILED(device_->CreateTexture2D(&td, nullptr, &height_tex_)) ||
      FAILED(device_->CreateDepthStencilView(height_tex_.Get(), &dv, &height_dsv_)) ||
      FAILED(device_->CreateShaderResourceView(height_tex_.Get(), &sv, &height_srv_))) {
    height_srv_.Reset();
    U9R_LOG("terrain shadows: resources failed");
    return;
  }
  U9R_LOG("terrain shadows: heightmap %dx%d over %.0f units", kHeightSize, kHeightSize, 2.0f * kHeightHalf);
}

// Top-down orthographic view of the terrain corners around the camera, highest surface kept (depth =
// 1 - (z - zmin) / range, LESS). Centered on the camera in whole texels so a still terrain keeps its
// rasterization while the camera moves.
void Renderer::terrain_height_render() {
  height_valid_ = false;
  if (!height_srv_ || !terrain_n_ || !view_valid_) return;
  const float texel = 2.0f * kHeightHalf / float(kHeightSize);
  height_center_[0] = std::floor(view_.pos[0] / texel) * texel;
  height_center_[1] = std::floor(view_.pos[1] / texel) * texel;
  height_zmin_ = view_.pos[2] - 0.5f * kHeightRange;
  D3D11_MAPPED_SUBRESOURCE mc;
  if (FAILED(ctx_->Map(cb_shadow_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) return;
  const float ih = 1.0f / kHeightHalf, ir = 1.0f / kHeightRange;
  const float data[16] = {ih, 0, 0, -height_center_[0] * ih,
                          0, ih, 0, -height_center_[1] * ih,
                          0, 0, -ir, 1.0f + height_zmin_ * ir,
                          0, 0, 0, 0};
  std::memcpy(mc.pData, data, sizeof(data));
  ctx_->Unmap(cb_shadow_.Get(), 0);
  ctx_->VSSetShader(vs_shadow_.Get(), nullptr, 0);
  ctx_->PSSetShader(nullptr, nullptr, 0);
  ctx_->VSSetConstantBuffers(6, 1, cb_shadow_.GetAddressOf());
  ctx_->OMSetDepthStencilState(shadow_depth_.Get(), 0);
  ctx_->RSSetState(shadow_raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(kHeightSize), float(kHeightSize), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->OMSetRenderTargets(0, nullptr, height_dsv_.Get());
  ctx_->ClearDepthStencilView(height_dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  ctx_->Draw(terrain_n_, terrain_start_);
  height_valid_ = true;
}

void Renderer::point_shadow_init() {
  const Config& cfg = config();
  if (cfg.point_shadows <= 0) return;
  Com<ID3DBlob> code, errors;
  if (FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_shadow", nullptr, nullptr, "vs_point_shadow",
                        "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
    U9R_LOG("point shadows: vs failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return;
  }
  point_size_ = cfg.point_shadow_size;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = td.Height = UINT(point_size_);
  td.MipLevels = 1;
  td.ArraySize = kPointShadows * 6;
  td.Format = DXGI_FORMAT_R32_TYPELESS;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
  td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
  D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = DXGI_FORMAT_R32_FLOAT;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
  sv.TextureCubeArray.MipLevels = 1;
  sv.TextureCubeArray.NumCubes = kPointShadows;
  // Perspective faces need near-plane clipping (the sun pass is orthographic and disables it).
  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.SlopeScaledDepthBias = 1.5f;
  rd.DepthClipEnable = TRUE;
  D3D11_BUFFER_DESC cb{32, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  bool ok = SUCCEEDED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_point_shadow_)) &&
            SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &point_tex_)) &&
            SUCCEEDED(device_->CreateShaderResourceView(point_tex_.Get(), &sv, &point_srv_)) &&
            SUCCEEDED(device_->CreateRasterizerState(&rd, &point_raster_)) &&
            SUCCEEDED(device_->CreateBuffer(&cb, nullptr, &cb_point_));
  for (int i = 0; ok && i < kPointShadows * 6; ++i) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    dv.Texture2DArray.FirstArraySlice = UINT(i);
    dv.Texture2DArray.ArraySize = 1;
    ok = SUCCEEDED(device_->CreateDepthStencilView(point_tex_.Get(), &dv, &point_dsv_[i]));
  }
  if (!ok) {
    point_srv_.Reset();
    U9R_LOG("point shadows: resources failed");
    return;
  }
  U9R_LOG("point shadows: %d lights, cube faces %dx%d", kPointShadows, point_size_, point_size_);
}

// Cubes for the lights nearest the camera (light_scratch_ is sorted by how far the camera is outside
// their range), with the opaque part of the list the cascades just drew; vertex buffer, resident pool
// SRVs and depth state are still bound.
void Renderer::point_shadow_render(UINT opaque_n) {
  point_n_ = 0;
  point_prev_n_ = 0;
  point_corners_ = 0;
  if (!point_srv_ || !opaque_n || config().point_lights <= 0.0f) return;
  const int n = std::min({config().point_shadows, int(kPointShadows), light_count_});
  if (n <= 0) return;
  ctx_->VSSetShader(vs_point_shadow_.Get(), nullptr, 0);
  ctx_->PSSetShader(nullptr, nullptr, 0);
  ctx_->VSSetConstantBuffers(10, 1, cb_point_.GetAddressOf());
  ctx_->RSSetState(point_raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(point_size_), float(point_size_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  for (int k = 0; k < n; ++k) {
    const LightItem& l = light_scratch_[k];
    // Segments whose sphere reaches into the light's range, contiguous ones merged into one draw.
    point_runs_.clear();
    for (const PointSeg& s : point_segs_) {
      if (s.start + s.count > opaque_n) continue;
      if (s.r >= 0.0f) {
        const float dx = s.c[0] - l.pos[0], dy = s.c[1] - l.pos[1], dz = s.c[2] - l.pos[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) - s.r > l.range) continue;
      }
      if (!point_runs_.empty() && point_runs_.back().first + point_runs_.back().second == s.start)
        point_runs_.back().second += s.count;
      else
        point_runs_.push_back({s.start, s.count});
    }
    point_corners_ += [&] { UINT t = 0; for (const auto& r : point_runs_) t += r.second; return t; }();
    for (int f = 0; f < 6; ++f) {
      ID3D11DepthStencilView* dsv = point_dsv_[k * 6 + f].Get();
      ctx_->OMSetRenderTargets(0, nullptr, dsv);
      ctx_->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
      D3D11_MAPPED_SUBRESOURCE m;
      if (FAILED(ctx_->Map(cb_point_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
      const float data[8] = {l.pos[0], l.pos[1], l.pos[2], l.range, float(f), point_near(l.range), 0, 0};
      std::memcpy(m.pData, data, sizeof(data));
      ctx_->Unmap(cb_point_.Get(), 0);
      for (const auto& run : point_runs_) ctx_->Draw(run.second, run.first);
    }
  }
  point_n_ = point_prev_n_ = n;
}

bool Renderer::shadow_render(float rows[3][4], float casc[kShadowCascades][4], float dir[3]) {
  struct Clear {
    std::vector<ShadowCaster>& v;
    ~Clear() { v.clear(); }
  } clear{shadow_casters_};
  const Config& cfg = config();
  static DWORD last_log = 0;
  const bool trace = cfg.trace_shadows && GetTickCount() - last_log >= 2000;
  if (trace) last_log = GetTickCount();
  const bool scene = cfg.scene_shadows;
  if ((shadow_casters_.empty() && !scene) || !view_valid_ || !shadows_on() || !shadow_ready()) {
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

  // Cascade half-sizes: near detail, mid range, then the configured reach (actors only: their range).
  // The outer cascade ends where the shadows themselves end (they fade out before the object fade-in,
  // post.cpp): beyond it a 5000-unit cascade only spread its texels thin, and distant shadows were
  // blurry (user 2026-11-14). The middle one splits the range logarithmically.
  float outer = scene ? cfg.scene_shadow_distance : cfg.shadow_distance + 300.0f;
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
  const UINT actor_corners = n;
  point_segs_.clear();
  if (n) point_segs_.push_back({0, n, {0, 0, 0}, -1.0f});
  uint32_t statics = 0;
  // Cutout groups, collected as (texture entry, first pool triangle, count) and written after the
  // opaque ones grouped by entry: one textured draw per entry.
  cut_scratch_.clear();
  terrain_scratch_.clear();
  if (scene) {
    // Reach of the outer cascade around the camera: its square's corner plus the caster's own size.
    const float reach = outer * 1.42f;
    // Casters stay after their geometry was last drawn: u9.exe only draws what is in the camera's
    // frustum, and with a 10-second age limit the shadows of buildings behind the camera vanished
    // (effects review 2026-11-14). A caster whose sphere lies wholly inside the view but was not drawn
    // this frame is gone from the world (picked up, destroyed, unloaded) and is dropped.
    const float* pj = view_.proj;
    const float gw = float(game_w_), gh = float(game_h_);
    auto inside_view = [&](const float* w, float r) {
      float q[3];
      for (int i = 0; i < 3; ++i)
        q[i] = view_.m[i * 4] * w[0] + view_.m[i * 4 + 1] * w[1] + view_.m[i * 4 + 2] * w[2] + view_.m[i * 4 + 3];
      // Not near the camera (meshes closer than ~61 units take the CPU path and note no casters) and
      // not where objects fade out by distance.
      if (q[1] < r + 100.0f || q[1] > object_fade_start_ * 0.8f) return false;
      // Screen extent of the sphere (game pixels), every side inside the screen.
      const float sx = pj[0] * q[0] / q[1] + pj[2], sy = pj[3] - pj[1] * q[2] / q[1];
      const float rx = pj[0] * r / (q[1] - r), ry = pj[1] * r / (q[1] - r);
      return sx - rx > 0.0f && sx + rx < gw && sy - ry > 0.0f && sy + ry < gh;
    };
    const bool keep = cfg.shadow_keep_casters;
    // Indoors the building's exterior (roof, outer walls) is no longer drawn, so its casters aged out
    // ~10 s after entering and the rooms turned sunlit (church, user s478 vs s479, 2026-11-15): no
    // aging while the camera is in an interior space; outside, casters re-noted by their draws stay.
    const bool indoor = interior();
    gpu_mesh::for_each_caster(frame_index_, keep, [&](const gpu_mesh::Caster& c) {
      // With InteriorShadow the interior mark shades the rooms, so casters age as usual indoors: kept
      // forever, the list grew to ~4400 casters / 1M corners in a few minutes inside the church
      // (TraceShadows 2026-11-15), and the shadow pass to 48 ms with the point-light cubes.
      // 60 s: u9.exe only draws what is in the view, so with 10 s the shadows of objects behind the camera
      // went away and came back when turning (user 2026-11-15, effects review item 2).
      if (!keep && !(indoor && !cfg.interior_shadow) && c.age > 3600) return;
      // Only after half a second on screen without being drawn: thousands of on-screen casters per
      // 2 s missed a single frame's draw and were dropped, so their shadows (whole terrain cells too)
      // flickered and showed as missing rectangles (TraceShadows, user s423/s426, 2026-11-14).
      if (keep && c.age > 30 && proj_valid_ && object_fade_start_ > 0.0f && inside_view(c.center, c.radius)) {
        *c.last_cast = 0;
        ++shadow_drops_;
        return;
      }
      if (c.age > 0) ++shadow_kept_;
      const float dx = c.center[0] - cpos[0], dy = c.center[1] - cpos[1];
      if (std::sqrt(dx * dx + dy * dy) - c.radius > reach) return;
      // Terrain goes to the heightmap: in the cascades it shaded itself (striped acne on grazing slopes)
      // and only cast while recently drawn (user s541, 2026-11-15).
      if (c.terrain && cfg.terrain_shadows && height_srv_) {
        for (uint32_t r = 0; r < c.nranges; ++r)
          terrain_scratch_.push_back({c.base + (c.ranges[r] >> 16), c.ranges[r] & 0xffff});
        return;
      }
      ++statics;
      const UINT seg0 = n;
      for (uint32_t r = 0; r < c.nranges; ++r) add(c.base + (c.ranges[r] >> 16), c.ranges[r] & 0xffff);
      if (n > seg0) point_segs_.push_back({seg0, n - seg0, {c.center[0], c.center[1], c.center[2]}, c.radius});
      for (uint32_t r = 0; r < c.ncut; ++r)
        if (c.cut_keys[r] < shadow_cutouts_.size() || c.cut_keys[r] == gpu_mesh::kCanopyKey)
          cut_scratch_.push_back({c.cut_keys[r], c.base + (c.cut_ranges[r] >> 16), c.cut_ranges[r] & 0xffff});
    });
  }
  const UINT opaque_n = n;
  std::sort(cut_scratch_.begin(), cut_scratch_.end(), [](const CutRange& x, const CutRange& y) { return x.key < y.key; });
  cut_segments_.clear();
  for (const CutRange& c : cut_scratch_) {
    if (cut_segments_.empty() || cut_segments_.back().key != c.key) cut_segments_.push_back({c.key, n, 0});
    const UINT before = n;
    add(c.first, c.count);
    cut_segments_.back().count += n - before;
  }
  terrain_start_ = n;
  for (const auto& t : terrain_scratch_) add(t.first, t.second);
  terrain_n_ = n - terrain_start_;
  ctx_->Unmap(shadow_list_.Get(), 0);
  if (trace)
    U9R_LOG("shadows: actor meshes %zu (%u corners), static casters %u (%u corners, cutout %u corners in %zu textures of %zu), "
            "list %s, cascades %.0f/%.0f/%.0f, view fallbacks %u, sun continuous %u / formula mismatch %u frames; "
            "casters dropped on screen %u, kept off screen %u (since last line), superseded %u; "
            "point cubes %d, corners per cube %llu (last frame)",
            shadow_casters_.size(), actor_corners, statics, opaque_n - actor_corners, n - opaque_n, cut_segments_.size(),
            shadow_cutouts_.size(), full ? "FULL" : "ok",
            half[0], half[1], half[2], shadow_fallbacks_, sun_smooth_frames_, sun_mismatch_frames_, shadow_drops_,
            shadow_kept_, gpu_mesh::take_superseded(), point_prev_n_,
            point_prev_n_ > 0 ? (unsigned long long)(point_corners_ / point_prev_n_) : 0ull);
  if (trace) shadow_drops_ = shadow_kept_ = 0;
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
  auto set_cb = [&](UINT cascade, const ShadowCutout* cut) {
    D3D11_MAPPED_SUBRESOURCE mc;
    if (FAILED(ctx_->Map(cb_shadow_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) return false;
    float data[16] = {};
    std::memcpy(data, light_cascade[cascade], sizeof(light_cascade[cascade]));
    if (cut) data[12] = cut->uv[0], data[13] = cut->uv[1], data[14] = cut->ref;
    std::memcpy(mc.pData, data, sizeof(data));
    ctx_->Unmap(cb_shadow_.Get(), 0);
    return true;
  };
  ctx_->PSSetSamplers(0, 1, shadow_wrap_.GetAddressOf());
  ctx_->PSSetConstantBuffers(6, 1, cb_shadow_.GetAddressOf());
  for (UINT i = 0; i < kShadowCascades; ++i) {
    ctx_->OMSetRenderTargets(0, nullptr, shadow_dsv_[i].Get());
    ctx_->ClearDepthStencilView(shadow_dsv_[i].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    if (opaque_n) {
      ctx_->VSSetShader(vs_shadow_.Get(), nullptr, 0);
      ctx_->PSSetShader(nullptr, nullptr, 0);
      if (!set_cb(i, nullptr)) return false;
      ctx_->Draw(opaque_n, 0);
    }
    if (!cut_segments_.empty()) {
      ctx_->VSSetShader(vs_shadow_cut_.Get(), nullptr, 0);
      ctx_->PSSetShader(ps_shadow_cut_.Get(), nullptr, 0);
      for (const CutSegment& seg : cut_segments_) {
        if (seg.key == gpu_mesh::kCanopyKey) {
          ShadowCutout canopy;
          canopy.uv[0] = canopy.uv[1] = 0.0f;
          canopy.ref = config().tree_canopy_density;
          if (!set_cb(i, &canopy)) return false;
          ctx_->PSSetShader(ps_shadow_canopy_.Get(), nullptr, 0);
          ctx_->Draw(seg.count, seg.start);
          ctx_->PSSetShader(ps_shadow_cut_.Get(), nullptr, 0);
          continue;
        }
        const ShadowCutout& cut = shadow_cutouts_[seg.key];
        if (!set_cb(i, &cut)) return false;
        ctx_->PSSetShaderResources(0, 1, cut.srv.GetAddressOf());
        ctx_->Draw(seg.count, seg.start);
      }
    }
  }
  ctx_->PSSetShaderResources(0, 1, &none);
  ctx_->PSSetShader(nullptr, nullptr, 0);
  terrain_height_render();
  point_shadow_render(opaque_n);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  pipeline_bound_ = false;
  res_bound_ = false;
  bound_target_ = 0;
  return true;
}

}  // namespace u9r::glide
