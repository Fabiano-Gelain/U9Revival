#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/shader_cache.h"
#include "glide2x/renderer.h"
#include "glide2x/shaders.h"

// Planar water reflections (M11). The sea is one flat plane (RE_NOTES M8) and every resident mesh is
// world-space (RE_NOTES mesh census), so the frame's resident batches are recorded as they are drawn
// and replayed after the scene with the world mirrored about the nearest water plane, into a target at
// the SSR size. ps_ssr reads it for water pixels on that plane: whole objects reflect, including the
// parts above the screen or hidden behind others, where screen-space rays only found the sky. The
// engine culls objects to the camera's frustum, so objects entirely off screen are still missing.
namespace u9r::glide {
namespace {

constexpr UINT kMaxCorners = 1u << 21;
// Water pixels within this height of the plane take the planar reflection (wave amplitude and depth
// reconstruction error); other water levels keep the screen-space rays.
constexpr float kPlaneTolerance = 40.0f;

}  // namespace

bool Renderer::planar_recording() const {
  const Config& cfg = config();
  return cfg.planar_reflections && cfg.reflections > 0.0f && cfg.voodoo_depth && world_drawing_ && !underwater_ &&
         !planar_failed_ && post_on_;
}

void Renderer::planar_record(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts) {
  // Water itself (marked) and the target cursor (NO_FX) do not reflect.
  if (s.ui || s.backdrop || (s.c.flags[0] & (1024u | 2048u)) || !nverts) return;
  if (planar_list_.size() / 2 + nverts > kMaxCorners) return;
  PlanarBatch b;
  b.s = s;
  for (int i = 0; i < kNumTmus; ++i) b.hold[i] = s.srv[i];
  b.st[0] = st[0], b.st[1] = st[1];
  b.first = uint32_t(planar_list_.size() / 2);
  b.count = uint32_t(nverts);
  planar_list_.insert(planar_list_.end(), list, list + nverts * 2);
  planar_batches_.push_back(std::move(b));
}

void Renderer::planar_frame_end() {
  planar_batches_.clear();
  planar_list_.clear();
  planar_d2_ = -1.0f;
}

bool Renderer::planar_render(float out[4]) {
  const Config& cfg = config();
  static DWORD last_log = 0;
  const bool trace = cfg.trace_post && GetTickCount() - last_log >= 2000;
  if (trace) {
    last_log = GetTickCount();
    U9R_LOG("planar: batches %zu, corners %zu, plane %s %.1f (distance %.0f), camera z %.1f, view %d",
            planar_batches_.size(), planar_list_.size() / 2, planar_d2_ >= 0.0f ? "at" : "none", planar_h_,
            planar_d2_ >= 0.0f ? std::sqrt(planar_d2_) : 0.0f, view_.pos[2], view_valid_);
  }
  if (planar_batches_.empty() || planar_d2_ < 0.0f || !view_valid_ || !proj_valid_ || !res_ok_ || !ssr_w_) return false;
  // Under water the surface is seen from below (no reflection there).
  if (view_.pos[2] <= planar_h_) return false;

  if (!vs_res_mirror_ && !planar_failed_) {
    planar_failed_ = true;
    Com<ID3DBlob> code, errors;
    if (FAILED(u9r::shader_cache::compile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_planar", nullptr, nullptr, "vs_res_mirror",
                          "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) ||
        FAILED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_res_mirror_))) {
      U9R_LOG("planar: vs_res_mirror failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
      return false;
    }
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_BUFFER_DESC vb{kMaxCorners * 8, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(device_->CreateRasterizerState(&rd, &planar_raster_)) ||
        FAILED(device_->CreateBuffer(&vb, nullptr, &planar_vb_))) {
      U9R_LOG("planar: resources failed");
      return false;
    }
    planar_failed_ = false;
  }
  if (!vs_res_mirror_) return false;
  if (planar_w_ != ssr_w_ || planar_h_px_ != ssr_h_) {
    planar_rtv_.Reset(), planar_dsv_.Reset(), planar_col_srv_.Reset(), planar_depth_srv_.Reset();
    planar_col_tex_.Reset(), planar_depth_tex_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = ssr_w_, td.Height = ssr_h_;
    td.MipLevels = td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_TEXTURE2D_DESC dd = td;
    dd.Format = DXGI_FORMAT_R32_TYPELESS;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &planar_col_tex_)) ||
        FAILED(device_->CreateRenderTargetView(planar_col_tex_.Get(), nullptr, &planar_rtv_)) ||
        FAILED(device_->CreateShaderResourceView(planar_col_tex_.Get(), nullptr, &planar_col_srv_)) ||
        FAILED(device_->CreateTexture2D(&dd, nullptr, &planar_depth_tex_)) ||
        FAILED(device_->CreateDepthStencilView(planar_depth_tex_.Get(), &dv, &planar_dsv_)) ||
        FAILED(device_->CreateShaderResourceView(planar_depth_tex_.Get(), &sv, &planar_depth_srv_))) {
      U9R_LOG("planar: %ux%u targets failed", ssr_w_, ssr_h_);
      planar_failed_ = true;
      return false;
    }
    planar_w_ = ssr_w_, planar_h_px_ = ssr_h_;
    U9R_LOG("planar: reflection target %ux%u", planar_w_, planar_h_px_);
  }

  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(planar_vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, planar_list_.data(), planar_list_.size() * 4);
  ctx_->Unmap(planar_vb_.Get(), 0);
  upload_instances();

  // ps_main's per-fragment fog reads pixel positions in scene-target units and the height falloff
  // along the view ray; the mirrored geometry lies below the water, so it takes the flat table fog.
  float saved_fog[kFogExt];
  std::memcpy(saved_fog, fog_ext_, sizeof(saved_fog));
  fog_ext_[0] = 0.0f;
  fog_ext_[12] = float(game_w_) / float(planar_w_);
  fog_ext_[13] = float(game_h_) / float(planar_h_px_);
  fog_ext_[26] = 1.0f / float(planar_w_);
  fog_ext_[27] = 1.0f / float(planar_h_px_);
  upload_fog();

  pipeline_bound_ = false;
  bind_pipeline();
  const UINT stride = 8, offset = 0;
  ctx_->IASetInputLayout(res_layout_.Get());
  ctx_->IASetVertexBuffers(0, 1, planar_vb_.GetAddressOf(), &stride, &offset);
  ctx_->VSSetShader(vs_res_mirror_.Get(), nullptr, 0);
  ctx_->VSSetConstantBuffers(4, 1, cb_res_.GetAddressOf());
  ID3D11ShaderResourceView* vsrv[4] = {res_srv_[0].Get(), res_srv_[1].Get(), res_srv_[2].Get(), res_srv_[3].Get()};
  ctx_->VSSetShaderResources(8, 4, vsrv);
  ctx_->RSSetState(planar_raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(planar_w_), float(planar_h_px_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->OMSetRenderTargets(1, planar_rtv_.GetAddressOf(), planar_dsv_.Get());
  const float clear[4] = {};
  ctx_->ClearRenderTargetView(planar_rtv_.Get(), clear);
  ctx_->ClearDepthStencilView(planar_dsv_.Get(), D3D11_CLEAR_DEPTH, scene_clear_depth_, 0);

  float cbv[20] = {2.0f / game_w_, 2.0f / game_h_, origin_ == GR_ORIGIN_LOWER_LEFT ? 1.0f : 0.0f, 0.0f,
                   0.0f, 0.0f, 1.0f, planar_h_};
  std::memcpy(cbv + 8, view_.m, sizeof(view_.m));
  bool cb_set = false;
  for (const PlanarBatch& b : planar_batches_) {
    if (!cb_set || cbv[4] != b.st[0] || cbv[5] != b.st[1]) {
      cbv[4] = b.st[0], cbv[5] = b.st[1];
      if (FAILED(ctx_->Map(cb_res_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
      std::memcpy(m.pData, cbv, sizeof(cbv));
      ctx_->Unmap(cb_res_.Get(), 0);
      cb_set = true;
    }
    ID3D11BlendState* blend = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    bind_snapshot(b.s, &blend, &depth);
    set_om(blend, depth);
    ctx_->Draw(b.count, b.first);
  }

  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  std::memcpy(fog_ext_, saved_fog, sizeof(saved_fog));
  upload_fog();
  res_cb_valid_ = false;
  pipeline_bound_ = false;
  res_bound_ = false;
  bound_target_ = 0;
  if (trace) U9R_LOG("planar: drawn into %ux%u", planar_w_, planar_h_px_);
  out[0] = 1.0f;
  out[1] = planar_h_;
  out[2] = kPlaneTolerance;
  out[3] = scene_clear_depth_;
  return true;
}

}  // namespace u9r::glide
