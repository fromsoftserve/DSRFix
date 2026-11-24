// Split RC per-frame / per-pass constants (docs/rc-contract.md §7). Must match RcFrameConstants in src/rc_internal.h.
#ifndef RC_FRAME_HLSL
#define RC_FRAME_HLSL

#include "rc_common.hlsl"

cbuffer RcFrame : register(b0)
{
    row_major float4x4 RcClipToWorld; // clip (ndc.xy, depth 0..1) -> camera-relative world, unjittered
    row_major float4x4 RcWorldToClip; // camera-relative world -> clip
    int4 RcCamCell;                   // xyz floor(camAbs / RcBaseCell)
    float4 RcCamFrac;                 // xyz camAbs - RcCamCell * RcBaseCell
    float4 RcProj;                    // x m00, y m11, z m22, w m32
    uint4 RcScreen;                   // x width, y height, z records x, w records y
    uint4 RcFrameInfo;                // x frame, y lifetime, z flags, w debug view
    float4 RcParams;                  // x max view distance, y c0 cell pixels, z pixel-world scale, w history keep
    float4 RcCamPos;                  // xyz camera abs (informational, never key from it), w near
    float4 RcReserved;
};

cbuffer RcPass : register(b1)
{
    uint4 RcPassInfo; // x cascade n
};

static const uint RcFlagSeedCharacters = 1u;
static const uint RcFlagGBuffer = 2u;
static const uint RcFlagObjectMotion = 4u;
static const uint RcFlagCleared = 8u;
static const uint RcFlagEarlyEvict = 16u; // CSSeed: occupancy above RcEvictOccupancy sets the pressure flag (review fix B)

// Camera-relative world position of pixel p with depth d (pixel centre, unjittered matrix).
float3 rcWorldFromDepth(uint2 p, float d)
{
    float2 uv = (float2(p) + 0.5) / float2(RcScreen.xy);
    float4 r = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), RcClipToWorld);
    return r.xyz / r.w;
}

#endif
