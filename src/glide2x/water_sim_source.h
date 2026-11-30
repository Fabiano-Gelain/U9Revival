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
  float4 ws4;  // Rain: x drop chance per texel this step, y drop depth (units), z random seed, w drop sigma (texels)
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
  // Raindrops (weather storm intensity, water_sim.cpp): each texel of the world grid may hold one drop
  // this step at a random spot inside it; a drop pushes a small Gaussian crater that the dispersion
  // turns into a ring. Drops of the 8 neighbor texels reach this one too.
  float rain = 0.0;
  if (ws4.x > 0.0) {
    int2 gt = int2(floor(ws3.xy / ws0.x + 0.5)) + int2(id.xy);
    [unroll] for (int dy = -1; dy <= 1; ++dy)
      [unroll] for (int dx = -1; dx <= 1; ++dx) {
        uint2 cell = uint2(gt + int2(dx, dy));
        uint h = cell.x * 0x8da6b343u ^ cell.y * 0xd8163841u ^ asuint(ws4.z) * 0xcb1ab31fu;
        h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
        if (float(h & 0xffffu) / 65536.0 >= ws4.x) continue;
        float2 at = float2(dx, dy) + float2((h >> 16) & 0xffu, h >> 24) / 256.0 - 0.5;
        rain -= ws4.y * exp(-dot(at, at) / (ws4.w * ws4.w));
      }
  }
  ws_src_out[id.xy] = float2(s * ws3.z + rain, 0.0);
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

// Caustic light under a sunlit surface ([Post] UnderwaterCaustics, phase 4, RE_NOTES): the ripples
// finer than the sim (a 48-wave band around 25 units, one 512-unit periodic tile of 1-unit texels, the
// same deep-water dispersion) refract the sun; the light at depth D below a surface point is the inverse
// Jacobian of that refraction, 1 / |det(Id - D (1 - 1/n) Hess h)| (floor 0.08, cap 12.5). Four depth
// slices (20, 45, 80, 140 units) in rgba, each divided by its time-averaged mean so the slices keep
// the light's mean at 1. Wave phases come from the CPU (phase - omega t, wrapped) so they keep their
// precision over long sessions.
cbuffer CausConstants : register(b1) {
  float4 caus_ph[12];
};
static const float2 kCausK[48] = {
    float2(0.171806, -0.159534),
    float2(0.269981, -0.134990),
    float2(0.208621, 0.208621),
    float2(0.061359, -0.134990),
    float2(0.073631, 0.257709),
    float2(0.257709, -0.134990),
    float2(0.000000, 0.036816),
    float2(0.233165, -0.049087),
    float2(0.220893, 0.049087),
    float2(0.122718, 0.098175),
    float2(0.073631, 0.343612),
    float2(0.073631, 0.012272),
    float2(0.061359, 0.257709),
    float2(0.122718, -0.196350),
    float2(0.134990, 0.012272),
    float2(0.147262, 0.049087),
    float2(0.392699, 0.024544),
    float2(0.220893, 0.000000),
    float2(0.171806, -0.233165),
    float2(0.368155, -0.147262),
    float2(0.061359, -0.306796),
    float2(0.036816, 0.196350),
    float2(0.159534, 0.184078),
    float2(0.012272, -0.036816),
    float2(0.012272, -0.159534),
    float2(0.134990, 0.110447),
    float2(0.122718, 0.085903),
    float2(0.282252, -0.147262),
    float2(0.171806, -0.098175),
    float2(0.134990, 0.098175),
    float2(0.134990, -0.098175),
    float2(0.061359, 0.171806),
    float2(0.000000, 0.134990),
    float2(0.049087, 0.049087),
    float2(0.184078, 0.122718),
    float2(0.049087, 0.147262),
    float2(0.098175, 0.024544),
    float2(0.000000, 0.024544),
    float2(0.233165, 0.061359),
    float2(0.036816, 0.122718),
    float2(0.073631, -0.159534),
    float2(0.257709, -0.012272),
    float2(0.134990, 0.061359),
    float2(0.245437, -0.122718),
    float2(0.171806, 0.024544),
    float2(0.196350, 0.306796),
    float2(0.024544, -0.098175),
    float2(0.147262, -0.098175)};
RWTexture2D<float4> caus_out : register(u0);
[numthreads(8, 8, 1)]
void cs_caustics(uint3 id : SV_DispatchThreadID) {
  float2 w = float2(id.xy);
  float3 hs = 0;  // Hessian of the height: xx, yy, xy.
  [unroll] for (int i = 0; i < 48; ++i) {
    float2 k = kCausK[i];
    hs -= float3(k.x * k.x, k.y * k.y, k.x * k.y) * cos(dot(k, w) + caus_ph[i >> 2][i & 3]);
  }
  // Wave amplitude 0.2166 focuses the sun at ~60 units deep (rms height ~1 unit, rms slope ~0.24).
  hs *= 0.2166 * (1.0 - 1.0 / 1.333);
  const float4 D = float4(20.0, 45.0, 80.0, 140.0);
  float4 det = (1.0 - D * hs.x) * (1.0 - D * hs.y) - D * D * hs.z * hs.z;
  caus_out[id.xy] = min(1.0 / max(abs(det), 0.08), 12.5) / float4(1.14, 2.42, 3.01, 1.99);
}
)hlsl";


// cs_caustics wave table (kCausK): initial phase and angular frequency (rad/s) per wave.
inline constexpr float kCausPhase[48] = {3.1904, 5.4748, 2.2699, 3.7585, 0.3723, 2.4356, 2.0297, 0.9437, 5.1292, 2.3841, 6.1497, 3.7070, 3.8017, 4.0087, 4.2503, 0.9474, 2.7666, 1.5052, 2.5290, 0.6076, 6.0810, 1.3509, 4.2208, 1.8876, 5.4920, 4.1608, 0.8270, 5.3098, 5.9373, 5.6795, 3.5797, 0.9140, 1.2093, 5.8302, 3.4704, 1.1344, 5.5547, 4.0311, 3.5795, 2.3643, 2.5821, 1.5048, 0.2391, 5.5054, 2.9388, 3.4409, 2.0242, 4.7207};
inline constexpr float kCausOmega[48] = {13.8600, 15.7412, 15.5609, 11.0129, 14.8256, 15.4511, 5.4846, 13.9732, 13.6150, 11.3385, 16.9989, 7.8105, 14.7387, 13.7733, 10.5284, 11.2686, 18.0019, 13.4511, 15.4164, 18.0727, 16.0289, 12.7889, 14.1291, 5.6310, 11.4411, 11.9467, 11.0692, 16.1703, 12.7278, 11.6863, 11.6863, 12.2192, 10.5068, 7.5319, 13.4615, 11.2686, 9.0952, 4.4781, 14.0564, 10.2355, 11.9910, 14.5438, 11.0129, 15.0025, 11.9170, 17.3107, 9.0952, 12.0348};

}  // namespace u9r::glide
