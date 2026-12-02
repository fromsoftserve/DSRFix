// Split RC tracer: voxel clipmap passes (docs/rc-tracer.md §2-4, §7).
//   GSVoxelize / PSVoxelize (RC_PASS_VOXELIZE): replay of the game's sun-shadow caster draws. The GS recovers
//       camera-relative world positions (inverse game VP), projects each triangle on its dominant axis into every
//       level it touches (128x128 viewport, one pixel per voxel), dilates it for conservative coverage, and the PS
//       ORs the voxel bits (with the triangle's depth span) into RcVoxOcc.
//   CSVoxelClear  (RC_PASS_VOXEL_CLEAR): zero bricks whose texel now maps to a newly exposed absolute brick.
//   CSVoxelInject (RC_PASS_VOXEL_INJECT): visible static pixels set occupancy and blend lit colour + normal.
//   CSVoxelUpdate (RC_PASS_VOXEL_UPDATE): amortised carve / gradient normal / sun visibility over occupied voxels.
//   CSLightList   (RC_PASS_LIGHT_LIST): compact the clustered lights referenced this frame into RcLightList.

#if defined(RC_PASS_VOXELIZE)
#include "rc_voxel_frame.hlsl"

cbuffer RcCasterCamera : register(b0)
{
    int4 RcCasterCell;   // xyz floor(camAbs / voxelSize0) (CPU double), w 1 = thin caster (no GS dilation)
    float4 RcCasterFrac; // xyz camAbs / voxelSize0 - cell, in [0, 1)
};
// The game's caster VS $Globals: gVC_WorldViewClipMtx rows, clip[i] = dot(row[i], world) (pshadow-verified).
cbuffer GameVS : register(b1)
{
    float4 gVP[4];
};
RWByteAddressBuffer RcVoxOccW : register(u0); // PS UAV slot 0 (no render targets bound)
RWByteAddressBuffer RcVoxRadW : register(u1); // PS UAV slot 1: aux replay-history bit (RcAuxReplayNew)

struct VSOut { float4 pos : SV_Position; };
struct GSOut
{
    float4 pos : SV_Position;
    float3 local : TEXCOORD0;               // level-local voxel coordinates
    nointerpolation float4 box : TEXCOORD1; // triangle 2D AABB in pixels (+0.5 px)
    nointerpolation float2 range : TEXCOORD2; // depth-axis range of the original triangle
    nointerpolation uint2 info : TEXCOORD3; // x level, y dominant axis
    // Triangle edge lines in pixels, outward unit normal xy and offset z (dot(n, p) + z > 0 outside). The PS keeps a
    // pixel unless its square lies entirely outside one edge. Pass-through (0, 0, -1) when the GS emits the triangle.
    nointerpolation float3 edge0 : TEXCOORD4;
    nointerpolation float3 edge1 : TEXCOORD5;
    nointerpolation float3 edge2 : TEXCOORD6;
};

float4x4 rcInverse(float4x4 m)
{
    float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
    float b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
    float b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    float4x4 r;
    r[0] = float4(a11 * b11 - a12 * b10 + a13 * b09, a02 * b10 - a01 * b11 - a03 * b09,
                  a31 * b05 - a32 * b04 + a33 * b03, a22 * b04 - a21 * b05 - a23 * b03);
    r[1] = float4(a12 * b08 - a10 * b11 - a13 * b07, a00 * b11 - a02 * b08 + a03 * b07,
                  a32 * b02 - a30 * b05 - a33 * b01, a20 * b05 - a22 * b02 + a23 * b01);
    r[2] = float4(a10 * b10 - a11 * b08 + a13 * b06, a01 * b08 - a00 * b10 - a03 * b06,
                  a30 * b04 - a31 * b02 + a33 * b00, a21 * b02 - a20 * b04 - a23 * b00);
    r[3] = float4(a11 * b07 - a10 * b09 - a12 * b06, a00 * b09 - a01 * b07 + a02 * b06,
                  a31 * b01 - a30 * b03 - a32 * b00, a20 * b03 - a21 * b01 + a22 * b00);
    return r / det;
}

// (a, b, c) = the two plane axes and the dominant (depth) axis k.
float3 rcSwz(float3 v, uint k) { return k == 0u ? v.yzx : (k == 1u ? v.zxy : v.xyz); }
int3 rcUnswz(int3 v, uint k) { return k == 0u ? v.zxy : (k == 1u ? v.yzx : v.xyz); }
float rcCross2(float2 a, float2 b) { return a.x * b.y - a.y * b.x; }

[maxvertexcount(16)]
void GSVoxelize(triangle VSOut v[3], inout TriangleStream<GSOut> stream)
{
    float4x4 inv = rcInverse(float4x4(gVP[0], gVP[1], gVP[2], gVP[3]));
    float3 u[3];
    [unroll] for (uint i = 0u; i < 3u; i++)
    {
        float4 w = mul(inv, v[i].pos);
        u[i] = (w.xyz / w.w) / RcVoxSize.x + RcCasterFrac.xyz; // level-0 voxel units relative to RcCasterCell
    }
    float3 nrm = cross(u[1] - u[0], u[2] - u[0]);
    if (!all(abs(nrm) < 1e30) || dot(nrm, nrm) < 1e-20)
        return;
    float3 an = abs(nrm);
    uint k = an.x >= an.y && an.x >= an.z ? 0u : (an.y >= an.z ? 1u : 2u);
    float3 ns = rcSwz(nrm, k);
    uint levels = rcVoxLevels();
    [unroll] for (uint level = 0u; level < 4u; level++)
    {
        if (level >= levels)
            break;
        float scale = 1.0 / float(1u << level);
        float3 shift = float3(RcCasterCell.xyz - (RcVoxOrigin[level].xyz << level));
        float3 p0 = (u[0] + shift) * scale, p1 = (u[1] + shift) * scale, p2 = (u[2] + shift) * scale;
        float3 lo = min(p0, min(p1, p2)), hi = max(p0, max(p1, p2));
        if (any(hi < 0.0) || any(lo >= float(RcVoxResI)))
            continue;
        float3 s0 = rcSwz(p0, k), s1 = rcSwz(p1, k), s2 = rcSwz(p2, k);
        float2 q[3] = { s0.xy, s1.xy, s2.xy };
        float area = rcCross2(q[1] - q[0], q[2] - q[0]);
        if (abs(area) < 1e-10)
            continue;
        float orient = area > 0.0 ? 1.0 : -1.0;
        // Outward edge normals (edge e goes q[e] -> q[e + 1]).
        float2 en[3];
        [unroll] for (uint e = 0u; e < 3u; e++)
        {
            float2 d = q[(e + 1u) % 3u] - q[e];
            en[e] = orient * normalize(float2(d.y, -d.x));
        }
        float4 box = float4(min(s0.xy, min(s1.xy, s2.xy)) - 0.5, max(s0.xy, max(s1.xy, s2.xy)) + 0.5);
        float2 range = float2(min(s0.z, min(s1.z, s2.z)), max(s0.z, max(s1.z, s2.z)));
        GSOut o;
        o.box = box;
        o.range = range;
        o.info = uint2(level, k);
        o.edge0 = o.edge1 = o.edge2 = float3(0.0, 0.0, -1.0);
        o.local = float3(0.0, 0.0, 0.0);
        o.pos = float4(0.0, 0.0, 0.0, 0.0);
        // 11_0 fallback (no conservative raster, not a thin caster): emit the triangle's AABB (+0.5 px) as a quad and
        // let the PS drop pixels whose square misses the triangle (exact edge test). Vertex-miter dilation could not
        // widen slivers at their acute tips (rc_harness tracer-voxelize finding 3).
        if (RcVoxSize.w < 0.5 && RcCasterCell.w == 0)
        {
            o.edge0 = float3(en[0], -dot(en[0], q[0]));
            o.edge1 = float3(en[1], -dot(en[1], q[1]));
            o.edge2 = float3(en[2], -dot(en[2], q[2]));
            [unroll] for (uint j = 0u; j < 4u; j++)
            {
                float2 a = float2((j & 1u) != 0u ? box.z : box.x, (j & 2u) != 0u ? box.w : box.y);
                float c = s0.z - (ns.x * (a.x - s0.x) + ns.y * (a.y - s0.y)) / ns.z;
                float3 sw = float3(a, c);
                o.local = k == 0u ? sw.zxy : (k == 1u ? sw.yzx : sw.xyz);
                o.pos = float4(a.x / 64.0 - 1.0, 1.0 - a.y / 64.0, 0.5, 1.0);
                stream.Append(o);
            }
            stream.RestartStrip();
            continue;
        }
        [unroll] for (uint j = 0u; j < 3u; j++)
        {
            float2 nPrev = en[(j + 2u) % 3u], nCur = en[j];
            float2 off = (nPrev + nCur) / max(1.0 + dot(nPrev, nCur), 1e-3);
            float len = length(off);
            // Only reached without dilation: RcVoxSize.w = 1 (conservative raster, FL 11.3+/12_x) or RcCasterCell.w = 1
            // (alpha-tested caster replayed with a centre-sampled rasterizer, AlphaCasters=1, so blades thinner than a
            // voxel rarely mark one). The 11_0 dilation path emits an AABB quad above.
            off *= 0.0;
            float2 a = q[j] + off;
            // Third coordinate from the triangle's plane: ns . (P - s0) = 0.
            float c = s0.z - (ns.x * (a.x - s0.x) + ns.y * (a.y - s0.y)) / ns.z;
            o.local = float3(0.0, 0.0, 0.0);
            float3 sw = float3(a, c);
            o.local = k == 0u ? sw.zxy : (k == 1u ? sw.yzx : sw.xyz);
            o.pos = float4(a.x / 64.0 - 1.0, 1.0 - a.y / 64.0, 0.5, 1.0);
            stream.Append(o);
        }
        stream.RestartStrip();
    }
}

void PSVoxelize(GSOut i)
{
    uint k = i.info.y, level = i.info.x;
    float c = rcSwz(i.local, k).z;
    // Derivatives first, in uniform flow: after a return of a quad partner (the AABB clip below) they are undefined
    // (FXC places deriv_rt*_coarse after the ret). Depth span over the pixel square: the plane's depth varies by
    // |dc/dx| + |dc/dy| across it, so the half-span is 0.5 * (|ddx| + |ddy|) (max() misses walls tilted on two axes).
    float dc = 0.5 * (abs(ddx(c)) + abs(ddy(c)));
    float2 px = i.pos.xy;
    bool inside = all(px >= i.box.xy) && all(px <= i.box.zw);
    // Pixel square vs triangle edges (pass-through edges never reject): outside if the centre is further than the
    // square's half-extent along the edge normal.
    inside = inside && dot(i.edge0.xy, px) + i.edge0.z <= 0.5 * (abs(i.edge0.x) + abs(i.edge0.y)) + 1e-4;
    inside = inside && dot(i.edge1.xy, px) + i.edge1.z <= 0.5 * (abs(i.edge1.x) + abs(i.edge1.y)) + 1e-4;
    inside = inside && dot(i.edge2.xy, px) + i.edge2.z <= 0.5 * (abs(i.edge2.x) + abs(i.edge2.y)) + 1e-4;
    float cLo = clamp(c - dc, i.range.x, i.range.y), cHi = clamp(c + dc, i.range.x, i.range.y);
    int z0 = int(floor(cLo)), z1 = inside ? min(int(floor(cHi)), z0 + 3) : z0 - 1;
    int2 ab = int2(floor(px));
    [loop] for (int z = z0; z <= z1; z++)
    {
        int3 cell = rcUnswz(int3(ab, z), k);
        if (!rcVoxInside(cell))
            continue;
        uint3 t = rcVoxTexel(RcVoxOrigin[level].xyz + cell);
        // Occupancy persists, so a re-replayed static caster finds its bits already set: a plain read skips the
        // atomic then (a racing reader at worst issues a redundant OR).
        uint addr = 4u * rcVoxWord(level, t), bit = 1u << rcVoxBit(t);
        if ((RcVoxOccW.Load(addr) & bit) == 0u)
            RcVoxOccW.InterlockedOr(addr, bit);
        // Mark "replayed since the last update sweep" so carve leaves it alone (RcAuxReplayMask).
        uint auxAddr = 8u * rcVoxIndex(level, t) + 4u;
        if ((RcVoxRadW.Load(auxAddr) & RcAuxReplayNew) == 0u)
            RcVoxRadW.InterlockedOr(auxAddr, RcAuxReplayNew);
    }
}

#elif defined(RC_PASS_VOXEL_CLEAR)
#include "rc_voxel_frame.hlsl"

RWByteAddressBuffer RcVoxOccW : register(u0);
RWByteAddressBuffer RcVoxRadW : register(u1);

[numthreads(64, 1, 1)]
void CSVoxelClear(uint3 id : SV_DispatchThreadID)
{
    uint level = id.x / RcVoxLevelWords;
    if (level >= rcVoxLevels())
        return;
    uint w = id.x & (RcVoxLevelWords - 1u);
    uint3 tex = rcVoxWordTexel(w);
    int3 now = rcVoxAbsOfTexel(tex, RcVoxOrigin[level].xyz) - RcVoxOldOrigin[level].xyz;
    if (all(now >= 0) && all(now < RcVoxResI))
        return; // the same absolute brick as last frame
    RcVoxOccW.Store(4u * id.x, 0u);
    [loop] for (uint b = 0u; b < 32u; b++)
        RcVoxRadW.Store2(8u * rcVoxIndex(level, tex + rcVoxBitOffset(b)), uint2(0u, 0u));
}

#elif defined(RC_PASS_VOXEL_INJECT)
#include "rc_frame.hlsl"
#include "rc_voxel_frame.hlsl"

Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float2> RcObjectMotion : register(t2);
Texture2D<float4> RcColor : register(t3);
RWByteAddressBuffer RcVoxOccW : register(u0);
RWByteAddressBuffer RcVoxRadW : register(u1);

#define RC_HIZ RcDepth
#define RC_COLOR RcColor
#define RC_VOX_OCC RcVoxOccW
#define RC_VOX_RAD RcVoxRadW
#define RC_LIGHTS RcVoxOccW
#include "rc_trace.hlsl"

[numthreads(8, 8, 1)]
void CSVoxelInject(uint3 id : SV_DispatchThreadID)
{
    uint f = RcTrFrame.x;
    uint2 q = id.xy;
    uint2 p = q * 2u + uint2(f & 1u, (f >> 1) & 1u);
    if (any(p >= RcScreen.xy))
        return;
    float d = RcDepth.Load(int3(p, 0));
    if (!(d > 0.0) || !(d < 1.0))
        return;
    if ((RcFrameInfo.z & RcFlagObjectMotion) != 0u && RcObjectMotion.Load(int3(p, 0)).x < 1.0)
        return;
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(z > 0.0) || z > RcParams.x)
        return;
    float3 rel = rcWorldFromDepth(p, d);
    if (any(isnan(rel)) || any(isinf(rel)))
        return;
    float3 n = float3(0.0, 0.0, 0.0);
    if ((RcFrameInfo.z & RcFlagGBuffer) != 0u)
    {
        float4 g = RcGBuffer.Load(int3(p, 0));
        if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.25)
            n = normalize(g.xyz);
    }
    if (dot(n, n) < 0.5)
        n = rcDepthNormal(RcDepth, p, rel);
    float3 col = min(rcSanitize(RcColor.Load(int3(p, 0)).rgb), RcMaxRayRadiance);
    uint slot = f >> 2;
    uint levels = rcVoxLevels();
    [loop] for (uint level = 0u; level < levels; level++)
    {
        uint m = (1u << level) - 1u;
        uint sel = (q.x & m) | ((q.y & m) << level);
        if (sel != (slot & ((1u << (2u * level)) - 1u)))
            continue;
        float size = rcVoxSizeOf(level);
        int3 cell = int3(floor(rcVoxLocal(rel - n * (0.25 * size), level)));
        if (!rcVoxInside(cell))
            continue;
        uint3 t = rcVoxTexel(rcVoxAbs(cell, level));
        if ((RcTrFrame.w & RcTrFlagInjectOcc) != 0u && z >= rcTrInjectOccMin())
            RcVoxOccW.InterlockedOr(4u * rcVoxWord(level, t), 1u << rcVoxBit(t));
        uint address = 8u * rcVoxIndex(level, t);
        uint2 v = RcVoxRadW.Load2(address);
        uint conf = rcAuxConfidence(v.y);
        float a = conf == 0u ? 1.0 : max(1.0 / float(conf + 1u), RcTrSky.w);
        float3 rgb = conf == 0u ? col : lerp(rcUnpackR11G11B10(v.x), col, a);
        float3 nb = conf == 0u ? n : lerp(rcUnpackOct6(v.y & RcAuxNormalMask), n, a);
        nb = dot(nb, nb) > 1e-6 ? normalize(nb) : n;
        uint aux = (v.y & ~(RcAuxNormalMask | (15u << RcAuxConfShift) | RcAuxGradNormal)) | rcPackOct6(nb) |
            (min(conf + 1u, 15u) << RcAuxConfShift);
        RcVoxRadW.Store2(address, uint2(rcPackR11G11B10(rgb), aux));
    }
}

#elif defined(RC_PASS_VOXEL_UPDATE)
#include "rc_frame.hlsl"
#include "rc_voxel_frame.hlsl"

Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcUnusedColor : register(t3); // never read (rc_trace.hlsl needs a colour macro)
RWByteAddressBuffer RcVoxOccW : register(u0);
RWByteAddressBuffer RcVoxRadW : register(u1);

#define RC_HIZ RcDepth
#define RC_COLOR RcUnusedColor
#define RC_VOX_OCC RcVoxOccW
#define RC_VOX_RAD RcVoxRadW
#define RC_LIGHTS RcVoxOccW
#include "rc_trace.hlsl"

// True when the depth buffer proves every corner of the voxel is in front of the visible surface (empty space).
bool rcCarvable(int3 local, uint level)
{
    float size = rcVoxSizeOf(level);
    float3 lo = rcVoxRel(float3(local), level);
    float nearW = max(RcCamPos.w, 0.02);
    [unroll] for (uint c = 0u; c < 8u; c++)
    {
        float3 corner = lo + float3(float(c & 1u), float((c >> 1) & 1u), float(c >> 2)) * size;
        float4 clip = mul(float4(corner, 1.0), RcWorldToClip);
        if (!(clip.w > nearW))
            return false;
        float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
        if (any(uv < 0.0) || any(uv >= 1.0))
            return false;
        float d = RcDepth.Load(int3(uint2(uv * float2(RcScreen.xy)), 0));
        if (!(d > 0.0))
            return false;
        float zBuf = d >= 1.0 ? 3.0e38 : rcViewZ(d, RcProj.z, RcProj.w);
        float margin = max(RcTrVoxel.z, RcTrVoxel.w * clip.w);
        if (!(zBuf > clip.w + margin))
            return false;
    }
    return true;
}

// One occupied voxel of update word g (bit b): carve it, or refresh its normal and sun visibility.
void rcVoxUpdateVoxel(uint g, uint b, bool carve, bool sun)
{
    uint level = g / RcVoxLevelWords;
    uint3 tex = rcVoxWordTexel(g & (RcVoxLevelWords - 1u)) + rcVoxBitOffset(b);
    int3 origin = RcVoxOrigin[level].xyz;
    float size = rcVoxSizeOf(level);
    int3 local = rcVoxAbsOfTexel(tex, origin) - origin;
    uint address = 8u * rcVoxIndex(level, tex);
    uint aux = RcVoxRadW.Load(address + 4u);
    // Replay history: carve only voxels no caster replay has re-deposited during the last two sweeps.
    uint replayed = (aux >> RcAuxReplayShift) & 3u;
    if (carve && replayed == 0u && rcCarvable(local, level))
    {
        uint ignored;
        RcVoxOccW.InterlockedAnd(4u * g, ~(1u << b), ignored);
        RcVoxRadW.Store2(address, uint2(0u, 0u));
        return;
    }
    aux = (aux & ~RcAuxReplayMask) | ((replayed & 1u) << (RcAuxReplayShift + 1u));
    float3 n;
    if (rcAuxConfidence(aux) > 0u)
        n = rcUnpackOct6(aux & RcAuxNormalMask);
    else
    {
        // Occupancy gradient: points from occupied towards empty neighbours.
        float3 grad = float3(
            float(rcVoxOccupied(level, local - int3(1, 0, 0))) - float(rcVoxOccupied(level, local + int3(1, 0, 0))),
            float(rcVoxOccupied(level, local - int3(0, 1, 0))) - float(rcVoxOccupied(level, local + int3(0, 1, 0))),
            float(rcVoxOccupied(level, local - int3(0, 0, 1))) - float(rcVoxOccupied(level, local + int3(0, 0, 1))));
        if (dot(grad, grad) < 0.5)
        {
            RcVoxRadW.Store(address + 4u, aux); // keep the aged replay history
            return; // interior or isolated voxel: no usable normal
        }
        n = normalize(grad);
        aux = (aux & ~RcAuxNormalMask) | rcPackOct6(n) | RcAuxGradNormal;
    }
    if (sun)
    {
        float3 center = rcVoxRel(float3(local) + 0.5, level);
        float vis = dot(n, RcSunDir.xyz) > 0.0
            ? rcVoxelVisibilityCone(center, n, RcSunDir.xyz, 1.0e4, size, rcTrSunCacheSteps(), 0.0,
                rcTrSunCacheCone()) : 0.0;
        aux = (aux & ~((255u << RcAuxSunShift) | RcAuxSunValid)) | (uint(vis * 255.0 + 0.5) << RcAuxSunShift) |
            RcAuxSunValid;
    }
    RcVoxRadW.Store(address + 4u, aux);
}

// Update word of dispatch thread i (0 = none): words RcTrFrame.y .. + RcTrFrame.z (mod total) this frame.
uint rcVoxUpdateWord(uint i, out uint g)
{
    uint total = rcVoxLevels() * RcVoxLevelWords;
    g = total == 0u ? 0u : (RcTrFrame.y + i) % total;
    return i < RcTrFrame.z && total != 0u ? RcVoxOccW.Load(4u * g) : 0u;
}

// Reference (the pre-2026-11-21 kernel, harness voxel-update suite only): one thread per word, its occupied voxels
// one after another. A wave waits for its fullest word, so most lanes idle through the sun cones.
[numthreads(64, 1, 1)]
void CSVoxelUpdateSerial(uint3 id : SV_DispatchThreadID)
{
    uint g;
    uint word = rcVoxUpdateWord(id.x, g);
    bool carve = (RcTrFrame.w & RcTrFlagCarve) != 0u;
    bool sun = (RcTrFrame.w & RcTrFlagSun) != 0u && RcSunDir.w > 0.5;
    [loop] for (uint guard = 0u; guard < 32u && word != 0u; guard++)
    {
        uint b = firstbitlow(word);
        word &= word - 1u;
        rcVoxUpdateVoxel(g, b, carve, sun);
    }
}

// Work-balanced: the group's 64 words (snapshot at the start, as the serial kernel) are flattened into a list of
// occupied voxels (prefix sum of popcounts in groupshared), and the 64 lanes stride over that list, so every lane
// does about the same number of voxels. Same voxels, same per-voxel work as CSVoxelUpdateSerial.
groupshared uint gsUpdWord[64];
groupshared uint gsUpdG[64];
groupshared uint gsUpdStart[64]; // exclusive prefix of popcounts
groupshared uint gsUpdScan[64];

[numthreads(64, 1, 1)]
void CSVoxelUpdate(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    uint g;
    uint word = rcVoxUpdateWord(id.x, g);
    gsUpdWord[lane] = word;
    gsUpdG[lane] = g;
    gsUpdScan[lane] = countbits(word);
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint step = 1u; step < 64u; step <<= 1u) // inclusive Hillis-Steele scan
    {
        uint add = lane >= step ? gsUpdScan[lane - step] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gsUpdScan[lane] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    gsUpdStart[lane] = gsUpdScan[lane] - countbits(word);
    GroupMemoryBarrierWithGroupSync();
    uint count = gsUpdScan[63];
    bool carve = (RcTrFrame.w & RcTrFlagCarve) != 0u;
    bool sun = (RcTrFrame.w & RcTrFlagSun) != 0u && RcSunDir.w > 0.5;
    [loop] for (uint k = lane; k < count; k += 64u)
    {
        // word w: last start <= k (binary search over the 64 exclusive starts)
        uint w = 0u;
        [unroll] for (uint half = 32u; half > 0u; half >>= 1u)
            if (gsUpdStart[w + half] <= k)
                w += half;
        uint bits = gsUpdWord[w];
        [loop] for (uint skip = k - gsUpdStart[w]; skip > 0u; skip--)
            bits &= bits - 1u;
        rcVoxUpdateVoxel(gsUpdG[w], firstbitlow(bits), carve, sun);
    }
}

#elif defined(RC_PASS_LIGHT_LIST)
#include "rc_voxel_common.hlsl"

struct RcGameLight
{
    float4 a; // camera-relative position xyz, attenuation scale w
    float4 b; // rgb, radius
    float4 c; // [32], [36] variant data, [40] tag channel, [44] tag magic
};
StructuredBuffer<uint> RcClusters : register(t0);       // game t16 numLightsBuffer
StructuredBuffer<uint> RcLightIds : register(t1);       // game t17 lightIDBuffer
StructuredBuffer<RcGameLight> RcGameLights : register(t2); // game t18 lightParamBuffer
RWByteAddressBuffer RcLightListW : register(u0);

groupshared uint gsMask[16];
groupshared uint gsCount;

void rcMark(uint index)
{
    InterlockedOr(gsMask[(index >> 5) & 15u], 1u << (index & 31u));
}

[numthreads(512, 1, 1)]
void CSLightList(uint tid : SV_GroupIndex)
{
    if (tid < 16u)
        gsMask[tid] = 0u;
    if (tid == 0u)
        gsCount = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint clusters, ids, lights, stride;
    RcClusters.GetDimensions(clusters, stride);
    RcLightIds.GetDimensions(ids, stride);
    RcGameLights.GetDimensions(lights, stride);
    [loop] for (uint c = tid; c < clusters; c += 512u)
    {
        uint v = RcClusters[c];
        uint ca = v & 63u, cb = (v >> 6) & 63u, off = v >> 12;
        uint n = max(ca, cb);
        [loop] for (uint i = 0u; i < n; i++)
        {
            if (off + i >= ids)
                break;
            uint e = RcLightIds[off + i];
            if (i < ca)
                rcMark(e & 511u);
            if (i < cb)
                rcMark((e >> 9) & 511u);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid < lights && ((gsMask[tid >> 5] >> (tid & 31u)) & 1u) != 0u)
    {
        RcGameLight l = RcGameLights[tid];
        bool sane = all(abs(l.a) < 1.0e6) && all(abs(l.b) < 1.0e6) && l.b.w > 0.0 && l.b.w < 1000.0 &&
            l.a.w > 0.0 && all(l.b.rgb >= 0.0);
        if (sane)
        {
            uint slot;
            InterlockedAdd(gsCount, 1u, slot);
            if (slot < RcLightListMax)
            {
                uint base = RcLightHeader + slot * RcLightStride;
                uint channel = asuint(l.c.w) == RcLightTagMagic ? (asuint(l.c.z) & 3u) : 0xffffffffu;
                RcLightListW.Store4(base, asuint(l.a));
                RcLightListW.Store4(base + 16u, asuint(l.b));
                RcLightListW.Store4(base + 32u, uint4(tid, channel, 0u, 0u));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid == 0u)
        RcLightListW.Store4(0u, uint4(min(gsCount, RcLightListMax), gsCount, 0u, 0u));
}
#endif
