#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/renderer.h"

// M17 frame interpolation, step 1: the tick's world draws are recorded in draw order (resident lists,
// screen-space world vertices, deferred water vertices, UI depth-only writes, GPU water, clears) and
// replayed through the same draw paths into a second set of scene/water targets. The UI depth writes
// matter: u9.exe draws translucent world geometry and the Avatar's shadow after the HUD, and the HUD's
// depth hides them (renderer.cpp flush_verts). GPU water, instance and resident-list buffers keep this
// tick's contents until the next tick's first upload, so the replay reuses them.
namespace u9r::glide {

bool Renderer::ip_recording() const {
  return config().interp_verify && !ip_failed_ && !ip_replaying_ && !probe_running_ && scene_rtv_;
}

void Renderer::ip_record_res(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts) {
  if (s.ui || s.backdrop || !nverts) return;
  InterpEvent e;
  e.kind = 0;
  e.b.s = s;
  for (int i = 0; i < kNumTmus; ++i) e.b.hold[i] = s.srv[i];
  e.b.st[0] = st[0], e.b.st[1] = st[1];
  e.b.first = uint32_t(ip_list_.size() / 2);
  e.b.count = uint32_t(nverts);
  ip_list_.insert(ip_list_.end(), list, list + nverts * 2);
  ip_events_.push_back(std::move(e));
}

void Renderer::ip_record_verts(uint8_t kind, const Snapshot& s, const Vertex* v, size_t n) {
  if (!n) return;
  InterpEvent e;
  e.kind = kind;
  e.b.s = s;
  for (int i = 0; i < kNumTmus; ++i) e.b.hold[i] = s.srv[i];
  e.b.first = uint32_t(ip_verts_.size());
  e.b.count = uint32_t(n);
  ip_verts_.insert(ip_verts_.end(), v, v + n);
  ip_events_.push_back(std::move(e));
}

void Renderer::ip_record_water(const WaterConstants& c, int count, bool deferred) {
  InterpEvent e;
  e.kind = 4;
  e.b.s = snap_;
  for (int i = 0; i < kNumTmus; ++i) e.b.hold[i] = snap_.srv[i];
  e.wc = c;
  e.water_count = count;
  e.water_deferred = deferred;
  ip_events_.push_back(std::move(e));
}

void Renderer::ip_record_clear(const float color[4], bool depth_on, float depth) {
  InterpEvent e;
  e.kind = 5;
  std::memcpy(e.clear_color, color, sizeof(e.clear_color));
  e.clear_depth_on = depth_on;
  e.clear_depth = depth;
  ip_events_.push_back(std::move(e));
}

// Twins of the live scene and deferred water targets (same descriptions and view descriptions).
bool Renderer::ip_targets() {
  if (!scene_ || !depth_ || !scene_rtv_ || !dsv_) return false;
  D3D11_TEXTURE2D_DESC sd, have{};
  scene_->GetDesc(&sd);
  if (ip_scene_) ip_scene_->GetDesc(&have);
  if (ip_scene_ && have.Width == sd.Width && have.Height == sd.Height && have.SampleDesc.Count == sd.SampleDesc.Count &&
      have.Format == sd.Format && (!water_rtv_ || ip_water_rtv_))
    return true;
  ip_scene_.Reset(), ip_depth_.Reset(), ip_water_col_.Reset(), ip_water_depth_.Reset();
  ip_scene_rtv_.Reset(), ip_water_rtv_.Reset(), ip_dsv_.Reset(), ip_water_dsv_.Reset();
  ip_resolved_[0].Reset(), ip_resolved_[1].Reset(), ip_staging_[0].Reset(), ip_staging_[1].Reset();
  ip_staging_pending_ = false;
  auto twin = [&](ID3D11Texture2D* src, Com<ID3D11Texture2D>& tex) {
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    return SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &tex));
  };
  D3D11_RENDER_TARGET_VIEW_DESC rv;
  D3D11_DEPTH_STENCIL_VIEW_DESC dv;
  scene_rtv_->GetDesc(&rv);
  dsv_->GetDesc(&dv);
  bool ok = twin(scene_.Get(), ip_scene_) && twin(depth_.Get(), ip_depth_) &&
            SUCCEEDED(device_->CreateRenderTargetView(ip_scene_.Get(), &rv, &ip_scene_rtv_)) &&
            SUCCEEDED(device_->CreateDepthStencilView(ip_depth_.Get(), &dv, &ip_dsv_));
  if (ok && water_rtv_ && water_dsv_ && water_col_ && water_depth_) {
    water_rtv_->GetDesc(&rv);
    water_dsv_->GetDesc(&dv);
    ok = twin(water_col_.Get(), ip_water_col_) && twin(water_depth_.Get(), ip_water_depth_) &&
         SUCCEEDED(device_->CreateRenderTargetView(ip_water_col_.Get(), &rv, &ip_water_rtv_)) &&
         SUCCEEDED(device_->CreateDepthStencilView(ip_water_depth_.Get(), &dv, &ip_water_dsv_));
  }
  if (!ok) {
    U9R_LOG("interp: targets %ux%u failed", sd.Width, sd.Height);
    ip_failed_ = true;
    return false;
  }
  U9R_LOG("interp: targets %ux%u, %u samples, format %d, water %d", sd.Width, sd.Height, sd.SampleDesc.Count,
          int(sd.Format), ip_water_rtv_ ? 1 : 0);
  return true;
}

void Renderer::ip_replay() {
  if (ip_events_.empty() || !ip_targets()) return;
  ip_replaying_ = true;
  bound_target_ = 0;
  pipeline_bound_ = false;
  res_bound_ = false;
  const float none[4] = {};
  for (const InterpEvent& e : ip_events_) {
    ID3D11BlendState* blend = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    switch (e.kind) {
      case 0:
        draw_res_list(e.b.s, e.b.st, ip_list_.data() + size_t(e.b.first) * 2, e.b.count);
        break;
      case 1:
      case 2:
      case 3:
        bind_vs(false);
        bind_snapshot(e.b.s, &blend, &depth);
        if (e.kind == 2) {
          bind_target(3);
          set_om(opaque_.Get(), depth);
        } else {
          bind_target(1);
          set_om(e.kind == 3 ? depth_only_.Get() : blend, depth);
        }
        draw_verts_raw(ip_verts_.data() + e.b.first, e.b.count);
        break;
      case 4: {
        bind_pipeline();
        bind_snapshot(e.b.s, &blend, &depth);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx_->Map(cb_water_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
        std::memcpy(m.pData, &e.wc, sizeof(e.wc));
        ctx_->Unmap(cb_water_.Get(), 0);
        ctx_->IASetInputLayout(nullptr);
        ctx_->VSSetShader(vs_water_.Get(), nullptr, 0);
        ctx_->VSSetConstantBuffers(3, 1, cb_water_.GetAddressOf());
        ID3D11ShaderResourceView* srv[4] = {water_srv_[0].Get(), water_srv_[1].Get(), water_srv_[2].Get(),
                                            water_srv_[3].Get()};
        ctx_->VSSetShaderResources(4, 4, srv);
        if (e.water_deferred) {
          bind_target(3);
          set_om(opaque_.Get(), depth);
        } else {
          bind_target(1);
          set_om(blend, depth);
        }
        ctx_->DrawInstanced(6, UINT(e.water_count) * e.wc.info[1], 0, 0);
        pipeline_bound_ = false;
        break;
      }
      case 5:
        ctx_->ClearRenderTargetView(ip_scene_rtv_.Get(), e.clear_color);
        if (e.clear_depth_on) {
          ctx_->ClearDepthStencilView(ip_dsv_.Get(), D3D11_CLEAR_DEPTH, e.clear_depth, 0);
          if (ip_water_dsv_) {
            ctx_->ClearDepthStencilView(ip_water_dsv_.Get(), D3D11_CLEAR_DEPTH, e.clear_depth, 0);
            ctx_->ClearRenderTargetView(ip_water_rtv_.Get(), none);
          }
        }
        break;
    }
  }
  ip_replaying_ = false;
  bound_target_ = 0;
  pipeline_bound_ = false;
  res_bound_ = false;
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
}

// Every 2 s: the replay (at the tick's own camera) against the engine-drawn scene, both resolved and
// read back a few frames later without stalling.
void Renderer::ip_verify() {
  if (ip_staging_pending_) {
    D3D11_MAPPED_SUBRESOURCE a, b;
    if (ctx_->Map(ip_staging_[0].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &a) != S_OK) return;
    if (ctx_->Map(ip_staging_[1].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &b) != S_OK) {
      ctx_->Unmap(ip_staging_[0].Get(), 0);
      return;
    }
    D3D11_TEXTURE2D_DESC d;
    ip_staging_[0]->GetDesc(&d);
    uint64_t sum = 0, over2 = 0, over16 = 0;
    int maxd = 0;
    for (UINT y = 0; y < d.Height; ++y) {
      const uint8_t* pa = static_cast<const uint8_t*>(a.pData) + size_t(y) * a.RowPitch;
      const uint8_t* pb = static_cast<const uint8_t*>(b.pData) + size_t(y) * b.RowPitch;
      for (UINT x = 0; x < d.Width; ++x, pa += 4, pb += 4) {
        int m = 0;
        for (int c = 0; c < 3; ++c) m = std::max(m, std::abs(int(pa[c]) - int(pb[c])));
        sum += uint64_t(m);
        over2 += m > 2;
        over16 += m > 16;
        maxd = std::max(maxd, m);
      }
    }
    ctx_->Unmap(ip_staging_[0].Get(), 0);
    ctx_->Unmap(ip_staging_[1].Get(), 0);
    ip_staging_pending_ = false;
    const double px = double(d.Width) * double(d.Height);
    U9R_LOG("interp verify: events res %u verts %u water-verts %u ui-depth %u gpu-water %u clears %u; scene diff "
            "mean %.3f, > 2: %.3f%%, > 16: %.3f%%, max %d",
            ip_staged_counts_[0], ip_staged_counts_[1], ip_staged_counts_[2], ip_staged_counts_[3], ip_staged_counts_[4],
            ip_staged_counts_[5], double(sum) / px, 100.0 * double(over2) / px, 100.0 * double(over16) / px, maxd);
    return;
  }
  const DWORD now = GetTickCount();
  if (now - ip_verify_t_ < 2000 || journal_live_ || !ip_scene_) return;
  ip_verify_t_ = now;
  D3D11_TEXTURE2D_DESC sd;
  scene_->GetDesc(&sd);
  DXGI_FORMAT fmt = sd.Format;
  if (fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
  if (fmt != DXGI_FORMAT_R8G8B8A8_UNORM && fmt != DXGI_FORMAT_B8G8R8A8_UNORM) {
    U9R_LOG("interp verify: scene format %d not compared", int(sd.Format));
    ip_failed_ = true;
    return;
  }
  if (!ip_staging_[0]) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = sd.Width, d.Height = sd.Height, d.MipLevels = d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    for (int i = 0; i < 2; ++i)
      if (FAILED(device_->CreateTexture2D(&d, nullptr, &ip_resolved_[i]))) return;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int i = 0; i < 2; ++i)
      if (FAILED(device_->CreateTexture2D(&d, nullptr, &ip_staging_[i]))) return;
  }
  ID3D11Texture2D* src[2] = {scene_.Get(), ip_scene_.Get()};
  for (int i = 0; i < 2; ++i) {
    if (sd.SampleDesc.Count > 1) ctx_->ResolveSubresource(ip_resolved_[i].Get(), 0, src[i], 0, fmt);
    else ctx_->CopyResource(ip_resolved_[i].Get(), src[i]);
    ctx_->CopyResource(ip_staging_[i].Get(), ip_resolved_[i].Get());
  }
  std::memset(ip_staged_counts_, 0, sizeof(ip_staged_counts_));
  for (const InterpEvent& e : ip_events_) ++ip_staged_counts_[e.kind];
  ip_staging_pending_ = true;
}

void Renderer::ip_frame_end() {
  ip_events_.clear();
  ip_list_.clear();
  ip_verts_.clear();
}

}  // namespace u9r::glide
