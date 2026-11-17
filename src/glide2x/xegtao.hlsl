// XeGTAO entry points (SsaoMode=xegtao, xegtao.cpp), after Intel's vaGTAO.hlsl. Embedded into
// xegtao_source.h by tools/embed_xegtao.py, which inlines the two #includes below.
#define XE_GTAO_USE_HALF_FLOAT_PRECISION 0
#define XE_GTAO_FP32_DEPTHS
// Normals from the FP32 depth inside the main pass (the game has no normal buffer).
#define XE_GTAO_GENERATE_NORMALS_INPLACE
// Radius multiplier, falloff, thin-occluder compensation and final power come from the constants
// (XeGtaoThin / XeGtaoPower), not the compiled-in defaults.
#define XE_GTAO_USE_DEFAULT_CONSTANTS 0
#define VA_SATURATE saturate  // From Intel's vaShaderCore.h, used by XeGTAO.h.

#include "XeGTAO.h"

cbuffer GTAOConstantBuffer : register(b0) {
  GTAOConstants g_GTAOConsts;
}
SamplerState g_samplerPointClamp : register(s0);

#include "XeGTAO.hlsli"

Texture2D<float> g_srcRawDepth : register(t0);
RWTexture2D<lpfloat> g_outWorkingDepthMIP0 : register(u0);
RWTexture2D<lpfloat> g_outWorkingDepthMIP1 : register(u1);
RWTexture2D<lpfloat> g_outWorkingDepthMIP2 : register(u2);
RWTexture2D<lpfloat> g_outWorkingDepthMIP3 : register(u3);
RWTexture2D<lpfloat> g_outWorkingDepthMIP4 : register(u4);
Texture2D<lpfloat> g_srcWorkingDepth : register(t0);
RWTexture2D<uint> g_outWorkingAOTerm : register(u0);
RWTexture2D<unorm float> g_outWorkingEdges : register(u1);
Texture2D<uint> g_srcWorkingAOTerm : register(t0);
Texture2D<lpfloat> g_srcWorkingEdges : register(t1);
RWTexture2D<uint> g_outFinalAOTerm : register(u0);

// Intel's noise: the Hilbert curve driving R2, varied per frame (NoiseIndex) when TAA averages it. A 4x4
// Bayer tile with a 4x4 resolve box instead looked worse to the user (2026-11-16).
float2 SpatioTemporalNoise(uint2 pixCoord, uint temporalIndex) {
  uint index = HilbertIndex(pixCoord.x % 64, pixCoord.y % 64);
  index += 288 * (temporalIndex % 64);
  return float2(frac(0.5 + index * float2(0.75487766624669276005, 0.5698402909980532659114)));
}

[numthreads(8, 8, 1)]
void CSPrefilterDepths16x16(uint2 dispatchThreadID : SV_DispatchThreadID, uint2 groupThreadID : SV_GroupThreadID) {
  XeGTAO_PrefilterDepths16x16(dispatchThreadID, groupThreadID, g_GTAOConsts, g_srcRawDepth, g_samplerPointClamp,
                              g_outWorkingDepthMIP0, g_outWorkingDepthMIP1, g_outWorkingDepthMIP2,
                              g_outWorkingDepthMIP3, g_outWorkingDepthMIP4);
}

#ifndef XG_SLICES
#define XG_SLICES 3
#define XG_STEPS 3
#endif
[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void CSGTAOMain(const uint2 pixCoord : SV_DispatchThreadID) {
  XeGTAO_MainPass(pixCoord, XG_SLICES, XG_STEPS, SpatioTemporalNoise(pixCoord, g_GTAOConsts.NoiseIndex),
                  float3(0, 0, 0), g_GTAOConsts, g_srcWorkingDepth, g_samplerPointClamp, g_outWorkingAOTerm,
                  g_outWorkingEdges);
}

[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void CSDenoisePass(const uint2 dispatchThreadID : SV_DispatchThreadID) {
  const uint2 pixCoordBase = dispatchThreadID * uint2(2, 1);  // 2 horizontal pixels per thread.
  XeGTAO_Denoise(pixCoordBase, g_GTAOConsts, g_srcWorkingAOTerm, g_srcWorkingEdges, g_samplerPointClamp,
                 g_outFinalAOTerm, false);
}

[numthreads(XE_GTAO_NUMTHREADS_X, XE_GTAO_NUMTHREADS_Y, 1)]
void CSDenoiseLastPass(const uint2 dispatchThreadID : SV_DispatchThreadID) {
  const uint2 pixCoordBase = dispatchThreadID * uint2(2, 1);
  XeGTAO_Denoise(pixCoordBase, g_GTAOConsts, g_srcWorkingAOTerm, g_srcWorkingEdges, g_samplerPointClamp,
                 g_outFinalAOTerm, true);
}
