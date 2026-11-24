// Split RC tracer cbuffer b2 RcVoxel (docs/rc-contract.md §7 v2 layout, extended by the tracer up to 512 bytes).
// Must match rcv::VoxelConstants in include/rc_voxel.h.
#ifndef RC_VOXEL_FRAME_HLSL
#define RC_VOXEL_FRAME_HLSL

#include "rc_voxel_common.hlsl"

cbuffer RcVoxel : register(b2)
{
    // --- contract v2 fields ---
    int4 RcVoxOrigin[4];      // xyz absolute voxel coordinate of level L's (0,0,0) corner, w = 128
    float4 RcVoxSize;         // x level-0 voxel size (m), y level count, z frame-reset flag, w conservative raster (1 = no GS dilation)
    float4 RcVoxOriginRel[4]; // xyz camera-relative corner position (CPU double), w = voxel size of level L
    float4 RcSunDir;          // xyz unit direction towards the sun, w = 1 if valid
    float4 RcSunColor;        // rgb sun colour in the game's gamma-space light units (see rc-tracer.md §4)
    uint4 RcLightInfo;        // x light count hint, y flags (bit 0 sun, bit 1 points, bit 2 voxel radiance)
    float4 RcVoxReserved[4];  // [0] x normal offset (start-level voxels), y light clear radius (m), z shadow cone,
                              //     w inject-occupancy min view distance (m); [1] x sun-cache steps, y sun-cache
                              //     cone, z leading-occupied skip (voxels), w debug/lit visibility steps; [2] x 1 = deposit into
                              //     the upper LOD chain too, y LOD overlap (= [RCMerge] LodOverlap); [3] reserved
    // --- tracer extension ---
    int4 RcVoxOldOrigin[4];   // previous frame's origins (CSVoxelClear)
    float4 RcTrScreen;        // x thickness min (m), y thickness scale (per m view depth), z min tMin (m), w backoff extra (m)
    float4 RcTrVoxel;         // x cone ratio, y self-skip (level-0 voxels), z carve margin (m), w carve margin scale
    float4 RcTrShade;         // x unseen albedo (gamma), y ambient (gamma light units), z exposure, w gamma
    float4 RcTrSky;           // rgb MISS radiance (scene colour), w injection min blend
    uint4 RcTrSteps;          // x Hi-Z iterations, y voxel steps, z shadow steps, w max lights per hit
    uint4 RcTrFrame;          // x frame, y update first word, z update word count, w RcTrFlag*
    uint4 RcTrDebug;          // x view, y level, z Hi-Z mip count, w lit-shadow steps
};

uint rcVoxLevels() { return min(uint(RcVoxSize.y), RcVoxMaxLevels); }
float rcVoxSizeOf(uint level) { return RcVoxOriginRel[level].w; }
// Level-L voxel coordinates (float, 0..128 inside the window) of a camera-relative position.
float3 rcVoxLocal(float3 rel, uint level) { return (rel - RcVoxOriginRel[level].xyz) / RcVoxOriginRel[level].w; }
// Camera-relative position of a level-L local voxel coordinate.
float rcTrNormalOffset() { return RcVoxReserved[0].x; }
float rcTrLightClear() { return RcVoxReserved[0].y; }
float rcTrShadowCone() { return RcVoxReserved[0].z; }
float rcTrInjectOccMin() { return RcVoxReserved[0].w; }
uint rcTrSunCacheSteps() { return uint(RcVoxReserved[1].x); }
float rcTrSunCacheCone() { return RcVoxReserved[1].y; }
uint rcTrLeadSkip() { return uint(RcVoxReserved[1].z); }
uint rcTrDebugSteps() { return uint(RcVoxReserved[1].w); }
bool rcTrDepositUpper() { return RcVoxReserved[2].x > 0.5; }
float rcTrLodOverlap() { return RcVoxReserved[2].y; }
float3 rcVoxRel(float3 local, uint level) { return RcVoxOriginRel[level].xyz + local * RcVoxOriginRel[level].w; }
int3 rcVoxAbs(int3 local, uint level) { return RcVoxOrigin[level].xyz + local; }

#endif
