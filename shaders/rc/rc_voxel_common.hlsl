// Split RC tracer: voxel clipmap addressing and packing (docs/rc-tracer.md §2). PURE: no resources, no cbuffers, so the
// harness can compile and unit-test it. Must match include/rc_voxel.h.
#ifndef RC_VOXEL_COMMON_HLSL
#define RC_VOXEL_COMMON_HLSL

#include "rc_common.hlsl"

static const uint RcVoxRes = 128u;            // voxels per axis and level (contract v2)
static const int RcVoxResI = 128;
static const uint RcVoxMaxLevels = 4u;
static const uint RcVoxLevelWords = 65536u;   // occupancy words per level: one 4x4x2 brick of 32 voxels per word
static const uint RcVoxLevelVoxels = 2097152u; // 128^3 radiance texels per level (uint2 each)
static const int RcVoxSnap = 8;               // origins snap to multiples of 8 voxels (brick aligned)
static const int3 RcVoxBrick = int3(4, 4, 2);

// RcVoxRad .y (aux) bits.
static const uint RcAuxNormalMask = 0xfffu;   // octahedral normal, 6 + 6 bits
static const uint RcAuxConfShift = 12u;       // 4 bits: injection confidence, 0 = never seen (radiance invalid)
static const uint RcAuxSunShift = 16u;        // 8 bits: sun visibility * 255
static const uint RcAuxSunValid = 1u << 24;
static const uint RcAuxGradNormal = 1u << 25; // normal estimated from the occupancy gradient
// 2 bits: caster-replay history. PSVoxelize sets bit 26 on every deposit; each CSVoxelUpdate sweep shifts it to bit 27.
// Carve skips a voxel while either bit is set, so a voxel the replay keeps re-depositing is never carved (carving it
// made carve/replay fight in a phase-locked 32-frame cycle: the LVF far-field strobe, 2026-12-02).
static const uint RcAuxReplayShift = 26u;
static const uint RcAuxReplayNew = 1u << 26;
static const uint RcAuxReplayMask = 3u << 26;

// RcTrFrame.w flags (shared with include/rc_voxel.h).
static const uint RcTrFlagVoxels = 1u;        // voxel grid exists and is bound (t8/t9)
static const uint RcTrFlagCharsPass = 2u;     // characters are far in the Hi-Z (rays pass through them)
static const uint RcTrFlagOutsideExit = 4u;   // leaving the top level is EXIT instead of MISS
static const uint RcTrFlagInjectOcc = 8u;     // injection also sets occupancy
static const uint RcTrFlagCarve = 16u;        // CSVoxelUpdate carves voxels the depth buffer proves empty
static const uint RcTrFlagSun = 32u;          // sun direct light at unseen voxel hits
static const uint RcTrFlagPoint = 64u;        // point lights at unseen voxel hits
static const uint RcTrFlagVerifyMiss = 128u;  // screen misses are re-checked in the voxel grid
static const uint RcTrFlagLights = 256u;      // RcLightList (t14) is valid
static const uint RcTrFlagStats = 512u;       // CSDeposit writes u5 diagnostics this frame

// Light list (t14): header uint4 (count, ...), then entries of 48 bytes.
static const uint RcLightListMax = 64u;
static const uint RcLightHeader = 16u;
static const uint RcLightStride = 48u;
static const uint RcLightTagMagic = 0x564c4352u; // 'RCLV' at t18 byte 44; byte 40 = channel 0..3

// Texel of an absolute voxel coordinate (toroidal). Two's complement & keeps negatives correct.
uint3 rcVoxTexel(int3 a) { return uint3(a & 127); }
uint rcVoxWord(uint level, uint3 t) { return level * RcVoxLevelWords + ((t.z >> 1) * 32u + (t.y >> 2)) * 32u + (t.x >> 2); }
uint rcVoxBit(uint3 t) { return ((t.z & 1u) * 4u + (t.y & 3u)) * 4u + (t.x & 3u); }
uint rcVoxIndex(uint level, uint3 t) { return level * RcVoxLevelVoxels + (t.z * 128u + t.y) * 128u + t.x; }
bool rcVoxInside(int3 local) { return all(local >= 0) && all(local < RcVoxResI); }
// Brick-word index -> texel of its minimum corner.
uint3 rcVoxWordTexel(uint w) { return uint3((w & 31u) * 4u, ((w >> 5) & 31u) * 4u, (w >> 10) * 2u); }
// Bit -> texel offset inside the brick.
uint3 rcVoxBitOffset(uint b) { return uint3(b & 3u, (b >> 2) & 3u, b >> 4); }
// The unique absolute coordinate in [origin, origin + 128) whose texel is t.
int3 rcVoxAbsOfTexel(uint3 t, int3 origin) { return origin + ((int3(t) - origin) & 127); }

// Octahedral normal in 12 bits.
uint rcPackOct6(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    float2 p = n.xy;
    if (n.z < 0.0)
        p = (1.0 - abs(n.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    uint2 q = uint2(saturate(p * 0.5 + 0.5) * 63.0 + 0.5);
    return q.x | (q.y << 6);
}
float3 rcUnpackOct6(uint v)
{
    float2 p = float2(float(v & 63u), float((v >> 6) & 63u)) / 63.0 * 2.0 - 1.0;
    float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

uint rcAuxConfidence(uint aux) { return (aux >> RcAuxConfShift) & 15u; }
float rcAuxSun(uint aux) { return float((aux >> RcAuxSunShift) & 255u) / 255.0; }

// pow for non-negative bases without FXC's negative-base warning.
float3 rcPow(float3 x, float e) { return exp2(e * log2(max(x, 1e-10))); }
float rcLuma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
// NaN/Inf -> 0 by exponent bits (FXC folds isnan() away under /O3), negatives -> 0.
float3 rcSanitize(float3 c)
{
    bool3 bad = (asuint(c) & 0x7f800000u) == 0x7f800000u;
    return float3(bad.x ? 0.0 : max(c.x, 0.0), bad.y ? 0.0 : max(c.y, 0.0), bad.z ? 0.0 : max(c.z, 0.0));
}

#endif
