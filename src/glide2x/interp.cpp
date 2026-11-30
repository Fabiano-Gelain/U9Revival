#include <windows.h>

#include <algorithm>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/gpu_mesh.h"
#include "glide2x/renderer.h"

// M17 measurement ([Debug] InterpProbe). Frame interpolation above 60 fps would draw the scene again
// for every extra displayed frame; every gameplay mesh is resident and world-space (RE_NOTES mesh
// census), so the frame's resident batches can be replayed without the engine. This probe replays
// them once per frame, after compose, into a scratch copy of the scene targets (same size, format and
// MSAA) and logs the GPU time, the CPU submit time and what a replay would not cover.
namespace u9r::glide {
namespace {

constexpr size_t kMaxCorners = 1u << 22;

int64_t probe_qpc() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

double probe_qpc_ms() {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  return 1000.0 / double(f.QuadPart);
}

}  // namespace

void Renderer::probe_record(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts) {
  if (s.ui || s.backdrop || !nverts || probe_list_.size() / 2 + nverts > kMaxCorners) return;
  PlanarBatch b;
  b.s = s;
  for (int i = 0; i < kNumTmus; ++i) b.hold[i] = s.srv[i];
  b.st[0] = st[0], b.st[1] = st[1];
  b.first = uint32_t(probe_list_.size() / 2);
  b.count = uint32_t(nverts);
  probe_list_.insert(probe_list_.end(), list, list + nverts * 2);
  probe_batches_.push_back(std::move(b));
}

void Renderer::probe_collect() {
  for (ProbeQuery& q : probe_q_) {
    if (!q.pending) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    uint64_t a, b;
    if (ctx_->GetData(q.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        ctx_->GetData(q.t0.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        ctx_->GetData(q.t1.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
      continue;
    q.pending = false;
    if (!dj.Disjoint) probe_ms_.push_back(float(1000.0 * double(int64_t(b - a)) / double(dj.Frequency)));
  }
}

void Renderer::probe_run() {
  static std::vector<float> cpu_ms;
  static uint64_t moved_same = 0, moved_other = 0;
  uint32_t ms_same = 0, ms_other = 0;
  gpu_mesh::take_move_counts(ms_same, ms_other);
  moved_same += ms_same, moved_other += ms_other;
  probe_collect();

  if (!probe_failed_ && !probe_batches_.empty() && scene_rtv_ && dsv_ && !journal_live_) {
    Com<ID3D11Resource> cr, dr;
    scene_rtv_->GetResource(&cr);
    dsv_->GetResource(&dr);
    Com<ID3D11Texture2D> ct, dt;
    cr.As(&ct);
    dr.As(&dt);
    D3D11_TEXTURE2D_DESC cd{}, dd{}, have{};
    if (ct) ct->GetDesc(&cd);
    if (dt) dt->GetDesc(&dd);
    if (probe_col_tex_) probe_col_tex_->GetDesc(&have);
    if (ct && dt &&
        (!probe_col_tex_ || have.Width != cd.Width || have.Height != cd.Height ||
         have.SampleDesc.Count != cd.SampleDesc.Count || have.Format != cd.Format)) {
      probe_rtv_.Reset(), probe_dsv_.Reset(), probe_col_tex_.Reset(), probe_depth_tex_.Reset();
      D3D11_RENDER_TARGET_VIEW_DESC rv;
      D3D11_DEPTH_STENCIL_VIEW_DESC dv;
      scene_rtv_->GetDesc(&rv);
      dsv_->GetDesc(&dv);
      cd.BindFlags = D3D11_BIND_RENDER_TARGET;
      cd.MiscFlags = 0;
      dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
      dd.MiscFlags = 0;
      if (FAILED(device_->CreateTexture2D(&cd, nullptr, &probe_col_tex_)) ||
          FAILED(device_->CreateRenderTargetView(probe_col_tex_.Get(), &rv, &probe_rtv_)) ||
          FAILED(device_->CreateTexture2D(&dd, nullptr, &probe_depth_tex_)) ||
          FAILED(device_->CreateDepthStencilView(probe_depth_tex_.Get(), &dv, &probe_dsv_))) {
        U9R_LOG("interp probe: scratch targets %ux%u failed", cd.Width, cd.Height);
        probe_failed_ = true;
      } else {
        U9R_LOG("interp probe: scratch targets %ux%u, %u samples", cd.Width, cd.Height, cd.SampleDesc.Count);
      }
    }
    ProbeQuery& q = probe_q_[probe_qi_ % std::size(probe_q_)];
    if (!probe_failed_ && probe_rtv_ && !q.pending) {
      if (!q.disjoint) {
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        device_->CreateQuery(&d, &q.disjoint);
        d.Query = D3D11_QUERY_TIMESTAMP;
        device_->CreateQuery(&d, &q.t0);
        device_->CreateQuery(&d, &q.t1);
      }
      const int64_t c0 = probe_qpc();
      ctx_->Begin(q.disjoint.Get());
      ctx_->End(q.t0.Get());
      probe_running_ = true;
      bound_target_ = 0;
      pipeline_bound_ = false;
      res_bound_ = false;
      const float clear[4] = {};
      ctx_->ClearRenderTargetView(probe_rtv_.Get(), clear);
      ctx_->ClearDepthStencilView(probe_dsv_.Get(), D3D11_CLEAR_DEPTH, scene_clear_depth_, 0);
      for (const PlanarBatch& b : probe_batches_) draw_res_list(b.s, b.st, probe_list_.data() + size_t(b.first) * 2, b.count);
      ctx_->End(q.t1.Get());
      ctx_->End(q.disjoint.Get());
      probe_running_ = false;
      bound_target_ = 0;
      pipeline_bound_ = false;
      res_bound_ = false;
      ctx_->OMSetRenderTargets(0, nullptr, nullptr);
      q.pending = true;
      ++probe_qi_;
      cpu_ms.push_back(float(double(probe_qpc() - c0) * probe_qpc_ms()));
      ++probe_frames_;
      probe_nbatches_ += probe_batches_.size();
      probe_corners_ += probe_list_.size() / 2;
    }
  }
  probe_batches_.clear();
  probe_list_.clear();

  const DWORD now = GetTickCount();
  if (now - probe_last_log_ < 5000) return;
  probe_last_log_ = now;
  auto pct = [](std::vector<float>& v, float p) {
    if (v.empty()) return -1.0f;
    std::sort(v.begin(), v.end());
    return v[size_t(p * float(v.size() - 1))];
  };
  const double f = probe_frames_ ? double(probe_frames_) : 1.0;
  U9R_LOG("interp probe: %llu frames, replay gpu p50/p95 %.2f/%.2f ms, cpu submit p50/p95 %.2f/%.2f ms, per frame "
          "%.0f batches %.0f triangles, movers %.1f same topology / %.1f other, screen-space verts world %.0f ui %.0f",
          probe_frames_, pct(probe_ms_, 0.5f), pct(probe_ms_, 0.95f), pct(cpu_ms, 0.5f), pct(cpu_ms, 0.95f),
          double(probe_nbatches_) / f, double(probe_corners_) / 3.0 / f, double(moved_same) / f, double(moved_other) / f,
          double(probe_world_verts_) / f, double(probe_ui_verts_) / f);
  probe_ms_.clear();
  cpu_ms.clear();
  probe_frames_ = probe_nbatches_ = probe_corners_ = probe_world_verts_ = probe_ui_verts_ = 0;
  moved_same = moved_other = 0;
}

}  // namespace u9r::glide
