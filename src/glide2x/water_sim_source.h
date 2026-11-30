#pragma once

// Compute shaders of the spectral water interaction sim (water_sim.cpp). Texel (x, y) of every field
// is the world point origin + (x, y) x texel; spectra use the standard FFT index order.
namespace u9r::glide {

inline constexpr char kWaterSimSource[] = R"hlsl(
#define WS_N 512
#define WS_LOGN 9

cbuffer WsConstants : register(b0) {
  float4 ws0;  // x: texel (world units), y: dt (s), z: source count, w: 1 = add the source spectrum
  float4 ws1;  // xy: domain shift since the last step (texels), z: g, w: surface tension / density
  float4 ws2;  // x: viscous damping nu (u^2/s), y: damping floor (1/s), z: long-wave extra damping (1/s), w: its length
  float4 ws3;  // xy: domain origin (world), z: source amplitude scale
  float4 ws_src[32];  // Per source: [2i] now (x, y, radius, weight), [2i + 1] the step before.
};

float2 cmul(float2 a, float2 b) { return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }

// Volume displacement: a body crossing the surface pushes the water by its occupancy change since the
// last step, so a moving body lowers the water ahead and returns it behind (zero net volume), and a
// body entering or leaving the water makes a splash. A constant push instead dug an ever deeper hole
// (Python prototype 2026-11-29).
RWTexture2D<float2> ws_src_out : register(u0);
[numthreads(8, 8, 1)]
void cs_ws_source(uint3 id : SV_DispatchThreadID) {
  float2 w = ws3.xy + float2(id.xy) * ws0.x;
  float s = 0.0;
  [loop] for (int i = 0; i < (int)ws0.z; ++i) {
    float4 a = ws_src[2 * i], b = ws_src[2 * i + 1];
    float2 da = w - a.xy, db = w - b.xy;
    s -= a.w * exp(-dot(da, da) / (a.z * a.z)) - b.w * exp(-dot(db, db) / (b.z * b.z));
  }
  ws_src_out[id.xy] = float2(s * ws3.z, 0.0);
}

// One 512-point complex FFT per row (FFT_ROWS) or column, radix-2 in group shared memory. The inverse
// (FFT_INVERSE) scales by 1/N per pass.
Texture2D<float2> ws_fft_in : register(t0);
RWTexture2D<float2> ws_fft_out : register(u0);
groupshared float2 ws_sh[WS_N];
[numthreads(256, 1, 1)]
void cs_ws_fft(uint3 g : SV_GroupID, uint3 t : SV_GroupThreadID) {
  uint i = t.x;
  [unroll] for (uint k = i; k < WS_N; k += 256) {
#ifdef FFT_ROWS
    uint2 p = uint2(k, g.x);
#else
    uint2 p = uint2(g.x, k);
#endif
    ws_sh[reversebits(k) >> (32 - WS_LOGN)] = ws_fft_in[p];
  }
  GroupMemoryBarrierWithGroupSync();
#ifdef FFT_INVERSE
  const float sgn = 1.0;
#else
  const float sgn = -1.0;
#endif
  // Each stage's 256 butterflies touch disjoint index pairs, so one barrier per stage is enough.
  [unroll] for (uint s = 1; s <= WS_LOGN; ++s) {
    uint half_ = 1u << (s - 1);
    uint pos = i & (half_ - 1);
    uint i0 = ((i >> (s - 1)) << s) + pos, i1 = i0 + half_;
    float ang = sgn * 6.2831853 * float(pos) / float(2 * half_);
    float2 b = cmul(float2(cos(ang), sin(ang)), ws_sh[i1]);
    float2 a = ws_sh[i0];
    ws_sh[i0] = a + b;
    ws_sh[i1] = a - b;
    GroupMemoryBarrierWithGroupSync();
  }
#ifdef FFT_INVERSE
  const float scale = 1.0 / WS_N;
#else
  const float scale = 1.0;
#endif
  [unroll] for (uint k2 = i; k2 < WS_N; k2 += 256) {
#ifdef FFT_ROWS
    uint2 p = uint2(k2, g.x);
#else
    uint2 p = uint2(g.x, k2);
#endif
    ws_fft_out[p] = ws_sh[k2] * scale;
  }
}

// Every Fourier mode of the height h and its rate v is rotated exactly by its own frequency
// w^2 = g k + (sigma / rho) k^3 (deep water, gravity and capillary waves): exact dispersion at any dt,
// unlike a compact convolution kernel (iWave), whose long waves either froze or capped the wave speed
// below a swimmer's (RE_NOTES). Moving the domain is a phase factor. Out: the spectra of
// slope x + i slope y and of laplacian + i height, so two inverse FFTs give all four real fields.
Texture2D<float4> ws_state_in : register(t0);
Texture2D<float2> ws_src_spec : register(t1);
RWTexture2D<float4> ws_state_out : register(u0);
RWTexture2D<float2> ws_spec_slope : register(u1);
RWTexture2D<float2> ws_spec_aux : register(u2);
[numthreads(8, 8, 1)]
void cs_ws_evolve(uint3 id : SV_DispatchThreadID) {
  int2 f = int2(id.xy);
  f = f < WS_N / 2 ? f : f - WS_N;
  float2 kv = 6.2831853 * float2(f) / (WS_N * ws0.x);
  float K = length(kv);
  float4 st = ws_state_in[id.xy];
  float2 H = st.xy, V = st.zw;
  float ph = 6.2831853 * dot(float2(f), ws1.xy) / WS_N;
  float2 e = float2(cos(ph), sin(ph));
  H = cmul(H, e);
  V = cmul(V, e);
  if (ws0.w != 0.0) H += ws_src_spec[id.xy];
  float W = sqrt(ws1.z * K + ws1.w * K * K * K);
  float dt = ws0.y;
  if (W > 0.0) {
    float c = cos(W * dt), sn = sin(W * dt);
    float2 Hn = H * c + V * (sn / W);
    V = V * c - H * (W * sn);
    H = Hn;
  } else {
    H = 0, V = 0;  // The mean level stays put.
  }
  float damp = exp(-(2.0 * ws2.x * K * K + ws2.y + ws2.z * exp(-K * ws2.w)) * dt);
  H *= damp;
  V *= damp;
  ws_state_out[id.xy] = float4(H, V);
  float2 iH = float2(-H.y, H.x);
  ws_spec_slope[id.xy] = kv.x * iH - kv.y * H;
  ws_spec_aux[id.xy] = -K * K * H + iH;
}
)hlsl";

}  // namespace u9r::glide
