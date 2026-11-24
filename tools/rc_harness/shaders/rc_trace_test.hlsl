// Harness entry points around the real tracer functions in shaders/rc/rc_trace.hlsl (rcVoxelMarch, rcScreenMarch,
// rcTraceRay). One thread per Ray, 8 output words per ray. Bindings follow CSDeposit: b0 RcFrame, b2 RcVoxel,
// t3 scene colour, t8 / t9 voxels, t12 Hi-Z, t14 light list; t0 the rays, u0 the results.
Texture2D<float4> TestColor : register(t3);
ByteAddressBuffer TestVoxOcc : register(t8);
ByteAddressBuffer TestVoxRad : register(t9);
Texture2D<float> TestHiZ : register(t12);
ByteAddressBuffer TestLights : register(t14);

#define RC_HIZ TestHiZ
#define RC_COLOR TestColor
#define RC_VOX_OCC TestVoxOcc
#define RC_VOX_RAD TestVoxRad
#define RC_LIGHTS TestLights
#include "rc_trace.hlsl"

struct Ray
{
    float3 o;
    float tStart; // march: tStart; screen: tMin; project: device depth
    float3 d;     // project: d.xy = pixel
    float tEnd;   // march: tEnd; screen / trace: tMax
    float tSelf;
    float cone;
    uint steps;
    uint pad;
};
StructuredBuffer<Ray> TestRays : register(t0);
RWByteAddressBuffer TestOut : register(u0);

cbuffer TestInfo : register(b3)
{
    uint4 TestCount; // x ray count
};

// w0 bits: 1 hit, 2 left, 4 exhausted; w1 t; w2 level; w3..5 cell.
[numthreads(64, 1, 1)]
void CSMarch(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    Ray r = TestRays[id.x];
    RcVoxHit h = rcVoxelMarch(r.o, r.d, r.tStart, r.tEnd, r.tSelf, r.steps, r.cone);
    uint flags = (h.hit ? 1u : 0u) | (h.left ? 2u : 0u) | (h.exhausted ? 4u : 0u);
    TestOut.Store4(32u * id.x, uint4(flags, asuint(h.t), h.level, asuint(h.cell.x)));
    TestOut.Store4(32u * id.x + 16u, uint4(asuint(h.cell.y), asuint(h.cell.z), 0u, 0u));
}

// w0 RC_SCREEN_*; w1 tOut; w2, w3 hit pixel.
[numthreads(64, 1, 1)]
void CSScreen(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    Ray r = TestRays[id.x];
    float tOut;
    uint2 px;
    uint s = rcScreenMarch(r.o, r.d, r.tStart, r.tEnd, tOut, px);
    TestOut.Store4(32u * id.x, uint4(s, asuint(tOut), px.x, px.y));
    TestOut.Store4(32u * id.x + 16u, uint4(0u, 0u, 0u, 0u));
}

// w0 kind (RC_HIT_*); w1 t; w2 flags; w3..5 radiance; w6 luma of direct.
[numthreads(64, 1, 1)]
void CSTrace(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    Ray r = TestRays[id.x];
    RcTraceResult res = rcTraceRay(r.o, r.d, r.tEnd);
    TestOut.Store4(32u * id.x, uint4(res.kind, asuint(res.t), res.flags, asuint(res.radiance.x)));
    TestOut.Store4(32u * id.x + 16u, uint4(asuint(res.radiance.y), asuint(res.radiance.z), asuint(rcLuma(res.direct)), 0u));
}

// w0..3 clip of o (RcWorldToClip); w4..6 rcWorldFromDepth(pixel d.xy, depth tStart).
[numthreads(64, 1, 1)]
void CSProject(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    Ray r = TestRays[id.x];
    float4 clip = mul(float4(r.o, 1.0), RcWorldToClip);
    float3 rel = rcWorldFromDepth(uint2(r.d.xy), r.tStart);
    TestOut.Store4(32u * id.x, asuint(clip));
    TestOut.Store4(32u * id.x + 16u, uint4(asuint(rel), 0u));
}
