// [Debug] SkySweepKey: maps the game's sky by time of day and weather, so the under water look can
// follow the sky's color where the frame has no sky (under water the engine fogs the whole dome).
// Outdoors and above water, a key press walks the game clock through 24 h in 15-minute steps for
// several forced storm intensities and logs, per step, the mean sky color in a fixed elevation band
// (read back from the captured sky, before any world geometry), the engine's fog color, sun color and
// ambient. The clock and the storm fields are restored at the end. Use on a save you reload after.
#include "glide2x/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"

namespace u9r::glide {

namespace {

constexpr uintptr_t kWeather = 0x13206d8;  // Sky / weather object (RE_NOTES section 14).
constexpr int kSteps = 96;                 // 15-minute steps per day.
constexpr float kStorms[] = {0.0f, 0.15f, 0.3f, 0.5f, 0.8f};
constexpr int kPasses = int(std::size(kStorms));

// Game clock: [[0x83d3b0] + 0xa8], ms-like units; time of day = clock / 150 mod 86400 (0x5b8ba0).
uint32_t* game_clock() {
  auto* base = *reinterpret_cast<uint8_t**>(0x83d3b0);
  return base ? reinterpret_cast<uint32_t*>(base + 0xa8) : nullptr;
}

}  // namespace

// Called once per frame from post_run (after the world was drawn and the sky captured).
void Renderer::sky_sweep_frame() {
  const Config& cfg = config();
  if (cfg.force_storm >= 0.0f && !sweep_active_) {
    auto* game = *reinterpret_cast<uint8_t**>(0x850228);
    const uint8_t* origin = game ? *reinterpret_cast<uint8_t**>(game + 0xbc) : nullptr;
    if (origin) {
      auto* w = reinterpret_cast<uint8_t*>(kWeather);
      *reinterpret_cast<int*>(w + 0x4c) = 0;
      std::memcpy(w + 0x54, origin + 0xc4, 8);
      std::memcpy(w + 0x74, &cfg.force_storm, 4);
    }
  }
  if (!cfg.sky_sweep_key) return;
  const bool down = (GetAsyncKeyState(cfg.sky_sweep_key) & 0x8000) != 0;
  const bool pressed = down && !sweep_key_down_;
  sweep_key_down_ = down;
  uint32_t* clock = game_clock();
  auto* w = reinterpret_cast<uint8_t*>(kWeather);
  if (!sweep_active_) {
    if (!pressed || !clock) return;
    if (underwater_ || interior()) {
      U9R_LOG("sky sweep: refused (camera under water %d, indoors %d): stand outdoors above water", int(underwater_),
              int(interior()));
      return;
    }
    sweep_active_ = true;
    sweep_step_ = 0;
    sweep_wait_ = 0;
    sweep_clock_ = *clock;
    std::memcpy(sweep_storm_, w + 0x4c, sizeof(sweep_storm_));
    U9R_LOG("sky sweep: start, clock %u (%02u:%02u), %d passes x %d steps", sweep_clock_, sweep_clock_ / 150 % 86400 / 3600,
            sweep_clock_ / 150 % 3600 / 60, kPasses, kSteps);
  }
  if (pressed && sweep_step_ > 0) sweep_step_ = kPasses * kSteps;  // A second press aborts.
  // The storm sits on the Avatar (the weather's distance origin, [[0x850228]+0xbc]+0xc4) with the
  // strength as the wanted intensity: intensity = min(1.25 x (1 - d / radius), 1) x strength.
  auto* game = *reinterpret_cast<uint8_t**>(0x850228);
  const uint8_t* origin = game ? *reinterpret_cast<uint8_t**>(game + 0xbc) : nullptr;
  if (sweep_step_ >= kPasses * kSteps || !clock || !origin) {
    if (clock) *clock = sweep_clock_;
    std::memcpy(w + 0x4c, sweep_storm_, sizeof(sweep_storm_));
    sweep_active_ = false;
    band_request_ = false;
    U9R_LOG("sky sweep: done, clock and storm restored (reload the save before playing on)");
    return;
  }
  const int pass = sweep_step_ / kSteps, step = sweep_step_ % kSteps;
  const float storm = kStorms[pass];
  // A moving storm (+0x4c steps left, +0x80/+0x84 rates) is advanced by the elapsed time at the top of
  // 0x5b8ba0, before the intensity: with 15-minute clock jumps it left the Avatar (first run: 0.15
  // asked, 0.07 .. 0 read). Stopped during the sweep; the whole block +0x4c..+0x87 is restored.
  *reinterpret_cast<int*>(w + 0x4c) = 0;
  std::memcpy(w + 0x54, origin + 0xc4, 8);
  std::memcpy(w + 0x74, &storm, 4);
  const uint32_t day = sweep_clock_ / 150 / 86400;
  const uint32_t want = (day * 86400u + uint32_t(step) * 900u) * 150u;
  if (sweep_wait_ == 0) *clock = want;
  // Keep the clock on the step while waiting (it runs on with the game).
  else *clock = want + uint32_t(sweep_wait_);
  ++sweep_wait_;
  // The light update follows the clock within a frame or two; the sky is captured each frame.
  if (sweep_wait_ == 6) band_request_ = true;
  if (sweep_wait_ > 120 && !band_done_) {
    U9R_LOG("sky sweep: %02d:%02d storm %.2f: no sky capture in 120 frames (request %d, pending %d, sky captured %d, "
            "view %d, proj %d), step skipped",
            step * 900 / 3600, step * 900 % 3600 / 60, storm, int(band_request_), int(band_pending_), int(sky_captured_),
            int(view_valid_), int(proj_valid_));
    band_request_ = band_pending_ = false;
    ++sweep_step_;
    sweep_wait_ = 0;
    return;
  }
  if (sweep_wait_ > 6 && !band_pending_ && band_done_) {
    band_done_ = false;
    const int* sun = reinterpret_cast<const int*>(0x7a12d8);
    const int* amb = reinterpret_cast<const int*>(0x851610);
    float fog[4];
    unpack_color(st_.fog_color, fog);
    const float* lamb = reinterpret_cast<const float*>(0x8515f0 + 0x6c);
    U9R_LOG("sky sweep: %02d:%02d storm %.2f (read %.2f, state %d): band %.1f %.1f %.1f (%d px, low %.1f %.1f %.1f, "
            "high %.1f %.1f %.1f), fog %.0f %.0f %.0f, sun %d %d %d, ambient %d %d %d, engine ambient %.0f %.0f %.0f, "
            "sun height %.2f",
            step * 900 / 3600, step * 900 % 3600 / 60, storm, *reinterpret_cast<const float*>(w + 0x6c),
            *reinterpret_cast<const int*>(w + 0x44), band_mean_[0], band_mean_[1], band_mean_[2], band_count_,
            band_low_[0], band_low_[1], band_low_[2], band_high_[0], band_high_[1], band_high_[2], fog[0] * 255.0f,
            fog[1] * 255.0f, fog[2] * 255.0f, sun[0], sun[1], sun[2], amb[0], amb[1], amb[2], lamb[0], lamb[1], lamb[2],
            sun_valid_ ? sun_world_[2] : -1.0f);
    ++sweep_step_;
    sweep_wait_ = 0;
  }
}

// From sky_note, right after the sky capture's mips: copy a small mip for the band average.
void Renderer::sky_band_capture() {
  // The sky is captured before the frame's camera is noted (proj_valid_ is still false here): the
  // view for the band is taken at the end of the same frame (sky_band_read).
  if (!band_request_ || band_pending_ || !sky_tex_) return;
  D3D11_TEXTURE2D_DESC sd;
  sky_tex_->GetDesc(&sd);
  UINT mip = 0;
  while ((sd.Width >> mip) > 96 && mip + 1 < sd.MipLevels) ++mip;
  const UINT bw = std::max<UINT>(sd.Width >> mip, 1), bh = std::max<UINT>(sd.Height >> mip, 1);
  if (!band_probe_ || band_w_ != bw || band_h_ != bh) {
    band_probe_.Reset();
    D3D11_TEXTURE2D_DESC pd{};
    pd.Width = bw;
    pd.Height = bh;
    pd.MipLevels = pd.ArraySize = 1;
    pd.Format = sd.Format;
    pd.SampleDesc.Count = 1;
    pd.Usage = D3D11_USAGE_STAGING;
    pd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&pd, nullptr, &band_probe_))) return;
    band_w_ = bw, band_h_ = bh;
  }
  ctx_->CopySubresourceRegion(band_probe_.Get(), 0, 0, 0, 0, sky_tex_.Get(), mip, nullptr);
  band_need_view_ = true;
  band_pending_ = true;
  band_request_ = false;
}

// From post_run: averages the band once the copy is readable (no stall).
void Renderer::sky_band_read() {
  if (!band_pending_) return;
  if (band_need_view_) {
    if (!view_valid_ || !proj_valid_) {
      band_pending_ = band_need_view_ = false;  // No camera this frame: capture again.
      band_request_ = true;
      return;
    }
    band_view_ = view_;
    band_need_view_ = false;
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(band_probe_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;
  // Elevation of each texel's view ray: camera ray (x, 1, z) per unit depth from the projection
  // (sx = p0 x / y + p2, sy = p3 - p1 z / y, game pixels), world z = column 2 of world->camera rows.
  const View& v = band_view_;
  double sum[3] = {}, lo[3] = {}, hi[3] = {};
  int n = 0, nl = 0, nh = 0;
  float el_min = 1e9f, el_max = -1e9f;
  for (UINT y = 0; y < band_h_; ++y) {
    const uint8_t* row = static_cast<const uint8_t*>(m.pData) + y * m.RowPitch;
    for (UINT x = 0; x < band_w_; ++x) {
      const float gx = (x + 0.5f) / band_w_ * float(game_w_);
      float gy = (y + 0.5f) / band_h_ * float(game_h_);
      if (origin_ == GR_ORIGIN_LOWER_LEFT) gy = float(game_h_) - gy;
      const float cx = (gx - v.proj[2]) / v.proj[0], cz = (v.proj[3] - gy) / v.proj[1];
      const float wx = v.m[0] * cx + v.m[4] + v.m[8] * cz;
      const float wy = v.m[1] * cx + v.m[5] + v.m[9] * cz;
      const float wz = v.m[2] * cx + v.m[6] + v.m[10] * cz;
      const float el = std::atan2(wz, std::sqrt(wx * wx + wy * wy)) * 57.29578f;
      el_min = std::min(el_min, el), el_max = std::max(el_max, el);
      if (el < 5.0f || el > 40.0f) continue;
      const uint8_t* px = row + x * 4;
      for (int i = 0; i < 3; ++i) sum[i] += px[i];
      ++n;
      if (el < 15.0f) {
        for (int i = 0; i < 3; ++i) lo[i] += px[i];
        ++nl;
      } else if (el > 25.0f) {
        for (int i = 0; i < 3; ++i) hi[i] += px[i];
        ++nh;
      }
    }
  }
  ctx_->Unmap(band_probe_.Get(), 0);
  for (int i = 0; i < 3; ++i) {
    band_mean_[i] = n ? float(sum[i] / n) : -1.0f;
    band_low_[i] = nl ? float(lo[i] / nl) : -1.0f;
    band_high_[i] = nh ? float(hi[i] / nh) : -1.0f;
  }
  band_count_ = n;
  if (!n)
    U9R_LOG("sky sweep: empty band: %ux%u texels, elevations %.1f..%.1f deg, game %ux%u, proj %.1f %.1f %.1f %.1f, "
            "depth axis %.2f %.2f %.2f",
            band_w_, band_h_, el_min, el_max, game_w_, game_h_, v.proj[0], v.proj[1], v.proj[2], v.proj[3], v.m[4], v.m[5],
            v.m[6]);
  band_pending_ = false;
  band_done_ = true;
}

}  // namespace u9r::glide
