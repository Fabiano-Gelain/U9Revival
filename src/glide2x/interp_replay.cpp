#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/gpu_mesh.h"
#include "glide2x/renderer.h"

// M17 frame interpolation, step 1: the tick's world draws are recorded in draw order (resident lists,
// screen-space world vertices, deferred water vertices, UI depth-only writes, GPU water, clears) and
// replayed through the same draw paths into a second set of scene/water targets. The UI depth writes
// matter: u9.exe draws translucent world geometry and the Avatar's shadow after the HUD, and the HUD's
// depth hides them (renderer.cpp flush_verts). GPU water, instance and resident-list buffers keep this
// tick's contents until the next tick's first upload, so the replay reuses them.
namespace u9r::glide {

namespace {

// Rotation part of a world -> camera matrix as row scales and a unit quaternion. The engine's rows are
// x right, y depth, z up with world z up: an improper (mirrored) basis, so the depth row is negated
// for the quaternion and restored afterwards (the same for both ticks).
struct CamPose {
  float scale[3];
  float q[4];  // w, x, y, z
  float pos[3];
  bool mirrored;
};

bool invert3(const float m[9], float out[9]) {
  const float c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8], c2 = m[3] * m[7] - m[4] * m[6];
  const float det = m[0] * c0 + m[1] * c1 + m[2] * c2;
  if (std::fabs(det) < 1e-12f) return false;
  const float k = 1.0f / det;
  out[0] = c0 * k, out[1] = (m[2] * m[7] - m[1] * m[8]) * k, out[2] = (m[1] * m[5] - m[2] * m[4]) * k;
  out[3] = c1 * k, out[4] = (m[0] * m[8] - m[2] * m[6]) * k, out[5] = (m[2] * m[3] - m[0] * m[5]) * k;
  out[6] = c2 * k, out[7] = (m[1] * m[6] - m[0] * m[7]) * k, out[8] = (m[0] * m[4] - m[1] * m[3]) * k;
  return true;
}

bool pose_of(const float v[12], CamPose& p) {
  float r[9];
  for (int i = 0; i < 3; ++i) {
    const float* row = v + i * 4;
    p.scale[i] = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
    if (p.scale[i] < 1e-8f) return false;
    for (int k = 0; k < 3; ++k) r[i * 3 + k] = row[k] / p.scale[i];
  }
  const float det = r[0] * (r[4] * r[8] - r[5] * r[7]) - r[1] * (r[3] * r[8] - r[5] * r[6]) +
                    r[2] * (r[3] * r[7] - r[4] * r[6]);
  p.mirrored = det < 0;
  if (p.mirrored)
    for (int k = 3; k < 6; ++k) r[k] = -r[k];
  // Shepperd's method on the proper rotation.
  const float tr = r[0] + r[4] + r[8];
  float* q = p.q;
  if (tr > 0) {
    const float s = std::sqrt(tr + 1.0f) * 2.0f;
    q[0] = 0.25f * s, q[1] = (r[7] - r[5]) / s, q[2] = (r[2] - r[6]) / s, q[3] = (r[3] - r[1]) / s;
  } else if (r[0] > r[4] && r[0] > r[8]) {
    const float s = std::sqrt(1.0f + r[0] - r[4] - r[8]) * 2.0f;
    q[0] = (r[7] - r[5]) / s, q[1] = 0.25f * s, q[2] = (r[1] + r[3]) / s, q[3] = (r[2] + r[6]) / s;
  } else if (r[4] > r[8]) {
    const float s = std::sqrt(1.0f + r[4] - r[0] - r[8]) * 2.0f;
    q[0] = (r[2] - r[6]) / s, q[1] = (r[1] + r[3]) / s, q[2] = 0.25f * s, q[3] = (r[5] + r[7]) / s;
  } else {
    const float s = std::sqrt(1.0f + r[8] - r[0] - r[4]) * 2.0f;
    q[0] = (r[3] - r[1]) / s, q[1] = (r[2] + r[6]) / s, q[2] = (r[5] + r[7]) / s, q[3] = 0.25f * s;
  }
  // Camera position: the point the matrix maps to the origin.
  float m3[9], inv[9];
  for (int i = 0; i < 3; ++i)
    for (int k = 0; k < 3; ++k) m3[i * 3 + k] = v[i * 4 + k];
  if (!invert3(m3, inv)) return false;
  for (int i = 0; i < 3; ++i) p.pos[i] = -(inv[i * 3] * v[3] + inv[i * 3 + 1] * v[7] + inv[i * 3 + 2] * v[11]);
  return true;
}

void matrix_of(const CamPose& p, float v[12]) {
  const float w = p.q[0], x = p.q[1], y = p.q[2], z = p.q[3];
  float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
                2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
  if (p.mirrored)
    for (int k = 3; k < 6; ++k) r[k] = -r[k];
  for (int i = 0; i < 3; ++i) {
    for (int k = 0; k < 3; ++k) v[i * 4 + k] = r[i * 3 + k] * p.scale[i];
    v[i * 4 + 3] = -(v[i * 4] * p.pos[0] + v[i * 4 + 1] * p.pos[1] + v[i * 4 + 2] * p.pos[2]);
  }
}

}  // namespace

bool Renderer::ip_recording() const {
  const Config& cfg = config();
  return (cfg.interp_verify != 0 || cfg.interp_show >= 0) && !ip_failed_ && !ip_replaying_ && !probe_running_ &&
         scene_rtv_;
}

// Camera between the previous tick (alpha 0) and this one (alpha 1): rotation slerped, position and
// row scales linear. False on a camera cut (> 30 degrees or > 300 units in one tick) or without both
// views. d = camera(this tick) -> camera(interpolated), 3x4 row-major.
bool Renderer::ip_camera(float alpha, float d[12], View& out) {
  const View& b = ip_cur_view_;
  if (!ip_prev_valid_ || !ip_cur_valid_) return false;
  CamPose pa, pb, pi;
  if (!pose_of(ip_prev_view_.m, pa) || !pose_of(b.m, pb) || pa.mirrored != pb.mirrored) return false;
  float dot = pa.q[0] * pb.q[0] + pa.q[1] * pb.q[1] + pa.q[2] * pb.q[2] + pa.q[3] * pb.q[3];
  if (dot < 0) {
    dot = -dot;
    for (float& c : pb.q) c = -c;
  }
  float move2 = 0;
  for (int k = 0; k < 3; ++k) move2 += (pa.pos[k] - pb.pos[k]) * (pa.pos[k] - pb.pos[k]);
  if (dot < 0.9659f || move2 > 300.0f * 300.0f) return false;  // Half-angle cosine of 30 degrees.
  float wa = 1.0f - alpha, wb = alpha;
  if (dot < 0.9995f) {
    const float th = std::acos(dot), sn = std::sin(th);
    wa = std::sin((1.0f - alpha) * th) / sn;
    wb = std::sin(alpha * th) / sn;
  }
  float n = 0;
  for (int k = 0; k < 4; ++k) {
    pi.q[k] = wa * pa.q[k] + wb * pb.q[k];
    n += pi.q[k] * pi.q[k];
  }
  n = 1.0f / std::sqrt(n);
  for (float& c : pi.q) c *= n;
  for (int k = 0; k < 3; ++k) {
    pi.scale[k] = pa.scale[k] + (pb.scale[k] - pa.scale[k]) * alpha;
    pi.pos[k] = pa.pos[k] + (pb.pos[k] - pa.pos[k]) * alpha;
  }
  pi.mirrored = pa.mirrored;
  out = b;
  matrix_of(pi, out.m);
  for (int k = 0; k < 3; ++k) out.pos[k] = ip_prev_view_.pos[k] + (b.pos[k] - ip_prev_view_.pos[k]) * alpha;
  // d = V_interp * V_tick^-1.
  float mb[9], inv[9];
  for (int i = 0; i < 3; ++i)
    for (int k = 0; k < 3; ++k) mb[i * 3 + k] = b.m[i * 4 + k];
  if (!invert3(mb, inv)) return false;
  for (int i = 0; i < 3; ++i) {
    float t = out.m[i * 4 + 3];
    for (int k = 0; k < 3; ++k) {
      float a = 0;
      for (int j = 0; j < 3; ++j) a += out.m[i * 4 + j] * inv[j * 3 + k];
      d[i * 4 + k] = a;
    }
    for (int k = 0; k < 3; ++k) t -= d[i * 4 + k] * b.m[k * 4 + 3];
    d[i * 4 + 3] = t;
  }
  return true;
}

void Renderer::ip_constants(bool on, bool glide_reproject) {
  float cb[24];
  std::memcpy(cb, ip_cb_, sizeof(cb));
  cb[12] = on ? 1.0f : 0.0f;
  cb[14] = on && glide_reproject ? 1.0f : 0.0f;
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ctx_->Map(cb_interp_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    std::memcpy(m.pData, cb, sizeof(cb));
    ctx_->Unmap(cb_interp_.Get(), 0);
  }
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
  int glide_mode = -1;
  for (const InterpEvent& e : ip_events_) {
    ID3D11BlendState* blend = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    // UI depth writes stay where the HUD is; world vertices follow the interpolated camera.
    const int want = e.kind == 1 || e.kind == 2 ? 1 : 0;
    if (ip_interp_on_ && want != glide_mode) {
      ip_constants(true, want != 0);
      glide_mode = want;
    }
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
  if (ip_interp_on_) ip_constants(false, false);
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

void Renderer::ip_upload_moves() {
  if (!ip_prev_buf_) {
    std::vector<uint32_t> none(kResTris, ~0u);
    D3D11_BUFFER_DESC d{kResTris * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
                        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
    D3D11_SUBRESOURCE_DATA init{none.data(), 0, 0};
    if (FAILED(device_->CreateBuffer(&d, &init, &ip_prev_buf_)) ||
        FAILED(device_->CreateShaderResourceView(ip_prev_buf_.Get(), nullptr, &ip_prev_srv_))) {
      U9R_LOG("interp: previous-upload map failed");
      ip_prev_buf_.Reset();
      ip_moves_.clear();
      return;
    }
  }
  std::vector<uint32_t> v;
  auto write = [&](uint32_t base, uint32_t n) {
    D3D11_BOX b{base * 4, 0, 0, (base + n) * 4, 1, 1};
    ctx_->UpdateSubresource(ip_prev_buf_.Get(), 0, &b, v.data(), 0, 0);
  };
  for (const IpMove& m : ip_moves_set_) {
    v.assign(m.ntri, ~0u);
    write(m.new_base, m.ntri);
  }
  for (const IpMove& m : ip_moves_) {
    v.resize(m.ntri);
    for (uint32_t i = 0; i < m.ntri; ++i) v[i] = m.old_base + i;
    write(m.new_base, m.ntri);
  }
  ip_moves_set_.swap(ip_moves_);
  ip_moves_.clear();
  ctx_->VSSetShaderResources(12, 1, ip_prev_srv_.GetAddressOf());
}

void Renderer::ip_frame_end() {
  ip_events_.clear();
  ip_list_.clear();
  ip_verts_.clear();
  ip_moves_.clear();
  gpu_mesh::tick_end();
  if (ip_cur_frame_ == frame_index_) {
    ip_prev_view_ = ip_cur_view_;
    ip_prev_valid_ = ip_cur_valid_;
  } else {
    ip_prev_view_ = view_;
    ip_prev_valid_ = view_valid_ && proj_valid_;
  }
  ip_prev_jit_[0] = taa_jit_[0], ip_prev_jit_[1] = taa_jit_[1];
}

bool Renderer::ip_staging_ready(DXGI_FORMAT fmt, UINT w, UINT h) {
  if (ip_staging_[2]) return true;
  D3D11_TEXTURE2D_DESC d{};
  d.Width = w, d.Height = h, d.MipLevels = d.ArraySize = 1;
  d.Format = fmt;
  d.SampleDesc.Count = 1;
  for (int i = 0; i < 3; ++i)
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &ip_resolved_[i]))) return false;
  d.Usage = D3D11_USAGE_STAGING;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  for (int i = 0; i < 3; ++i)
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &ip_staging_[i]))) return false;
  return true;
}

void Renderer::ip_diff_log(const char* what, int a, int b, const void* pa, UINT pitch_a, const void* pb,
                           UINT pitch_b, UINT w, UINT h) {
  uint64_t sum = 0, over2 = 0, over16 = 0;
  int maxd = 0;
  for (UINT y = 0; y < h; ++y) {
    const uint8_t* ra = static_cast<const uint8_t*>(pa) + size_t(y) * pitch_a;
    const uint8_t* rb = static_cast<const uint8_t*>(pb) + size_t(y) * pitch_b;
    for (UINT x = 0; x < w; ++x, ra += 4, rb += 4) {
      int m = 0;
      for (int c = 0; c < 3; ++c) m = std::max(m, std::abs(int(ra[c]) - int(rb[c])));
      sum += uint64_t(m);
      over2 += m > 2;
      over16 += m > 16;
      maxd = std::max(maxd, m);
    }
  }
  const double px = double(w) * double(h);
  U9R_LOG("interp verify: %s (%d vs %d): mean %.3f, > 2: %.3f%%, > 16: %.3f%%, max %d", what, a, b, double(sum) / px,
          100.0 * double(over2) / px, 100.0 * double(over16) / px, maxd);
}

void Renderer::ip_run() {
  const Config& cfg = config();
  ip_cur_view_ = view_;
  ip_cur_valid_ = view_valid_ && proj_valid_;
  ip_cur_frame_ = frame_index_;
  const bool show = cfg.interp_show >= 0;
  const float alpha = show ? float(cfg.interp_show) / 100.0f : cfg.interp_verify == 2 ? 0.0f : 1.0f;
  View vi{};
  float d[12];
  ip_interp_on_ = alpha < 1.0f && ip_camera(alpha, d, vi);
  if (ip_interp_on_) {
    std::memcpy(ip_cb_, d, sizeof(d));
    ip_cb_[13] = view_.oow_scale;
    std::memcpy(ip_cb_ + 16, view_.proj, sizeof(view_.proj));
    ip_cb_[20] = float(game_w_), ip_cb_[21] = float(game_h_);
    ip_cb_[22] = origin_ == GR_ORIGIN_LOWER_LEFT ? 1.0f : 0.0f;
    ip_cb_[15] = alpha;
  }
  ip_upload_moves();
  // The check against the previous engine frame needs that frame's sub-pixel jitter.
  const bool prev_jitter = !show && cfg.interp_verify == 2;
  const float jit[2] = {taa_jit_[0], taa_jit_[1]};
  if (prev_jitter) taa_jit_[0] = ip_prev_jit_[0], taa_jit_[1] = ip_prev_jit_[1];
  ip_replay();
  taa_jit_[0] = jit[0], taa_jit_[1] = jit[1];
  if (!ip_scene_) return;

  if (show) {
    if (ip_events_.empty()) return;
    // The post passes and the TAA read the live targets and view_: hand them the replay.
    ctx_->CopyResource(scene_.Get(), ip_scene_.Get());
    ctx_->CopyResource(depth_.Get(), ip_depth_.Get());
    if (ip_water_col_ && water_col_) {
      ctx_->CopyResource(water_col_.Get(), ip_water_col_.Get());
      ctx_->CopyResource(water_depth_.Get(), ip_water_depth_.Get());
    }
    if (ip_interp_on_) view_ = vi;
    static DWORD last = 0;
    if (GetTickCount() - last >= 2000) {
      last = GetTickCount();
      U9R_LOG("interp show: alpha %.2f, interpolated %d, events %zu", alpha, ip_interp_on_ ? 1 : 0, ip_events_.size());
    }
    return;
  }
  if (cfg.interp_verify != 2) {
    ip_verify();
    return;
  }
  D3D11_TEXTURE2D_DESC sd;
  scene_->GetDesc(&sd);
  const DXGI_FORMAT fmt = sd.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : sd.Format;
  if ((fmt != DXGI_FORMAT_R8G8B8A8_UNORM && fmt != DXGI_FORMAT_B8G8R8A8_UNORM) ||
      !ip_staging_ready(fmt, sd.Width, sd.Height)) {
    ip_failed_ = true;
    return;
  }
  static size_t checked_moves = 0;
  auto resolve = [&](ID3D11Texture2D* src, int i) {
    if (sd.SampleDesc.Count > 1) ctx_->ResolveSubresource(ip_resolved_[i].Get(), 0, src, 0, fmt);
    else ctx_->CopyResource(ip_resolved_[i].Get(), src);
  };
  if (ip_check_state_ == 0) {
    const DWORD now = GetTickCount();
    if (now - ip_verify_t_ < 2000 || journal_live_) return;
    ip_verify_t_ = now;
    resolve(scene_.Get(), 0);  // Engine frame N-1, for the next tick's check.
    ip_check_state_ = 1;
  } else if (ip_check_state_ == 1) {
    if (!ip_interp_on_ || journal_live_) {
      ip_check_state_ = 0;
      return;
    }
    resolve(ip_scene_.Get(), 1);
    resolve(scene_.Get(), 2);
    checked_moves = ip_moves_set_.size();
    for (int i = 0; i < 3; ++i) ctx_->CopyResource(ip_staging_[i].Get(), ip_resolved_[i].Get());
    ip_check_state_ = 2;
  } else {
    D3D11_MAPPED_SUBRESOURCE m[3];
    int got = 0;
    for (; got < 3; ++got)
      if (ctx_->Map(ip_staging_[got].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m[got]) != S_OK) break;
    if (got == 3) {
      U9R_LOG("interp verify: %zu moved geometries interpolated in the checked tick", checked_moves);
      ip_diff_log("replay at the previous camera vs previous engine frame", 1, 0, m[1].pData, m[1].RowPitch,
                  m[0].pData, m[0].RowPitch, sd.Width, sd.Height);
      ip_diff_log("engine frame vs previous engine frame (no interpolation)", 2, 0, m[2].pData, m[2].RowPitch,
                  m[0].pData, m[0].RowPitch, sd.Width, sd.Height);
      ip_check_state_ = 0;
    }
    for (int i = 0; i < got; ++i) ctx_->Unmap(ip_staging_[i].Get(), 0);
  }
}

}  // namespace u9r::glide
