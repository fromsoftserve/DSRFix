// LVF-AO v1 (layered visibility field AO), the DSRFix port of the lvfao-lab DX12 method (docs/lvf-ao-port.md).
//
//   V = V_near(screen space, [0, LvfNearRadius)) * V_far(RC voxel clipmap, [t0, LvfFarRadius], rays in the near field's cone)
//
// CSLvfNear   (full res): ao.hlsl's CSAoMain (GTAO-frame visibility bitmask, copied, not edited there) over LvfNearRadius,
//               plus the bent normal. Writes the raw AO (V_near, t8.R before the far term), the RC near split (G / B,
//               unchanged from ao.hlsl), and two RGBA16F aux textures: (bent normal world, V_near), (normal world, view z).
// CSLvfFar    (half res): per pixel LvfFarRays rays cosine-distributed inside the visible cone (sin^2 = max(V_near, 0.005) * u),
//               stateless DDA through RcVoxOcc (4 levels x 128^3, toroidal 4x4x2 bit bricks), then temporal accumulation by
//               world reprojection (previous camera in LvfCamera).
// CSLvfResolve(full res): bilateral upsample of V_far into full-res R16F LvfFarFull (u0). With LvfSplit.z > 0.5 (the
//               no-split fold, 2026-12-02, the default since the RC split ghosted while panning) it also multiplies the
//               unshaped V_far into the raw AO (u1, AoRawIO) before the blur, so t8 carries V_near x V_far this frame
//               like GTAO / CORTAO carry full-range AO. Without the fold (old Option A) t8.R stays pure V_near.
// CSLvfDebugPos (tests only, LVF_PASS_DEBUGPOS, not in compile.py): eye-relative world position of every pixel.
//
// World space: the game's, relative to the eye ("eye-relative"): P_rel = P_abs - eye. LvfCamera is DEFAULT usage and
// written ONLY on the immediate context (ao::BeforeExecuteList), so the deferred recording of these dispatches sees the
// camera of the frame that executes them.

cbuffer AoParams : register(b0) // identical to ao.hlsl (CSAoDepth / CSAoBlur share the buffer)
{
    float4 AoScreen;   // width, height, 1 / width, 1 / height
    float4 AoProj;     // m00, m11, m22, m32 (view -> clip, D3D, depth 0..1)
    float4 AoRadius;   // near radius (m), max radius (px), thickness min (m), thickness scale (per m of depth)
    float4 AoShape;    // power, strength, blur depth tolerance (fraction of z), fade distance (m, 0 = off)
    uint4 AoInfo;      // slices, steps per side, frame, flags
    float4 AoPad;      // x: 2^-MipOffset, y: highest mip, z: RC wanted c0 cell per metre of depth (0 = no split), w: NearSteps
};

cbuffer LvfCamera : register(b1) // include/lvf_ao.h lvf::CameraCb (272 bytes)
{
    float4 LvfBasisX;      // xyz: view +x in eye-relative world; w: camera valid
    float4 LvfBasisY;      // xyz: view +y; w: previous camera valid
    float4 LvfBasisZ;      // xyz: view +z (forward)
    float4 LvfPrevW2C0;    // previous world -> clip, rows (row-vector convention): clip = P.x * r0 + P.y * r1 + P.z * r2 + r3
    float4 LvfPrevW2C1;
    float4 LvfPrevW2C2;
    float4 LvfPrevW2C3;
    float4 LvfEyeDelta;    // xyz: eye - previous eye; w: voxel grid valid
    float4 LvfEyeLocal[4]; // xyz: eye in the level's voxel units minus its origin; w: voxel size (m)
    int4 LvfOrigin[4];     // xyz: absolute voxel coordinate of the level's corner
    float4 LvfGrid;        // x: level count
};

cbuffer LvfParams : register(b2)
{
    float4 LvfRange;    // x: far radius (m), y: near radius t0 (m), z: cone ratio, w: self skip (voxels of level 0)
    float4 LvfTemporal; // x: normal offset (voxels), y: temporal blend, z: half-res width, w: half-res height
    uint4 LvfRays;      // x: rays per pixel, y: frame, z: flags (bit 0: history valid), w: max DDA steps
    float4 LvfSplit;    // x: lodOverlap, y: lvfOwnsSplit (>0.5: LVF feeds RC t27 -> split at LvfRange.y / AoRadius.x),
                        // z: fold (>0.5: CSLvfResolve multiplies V_far into the raw AO, u1), w: unused
};

static const float kPi = 3.14159265;
static const float kHalfPi = 1.57079633;
static const uint kSectors = 32u;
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

// View space -> eye-relative world (the camera basis from LvfCamera).
float3 LvfWorldRel(float3 pv)
{
    return pv.x * LvfBasisX.xyz + pv.y * LvfBasisY.xyz + pv.z * LvfBasisZ.xyz;
}

float AoIgn(float2 p)
{
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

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

// Raw AO (the same packing as ao.hlsl, so its CSAoBlur / CSAoBlurSplit read it): view z as half (bits 0-15, 0 = sky),
// visibility (16-23) and slice weight (24-31) as 8-bit unorm.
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

uint AoPackNear(float2 vis, float weight)
{
    return AoUnorm8(vis.x) | (AoUnorm8(vis.y) << 8) | (AoWeight8(weight) << 16);
}

// The RC c0 interval at eye distance z (ao.hlsl AoNearRadii): x = t0 of the lower LOD level, y = 2 t0.
float2 AoNearRadii(float z)
{
    if (!(AoPad.z > 0.0))
        return AoRadius.xx;
    const float baseCell = 1.0 / 64.0, c0Length = 1.5957691216; // rc_common.hlsl RcBaseCell, RcC0Length
    int lower = clamp(int(floor(log2(max(AoPad.z * z, 1e-12) / baseCell))), 0, 19); // rcLevelForCell
    float t0 = c0Length * baseCell * exp2(float(lower));
    return float2(t0, 2.0 * t0);
}

#if defined(LVF_PASS_NEAR)
Texture2D<float> AoDepthMips : register(t0); // view z, 0 = sky
RWTexture2D<uint> AoRawOut : register(u0);   // AoPackRaw (V_near)
RWTexture2D<uint> AoNearOut : register(u1);  // AoPackNear (G / B), only with the split (AoPad.z > 0)
RWTexture2D<float4> LvfAux0 : register(u2);  // bent normal (eye-relative world), V_near
RWTexture2D<float4> LvfAux1 : register(u3);  // normal (eye-relative world), view z (0 = sky)

float3 AoLoadPos(int2 p, out bool sky)
{
    p = clamp(p, int2(0, 0), int2(AoScreen.xy) - 1);
    float z = AoDepthMips.Load(int3(p, 0));
    sky = !(z > 0.0);
    return AoViewPos(float2(p) + 0.5, sky ? 1e6 : z);
}

bool AoSample(uint2 id, float2 dir, int side, float offset, float3 P, float3 V, float uBase, float maxD2,
    out uint bits, out float d2)
{
    bits = 0u;
    d2 = 0.0;
    float2 spx = float2(id) + 0.5 + float(side) * dir * offset;
    if (any(spx < 0.0) || any(spx >= AoScreen.xy))
        return false;
    uint mip = min(uint(max(int(asuint(offset * AoPad.x) >> 23) - 127, 0)), uint(AoPad.y));
    int2 q = min(int2(spx) >> mip, max(int2(AoScreen.xy) >> mip, int2(1, 1)) - 1);
    float sz = AoDepthMips.Load(int3(q, mip));
    if (!(sz > 0.0))
        return true;
    float3 S = AoViewPos((float2(q) + 0.5) * float(1u << mip), sz);
    float3 delta = S - P;
    d2 = dot(delta, delta);
    if (d2 > maxD2 || d2 < 1e-10)
        return true;
    float thickness = AoRadius.z + AoRadius.w * S.z;
    float3 back = delta - V * thickness;
    float2 c = float2(dot(delta, V) * rsqrt(d2), dot(back, V) * rsqrt(max(dot(back, back), 1e-10)));
    float2 u = saturate(AoFastAcos2(clamp(c, -1.0, 1.0)) * (float(side) / kPi) + uBase);
    bits = side > 0 ? AoSectors(u.x, u.y) : AoSectors(u.y, u.x);
    return true;
}

// Cosine-weighted visible part of a slice's hemisphere (ao.hlsl AoMaskVisible).
float AoMaskVisibleScalar(uint mask, float sn, float cn)
{
    float vis = 0.0;
    [unroll] for (uint k = 0u; k < kSectors; k++)
    {
        float s = kSectorSin[k] * cn + kSectorCos[k] * sn; // sin(alpha + n)
        vis += ((mask >> k) & 1u) ? 0.0 : kSectorCos[k] * abs(s);
    }
    return vis;
}

// Same cosine-weighted visibility plus the visible sectors' mean direction in the slice basis:
// bent.x along V, bent.y along the slice's in-plane axis (the angle alpha + n from V).
float AoMaskVisibleBent(uint mask, float sn, float cn, out float2 bent)
{
    float vis = 0.0;
    bent = 0.0;
    [unroll] for (uint k = 0u; k < kSectors; k++)
    {
        float sa = kSectorSin[k], ca = kSectorCos[k];
        float s = sa * cn + ca * sn; // sin(alpha + n)
        float c = ca * cn - sa * sn; // cos(alpha + n)
        float w = ((mask >> k) & 1u) ? 0.0 : ca * abs(s);
        vis += w;
        bent += w * float2(c, s);
    }
    return vis;
}

struct AoSlice
{
    float2 dir;    // pixel space (y down)
    float3 ortho;  // the slice's unit in-plane axis perpendicular to V, view space
    float uBase;
    float sn, cn;
    float projLen;
};

bool AoSliceFrame(float phi, float3 V, float3 N, out AoSlice f)
{
    sincos(phi, f.dir.y, f.dir.x);
    float3 dirV = float3(f.dir.x, -f.dir.y, 0.0);
    float3 ortho = dirV - dot(dirV, V) * V;
    float3 axis = normalize(cross(dirV, V));
    float3 projN = N - axis * dot(N, axis);
    f.projLen = length(projN);
    f.uBase = 0.5;
    f.sn = 0.0;
    f.cn = 1.0;
    f.ortho = normalize(ortho);
    if (f.projLen < 1e-4)
        return false;
    float cosN = saturate(dot(projN, V) / f.projLen);
    float n = (dot(ortho, projN) >= 0.0 ? 1.0 : -1.0) * AoFastAcos(cosN);
    f.uBase = 0.5 - n / kPi;
    sincos(n, f.sn, f.cn);
    return true;
}

// ao.hlsl AoIntegrate over LvfNearRadius, plus the bent direction (view space, slice weighted). Returns the
// visibility x slice weight sum and the weight sum.
float2 AoIntegrate(uint2 id, float3 P, float3 V, float3 N, float radiusPx, float maxD2, float noiseSlice,
    float noiseStep, inout float3 bentV)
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
            for (uint j = 0u; j < steps; j++)
            {
                float t = (float(j) + noiseStep) / float(steps);
                uint bits;
                float d2;
                if (!AoSample(id, f.dir, side, max(t * t * radiusPx, float(j) + 1.0), P, V, f.uBase, maxD2, bits, d2))
                    break;
                mask |= bits;
            }
        }
        float2 b1;
        const float total = AoMaskVisibleScalar(0u, f.sn, f.cn);
        const float vis = AoMaskVisibleBent(mask, f.sn, f.cn, b1);
        visSum += f.projLen * (total > 0.0 ? vis / total : 1.0);
        weightSum += f.projLen;
        bentV += f.projLen * (b1.x * V + b1.y * f.ortho);
    }
    return float2(visSum, weightSum);
}

float3 AoNearSlice(uint2 id, float3 P, float3 V, float3 N, float nearPx, float2 nearR2, uint nearSteps, float phi,
    float jitter)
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
            if (!AoSample(id, f.dir, side, offset, P, V, f.uBase, nearR2.y, bits, d2))
                break;
            maskB |= bits;
            maskG |= d2 <= nearR2.x ? bits : 0u;
        }
    }
    if (maskB == 0u)
        return float3(1.0, 1.0, f.projLen);
    const float total = AoMaskVisibleScalar(0u, f.sn, f.cn);
    if (!(total > 0.0))
        return float3(1.0, 1.0, f.projLen);
    float visB = AoMaskVisibleScalar(maskB, f.sn, f.cn) / total;
    float visG = maskG == maskB ? visB : (maskG == 0u ? 1.0 : AoMaskVisibleScalar(maskG, f.sn, f.cn) / total);
    return float3(visG, visB, f.projLen);
}

void LvfWriteAux(uint2 id, float3 Bv, float3 Nv, float vn, float z)
{
    LvfAux0[id] = float4(LvfWorldRel(Bv), vn);
    LvfAux1[id] = float4(LvfWorldRel(Nv), z);
}

[numthreads(8, 8, 1)]
void CSLvfNear(uint2 id : SV_DispatchThreadID)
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
        LvfAux0[id] = float4(0.0, 0.0, 1.0, 1.0);
        LvfAux1[id] = 0.0;
        return;
    }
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
    float radiusPx = min(AoRadius.x * AoProj.y * 0.5 * AoScreen.y / P.z, AoRadius.y);
    if (radiusPx < 1.0)
    {
        AoRawOut[id] = AoPackRaw(1.0, P.z, 1.0);
        if (AoPad.z > 0.0)
            AoNearOut[id] = AoPackNear(1.0.xx, 1.0);
        LvfWriteAux(id, N, N, 1.0, P.z);
        return;
    }
    const float2 nearR = min(AoNearRadii(length(P)), AoRadius.xx);
    const bool rcRatioSplit = AoPad.z > 0.0 && !(LvfSplit.y > 0.5) && nearR.x < AoRadius.x && AoPad.w >= 1.0;
    const float3 acceptR2 = float3(AoRadius.x, nearR) * float3(AoRadius.x, nearR);
    const float nearPx = min(nearR.y * pxPerM, AoRadius.y);
    const uint nearSteps = uint(AoPad.w);

    const float golden = 0.61803399 * float(AoInfo.z & 1023u);
    float noiseSlice = frac(AoIgn(float2(id)) + golden);
    float noiseStep = frac(AoIgn(float2(id) + float2(37.0, 17.0)) + golden);

    float3 bentV = 0.0;
    const float2 r = AoIntegrate(id, P, V, N, radiusPx, acceptR2.x, noiseSlice, noiseStep, bentV);
    float3 near = 0.0;
    if (rcRatioSplit)
        near = AoNearSlice(id, P, V, N, nearPx, acceptR2.yz, nearSteps, noiseSlice * kPi, noiseStep);
    float visR = r.y > 0.0 ? r.x / r.y : 1.0;
    float weight = r.y / float(max(AoInfo.x, 1u));
    AoRawOut[id] = AoPackRaw(visR, P.z, weight);
    if (AoPad.z > 0.0)
        AoNearOut[id] = near.z > 0.0 ? AoPackNear(near.xy, near.z) : AoPackNear(visR.xx, weight);
    const float bl = length(bentV);
    // Fully occluded or no slice: the normal.
    float3 B = bl > 1e-5 ? bentV / bl : N;
    LvfWriteAux(id, B, N, visR, P.z);
}
#endif

#if defined(LVF_PASS_FAR)
Texture2D<float> AoDepthMips : register(t0);
Texture2D<float4> LvfAux0T : register(t1);
Texture2D<float4> LvfAux1T : register(t2);
ByteAddressBuffer LvfOcc : register(t3);
Texture2D<float2> LvfHist : register(t4); // previous (V_far, view z)
RWTexture2D<float2> LvfFarOut : register(u0);

bool LvfOccupied(uint level, int3 absCell)
{
    uint3 t = uint3(absCell & 127);
    uint word = level * 65536u + ((t.z >> 1) * 32u + (t.y >> 2)) * 32u + (t.x >> 2);
    uint bit = ((t.z & 1u) * 4u + (t.y & 3u)) * 4u + (t.x & 3u);
    return ((LvfOcc.Load(word * 4u) >> bit) & 1u) != 0u;
}

// Stateless DDA: at each step the finest level (>= the one the cone wants) that contains the point with a 1-voxel margin
// is tested, then the ray moves to that cell's exit. 1 = open (or beyond the grid / R_far), < 1 = hit (fading over the last
// quarter of R_far).
float LvfTrace(float3 o, float3 d, float tStart, float tEnd)
{
    const uint levels = max(uint(LvfGrid.x), 1u);
    const float v0 = LvfEyeLocal[0].w;
    float t = tStart;
    for (uint i = 0u; i < LvfRays.w && t < tEnd; i++)
    {
        float3 p = o + d * t;
        uint level = min(uint(max(log2(max(t * LvfRange.z, v0) / v0), 0.0)), levels - 1u);
        float3 local = 0.0;
        float size = v0;
        bool found = false;
        for (uint l = level; l < levels && !found; l++)
        {
            size = LvfEyeLocal[l].w;
            local = LvfEyeLocal[l].xyz + p / size;
            if (all(local >= 1.0) && all(local < 127.0))
            {
                found = true;
                level = l;
            }
        }
        if (!found)
            return 1.0;
        int3 cell = int3(floor(local));
        if (LvfOccupied(level, cell + LvfOrigin[level].xyz))
            return 1.0 - saturate((tEnd - t) / (0.25 * tEnd));
        float3 fr = local - float3(cell);
        float3 toEdge = float3(d.x > 0.0 ? 1.0 - fr.x : fr.x, d.y > 0.0 ? 1.0 - fr.y : fr.y, d.z > 0.0 ? 1.0 - fr.z : fr.z);
        float3 tAxis = toEdge * size / max(abs(d), 1e-5);
        t += max(min(tAxis.x, min(tAxis.y, tAxis.z)), 0.0) + 0.002 * size;
    }
    return 1.0;
}

[numthreads(8, 8, 1)]
void CSLvfFar(uint2 id : SV_DispatchThreadID)
{
    const uint2 halfRes = uint2(LvfTemporal.zw);
    if (any(id >= halfRes))
        return;
    // One of the 2x2 full-res pixels of this half-res texel, rotating over the frames.
    static const uint2 kOffsets[4] = { uint2(0, 0), uint2(1, 1), uint2(1, 0), uint2(0, 1) };
    const uint2 fullPx = min(id * 2u + kOffsets[(LvfRays.y + (id.x & 1u) * 2u + (id.y & 1u)) & 3u], uint2(AoScreen.xy) - 1u);
    const float z = AoDepthMips.Load(int3(fullPx, 0));
    if (!(z > 0.0))
    {
        LvfFarOut[id] = float2(1.0, 0.0);
        return;
    }
    const float4 a0 = LvfAux0T.Load(int3(fullPx, 0));
    const float4 a1 = LvfAux1T.Load(int3(fullPx, 0));
    const float vn = a0.w;
    const float farR = LvfRange.x;
    const bool ok = LvfBasisX.w > 0.5 && LvfEyeDelta.w > 0.5 && farR > LvfRange.y;
    const float3 Pv = AoViewPos(float2(fullPx) + 0.5, z);
    const float3 Pw = LvfWorldRel(Pv);
    float cur = 1.0;
    if (ok)
    {
        const float3 N = a1.xyz, B = a0.xyz;
        // The start level: the finest level that contains the surface point with a 1-voxel margin. NormalOffset and
        // SelfSkip are in voxels of THAT level (far from the eye the finest cells holding the point are coarse, and
        // an offset of 1.5 level-0 voxels would stay inside the surface's own cell). Outside the top level: open.
        const uint levels = max(uint(LvfGrid.x), 1u);
        uint sl = levels;
        for (uint l = 0u; l < levels && sl == levels; l++)
        {
            const float3 loc = LvfEyeLocal[l].xyz + Pw / LvfEyeLocal[l].w;
            if (all(loc >= 1.0) && all(loc < 127.0))
                sl = l;
        }
        const float vs = LvfEyeLocal[min(sl, levels - 1u)].w;
        const float3 o = Pw + N * (LvfTemporal.x * vs);
        // RC near split active for this pixel (same test as CSLvfNear): blend t0..2*t0 with the exact rcLodUpperWeight
        // formula from rc_common.hlsl / rc_merge_common.hlsl so the far field begins exactly where the near field ends.
        // When LvfSplit.y > 0.5, LVF owns both near and far (replacing RC V/V0), so keep farStart = LvfRange.y (effNearR).
        float farStart = LvfRange.y;
        const float eyeDist = length(Pv);
        const float2 nearR = AoNearRadii(eyeDist);
        if (AoPad.z > 0.0 && !(LvfSplit.y > 0.5) && AoPad.w >= 1.0 && nearR.x < AoRadius.x)
        {
            const float baseCell = 1.0 / 64.0;
            const float wanted = max(AoPad.z * eyeDist, 1e-12);
            const int lower = clamp(int(floor(log2(wanted / baseCell))), 0, 19);
            const float f = saturate(log2(wanted / baseCell) - float(lower));
            const float wUpper = LvfSplit.x > 0.0 ? saturate((f - (1.0 - LvfSplit.x)) / LvfSplit.x) : 0.0;
            farStart = lerp(min(nearR.x, AoRadius.x), min(nearR.y, AoRadius.x), wUpper);
        }
        const float tStart = max(farStart, LvfRange.w * vs);
        // Onb around B (Duff et al.).
        const float sg = B.z >= 0.0 ? 1.0 : -1.0;
        const float ba = -1.0 / (sg + B.z), bb = B.x * B.y * ba;
        const float3 T1 = float3(1.0 + sg * B.x * B.x * ba, sg * bb, -sg * B.x);
        const float3 T2 = float3(bb, sg + B.y * B.y * ba, -B.y);
        const float2 xi = frac(float2(AoIgn(float2(fullPx)), AoIgn(float2(fullPx) + float2(37.0, 17.0))) +
            float(LvfRays.y) * float2(0.7548776662, 0.5698402910));
        const uint rays = clamp(LvfRays.x, 1u, 4u);
        const float coneV = max(vn, 0.005);
        float sum = 0.0;
        for (uint k = 0u; k < rays && sl < levels; k++)
        {
            float u1 = frac(xi.x + float(k) / float(rays));
            float u2 = frac(xi.y + float(k) * 0.6180339887);
            float st = sqrt(saturate(coneV * u1)), ct = sqrt(saturate(1.0 - coneV * u1));
            float psi = 2.0 * kPi * u2;
            float3 d = normalize(B * ct + (T1 * cos(psi) + T2 * sin(psi)) * st);
            // Below the surface: not an occluder of this hemisphere.
            sum += dot(d, N) > 0.02 ? LvfTrace(o, d, tStart, farR) : 1.0;
        }
        cur = sl < levels ? sum / float(rays) : 1.0;
    }
    float result = cur;
    if ((LvfRays.z & 1u) != 0u && LvfBasisY.w > 0.5)
    {
        const float3 Pp = Pw + LvfEyeDelta.xyz;
        const float4 c = Pp.x * LvfPrevW2C0 + Pp.y * LvfPrevW2C1 + Pp.z * LvfPrevW2C2 + LvfPrevW2C3;
        if (c.w > 1e-3)
        {
            const float2 ndc = c.xy / c.w;
            const float2 hp = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * AoScreen.xy * 0.5 - 0.5;
            const int2 h0 = int2(floor(hp));
            const float2 fr = hp - float2(h0);
            float acc = 0.0, wsum = 0.0;
            [unroll] for (uint k = 0u; k < 4u; k++)
            {
                int2 q = h0 + int2(k & 1u, k >> 1u);
                if (any(q < 0) || any(q >= int2(halfRes)))
                    continue;
                float2 h = LvfHist.Load(int3(q, 0));
                float w = ((k & 1u) ? fr.x : 1.0 - fr.x) * ((k >> 1u) ? fr.y : 1.0 - fr.y);
                if (h.y > 0.0 && abs(h.y - c.w) < 0.05 * c.w)
                {
                    acc += w * h.x;
                    wsum += w;
                }
            }
            if (wsum > 0.05)
                result = lerp(acc / wsum, cur, LvfTemporal.y);
        }
    }
    LvfFarOut[id] = float2(result, z);
}
#endif

#if defined(LVF_PASS_RESOLVE)
Texture2D<float2> LvfFarIn : register(t0);    // half-res V_far, viewZ
Texture2D<float> AoDepthMips : register(t1);  // full-res linear viewZ mip 0
RWTexture2D<float> LvfFarFull : register(u0); // full-res filtered V_far for RC t27 (1 = open / sky)
RWTexture2D<uint> AoRawIO : register(u1);      // fold only (LvfSplit.z): the near pass's raw AO, V_near -> V_near x V_far

[numthreads(8, 8, 1)]
void CSLvfResolve(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= uint2(AoScreen.xy)))
        return;
    const float z = AoDepthMips.Load(int3(id, 0));
    if (!(z > 0.0))
    {
        LvfFarFull[id] = 1.0;
        return;
    }
    const int2 halfLast = int2(LvfTemporal.zw) - 1;
    const float2 u = (float2(id) + 0.5) * 0.5 - 0.5;
    const int2 i0 = int2(floor(u));
    float acc = 0.0, wSum = 0.0;
    [unroll] for (uint k2 = 0u; k2 < 16u; k2++)
    {
        const int2 o = i0 - 1 + int2(k2 & 3u, k2 >> 2u);
        const float2 f = LvfFarIn.Load(int3(clamp(o, int2(0, 0), halfLast), 0));
        if (f.y > 0.0 && abs(f.y - z) < 0.10 * z)
        {
            const float2 dd = abs(float2(o) - u);
            const float ws = saturate(1.0 - dd.x * 0.5) * saturate(1.0 - dd.y * 0.5) + 1e-3;
            const float w = ws * saturate(1.0 - abs(f.y - z) / (0.10 * z));
            acc += w * f.x;
            wSum += w;
        }
    }
    float v = 1.0;
    if (wSum > 1e-4)
    {
        v = acc / wSum;
    }
    else
    {
        float bestDz = 1e30;
        [unroll] for (uint k = 0u; k < 4u; k++)
        {
            const int2 q = clamp(i0 + int2(k & 1u, k >> 1u), int2(0, 0), halfLast);
            const float2 f = LvfFarIn.Load(int3(q, 0));
            if (f.y > 0.0)
            {
                const float dz = abs(f.y - z);
                if (dz < bestDz)
                {
                    bestDz = dz;
                    v = f.x;
                }
            }
        }
    }
    float shaped = lerp(1.0, pow(saturate(v), AoShape.x), AoShape.y);
    LvfFarFull[id] = saturate(shaped);
    if (LvfSplit.z > 0.5)
    {
        // Unshaped: CSAoBlur applies Power / Strength / FadeDistance to the product.
        const float3 raw = AoUnpackRaw(AoRawIO[id]);
        AoRawIO[id] = AoPackRaw(raw.x * saturate(v), raw.y, raw.z);
    }
}
#endif

#if defined(LVF_PASS_DEBUGPOS)
Texture2D<float> AoDepthMips : register(t0);
RWTexture2D<float4> LvfDebugOut : register(u0); // eye-relative world position, view z

[numthreads(8, 8, 1)]
void CSLvfDebugPos(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= uint2(AoScreen.xy)))
        return;
    float z = AoDepthMips.Load(int3(id, 0));
    LvfDebugOut[id] = z > 0.0 ? float4(LvfWorldRel(AoViewPos(float2(id) + 0.5, z)), z) : 0.0;
}
#endif
