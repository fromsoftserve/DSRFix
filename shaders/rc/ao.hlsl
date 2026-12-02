// Stand-alone AO replacing the game's MiniEngine-style SSAO chain (docs/rc-ao-design.md, phase P1).
//
// CSAoDepth: the game's scene depth (prepass) -> view-depth pyramid, 5 mips (R32F, 0 = sky). Mip 0 is exact; the
//   coarser mips are XeGTAO's weighted average (samples much closer than the farthest of the 2x2 lose weight, so
//   thin foreground does not grow halos at a distance).
// CSAoMain: full-size visibility-bitmask AO (Therrien, Levesque, Gilet 2023) in the GTAO slice frame:
//   - centre position and normal from mip 0; the normal from depth (the shorter one-sided difference per axis, as
//     the RC gather), facing the eye;
//   - samples read the mip matching their pixel offset (XeGTAO: log2(offset) - 3.3), which keeps far taps in cache;
//   - per slice a 32-sector visibility mask over the normal hemisphere; an occluder covers the sectors from its
//     front face to its back face, thickness = ThicknessMin + ThicknessScale * z (the RC tracer's model);
//   - cosine weighting per sector (|sin| slice Jacobian, as GTAO), slices weighted by the projected normal length;
//   - only occluders within Radius metres (3D distance) count.
// CSAoBlur: depth-aware 5x5 blur (12x12 tile in groupshared), writes the game's t8 texture (RGBA8): R = AO (what
//   the lit shaders read, full range); with the RC split (P2) G / B = near AO within t0 / 2 t0 of RC's c0 interval,
//   else G = R, B = 1 (P1). A = 1.

cbuffer AoParams : register(b0)
{
    float4 AoScreen;   // width, height, 1 / width, 1 / height
    float4 AoProj;     // m00, m11, m22, m32 (view -> clip, D3D, depth 0..1)
    float4 AoRadius;   // radius (m), max radius (px), thickness min (m), thickness scale (per m of depth)
    float4 AoShape;    // power, strength, blur depth tolerance (fraction of z), fade distance (m, 0 = off)
    uint4 AoInfo;      // slices, steps per side, frame, flags (bit 0: debug full strength; rc_merge_test --bench-ao
                       // only: bit 1 = the same directions for every pixel, bit 2 = fetches without the maths)
    float4 AoPad;      // x: 2^-MipOffset (mip = floor(log2(offset px) - MipOffset); XeGTAO 3.3), y: highest mip,
                       // z: RC wanted c0 cell per metre of depth (0 = no near split), w: NearSteps
};

static const float kPi = 3.14159265;
static const float kHalfPi = 1.57079633;
static const uint kSectors = 32u;
static const uint kMips = 5u;
// Sector centres across the normal hemisphere: alpha_k = (k + 0.5) / 32 * pi - pi / 2.
static const float kSectorSin[32] = { -0.99879546, -0.98917651, -0.97003125, -0.94154407, -0.90398929, -0.85772861,
    -0.80320753, -0.74095113, -0.67155895, -0.59569930, -0.51410274, -0.42755509, -0.33688985, -0.24298018, -0.14673047,
    -0.04906767, 0.04906767, 0.14673047, 0.24298018, 0.33688985, 0.42755509, 0.51410274, 0.59569930, 0.67155895,
    0.74095113, 0.80320753, 0.85772861, 0.90398929, 0.94154407, 0.97003125, 0.98917651, 0.99879546 };
static const float kSectorCos[32] = { 0.04906767, 0.14673047, 0.24298018, 0.33688985, 0.42755509, 0.51410274,
    0.59569930, 0.67155895, 0.74095113, 0.80320753, 0.85772861, 0.90398929, 0.94154407, 0.97003125, 0.98917651,
    0.99879546, 0.99879546, 0.98917651, 0.97003125, 0.94154407, 0.90398929, 0.85772861, 0.80320753, 0.74095113,
    0.67155895, 0.59569930, 0.51410274, 0.42755509, 0.33688985, 0.24298018, 0.14673047, 0.04906767 };

float AoViewZ(float d)
{
    return AoProj.w / (d - AoProj.z);
}

// px: pixel coordinates (centre = integer + 0.5). View space: x right, y up, z forward.
float3 AoViewPos(float2 px, float z)
{
    float2 ndc = float2(px.x * AoScreen.z * 2.0 - 1.0, 1.0 - px.y * AoScreen.w * 2.0);
    return float3(ndc.x * z / AoProj.x, ndc.y * z / AoProj.y, z);
}

// Interleaved gradient noise (Jimenez 2014).
float AoIgn(float2 p)
{
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Two independent uniforms in [0, 1) per pixel and frame (PCG 3D, Jarzynski & Olano 2020). IGN at an offset is the
// same noise shifted (IGN(p + c) = frac(IGN(p) + k) almost everywhere), so a third IGN term would tie the near
// samples' slice and jitter to the slice angle.
float2 AoHash2(uint2 p, uint frame)
{
    uint3 v = uint3(p, frame) * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return float2(v.xy >> 8u) * (1.0 / 16777216.0);
}

// acos, max error 0.009 rad (XeGTAO's FastACos; Lagarde): a tenth of a 32-sector bin.
float AoFastAcos(float x)
{
    float a = abs(x);
    float r = (-0.156583 * a + kHalfPi) * sqrt(1.0 - a);
    return x >= 0.0 ? r : kPi - r;
}

float2 AoFastAcos2(float2 x)
{
    float2 a = abs(x);
    float2 r = (-0.156583 * a + kHalfPi) * sqrt(1.0 - a);
    return float2(x.x >= 0.0 ? r.x : kPi - r.x, x.y >= 0.0 ? r.y : kPi - r.y);
}

uint AoSectors(float lo, float hi)
{
    if (!(hi > lo) || lo >= 1.0)
        return 0u;
    uint start = min(uint(lo * kSectors), kSectors - 1u);
    uint count = min(uint(ceil((hi - lo) * kSectors)), kSectors);
    uint bits = count >= kSectors ? 0xffffffffu : ((1u << count) - 1u);
    return bits << start;
}

// Raw AO between the main pass and the blur, 32 bits (R32_UINT): view z as half (bits 0-15, 0 = sky), visibility
// (16-23) and slice weight (24-31) as 8-bit unorm. The weight is kept >= 1/255 so a lone pixel still counts.
uint AoUnorm8(float v)
{
    return uint(saturate(v) * 255.0 + 0.5);
}

uint AoWeight8(float w)
{
    return uint(clamp(w, 1.0 / 255.0, 1.0) * 255.0 + 0.5);
}

uint AoPackRaw(float vis, float z, float weight)
{
    return f32tof16(z) | (AoUnorm8(vis) << 16) | (AoWeight8(weight) << 24);
}

float3 AoUnpackRaw(uint p) // (visibility, view z, weight)
{
    return float3(float((p >> 16) & 255u) / 255.0, f16tof32(p & 0xffffu), float(p >> 24) / 255.0);
}

// Near AO (P2 split, a second R32_UINT, only written and read with the split): G (bits 0-7, within t0), B (8-15,
// within 2 t0), their slice weight (16-23). Without the split the raw and the blur are the P1 ones, at P1 cost.
uint AoPackNear(float2 vis, float weight)
{
    return AoUnorm8(vis.x) | (AoUnorm8(vis.y) << 8) | (AoWeight8(weight) << 16);
}

float3 AoUnpackNear(uint p) // (G, B, weight)
{
    return float3(float(p & 255u), float((p >> 8) & 255u), float((p >> 16) & 255u)) / 255.0;
}

#if defined(AO_PASS_DEPTH)
Texture2D<float> AoDepth : register(t0);
RWTexture2D<float> AoMip0 : register(u0);
RWTexture2D<float> AoMip1 : register(u1);
RWTexture2D<float> AoMip2 : register(u2);
RWTexture2D<float> AoMip3 : register(u3);
RWTexture2D<float> AoMip4 : register(u4);

groupshared float gsZ[16][16];

// XeGTAO's depth MIP filter; z = 0 (sky / outside) is left out, all sky stays 0.
float AoMipFilter(float4 z)
{
    float4 valid = float4(z > 0.0);
    if (dot(valid, 1.0) == 0.0)
        return 0.0;
    float maxZ = max(max(z.x, z.y), max(z.z, z.w));
    float effect = 0.75 * AoRadius.x;
    float range = 0.615 * effect;
    float from = effect * (1.0 - 0.615);
    float4 w = valid * saturate((maxZ - z) * (-1.0 / range) + (from / range + 1.0));
    return dot(w, z) / dot(w, 1.0);
}

void AoWriteMip(uint level, uint2 p, float z)
{
    uint2 size = max(uint2(AoScreen.xy) >> level, uint2(1, 1));
    if (any(p >= size))
        return;
    if (level == 1u)
        AoMip1[p] = z;
    else if (level == 2u)
        AoMip2[p] = z;
    else if (level == 3u)
        AoMip3[p] = z;
    else
        AoMip4[p] = z;
}

[numthreads(16, 16, 1)]
void CSAoDepth(uint2 gid : SV_GroupID, uint2 tid : SV_GroupThreadID)
{
    uint2 p = gid * 16u + tid;
    float z = 0.0;
    if (all(p < uint2(AoScreen.xy)))
    {
        float d = AoDepth.Load(int3(p, 0));
        z = d >= 1.0 ? 0.0 : AoViewZ(d);
        AoMip0[p] = z;
    }
    gsZ[tid.y][tid.x] = z;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint level = 1u; level < kMips; level++)
    {
        uint n = 16u >> level;
        bool active = all(tid < n);
        float r = 0.0;
        if (active)
        {
            uint2 q = tid * 2u;
            r = AoMipFilter(float4(gsZ[q.y][q.x], gsZ[q.y][q.x + 1u], gsZ[q.y + 1u][q.x], gsZ[q.y + 1u][q.x + 1u]));
        }
        GroupMemoryBarrierWithGroupSync();
        if (active)
        {
            gsZ[tid.y][tid.x] = r;
            AoWriteMip(level, gid * n + tid, r);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}
#endif

#if defined(AO_PASS_MAIN)
Texture2D<float> AoDepthMips : register(t0); // view z, 0 = sky
RWTexture2D<uint> AoRawOut : register(u0);  // AoPackRaw (R)
RWTexture2D<uint> AoNearOut : register(u1); // AoPackNear (G / B), only with the split (AoPad.z > 0)

float3 AoLoadPos(int2 p, out bool sky)
{
    p = clamp(p, int2(0, 0), int2(AoScreen.xy) - 1);
    float z = AoDepthMips.Load(int3(p, 0));
    sky = !(z > 0.0);
    return AoViewPos(float2(p) + 0.5, sky ? 1e6 : z);
}

// The RC c0 interval at eye distance z, as CSGather picks its levels (rc_common.hlsl rcLodDistance, review fix E):
// x = t0 of the lower LOD level, y = 2 t0 (the upper level). AoPad.z = RC's wanted cell per metre (0 = no split).
float2 AoNearRadii(float z)
{
    if (!(AoPad.z > 0.0))
        return AoRadius.xx;
    const float baseCell = 1.0 / 64.0, c0Length = 1.5957691216; // rc_common.hlsl RcBaseCell, RcC0Length
    int lower = clamp(int(floor(log2(max(AoPad.z * z, 1e-12) / baseCell))), 0, 19); // rcLevelForCell
    float t0 = c0Length * baseCell * exp2(float(lower));
    return float2(t0, 2.0 * t0);
}

// One sample at `offset` px along the slice. False: off screen (the rest of this side is too). bits = the sectors
// the occluder covers (0: sky, or beyond maxD2 / at the centre); d2 = its squared 3D distance.
bool AoSample(uint2 id, float2 dir, int side, float offset, float3 P, float3 V, float uBase, float maxD2,
    inout float loadSum, out uint bits, out float d2)
{
    bits = 0u;
    d2 = 0.0;
    float2 spx = float2(id) + 0.5 + float(side) * dir * offset;
    if (any(spx < 0.0) || any(spx >= AoScreen.xy))
        return false;
    // Mip floor(log2(offset) - MipOffset) from the float exponent (AoPad.x = 2^-MipOffset).
    uint mip = min(uint(max(int(asuint(offset * AoPad.x) >> 23) - 127, 0)), uint(AoPad.y));
    // Clamped to this mip's size (e.g. 1080 rows: mip 4 has 67, row 1079 >> 4 would be 67).
    int2 q = min(int2(spx) >> mip, max(int2(AoScreen.xy) >> mip, int2(1, 1)) - 1);
    float sz = AoDepthMips.Load(int3(q, mip));
    if (AoInfo.w & 4u)
    {
        loadSum += sz;
        return true;
    }
    if (!(sz > 0.0))
        return true;
    // At the texel centre the depth belongs to (a sub-pixel point with a pixel's depth reads as a false slope: flat
    // floor occluding itself).
    float3 S = AoViewPos((float2(q) + 0.5) * float(1u << mip), sz);
    float3 delta = S - P;
    d2 = dot(delta, delta);
    if (d2 > maxD2 || d2 < 1e-10)
        return true;
    float thickness = AoRadius.z + AoRadius.w * S.z;
    float3 back = delta - V * thickness;
    float2 c = float2(dot(delta, V) * rsqrt(d2), dot(back, V) * rsqrt(max(dot(back, back), 1e-10)));
    // Front / back face angle from V -> 0..1 across the normal hemisphere.
    float2 u = saturate(AoFastAcos2(clamp(c, -1.0, 1.0)) * (float(side) / kPi) + uBase);
    bits = side > 0 ? AoSectors(u.x, u.y) : AoSectors(u.y, u.x);
    return true;
}

// Cosine-weighted visible part of a slice's hemisphere: w = cos(alpha) |sin(alpha + n)| over the unmasked sectors.
float AoMaskVisible(uint mask, float sn, float cn)
{
    float vis = 0.0;
    [unroll] for (uint k = 0u; k < kSectors; k++)
    {
        float sa = kSectorSin[k], ca = kSectorCos[k];
        vis += ((mask >> k) & 1u) ? 0.0 : ca * abs(sa * cn + ca * sn);
    }
    return vis;
}

// A slice of the GTAO frame: screen direction phi (0..pi). False when the normal is nearly along the slice axis.
struct AoSlice
{
    float2 dir;    // pixel space (y down)
    float uBase;   // hemisphere coordinate of the view direction (u = (h - n + pi/2) / pi at h = 0)
    float sn, cn;  // sin / cos of the normal angle n
    float projLen; // projected normal length (the slice weight)
};

bool AoSliceFrame(float phi, float3 V, float3 N, out AoSlice f)
{
    sincos(phi, f.dir.y, f.dir.x);
    float3 dirV = float3(f.dir.x, -f.dir.y, 0.0); // view space (y up)
    float3 ortho = dirV - dot(dirV, V) * V;
    float3 axis = normalize(cross(dirV, V));
    float3 projN = N - axis * dot(N, axis);
    f.projLen = length(projN);
    f.uBase = 0.5;
    f.sn = 0.0;
    f.cn = 1.0;
    if (f.projLen < 1e-4)
        return false;
    float cosN = saturate(dot(projN, V) / f.projLen); // (as P1: the same instructions, R bit for bit)
    float n = (dot(ortho, projN) >= 0.0 ? 1.0 : -1.0) * AoFastAcos(cosN); // normal angle, positive toward +dir
    f.uBase = 0.5 - n / kPi;
    sincos(n, f.sn, f.cn);
    return true;
}

// Full-range AO R (the P1 pass): Steps quadratic steps per side over [0, radiusPx] on each slice. Returns the
// visibility x slice weight sum and the weight sum. The near split does not touch it.
float2 AoIntegrate(uint2 id, float3 P, float3 V, float3 N, float radiusPx, float maxD2, float noiseSlice, float noiseStep,
    inout float loadSum)
{
    const uint slices = max(AoInfo.x, 1u), steps = max(AoInfo.y, 1u);
    float visSum = 0.0, weightSum = 0.0;
    for (uint s = 0u; s < slices; s++)
    {
        AoSlice f;
        if (!AoSliceFrame((float(s) + noiseSlice) * kPi / float(slices), V, N, f))
            continue;
        uint mask = 0u;
        [unroll] for (int side = -1; side <= 1; side += 2)
        {
            // (Batching the fetches 4 at a time gained nothing at 8 steps and cost at 6: one loop.)
            for (uint j = 0u; j < steps; j++)
            {
                float t = (float(j) + noiseStep) / float(steps);
                uint bits;
                float d2;
                if (!AoSample(id, f.dir, side, max(t * t * radiusPx, float(j) + 1.0), P, V, f.uBase, maxD2, loadSum, bits, d2))
                    break;
                mask |= bits;
            }
        }
        const float total = AoMaskVisible(0u, f.sn, f.cn);
        visSum += f.projLen * (total > 0.0 ? AoMaskVisible(mask, f.sn, f.cn) / total : 1.0);
        weightSum += f.projLen;
    }
    return float2(visSum, weightSum);
}

// Near AO for the RC split, on one extra slice per pixel at angle phi (its own IGN direction over the full half
// circle, so the blur footprint sees all directions): NearSteps samples per side, one per octave inward from 2 t0
// (jittered within it). The schedule is the same relative to the radius at every RC LOD level, so B below a level
// boundary and G above it (the same radius) come out about equal. Returns (G, B, slice weight); weight 0 = none.
float3 AoNearSlice(uint2 id, float3 P, float3 V, float3 N, float nearPx, float2 nearR2, uint nearSteps, float phi,
    float jitter, inout float loadSum)
{
    AoSlice f;
    if (!AoSliceFrame(phi, V, N, f))
        return 0.0;
    uint maskG = 0u, maskB = 0u;
    [unroll] for (int side = -1; side <= 1; side += 2)
    {
        for (uint i = 0u; i < nearSteps; i++)
        {
            uint bits;
            float d2;
            float offset = max(nearPx * exp2(-float(i)) * (0.5 + 0.5 * jitter), 1.0);
            if (!AoSample(id, f.dir, side, offset, P, V, f.uBase, nearR2.y, loadSum, bits, d2))
                break;
            maskB |= bits;
            maskG |= d2 <= nearR2.x ? bits : 0u;
        }
    }
    if (maskB == 0u) // open: no sums
        return float3(1.0, 1.0, f.projLen);
    const float total = AoMaskVisible(0u, f.sn, f.cn);
    if (!(total > 0.0))
        return float3(1.0, 1.0, f.projLen);
    float visB = AoMaskVisible(maskB, f.sn, f.cn) / total;
    float visG = maskG == maskB ? visB : (maskG == 0u ? 1.0 : AoMaskVisible(maskG, f.sn, f.cn) / total);
    return float3(visG, visB, f.projLen);
}

[numthreads(8, 8, 1)]
void CSAoMain(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= uint2(AoScreen.xy)))
        return;
    bool sky;
    float3 P = AoLoadPos(int2(id), sky);
    if (sky)
    {
        AoRawOut[id] = AoPackRaw(1.0, 0.0, 0.0);
        if (AoPad.z > 0.0)
            AoNearOut[id] = AoPackNear(1.0.xx, 0.0);
        return;
    }
    // Depth normal: per axis the shorter one-sided difference. At the screen border the clamped neighbour is the pixel
    // itself: the in-screen side then (P1 took the zero difference there, a NaN normal on the border columns / rows).
    bool s0, s1, s2, s3;
    float3 pl = AoLoadPos(int2(id) + int2(-1, 0), s0), pr = AoLoadPos(int2(id) + int2(1, 0), s1);
    float3 pu = AoLoadPos(int2(id) + int2(0, -1), s2), pd = AoLoadPos(int2(id) + int2(0, 1), s3);
    const uint2 lastPx = uint2(AoScreen.xy) - 1u;
    bool right = id.x == 0u || (id.x < lastPx.x && abs(pr.z - P.z) < abs(P.z - pl.z));
    bool down = id.y == 0u || (id.y < lastPx.y && abs(pd.z - P.z) < abs(P.z - pu.z));
    float3 dx = right ? pr - P : P - pl;
    float3 dy = down ? pd - P : P - pu;
    float3 V = normalize(-P);
    float3 N = normalize(cross(dx, dy));
    if (dot(N, V) < 0.0)
        N = -N;

    const float pxPerM = AoProj.y * 0.5 * AoScreen.y / P.z;
    float radiusPx = min(AoRadius.x * AoProj.y * 0.5 * AoScreen.y / P.z, AoRadius.y); // P1 order: R as P1 bit for bit
    if (radiusPx < 1.0)
    {
        AoRawOut[id] = AoPackRaw(1.0, P.z, 1.0);
        if (AoPad.z > 0.0)
            AoNearOut[id] = AoPackNear(1.0.xx, 1.0);
        return;
    }
    // Acceptance radii (3D distance): R = Radius, G = t0, B = 2 t0, the near ones capped at Radius. No split where RC
    // gives none (AoPad.z 0) or t0 is not inside Radius (far away): G = B = R there.
    const float2 nearR = min(AoNearRadii(length(P)), AoRadius.xx);
    const bool split = AoPad.z > 0.0 && nearR.x < AoRadius.x && AoPad.w >= 1.0;
    const float3 acceptR2 = float3(AoRadius.x, nearR) * float3(AoRadius.x, nearR);
    const float nearPx = min(nearR.y * pxPerM, AoRadius.y);
    const uint nearSteps = uint(AoPad.w);

    const float golden = 0.61803399 * float(AoInfo.z & 1023u);
    float noiseSlice = frac(AoIgn(float2(id)) + golden);
    float noiseStep = frac(AoIgn(float2(id) + float2(37.0, 17.0)) + golden);
    if (AoInfo.w & 2u) // bench only: the same directions for every pixel (cache-coherence test)
        noiseSlice = noiseStep = 0.37;
    float loadSum = 0.0; // bench only (flag bit 2): the loads without the occlusion maths

    const float2 r = AoIntegrate(id, P, V, N, radiusPx, acceptR2.x, noiseSlice, noiseStep, loadSum);
    // Near slice: angle noiseSlice * pi (the R slices take noiseSlice * pi / slices + k pi / slices), jitter noiseStep.
    float3 near = 0.0; // (an if: HLSL evaluates both sides of ?:)
    if (split)
        near = AoNearSlice(id, P, V, N, nearPx, acceptR2.yz, nearSteps, noiseSlice * kPi, noiseStep, loadSum);
    float visR = (r.y > 0.0 ? r.x / r.y : 1.0) + loadSum * 1e-30;
    // Slice weight for the blur: the mean projected normal length (GTAO weights slices by it; with one slice per
    // pixel the weighting has to happen across the blur footprint, or slices nearly along the normal, which see
    // little of the hemisphere, count as much as the rest). G / B: their slice's own; without the split G = B = R.
    float weight = r.y / float(max(AoInfo.x, 1u));
    AoRawOut[id] = AoPackRaw(visR, P.z, weight);
    // With the split every pixel gets a near value (the split blur reads them all): R where it has none of its own.
    if (AoPad.z > 0.0)
        AoNearOut[id] = near.z > 0.0 ? AoPackNear(near.xy, near.z) : AoPackNear(visR.xx, weight);
}
#endif

#if defined(AO_PASS_BLUR)
// AO_BLUR_SPLIT = 1 (g_aoBlurSplit): also the near AO (t1) into G / B. 0 (g_aoBlur): the P1 blur, G = R, B = 1.
#ifndef AO_BLUR_SPLIT
#define AO_BLUR_SPLIT 0
#endif
Texture2D<uint> AoRaw : register(t0);
#if AO_BLUR_SPLIT
Texture2D<uint> AoNear : register(t1);
groupshared float4 gsNear[12][12]; // G, B premultiplied by their slice weight, the weight
#endif
RWTexture2D<unorm float4> AoOut : register(u0);

groupshared float3 gsRaw[12][12]; // the 8x8 tile plus a 2-pixel apron: visibility, view z, slice weight

[numthreads(8, 8, 1)]
void CSAoBlur(uint2 gid : SV_GroupID, uint2 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    const int2 last = int2(AoScreen.xy) - 1;
    const int2 origin = int2(gid * 8u) - 2;
    for (uint i = gi; i < 144u; i += 64u)
    {
        int2 q = clamp(origin + int2(i % 12u, i / 12u), int2(0, 0), last);
        gsRaw[i / 12u][i % 12u] = AoUnpackRaw(AoRaw.Load(int3(q, 0)));
#if AO_BLUR_SPLIT
        float3 n = AoUnpackNear(AoNear.Load(int3(q, 0)));
        gsNear[i / 12u][i % 12u] = float4(n.xy * n.z, n.z, 0.0);
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 id = gid * 8u + tid;
    if (any(id >= uint2(AoScreen.xy)))
        return;
    float3 c = gsRaw[tid.y + 2u][tid.x + 2u];
    float v = c.x;
#if AO_BLUR_SPLIT
    float4 cn = gsNear[tid.y + 2u][tid.x + 2u];
    float2 vn = cn.xy / cn.z;
#endif
    if (c.y > 0.0)
    {
        float sum = 0.0, weights = 0.0;
#if AO_BLUR_SPLIT
        float3 sumN = 0.0; // G, B, weight
#endif
        const float tolerance = max(AoShape.z * c.y, 1e-4);
        [unroll] for (uint y = 0u; y < 5u; y++)
        {
            [unroll] for (uint x = 0u; x < 5u; x++)
            {
                float3 s = gsRaw[tid.y + y][tid.x + x];
                float d = s.y > 0.0 ? saturate(1.0 - abs(s.y - c.y) / tolerance) : 0.0;
                float w = d * s.z;
                sum += w * s.x;
                weights += w;
#if AO_BLUR_SPLIT
                sumN += d * gsNear[tid.y + y][tid.x + x].xyz;
#endif
            }
        }
        v = weights > 0.0 ? sum / weights : c.x;
#if AO_BLUR_SPLIT
        vn = sumN.z > 0.0 ? sumN.xy / sumN.z : vn;
#endif
    }
#if AO_BLUR_SPLIT
    float3 ao = lerp(1.0.xxx, pow(saturate(float3(v, vn)), AoShape.x), saturate(AoShape.y));
#else
    float3 ao = lerp(1.0, pow(saturate(v), AoShape.x), saturate(AoShape.y)).xxx;
#endif
    // Distance fade to 1 over the last quarter of FadeDistance (24-bit depth terraces far away). CSPack fades RC's
    // Vfar back to V over the same range, so a split pixel there gets V alone again.
    if (AoShape.w > 0.0 && c.y > 0.0)
        ao = lerp(ao, 1.0.xxx, saturate((c.y - 0.75 * AoShape.w) / (0.25 * AoShape.w)));
#if AO_BLUR_SPLIT
    // R = full-range AO (unpatched lit shaders, and wherever RC has no split); G = near AO within t0 (RC's lower
    // LOD level), B = within 2 t0 (upper level): the patched lit shaders blend G and B by RC's effective upper weight.
    AoOut[id] = float4(ao, 1.0);
#else
    AoOut[id] = float4(ao.x, ao.x, 1.0, 1.0); // as P1
#endif
}
#endif
