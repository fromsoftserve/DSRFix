// Split RC merge/bake/gather pure helpers (docs/rc-merge.md). No resources, no cbuffers: the merge fixture
// (tools/rc_merge_test) compiles this directly and mirrors it on the CPU.
#ifndef RC_MERGE_COMMON_HLSL
#define RC_MERGE_COMMON_HLSL

#include "rc_common.hlsl"

// --- Bake atlas: one 8x8 tile per c0 probe (6x6 octahedral interior + 1-texel border), 256 tiles per row. ---
static const uint RcBakeTile = 8u;
static const uint RcBakeInterior = 6u;
static const uint RcBakeTilesX = 256u;
static const uint RcBakeAtlasW = RcBakeTilesX * RcBakeTile;                       // 2048
static const uint RcBakeAtlasH = (49152u / RcBakeTilesX) * RcBakeTile;            // 1536

struct RcMergeBin
{
    float3 radiance;      // mean hit radiance of the bin's rays (0 for pass-through rays)
    float transmittance;  // fraction of the bin's rays that passed through the interval
};

RcMergeBin rcMergeBin(uint3 sums, uint rayUnits, uint passUnits)
{
    RcMergeBin m;
    m.radiance = float3(sums) * float(RcCountUnit) / (RcRadianceScale * float(rayUnits));
    m.transmittance = float(min(passUnits, rayUnits)) / float(rayUnits);
    return m;
}

// PTDE's ratio-preserving decay: keep floor(rays * keep) ray units (stale bins reach 0) and scale the sums and the
// pass-through count by the ratio actually kept, so the mean radiance and T are unchanged by the decay.
uint4 rcDecayBin(uint3 sums, uint rayUnits, uint passUnits, float keep)
{
    uint keptRays = uint(float(rayUnits) * keep);
    float ratio = float(keptRays) / float(rayUnits);
    uint keptPass = min(uint(float(passUnits) * ratio + 0.5), keptRays);
    uint3 s = uint3(float3(sums) * ratio + 0.5);
    return uint4(keptRays ? s : uint3(0u, 0u, 0u), keptRays | (keptPass << 16));
}

// Aux word: low 16 = sky visibility V (unorm16), high 16 = ray count units (saturated).
uint rcPackAux(float v, uint rays)
{
    return uint(saturate(v) * 65535.0 + 0.5) | (min(rays, 0xffffu) << 16);
}
float rcAuxVisibility(uint aux) { return float(aux & 0xffffu) / 65535.0; }
float rcAuxRays(uint aux) { return float(aux >> 16); }

// --- Octahedral mapping (unit direction <-> [-1, 1]^2) ---
float2 rcOctWrap(float2 v)
{
    return (1.0 - abs(v.yx)) * float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}
float2 rcOctEncode(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 p = n.z >= 0.0 ? n.xy : rcOctWrap(n.xy);
    return p;
}
float3 rcOctDecode(float2 p)
{
    float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
    if (n.z < 0.0)
        n.xy = rcOctWrap(n.xy);
    return normalize(n);
}
// Octahedral coordinate of texel t (0..7) of a tile. Border texels (0 and 7) fold back across the edge they sit
// on, so a bilinear fetch anywhere inside [0.5, 7.5] texels is seamless (the corners fold twice).
float2 rcBakeTexelOct(uint2 t)
{
    float2 p = ((float2(t) - 1.0 + 0.5) / float(RcBakeInterior)) * 2.0 - 1.0;
    if (abs(p.x) > 1.0)
    {
        p.x = (p.x > 0.0 ? 2.0 : -2.0) - p.x;
        p.y = -p.y;
    }
    if (abs(p.y) > 1.0)
    {
        p.y = (p.y > 0.0 ? 2.0 : -2.0) - p.y;
        p.x = -p.x;
    }
    return p;
}
uint2 rcBakeTileOrigin(uint localIndex)
{
    return uint2(localIndex % RcBakeTilesX, localIndex / RcBakeTilesX) * RcBakeTile;
}
// Atlas UV (0..1) of direction n in the tile of c0 local index i: interior texel centres span [1.5, 6.5].
float2 rcBakeUV(uint localIndex, float3 n)
{
    float2 p = rcOctEncode(n) * 0.5 + 0.5;             // [0, 1]
    float2 texel = float2(rcBakeTileOrigin(localIndex)) + 1.0 + p * float(RcBakeInterior);
    return texel / float2(RcBakeAtlasW, RcBakeAtlasH);
}

// --- LOD blend (floor based, PTDE D8): f = position of the wanted c0 cell between the lower and upper level. ---
// Returns the upper level's weight. overlap = 1: linear over the whole octave; smaller = blend only in the top part.
float rcLodUpperWeight(float wanted, int lower, float overlap)
{
    float f = log2(max(wanted, 1e-12) / RcBaseCell) - float(lower);
    f = saturate(f);
    return overlap > 0.0 ? saturate((f - (1.0 - overlap)) / overlap) : 0.0;
}

#endif
