#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/renderer.h"
#include "glide2x/shaders.h"

// Actor sun shadows (M11). u9.exe draws a translucent octagon under each actor (a separate object of
// type 4981, RE_NOTES "Actors and blob shadows"); mesh_path.cpp hands the actors' resident meshes
// here instead, and they are drawn from the sun into a depth map that the post composite reads.
namespace u9r::glide {
namespace {

constexpr UINT kMaxCasters = 4096;
constexpr UINT kMaxListVerts = 1u << 19;
// Depth range of the light view on each side of the camera, along the sun direction: casters lie
// above their receivers, so this only bounds terrain the shadow can still reach.
constexpr float kDepthRange = 8000.0f;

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
  if (!ntri || shadow_casters_.size() >= kMaxCasters) return;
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
  td.MipLevels = td.ArraySize = 1;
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
  D3D11_BUFFER_DESC ib{UINT(sizeof(ShadowCaster::m)) * kMaxCasters, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
                       D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, UINT(sizeof(ShadowCaster::m))};
  D3D11_SHADER_RESOURCE_VIEW_DESC iv{};
  iv.Format = DXGI_FORMAT_UNKNOWN;
  iv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
  iv.Buffer.NumElements = kMaxCasters;
  D3D11_BUFFER_DESC lb{kMaxListVerts * 8, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  // Both faces: actor parts are thin and open. The slope bias keeps grazing faces off themselves.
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
  if (FAILED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_shadow_)) ||
      FAILED(device_->CreateInputLayout(le, 1, code->GetBufferPointer(), code->GetBufferSize(), &shadow_layout_)) ||
      FAILED(device_->CreateTexture2D(&td, nullptr, &shadow_tex_)) ||
      FAILED(device_->CreateDepthStencilView(shadow_tex_.Get(), &dv, &shadow_dsv_)) ||
      FAILED(device_->CreateShaderResourceView(shadow_tex_.Get(), &sv, &shadow_srv_)) ||
      FAILED(device_->CreateBuffer(&ib, nullptr, &shadow_inst_)) ||
      FAILED(device_->CreateShaderResourceView(shadow_inst_.Get(), &iv, &shadow_inst_srv_)) ||
      FAILED(device_->CreateBuffer(&lb, nullptr, &shadow_list_)) ||
      FAILED(device_->CreateRasterizerState(&rd, &shadow_raster_)) ||
      FAILED(device_->CreateDepthStencilState(&dd, &shadow_depth_)) ||
      FAILED(device_->CreateSamplerState(&sd, &shadow_cmp_))) {
    U9R_LOG("shadows: resources failed");
    return false;
  }
  U9R_LOG("shadows: %dx%d shadow map", shadow_size_, shadow_size_);
  shadow_failed_ = false;
  shadow_ok_ = true;
  return true;
}

bool Renderer::shadow_render(float rows[3][4], float dir[3], float& texel) {
  struct Clear {
    std::vector<ShadowCaster>& v;
    ~Clear() { v.clear(); }
  } clear{shadow_casters_};
  static DWORD last_log = 0;
  const bool trace = config().trace_shadows && GetTickCount() - last_log >= 2000;
  if (trace) last_log = GetTickCount();
  if (shadow_casters_.empty() || !view_valid_ || !shadows_on() || !shadow_ready()) {
    if (trace)
      U9R_LOG("shadows: off: casters %zu view %d post %d sun %d (strength %.2f) underwater %d res %d failed %d",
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

  // Camera world position from the view matrix (w = Rinv (0 - t)).
  const float t[3] = {view_.m[3], view_.m[7], view_.m[11]};
  float cpos[3];
  for (int i = 0; i < 3; ++i) cpos[i] = -(rinv[i * 3] * t[0] + rinv[i * 3 + 1] * t[1] + rinv[i * 3 + 2] * t[2]);

  // Half-size: the caster distance plus a margin for their extent. The center moves in whole texels
  // so a still caster keeps its rasterization while the camera moves (no shimmering edges).
  const float half = config().shadow_distance + 300.0f;
  texel = 2.0f * half / float(shadow_size_);
  auto dot3 = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
  const float ca = std::floor(dot3(a, cpos) / texel) * texel, cb = std::floor(dot3(b, cpos) / texel) * texel;
  const float world_light[12] = {a[0] / half, a[1] / half, a[2] / half, -ca / half,
                                 b[0] / half, b[1] / half, b[2] / half, -cb / half,
                                 f[0] / (2.0f * kDepthRange), f[1] / (2.0f * kDepthRange), f[2] / (2.0f * kDepthRange),
                                 0.5f - dot3(f, cpos) / (2.0f * kDepthRange)};
  // Camera -> world as an affine 3x4: Rinv (c - t).
  float cam_world[12];
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) cam_world[r * 4 + c] = rinv[r * 3 + c];
    cam_world[r * 4 + 3] = cpos[r];
  }
  mul34(world_light, cam_world, &rows[0][0]);
  for (int i = 0; i < 3; ++i) dir[i] = view_.m[i * 4] * s[0] + view_.m[i * 4 + 1] * s[1] + view_.m[i * 4 + 2] * s[2];
  const float dl = std::sqrt(dot3(dir, dir));
  if (dl > 0.0f) dir[0] /= dl, dir[1] /= dl, dir[2] /= dl;

  D3D11_MAPPED_SUBRESOURCE mi, ml;
  if (FAILED(ctx_->Map(shadow_inst_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mi))) return false;
  if (FAILED(ctx_->Map(shadow_list_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ml))) {
    ctx_->Unmap(shadow_inst_.Get(), 0);
    return false;
  }
  auto* inst = static_cast<float*>(mi.pData);
  auto* list = static_cast<uint32_t*>(ml.pData);
  UINT n = 0;
  for (UINT i = 0; i < shadow_casters_.size(); ++i) {
    const ShadowCaster& c = shadow_casters_[i];
    if (n + c.ntri * 3 > kMaxListVerts) break;
    mul34(&rows[0][0], c.m, inst + i * 12);
    for (uint32_t k = 0; k < c.ntri; ++k) {
      for (uint32_t j = 0; j < 3; ++j) {
        list[n * 2] = ((c.base + k) << 2) | j;
        list[n * 2 + 1] = i;
        ++n;
      }
    }
  }
  ctx_->Unmap(shadow_list_.Get(), 0);
  ctx_->Unmap(shadow_inst_.Get(), 0);
  if (trace) {
    // First caster's origin: world (camera -> world of its translation) and light coordinates.
    const ShadowCaster& c0 = shadow_casters_[0];
    float w[3], l[3];
    for (int r = 0; r < 3; ++r) w[r] = cam_world[r * 4] * c0.m[3] + cam_world[r * 4 + 1] * c0.m[7] + cam_world[r * 4 + 2] * c0.m[11] + cam_world[r * 4 + 3];
    for (int r = 0; r < 3; ++r) l[r] = inst[r * 4 + 3];
    // How many casters were drawn with exactly this frame's view matrix (world-space meshes).
    uint32_t same = 0;
    for (const ShadowCaster& c : shadow_casters_) {
      float e = 0.0f;
      for (int i = 0; i < 12; ++i) e = std::max(e, std::fabs(c.m[i] - view_.m[i]) / (i % 4 == 3 ? 1000.0f : 1.0f));
      same += e < 1e-4f;
    }
    U9R_LOG("shadows: %u of %zu casters use the view matrix, %u view fallbacks since start", same, shadow_casters_.size(),
            shadow_fallbacks_);
    U9R_LOG("shadows: casters %zu, %u corners, camera from matrix (%.0f %.0f %.0f) +0xc4 (%.0f %.0f %.0f), half %.0f, "
            "sun (%.3f %.3f %.3f) camera-space (%.3f %.3f %.3f), caster 0 world (%.0f %.0f %.0f) light (%.3f %.3f %.4f)",
            shadow_casters_.size(), n, cpos[0], cpos[1], cpos[2], view_.pos[0], view_.pos[1], view_.pos[2], half, s[0], s[1],
            s[2], dir[0], dir[1], dir[2], w[0], w[1], w[2], l[0], l[1], l[2]);
  }

  const UINT stride = 8, offset = 0;
  ctx_->IASetInputLayout(shadow_layout_.Get());
  ctx_->IASetVertexBuffers(0, 1, shadow_list_.GetAddressOf(), &stride, &offset);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_shadow_.Get(), nullptr, 0);
  ID3D11ShaderResourceView* vsrv[2] = {res_srv_[0].Get(), res_srv_[1].Get()};
  ctx_->VSSetShaderResources(8, 2, vsrv);
  ctx_->VSSetShaderResources(12, 1, shadow_inst_srv_.GetAddressOf());
  ctx_->PSSetShader(nullptr, nullptr, 0);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(18, 1, &none);
  ctx_->OMSetRenderTargets(0, nullptr, shadow_dsv_.Get());
  ctx_->OMSetDepthStencilState(shadow_depth_.Get(), 0);
  ctx_->RSSetState(shadow_raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(shadow_size_), float(shadow_size_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->ClearDepthStencilView(shadow_dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  ctx_->Draw(n, 0);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  ctx_->VSSetShaderResources(12, 1, &none);
  pipeline_bound_ = false;
  res_bound_ = false;
  bound_target_ = 0;
  return n > 0;
}

}  // namespace u9r::glide
