#pragma once

namespace u9r::glide {

// Compiled at runtime with D3DCompile. Draw constants mirror DrawConstants in renderer.h.
inline constexpr char kShaderSource[] = R"hlsl(
cbuffer Draw : register(b0) {
  uint4 cc;     // color combine: function, factor, local, other
  uint4 ac;     // alpha combine: function, factor, local, other
  uint4 tc0;    // TMU0 combine: rgb function, rgb factor, alpha function, alpha factor
  uint4 tc1;    // TMU1
  uint4 flags;  // x: invert/enable bits, y: alpha test function, z: fog mode
  float4 constant_color;
  float4 fog_color;
  float4 chroma_color;
  float4 tex_scale;  // xy TMU0, zw TMU1: Glide s/t (0..256 on the long side) -> normalized uv
  float4 misc;       // x: alpha reference
};

cbuffer Fog : register(b1) {
  float4 fog_table[16];  // 64 entries, 0..1
  float4 fog_params;     // x: distance scale ([World] FogScale), y: 1 = extended fog (fog_view)
  // Extended fog (post.cpp fog_view_update, previous frame's camera): x: ln2 / FogHeight (0 = flat),
  // y: oow scale (far / 65535), z: edge start / far, w: camera valid.
  float4 fog_view;
  float4 fog_inv2;    // camera -> world row giving world height per camera-space vector
  float4 fog_proj;    // camera +8, +0xc, +0xa4, +0xa8
  float4 fog_screen;  // game px per scene px (x, y), game height when the origin is lower left
  float4 fog_sun;     // xyz: camera-space direction to the sun (sky +0x14 light), w: strength (0 = night)
  float4 fog_sun_col; // rgb: sun light color x [Post] Scattering, w: sky texture mip
  float4 fog_sky;     // x: sky captured this frame, y: [Post] SkyFog, zw: 1 / scene size
};
// The sky as drawn before the world this frame (Renderer::sky_capture), mipmapped.
Texture2D sky_tex : register(t12);
SamplerState sky_smp : register(s3);

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState smp0 : register(s0);
SamplerState smp1 : register(s1);
SamplerState point_smp : register(s2);
Texture2D backdrop_tex : register(t2);
// TMU0 texture as a slice of a same-size array (TEX_ARRAY): resident batches whose state differs only
// in that texture stay one draw (M9: ~92% of their batch ends were texture-only changes).
Texture2DArray tex0a : register(t3);
cbuffer Backdrop : register(b2) {
  float4 backdrop_params;  // xy: 1 / render target size
};

struct VSIn {
  float4 pos : POSITION;
  float4 color : COLOR;
  float4 st : TEXCOORD0;
  float oow : TEXCOORD1;
  float fade : TEXCOORD2;
};

// PER_SAMPLE: the variant for alpha-tested/chroma-keyed draws under MSAA. Interpolating at each
// sample runs the shader (and its discard) per sample, so texture cutouts are antialiased too.
#ifdef PER_SAMPLE
#define INTERP sample
#else
#define INTERP
#endif

struct PSIn {
  float4 pos : SV_Position;
  INTERP noperspective float4 color : COLOR;
  INTERP float4 st : TEXCOORD0;
  INTERP noperspective float oow : TEXCOORD1;
  nointerpolation float fade : TEXCOORD2;
  nointerpolation uint slice : TEXCOORD3;
};

// Frame interpolation (M17, interp_replay.cpp): a replayed tick drawn from an interpolated camera.
// i_d* = camera(tick) -> camera(interpolated), applied after each draw's own object -> camera matrix.
cbuffer Interp : register(b11) {
  float4 i_d0, i_d1, i_d2;
  float4 i_on;      // x: interpolating, y: oow scale (oow = y / depth), z: reproject Glide vertices
  float4 i_proj;    // the tick's projection: sx = x * px / depth + pz, sy = pw - py * z / depth
  float4 i_screen;  // game width, height, 1 = lower-left origin
};
float3 interp_cam(float3 q) {
  return float3(dot(i_d0.xyz, q) + i_d0.w, dot(i_d1.xyz, q) + i_d1.w, dot(i_d2.xyz, q) + i_d2.w);
}

PSIn vs_main(VSIn v) {
  PSIn o;
  o.pos = v.pos;
  o.oow = v.oow;
  // Screen-space world vertices (sky, effects): back to the tick's camera space through its
  // projection and the depth from 1/w, moved to the interpolated camera, projected again.
  if (i_on.x != 0 && i_on.z != 0 && v.pos.w > 0 && v.oow > 0) {
    float w = v.pos.w;
    float2 ndc = v.pos.xy / w;
    float sx = (ndc.x + 1.0) * 0.5 * i_screen.x;
    float sy = (i_screen.z != 0 ? ndc.y + 1.0 : 1.0 - ndc.y) * 0.5 * i_screen.y;
    float d = i_on.y / v.oow;
    float3 c = interp_cam(float3((sx - i_proj.z) * d / i_proj.x, d, (i_proj.w - sy) * d / i_proj.y));
    if (c.y > 1.0) {
      float oow = i_on.y / c.y;
      float w2 = 1.0 / oow;
      float sx2 = i_proj.x * c.x / c.y + i_proj.z;
      float sy2 = i_proj.w - i_proj.y * c.z / c.y;
      float y = sy2 * 2.0 / i_screen.y;
      // W-buffer draws store depth = min(oow, 1); others keep their own depth.
      float z = v.pos.z / w;
      if (abs(z - min(v.oow, 1.0)) < 1e-5) z = min(oow, 1.0);
      o.pos = float4((sx2 * 2.0 / i_screen.x - 1.0) * w2, (i_screen.z != 0 ? y - 1.0 : 1.0 - y) * w2, z * w2, w2);
      o.oow = oow;
    }
  }
  o.color = v.color;
  o.st = v.st;
  o.fade = v.fade;
  o.slice = 0;
  return o;
}

static const uint INV_CC = 1, INV_AC = 2, INV_T0_RGB = 4, INV_T0_A = 8, INV_T1_RGB = 16, INV_T1_A = 32, CHROMA = 64,
                  VOODOO_W = 128, SHARP = 256, TEX_ARRAY = 512, WATER = 1024, NO_FX = 2048, ACTOR = 4096,
                  OBJECT = 8192, INTERIOR = 16384;

// [Graphics] WorldFilter=sharp: texels stay hard-edged blocks, but each edge between two texels is
// blended over one screen pixel (fwidth), so magnified texels do not jump between pixels as the camera
// moves (point sampling crawls even up close, M8 tavern stairs). Sampled with a bilinear/mip sampler;
// where a texel is smaller than a pixel this is plain bilinear.
float2 sharp_uv(Texture2D t, float2 uv) {
  float w, h;
  t.GetDimensions(w, h);
  float2 size = float2(w, h);
  float2 texel = uv * size;
  float2 seam = floor(texel + 0.5);
  // One span for both axes, from the most minified one: at grazing angles (one axis squeezed) the
  // texture is plain bilinear in both, since a hard-edged magnified axis still crawls there (tavern
  // door plank, M8). span = 1 (texel = pixel or smaller) leaves texel unchanged.
  float2 fw = fwidth(texel);
  float span = clamp(max(fw.x, fw.y), 1e-5, 1.0);
  texel = seam + clamp((texel - seam) / span, -0.5, 0.5);
  return texel / size;
}
float2 sharp_uv_a(Texture2DArray t, float2 uv) {
  float w, h, n;
  t.GetDimensions(w, h, n);
  float2 size = float2(w, h);
  float2 texel = uv * size;
  float2 seam = floor(texel + 0.5);
  float2 fw = fwidth(texel);
  float span = clamp(max(fw.x, fw.y), 1e-5, 1.0);
  texel = seam + clamp((texel - seam) / span, -0.5, 0.5);
  return texel / size;
}

// Voodoo W-buffer depth (MAME voodoo: 1/w iterated in .32 fixed point, stored as a 16-bit float,
// 4-bit leading-zero count + 12-bit mantissa of w). Near-coplanar surfaces (door frames on walls)
// land on the same value, and the game's LEQUAL lets the later decal win, as on the hardware.
// Mapped so that nearer = larger, matching the reversed compare and the 0 clear for W mode.
float voodoo_w_depth(float oow) {
  if (oow >= 1.0) return 1.0;
  uint temp = (uint)(oow * 4294967296.0);
  uint wf = 0xffff;
  if (temp & 0xffff0000u) {
    uint e = 31 - firstbithigh(temp);
    wf = ((e << 12) | ((~temp >> (19 - e)) & 0xfff)) + 1;
  }
  return saturate(1.0 - wf / 65536.0);
}

#ifdef OVER_WATER
// The deferred water's depth (over_water_draw): the draw is split at the water surface.
#ifdef FX_MS
Texture2DMS<float> ow_depth : register(t13);
#else
Texture2D<float> ow_depth : register(t13);
#endif
#endif
#ifdef FX_MASK
// The scene's depth so far (fx_mask_draw unbinds it as DSV): effects hidden behind opaque geometry
// must not enter the mask.
#ifdef FX_MS
Texture2DMS<float> fx_depth : register(t13);
#else
Texture2D<float> fx_depth : register(t13);
#endif
#endif

struct PSOut {
  float4 color : SV_Target;
  float depth : SV_Depth;
};
// Translucent-effect coverage mode (post.cpp fx_mask_draw, ps_main built with FX_MASK).
cbuffer SkyId : register(b7) {
  float4 sky_id;
};

// Glide combine function (shared by color, alpha and texture combiners).
float4 combine(uint fn, float4 factor, float4 local, float4 other, float local_alpha) {
  switch (fn) {
    case 1: return local;
    case 2: return local_alpha;
    case 3: return factor * other;
    case 4: return factor * other + local;
    case 5: return factor * other + local_alpha;
    case 6: return factor * (other - local);
    case 7: return factor * (other - local) + local;
    case 8: return factor * (other - local) + local_alpha;
    case 9: return factor * -local + local;
    case 16: return factor * -local + local_alpha;
    default: return 0;
  }
}

float4 tex_factor(uint f, float4 local, float4 other) {
  switch (f) {
    case 1: return local;
    case 2: return other.a;
    case 3: return local.a;
    case 8: return 1;
    case 9: return 1 - local;
    case 10: return 1 - other.a;
    case 11: return 1 - local.a;
    case 12: return 1;  // ONE_MINUS_DETAIL_FACTOR with detail factor 0
    case 13: return 1;  // ONE_MINUS_LOD_FRACTION, LOD fraction not emulated
    default: return 0;
  }
}

float4 tmu(uint4 tc, bool inv_rgb, bool inv_a, float4 local, float4 other) {
  float3 rgb = combine(tc.x, tex_factor(tc.y, local, other), local, other, local.a).rgb;
  float a = combine(tc.z, tex_factor(tc.w, local, other), local, other, local.a).a;
  if (inv_rgb) rgb = 1 - rgb;
  if (inv_a) a = 1 - a;
  return saturate(float4(rgb, a));
}

float4 color_factor(uint f, float3 local, float local_a, float other_a, float4 tex) {
  switch (f) {
    case 1: return float4(local, local_a);
    case 2: return other_a;
    case 3: return local_a;
    case 4: return tex.a;
    case 5: return float4(tex.rgb, tex.a);
    case 8: return 1;
    case 9: return float4(1 - local, 1 - local_a);
    case 10: return 1 - other_a;
    case 11: return 1 - local_a;
    case 12: return 1 - tex.a;
    case 13: return float4(1 - tex.rgb, 1 - tex.a);
    default: return 0;
  }
}

)hlsl" R"hlsl(
bool cmp(uint fn, float a, float b) {
  switch (fn) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return true;
  }
}

// Inverse of guFogTableIndexToW: w(i) = 2^(3 + i/4) / (8 - i%4).
float fog_from_table(float oow) {
  float w = 1.0 / max(oow * fog_params.x, 1e-6);
  float k = floor(log2(max(w, 1.0)));
  float r = w / exp2(k);
  float idx = clamp(4.0 * k + (8.0 - 8.0 / r), 0.0, 63.0);
  uint i0 = (uint)idx;
  uint i1 = min(i0 + 1, 63u);
  float f0 = fog_table[i0 >> 2][i0 & 3];
  float f1 = fog_table[i1 >> 2][i1 & 3];
  return lerp(f0, f1, frac(idx));
}

// The game's table fog with height falloff (density 2^(-dh / FogHeight) relative to the camera,
// integrated along the ray: the table value at the distance with the same optical depth) and a fade
// into fog toward the far plane. Per fragment, so translucent sprites and particles fog by their own
// depth as the game does.
float fog_extended(float oow, float2 px) {
  float oow_eff = oow;
  if (fog_params.y != 0 && fog_view.w != 0 && fog_view.x > 0) {
    float2 g = px * fog_screen.xy;
    if (fog_screen.z != 0) g.y = fog_screen.z - g.y;
    float3 dc = float3((g.x - fog_proj.z) / fog_proj.x, 1.0, (fog_proj.w - g.y) / fog_proj.y);
    float x = max(fog_view.x * dot(fog_inv2.xyz, dc) * (fog_view.y / max(oow, 1e-9)), -30.0);
    float gg = abs(x) < 1e-4 ? 1.0 - 0.5 * x : (1.0 - exp(-x)) / x;
    oow_eff = oow / max(gg, 1e-6);
  }
  float f = fog_from_table(oow_eff);
  if (fog_params.y != 0 && fog_view.z < 1.0) f = max(f, smoothstep(fog_view.z, 1.0, 1.0 / (65535.0 * max(oow, 1e-9))));
  return f;
}

// Fog color for a fragment: toward the sky behind the far terrain (the sky row at the horizon when
// the fragment is below it, a blurred mip, so distant geometry dissolves into the actual sky instead of
// a flat band).
float3 fog_tint(float3 base, float f, float2 px) {
  float3 col = base;
  if (fog_params.y != 0 && fog_view.w != 0) {
    float2 g = px * fog_screen.xy;
    if (fog_screen.z != 0) g.y = fog_screen.z - g.y;
    float3 dc = float3((g.x - fog_proj.z) / fog_proj.x, 1.0, (fog_proj.w - g.y) / fog_proj.y);
    if (fog_sky.x != 0 && fog_sky.y > 0) {
      float2 sp = px;
      if (dot(fog_inv2.xyz, dc) < 0 && abs(fog_inv2.z) > 1e-4) {
        // Screen row where world height stops changing along the ray (dot(inv2, dc) = 0) at this column.
        float b = -(fog_inv2.x * (g.x - fog_proj.z) / fog_proj.x + fog_inv2.y) / fog_inv2.z;
        float gh = fog_proj.w - fog_proj.y * b;
        // A little above the horizon: the sky dome may not extend below it (clear color there).
        sp.y = (fog_screen.z != 0 ? fog_screen.z - gh : gh) / fog_screen.y - 0.03 / fog_sky.w;
      }
      float3 sky = sky_tex.SampleLevel(sky_smp, saturate(sp * fog_sky.zw), fog_sun_col.w).rgb;
      col = lerp(col, sky, fog_sky.y * smoothstep(0.3, 1.0, f));
    }
  }
  return col;
}

// Sunlight scattered toward the eye along the view ray (added after the fog blend): an aerial haze
// that builds up over a few thousand units on its own (the game's table fog is near zero before
// ~2000), with a broad forward lobe so it shows away from the sun too and peaks toward it.
float3 sun_inscatter(float oow, float f, float2 px) {
  float3 add = 0;
  if (fog_params.y != 0 && fog_view.w != 0 && fog_sun.w > 0) {
    float2 g = px * fog_screen.xy;
    if (fog_screen.z != 0) g.y = fog_screen.z - g.y;
    float3 dc = float3((g.x - fog_proj.z) / fog_proj.x, 1.0, (fog_proj.w - g.y) / fog_proj.y);
    float cs = saturate(dot(normalize(dc), fog_sun.xyz));
    float phase = 0.15 + 0.5 * pow(cs, 4.0) + 0.35 * pow(cs, 32.0);
    float aerial = 1.0 - exp(-(fog_view.y / max(oow, 1e-9)) / 2500.0);
    add = fog_sun_col.rgb * phase * max(aerial, f) * fog_sun.w;
  }
  return add;
}

// Journal backdrop: the output-resolution copy of the frame taken when the game captured it,
// sampled by screen position instead of the game's 640x480 capture texture.
float4 ps_backdrop(PSIn i) : SV_Target {
  return float4(backdrop_tex.Sample(point_smp, i.pos.xy * backdrop_params.xy).rgb, 1);
}

// Object fade-in: ordered 4x4 dither of coverage, so opaque objects keep depth writes and need no
// sorting; at SSAA/MSAA resolve it averages into a smooth fade.
static const float BAYER4[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

PSOut ps_main(PSIn i) {
  // fade < 1: drawn where the threshold is below it; 1 < fade <= 2: the complement of fade - 1 (the
  // outgoing LOD of a crossfade).
  if (i.fade != 1.0) {
    uint2 p = (uint2)i.pos.xy & 3;
    float t = (BAYER4[p.y * 4 + p.x] + 0.5) / 16.0;
    if (i.fade < 1.0 ? t >= i.fade : t < i.fade - 1.0) discard;
  }
  float2 uv0 = i.st.xy * tex_scale.xy, uv1 = i.st.zw * tex_scale.zw;
  float4 t0, t1;
  const bool arr = (flags.x & TEX_ARRAY) != 0;
  if (flags.x & SHARP) {
    t1 = tex1.SampleGrad(smp1, sharp_uv(tex1, uv1), ddx(uv1), ddy(uv1));
    if (arr) t0 = tex0a.SampleGrad(smp0, float3(sharp_uv_a(tex0a, uv0), i.slice), ddx(uv0), ddy(uv0));
    else t0 = tex0.SampleGrad(smp0, sharp_uv(tex0, uv0), ddx(uv0), ddy(uv0));
  } else {
    t1 = tex1.Sample(smp1, uv1);
    if (arr) t0 = tex0a.Sample(smp0, float3(uv0, i.slice));
    else t0 = tex0.Sample(smp0, uv0);
  }
  float4 tmu1 = tmu(tc1, flags.x & INV_T1_RGB, flags.x & INV_T1_A, t1, 0);
  float4 tex = tmu(tc0, flags.x & INV_T0_RGB, flags.x & INV_T0_A, t0, tmu1);

  float alpha_local = ac.z == 1 ? constant_color.a : (ac.z == 2 ? i.pos.z : i.color.a);
  float alpha_other = ac.w == 1 ? tex.a : (ac.w == 2 ? constant_color.a : i.color.a);
  float3 color_local = cc.z == 1 ? constant_color.rgb : i.color.rgb;
  float3 color_other = cc.w == 1 ? tex.rgb : (cc.w == 2 ? constant_color.rgb : i.color.rgb);

  float3 rgb = combine(cc.x, color_factor(cc.y, color_local, alpha_local, alpha_other, tex),
                       float4(color_local, alpha_local), float4(color_other, alpha_other), alpha_local).rgb;
  float a = combine(ac.x, color_factor(ac.y == 1 ? 3 : ac.y, color_local, alpha_local, alpha_other, tex),
                    alpha_local, alpha_other, alpha_local).a;
  if (flags.x & INV_CC) rgb = 1 - rgb;
  if (flags.x & INV_AC) a = 1 - a;
  float4 c = saturate(float4(rgb, a));

  if (!cmp(flags.y, round(c.a * 255.0), misc.x)) discard;

#ifdef FX_MASK
  {
    // Drawn without a depth test, a waterfall, cobweb or lake behind a hill or tree marked its whole
    // silhouette: the terrain in front lost its shadow and occlusion there and GiEmissive lit it, so
    // they seemed to show through (user 2026-11-15). Same depth as ps_main writes; with Voodoo W a
    // nearer surface has the larger value.
    float fd = (flags.x & VOODOO_W) ? voodoo_w_depth(i.oow) : i.pos.z;
#ifdef FX_MS
    float sd = fx_depth.Load(int2(i.pos.xy), 0);
#else
    float sd = fx_depth.Load(int3(i.pos.xy, 0));
#endif
    if ((flags.x & VOODOO_W) ? fd < sd - 1.5 / 65536.0 : fd > sd + 1.5 / 65536.0) discard;
  }
  // sky_id.y: 0 alpha blend (a = coverage, kept as the maximum), 1 additive, 2 additive scaled by
  // alpha (rgb = the light it adds, summed like the scene does).
  PSOut fo;
  fo.color = sky_id.y == 0 ? float4(0, 0, 0, saturate(c.a)) : float4(saturate(c.rgb * (sky_id.y == 2 ? c.a : 1.0)), 0);
  fo.depth = 0;
  return fo;
#endif

  if (flags.x & CHROMA) {
    // Key on the unfiltered texel when the color comes from the texture, so bilinear filtering
    // does not leave key-colored fringes.
    float3 key_src = c.rgb;
    if (cc.w == 1)
      key_src = arr ? tex0a.Sample(point_smp, float3(i.st.xy * tex_scale.xy, i.slice)).rgb
                    : tex0.Sample(point_smp, i.st.xy * tex_scale.xy).rgb;
    if (all(abs(key_src - chroma_color.rgb) < 0.5 / 255.0)) discard;
  }

  uint fog_mode = flags.z & 0xff;
  if (fog_mode == 1) c.rgb = lerp(c.rgb, fog_color.rgb, i.color.a);
  else if (fog_mode == 2) {
    float f = fog_extended(i.oow, i.pos.xy);
    c.rgb = lerp(c.rgb, fog_tint(fog_color.rgb, f, i.pos.xy), f);
    // Screen blend: added light never clips (8-bit scene), bright areas gain little.
    c.rgb = 1.0 - (1.0 - saturate(c.rgb)) * (1.0 - saturate(sun_inscatter(i.oow, f, i.pos.xy)));
  }
#ifdef OVER_WATER
  {
    // sky_id.z: 0 keeps the part behind the water surface (scene), 1 the part in front (over_col_);
    // sky_id.w: the water target's clear depth (no water there). Only Voodoo W reaches here.
#ifdef FX_MS
    float wv = ow_depth.Load(int2(i.pos.xy), 0);
#else
    float wv = ow_depth.Load(int3(i.pos.xy, 0));
#endif
    bool front = wv > sky_id.w && voodoo_w_depth(i.oow) > wv;
    if (front != (sky_id.z != 0)) discard;
  }
#endif
  PSOut o;
  o.color = c;
  o.depth = (flags.x & VOODOO_W) ? voodoo_w_depth(i.oow) : i.pos.z;
  // Water mark for the post passes: a quarter of a Voodoo W step farther, which the decode rounds
  // away (only ties with coplanar geometry change).
  if ((flags.x & (VOODOO_W | WATER)) == (VOODOO_W | WATER)) o.depth = max(o.depth - 0.25 / 65536.0, 0.0);
  // Screen-effect exclusion mark (the target cursor): 0.4 of a step, also rounded away by the decode.
  // One mark per pixel: two would add up to another mark's value.
  else if ((flags.x & (VOODOO_W | NO_FX)) == (VOODOO_W | NO_FX)) o.depth = max(o.depth - 0.4 / 65536.0, 0.0);
  // Actor mark (characters, mesh_path.cpp): 1/16 of a step, for the sun shadow's self-shadow bias.
  else if ((flags.x & (VOODOO_W | ACTOR)) == (VOODOO_W | ACTOR)) o.depth = max(o.depth - 0.0625 / 65536.0, 0.0);
  // Interior mark (objects in an interior portal space, mesh_path.cpp): 3/16 of a step; indoors they
  // are in the building's shadow whatever the shadow map holds.
  else if ((flags.x & (VOODOO_W | INTERIOR)) == (VOODOO_W | INTERIOR)) o.depth = max(o.depth - 0.1875 / 65536.0, 0.0);
  // Object mark (static objects, only while the camera is under water): 1/8 of a step.
  else if ((flags.x & (VOODOO_W | OBJECT)) == (VOODOO_W | OBJECT)) o.depth = max(o.depth - 0.125 / 65536.0, 0.0);
  return o;
}

)hlsl" R"hlsl(
// GPU-resident meshes (mesh_path.cpp): what draw_mesh's fast path does per triangle (backface test
// 0x4a6820, near/far rules, 1/16 px snap, distance fade) for geometry kept on the GPU. One vertex
// buffer element per corner: (pool triangle << 2 | corner, TEX_ARRAY slice << 16 | instance). SV_VertexID would not do: it
// does not include Draw's StartVertexLocation (NVIDIA, 2026-11-12), vertex fetch does.
struct RCorner {
  float x, y, z, u, v;
  float pad0, pad1, pad2;
};
struct RTri {
  float3 n;
  float d;
  uint flags;  // 1: no backface test, 2: never drawn
  float pad0, pad1, pad2;
};
struct RInst {
  float4 m0, m1, m2;   // object -> camera (camera +0x44)
  float3 eye;          // camera position in object space (backface test)
  float fade;          // object fade-in coverage
  float4 planes;       // near, far, oow scale, distance fade enabled
  float4 dfade;        // distance fade start, end, range
  float4 proj;         // camera +8, +0xc, +0xa4, +0xa8
};
cbuffer ResFrame : register(b4) {
  float4 r_screen;  // 2/w, 2/h, 1 = lower-left origin
  float2 r_st;      // s/t scale of the batch's texture (0 = untextured)
  float r_mirror;   // 1: planar reflection replay (planar.cpp), mirrored about world z = r_plane
  float r_plane;
  float4 r_view0, r_view1, r_view2;  // The frame's world -> camera: only world-space instances mirror.
};
StructuredBuffer<RCorner> r_corners : register(t8);
StructuredBuffer<RTri> r_tris : register(t9);
StructuredBuffer<uint> r_colors : register(t10);
StructuredBuffer<RInst> r_inst : register(t11);
// Frame interpolation movers: pool triangle -> same triangle in the previous tick's upload (~0 = none).
StructuredBuffer<uint> r_prev : register(t12);

PSIn res_vertex(uint2 e, bool mir, out float clip) {
  PSIn o = (PSIn)0;
  clip = -1.0;
  uint tri = e.x >> 2;
  uint j = e.x & 3;
  RTri t = r_tris[tri];
  RInst ins = r_inst[e.y & 0xffff];
  if (t.flags & 2) return o;
  // Mirroring object space about the plane is only right where object space is the world (every
  // mesh class in gameplay, RE_NOTES mesh census); anything else (sky, UI views) stays out.
  if (mir && (any(abs(float3(ins.m0.x, ins.m0.y, ins.m0.z) - r_view0.xyz) > 1e-3) ||
              any(abs(ins.m1.xyz - r_view1.xyz) > 1e-3) || any(abs(ins.m2.xyz - r_view2.xyz) > 1e-3) ||
              any(abs(float3(ins.m0.w, ins.m1.w, ins.m2.w) - float3(r_view0.w, r_view1.w, r_view2.w)) > 0.5)))
    return o;
  // The mirrored triangle seen from the camera faces it as the original faces the mirrored eye.
  float3 eye = mir ? float3(ins.eye.xy, 2.0 * r_plane - ins.eye.z) : ins.eye;
  // 0x4a6820 returns 0 for |v| < 0.01, and the triangle is drawn when the result is > 0.
  bool facing = (t.flags & 1) || dot(t.n, eye) + t.d >= 0.01;
  bool interp = !mir && i_on.x != 0;
  if (!facing && !interp) return o;
  float3 q[3];
  RCorner own = (RCorner)0;
  uint prev_tri = interp ? r_prev[tri] : 0xffffffff;
  [unroll] for (uint i = 0; i < 3; ++i) {
    RCorner c = r_corners[tri * 3 + i];
    if (prev_tri != 0xffffffff) {
      RCorner c0 = r_corners[prev_tri * 3 + i];
      c.x = lerp(c0.x, c.x, i_on.w);
      c.y = lerp(c0.y, c.y, i_on.w);
      c.z = lerp(c0.z, c.z, i_on.w);
    }
    float3 p = float3(c.x, c.y, mir ? 2.0 * r_plane - c.z : c.z);
    q[i] = float3(dot(ins.m0.xyz, p) + ins.m0.w, dot(ins.m1.xyz, p) + ins.m1.w, dot(ins.m2.xyz, p) + ins.m2.w);
    if (i == j) own = c;
  }
  if (interp) {
    // The engine's facing decision holds unless the interpolated camera sees the triangle from its
    // other side (its winding toward the camera flips).
    float f0 = dot(cross(q[1] - q[0], q[2] - q[0]), -q[0]);
    [unroll] for (uint k = 0; k < 3; ++k) q[k] = interp_cam(q[k]);
    float f1 = dot(cross(q[1] - q[0], q[2] - q[0]), -q[0]);
    if (!(t.flags & 1) && f0 * f1 < 0) facing = !facing;
    if (!facing) return o;
  }
  float3 cam = j == 0 ? q[0] : j == 1 ? q[1] : q[2];
  float near_d = ins.planes.x, far_d = ins.planes.y;
  float d_min = min(q[0].y, min(q[1].y, q[2].y));
  float d_max = max(q[0].y, max(q[1].y, q[2].y));
  // Mirrored: the hardware clips at the near plane instead of dropping the triangle (the engine's own
  // near test assumes the camera's frustum culling, which the mirrored scene does not have).
  if (mir ? (d_max < near_d || d_min > far_d) : (d_min < near_d || d_min > far_d)) return o;
  clip = own.z - r_plane;  // Only what is above the water reflects.

  uint rgba = r_colors[tri * 3 + j];
  float3 col = float3(rgba & 0xff, (rgba >> 8) & 0xff, (rgba >> 16) & 0xff);
  float d = cam.y;
  float a = 255.0;
  if (ins.planes.w != 0 && d > ins.dfade.x) a = d < ins.dfade.y ? (ins.dfade.y - d) / ins.dfade.z * 255.0 : (j == 2 ? 2.0 : 0.0);

  float oow = ins.planes.z / d;
  float w = 1.0 / oow;
  if (mir) {
    // Linear in the camera position (no divide by a depth that may be behind the camera), so the
    // clipper can cut it; no 1/16 px snap.
    float y = r_screen.y * (ins.proj.w * d - ins.proj.y * cam.z);
    o.pos = float4(r_screen.x * (ins.proj.x * cam.x + ins.proj.z * d) - d, r_screen.z != 0 ? y - d : d - y,
                   (d - near_d) * far_d / (far_d - near_d), d) / ins.planes.z;
  } else {
    float sx = trunc((ins.proj.x * cam.x / d + ins.proj.z) * 16.0) * 0.0625;
    float sy = trunc((ins.proj.w - ins.proj.y * cam.z / d) * 16.0) * 0.0625;
    float ndc_z = (d - near_d) / (far_d - near_d) * (far_d / d);
    float y = sy * r_screen.y;
    o.pos = float4((sx * r_screen.x - 1.0) * w, (r_screen.z != 0 ? y - 1.0 : 1.0 - y) * w, ndc_z * w, w);
  }
  o.color = float4(col / 255.0, a / 255.0);
  float2 st = float2(r_st.x * own.u * oow, r_st.y * own.v * oow) * w;
  o.st = st.xyxy;
  o.oow = oow;
  o.fade = ins.fade;
  o.slice = e.y >> 16;
  return o;
}

PSIn vs_res(uint2 e : LIST) {
  float clip;
  return res_vertex(e, false, clip);
}

// ps_main's input followed by the water-plane clip distance (not read by the pixel shader).
struct PSInMirror {
  float4 pos : SV_Position;
  noperspective float4 color : COLOR;
  float4 st : TEXCOORD0;
  noperspective float oow : TEXCOORD1;
  nointerpolation float fade : TEXCOORD2;
  nointerpolation uint slice : TEXCOORD3;
  float clip : SV_ClipDistance0;
};
PSInMirror vs_res_mirror(uint2 e : LIST) {
  float clip;
  PSIn i = res_vertex(e, true, clip);
  PSInMirror o;
  o.pos = i.pos, o.color = i.color, o.st = i.st, o.oow = i.oow, o.fade = i.fade, o.slice = i.slice;
  o.clip = clip;
  return o;
}

// Sun shadow cascades (shadows.cpp): resident triangles, all world-space, drawn with one cascade's
// world -> light matrix, depth only, both faces. Never-drawn triangles (material 8) go outside the
// clip volume.
cbuffer ShadowCascade : register(b6) {
  float4 s_m0, s_m1, s_m2;  // world -> (light x, y in -1..1, depth 0..1)
};

float4 vs_shadow(uint2 e : LIST) : SV_Position {
  uint tri = e.x >> 2;
  if (r_tris[tri].flags & 2) return float4(2, 2, 2, 1);
  RCorner c = r_corners[tri * 3 + (e.x & 3)];
  float4 p = float4(c.x, c.y, c.z, 1.0);
  return float4(dot(s_m0, p), dot(s_m1, p), dot(s_m2, p), 1.0);
}

// Point-light shadow cube faces (shadows.cpp): the same caster list, seen from the light through the
// D3D cube face i (left-handed look-at bases, so TextureCubeArray sampling by direction matches),
// perspective from near pf_face.y to the light's range.

)hlsl" R"hlsl(
// GPU water (gpu_water.cpp): the vertex math of u9.exe's water pass 0x560680 over terrain cell
// geometry kept on the GPU, then the same screen mapping as Renderer::push_fast_tri. One instance =
// one triangle pair (k = triangle index >> 1, which picks the animation frame) of one cell.
cbuffer Water : register(b3) {
  float4 w_proj;     // camera +8, +0xc, +0xa4, +0xa8
  float4 w_planes;   // near, far, oow scale, textured (1/0)
  float4 w_fade;     // rasterizer distance fade: enabled, start, end, range
  float4 w_light;    // rgb: 0xae8fe4 / 0xae8fe0 / 0xae8fdc
  float4 w_ambient;  // rgb: lighting 0x8515f0 (0x4d8140)
  float4 w_tex;      // xy: wave scroll ([[0x850228]+0xcc] +0xe4/+0xe8), zw: s/t scale
  float4 w_screen;   // 2/w, 2/h, 1 = lower-left origin
  uint4 w_info;      // x: first cell, y: k count, z: 1 = full bright (mode 0x2b)
  uint4 w_ks[16];
};
struct WVert {
  float x, y, zt, h, a;  // cell-relative position, terrain z, water height H and amplitude A
  int kx, ky;            // trunc(trunc(x) / 128): wave table tile
  float pad;
};
struct WTri {
  uint idx;  // three 8-bit vertex indices
  float u0, u1, u2, v0, v1, v2;
  uint pad;
};
struct WCell {
  float4 m0, m1, m2;  // cell-relative world -> camera (camera +0x44 with the cell origin folded in)
  float2 cam;         // camera +0xc4 relative to the cell origin
  uint slot, nt;
  uint flags;         // 1: draw every triangle (resource flag 0x1000)
  float fade;         // object fade-in coverage of the cell
  float2 pad;
};
StructuredBuffer<WVert> w_verts : register(t4);
StructuredBuffer<WTri> w_tris : register(t5);
StructuredBuffer<WCell> w_cells : register(t6);
StructuredBuffer<float> w_wave : register(t7);
static const uint kWaterSlotVerts = 81, kWaterSlotTris = 128;

// 0x560962..0x560ab7: every fistp truncates; (k + scroll) * 8 rounds to float like the fstp there.
float water_z(WVert p) {
  int ix = int(trunc((float(p.kx) + w_tex.x) * 8.0)) & 63;
  int iy = int(trunc((float(p.ky) + w_tex.y) * 8.0)) & 63;
  return p.h + p.a * w_wave[iy * 64 + ix];
}

float3 to_camera(WCell c, float3 p) {
  return float3(dot(c.m0.xyz, p) + c.m0.w, dot(c.m1.xyz, p) + c.m1.w, dot(c.m2.xyz, p) + c.m2.w);
}

PSIn vs_water(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  PSIn o = (PSIn)0;
  uint nk = w_info.y;
  WCell c = w_cells[w_info.x + iid / nk];
  uint kk = iid % nk;
  // w_info.z: 0 = mode 0x31 (lit), 1 = 0x2b (255), 2 = 0x16 (ambient; ks are single triangles).
  uint t = w_info.z == 2 ? w_ks[kk >> 2][kk & 3] : 2 * w_ks[kk >> 2][kk & 3] + vid / 3;
  if (w_info.z == 2 && vid >= 3) return o;
  if (t >= c.nt) return o;
  WTri tr = w_tris[c.slot * kWaterSlotTris + t];
  uint j = vid % 3;
  // A triangle is drawn only when some corner's water is not below the terrain (0x560a9d).
  bool vis = (c.flags & 1) != 0;
  float d_min = 1e30, d_max = -1e30;
  WVert own = (WVert)0;
  float3 own_cam = 0;
  [unroll] for (uint i = 0; i < 3; ++i) {
    WVert p = w_verts[c.slot * kWaterSlotVerts + ((tr.idx >> (8 * i)) & 0xff)];
    float z = water_z(p);
    vis = vis || z >= p.zt;
    float3 q = to_camera(c, float3(p.x, p.y, z));
    if (i_on.x != 0) q = interp_cam(q);
    d_min = min(d_min, q.y);
    d_max = max(d_max, q.y);
    if (i == j) {
      own = p;
      own_cam = q;
    }
  }
  float near_d = w_planes.x, far_d = w_planes.y;
  // Mesh fast path rules (mesh_path.cpp): whole triangle in front of the near plane, rejected only
  // when entirely beyond the far plane (the rasterizer state has no depth clipping).
  if (!vis || d_min < near_d || d_min > far_d) return o;

  float3 col = 255.0;
  if (w_info.z == 0) {
    float f = (abs(c.cam.x - own.x) + abs(c.cam.y - own.y)) * 0.00125;
    col = (w_light.rgb / f + w_ambient.rgb) * 0.5;
    col = min(col, 255.0);
    if (col.b > col.g) col.b = col.g;
    col = trunc(col);
  } else if (w_info.z == 2) {
    col = trunc(w_ambient.rgb);  // 0x560ca2: the ambient as is, truncated by the fistp.
  }
  float d = own_cam.y;
  float a = 255.0;
  if (w_fade.x != 0 && d > w_fade.y) a = d < w_fade.z ? (w_fade.z - d) / w_fade.w * 255.0 : (j == 2 ? 2.0 : 0.0);

  float sx = trunc((w_proj.x * own_cam.x / d + w_proj.z) * 16.0) * 0.0625;
  float sy = trunc((w_proj.w - w_proj.y * own_cam.z / d) * 16.0) * 0.0625;
  float oow = w_planes.z / d;
  float ndc_z = (d - near_d) / (far_d - near_d) * (far_d / d);
  float w = 1.0 / oow;
  float y = sy * w_screen.y;
  o.pos = float4((sx * w_screen.x - 1.0) * w, (w_screen.z != 0 ? y - 1.0 : 1.0 - y) * w, ndc_z * w, w);
  o.color = float4(col / 255.0, a / 255.0);
  float u = j == 0 ? tr.u0 : j == 1 ? tr.u1 : tr.u2;
  float v = j == 0 ? tr.v0 : j == 1 ? tr.v1 : tr.v2;
  float2 st = w_planes.w != 0 ? float2(w_tex.z * u * oow, w_tex.w * v * oow) * w : 0;
  o.st = st.xyxy;
  o.oow = oow;
  o.fade = c.fade;
  return o;
}

)hlsl" R"hlsl(
// Post-processing (post.cpp): SSAO from the depth buffer and a composite pass applying it. Camera
// space: x right, y depth, z up (camera +0x44).
cbuffer Post : register(b5) {
  float4 p_inv0, p_inv1, p_inv2;  // rows of camera -> world (3x3)
  float4 p_proj;    // camera +8, +0xc, +0xa4, +0xa8: sx = x * p.x / y + p.z, sy = p.w - z * p.y / y
  float4 p_screen;  // game px per target px (x, y), game height when the origin is lower left, matrix valid
  float4 p_fog;     // x: ln2 / FogHeight (0 = flat), y: oow scale (far / 65535), z: edge start / far, w: sin(FogHorizon)
  float4 p_color;   // rgb: the frame's fog color (shadow darkening of fogged pixels)
  uint4 p_info;     // x: VoodooDepth, y: InteriorShadow, z: SSAO, w: SSAO debug view
  float4 p_ao;      // x: radius (world units), y: intensity, z: fade start, w: fade end (camera depth)
  float4 p_ao2;     // x: target pixels per AO pixel (1 or 2), y: largest radius in AO pixels, zw: AO size
  float4 p_sun;     // xy: sun position in target pixels, z: 1 = god rays, w: intensity
  float4 p_sun_col; // rgb: sun color, w: sky mip for the ray mask
  float4 p_fx;      // x: target px per effect px (rays, bloom level 1), y: bloom intensity, z: bloom threshold, w: BloomMode (1 = mip chain)
  float4 p_fx_size; // xy: rays / bloom level 1 size, zw: bloom level 2 size
  float4 p_gi;      // x: intensity (0 = off), y: radius (world units), z: largest radius in effect px, w: fade end
  float4 p_gi2;     // x: sky light weight (0 = no sky captured this frame), y: sky mip, z: water receives bounce, w: sun shadows on water
  float4 p_tone;    // x: 1 = tonemapping, y: exposure, z: shoulder start (linear light)
  float4 p_ssr;     // x: reflection strength (0 = off), y: max ray length (world), z: sky mip, w: sun glint
  float4 p_ssr2;    // x: target px per reflection px, yz: reflection size, w: time (s)
  float4 p_cam;     // xyz: camera world position
  float4 p_uw;      // x: 1 = camera under water, y: absorption, z: caustics, w: shafts (0 = no shaft pass)
  float4 p_uw2;     // x: water surface height, yzw: world direction to the sun
  float4 p_uw3;     // x: sun strength (0 at night), y: visibility deep (view distance fully hazed, 0 = off), z: visibility at the surface, w: UnderwaterSurface
  float4 p_sh0, p_sh1, p_sh2;  // camera -> (light x, y in world units, depth 0..1)
  float4 p_sh;      // x: darkening (0 = off), y: shadow-map texel (uv), z: fade start (camera depth), w: filter radius (texels)
  float4 p_sh_dir;  // xyz: direction to the sun (camera space), w: fade end (camera depth, where objects start fading)
  float4 p_ao3;     // x: GTAO thin-occluder compensation, y: contact ray length (world), z: contact shadows on, w: their end (camera depth)
  float4 p_casc[3]; // per cascade: light-space center x, y, 1 / half-size, texel size (world units)
  float4 p_planar;  // x: planar reflection drawn, y: its water height, z: height tolerance, w: depth clear value
  float4 p_sky2;    // xy: shadow fade start / end (caster-receiver gap, light-depth units; y 0 = off), z: fx mask valid, w: world depth copy valid (t37)
  float4 p_fx2;     // x: bitmask GI scale (2; 0 = classic GI), y: noise frame, z: GiThickness, w: actor self-shadow bias (light depth)
  float4 p_fx3;     // x: GiEmissive (bounce weight of the light additive effects add), y: InternalScale, z: deferred water drawn (t38/t39), w: water shading (WaterLook 2)
  float4 p_wat;     // x: WaterClarity (absorption scale), y: refraction strength, z: refraction path cap, w: path where the water fully appears
  float4 p_wat2;    // x: GiBlend (1 multiply, 0 screen), y: under water direct sun share (weather), z: ShoreSoft, w: storm wind wave gain (0 calm)
  float4 p_uw4;     // xyz: the engine's ambient 0..1 under water (uw_apply relighting), w: surface wave amplitude
  float4 p_ws;        // Interaction sim (water_sim.cpp): xy domain origin (world), z 1 / texel, w 1 / texels across
  float4 p_ring_info; // x: 1 = sim fields bound (t42, t43; 0 = WaterRipples off), y: WaterRipples strength, z: rain 0..1
  float4 p_bubble[32];  // Air bubbles (gpu_water.cpp): xyz world, w radius
  float4 p_bubble_info; // x: count (0 = none / off), y: UnderwaterBubbles strength
  float4 p_uw5;       // xyz: light in the water from the sky's color (sky_table.h), w: the sky's storm weight
  float4 p_probe;     // Under water probe (post.cpp uw_probe): x 1 = on, yz composite target size
  float4 p_pcss;      // Sun shadow PCSS: x tan(ShadowSunAngle / 2) (0 = fixed filter), y widest counted gap (world), z sharpest filter radius (near-cascade texels)
};
#ifdef POST_MS
Texture2DMS<float4> p_scene : register(t5);
Texture2DMS<float> p_depth : register(t6);
Texture2DMS<float> p_world_depth : register(t37);
Texture2DMS<float> p_water_depth : register(t38);
Texture2DMS<float4> p_water_col : register(t39);
float depth_live(int2 p) { return p_depth.Load(p, 0); }
float depth_world(int2 p) { return p_world_depth.Load(p, 0); }
float depth_water(int2 p) { return p_water_depth.Load(p, 0); }
#else
Texture2D<float4> p_scene : register(t5);
Texture2D<float> p_depth : register(t6);
Texture2D<float> p_world_depth : register(t37);
Texture2D<float> p_water_depth : register(t38);
Texture2D<float4> p_water_col : register(t39);
float depth_live(int2 p) { return p_depth.Load(int3(p, 0)); }
float depth_world(int2 p) { return p_world_depth.Load(int3(p, 0)); }
float depth_water(int2 p) { return p_water_depth.Load(int3(p, 0)); }
#endif
Texture2D<float> p_ao_tex : register(t7);
Texture2D<float> p_lin : register(t8);  // Camera depth at AO resolution (ps_ssao_depth), 0 = none.
Texture2D<float> p_rays : register(t9);
Texture2D<float4> p_caus : register(t44);  // Caustic light tile (water_sim.cpp cs_caustics), wraps every 512 units.
SamplerState p_wrap_smp : register(s2);
Texture2D<float4> p_sky : register(t10);  // sky_tex (captured sky, mipmapped)
SamplerState p_lin_smp : register(s0);
Texture2D<float4> p_src : register(t11);  // Input of the bloom blur / downsample passes.
Texture2D<float4> p_bloom1 : register(t13);
Texture2D<float4> p_bloom2 : register(t14);
Texture2D<float4> p_gi_col : register(t15);  // Scene color at effect resolution (ps_gi_color).
Texture2D<float4> p_ssr_tex : register(t17);  // Water reflection at effect resolution, premultiplied.
Texture2D<float4> p_gi_tex : register(t16);     // Blurred one-bounce light at effect resolution.
// Planar reflection (planar.cpp): the scene mirrored about the water plane at the reflection size.
Texture2D<float4> p_planar_col : register(t20);
Texture2D<float> p_planar_depth : register(t21);
Texture2D<float> p_contact : register(t19);
Texture2D<float4> p_fx_mask : register(t25);  // Coverage of translucent draws without depth (fx_mask_draw).  // Blurred sky near tile seams, premultiplied by its weight.  // Screen-space god rays while the rays target holds volumetric light.  // Contact shadows at AO resolution (ps_contact), 1 = shadowed.
Texture2DArray<float> p_shadow_map : register(t18);  // Sun shadow cascades (shadows.cpp), depth from the sun.
SamplerComparisonState p_shadow_cmp : register(s1);

// Inverse of voodoo_w_depth (exact up to its 12-bit mantissa); 0 = nothing drawn (sky).
float oow_from_depth(float v) {
  if (v <= 0.0) return 0.0;
  if (p_info.x == 0) return v;
  uint wf = (uint)round((1.0 - v) * 65536.0) - 1;
  if (wf >= 0xffff) return 0.0;
  uint e = wf >> 12;
  uint temp = (1u << (31 - e)) | ((~wf & 0xfff) << (19 - e)) | (1u << (18 - e));
  return temp / 4294967296.0;
}

// Post depth: the live scene depth, except under the HUD, cursor and dialogs. Their UI-plane depth
// (written into the scene so later translucent world draws stay hidden) read as sky to every post
// pass, so there the copy taken before the first UI depth write is used (Renderer::world_depth_).
// The live depth stays everywhere else: ~100 water batches per frame write depth after the HUD at
// the beach, and a plain copy lost the water surface (AO/GI on the lake bed, user 2026-11-19).
// Deferred near water (p_fx3.z, WaterLook) lives in its own depth: the nearer of it and the scene is
// what the post passes see (W buffer: larger = nearer, cleared to 0), water mark included.
// p_sky2.w 2: live world behind the journal (journal_live.cpp): the world's depth was copied and the
// live depth cleared for the book, which carries the NO_FX mark; everything else is the copy.
float depth_scene(int2 p) {
  float v = depth_live(p);
  [branch] if (p_sky2.w >= 2) {
    float s = (1.0 - v) * 65536.0;  // NO_FX mark test (is_no_fx_v is defined further down).
    return v > 0.0 && s - round(s) >= 0.3125 ? v : depth_world(p);
  }
  [branch] if (p_sky2.w != 0 && oow_from_depth(v) >= 2e-3) v = depth_world(p);
  return v;
}
float depth_at(int2 p) {
  float v = depth_scene(p);
  if (p_fx3.z != 0 && p_info.x != 0) v = max(v, depth_water(p));
  return v;
}

float2 game_xy(float2 px) {
  float2 g = px * p_screen.xy;
  if (p_screen.z != 0) g.y = p_screen.z - g.y;
  return g;
}

// Camera-space ray per unit of depth through game pixel g.
float3 ray_at(float2 g) { return float3((g.x - p_proj.z) / p_proj.x, 1.0, (p_proj.w - g.y) / p_proj.y); }

// Camera depth at a target pixel; 0 for sky, the HUD plane (1/w ~ 0.01, world < 2e-3) or off-screen
// (out-of-range Load returns 0).
float view_depth(int2 p) {
  float oow = oow_from_depth(depth_at(p));
  return (oow > 0.0 && oow < 2e-3) ? p_fog.y / oow : 0.0;
}

// AO through the water (user idea 2026-11-19): where deferred water (WaterLook 2) is in front, the
// camera depth of the bed under it, so the AO is computed on the bed, continuous across the shore,
// and absorbed with it in water_shade; -1 elsewhere.
float bed_view_depth(int2 p) {
  if (p_fx3.w == 0 || p_fx3.z == 0) return -1.0;
  float s = depth_scene(p);
  if (depth_water(p) <= s) return -1.0;
  float o = oow_from_depth(s);
  return (o > 0.0 && o < 2e-3) ? p_fog.y / o : 0.0;
}

float3 view_pos(int2 p, float d) { return ray_at(game_xy(float2(p) + 0.5)) * d; }

// Depth marks (ps_main): water a quarter step, screen-effect exclusions (the target cursor) 0.4.
float depth_mark_v(float v) {
  if (p_info.x == 0) return 0.0;
  float s = (1.0 - v) * 65536.0;
  return s - round(s);
}
float depth_mark(int2 p) { return depth_mark_v(depth_at(p)); }
// Marks (fraction of a Voodoo W step, rounded away by the decode): actor 1/16,
// interior 3/16, water 1/4, no-fx 0.4.
bool is_water(int2 p) {
  float m = depth_mark(p);
  return m > 0.21875 && m < 0.3125;
}
bool is_interior(int2 p) {
  float m = depth_mark(p);
  return m > 0.15625 && m <= 0.21875;
}
bool is_no_fx(int2 p) { return depth_mark(p) >= 0.3125; }
// The target star in the scene depth itself (under deferred water the merged depth shows the water's
// mark instead: the star under the lake surface cast AO, user 2026-11-19).
bool is_no_fx_v(float v) { return depth_mark_v(v) >= 0.3125; }
bool is_no_fx_scene(int2 p) { return is_no_fx_v(depth_scene(p)); }
float view_depth_v(float v) {
  float oow = oow_from_depth(v);
  return (oow > 0.0 && oow < 2e-3) ? p_fog.y / oow : 0.0;
}
// Depth of the surface hidden under the target cursor (NO_FX, a world mesh drawn before the terrain
// with a depth write, mesh_path.cpp cursor_draw): AO treated its pixels as a hole, so the occlusion
// around and under the star moved with the mouse (user 2026-11-18). 1/depth is linear in screen space
// across a plane, so the nearest marked-free pixels left and right (or above and below) give the
// ground under it; 0 when none is found within the search.
)hlsl" R"hlsl(
// bed: rebuild from the scene depth (the bed under deferred water) instead of the merged depth.
float no_fx_fill(int2 p, bool bed) {
  // Behind the open journal the whole book is NO_FX and the world under it is in the depth copy: the
  // search below over half the screen cost 12-22 ms of AO (TracePost 2026-11-29).
  [branch] if (p_sky2.w >= 2) return view_depth_v(depth_world(p));
  const int kStep = 2, kMax = 96;
  float iw[4] = {0, 0, 0, 0}, dist[4] = {0, 0, 0, 0};
  // Only the depth prepasses call this (once per pixel): inlined into view_depth(), which every post
  // pass calls many times, it made the composite take 4-14 s to compile instead of 0.8 s and the game
  // sat on a black screen while loading (2026-11-18).
  [loop] for (int k = 0; k < 4; ++k) {
    int2 dir = k == 0 ? int2(-1, 0) : k == 1 ? int2(1, 0) : k == 2 ? int2(0, -1) : int2(0, 1);
    [loop] for (int i = 1; i <= kMax; ++i) {
      int2 q = p + dir * (i * kStep);
      float v = bed ? depth_scene(q) : depth_at(q);
      float d = view_depth_v(v);
      if (d <= 0.0) break;
      if (!is_no_fx_v(v)) {
        iw[k] = 1.0 / d;
        dist[k] = float(i * kStep);
        break;
      }
    }
  }
  // Interpolate only between two sides of the same surface (within 2%): across a silhouette (the
  // star over a leg in front of the ground, s720) it built a slanted bogus surface that AO darkened.
  // Otherwise the nearest side's depth.
  [loop] for (int a = 0; a < 4; a += 2) {
    if (iw[a] > 0.0 && iw[a + 1] > 0.0 && abs(iw[a] - iw[a + 1]) < 0.02 * max(iw[a], iw[a + 1]))
      return 1.0 / lerp(iw[a], iw[a + 1], dist[a] / (dist[a] + dist[a + 1]));
  }
  float best = 0.0, bd = 1e9;
  [loop] for (int b = 0; b < 4; ++b) {
    if (iw[b] > 0.0 && dist[b] < bd) best = iw[b], bd = dist[b];
  }
  return best > 0.0 ? 1.0 / best : 0.0;
}

bool is_actor(int2 p) {
  float m = depth_mark(p);
  return m > 0.03 && m < 0.09;
}
bool is_object(int2 p) {
  float m = depth_mark(p);
  return m >= 0.09 && m <= 0.15625;
}

// Normal-oriented hemisphere SSAO. The Voodoo W depth steps by ~2.4e-4 of the distance, so normals
// come from 2-pixel differences (the side with the smaller depth jump) and the occlusion bias is a
// fraction of the depth well above that step.
// Camera depth at AO resolution: one R32F read per tap instead of the multisampled W depth decode.
float ps_ssao_depth(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  // Water is neither a receiver nor an occluder: its sheet ends in straight cell edges above the
  // lower sand, which would read as a roof over the shore. Negative = water, 0 = sky.
  int2 p = int2(pos.xy) * int(p_ao2.x);
  float d = view_depth(p);
  [branch] if (d > 0.0 && is_no_fx(p)) d = no_fx_fill(p, false);
  return is_water(p) ? -d : d;
}

// HBAO+ input (hbao.cpp): camera depth at full resolution. Sky, water and effects without depth are
// pushed far away so they neither receive nor cast occlusion (water's sheet roofed the shore).
float ps_hbao_depth(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = view_depth(p), bd = bed_view_depth(p);
  bool water = is_water(p), star = is_no_fx(p), bed = bd >= 0.0;
  if (bed) d = bd, water = false, star = is_no_fx_scene(p);
  [branch] if (d > 0.0 && star) d = no_fx_fill(p, bed);
  return d <= 0.0 || water ? 1e6 : d;
}

// XeGTAO input (xegtao.cpp): -1 / camera depth, which its depth unpack (DepthUnpackConsts 1, 0) turns
// back into the exact depth; sky, water and no-fx pixels far away as for HBAO+.
float ps_xegtao_depth(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = view_depth(p), bd = bed_view_depth(p);
  bool water = is_water(p), star = is_no_fx(p), bed = bd >= 0.0;
  if (bed) d = bd, water = false, star = is_no_fx_scene(p);
  [branch] if (d > 0.0 && star) d = no_fx_fill(p, bed);
  return -1.0 / (d <= 0.0 || water ? 1e6 : d);
}
// XeGTAO's final term (R8_UINT, visibility x 255) into the AO target the composite reads.
Texture2D<uint> p_xegtao : register(t30);
float ps_xegtao_resolve(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  return p_xegtao.Load(int3(pos.xy, 0)) / 255.0;
}

float ao_depth(int2 q) { return p_lin.Load(int3(q, 0)); }  // Out of range reads 0.
float3 ao_pos(int2 q, float d) { return ray_at(game_xy((float2(q) + 0.5) * p_ao2.x)) * d; }

float ps_ssao(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = ao_depth(p);
  if (d <= 0.0 || d >= p_ao.w) return 1.0;
  float3 P = ao_pos(p, d);
  float dr = ao_depth(p + int2(1, 0)), dl = ao_depth(p - int2(1, 0));
  float du = ao_depth(p - int2(0, 1)), dd = ao_depth(p + int2(0, 1));
  bool use_r = dr > 0 && (dl <= 0 || abs(dr - d) < abs(d - dl));
  bool use_d = dd > 0 && (du <= 0 || abs(dd - d) < abs(d - du));
  if ((!use_r && dl <= 0) || (!use_d && du <= 0)) return 1.0;
  float3 tx = use_r ? ao_pos(p + int2(1, 0), dr) - P : P - ao_pos(p - int2(1, 0), dl);
  float3 ty = use_d ? ao_pos(p + int2(0, 1), dd) - P : P - ao_pos(p - int2(0, 1), du);
  float3 N = normalize(cross(tx, ty));
  if (dot(N, P) > 0) N = -N;

  float a = BAYER4[(p.y & 3) * 4 + (p.x & 3)] * (6.2831853 / 16.0);
  float3 up = abs(N.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0);
  float3 T = normalize(cross(up, N));
  float3 B = cross(N, T);
  float ca = cos(a), sa = sin(a);
  float3 T2 = T * ca + B * sa, B2 = B * ca - T * sa;

  // Up close the world radius covers hundreds of pixels and the taps scatter over the whole depth
  // texture (cache misses); capped in screen space, near surfaces get a proportionally smaller radius.
  float focal = p_proj.y / (p_screen.y * p_ao2.x);
  float R = min(p_ao.x, p_ao2.y * d / focal);
  float bias = max(0.03 * R, 0.002 * d);
  float2 to_ao = 1.0 / (p_screen.xy * p_ao2.x);
  float occ = 0.0;
  const int NS = 16;
  [unroll] for (int i = 0; i < NS; ++i) {
    float t = (i + 0.5) / NS;
    float phi = i * 2.3999632;
    float cz = sqrt(1.0 - t);  // Cosine-weighted hemisphere.
    float sr = sqrt(t);
    float scale = lerp(0.15, 1.0, t * t);
    float3 S = P + (T2 * (cos(phi) * sr) + B2 * (sin(phi) * sr) + N * cz) * (R * scale);
    if (S.y <= 1.0) continue;
    float2 g = float2(p_proj.x * S.x / S.y + p_proj.z, p_proj.w - p_proj.y * S.z / S.y);
    if (p_screen.z != 0) g.y = p_screen.z - g.y;
    float dq = ao_depth(int2(g * to_ao));
    if (dq > 0.0 && dq < S.y - bias) occ += smoothstep(0.0, 1.0, R / abs(d - dq));
  }
  float ao = 1.0 - occ / NS;
  return lerp(1.0, ao, 1.0 - smoothstep(p_ao.z, p_ao.w, d));
}

)hlsl" R"hlsl(
// Ground-truth AO (Jimenez et al. 2016, XeGTAO's formulation) over the same linear depth: per slice
// direction the highest horizon on each side, faded by 3D distance (not depth difference, so a leg in
// front of the ground only raises the horizon of the slices that cross it), then the visible arc
// integrated against the normal projected into the slice (cosine weighted). Two slices per pixel,
// rotated by BAYER4 like the hemisphere kernel, so ps_ssao_blur averages 32 directions.
float acos_fast(float x) {
  float a = abs(x);
  float r = (-0.156583 * a + 1.570796) * sqrt(1.0 - a);
  return x >= 0 ? r : 3.141593 - r;
}

float ps_gtao(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = ao_depth(p);
  if (d <= 0.0 || d >= p_ao.w) return 1.0;
  float3 P = ao_pos(p, d);
  float dr = ao_depth(p + int2(1, 0)), dl = ao_depth(p - int2(1, 0));
  float du = ao_depth(p - int2(0, 1)), dd = ao_depth(p + int2(0, 1));
  bool use_r = dr > 0 && (dl <= 0 || abs(dr - d) < abs(d - dl));
  bool use_d = dd > 0 && (du <= 0 || abs(dd - d) < abs(d - du));
  if ((!use_r && dl <= 0) || (!use_d && du <= 0)) return 1.0;
  float3 tx = use_r ? ao_pos(p + int2(1, 0), dr) - P : P - ao_pos(p - int2(1, 0), dl);
  float3 ty = use_d ? ao_pos(p + int2(0, 1), dd) - P : P - ao_pos(p - int2(0, 1), du);
  float3 N = normalize(cross(tx, ty));
  if (dot(N, P) > 0) N = -N;
  float3 V = normalize(-P);
  // Off the surface by the depth quantization (~2.4e-4 of the distance) so flat ground stays open.
  float3 C = P + N * (0.002 * d);

  float focal = p_proj.y / (p_screen.y * p_ao2.x);
  float R = min(p_ao.x, p_ao2.y * d / focal);
  float rpx = R * focal / d;  // Radius in AO pixels.
  if (rpx < 2.0) return 1.0;
  float falloff_from = R * 0.6;
  float noise = BAYER4[(p.y & 3) * 4 + (p.x & 3)] / 16.0;
  float jitter = frac(noise * 2.618 + 0.25);
  const int SLICES = 2, STEPS = 6;
  float vis = 0.0;
  [unroll] for (int s = 0; s < SLICES; ++s) {
    float phi = (s + noise) * (3.141593 / SLICES);
    float2 dir = float2(cos(phi), sin(phi));
    // The slice direction in camera space: where the screen direction leads at the pixel's depth.
    float3 D = (ray_at(game_xy((float2(p) + 0.5 + dir) * p_ao2.x)) - ray_at(game_xy((float2(p) + 0.5) * p_ao2.x))) * d;
    float3 O = normalize(D - dot(D, V) * V);
    float3 axis = normalize(cross(O, V));
    float3 Np = N - axis * dot(N, axis);
    float np_len = length(Np);
    if (np_len < 1e-4) continue;
    float cos_n = saturate(dot(Np, V) / np_len);
    float n = (dot(O, Np) >= 0 ? 1.0 : -1.0) * acos_fast(cos_n);
    float low0 = cos(n + 1.570796), low1 = cos(n - 1.570796);
    float h0c = low0, h1c = low1;  // + side, - side
    [unroll] for (int i = 0; i < STEPS; ++i) {
      float t = (i + jitter) / STEPS;
      float off = max(t * t * rpx, 1.0 + i);
      [unroll] for (int side = 0; side < 2; ++side) {
        int2 q = int2(floor(float2(p) + 0.5 + dir * (side == 0 ? off : -off)));
        float dq = ao_depth(q);
        if (dq <= 0.0) continue;  // Sky, water or off screen: no occluder.
        float3 Dv = ao_pos(q, dq) - C;
        float dist = length(Dv);
        // Screen-space horizons treat every occluder as infinitely thick: a leg in front of the ground
        // would roof a whole disc around the feet. Stretching the depth component (XeGTAO's thin
        // occluder compensation) fades samples far in front in depth, keeping the real contact.
        float fd = length(float3(Dv.x, Dv.y * (1.0 + p_ao3.x), Dv.z));
        float w = saturate((R - fd) / (R - falloff_from));
        float hc = lerp(side == 0 ? low0 : low1, dot(Dv / dist, V), w);
        if (side == 0) h0c = max(h0c, hc);
        else h1c = max(h1c, hc);
      }
    }
    float h1 = acos_fast(h0c), h0 = -acos_fast(h1c);
    h0 = n + clamp(h0 - n, -1.570796, 1.570796);
    h1 = n + clamp(h1 - n, -1.570796, 1.570796);
    float sn = sin(n);
    float a0 = (cos_n + 2.0 * h0 * sn - cos(2.0 * h0 - n)) * 0.25;
    float a1 = (cos_n + 2.0 * h1 * sn - cos(2.0 * h1 - n)) * 0.25;
    vis += np_len * (a0 + a1);
  }
  float ao = saturate(vis / SLICES);
  return lerp(1.0, ao, 1.0 - smoothstep(p_ao.z, p_ao.w, d));
}

// Contact shadows: a short ray from the pixel toward the sun through the linear depth, for the small
// contacts the shadow cascades are too coarse for (feet on the ground, props, folds). A hit is a
// sample in front of the ray by less than a thickness proportional to the ray, so walls far in front
// do not count; occlusion weakens along the ray for a soft end.
float ps_contact(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  if (p_ao3.z == 0.0) return 0.0;
  int2 p = int2(pos.xy);
  float d = ao_depth(p);
  if (d <= 0.0 || d >= p_ao3.w) return 0.0;
  float3 P = ao_pos(p, d);
  float dr = ao_depth(p + int2(1, 0)), dl = ao_depth(p - int2(1, 0));
  float du = ao_depth(p - int2(0, 1)), dd = ao_depth(p + int2(0, 1));
  bool use_r = dr > 0 && (dl <= 0 || abs(dr - d) < abs(d - dl));
  bool use_d = dd > 0 && (du <= 0 || abs(dd - d) < abs(d - du));
  if ((!use_r && dl <= 0) || (!use_d && du <= 0)) return 0.0;
  float3 tx = use_r ? ao_pos(p + int2(1, 0), dr) - P : P - ao_pos(p - int2(1, 0), dl);
  float3 ty = use_d ? ao_pos(p + int2(0, 1), dd) - P : P - ao_pos(p - int2(0, 1), du);
  float3 N = normalize(cross(tx, ty));
  if (dot(N, P) > 0) N = -N;
  float3 L = p_sh_dir.xyz;
  if (dot(N, L) <= 0.05) return 0.0;  // Turned from the sun: the attached shade covers it.
  float focal = p_proj.y / (p_screen.y * p_ao2.x);
  float len = min(p_ao3.y, 48.0 * d / focal);  // At most ~48 AO pixels on screen.
  float3 S0 = P + N * (0.003 * d);
  float thickness = max(len * 0.5, 0.004 * d);
  float2 to_ao = 1.0 / (p_screen.xy * p_ao2.x);
  float jitter = BAYER4[(p.y & 3) * 4 + (p.x & 3)] / 16.0;
  float occ = 0.0;
  const int STEPS = 12;
  [loop] for (int i = 0; i < STEPS; ++i) {
    float t = (i + jitter + 0.5) / STEPS;
    float3 S = S0 + L * (len * t);
    if (S.y <= 1.0) break;
    float2 g = float2(p_proj.x * S.x / S.y + p_proj.z, p_proj.w - p_proj.y * S.z / S.y);
    if (p_screen.z != 0) g.y = p_screen.z - g.y;
    float dq = ao_depth(int2(g * to_ao));
    float gap = S.y - dq;
    if (dq > 0.0 && gap > 0.002 * S.y && gap < thickness) {
      occ = 1.0 - t * 0.6;
      break;
    }
  }
  return occ * (1.0 - smoothstep(p_ao3.w * 0.6, p_ao3.w, d));
}


// 4x4 depth-aware box over the BAYER4 tile, which removes the rotation pattern exactly.
float ps_ssao_blur(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = ao_depth(p);
  if (d <= 0.0) return 1.0;
  float sum = 0.0, wsum = 0.0;
  [unroll] for (int y = -1; y <= 2; ++y)
    [unroll] for (int x = -1; x <= 2; ++x) {
      int2 q = p + int2(x, y);
      float dq = ao_depth(q);
      float w = dq > 0.0 ? saturate(1.0 - abs(dq - d) / (0.02 * d)) : 0.0;
      sum += p_ao_tex.Load(int3(q, 0)) * w;
      wsum += w;
    }
  return wsum > 0.0 ? sum / wsum : 1.0;
}

// AO at a target pixel; at half resolution the 4 nearest AO texels, bilinear weights times depth
// agreement, so occlusion does not bleed across silhouettes.
float ao_at(int2 p) {
  float r = 1.0;
  float d = view_depth(p);
  if (p_info.z == 2) {  // HBAO+ / XeGTAO: full resolution, faded out with distance like ours.
    r = d > 0.0 ? lerp(p_ao_tex.Load(int3(p, 0)), 1.0, smoothstep(p_ao.z, p_ao.w, d)) : 1.0;
  } else if (p_ao2.x <= 1.0) {
    r = p_ao_tex.Load(int3(p, 0));
  } else if (d > 0.0) {
    float2 c = (float2(p) + 0.5) / p_ao2.x - 0.5;
    int2 q = int2(floor(c));
    float2 f = c - q;
    float sum = 0.0, wsum = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
      int2 o = int2(k & 1, k >> 1);
      float dq = ao_depth(q + o);
      float wb = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) + 1e-3;
      float w = dq > 0.0 ? wb * saturate(1.0 - abs(dq - d) / (0.02 * d)) : 0.0;
      sum += p_ao_tex.Load(int3(q + o, 0)) * w;
      wsum += w;
    }
    if (wsum > 0.0) r = sum / wsum;
  }
  return r;
}

)hlsl" R"hlsl(
// Interaction waves (WaterRipples): the spectral sim around the camera (water_sim.cpp), sampled at
// world xy: slope xy, laplacian (the slope's divergence), height. Faded out toward the domain edge and
// once a pixel spans several texels (fp: world size of one pixel along the surface).
Texture2D<float2> p_ws_slope : register(t42);
Texture2D<float2> p_ws_aux : register(t43);
float4 sim_wave(float2 w, float fp) {
  if (p_ring_info.x <= 0.0) return 0;
  float2 uv = ((w - p_ws.xy) * p_ws.z + 0.5) * p_ws.w;
  float2 e = abs(uv - 0.5);
  float fade = saturate((0.5 - max(e.x, e.y)) * 10.0) * saturate((16.0 - fp) / 8.0);
  if (fade <= 0.0) return 0;
  return float4(p_ws_slope.SampleLevel(p_lin_smp, uv, 0), p_ws_aux.SampleLevel(p_lin_smp, uv, 0)) * fade;
}

// Ripples: slope of world-anchored travelling sine waves (wavelengths ~40-330 units). Each wave
// fades out once it is under ~4 reflection pixels long on screen (fp: world size of one pixel along
// the surface), like a texture mip: at a grazing angle far away the waves only produced a regular
// moire (user 2026-11-14).
// The interaction waves add to it.
float2 ripple_slope(float2 w, float t, float fp) {
  const float2 dir[6] = {float2(0.8, 0.6), float2(-0.5, 0.87), float2(0.97, -0.26), float2(-0.71, -0.71),
                         float2(0.28, -0.96), float2(-0.94, 0.33)};
  const float len[6] = {330.0, 230.0, 140.0, 105.0, 75.0, 43.0};
  const float spd[6] = {0.6, 0.9, 1.3, 1.6, 1.9, 2.7};
  float2 g = 0;
  [unroll] for (int i = 0; i < 6; ++i) {
    float k = 6.2831853 / len[i];
    float fade = saturate((len[i] - 4.0 * fp) / (4.0 * fp));
    g += dir[i] * (0.055 * (1.0 + p_wat2.w) * fade * cos(dot(dir[i], w) * k + t * spd[i]));
  }
  return g + sim_wave(w, fp).xy;
}
// Slope variance the pixel no longer resolves (waves faded out by ripple_slope / sim_wave at this
// footprint): it widens the sun's specular lobe instead of aliasing into sparkle (as LEAN mapping).
float ripple_var(float fp) {
  const float len[6] = {330.0, 230.0, 140.0, 105.0, 75.0, 43.0};
  float v = 0.0;
  [unroll] for (int i = 0; i < 6; ++i) {
    float lost = 0.055 * (1.0 + p_wat2.w) * (1.0 - saturate((len[i] - 4.0 * fp) / (4.0 * fp)));
    v += 0.5 * lost * lost;
  }
  // Rain rings beyond the sim's resolved range roughen the surface: the sun's glint spreads (z: rain).
  float sim_lost = (0.05 + 0.08 * p_ring_info.z) * (1.0 - saturate((16.0 - fp) / 8.0)) * p_ring_info.x;
  return v + 0.5 * sim_lost * sim_lost;
}

// The same surface seen from below (uw_apply): the long waves' slope cut to 20-60%, as on a real lake
// where slope comes mostly from short waves. At the edge of Snell's window the full long waves flipped
// large smooth areas between the window and total reflection: big dark ellipses (s832, s833; Python
// sim 2026-11-29). var: slope variance the pixel does not resolve, plus a living-surface floor.
float2 ripple_slope_uw(float2 w, float t, float fp, out float var) {
  const float2 dir[6] = {float2(0.8, 0.6), float2(-0.5, 0.87), float2(0.97, -0.26), float2(-0.71, -0.71),
                         float2(0.28, -0.96), float2(-0.94, 0.33)};
  const float len[6] = {330.0, 230.0, 140.0, 105.0, 75.0, 43.0};
  const float spd[6] = {0.6, 0.9, 1.3, 1.6, 1.9, 2.7};
  const float amp[6] = {0.011, 0.014, 0.025, 0.033, 0.047, 0.055};
  float2 g = 0;
  var = 0.05 * 0.05;
  [unroll] for (int i = 0; i < 6; ++i) {
    float k = 6.2831853 / len[i];
    float fade = saturate((len[i] - 4.0 * fp) / (4.0 * fp));
    g += dir[i] * (amp[i] * (1.0 + p_wat2.w) * fade * cos(dot(dir[i], w) * k + t * spd[i]));
    var += 0.5 * amp[i] * amp[i] * (1.0 - fade) * (1.0 - fade);
  }
  return g + sim_wave(w, fp).xy;
}

// Divergence of ripple_slope (the same waves): where the surface focuses the sun into caustics.
float ripple_div(float2 w, float t, float fp) {
  const float2 dir[6] = {float2(0.8, 0.6), float2(-0.5, 0.87), float2(0.97, -0.26), float2(-0.71, -0.71),
                         float2(0.28, -0.96), float2(-0.94, 0.33)};
  const float len[6] = {330.0, 230.0, 140.0, 105.0, 75.0, 43.0};
  const float spd[6] = {0.6, 0.9, 1.3, 1.6, 1.9, 2.7};
  float dv = 0.0;
  [unroll] for (int i = 0; i < 6; ++i) {
    float k = 6.2831853 / len[i];
    float fade = saturate((len[i] - 4.0 * fp) / (4.0 * fp));
    dv -= 0.055 * (1.0 + p_wat2.w) * fade * k * sin(dot(dir[i], w) * k + t * spd[i]);
  }
  return dv + sim_wave(w, fp).z;
}

// Caustic light (mean 1) at depth z below the surface point s, from the tile's four depth slices
// (20, 45, 80, 140): even light at the surface, the network sharpening toward the focus at ~60, kept
// at the 140 slice below. lod: blur in tile texels (log2 of world units).
float caus_at(float2 s, float z, float lod) {
  float4 c = p_caus.SampleLevel(p_wrap_smp, s / 512.0, lod);
  if (z < 20.0) return lerp(1.0, c.x, z / 20.0);
  if (z < 45.0) return lerp(c.x, c.y, (z - 20.0) / 25.0);
  if (z < 80.0) return lerp(c.y, c.z, (z - 45.0) / 35.0);
  return z < 140.0 ? lerp(c.z, c.w, (z - 80.0) / 60.0) : c.w;
}

// Refracted direction toward the sun under water (z up): horizontal part / 1.333.
float3 uw_sun_dir() {
  float2 h = p_uw2.yz / 1.333;
  return float3(h, sqrt(saturate(1.0 - dot(h, h))));
}

// Under water sun shafts at 1/p_fx.x (phase 4, after Jensen & Golias 2001, "Deep-water animation and
// rendering"): one caustic slice is the light field of the whole volume, extruded along the refracted
// sun, so each beam stays coherent over its length and they all converge toward the sun. Samples are
// spaced geometrically from 8 to 2500 units (equal weight each, i.e. ~1/t per unit length): the near,
// wide beams dominate and the far ones still extend toward the sun. With uniform steps weighted by the
// water's extinction the ~800-unit run crossed ~30 beams and averaged them into noise (Python
// prototypes 2026-11-29, RE_NOTES). Output: the mean light along the ray (1 = even), / 4 for unorm.
float ps_uw_shafts(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float2 pf = (pos.xy - 0.5) * p_fx.x + 0.5 * p_fx.x;
  float3 rc = ray_at(game_xy(pf));
  float3 rw = normalize(float3(dot(p_inv0.xyz, rc), dot(p_inv1.xyz, rc), dot(p_inv2.xyz, rc)));
  float H = p_uw2.x, zc = H - p_cam.z;
  float tend = 2500.0;
  float d = view_depth(int2(pf));
  if (d > 0.0) tend = min(tend, length(rc * d));
  if (rw.z > 1e-3) tend = min(tend, zc / rw.z);
  float3 sr = uw_sun_dir();
  float2 skew = sr.xy / sr.z;
  int2 ip = int2(pos.xy);
  float jitter = BAYER4[(ip.y & 3) * 4 + (ip.x & 3)] / 16.0;
  const int N = 32;
  const float T0 = 8.0, K = log(2500.0 / 8.0);
  float vis = p_uw3.y > 0 ? p_uw3.y : 2500.0;
  float sig = 3.0 / vis * max(p_uw.y, 0.05);
  float acc = 0.0, wsum = 0.0;
  [loop] for (int i = 0; i < N; ++i) {
    float t = T0 * exp(K * (i + jitter) / N);
    if (t >= tend) break;
    float3 P = rw * t;
    float z = max(zc - P.z, 0.0);
    float w = exp(-0.0026 * z - sig * t);
    acc += caus_at(p_cam.xy + P.xy + skew * z, max(z, 80.0), 1.5) * w;
    wsum += w;
  }
  return saturate((wsum > 0.0 ? acc / wsum : 1.0) * 0.25);
}

// God rays at 1/p_fx.x of the target: radial march from the pixel toward the sun's screen position
// over what is sky in the final depth (occluders cut the shafts), weighted by the captured sky's
// brightness and by closeness to the sun. Not run under water.
float ps_godrays(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float2 p = pos.xy;
  float2 sun = p_sun.xy / p_fx.x;
  const int N = 48;
  float2 delta = (sun - p) * (0.9 / N);
  int2 ip = int2(p);
  float jitter = BAYER4[(ip.y & 3) * 4 + (ip.x & 3)] / 16.0;
  float reach = 0.8 * p_fx_size.y;
  float to_ao = p_fx.x / p_ao2.x;
  float sum = 0.0, decay = 1.0;
  [loop] for (int i = 0; i < N; ++i) {
    float2 q = p + delta * (i + jitter);
    if (all(q >= 0) && all(q < p_fx_size.xy) && p_lin.Load(int3(q * to_ao, 0)) == 0.0) {
      float3 sky = p_sky.SampleLevel(p_lin_smp, (q + 0.5) / p_fx_size.xy, p_sun_col.w).rgb;
      // Plain blue sky is ~0.6: only the sun and sunlit cloud edges cast shafts.
      float lum = saturate((dot(sky, float3(0.299, 0.587, 0.114)) - 0.6) / 0.4);
      float near_sun = saturate(1.0 - length(q - sun) / reach);
      sum += lum * near_sun * near_sun * near_sun * decay;
    }
    decay *= 0.975;
  }
  return saturate(sum * (3.0 / N));
}

float4 ps_bloom_down(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float w, h;
  p_src.GetDimensions(w, h);
  float2 t = 1.0 / float2(w, h);
  return 0.25 * (p_src.SampleLevel(p_lin_smp, uv + t * float2(-0.5, -0.5), 0) +
                 p_src.SampleLevel(p_lin_smp, uv + t * float2(0.5, -0.5), 0) +
                 p_src.SampleLevel(p_lin_smp, uv + t * float2(-0.5, 0.5), 0) +
                 p_src.SampleLevel(p_lin_smp, uv + t * float2(0.5, 0.5), 0));
}

// [Post] BloomMode 1: the bloom of Call of Duty: Advanced Warfare (Jimenez, SIGGRAPH 2014 "Next
// Generation Post Processing in Call of Duty: AW"): a 13-tap downsample chain to 1/32 of the bright
// pass (six levels), Karis-weighted on the first level against fireflies, then 3x3 tent upsamples
// that add each level on the way back up. A wide, smooth glow without the flicker of the old pass,
// whose 1/4-size texels took 4 point samples of their 16 pixels (small highlights blinked as the
// camera moved).
float4 ps_bloom_down13(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float w, h;
  p_src.GetDimensions(w, h);
  float2 t = 1.0 / float2(w, h);
#define BS(x, y) p_src.SampleLevel(p_lin_smp, uv + t * float2(x, y), 0).rgb
  float3 a = BS(-2, -2), b = BS(0, -2), c = BS(2, -2);
  float3 d = BS(-1, -1), e = BS(1, -1);
  float3 f = BS(-2, 0), g = BS(0, 0), hh = BS(2, 0);
  float3 i = BS(-1, 1), j = BS(1, 1);
  float3 k = BS(-2, 2), l = BS(0, 2), m = BS(2, 2);
#undef BS
  // Five overlapping 2x2 boxes: the center one weighs 0.5, the corner ones 0.125 each.
  return float4((d + e + i + j) * 0.125 + (a + b + f + g + b + c + g + hh + f + g + k + l + g + hh + l + m) * 0.03125, 1);
}

// Upsample: this level (p_bloom1) plus the level below (p_src) through a 3x3 tent.
float4 ps_bloom_up(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float w, h;
  p_src.GetDimensions(w, h);
  float2 t = 1.0 / float2(w, h);
#define BS(x, y) p_src.SampleLevel(p_lin_smp, uv + t * float2(x, y), 0).rgb
  float3 s = BS(0, 0) * 4.0 + (BS(-1, 0) + BS(1, 0) + BS(0, -1) + BS(0, 1)) * 2.0 +
             (BS(-1, -1) + BS(1, -1) + BS(-1, 1) + BS(1, 1));
#undef BS
  return float4(p_bloom1.SampleLevel(p_lin_smp, uv, 0).rgb + s / 16.0, 1);
}

// 9-tap Gaussian with linear-filtered taps (5 fetches), horizontal, or vertical with BLOOM_V.
float4 ps_bloom_blur(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float w, h;
  p_src.GetDimensions(w, h);
#ifdef BLOOM_V
  float2 d = float2(0, 1.0 / h);
#else
  float2 d = float2(1.0 / w, 0);
#endif
  float4 c = p_src.SampleLevel(p_lin_smp, uv, 0) * 0.2270270;
  c += (p_src.SampleLevel(p_lin_smp, uv + d * 1.3846154, 0) + p_src.SampleLevel(p_lin_smp, uv - d * 1.3846154, 0)) * 0.3162162;
  c += (p_src.SampleLevel(p_lin_smp, uv + d * 3.2307692, 0) + p_src.SampleLevel(p_lin_smp, uv - d * 3.2307692, 0)) * 0.0702703;
  return c;
}

)hlsl" R"hlsl(
// Screen-space global illumination at 1/p_fx.x: one diffuse bounce. u9.exe's vertex lighting has
// no light reflected between surfaces; each pixel gathers the color of the visible surfaces in a
// hemisphere around its normal (from the same linear depth as SSAO).
float4 ps_gi_color(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 base = int2(pos.xy * p_fx.x);
  int o = max(int(p_fx.x * 0.25), 1);
  float3 c = 0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 q = base + int2((k & 1) ? 3 * o : o, (k >> 1) ? 3 * o : o);
    if (is_no_fx_scene(q)) continue;  // The target cursor's color neither bounces nor blooms (also under water).
#ifdef POST_MS
    c += p_scene.Load(q, 0).rgb;
#else
    c += p_scene.Load(int3(q, 0)).rgb;
#endif
    // Additive effects (spells, the moongate, flames) emit: their light enters the bounce with
    // GiEmissive's weight, so the ground, stones and the Avatar near the moongate turn purple (user
    // 2026-11-15). They have no depth, so they bounce from the surface behind them.
    if (p_sky2.z != 0 && p_fx3.x > 0) c += p_fx_mask.Load(int3(q, 0)).rgb * p_fx3.x;
  }
  return float4(c * 0.25, 1);
}

float gi_depth(int2 q) {
  if (any(q < 0) || any(q >= int2(p_fx_size.xy))) return 0.0;
  return p_lin.Load(int3((float2(q) + 0.5) * (p_fx.x / p_ao2.x), 0));
}
float3 gi_pos(int2 q, float d) { return ray_at(game_xy((float2(q) + 0.5) * p_fx.x)) * d; }
// Depth of a bounce receiver: water (negative linear depth) neither occludes nor emits bounce light,
// but with GiWater it still receives it. Excluding it as a receiver too left the swamp's semi-solid
// water sheets unlit inside the lit terrain, a tone step along their straight polygon edges (user
// s446/s460, gone with GI off s463-s466, 2026-11-15).
float gi_rdepth(int2 q) {
  float d = gi_depth(q);
  return p_gi2.z != 0 ? abs(d) : d;
}

float4 ps_gi(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = gi_rdepth(p);
  float3 sum = 0;
  if (d > 0.0 && d < p_gi.w) {
    float3 P = gi_pos(p, d);
    float dr = gi_rdepth(p + int2(1, 0)), dl = gi_rdepth(p - int2(1, 0));
    float du = gi_rdepth(p - int2(0, 1)), dd = gi_rdepth(p + int2(0, 1));
    bool use_r = dr > 0 && (dl <= 0 || abs(dr - d) < abs(d - dl));
    bool use_d = dd > 0 && (du <= 0 || abs(dd - d) < abs(d - du));
    if ((use_r || dl > 0) && (use_d || du > 0)) {
      float3 tx = use_r ? gi_pos(p + int2(1, 0), dr) - P : P - gi_pos(p - int2(1, 0), dl);
      float3 ty = use_d ? gi_pos(p + int2(0, 1), dd) - P : P - gi_pos(p - int2(0, 1), du);
      float3 N = normalize(cross(tx, ty));
      if (dot(N, P) > 0) N = -N;
      float a = BAYER4[(p.y & 3) * 4 + (p.x & 3)] * (6.2831853 / 16.0);
      float3 up = abs(N.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0);
      float3 T = normalize(cross(up, N));
      float3 B = cross(N, T);
      float ca = cos(a), sa = sin(a);
      float3 T2 = T * ca + B * sa, B2 = B * ca - T * sa;
      float focal = p_proj.y / (p_screen.y * p_fx.x);
      float R = min(p_gi.y, p_gi.z * d / focal);
      float2 to_fx = 1.0 / (p_screen.xy * p_fx.x);
      const int NS = 12;
      [unroll] for (int i = 0; i < NS; ++i) {
        float t = (i + 0.5) / NS;
        float phi = i * 2.3999632;
        float sr = sqrt(t);
        float3 S = P + (T2 * (cos(phi) * sr) + B2 * (sin(phi) * sr) + N * sqrt(1.0 - t)) * (R * lerp(0.2, 1.0, t));
        if (S.y <= 1.0) continue;
        float2 g = float2(p_proj.x * S.x / S.y + p_proj.z, p_proj.w - p_proj.y * S.z / S.y);
        if (p_screen.z != 0) g.y = p_screen.z - g.y;
        int2 q = int2(g * to_fx);
        float dq = gi_depth(q);
        if (dq < 0.0) continue;  // Water.
        if (dq == 0.0) {
          // Escaped to open sky: sky light from the captured sky (none indoors, where nothing is
          // drawn before the world).
          if (p_gi2.x > 0 && all(q >= 0) && all(q < int2(p_fx_size.xy)))
            sum += p_sky.SampleLevel(p_lin_smp, (float2(q) + 0.5) / p_fx_size.xy, p_gi2.y).rgb * p_gi2.x;
          continue;
        }
        // The surface seen in the sample's direction; points on the receiver's own plane (cos ~ 0)
        // would only reflect its own color back.
        float3 v = gi_pos(q, dq) - P;
        float dist = length(v);
        float cosv = dot(N, v) / max(dist, 1e-3);
        if (cosv < 0.15) continue;
        float fall = saturate(1.0 - dist / (2.0 * R));
        sum += p_gi_col.Load(int3(q, 0)).rgb * fall * fall;
      }
      sum *= (2.0 / NS) * (1.0 - smoothstep(0.5 * p_gi.w, p_gi.w, d));
    }
  }
  return float4(sum, 1);
}

float4 ps_gi_blur(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = gi_rdepth(p);
  float3 sum = 0;
  float wsum = 0;
  if (d > 0.0) {
    [unroll] for (int y = -1; y <= 2; ++y)
      [unroll] for (int x = -1; x <= 2; ++x) {
        int2 q = p + int2(x, y);
        float dq = gi_rdepth(q);
        float w = dq > 0.0 ? saturate(1.0 - abs(dq - d) / (0.03 * d)) : 0.0;
        sum += p_src.Load(int3(q, 0)).rgb * w;
        wsum += w;
      }
  }
  return float4(wsum > 0.0 ? sum / wsum : 0.0, 1);
}

// Bitmask GI targets (half the scene size, p_fx2.x = 2): normal + signed linear depth (negative =
// water) and the radiance the scan gathers.
Texture2D<float4> p_gb_nd : register(t35);
Texture2D<float4> p_gb_col : register(t36);

// Depth-aware bilinear upsample of the bounce light (no bleeding across silhouettes).
float gi_lowres_depth(int2 q) {
  if (p_fx2.x == 0) return gi_rdepth(q);
  float d = p_gb_nd.Load(int3(q, 0)).w;
  return p_gi2.z != 0 ? abs(d) : d;
}
float3 gi_at(int2 p) {
  float d = view_depth(p);
  if (d <= 0.0) return 0;
  float2 c = (float2(p) + 0.5) / (p_fx2.x != 0 ? p_fx2.x : p_fx.x) - 0.5;
  int2 q = int2(floor(c));
  float2 f = c - q;
  float3 sum = 0;
  float wsum = 0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 o = int2(k & 1, k >> 1);
    float dq = gi_lowres_depth(q + o);
    float wb = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) + 1e-3;
    float w = dq > 0.0 ? wb * saturate(1.0 - abs(dq - d) / (0.03 * d)) : 0.0;
    sum += p_gi_tex.Load(int3(q + o, 0)).rgb * w;
    wsum += w;
  }
  return wsum > 0.0 ? sum / wsum : 0;
}

)hlsl" R"hlsl(
// ---- Bitmask GI ([Post] GiMode=bitmask): screen-space indirect lighting with a visibility bitmask
// (Therrien, Levesque, Gilet 2023), following Blender EEVEE's fast GI (eevee_fast_gi.bsl.hh): per
// slice, 32 sectors of the half circle around the normal; each sample covers the sectors between
// its front face and its back face (front pushed by GiThickness), and only adds light through the
// sectors no nearer sample covered, so nothing behind an occluder leaks (the classic gather's halos,
// user 2026-11-18). Runs at half the scene size; the noise changes every frame with TAA and the
// history (ps_gib_accum) averages it.
float3 gb_pos(int2 h, float d) { return ray_at(game_xy((float2(h) + 0.5) * 2.0)) * d; }

// Ordered pair of angles in [-pi/2, pi/2] around the normal -> covered sectors (EEVEE
// angles_to_bitmask: floor start, ceil width; the paper's extra half pi in the width is wrong).
uint gb_bitmask(float2 theta) {
  float2 r = saturate(theta * 0.31830989 + 0.5);
  uint a = uint(floor(32.0 * r.x));
  uint b = uint(ceil(32.0 * (r.y - r.x)));
  return ((b < 32u ? 1u << b : 0u) - 1u) << a;
}

// Half-resolution inputs: radiance (2x2 scene average, emissive effects added as in ps_gi_color, the
// target cursor left out) and the normal from the linear depth (side with the smaller jump).
struct GbPrepOut {
  float4 col : SV_Target0;
  float4 nd : SV_Target1;
};
float gb_lin(int2 h) {
  int2 q = int2((float2(h) * 2.0 + 1.0) / p_ao2.x);
  if (any(h < 0) || any(q >= int2(p_ao2.zw))) return 0.0;
  return p_lin.Load(int3(q, 0));
}
GbPrepOut ps_gib_prep(float4 pos : SV_Position, float2 uv : TEXCOORD0) {
  int2 h = int2(pos.xy);
  GbPrepOut o;
  float3 c = 0;
  float n = 0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 q = h * 2 + int2(k & 1, k >> 1);
    if (is_no_fx_scene(q)) continue;
#ifdef POST_MS
    float3 s = p_scene.Load(q, 0).rgb;
#else
    float3 s = p_scene.Load(int3(q, 0)).rgb;
#endif
    if (p_sky2.z != 0 && p_fx3.x > 0) s += p_fx_mask.Load(int3(q, 0)).rgb * p_fx3.x;
    c += s;
    n += 1.0;
  }
  o.col = float4(n > 0 ? c / n : 0, 1);
  float sd = gb_lin(h), d = abs(sd);
  o.nd = float4(0, 0, 0, sd);
  if (d > 0.0) {
    float3 P = gb_pos(h, d);
    float dr = abs(gb_lin(h + int2(1, 0))), dl = abs(gb_lin(h - int2(1, 0)));
    float du = abs(gb_lin(h - int2(0, 1))), dd = abs(gb_lin(h + int2(0, 1)));
    bool use_r = dr > 0 && (dl <= 0 || abs(dr - d) < abs(d - dl));
    bool use_d = dd > 0 && (du <= 0 || abs(dd - d) < abs(d - du));
    if ((use_r || dl > 0) && (use_d || du > 0)) {
      float3 tx = use_r ? gb_pos(h + int2(1, 0), dr) - P : P - gb_pos(h - int2(1, 0), dl);
      float3 ty = use_d ? gb_pos(h + int2(0, 1), dd) - P : P - gb_pos(h - int2(0, 1), du);
      float3 N = normalize(cross(tx, ty));
      if (dot(N, P) > 0) N = -N;
      o.nd.xyz = N;
    }
  }
  return o;
}

)hlsl" R"hlsl(
// Cosine-weighted visibility of the sectors left open (EEVEE bitmask_to_occlusion_cosine: the cosine
// lobe as a 4-piece approximation over the 32 sectors).
float gb_open_cosine(uint mask) {
  const float4 w = float4(0.0095061, 0.0270951, 0.0405571, 0.0478421);
  const uint4 m = uint4(0xF000000Fu, 0x0F0000F0u, 0x00F00F00u, 0x000FF000u);
  return saturate(1.0 - dot(float4(countbits(uint4(mask, mask, mask, mask) & m)), w));
}

float gb_ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

float4 ps_gib(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 h = int2(pos.xy);
  float4 nd = p_gb_nd.Load(int3(h, 0));
  float d = p_gi2.z != 0 ? abs(nd.w) : nd.w;
  if (d <= 0.0 || d >= p_gi.w || dot(nd.xyz, nd.xyz) < 0.5) return 0;
  float3 P = gb_pos(h, d), N = nd.xyz, V = -normalize(P);
  float R = p_gi.y, thick = p_fx2.z;
  float focal = p_proj.y / (p_screen.y * 2.0);  // Half-resolution px per world unit at depth 1.
  float rpx = min(R * focal / d, p_gi.z);
  if (rpx < 2.0) return 0;
  float n0 = frac(gb_ign(pos.xy) + p_fx2.y * 0.6180340);
  float n1 = frac(gb_ign(pos.xy + 37.0) + p_fx2.y * 0.7548777);
  int2 hmax = int2(p_ao2.zw * p_ao2.x * 0.5) - 1;
  float3 sky = p_gi2.x > 0 ? p_sky.SampleLevel(p_lin_smp, (pos.xy * 2.0) / (p_ao2.zw * p_ao2.x), p_gi2.y).rgb : 0;
  const int NSL = 2, NST = 8;
  float3 sum = 0;
  float wsum = 0;
  [loop] for (int sl = 0; sl < NSL; ++sl) {
    // Two slices over half the circle; each traces both sides.
    float a = (float(sl) + n0) * (3.14159265 / float(NSL));
    float2 dir = float2(cos(a), sin(a));
    float3 dir3 = float3(dir.x, 0.0, -dir.y);  // Screen y grows down, camera z up.
    float3 B = normalize(cross(V, dir3));
    float3 T = cross(B, V);
    float3 Np = N - B * dot(N, B);
    float nlen = length(Np);
    Np /= max(nlen, 1e-4);
    float n_angle = (dot(Np, T) < 0.0 ? -1.0 : 1.0) * acos(clamp(dot(Np, V), -1.0, 1.0));
    uint mask = 0u;
    float3 ssum = 0;
    [loop] for (int side = 0; side < 2; ++side) {
      float2 sdir = side == 0 ? dir : -dir;
      [loop] for (int j = 0; j < NST; ++j) {
        float f = (float(j) + n1) / float(NST);
        float t = 1.0 + f * f * rpx;  // Always cross at least one pixel; denser near the receiver.
        int2 q = int2(floor(pos.xy + sdir * t));
        if (any(q < 0) || any(q > hmax)) break;
        float4 nq = p_gb_nd.Load(int3(q, 0));
        float dq = nq.w;
        if (dq <= 0.0) continue;  // Sky (0) or water (negative): neither occludes nor lights.
        float3 Sf = gb_pos(q, dq);
        float3 Sb = Sf + normalize(Sf) * thick;
        // Sphere of radius R around P, clipped along the view axis (camera y), as EEVEE does.
        float3 lf = (Sf - P) / R, lb = (Sb - P) / R;
        float md = sqrt(saturate(1.0 - (lf.x * lf.x + lf.z * lf.z)));
        lf.y = clamp(lf.y, -md, md);
        lb.y = clamp(lb.y, -md, md);
        if (lf.y == lb.y) continue;
        float3 Lf = normalize(lf), Lb = normalize(lb);
        float2 th = acos(clamp(float2(dot(Lf, V), dot(Lb, V)), -1.0, 1.0));
        th.y = max(th.x, th.y);
        th = side == 0 ? th : -th.yx;
        uint bits = gb_bitmask(th - n_angle);
        float vis = float(countbits(bits & ~mask)) / 32.0;
        if (vis > 0.0) {
          // Back-facing emitters give nothing (EEVEE backface_hit_scale 0); cosine at both ends.
          float facing = dot(nq.xyz, -Lf);
          if (facing > 0.0) ssum += p_gb_col.Load(int3(q, 0)).rgb * (vis * facing * saturate(dot(N, Lf)));
        }
        mask |= bits;
      }
    }
    // Sky light through the open sectors, as the classic gather took it for samples escaping to the
    // sky (GiSky; none indoors, where nothing is drawn before the world).
    if (p_gi2.x > 0) ssum += sky * (p_gi2.x * gb_open_cosine(mask) / 1.5707963);
    sum += ssum * nlen;
    wsum += nlen;
  }
  // Fully surrounded by radiance c with cosine-facing emitters the slices sum to ~(2 / pi) c.
  float3 e = wsum > 0.0 ? sum / wsum * 1.5707963 : 0;
  return float4(e * (1.0 - smoothstep(0.5 * p_gi.w, p_gi.w, d)), 1);
}

)hlsl" R"hlsl(
// Depth- and normal-aware 3x3 smoothing of the accumulated bounce (half resolution).
float4 ps_gib_blur(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 h = int2(pos.xy);
  float4 nd = p_gb_nd.Load(int3(h, 0));
  float d = abs(nd.w);
  if (d <= 0.0) return 0;
  float3 sum = 0;
  float wsum = 0;
  [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x) {
      int2 q = h + int2(x, y);
      float4 nq = p_gb_nd.Load(int3(q, 0));
      float w = abs(nq.w) > 0.0 ? saturate(1.0 - abs(abs(nq.w) - d) / (0.03 * d)) : 0.0;
      w *= saturate(dot(nq.xyz, nd.xyz) * 2.0 - 1.0) * (x == 0 && y == 0 ? 2.0 : 1.0);
      sum += p_src.Load(int3(q, 0)).rgb * w;
      wsum += w;
    }
  return float4(wsum > 0.0 ? sum / wsum : 0, 1);
}

// Screen-space reflections on water at 1/p_fx.x. Water pixels are the negative linear depths
// (ps_ssao_depth); the surface is the flat water plane (world up). A ray from the camera reflected
// there is marched over the linear depth; where it hits nothing on screen it takes the captured sky.
// Output in linear light, premultiplied by the Fresnel weight, so bilinear filtering at the shore
// fades to no reflection.
float ssr_depth(int2 q) {
  if (any(q < 0) || any(q >= int2(p_ssr2.yz))) return 0.0;
  return p_lin.Load(int3((float2(q) + 0.5) * (p_ssr2.x / p_ao2.x), 0));
}

float4 ps_ssr(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = -ssr_depth(p);
  if (d <= 0.0 || p_screen.w == 0) return 0;
  float3 P = ray_at(game_xy((float2(p) + 0.5) * p_ssr2.x)) * d;
  float3 V = normalize(P);
  // Seen from below (camera under water) the surface took the full capped Fresnel and the open sky
  // (user capture 2026-11-13): no reflection there.
  if (dot(V, p_inv2.xyz) >= 0.0) return 0;
  // Camera -> world rows p_inv0..2; world -> camera is their transpose.
  float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
  // World size of one reflection pixel on the surface: depth / focal, stretched by the grazing angle.
  float fp = d * p_screen.y * p_ssr2.x / p_proj.y / max(abs(dot(V, p_inv2.xyz)), 0.03);
  float2 sl = ripple_slope(Pw.xy, p_ssr2.w, fp);
  float3 Nw = normalize(float3(-sl, 1.0));
  float3 N = normalize(Nw.x * p_inv0.xyz + Nw.y * p_inv1.xyz + Nw.z * p_inv2.xyz);
  float3 R = reflect(V, N);
  float cos_v = saturate(dot(-V, N));
  // Rough water never mirrors fully: Fresnel capped below 1 at grazing angles.
  float fresnel = min(0.02 + 0.98 * pow(1.0 - cos_v, 5.0), 0.6);
  float2 to_fx = 1.0 / (p_screen.xy * p_ssr2.x);
  float jitter = BAYER4[(p.y & 3) * 4 + (p.x & 3)] / 16.0;
  float3 hit = 0;
  float found = 0.0;
  bool planar = p_planar.x > 0 && abs(Pw.z - p_planar.y) < p_planar.z;
  if (planar) {
    // The flat mirror image of this pixel is the same pixel of the planar target. Ripples move the
    // lookup by the screen offset between the rippled and the flat reflected ray, taken at the
    // reflected surface's distance (the mirrored point's depth along the view ray).
    float2 q0 = float2(p) + 0.5;
    float z0 = p_planar_depth.Load(int3(p, 0));
    float oz = z0 != p_planar.w ? oow_from_depth(z0) : 0.0;
    float L = oz > 0.0 ? clamp((p_fog.y / oz - d) / max(V.y, 0.05), 20.0, 4000.0) : 1000.0;
    float3 A = P + R * L, B = P + reflect(V, p_inv2.xyz) * L;
    float2 off = 0;
    if (A.y > 1.0 && B.y > 1.0) {
      off = float2(p_proj.x * (A.x / A.y - B.x / B.y), p_proj.y * (B.z / B.y - A.z / A.y)) * to_fx;
      if (p_screen.z != 0) off.y = -off.y;
    }
    float2 qf = clamp(q0 + off, 0.5, p_ssr2.yz - 0.5);
    if (p_planar_depth.Load(int3(qf, 0)) != p_planar.w) {
      hit = p_planar_col.SampleLevel(p_lin_smp, qf / p_ssr2.yz, 0).rgb;
      found = 1.0;
    }
  }
  const int N_STEPS = 32;
  float prev_t = 0.0;
  [loop] for (int i = 0; i < (planar ? 0 : N_STEPS); ++i) {
    float f = (i + jitter + 1.0) / N_STEPS;
    float t = p_ssr.y * f * f;  // Denser near the water.
    float3 S = P + R * t;
    if (S.y <= 1.0) break;
    float2 g = float2(p_proj.x * S.x / S.y + p_proj.z, p_proj.w - p_proj.y * S.z / S.y);
    if (p_screen.z != 0) g.y = p_screen.z - g.y;
    float2 qf = g * to_fx;
    if (any(qf < 0) || any(qf >= p_ssr2.yz)) break;
    float dq = ssr_depth(int2(qf));
    float thick = (t - prev_t) * 2.0 + 0.01 * dq;
    if (dq > 0.0 && S.y > dq && S.y - dq < thick) {
      // Fade toward the screen edges, where the hit would pop to sky as the camera turns.
      float2 e = min(qf, p_ssr2.yz - qf) / (0.1 * p_ssr2.z);
      found = saturate(min(e.x, e.y));
      int2 tp = int2((qf + 0.5) * p_ssr2.x);
      if (is_no_fx_scene(tp)) {  // The target cursor is not reflected.
        found = 0.0;
        prev_t = t;
        continue;
      }
#ifdef POST_MS
      hit = p_scene.Load(tp, 0).rgb;
#else
      hit = p_scene.Load(int3(tp, 0)).rgb;
#endif
      break;
    }
    prev_t = t;
  }
  float3 sky = 0;
  float sky_w = 0.0;
  if (p_ssr.z >= 0.0) {
    // The reflected direction's point at infinity, clamped onto the screen: the captured sky there
    // (looking down at water the reflection usually leaves through the top edge).
    float3 D = R.y > 0.05 ? R : float3(R.x, 0.05, R.z);
    float2 g = float2(p_proj.x * D.x / D.y + p_proj.z, p_proj.w - p_proj.y * D.z / D.y);
    if (p_screen.z != 0) g.y = p_screen.z - g.y;
    float2 suv = saturate(g / p_screen.xy / (p_ssr2.yz * p_ssr2.x));
    sky = p_sky.SampleLevel(p_lin_smp, suv, p_ssr.z).rgb;
    sky_w = 1.0;
  }
  float3 refl = pow(saturate(lerp(sky, hit, found)), 2.2);
  float w = lerp(sky_w, 1.0, found);
  // Sun specular where the reflected ray reaches the open sky: GGX on the rippled normal, roughness
  // from the slope variance below the pixel (linear light, above 1 with tonemapping). The composite
  // weighs refl by Fresnel, so this is the lobe's D G / (4 N.V) times the sun's irradiance. The fixed
  // pow(R.L, 400) lobe sparkled into isolated white pixels where waves were sub-pixel.
  if (p_ssr.w > 0 && fog_sun.w > 0) {
    float3 Ls = fog_sun.xyz, Hs = normalize(Ls - V);
    float nl = saturate(dot(N, Ls)), nv = max(dot(N, -V), 1e-3), nh = saturate(dot(N, Hs));
    float a2 = 0.0009 + 2.0 * ripple_var(fp);
    float dd = nh * nh * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * dd * dd);
    float kg = sqrt(a2) * 0.5;
    float G = nl / (nl * (1.0 - kg) + kg) * nv / (nv * (1.0 - kg) + kg);
    refl += p_sun_col.rgb * (D * G / (4.0 * nv) * nl * p_ssr.w * fog_sun.w * (1.0 - found));
  }
  float a = fresnel * p_ssr.x * w;
  return float4(refl * a, a);
}

// Under water, in linear light. Darkness follows depth, not view distance (a shallow lake stayed far
// too dark, user 2026-11-14): light reaching a point is absorbed over its depth below the surface (red
// first), the water color behind gets darker with the camera's depth, and the view path absorbs only
// mildly. Caustics on surfaces facing up.
)hlsl" R"hlsl(
// ---- Under water (camera below the surface, [Post] UnderwaterLook), reworked 2026-11-19 from scratch:
// one participating medium for everything. The game's own fog is off under water (renderer.cpp
// snapshot), so h is the lit color; each pixel keeps h x T(t) plus the light the water scatters toward
// the camera along the run t. That light comes down from the surface and fades with depth (kd), so
// the water is brighter near the surface and looking up, darker deep and looking down. Shallow water
// is bright turquoise and clear nearby, deep water dark blue (rework 2026-11-29: kd was 0.8 x the view
// extinction, ~8% green lost per 100 units, so 20 and 300 deep looked alike, sim s810-s821; the view
// extinction also eases toward the surface). Empty
// directions take the same scattered light to infinity, so anything fully lost in the water has
// exactly the color around it: no dark silhouettes, nothing popping in at the draw distance (the old
// distance haze gave fully hazed objects a dark color the open water around them did not have).
// Rays that reach the surface first: inside Snell's window (within ~49 degrees of the vertical) the
// world above shows through; outside it the surface mirrors the water (total internal reflection).
// Under water probe: uw_apply's inputs and steps at three fixed screen points, written by the
// composite into p_probe_buf (u1) and logged with each screenshot (post.cpp uw_probe_*).
static float4 g_pr[16];
static bool g_pr_on = false;
#define PR(i, v) if (g_pr_on) g_pr[i] = (v)
RWStructuredBuffer<float4> p_probe_buf : register(u1);
int uw_probe_slot(int2 p) {
  if (p_probe.x == 0) return -1;
  int2 s = int2(p_probe.yz);
  if (all(p == int2(s.x / 2, s.y / 2))) return 0;
  if (all(p == int2(s.x / 2, s.y * 13 / 20))) return 1;
  if (all(p == int2(s.x * 4 / 5, s.y * 13 / 20))) return 2;
  return -1;
}

float3 uw_apply(float3 h, int2 p) {
  // Light in the water from the sky's color (clear noon 0.95). The table is normalized per channel by the
  // blue noon sky, so morning came out 27% brighter than noon (09:00: 1.16 1.21 1.20) and dawn's red above
  // noon's (06:48: 1.29 0.43 0.20, the bright sepia water of s1060): brightness capped at noon's, the
  // sky's tint kept at half strength (sqrt; the captured 5-40 degree band is more saturated than the
  // whole dome lighting the water). Ls keeps the real sky for what is seen through Snell's window.
  float3 Ls = p_uw5.xyz;
  float lr = dot(Ls, float3(0.2126, 0.7152, 0.0722)) / 0.95;
  float3 tint = sqrt(Ls / (0.95 * max(lr, 1e-4)));
  float3 L0 = 0.95 * min(lr, 1.0) * tint / max(dot(tint, float3(0.2126, 0.7152, 0.0722)), 1e-4);
  float H = p_uw2.x;
  float zc = max(H - p_cam.z, 0.0);
  float vis_deep = p_uw3.y > 0 ? p_uw3.y : 2500.0;
  float vis = lerp(max(p_uw3.z, vis_deep), vis_deep, smoothstep(0.0, 500.0, zc));
  // Extinction per world unit: ~5% of blue left at the visibility distance, red gone far sooner.
  // In rain (the game's storm table, p_uw5.w) the water turns turbid: particles scatter all colors
  // alike, so extinction and the light's loss with depth go spectrally flat along with the grey body
  // color. With clear water's red-heavy extinction and a grey albedo, short runs scattered red most
  // (pink tint just under the surface, s863).
  float3 sig = (3.0 / vis) * lerp(float3(2.4, 1.15, 1.0), 1.5, p_uw5.w) * max(p_uw.y, 0.05);
  // Downwelling light lost per unit of depth, red first: green ~90% left at 30 units, ~34% at 300, ~11%
  // at 600 (Python palette 2026-11-29: 30 deep reads (85, 176, 190), 600 deep (10, 69, 97)).
  float3 kd = lerp(float3(0.008, 0.0036, 0.0026), 0.0047, p_uw5.w) * max(p_uw.y, 0.05);
  // Scattering share toward the eye: the water body's color. Half the clear water's turquoise filter
  // (user's choice 2026-11-29, palette B: the water keeps the sky's tone at dawn and dusk), going to a
  // neutral 0.14 in storms, which gives the approved rain (far water ~44 grey at 09:20, the game's fog).
  // Clear water at 0.45 of that (2026-12-06, s1061-s1063 at 09:07): open water 160 deep measured
  // luminance 0.35, brighter than the same sea seen from above (0.12-0.24); now 0.17 at 30 deep, 0.10 at
  // 160. The storm grey stays as approved.
  float3 alb = lerp(0.45 * float3(0.28, 0.48, 0.52), 0.14, p_uw5.w);
  float3 rc = ray_at(game_xy(float2(p) + 0.5));
  float3 rw = normalize(float3(dot(p_inv0.xyz, rc), dot(p_inv1.xyz, rc), dot(p_inv2.xyz, rc)));
  float rz = rw.z;
  float d = view_depth(p);
  PR(0, float4(h, d));
  PR(1, float4(L0, p_uw5.w));
  PR(10, p_uw3);
  PR(11, p_uw4);
  PR(12, p_uw2);
  PR(13, float4(sig, vis));
  PR(14, float4(kd, zc));
  float t = 1e6;
  bool above = true;  // What the ray meets lies above the water (or nothing is there).
  if (d > 0.0) {
    float3 P = view_pos(p, d);
    t = length(P);
    float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
    // The far water surface seen from below is geometry at the water height (s768): it counts as the
    // surface, not as something under the water.
    // Margin: the engine's surface mesh moves by up to the local wave amplitude; its troughs counted as
    // submerged objects, relit dark: flat dark lenses drifting over the surface (s834-s837, they stayed
    // with UnderwaterSurface=0).
    above = Pw.z > H - 4.0 - p_uw4.w;
    PR(2, float4(Pw, H - Pw.z));
    PR(3, float4(above ? 1 : 0, is_actor(p) ? 1 : 0, is_object(p) ? 1 : 0, depth_mark(p)));
    if (!above) {
      // Relit by the light reaching its depth. Under water the engine keeps its ambient at 255 but
      // lights vertices at ~0.6 (dump 2026-11-19: terrain batches rgb 146-165), so albedo ~ lit / 0.6.
      float zo = H - Pw.z;
      // Characters: the engine lights them at ~0.78 above water (vertex light log 2026-11-19, means
      // 195-212) and scales a submerged object's light by max(1 - 0.004 x depth, 0.1) (0x4da7b0,
      // constants 0x748ea0/a8/ac): the Avatar went black below ~200 units. Undo that per pixel.
      // Static objects (OBJECT mark) take the same depth factor (0x4d7360: per object, or per vertex for
      // large ones); terrain does not (its light stays ~0.6 under water).
      float lit_k = is_actor(p) ? 0.78 * max(1.0 - 0.004 * max(zo, 0.0), 0.1)
                  : is_object(p) ? 0.62 * max(1.0 - 0.004 * max(zo, 0.0), 0.1) : 0.62;
      float3 albedo = saturate(h / (lit_k * max(p_uw4.xyz, 0.05)));
      float light = 1.0;
      // Caustics (phase 3): the sun refracted by the same rippled surface reaches this point from the
      // surface spot along the sun ray; where the ripples focus it (negative divergence) it is brighter.
      // Ray offset ~ (1 - 1/1.333) x slope x depth, so the intensity is 1 / (1 + 0.25 x depth x div).
      // Blurred out with depth; only on faces turned up.
      if (p_uw.z > 0 && p_uw2.w != 1.0 && p_uw2.w > 0.05) {
        // Phase 4: the sun refracted by the fine ripples (caustic tile, caus_at) reaches this point from
        // the surface spot up the refracted sun ray. Only the direct sun carries the pattern (the sky's
        // diffuse part stays even): ~60% of the light. Blurred by the pixel's footprint (no shimmering
        // far away) and by the sun's 0.5-degree disc with depth; fading out from 150 to 400 deep
        // (the approved 2026-11-19 caustics faded from 120 to 320).
        float3 sr = uw_sun_dir();
        float2 Ps = Pw.xy + sr.xy / sr.z * zo;
        float fpb = t * p_screen.y / p_proj.y;
        float I = caus_at(Ps, zo, log2(max(max(fpb, 0.0093 * zo), 1.0)));
        float dr = view_depth(p + int2(2, 0)), dd = view_depth(p + int2(0, 2));
        float up = 0.0;
        if (dr > 0.0 && dd > 0.0) {
          float3 N = normalize(cross(view_pos(p + int2(2, 0), dr) - P, view_pos(p + int2(0, 2), dd) - P));
          if (dot(N, P) > 0) N = -N;
          up = saturate(dot(p_inv2.xyz, N));
        }
        light = lerp(1.0, I, 0.6 * saturate(p_uw.z) * up * (1.0 - saturate((zo - 150.0) / 250.0)) * p_uw3.x);
      }
      // Objects take the light the game gives the world outside (its flat ambient, p_uw4: white by day,
      // blue at night, grey in storms; clear noon = the approved 0.95), absorbed over their depth.
      h = albedo * (0.95 * 0.85 * p_uw4.xyz) * exp(-kd * zo) * light;
      PR(4, float4(albedo, lit_k));
      PR(5, float4(h, light));
    }
  }
  float tw = rz > 1e-3 ? zc / rz : 1e6;  // Run up to the surface.
  // Everything counted as above (the far surface plane lies up to 4 units under H) goes through the
  // surface shading: with t >= tw required, the plane's own pixels kept the game's yellowish water
  // texture as a band (user 2026-11-19).
  // [Post] UnderwaterSurface (isolation of the dark shapes on the surface from below, s834-s836):
  // 0 = no surface (open water), 1 = Snell's window and Fresnel only, 2 = also what stands above.
  if (above && p_uw3.w == 0) t = 1e6, h = 0;
  bool exits = above && rz > 1e-3 && p_uw3.w > 0;
  float tm = exits ? tw : t;
  float3 a = max(sig - kd * rz, sig * 0.2);
  float3 Lc = L0 * exp(-kd * zc);
  // Scattered toward the camera: a small share of the downwelling light (most scattering goes forward).
  float3 ins = alb * sig * Lc * (1.0 - exp(-a * tm)) / a;
  if (p_uw.w > 0) {
    // Sun shafts (ps_uw_shafts): the sun light scattered toward the eye, forward-peaked (Henyey-
    // Greenstein, g 0.5, 1 = isotropic) around the refracted sun, times the mean beam light along the
    // ray; short runs (near objects, looking up close under the surface) hold less of it.
    // Scaled by the water's own scattering share (alb): without it the shafts were ~0.23 x phase of the
    // whole water body, +45% toward the low sun at dawn (s1060) and +20% at 09:07 (s1063).
    float2 suv = (float2(p) + 0.5) / (p_fx_size.xy * p_fx.x);
    float S = 4.0 * p_rays.SampleLevel(p_lin_smp, suv, 0);
    float mu = dot(rw, uw_sun_dir());
    float ph = 0.75 / pow(1.25 - mu, 1.5);
    ins += (0.1 * p_uw.w * p_uw3.x) * Lc * alb * (ph * S * (1.0 - exp(-tm / 150.0)));
  }
  float3 T = exp(-sig * tm);
  float3 beyond = h;
  if (exits) {
    // The surface seen from below (phase 2): where the ray meets it, the rippled normal (the same
    // ripples SSR reflects above the water) decides between leaving into the air (the sky, the sun,
    // or what stands above inside Snell's window) and total internal reflection (a mirror of the
    // water below, darker). Fresnel blends the two; near the window's edge the ripples flip pixels
    // between both: the shimmering ring of a real surface seen from below.
    float3 S = p_cam.xyz + rw * tw;
    float fp = tw * p_screen.y / p_proj.y / max(rz, 0.05);
    float var;
    float2 sl = ripple_slope_uw(S.xy, p_ssr2.w, fp, var);
    float3 n = normalize(float3(-sl, 1.0));  // Up-facing surface normal.
    // Total reflection shows the water below the surface: half its down-looking radiance there.
    float3 mirror = 0.5 * alb * sig * L0 / (sig + kd * abs(reflect(rw, -n).z) + 1e-5);
    // Reflectance as the expected value over the slopes the pixel does not resolve: the chance of total
    // reflection is a Gaussian CDF of the incidence past the critical angle (erf ~ tanh(1.2025 x)),
    // the rest takes the exact dielectric Fresnel (water -> air) below it. Per-pixel all-or-nothing
    // flips drew hard-edged blobs; 5 discrete taps drew contour bands (sim).
    const float thc = 0.84806;  // asin(1 / 1.333)
    float th = acos(saturate(dot(rw, n)));
    float P = 0.5 + 0.5 * tanh(1.2025 * (th - thc) / (sqrt(var) * 1.41421));
    float ci = cos(min(th, thc - 1e-3));
    float ct = sqrt(saturate(1.0 - 1.777 * (1.0 - ci * ci)));
    float rs = (1.333 * ci - ct) / (1.333 * ci + ct), rp = (ci - 1.333 * ct) / (ci + 1.333 * ct);
    float F = P + (1.0 - P) * saturate(0.5 * (rs * rs + rp * rp));
    // Leaving direction for the sky color; past the critical angle the grazing horizon.
    float3 tdir = refract(rw, -n, 1.333);
    if (dot(tdir, tdir) < 1e-4) tdir = normalize(float3(rw.xy, 1e-3));
    float3 air = Ls * lerp(float3(0.55, 0.68, 0.80), float3(0.30, 0.50, 0.85), saturate(tdir.z));
    // An overcast sky is an even grey: 0.28 x Ls is the measured storm sky itself (Ls = 0.95 x sky /
    // clear noon sky ~0.28).
    air = lerp(air, 0.28 * Ls, p_uw5.w);
    if (p_uw2.w != 1.0) air += Ls * p_wat2.y * (4.0 * pow(saturate(dot(tdir, p_uw2.yzw)), 120.0));
    // What stands above the water inside the window (not the surface plane itself).
    if (p_uw3.w >= 2 && d > 0.0 && t > tw + 8.0) air = lerp(air, h, 0.8);
    beyond = lerp(air, mirror, F);
    // No extra slope shading here: it took the dark total-reflection color to black on steep ripple
    // faces (the dark streaks, WaterRipples A/B s816 vs s822, 2026-11-29); the rippled normal already
    // moves each pixel between the window and the mirror.
  } else if (d <= 0.0) {
    beyond = 0;  // Open water to infinity: T is ~0 there anyway.
  }
  float3 res = beyond * T + ins;
  PR(6, float4(T, tm));
  PR(7, float4(ins, exits ? 1 : 0));
  PR(8, float4(beyond, t));
  PR(9, float4(res, tw));
  // Air bubbles (UnderwaterBubbles): spheres hit by the view ray in front of the scene. Air in water
  // reflects most light at grazing angles (total internal reflection on the far side), so a bubble
  // reads as a bright silvery rim with a highlight from the surface light above, little in its middle.
  // Coverage is smoothed over one pixel; lit by the light at the bubble's depth, faded by the water
  // toward the camera.
  [loop] for (int i = 0; i < (int)p_bubble_info.x; ++i) {
    float4 b = p_bubble[i];
    float3 oc = b.xyz - p_cam.xyz;
    float tb = dot(oc, rw);
    if (tb <= 1.0 || tb >= t) continue;
    float miss = length(oc - rw * tb);
    float px = tb * p_screen.y / p_proj.y;
    float cov = saturate((b.w - miss) / max(px, 1e-3) + 0.5);
    if (cov <= 0.0) continue;
    float s = saturate(miss / b.w);
    float3 n = normalize(rw * -sqrt(saturate(1.0 - s * s)) + (rw * tb - oc) / max(b.w, 1e-3));
    float rim = pow(s, 3.0);
    float spec = pow(saturate(dot(reflect(rw, n), float3(0, 0, 1))), 24.0);
    float3 Lb = L0 * exp(-kd * max(H - b.z, 0.0));
    float3 col = Lb * (0.25 + 1.2 * rim + 2.0 * spec) * p_bubble_info.y;
    float a = cov * (0.35 + 0.6 * rim);
    float3 Tb = exp(-sig * tb);
    res = lerp(res, res * (1.0 - 0.5 * Tb) + col * Tb, a);
  }
  return res;
}

// Tone curve in linear light: identity up to the knee k, then an exponential shoulder toward 1 (C1 at
// k). Its inverse expands the 8-bit scene into a range where added light (bloom, rays) has headroom,
// and T(T^-1(x)) = x keeps the game's own image unchanged wherever nothing is added.
float3 tone(float3 x, float k) {
  return x <= k ? x : k + (1.0 - k) * (1.0 - exp(-(x - k) / (1.0 - k)));
}
float3 tone_inv(float3 y, float k) {
  y = min(y, 0.995);  // T^-1(1) is infinite.
  return y <= k ? y : k - (1.0 - k) * log(1.0 - (y - k) / (1.0 - k));
}

// Composite: the scene (multisample-resolved) plus bounce light, darkened by the occlusion, plus
// god rays and bloom.
)hlsl" R"hlsl(
// Fraction of sunlight the scene takes from this pixel (0 = lit): cast shadow from the cascades and
// the shade of faces turned from the sun. The receiver is moved off its surface along the
// depth-derived normal by a texel so it does not shadow itself (acne).
static const float2 kShadowTaps[12] = {
  float2(-0.326, -0.406), float2(-0.840, -0.074), float2(-0.696, 0.457), float2(-0.203, 0.621),
  float2(0.962, -0.195), float2(0.473, -0.480), float2(0.519, 0.767), float2(0.185, -0.893),
  float2(0.507, 0.064), float2(0.896, 0.412), float2(-0.322, -0.933), float2(-0.792, -0.598)};


// Contact shadow at a target pixel: like ao_at, the nearest AO texels weighted by depth agreement.
float contact_at(int2 p) {
  if (p_ao3.z == 0.0) return 0.0;
  float d = view_depth(p);
  if (d <= 0.0) return 0.0;
  if (p_ao2.x <= 1.0) return p_contact.Load(int3(p, 0));
  float2 c = (float2(p) + 0.5) / p_ao2.x - 0.5;
  int2 q = int2(floor(c));
  float2 f = c - q;
  float sum = 0.0, wsum = 0.0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 o = int2(k & 1, k >> 1);
    float dq = ao_depth(q + o);
    float wb = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) + 1e-3;
    float w = dq > 0.0 ? wb * saturate(1.0 - abs(dq - d) / (0.02 * d)) : 0.0;
    sum += p_contact.Load(int3(q + o, 0)) * w;
    wsum += w;
  }
  return wsum > 0.0 ? sum / wsum : 0.0;
}

// Surface normal from the depth buffer, for the shadow lookup's normal offset and back-face bias.
float3 local_normal(int2 p, float d, float3 P) {
  float3 ax[2];
  // 2 output pixels: at InternalScale 2 a 2-pixel step is within the Voodoo W depth quantization and the
  // facing shade turned into a 1-pixel checker inside shadows (user s530/s531, 2026-11-15).
  int step = 2 * max((int)p_fx3.y, 1);
  [unroll] for (int k = 0; k < 2; ++k) {
    int2 o = k == 0 ? int2(step, 0) : int2(0, step);
    float da = view_depth(p + o), db = view_depth(p - o);
    // The side with the smaller depth jump (not across a silhouette).
    bool a_ok = da > 0.0 && (db <= 0.0 || abs(da - d) <= abs(db - d));
    ax[k] = a_ok ? view_pos(p + o, da) - P : (db > 0.0 ? P - view_pos(p - o, db) : 0);
  }
  float3 N = cross(ax[0], ax[1]);
  return dot(N, N) < 1e-12 ? 0 : normalize(N);
}
float3 shade_normal(int2 p, float d, float3 P) {
  // Per axis from the side with the smaller depth jump: forward-only differences crossed the step at
  // the swamp water's polygon edges (user s446, debug view 4 s453, 2026-11-15).
  float3 N = local_normal(p, d, P);
  if (all(N == 0)) return float3(0, 0, 1);
  return dot(N, P) > 0 ? -N : N;
}

)hlsl" R"hlsl(
// Light-space lookup of P for a filter of rt texels in cascade ci: xy shadow-map uv, z light depth,
// w the depth bias including the receiver slope term.
float4 cascade_lookup(int ci, float3 P, float3 off, float bias, float tanv, float rt) {
  float4 cs = p_casc[ci];
  // Normal offset of 1.5 texels plus the filter radius: the outer taps of a wide filter compared the
  // surface against its own depth a few texels away and striped flat ground with 1-pixel diagonal
  // acne once ShadowSoftness 3 met a 2048 map (user s530, 2026-11-15).
  float4 Q = float4(P + off * (cs.w * (1.5 + rt)), 1.0);
  float3 l = float3(dot(p_sh0, Q), dot(p_sh1, Q), dot(p_sh2, Q));
  float2 c = (l.xy - cs.xy) * cs.z;
  // Receiver slope bias: across the filter's radius a surface tilted from the sun changes light depth
  // by (radius x tan); without it tree trunks, walls and big rocks kept the striped acne the normal
  // offset removed from flat ground (user 2026-11-15). Light depth spans 2 x 8000 units.
  bias += cs.w * (1.0 + rt) * min(tanv, 6.0) / 16000.0;
  return float4(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5, l.z, bias);
}

// Fade with the gap between the casters and the receiver along the sun ray ([Post] ShadowFadeStart/
// End): birds over the lake and the low morning sun threw loose black blots onto the water (user
// s728-s731, 2026-11-19); what stands on the ground keeps its shadow.
float gap_fade(float gap) { return p_sky2.y > 0.0 ? 1.0 - smoothstep(p_sky2.x, p_sky2.y, gap) : 1.0; }

float pcf12(int ci, float2 suv, float ref, float rt) {
  float r = p_sh.y * rt, lit = 0.0;
  [unroll] for (int k = 0; k < 12; ++k)
    lit += p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + kShadowTaps[k] * r, ci), ref);
  return 1.0 - lit / 12.0;
}

// Occlusion (0 lit .. 1 shadowed) of P in cascade ci; occluders closer than bias (light depth) toward
// the sun are ignored. tanv: tangent of the angle between the surface and the sun direction.
float cascade_cast(int ci, float3 P, float3 off, float bias, float tanv) {
  float4 cs = p_casc[ci];
  if (p_pcss.x <= 0.0) {
    // Fixed filter ([Post] ShadowSunAngle 0): the same blur in world units in every cascade (the near
    // cascade's ShadowSoftness texels), at least 0.75 texel.
    float rt = max(p_sh.w * p_casc[0].w / cs.w, 0.75);
    float4 L = cascade_lookup(ci, P, off, bias, tanv, rt);
    if (L.z >= 1.0) return 0.0;
    float ref = L.z - L.w, bsum = 0.0, bn = 0.0;
    uint sw, shh, sn;
    p_shadow_map.GetDimensions(sw, shh, sn);
    [unroll] for (int k = 0; k < 12; ++k) {
      float bd = p_shadow_map.Load(int4(int2((L.xy + kShadowTaps[k] * p_sh.y * rt) * float2(sw, shh)), ci, 0));
      if (bd < ref) bsum += bd, bn += 1.0;
    }
    float sh = pcf12(ci, L.xy, ref, rt);
    return bn > 0.0 ? sh * gap_fade(L.z - bsum / bn) : sh;
  }
  // Contact-hardening (PCSS, Fernando 2005) for the sun as a disc of angular diameter ShadowSunAngle:
  // the penumbra half-width on the receiver is gap x tan(angle / 2), gap = receiver minus mean occluder
  // light depth. Blocker search over the widest penumbra a counted caster can throw (gap up to
  // ShadowFadeEnd), 16 Gathers on a fixed Vogel spiral (no per-pixel noise: no crawl under TAA).
  float rmin = max(p_pcss.z * p_casc[0].w / cs.w, 0.75);
  float rs = max(p_pcss.y * p_pcss.x / cs.w, rmin);
  float4 L = cascade_lookup(ci, P, off, bias, tanv, rs);
  if (L.z >= 1.0) return 0.0;
  float ref = L.z - L.w, bsum = 0.0, bn = 0.0;
  [unroll] for (int k = 0; k < 16; ++k) {
    float a = k * 2.39996323, rr = sqrt((k + 0.5) / 16.0);
    float4 g = p_shadow_map.GatherRed(p_lin_smp, float3(L.xy + float2(cos(a), sin(a)) * (rr * rs * p_sh.y), ci));
    float4 hit = g < ref;
    bsum += dot(g, hit), bn += dot(hit, 1.0);
  }
  if (bn == 0.0) return 0.0;
  float gap = max(L.z - bsum / bn, 0.0);
  float rf = clamp(gap * 16000.0 * p_pcss.x / cs.w, rmin, rs);
  float4 F = cascade_lookup(ci, P, off, bias, tanv, rf);
  return pcf12(ci, F.xy, F.z - F.w, rf) * gap_fade(gap);
}

// Faces turned from the sun read the map with the lookup pushed toward the sun and their nearest 30
// units of occluders ignored (light depth spans 2 x 8000 units, Renderer::kShadowDepthRange), so their
// own surface does not shadow them while buildings and trees do.
static const float kBackFaceBias = 30.0 / 16000.0;

// The game's point lights (torches, candles, braziers, spells; lights.cpp collects them from the
// lighting object's list each frame), evaluated per pixel with u9.exe's own vertex formula (0x4d8e70,
// RE_NOTES "Point-light model"): t = 1.5 (R - d) / (R - near), squared above 1.5 (cap), times the
// wrapped N.L, at most 1 per light.
cbuffer Lights : register(b9) {
  float4 l_info;     // x: count, y: near (0x78a984), z: t^2 cap (0x78a980), w: strength
  float4 l_pos[48];  // xyz: world position, w: range
  float4 l_col[48];  // rgb: color 0..1, w: wrap
};
// Light reaching Pw.
float3 point_lights(float3 Pw, float3 Nw) {
  float3 sum = 0;
  uint n = (uint)l_info.x;
  for (uint i = 0; i < n; ++i) {
    float3 v = l_pos[i].xyz - Pw;
    float d = length(v);
    float R = l_pos[i].w;
    if (d >= R) continue;
    float wv = l_col[i].w;
    float wrap = (dot(Nw, v / max(d, 1e-3)) + wv) / (wv + 1.0);
    if (wrap <= 0.0) continue;
    float t = max(1.5 * (R - d) / max(R - l_info.y, 1.0), 0.0);
    if (t > 1.5) t = min(t * t, l_info.z);
    // The engine's min(1, wrap t) saturates over a wide radius and then falls off: smoothed by its
    // vertices in the game, per pixel it drew a hard-edged disc on walls (shop candle, user s511/s512,
    // 2026-11-15). Same strength near the flame, soft roll-off instead of the plateau edge.
    float3 li = (1.0 - exp(-1.5 * wrap * t)) * l_col[i].rgb;
    sum += li;
  }
  return sum;
}

// Darkening by the sun (0..1): sunlight reaching a surface is (1 - cast) x (1 - facing loss), so a
// surface in a cast shadow stays fully shaded whatever its facing. The earlier cast x facing + facing
// loss made faces turned away inside a building's shadow half as dark as their surroundings (light
// patches around the boots and on terrain bumps, s410/s415, effects review 2026-11-14).
// bed: the shadow on the bed under deferred water (WaterLook 2) at camera depth d: the surface is
// transparent there, so the shadow falls on the bed and is absorbed with it (user 2026-11-19: the
// Avatar's shadow lay on top of the new water).
float sun_shadow_core(int2 p, float d, bool bed, out float3 dbg) {
  dbg = 0;
  // Water takes cast shadows (ShadowOnWater): skipping it cut tree shadows along the straight polygon
  // edges of the swamp's semi-solid water sheets (user s468/s470, 2026-11-15).
  bool water = is_water(p) || bed;
  if (d <= 0.0 || is_no_fx(p) || (water && p_gi2.w == 0)) return 0.0;
  // InteriorShadow: indoors, the interior's own surfaces are fully in the building's shadow: missing
  // roof casters let brief sun patches onto the church's upper walls and altar (s480 vs s481, 3 s
  // apart); this also drops the sun through doors and windows (user 2026-11-15: correct).
  if (p_info.y != 0 && is_interior(p)) {  // p_info.y: indoors with InteriorShadow on.
    dbg = float3(1, 0, 0);
    return 1.0;
  }
  if (d >= p_sh_dir.w) return 0.0;
  float3 P = view_pos(p, d);
  float3 N = shade_normal(p, d, P);
  if (bed) N = p_inv2.xyz;  // The bed's own normal is hidden behind the water's depth: take world up.
  float facing = saturate(dot(N, p_sh_dir.xyz) * 4.0);
  // Characters (actor mark, only drawn with ActorSelfShadow > 0): no facing shade. Their normals come
  // from the depth buffer, one flat normal per low-poly face, so the body showed its polygons as
  // separately shaded triangles (user s430, 2026-11-14); cast shadows from others still apply.
  if (is_actor(p) || water) facing = 1.0;  // Water is flat and lit by the game as a whole.
  dbg.b = facing;
  float dist_fade = 1.0 - smoothstep(p_sh.z, p_sh_dir.w, d);
  float cast = 0.0;
  if (dist_fade > 0.0) {
    // Finest cascade whose square holds the pixel (with a margin for the filter and normal offset).
    float2 lw = float2(dot(p_sh0, float4(P, 1.0)), dot(p_sh1, float4(P, 1.0)));
    int ci = -1;
    float edge = 0.0;
    [unroll] for (int i = 2; i >= 0; --i) {
      float2 c = (lw - p_casc[i].xy) * p_casc[i].z;
      float e = max(abs(c.x), abs(c.y));
      if (e < 0.95) ci = i, edge = e;
    }
    if (ci >= 0) {
      bool back = facing <= 0.0;
      float3 off = back ? p_sh_dir.xyz : N;
      // On characters the low-poly body shading itself through a 2048 map read as blotches (user
      // 2026-11-14, "o self shadow"): their nearest p_fx2.w of occluders (their own body) is ignored.
      float bias = max(is_actor(p) ? p_fx2.w : 0.0, back ? kBackFaceBias : 0.0);
      float ndl = abs(dot(N, p_sh_dir.xyz));
      cast = cascade_cast(ci, P, off, bias, sqrt(saturate(1.0 - ndl * ndl)) / max(ndl, 0.15));
      // The outer cascade fades out toward its edge instead of ending in a line.
      if (ci == 2) cast *= saturate((0.95 - edge) / 0.15);
      cast = max(cast, contact_at(p));
      dbg.g = (ci + 1) / 3.0;
    }
    cast *= dist_fade;
  }
  dbg.r = cast;
  return cast;
}

float sun_shadow(int2 p, out float3 dbg) { return sun_shadow_core(p, view_depth(p), false, dbg); }
float sun_shadow_d(int2 p, float d, bool bed, out float3 dbg) { return sun_shadow_core(p, d, bed, dbg); }

)hlsl" R"hlsl(
// Darkening the shadows apply at p (c' = c (1 - kk) before fog), from the sun/interior term k, with the
// game's point lights giving back what they light (lit: their light at p, for debug view 6).
float3 shadow_kk(int2 p, float k, out float3 lit) {
  lit = 0;
  float3 kk = k;
  if ((k > 0.001 || p_info.w == 6) && l_info.x > 0) {
    float ld = view_depth(p);
    if (ld > 0.0) {
      float3 P = view_pos(p, ld);
      float3 N = local_normal(p, ld, P);
      if (dot(N, P) > 0) N = -N;
      float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
      float3 Nw = all(N == 0) ? float3(0, 0, 1) : float3(dot(p_inv0.xyz, N), dot(p_inv1.xyz, N), dot(p_inv2.xyz, N));
      lit = saturate(point_lights(Pw, normalize(Nw)) * l_info.w);
      // Inside our shadows the lights give back what was removed.
      kk = k * (1.0 - lit);
    }
  }
  return kk;
}

)hlsl" R"hlsl(
// Bloom: bright parts of the scene at 1/p_fx.x (multisample 0, 2x2 taps per texel), blurred at two
// sizes and added in the composite. Measured on the shaded image: the raw scene is near white indoors
// by day (daylight ambient), so the dark rooms bloomed their wall texture into a cloudy veil over
// everything, the Avatar included (user s629, 2026-11-16); the texel's center gets the composite's
// shadow, fx and fog terms.
float4 ps_bloom_bright(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 base = int2(pos.xy * p_fx.x);
  int o = max(int(p_fx.x * 0.25), 1);
  float3 c = 0;
  int2 q0 = base + int2(2 * o, 2 * o);
  if (p_fx.w != 0) {
    // Every pixel of the texel's block, Karis-weighted (1 / (1 + luma)): a lone very bright pixel
    // can no longer dominate the texel and blink as it crosses texels.
    int F = int(p_fx.x);
    int2 b0 = int2(pos.xy) * F;
    q0 = b0 + F / 2;
    float ws = 0.0;
    [loop] for (int y = 0; y < F; ++y)
      [loop] for (int x = 0; x < F; ++x) {
        int2 q = b0 + int2(x, y);
        if (is_no_fx_scene(q)) continue;  // The target cursor's color neither bounces nor blooms (also under water).
#ifdef POST_MS
        float3 s = p_scene.Load(q, 0).rgb;
#else
        float3 s = p_scene.Load(int3(q, 0)).rgb;
#endif
        float kw = 1.0 / (1.0 + dot(s, float3(0.299, 0.587, 0.114)));
        c += s * kw;
        ws += kw;
      }
    c /= max(ws, 1e-4);
  } else {
    [unroll] for (int k = 0; k < 4; ++k) {
      int2 q = base + int2((k & 1) ? 3 * o : o, (k >> 1) ? 3 * o : o);
      if (is_no_fx_scene(q)) continue;  // The target cursor's color neither bounces nor blooms (also under water).
#ifdef POST_MS
      c += p_scene.Load(q, 0).rgb;
#else
      c += p_scene.Load(int3(q, 0)).rgb;
#endif
    }
    c *= 0.25;
  }
  float3 dbg;
  float sh = p_sh.x > 0 ? sun_shadow(q0, dbg) : 0.0;
  float3 fx_add = 0;
  if (p_sky2.z != 0) {
    float4 fm = p_fx_mask.Load(int3(q0, 0));
    fx_add = min(fm.rgb, c);
    sh *= 1.0 - fm.a;
  }
  float3 lit;
  float3 kk = shadow_kk(q0, sh * p_sh.x, lit);
  float oow = oow_from_depth(depth_at(q0));
  float vis = oow > 0.0 ? 1.0 - fog_extended(oow, float2(q0) + 0.5) : 1.0;
  c = (c - fx_add) * (1.0 - kk * vis) + fx_add;
  float lum = dot(c, float3(0.299, 0.587, 0.114));
  float w = saturate((lum - p_fx.z) / max(1.0 - p_fx.z, 1e-3));
  return float4(c * w, 1);
}

)hlsl" R"hlsl(
// ---- Deferred near water shading ([Post] WaterLook 2; post.cpp, renderer.cpp target 3). The scene
// holds the bed and everything under the water, water_col_/water_depth_ the game's water layer. The
// light that crosses the water: the bed seen through the rippled surface (refraction, the ripples
// SSR reflects with), absorbed per channel along the real water path (red first, then green), with
// the game's own water color as the in-scattered deep color. A ripple-driven foam line was tried and
// removed: it whitened the game's water sheets lying over barely submerged paths and drew contour
// rings on shallow beaches (s743, s748). Reflection and sun glint come after, from the SSR/planar term (Fresnel).
// The far GPU water is deferred too, so the look is the same at every distance.
float wt_depth(float v) {
  float o = oow_from_depth(v);
  return (o > 0.0 && o < 2e-3) ? p_fog.y / o : 0.0;
}
float3 wt_lin(float3 c) { return pow(saturate(c), 2.2); }

// Shore helper at 1/p_fx.x (ps_shore, post.cpp): fraction of deferred water in the 3x3 around. The
// composite fades the water into its bed toward its screen edge, where steep banks met the water in a
// hard straight line (user s760, 2026-11-19). A wet band on the ground above the waterline was tried
// with it and removed (user: ugly).
Texture2D<float> p_shore : register(t40);
// Translucent draws in front of the deferred water (renderer over_water_draw), premultiplied.
#ifdef POST_MS
Texture2DMS<float4> p_over : register(t45);
float4 over_at(int2 p, uint n) {
  float4 s = 0;
  for (uint i = 0; i < n; ++i) s += p_over.Load(p, i);
  return s / n;
}
#else
Texture2D<float4> p_over : register(t45);
float4 over_at(int2 p, uint n) { return p_over.Load(int3(p, 0)); }
#endif
float ps_shore(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 f = int2(pos.xy);
  int s = int(p_fx.x);
  int2 m = int2(p_ao2.zw * p_ao2.x) - 1;
  float cov = 0.0;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      int2 q = clamp((f + int2(x, y)) * s + s / 2, 0, m);
      if (depth_water(q) > depth_scene(q)) cov += 1.0 / 9.0;
    }
  }
  return cov;
}

struct WaterPix {
  float2 off;    // Refraction offset in target pixels per unit of path (scaled by the thickness).
  float d;       // Camera depth of the surface at the pixel.
};
WaterPix water_pix(int2 p, float surf_v) {
  WaterPix w;
  w.d = wt_depth(surf_v);
  w.off = 0;
  if (w.d <= 0.0) return w;
  float3 P = view_pos(p, w.d), V = normalize(P);
  float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
  float fp = w.d * p_screen.y / p_proj.y / max(abs(dot(V, p_inv2.xyz)), 0.03);
  float2 sl = ripple_slope(Pw.xy, p_ssr2.w, fp);
  // World slope -> camera-space shift, projected: px per unit of path at the surface's depth.
  float3 sc = sl.x * p_inv0.xyz + sl.y * p_inv1.xyz;
  float focal = p_proj.y / p_screen.y;
  w.off = float2(sc.x, -sc.z) * (focal / w.d) * p_wat.y;
  return w;
}

// Shaded water over sample i of pixel p (wc: the game's water color and alpha there).
// presence: 0 where the water is only a thin film over the bed, 1 from p_wat.w units of path on. The
// game's water sheets reach over barely submerged ground and end in straight polygon edges; without
// this the reflection drew them as grey sheets with polygonal borders (user s751).
float3 water_shade(int2 p, uint i, WaterPix w, float surf_v, float4 wc, float3 bed_here, float bed_v_here, float bed_k,
                   float bed_ao, float edge, out float presence) {
  float3 game = lerp(bed_here, wc.rgb, wc.a);
  presence = 1.0;
  if (w.d <= 0.0) return game;
  float db = wt_depth(bed_v_here);
  float path0 = db > 0.0 ? max(db - w.d, 0.0) / max(normalize(view_pos(p, 1.0)).y, 0.05) : 4000.0;
  // Refracted lookup; it must still land under the water, else the unrefracted bed. The shift grows
  // with the depth of what is seen there: scaled by this pixel's (deep) bed alone, the far shift
  // next to a wading Avatar landed on his submerged legs and drew ghost copies of them (s757). So a
  // second lookup with the shift scaled by the shallower of both paths.
  float rayk = 1.0 / max(normalize(view_pos(p, 1.0)).y, 0.05);
  int2 qmax = int2(p_ao2.zw * p_ao2.x) - 1;
  float3 bed = bed_here;
  float bv = bed_v_here;
  float len = min(path0, p_wat.z);
  [unroll] for (int it = 0; it < 2; ++it) {
    int2 q = clamp(int2(float2(p) + 0.5 + w.off * len), 0, qmax);
#ifdef POST_MS
    float qs = p_depth.Load(q, i), qw = p_water_depth.Load(q, i);
    float3 qc = p_scene.Load(q, i).rgb;
    if (p_sky2.w >= 2 && !is_no_fx_v(qs)) qs = p_world_depth.Load(q, i);
#else
    float qs = p_depth.Load(int3(q, 0)), qw = p_water_depth.Load(int3(q, 0));
    float3 qc = p_scene.Load(int3(q, 0)).rgb;
    if (p_sky2.w >= 2 && !is_no_fx_v(qs)) qs = p_world_depth.Load(int3(q, 0));
#endif
    if (qw <= qs || is_no_fx_v(qs)) break;  // Above the water there (or the star): keep the last lookup.
    float dq = wt_depth(qs);
    float pq = dq > 0.0 ? max(dq - w.d, 0.0) * rayk : 4000.0;
    bed = qc, bv = qs;
    if (pq >= len) break;  // As deep as assumed: this lookup stands.
    len = min(pq, p_wat.z);
  }
  db = wt_depth(bv);
  float path = db > 0.0 ? max(db - w.d, 0.0) / max(normalize(view_pos(p, 1.0)).y, 0.05) : 4000.0;
  // Absorption per world unit (one unit ~ 1.2 cm): coastal water, scaled by WaterClarity.
  float3 sigma = float3(0.0072, 0.0016, 0.0013) * p_wat.x;
  float3 T = exp(-sigma * path);
  // The water body: the game's water texture lit by its own flat ambient (water pass 0x560680: mode
  // 0x31 corner color (L / dist + ambient) x 0.5, mode 0x16 the ambient), which is bluish at dawn
  // (47,72,145) while the sky is amber: the water stayed blue-green under a pink sky (user s874-s876).
  // That light is swapped for the sky's (p_uw5 = 0.95 x sky / clear noon sky, sky_table.h); at clear
  // noon both are 1 and the approved look stays.
  float3 deep = wt_lin(wc.rgb) * 0.85 * (p_uw5.xyz / 0.95) / max(p_uw4.xyz, 0.05);
  float3 col = wt_lin(bed * bed_ao) * (1.0 - bed_k) * T + deep * (1.0 - T);
  // No fade into the game's blend: its alpha grows with distance (opaque at ~1270 units), and blending
  // toward it brought back the old near-opaque sheets with their polygon edges (s751, s752); the far
  // GPU water is deferred too.
  // Toward the water's screen edge (ShoreSoft) the plain bed shows through, continuing the bank.
  float3 plain = wt_lin(bed_here * bed_ao) * (1.0 - bed_k);
  // The waves show only through what physically carries them: the bed seen through the rippled
  // surface (refraction above), the Fresnel reflection and the sun's specular (ps_ssr). The former
  // slope shading (darker toward the camera, sun-lit sides, a highlight, pale ring crests) was not
  // energy conserving and drew white blobs and stripes around swimmers (user 2026-11-29, s817).
  col = lerp(plain, col, edge);
  presence = smoothstep(0.0, p_wat.w, path0) * edge;
  return pow(col, 1.0 / 2.2);
}
)hlsl" R"hlsl(
float4 ps_post_fog(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  // The scene is already fogged per fragment (ps_main): occlusion and bounce only on what the fog
  // leaves visible, or the far edge stops dissolving into the sky.
  float oow = oow_from_depth(depth_at(p));
  float vis = oow > 0.0 ? 1.0 - fog_extended(oow, pos.xy) : 1.0;
  float ao = p_info.z != 0 ? lerp(1.0, ao_at(p), p_ao.y * vis) : 1.0;
  if (p_info.w == 1) return float4(ao.xxx, 1);
  if (p_info.w == 3) {  // Debug: camera-space normals of what is in the depth buffer.
    if (is_water(p)) return float4(1, 1, 1, 1);
    float d = view_depth(p), dr = view_depth(p + int2(2, 0)), dd = view_depth(p + int2(0, 2));
    if (d <= 0.0 || dr <= 0.0 || dd <= 0.0) return float4(0, 0, 0, 1);
    float3 P = view_pos(p, d);
    float3 N = normalize(cross(view_pos(p + int2(2, 0), dr) - P, view_pos(p + int2(0, 2), dd) - P));
    if (dot(N, P) > 0) N = -N;
    return float4(N * 0.5 + 0.5, 1);
  }
  // Deferred water in front (sample 0): its sun shadow is taken on the bed and absorbed with it.
  float bed_v = depth_scene(p);
  bool wpx = p_fx3.w != 0 && p_fx3.z != 0 && depth_water(p) > bed_v;
  float3 sh_dbg;
  float sh = p_sh.x > 0 ? sun_shadow_d(p, wpx ? wt_depth(bed_v) : view_depth(p), wpx, sh_dbg) : 0.0;
  float bed_k = wpx ? sh * p_sh.x : 0.0;
  // Shore (ps_shore): water fraction around, for the soft edge.
  float wedge = 1.0;
  if (wpx && p_wat2.z != 0) wedge = smoothstep(0.3, 1.0, p_shore.SampleLevel(p_lin_smp, (pos.xy / p_fx.x) / p_fx_size.xy, 0));
#ifdef POST_MS
  uint w, h, n;
  p_scene.GetDimensions(w, h, n);
  float4 acc = 0;
  WaterPix wp;
  bool wp_done = false;
  float wpres = 0.0;  // Water presence summed over the samples (reflection weight).
  for (uint i = 0; i < n; ++i) {
    float4 s = p_scene.Load(p, i);
    // Deferred near water per sample (antialiased shore): the game's own blend, over the bed.
    if (p_fx3.z != 0) {
      float lv = p_depth.Load(p, i);
      if (p_sky2.w >= 2) {
        if (!is_no_fx_v(lv)) lv = p_world_depth.Load(p, i);
      } else if (p_sky2.w != 0 && oow_from_depth(lv) >= 2e-3) {
        lv = p_world_depth.Load(p, i);
      }
      float wv = p_water_depth.Load(p, i);
      if (wv > lv && !is_no_fx_v(lv)) {  // The target star under the water stays as drawn.
        float4 wc = p_water_col.Load(p, i);
        if (p_fx3.w != 0) {
          if (!wp_done) wp = water_pix(p, wv), wp_done = true;
          float pres;
          s.rgb = water_shade(p, i, wp, wv, wc, s.rgb, lv, bed_k, ao, wedge, pres);
          wpres += pres;
        } else {
          s.rgb = lerp(s.rgb, wc.rgb, wc.a);
        }
      }
    }
    acc += s;
  }
  float4 c = acc / n;
  wpres /= n;
#else
  float4 c = p_scene.Load(int3(p, 0));
  float wpres = 1.0;
  if (p_fx3.z != 0 && depth_water(p) > depth_scene(p) && !is_no_fx_scene(p)) {
    float4 wc = p_water_col.Load(int3(p, 0));
    float wv = depth_water(p);
    if (p_fx3.w != 0) c.rgb = water_shade(p, 0, water_pix(p, wv), wv, wc, c.rgb, depth_scene(p), bed_k, ao, wedge, wpres);
    else c.rgb = lerp(c.rgb, wc.rgb, wc.a);
  }
#endif
  // The target cursor as drawn: no occlusion, bounce, shadow or bloom on it; in the debug views it shows
  // as "no effect" instead of its own color (it read as part of the GI/shadow terms, s721).
  if (is_no_fx(p) || (wpx && is_no_fx_scene(p))) return p_info.w == 0 ? c : float4(0, 0, 0, 1);
  if (p_gi.x > 0) {
    float3 lit = saturate(c.rgb);
    float3 gi = gi_at(p);
    if (p_info.w == 2) return float4(saturate(gi * p_gi.x * vis), 1);
    // Not on the deferred water: a water surface has almost no diffuse reflection, and the half
    // resolution bounce with its history drew large soft white blobs on it around a swimmer (s827,
    // s828; they stayed with WaterRipples=0, and the dumps hold no game sprite there).
    if (wpx) gi = 0;
    if (p_wat2.x != 0) {
      // GiBlend=multiply: daylight is the game's flat ambient (RE_NOTES "Lighting"), so outdoors the
      // drawn color is close to the texture's albedo, and bounce light adds albedo x incoming light:
      // c = lit x (1 + bounce), in linear light. Dark stays dark (the screen blend below lifted dark
      // surfaces toward a guessed mid albedo: a washed, low-contrast image, user 2026-11-19).
      float3 l = pow(lit, 2.2);
      c.rgb = pow(saturate(l * (1.0 + pow(saturate(gi), 2.2) * (p_gi.x * vis))), 1.0 / 2.2);
    } else {
      // GiBlend=screen: the receiver's albedo guessed from its hue at a mid reflectance, half way to
      // its lit color, so shadowed surfaces still receive bounce light.
      float3 albedo = lerp(lit, lit / max(max(lit.r, max(lit.g, lit.b)), 1e-3) * 0.6, 0.5);
      float3 bounce = saturate(gi * albedo * p_gi.x * vis);
      c.rgb = 1.0 - (1.0 - lit) * (1.0 - bounce);
    }
  } else if (p_info.w == 2) {
    return float4(0, 0, 0, 1);
  }
)hlsl" R"hlsl(
  if (p_info.w == 4) return float4(p_sh.x > 0 ? sh_dbg : float3(0.2, 0, 0.2), 1);
  if (wpx) sh = 0.0;  // Already on the bed, under the water.
  if (p_info.w == 5) return float4(p_sh.x > 0 && p_ao3.z != 0 ? contact_at(p).xxx : float3(0.2, 0, 0.2), 1);
  // Translucent draws without depth (glows, fire, particles; fx mask) show the surface behind in the
  // depth buffer: neither its shadow nor its occlusion applies to them.
  // Additive effects (glows, the moongate's ground ring) are taken out before shadow and occlusion and
  // added back after, so only the surface under them is darkened; alpha-blended ones by coverage.
  // With one coverage value for both, shadows still crossed the glows (user s530, 2026-11-15).
  float3 fx_add = 0;
  if (p_sky2.z != 0) {
    float4 fm = p_fx_mask.Load(int3(p, 0));
    fx_add = min(fm.rgb, c.rgb);
    c.rgb -= fx_add;
    sh *= 1.0 - fm.a;
    ao = lerp(ao, 1.0, fm.a);
  }
  // The scene is already fogged (c = (1 - f) surface + f fog): only the surface part is shaded, so
  // c' = c (1 - k) + k f fog, with the frame's fog color (p_color).
  float k = sh * p_sh.x;
  // The game's point lights give back what the shadow took: their light is already in the vertex
  // colors (saturated under the daylight ambient, also indoors), so where a shadow darkens a surface
  // they restore it per pixel with their color and falloff instead of adding light twice. Indoors this
  // makes the candles and torches light their surroundings (user 2026-11-15).
  float3 lit;
  float3 kk = shadow_kk(p, k, lit);
  if (p_info.w == 6) return float4(lit, 1);  // Debug: point light reaching each pixel.
  c.rgb *= 1.0 - kk * vis;
  c.rgb *= wpx ? 1.0 : ao;  // Under deferred water the AO went onto the bed (water_shade).
  c.rgb += fx_add;
  float2 tuv = (pos.xy / p_fx.x) / p_fx_size.xy;
#ifdef POST_MS
  float4 ov = over_at(p, n);
#else
  float4 ov = over_at(p, 1);
#endif
  float4 refl = 0;
  if (p_ssr.x > 0 && is_water(p)) {
    refl = p_ssr_tex.SampleLevel(p_lin_smp, (pos.xy / p_ssr2.x) / p_ssr2.yz, 0);
    if (wpx) refl *= wpres;
  }
)hlsl" R"hlsl(
  if (p_info.w == 9) {
    // Debug: uw_apply's classes under water: red = counted as the surface / above the water (shaded as
    // the surface seen from below), green = submerged terrain, blue = submerged object or actor, black
    // = open water; brightness = depth below the water line (full at 0, dark at 300 and below).
    if (p_uw.x == 0) return float4(c.rgb * 0.3, 1);
    float d = view_depth(p);
    if (d <= 0.0) return float4(0, 0, 0, 1);
    float3 P = view_pos(p, d);
    float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
    float zo = p_uw2.x - Pw.z;
    float k = 1.0 - 0.8 * saturate(zo / 300.0);
    if (Pw.z > p_uw2.x - 4.0 - p_uw4.w) return float4(k, 0, 0, 1);
    return float4(0, is_actor(p) || is_object(p) ? 0 : k, is_actor(p) || is_object(p) ? k : 0, 1);
  }
  if (p_info.w == 8) {
    // Debug: the interaction sim on the deferred water: grey = flat, lighter / darker = slope along
    // world x, blue = raised water; dark red = sim off; the rest dimmed.
    float wv = depth_water(p);
    float wd = wt_depth(wv);
    if (p_fx3.z == 0 || wd <= 0.0 || wv <= depth_scene(p)) return float4(c.rgb * 0.3, 1);
    if (p_ring_info.x <= 0.0) return float4(0.4, 0, 0, 1);
    float3 P = view_pos(p, wd);
    float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
    float4 sw = sim_wave(Pw.xy, 0.0);
    return float4(saturate(0.5 + 2.0 * sw.x).xxx + float3(0, 0, saturate(sw.w * 0.1)), 1);
  }
  if (p_info.w == 7) {
    // Debug: on water the reflected color before Fresnel (red = no reflection term); elsewhere the
    // planar mirror target at half brightness (purple = no planar pass this frame).
    float2 suv = (pos.xy / p_ssr2.x) / p_ssr2.yz;
    if (is_water(p)) return refl.a > 0.002 ? float4(pow(saturate(refl.rgb / refl.a), 1.0 / 2.2), 1) : float4(0.5, 0, 0, 1);
    return p_planar.x > 0 ? float4(p_planar_col.SampleLevel(p_lin_smp, suv, 0).rgb * 0.5, 1) : float4(0.2, 0, 0.2, 1);
  }
  float3 add = 0;
  if (p_sun.z != 0) {
    // Over the sky itself the march only adds a halo around the sun (a white blob looking at it);
    // the shafts that read as rays are the ones over geometry between occluders.
    float over = (p_uw.x != 0 || view_depth(p) > 0.0) ? 1.0 : 0.35;
    float3 r = p_rays.SampleLevel(p_lin_smp, tuv, 0) * p_sun_col.rgb * p_sun.w * over;
    add += r;
  }
  if (p_fx.y > 0) {
    // Mode 1: the chain's sum of six levels / 6 is the mean blurred bright light; x 1.4 matches the
    // old pass's total weight (0.6 + 0.8), so the strength stays calibrated while the glow widens.
    if (p_fx.w != 0) add += p_bloom1.SampleLevel(p_lin_smp, tuv, 0).rgb * (1.4 / 6.0) * p_fx.y;
    else add += (p_bloom1.SampleLevel(p_lin_smp, tuv, 0).rgb * 0.6 + p_bloom2.SampleLevel(p_lin_smp, tuv, 0).rgb * 0.8) * p_fx.y;
  }
  if (p_tone.x != 0) {
    // 2.2 gamma: the game's colors as displayed. The 0.5 matches the screen blend's strength in the
    // midtones, so bloom and rays keep the calibrated look and only highlights change.
    float3 h = tone_inv(pow(saturate(c.rgb), 2.2), p_tone.z);
    h = (h * (1.0 - refl.a) + refl.rgb) * p_tone.y;
    // The layer through the same tone curve as the scene, or the split showed at the water line.
    // Alpha-blended parts unpremultiplied first; additive ones (alpha 0) added.
    if (ov.a > 1.0 / 255.0) h = h * (1.0 - ov.a) + tone_inv(pow(saturate(ov.rgb / ov.a), 2.2), p_tone.z) * p_tone.y * ov.a;
    else if (any(ov.rgb > 0.0)) h += tone_inv(pow(saturate(ov.rgb), 2.2), p_tone.z) * p_tone.y;
    // Under water the medium first: uw_apply treats h as a lit surface (divides by the game's light
    // and relights), so added light (bloom, rays) taken in with it was amplified ~3x and tinted by
    // whatever was bright on screen: the beach slope near the surface flipped colors as the camera
    // turned (user 2026-11-30).
    if (p_uw.x != 0) {
      int slot = uw_probe_slot(p);
      g_pr_on = slot >= 0;
      PR(15, float4(c.rgb, ao));
      h = uw_apply(h, p);
      if (slot >= 0) {
        [unroll] for (int i = 0; i < 16; ++i) p_probe_buf[slot * 16 + i] = g_pr[i];
      }
    }
    h += add * 0.5;
    c.rgb = pow(max(tone(h, p_tone.z), 0.0), 1.0 / 2.2);
  } else {
    c.rgb = lerp(c.rgb, pow(saturate(refl.rgb / max(refl.a, 1e-4)), 1.0 / 2.2), refl.a);
    c.rgb = ov.rgb + c.rgb * (1.0 - ov.a);
    // Screen blend: the 8-bit scene has no headroom, plain addition clipped sunlit sand and sky to white.
    if (p_uw.x != 0) c.rgb = pow(saturate(uw_apply(pow(saturate(c.rgb), 2.2), p)), 1.0 / 2.2);  // Medium first (above).
    c.rgb = 1.0 - (1.0 - saturate(c.rgb)) * (1.0 - saturate(add));
  }
  return c;
}

// Temporal anti-aliasing (taa.cpp). The scene is drawn with a sub-pixel viewport jitter that changes
// every frame; each pixel blends its new sample into the history reprojected from the previous frame's
// camera (depth + both camera matrices), the history clipped to the new 3x3 neighborhood so moving
// characters, water and disocclusions do not smear.
cbuffer Taa : register(b8) {
  float4 t_inv0, t_inv1, t_inv2;     // camera -> world rows (3x3), this frame
  float4 t_cam;                      // xyz: camera world position, w: 1 = both frames have a camera
  float4 t_prev0, t_prev1, t_prev2;  // world -> camera rows of the previous frame (w: translation)
  float4 t_proj;                     // this frame's projection (camera +8, +0xc, +0xa4, +0xa8)
  float4 t_pproj;                    // previous frame's projection
  float4 t_screen;                   // game px per target px (x, y), game height if lower-left origin, w: Voodoo depth
  float4 t_size;                     // target w, h, 1 / w, 1 / h
  float4 t_jit;                      // xy: this frame's jitter (target px), z: history weight, w: history valid
  float4 t_depth;                    // x: oow scale (far / 65535), y: XeGTAO history valid, z: its weight
};
Texture2D<float4> t_color : register(t26);
Texture2D<float4> t_hist : register(t27);

float taa_depth(int2 p) {
  float v = depth_at(p);
  if (v <= 0.0) return 0.0;
  float oow = v;
  if (t_screen.w != 0) {
    uint wf = (uint)round((1.0 - v) * 65536.0) - 1;
    if (wf >= 0xffff) return 0.0;
    uint e = wf >> 12;
    oow = ((1u << (31 - e)) | ((~wf & 0xfff) << (19 - e)) | (1u << (18 - e))) / 4294967296.0;
  }
  // Sky and the HUD plane (1/w ~ 0.01) count as infinitely far: reprojected by rotation only.
  return (oow > 0.0 && oow < 2e-3) ? t_depth.x / oow : 0.0;
}

// Unjittered target position u (px) at camera depth d (0 = direction only) -> its position in the
// previous frame (px); false when it was behind that camera.
bool taa_reproject_d(float2 u, float d, out float2 prev, out float prev_d) {
  float2 g = u * t_screen.xy;
  if (t_screen.z != 0) g.y = t_screen.z - g.y;
  float3 ray = float3((g.x - t_proj.z) / t_proj.x, 1.0, (t_proj.w - g.y) / t_proj.y);
  float3 w = float3(dot(t_inv0.xyz, ray), dot(t_inv1.xyz, ray), dot(t_inv2.xyz, ray));
  float3 q;
  if (d > 0.0) {
    float3 P = t_cam.xyz + w * d;
    q = float3(dot(t_prev0.xyz, P) + t_prev0.w, dot(t_prev1.xyz, P) + t_prev1.w, dot(t_prev2.xyz, P) + t_prev2.w);
  } else {
    q = float3(dot(t_prev0.xyz, w), dot(t_prev1.xyz, w), dot(t_prev2.xyz, w));
  }
  prev = u;
  prev_d = q.y;
  if (q.y <= 1e-3) return false;
  float2 gp = float2(t_pproj.x * q.x / q.y + t_pproj.z, t_pproj.w - t_pproj.y * q.z / q.y);
  if (t_screen.z != 0) gp.y = t_screen.z - gp.y;
  prev = gp / t_screen.xy;
  return true;
}
bool taa_reproject(float2 u, float d, out float2 prev) {
  float pd;
  return taa_reproject_d(u, d, prev, pd);
}

// XeGTAO temporal accumulation (xegtao.cpp, [Post] XeGtaoHistory). XeGTAO's noise cycles over 64
// frames, which the image TAA (~10-frame history, neighborhood clip) never fully averages: a static
// crawl in AO gradients (video std map 2026-11-18). The AO keeps a longer history of its own,
// reprojected like the TAA, dropped where the stored depth differs from the reprojected one and
// clamped to the current 3x3 AO range so moving contact shadows do not trail.
Texture2D<float2> p_xg_hist : register(t31);  // x: accumulated AO, y: camera depth (0 = none)
Texture2D<float> p_xg_raw : register(t32);    // ps_xegtao_depth output: -1 / camera depth
struct XgAccumOut {
  float ao : SV_Target0;
  float2 hist : SV_Target1;
};
XgAccumOut ps_xegtao_accum(float4 pos : SV_Position, float2 uv : TEXCOORD0) {
  int2 p = int2(pos.xy);
  float cur = p_xegtao.Load(int3(p, 0)) / 255.0;
  float d = -1.0 / p_xg_raw.Load(int3(p, 0));
  XgAccumOut o;
  o.ao = cur;
  o.hist = float2(cur, 0.0);
  if (!(d > 0.0 && d < 6e4)) return o;  // Sky / water / no-fx are stored at 1e6; float16 tops at 65504.
  o.hist.y = d;
  if (t_depth.y == 0 || t_cam.w == 0) return o;
  float2 un = pos.xy - t_jit.xy, prev;
  float pd;
  if (!taa_reproject_d(un, d, prev, pd)) return o;
  int2 hp = int2(floor(pos.xy - (un - prev)));
  if (any(hp < 0) || any(hp >= int2(t_size.xy))) return o;
  float2 h = p_xg_hist.Load(int3(hp, 0));
  if (abs(h.y - pd) > 0.03 * pd) return o;
  float lo = cur, hi = cur;
  int2 m = int2(t_size.xy) - 1;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      float v = p_xegtao.Load(int3(clamp(p + int2(x, y), 0, m), 0)) / 255.0;
      lo = min(lo, v);
      hi = max(hi, v);
    }
  }
  o.ao = lerp(cur, clamp(h.x, lo, hi), t_depth.z);
  o.hist.x = o.ao;
  return o;
}

// Bitmask GI temporal history (post.cpp, [Post] GiHistory = t_depth.w): half-resolution bounce
// reprojected like the TAA, dropped where the stored depth differs from the reprojected one (3%),
// clamped to the current 3x3 range so moving light does not trail. w = depth (0 = none).
Texture2D<float4> p_gib_raw : register(t33);
Texture2D<float4> p_gib_hist : register(t34);
float4 ps_gib_accum(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 h = int2(pos.xy);
  float3 cur = p_gib_raw.Load(int3(h, 0)).rgb;
  float d = abs(p_gb_nd.Load(int3(h, 0)).w);
  if (d <= 0.0) return float4(cur, 0);
  if (t_depth.w == 0 || t_cam.w == 0) return float4(cur, d);
  float2 full = pos.xy * 2.0;
  float2 un = full - t_jit.xy, prev;
  float pd;
  if (!taa_reproject_d(un, d, prev, pd)) return float4(cur, d);
  int2 hp = int2(floor((full - (un - prev)) * 0.5));
  int2 m = int2(t_size.xy * 0.5) - 1;
  if (any(hp < 0) || any(hp > m)) return float4(cur, d);
  float4 hist = p_gib_hist.Load(int3(hp, 0));
  if (abs(hist.w - pd) > 0.03 * pd) return float4(cur, d);
  float3 lo = cur, hi = cur;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      float3 v = p_gib_raw.Load(int3(clamp(h + int2(x, y), 0, m), 0)).rgb;
      lo = min(lo, v);
      hi = max(hi, v);
    }
  }
  return float4(lerp(cur, clamp(hist.rgb, lo, hi), t_depth.w), d);
}

float3 to_ycocg(float3 c) { return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * (c.r - c.b), 0.5 * c.g - 0.25 * (c.r + c.b)); }
float3 from_ycocg(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// History with a 5-tap Catmull-Rom filter: bilinear history would soften the image a little more
// every frame it is reprojected by a fraction of a pixel.
float3 taa_history(float2 uv) {
  float2 sp = uv * t_size.xy;
  float2 tc = floor(sp - 0.5) + 0.5;
  float2 f = sp - tc;
  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 t0 = (tc - 1.0) * t_size.zw, t3 = (tc + 2.0) * t_size.zw, t12 = (tc + w2 / w12) * t_size.zw;
  float3 r = t_hist.SampleLevel(p_lin_smp, float2(t12.x, t0.y), 0).rgb * (w12.x * w0.y) +
             t_hist.SampleLevel(p_lin_smp, float2(t0.x, t12.y), 0).rgb * (w0.x * w12.y) +
             t_hist.SampleLevel(p_lin_smp, t12, 0).rgb * (w12.x * w12.y) +
             t_hist.SampleLevel(p_lin_smp, float2(t3.x, t12.y), 0).rgb * (w3.x * w12.y) +
             t_hist.SampleLevel(p_lin_smp, float2(t12.x, t3.y), 0).rgb * (w12.x * w3.y);
  float ws = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
  return max(r / ws, 0.0);
}

float4 ps_taa(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  int2 hi = int2(t_size.xy) - 1;
  float3 cur = t_color.Load(int3(p, 0)).rgb;
  float3 m1 = 0, m2 = 0, mn = 1e9, mx = -1e9;
  // Current frame reconstructed at the unjittered pixel center: each neighbor's sample sits at its
  // own center minus the jitter, weighted by a Blackman-Harris approximation (Karis, "High Quality
  // Temporal Supersampling"). The raw jittered sample alone made the image wobble by the jitter. Width
  // 0.75 px (exp(-4.07 d^2)): Karis' 1 px (exp(-2.29 d^2)) removed more aliasing but blurred the image
  // (user 2026-11-19).
  float3 fsum = 0;
  float fw = 0;
  // Motion of the nearest surface in the 3x3: edges of foreground objects keep their own motion
  // instead of taking the background's (less flicker along silhouettes while turning).
  float best = 1e30;
  int2 bo = 0;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      int2 q = clamp(p + int2(x, y), 0, hi);
      float3 rgb = t_color.Load(int3(q, 0)).rgb;
      float2 dj = float2(x, y) - t_jit.xy;
      float wj = exp(-4.07 * dot(dj, dj));
      fsum += rgb * wj;
      fw += wj;
      float3 c = to_ycocg(rgb);
      m1 += c;
      m2 += c * c;
      mn = min(mn, c);
      mx = max(mx, c);
      float d = taa_depth(q);
      float k = d > 0.0 ? d : 1e29;
      if (k < best) best = k, bo = int2(x, y);
    }
  }
  float3 mu = m1 / 9.0, sigma = sqrt(max(m2 / 9.0 - mu * mu, 0.0));
  float3 lo = max(mn, mu - 1.25 * sigma), up = min(mx, mu + 1.25 * sigma);

  if (t_jit.w != 0) cur = fsum / fw;
  bool valid = t_jit.w != 0;
  float2 hp = pos.xy;
  float vel = 0.0;
  if (t_cam.w != 0) {
    float2 un = pos.xy + float2(bo) - t_jit.xy;  // Unjittered position of the chosen neighbor.
    float2 prev;
    valid = taa_reproject(un, best < 1e29 ? best : 0.0, prev) && valid;
    hp = pos.xy - (un - prev);
    vel = length(un - prev);
  }
  float2 huv = hp * t_size.zw;
  valid = valid && all(huv >= 0.0) && all(huv <= 1.0);
  if (!valid) return float4(cur, 1);

  float3 h = to_ycocg(taa_history(huv));
  float3 c0 = 0.5 * (lo + up), e = 0.5 * (up - lo) + 1e-4;
  float3 v = h - c0;
  float3 a = abs(v / e);
  float m = max(a.x, max(a.y, a.z));
  if (m > 1.0) h = c0 + v / m;
  h = from_ycocg(h);
  // Luminance-weighted blend: a lone bright sample (sparkle on water, a thin lit edge) cannot pump
  // the whole pixel for one frame.
  // History weight TaaHistory while still, up to 0.08 less from 3 pixels of motion per frame: more
  // accumulation on a still image, less trailing while turning.
  float hw = max(t_jit.z - 0.08 * saturate(vel / 3.0), 0.5);
  float wc = (1.0 - hw) / (1.0 + to_ycocg(cur).x), wh = hw / (1.0 + to_ycocg(h).x);
  return float4((cur * wc + h * wh) / (wc + wh), 1);
}
)hlsl" R"hlsl(
// Background blur behind an open book (journal, spellbook, readable books: all the journal class,
// journal_live.cpp): one golden-angle disk blur of the same radius over everything but the book, so
// the world and the gumps behind it (HUD, backpack: jdof_ui, premultiplied, at output size jdof2.xy x
// the scene, drawn when jdof2.z, put over the world first) read as one uniformly blurred layer. A
// depth-ramped radius left the near ground sharp next to a blurred HUD (user 2026-11-30, d3d11_971).
// The book (NO_FX mark in the live depth) stays sharp and is left out of the samples so its colors do
// not bleed into the background. jdof.x: radius in pixels, jdof.y: darkening.
cbuffer JournalDof : register(b10) {
  float4 jdof;
  float4 jdof2;
};
Texture2D<float4> jdof_ui : register(t41);
float4 jdof_bg_ui(int2 q) {
  return jdof2.z != 0 ? jdof_ui.Load(int3(int2(float2(q) * jdof2.xy), 0)) : float4(0, 0, 0, 0);
}
float3 jdof_color(int2 q) {
  float4 u = jdof_bg_ui(q);
  return p_src.Load(int3(q, 0)).rgb * (1.0 - u.a) + u.rgb;
}
bool jdof_book(int2 q) {
#ifdef POST_MS
  float v = p_depth.Load(q, 0);
#else
  float v = p_depth.Load(int3(q, 0));
#endif
  float s = (1.0 - v) * 65536.0;
  return v > 0.0 && s - round(s) >= 0.3125;
}
float4 ps_journal_dof(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  if (jdof_book(p)) return float4(p_src.Load(int3(p, 0)).rgb, 1);
  float3 c = jdof_color(p);
  float rad = jdof.x;
  if (rad < 0.5) return float4(c * (1.0 - jdof.y), 1);
  uint w, h;
  p_src.GetDimensions(w, h);
  int2 hi = int2(w, h) - 1;
  const int kTaps = 48;
  float3 sum = c;
  float wsum = 1.0;
  [loop] for (int i = 1; i < kTaps; ++i) {
    float r = rad * sqrt(float(i) / float(kTaps));
    float a = float(i) * 2.39996323;
    int2 q = clamp(p + int2(round(float2(cos(a), sin(a)) * r)), 0, hi);
    if (jdof_book(q)) continue;
    sum += jdof_color(q);
    wsum += 1.0;
  }
  return float4(sum / wsum * (1.0 - jdof.y), 1);
}
)hlsl";

// Present and LFB-write passes: full-screen triangle sampling one texture.
inline constexpr char kPresentSource[] = R"hlsl(
cbuffer Present : register(b0) {
  float4 present_params;  // x: 1/gamma, y: internal scale (scene texels per output pixel)
};
Texture2D scene : register(t0);
SamplerState linear_smp : register(s0);

float4 vs_present(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position {
  uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 ps_present(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 c = scene.Sample(linear_smp, uv).rgb;
  return float4(pow(max(c, 0), present_params.x), 1);
}

// SSAA resolve: box filter over the scale x scale scene texels under each output pixel.
float4 ps_downsample(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int s = int(present_params.y);
  int2 base = int2(pos.xy) * s;
  float3 c = 0;
  for (int y = 0; y < s; ++y)
    for (int x = 0; x < s; ++x) c += scene.Load(int3(base + int2(x, y), 0)).rgb;
  return float4(c / float(s * s), 1);
}

// RenderScale < 100: the smaller scene up to output size with a 9-tap Catmull-Rom (bicubic built from
// bilinear fetches; sharper than bilinear, no ringing worth clamping at these ratios).
float4 ps_upscale(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  uint w, h;
  scene.GetDimensions(w, h);
  float2 size = float2(w, h), inv = 1.0 / size;
  float2 p = uv * size - 0.5, t1 = floor(p) + 0.5, f = p - floor(p);
  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 t0 = (t1 - 1.0) * inv, t3 = (t1 + 2.0) * inv, t12 = (t1 + w2 / w12) * inv;
  float3 c = 0;
  c += scene.SampleLevel(linear_smp, float2(t0.x, t0.y), 0).rgb * w0.x * w0.y;
  c += scene.SampleLevel(linear_smp, float2(t12.x, t0.y), 0).rgb * w12.x * w0.y;
  c += scene.SampleLevel(linear_smp, float2(t3.x, t0.y), 0).rgb * w3.x * w0.y;
  c += scene.SampleLevel(linear_smp, float2(t0.x, t12.y), 0).rgb * w0.x * w12.y;
  c += scene.SampleLevel(linear_smp, float2(t12.x, t12.y), 0).rgb * w12.x * w12.y;
  c += scene.SampleLevel(linear_smp, float2(t3.x, t12.y), 0).rgb * w3.x * w12.y;
  c += scene.SampleLevel(linear_smp, float2(t0.x, t3.y), 0).rgb * w0.x * w3.y;
  c += scene.SampleLevel(linear_smp, float2(t12.x, t3.y), 0).rgb * w12.x * w3.y;
  c += scene.SampleLevel(linear_smp, float2(t3.x, t3.y), 0).rgb * w3.x * w3.y;
  return float4(saturate(c), 1);
}

float4 ps_copy(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  return scene.Load(int3(pos.xy, 0));
}

// Contrast-adaptive sharpening of the TAA result (after AMD FidelityFX CAS): a negative-lobe cross
// filter whose strength drops where the neighborhood is already near black or white, so edges do not
// ring and the jaggies TAA removed do not come back. present_params.z: 0..1.
float4 ps_sharpen(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  uint w, h;
  scene.GetDimensions(w, h);
  int2 hi = int2(w, h) - 1;
  float3 b = scene.Load(int3(clamp(p + int2(0, -1), 0, hi), 0)).rgb;
  float3 d = scene.Load(int3(clamp(p + int2(-1, 0), 0, hi), 0)).rgb;
  float3 e = scene.Load(int3(p, 0)).rgb;
  float3 f = scene.Load(int3(clamp(p + int2(1, 0), 0, hi), 0)).rgb;
  float3 g = scene.Load(int3(clamp(p + int2(0, 1), 0, hi), 0)).rgb;
  float3 mn = min(min(min(b, d), min(f, g)), e);
  float3 mx = max(max(max(b, d), max(f, g)), e);
  float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-4)));
  float3 wt = amp * (-1.0 / lerp(8.0, 5.0, present_params.z));
  return float4(saturate((wt * (b + d + f + g) + e) / (1.0 + 4.0 * wt)), 1);
}

// LFB read: one source texel per game pixel, floor((p + 0.5) * src / game) in exact integers, the
// texel the CPU readback picked; only the game-size result crosses to the CPU.
cbuffer LfbPick : register(b1) {
  int4 lfb_pick;  // xy: source size, zw: game size
};
float4 ps_lfb_pick(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  return scene.Load(int3((2 * p + 1) * lfb_pick.xy / (2 * lfb_pick.zw), 0));
}

// LFB writes: pixels whose alpha is 0 were not written by the game.
float4 ps_lfb(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float4 c = scene.Sample(linear_smp, uv);
  if (c.a < 0.5) discard;
  return float4(c.rgb, 1);
}
)hlsl";

}  // namespace u9r::glide
