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

PSIn vs_main(VSIn v) {
  PSIn o;
  o.pos = v.pos;
  o.color = v.color;
  o.st = v.st;
  o.oow = v.oow;
  o.fade = v.fade;
  o.slice = 0;
  return o;
}

static const uint INV_CC = 1, INV_AC = 2, INV_T0_RGB = 4, INV_T0_A = 8, INV_T1_RGB = 16, INV_T1_A = 32, CHROMA = 64,
                  VOODOO_W = 128, SHARP = 256, TEX_ARRAY = 512, WATER = 1024, NO_FX = 2048, ACTOR = 4096, TERRAIN = 8192,
                  INTERIOR = 16384;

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
// Sky dome tile id (renderer.cpp sky_id_draw): ps_main built with SKY_ID writes it where the tile shows.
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
#ifdef SKY_ID
  if (c.a < 0.25) discard;
  PSOut so;
  so.color = float4(sky_id.x, 0, 0, 1);
  so.depth = 0;
  return so;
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
  // Terrain mark (terrain cells, mesh_path.cpp): 1/8 of a step; its sun-facing shade continues past
  // the shadow range (objects fade by vertex alpha there, terrain does not).
  else if ((flags.x & (VOODOO_W | TERRAIN)) == (VOODOO_W | TERRAIN)) o.depth = max(o.depth - 0.125 / 65536.0, 0.0);
  // Interior mark (objects in an interior portal space, mesh_path.cpp): 3/16 of a step; indoors they
  // are in the building's shadow whatever the shadow map holds.
  else if ((flags.x & (VOODOO_W | INTERIOR)) == (VOODOO_W | INTERIOR)) o.depth = max(o.depth - 0.1875 / 65536.0, 0.0);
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
  if (!(t.flags & 1) && !(dot(t.n, eye) + t.d >= 0.01)) return o;
  float3 q[3];
  RCorner own = (RCorner)0;
  [unroll] for (uint i = 0; i < 3; ++i) {
    RCorner c = r_corners[tri * 3 + i];
    float3 p = float3(c.x, c.y, mir ? 2.0 * r_plane - c.z : c.z);
    q[i] = float3(dot(ins.m0.xyz, p) + ins.m0.w, dot(ins.m1.xyz, p) + ins.m1.w, dot(ins.m2.xyz, p) + ins.m2.w);
    if (i == j) own = c;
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
  float4 s_cut;             // cutouts: xy engine u/v -> texture uv, z alpha test reference (0..1); canopy: z density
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
cbuffer PointFace : register(b10) {
  float4 pf_light;  // xyz: world position, w: range (far plane)
  float4 pf_face;   // x: face 0..5 (+x, -x, +y, -y, +z, -z), y: near plane
};
void cube_basis(uint i, out float3 r, out float3 u, out float3 f) {
  if (i == 0) { f = float3(1, 0, 0);  u = float3(0, 1, 0);  r = float3(0, 0, -1); }
  else if (i == 1) { f = float3(-1, 0, 0); u = float3(0, 1, 0);  r = float3(0, 0, 1); }
  else if (i == 2) { f = float3(0, 1, 0);  u = float3(0, 0, -1); r = float3(1, 0, 0); }
  else if (i == 3) { f = float3(0, -1, 0); u = float3(0, 0, 1);  r = float3(1, 0, 0); }
  else if (i == 4) { f = float3(0, 0, 1);  u = float3(0, 1, 0);  r = float3(1, 0, 0); }
  else { f = float3(0, 0, -1); u = float3(0, 1, 0);  r = float3(-1, 0, 0); }
}
float4 vs_point_shadow(uint2 e : LIST) : SV_Position {
  uint tri = e.x >> 2;
  if (r_tris[tri].flags & 2) return float4(2, 2, 2, 1);
  RCorner c = r_corners[tri * 3 + (e.x & 3)];
  float3 q = float3(c.x, c.y, c.z) - pf_light.xyz;
  float3 r, u, f;
  cube_basis((uint)pf_face.x, r, u, f);
  float n = pf_face.y, fa = pf_light.w;  // pf_face.y: point_near(range), computed on the CPU.
  float z = dot(q, f);
  return float4(dot(q, r), dot(q, u), z * fa / (fa - n) - n * fa / (fa - n), z);
}

// Cutouts (alpha-tested leaf cards and the like): the same transform plus the texture coordinate,
// and the scene's alpha test on the texture alpha. The leaf textures are ARGB_1555 (1-bit alpha):
// filtered or from a small mip, the alpha averages to fractions that pass a near-zero reference
// everywhere and each card cast a solid square (user 2026-11-14), so the top mip is read unfiltered
// and cut at max(reference, 0.5), which is the scene's own test for 1-bit alpha.
struct SCutIn {
  float4 pos : SV_Position;
  float2 uv : TEXCOORD0;
  float3 w : TEXCOORD1;  // World position (canopy pattern).
  nointerpolation float4 plate : TEXCOORD2;  // Canopy: center and radius of the corner's plate.
};
SCutIn vs_shadow_cut(uint2 e : LIST) {
  SCutIn o;
  uint tri = e.x >> 2;
  RCorner c = r_corners[tri * 3 + (e.x & 3)];
  float4 p = float4(c.x, c.y, c.z, 1.0);
  o.pos = (r_tris[tri].flags & 2) ? float4(2, 2, 2, 1) : float4(dot(s_m0, p), dot(s_m1, p), dot(s_m2, p), 1.0);
  o.uv = float2(c.u, c.v) * s_cut.xy;
  o.w = p.xyz;
  // Tree crowns are groups of many small plates (one group spans the whole tree, RE_NOTES M11 census);
  // a plate is a quad made of two consecutive triangles sharing an edge. Its center and radius round
  // the canopy pattern per plate; a triangle without such a partner is its own plate.
  float3 q[6];
  [unroll] for (uint k = 0; k < 3; ++k) {
    RCorner a = r_corners[tri * 3 + k], b = r_corners[(tri ^ 1) * 3 + k];
    q[k] = float3(a.x, a.y, a.z);
    q[k + 3] = float3(b.x, b.y, b.z);
  }
  uint common = 0;
  [unroll] for (uint i = 0; i < 3; ++i)
    [unroll] for (uint j = 3; j < 6; ++j) common += all(abs(q[i] - q[j]) < 0.01) ? 1 : 0;
  uint n = common == 2 ? 6 : 3;
  float3 center = 0;
  for (uint m = 0; m < n; ++m) center += q[m];
  center /= n;
  float radius = 0;
  for (uint m2 = 0; m2 < n; ++m2) radius = max(radius, length(q[m2] - center));
  o.plate = float4(center, radius);
  return o;
}
Texture2D s_cut_tex : register(t0);
// Tree crowns are solid leaf-painted plates in u9.exe (RGB_565, alpha only from the vertices), so
// their faithful shadow is a solid square (user 2026-11-14). They cast a generic canopy instead:
// world-space leaf clusters (~40 units, two octaves of value noise) with gaps, so the shade is dappled
// for every tree model; s_cut.z is the share of the plate that casts.
float canopy_hash(float3 p) { return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453); }
float canopy_noise(float3 p) {
  float3 i = floor(p), f = frac(p);
  f = f * f * (3.0 - 2.0 * f);
  float n000 = canopy_hash(i), n100 = canopy_hash(i + float3(1, 0, 0)), n010 = canopy_hash(i + float3(0, 1, 0));
  float n110 = canopy_hash(i + float3(1, 1, 0)), n001 = canopy_hash(i + float3(0, 0, 1)), n101 = canopy_hash(i + float3(1, 0, 1));
  float n011 = canopy_hash(i + float3(0, 1, 1)), n111 = canopy_hash(i + float3(1, 1, 1));
  return lerp(lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y), lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y), f.z);
}
void ps_shadow_canopy(SCutIn i) {
  float n = canopy_noise(i.w / 40.0) * 0.65 + canopy_noise(i.w / 13.0 + 17.0) * 0.35;
  // Density falls off inside the circle inscribed in the plate (its corners lie at the radius, its edge
  // midpoints at ~0.7 of it), with a noisy edge, so no plate shows its square outline.
  float r = length(i.w - i.plate.xyz) / max(i.plate.w, 1e-3) + (canopy_noise(i.w / 60.0 + 5.0) - 0.5) * 0.3;
  float edge = saturate((0.68 - r) / 0.3);
  clip(s_cut.z * edge - n);
}

void ps_shadow_cut(SCutIn i) {
  uint w, h, levels;
  s_cut_tex.GetDimensions(0, w, h, levels);
  int2 t = int2(floor(frac(i.uv) * float2(w, h)));
  clip(s_cut_tex.Load(int3(t, 0)).a - max(s_cut.z, 0.5));
}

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
  float4 p_fx;      // x: target px per effect px (rays, bloom level 1), y: bloom intensity, z: bloom threshold
  float4 p_fx_size; // xy: rays / bloom level 1 size, zw: bloom level 2 size
  float4 p_gi;      // x: intensity (0 = off), y: radius (world units), z: largest radius in effect px, w: fade end
  float4 p_gi2;     // x: sky light weight (0 = no sky captured this frame), y: sky mip, z: water receives bounce, w: sun shadows on water
  float4 p_tone;    // x: 1 = tonemapping, y: exposure, z: shoulder start (linear light)
  float4 p_ssr;     // x: reflection strength (0 = off), y: max ray length (world), z: sky mip, w: sun glint
  float4 p_ssr2;    // x: target px per reflection px, yz: reflection size, w: time (s)
  float4 p_cam;     // xyz: camera world position
  float4 p_uw;      // x: 1 = camera under water, y: absorption, z: caustics, w: light shafts
  float4 p_uw2;     // x: water surface height, yzw: world direction to the sun
  float4 p_uw3;     // x: sun strength (0 at night), y: visibility (view distance fully hazed, 0 = off), z: caustic texel size (world units)
  float4 p_sh0, p_sh1, p_sh2;  // camera -> (light x, y in world units, depth 0..1)
  float4 p_sh;      // x: darkening (0 = off), y: shadow-map texel (uv), z: fade start (camera depth), w: filter radius (texels)
  float4 p_sh_dir;  // xyz: direction to the sun (camera space), w: fade end (camera depth, where objects start fading)
  float4 p_ao3;     // x: GTAO thin-occluder compensation, y: contact ray length (world), z: contact shadows on, w: their end (camera depth)
  float4 p_casc[3]; // per cascade: light-space center x, y, 1 / half-size, texel size (world units)
  float4 p_planar;  // x: planar reflection drawn, y: its water height, z: height tolerance, w: depth clear value
  float4 p_sky2;    // x: sky seam blur radius (seam-pass px, 0 = off), y: seam result valid, z: fx mask valid,
                    // w: +1 terrain facing shade past the shadow range, +2 fog-aware shadow darkening
  float4 p_fx2;     // x: god rays over the sky while volumetric light runs, y: sun-facing shade weight, z: its normal radius (world), w: actor self-shadow bias (light depth)
  float4 p_fx3;     // x: GiEmissive (bounce weight of the light additive effects add), y: InternalScale
  float4 p_hm;      // terrain heightmap: xy center (world), z: 1 / half size, w: z of depth 1
  float4 p_hm2;     // x: z range, y: valid, z: texel (world), w: TerrainShadowLength
  float4 p_hm3;     // xyz: world direction to the sun
};
#ifdef POST_MS
Texture2DMS<float4> p_scene : register(t5);
Texture2DMS<float> p_depth : register(t6);
float depth_at(int2 p) { return p_depth.Load(p, 0); }
#else
Texture2D<float4> p_scene : register(t5);
Texture2D<float> p_depth : register(t6);
float depth_at(int2 p) { return p_depth.Load(int3(p, 0)); }
#endif
Texture2D<float> p_ao_tex : register(t7);
Texture2D<float> p_lin : register(t8);  // Camera depth at AO resolution (ps_ssao_depth), 0 = none.
Texture2D<float> p_rays : register(t9);
Texture2D<float4> p_sky : register(t10);  // sky_tex (captured sky, mipmapped)
SamplerState p_lin_smp : register(s0);
Texture2D<float4> p_src : register(t11);  // Input of the bloom blur / downsample passes.
Texture2D<float4> p_bloom1 : register(t13);
Texture2D<float4> p_bloom2 : register(t14);
Texture2D<float4> p_gi_col : register(t15);  // Scene color at effect resolution (ps_gi_color).
Texture2D<float4> p_ssr_tex : register(t17);  // Water reflection at effect resolution, premultiplied.
Texture2D<float4> p_gi_tex : register(t16);     // Blurred one-bounce light at effect resolution.
Texture2D<float> p_contact : register(t19);
// Planar reflection (planar.cpp): the scene mirrored about the water plane at the reflection size.
Texture2D<float4> p_planar_col : register(t20);
Texture2D<float> p_planar_depth : register(t21);
Texture2D<float> p_godrays : register(t22);
Texture2D<float> p_sky_id : register(t23);     // Sky tile id at the seam-pass size (0 = no sky tile).
Texture2D<float4> p_sky_seam : register(t24);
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

float3 view_pos(int2 p, float d) { return ray_at(game_xy(float2(p) + 0.5)) * d; }

// Depth marks (ps_main): water a quarter step, screen-effect exclusions (the target cursor) 0.4.
float depth_mark(int2 p) {
  if (p_info.x == 0) return 0.0;
  float s = (1.0 - depth_at(p)) * 65536.0;
  return s - round(s);
}
// Marks (fraction of a Voodoo W step, rounded away by the decode): actor 1/16, terrain 1/8,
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
bool is_actor(int2 p) {
  float m = depth_mark(p);
  return m > 0.03 && m < 0.09;
}
bool is_terrain(int2 p) {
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
  return is_water(p) || is_no_fx(p) ? -d : d;
}

// HBAO+ input (hbao.cpp): camera depth at full resolution. Sky, water and effects without depth are
// pushed far away so they neither receive nor cast occlusion (water's sheet roofed the shore).
float ps_hbao_depth(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = view_depth(p);
  return d <= 0.0 || is_water(p) || is_no_fx(p) ? 1e6 : d;
}

// XeGTAO input (xegtao.cpp): -1 / camera depth, which its depth unpack (DepthUnpackConsts 1, 0) turns
// back into the exact depth; sky, water and no-fx pixels far away as for HBAO+.
float ps_xegtao_depth(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 p = int2(pos.xy);
  float d = view_depth(p);
  return -1.0 / (d <= 0.0 || is_water(p) || is_no_fx(p) ? 1e6 : d);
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

// God rays at 1/p_fx.x of the target: radial march from the pixel toward the sun's screen position
// over what is sky in the final depth (occluders cut the shafts), weighted by the captured sky's
// brightness and by closeness to the sun.
// Under water: a caustic network (bright lines of a domain-warped sine grid), world-anchored and
// animated, projected from the surface along the sun direction. sharp: line thinness.
float caustic_layer(float2 p, float t, float sharp) {
  float2 q = p + 0.6 * float2(sin(p.y * 1.3 + t * 0.7), sin(p.x * 1.1 - t * 0.6));
  float2 r = q + 0.4 * float2(sin(q.y * 2.1 - t * 0.9), sin(q.x * 1.7 + t * 0.8));
  return pow(saturate(1.0 - abs(sin(r.x) * sin(r.y))), sharp);
}
// Two layers, the second rotated and scaled, so the network does not repeat along a diagonal
// (checked offline against the single layer).
float caustic(float2 w, float t, float sharp) {
  float a = caustic_layer(w / 42.0, t, sharp);
  float2 u = float2(0.8 * w.x - 0.6 * w.y, 0.6 * w.x + 0.8 * w.y) / 57.0 + float2(3.1, 1.3);
  return max(a, caustic_layer(u, t * 0.8 + 2.0, sharp)) * 0.85;
}

// Surface caustics in the game's texture style: the pattern sampled at the centre of world-space
// texel blocks (p_uw3.z units), so it is as blocky as the magnified game textures instead of
// screen-resolution lines (user 2026-11-14).
float caustic_pixel(float2 w, float t, float sharp) {
  float2 q = (floor(w / p_uw3.z) + 0.5) * p_uw3.z;
  return caustic(q, t, sharp);
}

// Where light reaching world point S (below the surface) entered the water.
float2 caustic_origin(float3 S, float below) { return S.xy + p_uw2.yz * (below / max(p_uw2.w, 0.2)); }

// Light shafts under water at 1/p_fx.x: march along the view ray, each sample lit by the caustic
// pattern above it (soft lines, so they read as beams), absorbed with depth and distance.
float uw_shafts(float2 pos) {
  int2 ip = int2(pos);
  float d = abs(p_lin.Load(int3((float2(ip) + 0.5) * (p_fx.x / p_ao2.x), 0)));
  float L = d > 0.0 ? min(d, 1500.0) : 1500.0;
  float3 dc = ray_at(game_xy(pos * p_fx.x));  // Camera space per unit of depth.
  float3 dw = float3(dot(p_inv0.xyz, dc), dot(p_inv1.xyz, dc), dot(p_inv2.xyz, dc));
  float jitter = BAYER4[(ip.y & 3) * 4 + (ip.x & 3)] / 16.0;
  const int N = 16;
  float sum = 0.0;
  float step = L / N;
  [loop] for (int i = 0; i < N; ++i) {
    float t = step * (i + jitter);
    float3 S = p_cam.xyz + dw * t;
    float below = p_uw2.x - S.z;
    if (below <= 0.0) continue;
    sum += caustic(caustic_origin(S, below), p_ssr2.w, 4.0) * exp(-below / 500.0) * exp(-t / 900.0) * step;
  }
  // In-scattered light grows with the length of water in front of the pixel: per sample weighted by
  // its step, not averaged (that put a full veil over the Avatar, user 2026-11-14).
  return saturate(sum / 800.0);
}

float ps_godrays(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  if (p_uw.x != 0) return uw_shafts(pos.xy);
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

// Depth-aware bilinear upsample of the bounce light (no bleeding across silhouettes).
float3 gi_at(int2 p) {
  float d = view_depth(p);
  if (d <= 0.0) return 0;
  float2 c = (float2(p) + 0.5) / p_fx.x - 0.5;
  int2 q = int2(floor(c));
  float2 f = c - q;
  float3 sum = 0;
  float wsum = 0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 o = int2(k & 1, k >> 1);
    float dq = gi_rdepth(q + o);
    float wb = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) + 1e-3;
    float w = dq > 0.0 ? wb * saturate(1.0 - abs(dq - d) / (0.03 * d)) : 0.0;
    sum += p_gi_tex.Load(int3(q + o, 0)).rgb * w;
    wsum += w;
  }
  return wsum > 0.0 ? sum / wsum : 0;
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

// Ripples: slope of world-anchored travelling sine waves (wavelengths ~40-330 units). Each wave
// fades out once it is under ~4 reflection pixels long on screen (fp: world size of one pixel along
// the surface), like a texture mip: at a grazing angle far away the waves only produced a regular
// moire (user 2026-11-14).
float2 ripple_slope(float2 w, float t, float fp) {
  const float2 dir[6] = {float2(0.8, 0.6), float2(-0.5, 0.87), float2(0.97, -0.26), float2(-0.71, -0.71),
                         float2(0.28, -0.96), float2(-0.94, 0.33)};
  const float len[6] = {330.0, 230.0, 140.0, 105.0, 75.0, 43.0};
  const float spd[6] = {0.6, 0.9, 1.3, 1.6, 1.9, 2.7};
  float2 g = 0;
  [unroll] for (int i = 0; i < 6; ++i) {
    float k = 6.2831853 / len[i];
    float fade = saturate((len[i] - 4.0 * fp) / (4.0 * fp));
    g += dir[i] * (0.04 * fade * cos(dot(dir[i], w) * k + t * spd[i]));
  }
  return g;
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
  // Sun glint where the reflected ray reaches the open sky (linear light, above 1 with tonemapping).
  if (p_ssr.w > 0 && fog_sun.w > 0)
    refl += p_sun_col.rgb * (pow(saturate(dot(R, fog_sun.xyz)), 400.0) * 6.0 * p_ssr.w * fog_sun.w * (1.0 - found));
  float a = fresnel * p_ssr.x * w;
  return float4(refl * a, a);
}

// Under water, in linear light. Darkness follows depth, not view distance (a shallow lake stayed far
// too dark, user 2026-11-14): light reaching a point is absorbed over its depth below the surface (red
// first), the water color behind gets darker with the camera's depth, and the view path absorbs only
// mildly. Caustics on surfaces facing up.
float3 uw_extinction(float meters) { return exp(-meters * p_uw.y * float3(1.6, 0.7, 0.45) / 1000.0); }

float3 uw_apply(float3 h, int2 p) {
  float d = view_depth(p);
  float dist = 4000.0;
  float cam_below = max(p_uw2.x - p_cam.z, 0.0);
  float below = cam_below;
  if (d > 0.0) {
    float3 P = view_pos(p, d);
    dist = length(P);
    float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
    below = max(p_uw2.x - Pw.z, 0.0);
    float dr = view_depth(p + int2(2, 0)), dd = view_depth(p + int2(0, 2));
    if (p_uw.z > 0 && below > 0.0 && dr > 0.0 && dd > 0.0) {
      float3 N = normalize(cross(view_pos(p + int2(2, 0), dr) - P, view_pos(p + int2(0, 2), dd) - P));
      if (dot(N, P) > 0) N = -N;
      float up = saturate(dot(p_inv2.xyz, N));  // World z of the normal.
      float c = caustic_pixel(caustic_origin(Pw, below), p_ssr2.w, 6.0);
      h *= 1.0 + c * p_uw.z * up * exp(-below / 400.0) * p_uw3.x;
    }
    h *= uw_extinction(below);
  } else {
    // No depth looking up is the surface itself: near water (< ~1270 units) is the engine's
    // translucent path without depth write, so it took the 4000-unit "far" absorption and showed as
    // a dark disc following the camera, while the opaque water beyond kept its real distance (user
    // 2026-11-14, gone with post off). Its distance is the ray's run up to the surface plane.
    float3 rc = ray_at(game_xy(float2(p) + 0.5));
    float3 rw = normalize(float3(dot(p_inv0.xyz, rc), dot(p_inv1.xyz, rc), dot(p_inv2.xyz, rc)));
    if (rw.z > 1e-3) dist = min(cam_below / rw.z, dist);
  }
  float3 T = exp(-dist * p_uw.y * float3(0.9, 0.35, 0.2) / 1000.0);
  // The absorption alone left ~25-45% of green/blue at 4000 units, so distant objects fading in
  // showed sharply (user s407, 2026-11-14): the view is fully hazed by the visibility distance.
  if (p_uw3.y > 0) T *= 1.0 - smoothstep(0.15 * p_uw3.y, p_uw3.y, dist);
  float3 deep = float3(0.012, 0.06, 0.075) * (0.25 + 0.75 * p_uw3.x) * uw_extinction(cam_below);
  return h * T + deep * (1.0 - T);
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
// Volumetric light at 1/p_fx.x of the target: the game's own fog, lit by the sun where the shadow
// cascades see sunlight. The pixel gets as much haze as u9.exe's fog up to its depth (none near the
// camera, where that curve is zero), spread evenly along the view ray and scaled by the sunlit share
// of the ray, with a forward-scattering phase. Weighting the steps by the fog curve's increment put
// nearly all of it in the thin slab of air just in front of a distant wall, where the shadow of a
// tree crown is the shadow the wall itself would receive: the crown appeared painted on a wall that
// faces away from the sun (user 2026-11-14, gone with Volumetric=0). A uniform air density first veiled the
// walls a few hundred units away and cut the buildings' shadows into it as hard shapes (user
// 2026-11-14). The composite adds it like the god rays; shafts work with the sun anywhere.
float ps_volumetric(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  int2 tp = int2(pos.xy * p_fx.x);
  float d = view_depth(tp);
  float end = p_sh_dir.w;
  // Sky and near pixels are 0 here, not only in the composite: the sky's long rays carried a tree's
  // shadow, and the 1/4-res blur spread that pattern into nearby crowns and silhouettes, where it
  // slid with the camera (user 2026-11-14, view 6 red channel).
  float fade_in = smoothstep(end * 0.4, end * 0.85, d);
  if (d <= 0.0 || fade_in <= 0.0) return 0.0;
  float dmax = min(d, end);
  float3 ray = ray_at(game_xy(float2(tp) + 0.5));  // Camera space, depth 1.
  float3 L = p_sh_dir.xyz;
  float cos_t = dot(normalize(ray), L);
  // Pure forward scattering (Henyey-Greenstein g = 0.55), 1 looking straight at the sun, ~0.09 at 90
  // degrees, ~0.02 with the sun behind: a quarter isotropic term put shadowed slabs of haze across
  // side views that read as "shadows passing in front of the screen" (user 2026-11-14).
  const float g = 0.55;
  float hg = (1.0 - g * g) / pow(1.0 + g * g - 2.0 * g * cos_t, 1.5);
  float phase = hg / ((1.0 + g) / ((1.0 - g) * (1.0 - g)));
  const int STEPS = 24;
  float jitter = BAYER4[(int(pos.y) & 3) * 4 + (int(pos.x) & 3)] / 16.0;
  float d0 = 20.0;
  float dt = (dmax - d0) / STEPS;
  if (dt <= 0.0) return 0.0;
  float fog_total = fog_from_table(p_fog.y / dmax);
  if (fog_total <= 0.0) return 0.0;
  float lit_sum = 0.0;
  [loop] for (int i = 0; i < STEPS; ++i) {
    float4 P = float4(ray * (d0 + (i + jitter) * dt), 1.0);
    float2 lw = float2(dot(p_sh0, P), dot(p_sh1, P));
    int ci = -1;
    [unroll] for (int k = 2; k >= 0; --k) {
      float2 c = (lw - p_casc[k].xy) * p_casc[k].z;
      if (max(abs(c.x), abs(c.y)) < 0.98) ci = k;
    }
    float lit = 1.0;
    if (ci >= 0) {
      float2 c = (lw - p_casc[ci].xy) * p_casc[ci].z;
      // Four taps a texel and a half apart: soft shaft edges instead of the map's hard ones.
      float2 suv = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
      float lz = dot(p_sh2, P), o = 1.5 * p_sh.y;
      float s = 0.25 * (p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + float2(-o, -o), ci), lz) +
                        p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + float2(o, -o), ci), lz) +
                        p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + float2(-o, o), ci), lz) +
                        p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + float2(o, o), ci), lz));
      // Toward the edge of the outer cascade unknown shadow blends into "lit" instead of a square edge.
      float edge = ci == 2 ? saturate((0.98 - max(abs(c.x), abs(c.y))) / 0.2) : 1.0;
      lit = lerp(1.0, s, edge);
    }
    lit_sum += lit;
  }
  return saturate(fog_total * (lit_sum / STEPS) * phase * fade_in);
}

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

// Normal for the sun-facing shade. Differences over 2 pixels give one flat normal per triangle, which
// drew every terrain triangle and the Avatar's polygons as separately shaded facets (user s406/s409,
// 2026-11-14). Differences across p_fx2.z world units span neighbouring triangles, so the normal turns
// gradually over creases like a smoothed vertex normal; across a depth jump (silhouette) the side on
// the same surface is used alone.
// A sample counts as the same surface when it lies within ~24 degrees of the local (2-pixel) tangent
// plane: creases between terrain triangles pass, a boot 10-40 units in front of the ground does not
// (a depth-difference test let it through and tilted the ground's normal around the feet).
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
bool same_surface(float3 Q, float3 P, float3 N0) {
  float3 v = Q - P;
  return all(N0 == 0) || abs(dot(v, N0)) < 0.4 * length(v);
}
float3 shade_normal(int2 p, float d, float3 P) {
  if (p_fx2.z <= 0) {
    // 2-pixel differences as in 0dedcf8, but per axis from the side with the smaller depth jump:
    // forward-only differences crossed the step at the swamp water's polygon edges, so a 1-2 px line
    // of terrain took a normal turned from the sun and the full facing shade (user s446, debug view 4
    // s453, 2026-11-15). On continuous surfaces both sides agree and nothing changes.
    float3 N = local_normal(p, d, P);
    if (all(N == 0)) return float3(0, 0, 1);
    return dot(N, P) > 0 ? -N : N;
  }
  float px_per_world = p_proj.y / (p_screen.y * d);
  int r = p_fx2.z > 0 ? (int)clamp(p_fx2.z * px_per_world, 2.0, 48.0) : 2;
  float3 N0 = local_normal(p, d, P);
  float3 ax[2];
  [unroll] for (int k = 0; k < 2; ++k) {
    int2 o = k == 0 ? int2(r, 0) : int2(0, r);
    float da = view_depth(p + o), db = view_depth(p - o);
    bool oka = da > 0.0 && same_surface(view_pos(p + o, da), P, N0);
    bool okb = db > 0.0 && same_surface(view_pos(p - o, db), P, N0);
    float3 A = view_pos(p + o, da), B = view_pos(p - o, db);
    if (oka && okb) ax[k] = A - B;
    else if (oka) ax[k] = A - P;
    else if (okb) ax[k] = P - B;
    else ax[k] = 0;
  }
  float3 N = cross(ax[0], ax[1]);
  if (dot(N, N) < 1e-12) return float3(0, 0, 1);
  N = normalize(N);
  return dot(N, P) > 0 ? -N : N;
}

)hlsl" R"hlsl(
// Occlusion (0 lit .. 1 shadowed) of P in cascade ci; the lookup is pushed off the surface by 1.5
// texels along off, and occluders closer than bias (light depth) toward the sun are ignored.
// tanv: tangent of the angle between the surface and the sun direction (0 = facing it).
float cascade_cast(int ci, float3 P, float3 off, float bias, float tanv) {
  float4 cs = p_casc[ci];
  // The same blur in world units in every cascade (the near cascade's), at least 0.75 texel.
  float rt = max(p_sh.w * p_casc[0].w / cs.w, 0.75);
  // Normal offset of 1.5 texels plus the filter radius: the outer taps of a wide filter compared the
  // surface against its own depth a few texels away and striped flat ground with 1-pixel diagonal
  // acne once ShadowSoftness 3 met a 2048 map (user s530, 2026-11-15).
  float4 Q = float4(P + off * (cs.w * (1.5 + rt)), 1.0);
  float3 l = float3(dot(p_sh0, Q), dot(p_sh1, Q), dot(p_sh2, Q));
  if (l.z >= 1.0) return 0.0;
  float2 c = (l.xy - cs.xy) * cs.z;
  float2 suv = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
  float r = p_sh.y * rt;
  // Receiver slope bias: across the filter's radius a surface tilted from the sun changes light depth
  // by (radius x tan); without it tree trunks, walls and big rocks kept the striped acne the normal
  // offset removed from flat ground (user 2026-11-15). Light depth spans 2 x 8000 units.
  bias += cs.w * (1.0 + rt) * min(tanv, 6.0) / 16000.0;
  float lit = 0.0;
  [unroll] for (int k = 0; k < 12; ++k)
    lit += p_shadow_map.SampleCmpLevelZero(p_shadow_cmp, float3(suv + kShadowTaps[k] * r, ci), l.z - bias);
  return 1.0 - lit / 12.0;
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
  float4 l_shadow;   // x: lights 0..x-1 have a shadow cube, y: near plane per unit of range, z: 1 / face size, w: depth bias (world)
  float4 l_shadow2;  // x: darkening by blocked point light outside our own shadows, y: penumbra (world units, as the sun's)
};
// Near plane of light i's cube: far enough that the lantern or candlestick around the flame casts
// nothing (a black hexagon under street lamps and a candle lighting only the wall behind it, user
// s502/s507, 2026-11-15). Must match Renderer::point_near().
float point_near(float range) { return clamp(range * l_shadow.y, 8.0, 48.0); }
TextureCubeArray<float> p_point_shadow : register(t28);
// Visibility of light i from Pw: the cube face's stored depth (vs_point_shadow's projection) against
// Pw's distance along the major axis; 8 comparison taps on a Poisson disk as wide as the sun's
// penumbra in world units (one look for every shadow, user 2026-11-15), at least 1.5 cube texels.
static const float2 kPointDisk[8] = {float2(-0.613, 0.617), float2(0.170, -0.040), float2(-0.299, -0.792),
                                     float2(0.645, 0.493), float2(-0.651, -0.180), float2(0.421, -0.689),
                                     float2(0.032, 0.884), float2(0.881, -0.105)};
float point_vis(uint i, float3 Pw) {
  float3 q = Pw - l_pos[i].xyz;
  float3 a = abs(q);
  float ma = max(a.x, max(a.y, a.z));
  float fa = l_pos[i].w, n = point_near(fa);
  float z = max(ma - l_shadow.w, n);
  float ref = fa / (fa - n) - n * fa / ((fa - n) * z);
  float3 dn = q / max(length(q), 1e-3);
  float3 t1 = normalize(cross(dn, abs(dn.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0)));
  float3 t2 = cross(dn, t1);
  float s = max(l_shadow2.y, ma * 2.0 * l_shadow.z * 1.5);
  float v = 0;
  [unroll] for (int k = 0; k < 8; ++k)
    v += p_point_shadow.SampleCmpLevelZero(p_shadow_cmp, float4(q + (t1 * kPointDisk[k].x + t2 * kPointDisk[k].y) * s, i), ref);
  return v * 0.125;
}
// Light reaching Pw (returned) and the shadowed lights' light blocked from it (occ).
float3 point_lights(float3 Pw, float3 Nw, out float3 occ) {
  float3 sum = 0;
  occ = 0;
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
    float vis = i < (uint)l_shadow.x ? point_vis(i, Pw + Nw * 3.0) : 1.0;
    // The engine's min(1, wrap t) saturates over a wide radius and then falls off: smoothed by its
    // vertices in the game, per pixel it drew a hard-edged disc on walls (shop candle, user s511/s512,
    // 2026-11-15). Same strength near the flame, soft roll-off instead of the plateau edge.
    float3 li = (1.0 - exp(-1.5 * wrap * t)) * l_col[i].rgb;
    sum += li * vis;
    occ += li * (1.0 - vis);
  }
  return sum;
}

// Terrain heightmap (shadows.cpp terrain_height_render): highest terrain surface per texel around the
// camera, from the terrain cells' own triangles. -1e9 outside it or where no terrain was drawn.
Texture2D<float> p_hm_tex : register(t29);
float hm_height(float2 xy) {
  float2 c = (xy - p_hm.xy) * p_hm.z;
  if (any(abs(c) >= 1.0)) return -1e9;
  float d = p_hm_tex.SampleLevel(p_lin_smp, float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5), 0);
  return d >= 1.0 ? -1e9 : p_hm.w + (1.0 - d) * p_hm2.x;
}
// Smooth terrain normal (world): height differences over 48 units, across the big triangles' edges.
float3 hm_normal(float2 xy) {
  const float e = 48.0;
  float hx0 = hm_height(xy - float2(e, 0)), hx1 = hm_height(xy + float2(e, 0));
  float hy0 = hm_height(xy - float2(0, e)), hy1 = hm_height(xy + float2(0, e));
  if (min(min(hx0, hx1), min(hy0, hy1)) < -1e8) return 0;
  return normalize(float3(hx0 - hx1, hy0 - hy1, 2.0 * e));
}
// Hill shadow on world point Pw: march toward the sun over the heightmap; the terrain rising above the
// ray by more than a distance-proportional margin occludes (softer the farther the hill, like a sun
// disc). 20 steps, exponentially spaced up to TerrainShadowLength.
float terrain_cast(float3 Pw) {
  if (p_hm2.y == 0 || p_hm3.z <= 0.01) return 0.0;
  float3 L = p_hm3.xyz;
  float occ = 0.0;
  float t = 2.0 * p_hm2.z + 8.0;
  float grow = pow(max(p_hm2.w / t, 1.0001), 1.0 / 19.0);
  [loop] for (int k = 0; k < 20 && occ < 1.0; ++k) {
    float3 S = Pw + L * t;
    float h = hm_height(S.xy);
    occ = max(occ, saturate((h - S.z - 4.0) / (t * 0.05 + 6.0)));
    t *= grow;
  }
  return occ;
}

// Darkening by the sun (0..1): sunlight reaching a surface is (1 - cast) x (1 - facing loss), so a
// surface in a cast shadow stays fully shaded whatever its facing. The earlier cast x facing + facing
// loss made faces turned away inside a building's shadow half as dark as their surroundings (light
// patches around the boots and on terrain bumps, s410/s415, effects review 2026-11-14).
float sun_shadow_core(int2 p, out float3 dbg) {
  dbg = 0;
  float d = view_depth(p);
  // Water takes cast shadows (ShadowOnWater): skipping it cut tree shadows along the straight polygon
  // edges of the swamp's semi-solid water sheets (user s468/s470, 2026-11-15).
  bool water = is_water(p);
  if (d <= 0.0 || is_no_fx(p) || (water && p_gi2.w == 0)) return 0.0;
  // InteriorShadow: indoors, the interior's own surfaces are fully in the building's shadow: missing
  // roof casters let brief sun patches onto the church's upper walls and altar (s480 vs s481, 3 s
  // apart); this also drops the sun through doors and windows (user 2026-11-15: correct).
  if (p_info.y != 0 && is_interior(p)) {  // p_info.y: indoors with InteriorShadow on.
    dbg = float3(1, 0, 0);
    return 1.0;
  }
  // u9.exe's daylight is a flat ambient with no sun direction term (RE_NOTES M11), so faces turned
  // from the sun are as bright as lit ones: they lose p_fx2.y of the light here, ramping in over ~14
  // degrees of grazing light. Terrain keeps it past the shadow range because terrain never fades out
  // (ending it with the shadows drew a ring on the hills that followed the camera); objects there fade
  // by vertex alpha and get nothing, as before.
  bool terrain = is_terrain(p) && fmod(p_sky2.w, 2.0) >= 1.0;
  if (d >= p_sh_dir.w && !terrain) return 0.0;
  float3 P = view_pos(p, d);
  float3 N = shade_normal(p, d, P);
  // Terrain: the heightmap's smooth normal instead of the triangle's flat one (each big triangle showed
  // as one facet, faces turned from the sun fully black, user s541, 2026-11-15). World -> camera with the
  // transpose of the camera -> world rows.
  if (p_hm2.y != 0 && is_terrain(p)) {
    float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
    float3 Nw = hm_normal(Pw.xy);
    if (any(Nw != 0)) N = float3(p_inv0.x * Nw.x + p_inv1.x * Nw.y + p_inv2.x * Nw.z,
                                 p_inv0.y * Nw.x + p_inv1.y * Nw.y + p_inv2.y * Nw.z,
                                 p_inv0.z * Nw.x + p_inv1.z * Nw.y + p_inv2.z * Nw.z);
  }
  float facing = saturate(dot(N, p_sh_dir.xyz) * 4.0);
  // Characters (actor mark, only drawn with ActorSelfShadow > 0): no facing shade. Their normals come
  // from the depth buffer, one flat normal per low-poly face, so the body showed its polygons as
  // separately shaded triangles (user s430, 2026-11-14); cast shadows from others still apply.
  if (is_actor(p) || water) facing = 1.0;  // Water is flat and lit by the game as a whole.
  dbg.b = facing;
  float dist_fade = 1.0 - smoothstep(p_sh.z, p_sh_dir.w, d);
  // SunFacing 1 without the terrain extension is the original formula (0dedcf8), taken verbatim below.
  bool original = p_fx2.y >= 1.0 && !terrain;
  if (original && facing <= 0.0) return dist_fade;
  float loss = p_fx2.y * (1.0 - facing) * (terrain ? 1.0 : dist_fade);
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
    if (original) {
      dbg.r = cast;
      return (1.0 - (1.0 - cast) * facing) * dist_fade;
    }
    cast *= dist_fade;
  } else if (original) {
    return (1.0 - facing) * dist_fade;
  }
  dbg.r = cast;
  return 1.0 - (1.0 - cast) * (1.0 - loss);
}

// Sun darkening with the hill shadows of the terrain heightmap on top (any receiver, out to the
// heightmap's edge, not only the cascades' range).
float sun_shadow(int2 p, out float3 dbg) {
  float s = sun_shadow_core(p, dbg);
  if (p_hm2.y == 0) return s;
  float d = view_depth(p);
  if (d <= 0.0 || is_no_fx(p) || (is_water(p) && p_gi2.w == 0)) return s;
  float3 P = view_pos(p, d);
  float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
  float2 off = abs(Pw.xy - p_hm.xy) * p_hm.z;
  float fade = 1.0 - smoothstep(0.8, 0.98, max(off.x, off.y));
  float tc = terrain_cast(Pw) * fade;
  dbg.r = max(dbg.r, tc);
  return max(s, tc);
}

)hlsl" R"hlsl(
// Sky tile seams: u9.exe's dome is 7-8 tiles whose textures do not continue across borders (stock
// nGlide shows the same hard lines, user 2026-11-14). At the SSR size (p_ssr2), sky pixels within
// p_sky2.x of a pixel of another tile get a low-frequency color correction: the wide average of the
// sky around them (both tiles) minus the average of their own tile nearby, weighted by closeness to
// the border. Both sides meet in color while the texels keep their detail: a plain blur read as a
// smooth smear in the deliberately pixelated (sharp/nearest) look (user 2026-11-14). Only sky
// (depth 0) is read. Output: the signed correction, already weighted.
float sky_tile(float2 q) {
  if (any(q < 0) || any(q >= p_ssr2.yz)) return 0.0;
  return p_sky_id.Load(int3(q, 0));
}
float4 ps_sky_seam(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float2 q = floor(pos.xy) + 0.5;
  float id = sky_tile(q);
  int2 sp = int2(q * p_ssr2.x);
  if (id <= 0.0 || depth_at(sp) > 0.0) return 0;
  float R = p_sky2.x;
  float dmin = R + 1.0;
  [unroll] for (int k = 0; k < 8; ++k) {
    float a = k * 0.7853982;
    float2 dir = float2(cos(a), sin(a));
    [unroll] for (int s = 1; s <= 8; ++s) {
      float r = R * s * 0.125;
      float o = sky_tile(q + dir * r);
      if (o > 0.0 && abs(o - id) > 1e-3) dmin = min(dmin, r);
    }
  }
  if (dmin > R) return 0;
  // wide: both tiles; own: this tile only, closer in (its local mean color).
  float3 wide = 0, own = 0;
  float nw = 0, no = 0;
  [unroll] for (int k2 = 0; k2 < 16; ++k2) {
    float a = k2 * 0.3926991 + 0.19635;
    float2 dir = float2(cos(a), sin(a));
    [unroll] for (int s = 1; s <= 4; ++s) {
      float r = R * s * 0.25;
      float2 qq = q + dir * r;
      int2 t = int2(qq * p_ssr2.x);
      if (any(t < 0) || any(t >= int2(p_ssr2.yz * p_ssr2.x)) || depth_at(t) > 0.0) continue;
#ifdef POST_MS
      float3 col = p_scene.Load(t, 0).rgb;
#else
      float3 col = p_scene.Load(int3(t, 0)).rgb;
#endif
      wide += col;
      nw += 1.0;
      if (s <= 2 && abs(sky_tile(qq) - id) < 1e-3) {
        own += col;
        no += 1.0;
      }
    }
  }
  if (nw < 8.0 || no < 4.0) return 0;
  float w = 1.0 - smoothstep(0.0, R, dmin);
  return float4((wide / nw - own / no) * w, w);
}

// Darkening the shadows apply at p (c' = c (1 - kk) before fog), from the sun/interior term k, with the
// game's point lights giving back what they light (lit: their light at p, for debug view 7).
float3 shadow_kk(int2 p, float k, out float3 lit) {
  lit = 0;
  float3 kk = k;
  if ((k > 0.001 || p_info.w == 7 || l_shadow.x > 0) && l_info.x > 0) {
    float ld = view_depth(p);
    if (ld > 0.0) {
      float3 P = view_pos(p, ld);
      float3 N = local_normal(p, ld, P);
      if (dot(N, P) > 0) N = -N;
      float3 Pw = p_cam.xyz + float3(dot(p_inv0.xyz, P), dot(p_inv1.xyz, P), dot(p_inv2.xyz, P));
      float3 Nw = all(N == 0) ? float3(0, 0, 1) : float3(dot(p_inv0.xyz, N), dot(p_inv1.xyz, N), dot(p_inv2.xyz, N));
      float3 occ;
      lit = saturate(point_lights(Pw, normalize(Nw), occ) * l_info.w);
      // Inside our shadows the lights give back what was removed; elsewhere a light blocked by an
      // object darkens by the light it loses, so a street lamp's shadow shows next to the sun's
      // (user s501-s504, 2026-11-15).
      kk = k * (1.0 - lit) + (1.0 - k) * saturate(occ * l_info.w * l_shadow2.x);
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
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 q = base + int2((k & 1) ? 3 * o : o, (k >> 1) ? 3 * o : o);
#ifdef POST_MS
    c += p_scene.Load(q, 0).rgb;
#else
    c += p_scene.Load(int3(q, 0)).rgb;
#endif
  }
  c *= 0.25;
  int2 q0 = base + int2(2 * o, 2 * o);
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
#ifdef POST_MS
  uint w, h, n;
  p_scene.GetDimensions(w, h, n);
  float4 acc = 0;
  for (uint i = 0; i < n; ++i) acc += p_scene.Load(p, i);
  float4 c = acc / n;
#else
  float4 c = p_scene.Load(int3(p, 0));
#endif
  if (p_sky2.y != 0 && oow <= 0.0) {
    float4 sk = p_sky_seam.SampleLevel(p_lin_smp, (pos.xy / p_ssr2.x) / p_ssr2.yz, 0);
    c.rgb = saturate(c.rgb + sk.rgb);
  }
  if (p_gi.x > 0) {
    // The scene only holds albedo x light: the receiver's albedo is guessed from its hue at a mid
    // reflectance, half way to its lit color, so shadowed surfaces still receive bounce light.
    float3 lit = saturate(c.rgb);
    float3 albedo = lerp(lit, lit / max(max(lit.r, max(lit.g, lit.b)), 1e-3) * 0.6, 0.5);
    float3 bounce = saturate(gi_at(p) * albedo * p_gi.x * vis);
    if (p_info.w == 2) return float4(saturate(gi_at(p) * p_gi.x * vis), 1);
    c.rgb = 1.0 - (1.0 - lit) * (1.0 - bounce);
  } else if (p_info.w == 2) {
    return float4(0, 0, 0, 1);
  }
  float3 sh_dbg;
  float sh = p_sh.x > 0 ? sun_shadow(p, sh_dbg) : 0.0;
  if (p_info.w == 4) return float4(p_sh.x > 0 ? sh_dbg : float3(0.2, 0, 0.2), 1);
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
  if (p_info.w == 7) return float4(lit, 1);  // Debug: point light reaching each pixel.
  if (p_sky2.w >= 2.0) c.rgb = c.rgb * (1.0 - kk) + kk * (1.0 - vis) * p_color.rgb;
  else c.rgb *= 1.0 - kk * vis;
  c.rgb *= ao;
  c.rgb += fx_add;
  float2 tuv = (pos.xy / p_fx.x) / p_fx_size.xy;
  float4 refl = 0;
  if (p_ssr.x > 0 && is_water(p)) {
    refl = p_ssr_tex.SampleLevel(p_lin_smp, (pos.xy / p_ssr2.x) / p_ssr2.yz, 0);
  }
  float3 add = 0;
  if (p_sun.z == 2) {
    // Volumetric light: the 1/4-res, blurred haze bleeds across silhouettes (a light halo on the top
    // of a post in front of the sky, user video 2026-11-14), but the haze in front of a surface can
    // never exceed the game's fog up to it, which is zero near the camera: capped per target pixel.
    // None over the sky (painted dome with its own haze): its long rays carried the shadow of a tree
    // near the camera as a large blurred crown over the sky (view 6 measurement, user 2026-11-14).
    // Faded in with distance: on near dark walls even ~0.004 of lit haze (+20% brightness) showed
    // the shadow volumes of a tree and a house corner as streaks sliding across the wall when the
    // camera moved (user s395 vs s397, 2026-11-14); the shafts stay on the distant scenery.
    float vd = view_depth(p);
    float cap = vd > 0.0 ? fog_from_table(p_fog.y / min(vd, p_sh_dir.w)) *
                           smoothstep(p_sh_dir.w * 0.4, p_sh_dir.w * 0.85, vd) : 0.0;
    float raw = p_rays.SampleLevel(p_lin_smp, tuv, 0);
    if (p_info.w == 6) return float4(raw, cap, min(raw, cap) * p_sun.w * 4.0, 1);
    add += min(raw, cap) * p_sun_col.rgb * p_sun.w;
    // The sky keeps the screen-space god rays (the volumetric haze adds nothing there; user
    // 2026-11-14: "god rays sumiram do céu"), at the 0.35 they had over the sky before.
    if (vd <= 0.0 && p_fx2.x > 0) add += p_godrays.SampleLevel(p_lin_smp, tuv, 0) * p_sun_col.rgb * p_fx2.x * 0.35;
  } else if (p_sun.z != 0) {
    // Over the sky itself the march only adds a halo around the sun (a white blob looking at it);
    // the shafts that read as rays are the ones over geometry between occluders.
    float over = (p_uw.x != 0 || view_depth(p) > 0.0) ? 1.0 : 0.35;
    add += p_rays.SampleLevel(p_lin_smp, tuv, 0) * p_sun_col.rgb * p_sun.w * over;
  }
  if (p_fx.y > 0)
    add += (p_bloom1.SampleLevel(p_lin_smp, tuv, 0).rgb * 0.6 + p_bloom2.SampleLevel(p_lin_smp, tuv, 0).rgb * 0.8) * p_fx.y;
  if (p_tone.x != 0) {
    // 2.2 gamma: the game's colors as displayed. The 0.5 matches the screen blend's strength in the
    // midtones, so bloom and rays keep the calibrated look and only highlights change.
    float3 h = tone_inv(pow(saturate(c.rgb), 2.2), p_tone.z);
    h = (h * (1.0 - refl.a) + refl.rgb) * p_tone.y + add * 0.5;
    if (p_uw.x != 0) h = uw_apply(h, p);
    c.rgb = pow(max(tone(h, p_tone.z), 0.0), 1.0 / 2.2);
  } else {
    c.rgb = lerp(c.rgb, pow(saturate(refl.rgb / max(refl.a, 1e-4)), 1.0 / 2.2), refl.a);
    // Screen blend: the 8-bit scene has no headroom, plain addition clipped sunlit sand and sky to white.
    c.rgb = 1.0 - (1.0 - saturate(c.rgb)) * (1.0 - saturate(add));
    if (p_uw.x != 0) c.rgb = pow(saturate(uw_apply(pow(saturate(c.rgb), 2.2), p)), 1.0 / 2.2);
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
  float4 t_depth;                    // x: oow scale (far / 65535)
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
bool taa_reproject(float2 u, float d, out float2 prev) {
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
  if (q.y <= 1e-3) return false;
  float2 gp = float2(t_pproj.x * q.x / q.y + t_pproj.z, t_pproj.w - t_pproj.y * q.z / q.y);
  if (t_screen.z != 0) gp.y = t_screen.z - gp.y;
  prev = gp / t_screen.xy;
  return true;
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
  // Motion of the nearest surface in the 3x3: edges of foreground objects keep their own motion
  // instead of taking the background's (less flicker along silhouettes while turning).
  float best = 1e30;
  int2 bo = 0;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      int2 q = clamp(p + int2(x, y), 0, hi);
      float3 c = to_ycocg(t_color.Load(int3(q, 0)).rgb);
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

  bool valid = t_jit.w != 0;
  float2 hp = pos.xy;
  if (t_cam.w != 0) {
    float2 un = pos.xy + float2(bo) - t_jit.xy;  // Unjittered position of the chosen neighbor.
    float2 prev;
    valid = taa_reproject(un, best < 1e29 ? best : 0.0, prev) && valid;
    hp = pos.xy - (un - prev);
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
  float wc = (1.0 - t_jit.z) / (1.0 + to_ycocg(cur).x), wh = t_jit.z / (1.0 + to_ycocg(h).x);
  return float4((cur * wc + h * wh) / (wc + wh), 1);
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
