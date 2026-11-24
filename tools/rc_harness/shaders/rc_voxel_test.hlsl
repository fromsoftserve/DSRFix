// Harness parity entries for shaders/rc/rc_voxel_common.hlsl (addressing, packing) and rc_voxel_frame.hlsl
// (camera-relative clipmap maths with the real b2 RcVoxel cbuffer).
#include "rc_voxel_frame.hlsl"

struct AddrIn
{
    int4 a;      // xyz absolute voxel, w level
    int4 origin; // xyz level origin
};
StructuredBuffer<AddrIn> TestAddr : register(t0);
StructuredBuffer<float4> TestPoints : register(t1); // xyz camera-relative point, w level (as float)
RWByteAddressBuffer TestOut : register(u0);

cbuffer TestInfo : register(b3)
{
    uint4 TestCount; // x count
};

// 16 words: texel xyz, word, bit, index, wordTexel(word & 65535) xyz, bitOffset(bit) xyz, absOfTexel xyz, inside.
[numthreads(64, 1, 1)]
void CSAddr(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    AddrIn r = TestAddr[id.x];
    uint level = uint(r.a.w);
    uint3 t = rcVoxTexel(r.a.xyz);
    uint w = rcVoxWord(level, t), b = rcVoxBit(t);
    uint3 wt = rcVoxWordTexel(w & (RcVoxLevelWords - 1u));
    uint3 bo = rcVoxBitOffset(b);
    int3 back = rcVoxAbsOfTexel(t, r.origin.xyz);
    uint base = 64u * id.x;
    TestOut.Store4(base, uint4(t, w));
    TestOut.Store4(base + 16u, uint4(b, rcVoxIndex(level, t), wt.xy));
    TestOut.Store4(base + 32u, uint4(wt.z, bo));
    TestOut.Store4(base + 48u, uint4(asuint(back), rcVoxInside(r.a.xyz - r.origin.xyz) ? 1u : 0u));
}

// 4 words: floor(rcVoxLocal(p, level)) xyz, rcPackOct6(normalize(p)).
// 8 words: + rcUnpackOct6(packed) xyz, rcVoxLevels().
[numthreads(64, 1, 1)]
void CSLocal(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= TestCount.x)
        return;
    float4 p = TestPoints[id.x];
    uint level = uint(p.w);
    int3 cell = int3(floor(rcVoxLocal(p.xyz, level)));
    uint oct = rcPackOct6(p.xyz);
    float3 n = rcUnpackOct6(oct);
    TestOut.Store4(32u * id.x, uint4(asuint(cell), oct));
    TestOut.Store4(32u * id.x + 16u, uint4(asuint(n), rcVoxLevels()));
}
