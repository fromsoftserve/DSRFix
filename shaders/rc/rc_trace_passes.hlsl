// Split RC tracer passes (docs/rc-tracer.md §1, §8, §10).
//   CSHiZCopy / CSHiZReduce (RC_PASS_HIZ): own min-depth hierarchy at t12 (characters written as far).
//   CSDeposit   (default): contract §10 trace + deposit, one ray per 2x2 record block.
//   CSLitShadow (RC_PASS_LIT_SHADOW): voxel visibility of the (up to 4) tagged point lights per half-res pixel.
//   VSDebug / PSDebug (RC_PASS_DEBUG): tracer debug views over the TAA input colour.

#if defined(RC_PASS_HIZ)
#include "rc_frame.hlsl"
#include "rc_voxel_frame.hlsl"

Texture2D<float> RcHiZSrc : register(t0);        // copy: scene depth; reduce: mip n-1
Texture2D<float2> RcObjectMotion : register(t2);
RWTexture2D<float> RcHiZDst : register(u0);

[numthreads(8, 8, 1)]
void CSHiZCopy(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    RcHiZDst.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    bool mask = (RcTrFrame.w & RcTrFlagCharsPass) != 0u && (RcFrameInfo.z & RcFlagObjectMotion) != 0u;
    float d = RcHiZSrc.Load(int3(id.xy, 0));
    RcHiZDst[id.xy] = mask && RcObjectMotion.Load(int3(id.xy, 0)).x < 1.0 ? 1.0 : d;
}

// Min of the 2x2 footprint; odd source edges fold the extra row/column in (as sssr_depth_hierarchy.hlsl).
[numthreads(8, 8, 1)]
void CSHiZReduce(uint3 id : SV_DispatchThreadID)
{
    uint w, h, sw, sh;
    RcHiZDst.GetDimensions(w, h);
    RcHiZSrc.GetDimensions(sw, sh);
    if (id.x >= w || id.y >= h)
        return;
    int2 s = int2(id.xy) * 2;
    int2 m = int2(sw, sh) - 1;
    float d = min(min(RcHiZSrc.Load(int3(min(s, m), 0)), RcHiZSrc.Load(int3(min(s + int2(1, 0), m), 0))),
                  min(RcHiZSrc.Load(int3(min(s + int2(0, 1), m), 0)), RcHiZSrc.Load(int3(min(s + int2(1, 1), m), 0))));
    bool lastX = id.x == w - 1u && (sw & 1u) != 0u;
    bool lastY = id.y == h - 1u && (sh & 1u) != 0u;
    if (lastX)
        d = min(d, min(RcHiZSrc.Load(int3(min(s + int2(2, 0), m), 0)), RcHiZSrc.Load(int3(min(s + int2(2, 1), m), 0))));
    if (lastY)
        d = min(d, min(RcHiZSrc.Load(int3(min(s + int2(0, 2), m), 0)), RcHiZSrc.Load(int3(min(s + int2(1, 2), m), 0))));
    if (lastX && lastY)
        d = min(d, RcHiZSrc.Load(int3(min(s + int2(2, 2), m), 0)));
    RcHiZDst[id.xy] = d;
}

#elif defined(RC_PASS_LIT_SHADOW)
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
ByteAddressBuffer RcVoxOcc : register(t8);
ByteAddressBuffer RcVoxRad : register(t9);
ByteAddressBuffer RcLights : register(t14);
Texture2D<float2> RcLitMotion : register(t2);   // object-motion mask: x < 1 = character pixel
RWTexture2D<unorm float4> RcLitShadowW : register(u0);

#define RC_HIZ RcDepth
#define RC_COLOR RcGBuffer
#define RC_VOX_OCC RcVoxOcc
#define RC_VOX_RAD RcVoxRad
#define RC_LIGHTS RcLights
#include "rc_trace.hlsl"

// Half resolution: texel q covers full-res pixels 2q .. 2q + 1 (sampled at 2q). Channel c = visibility of the light
// tagged c (1 = lit, also for untagged channels and out-of-range pixels).
[numthreads(8, 8, 1)]
void CSLitShadow(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    RcLitShadowW.GetDimensions(w, h);
    if (id.x >= w || id.y >= h)
        return;
    uint2 p = min(id.xy * 2u, RcScreen.xy - 1u);
    float4 vis = float4(1.0, 1.0, 1.0, 1.0);
    float d = RcDepth.Load(int3(p, 0));
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    // Characters are not voxelized, and the mask is read one frame late without reprojection: a value computed on
    // a character pixel would land on the ground it uncovers next frame (a trail behind a moving or panned player).
    // Character pixels therefore stay lit; the game shades them with its own shadow maps.
    bool character = (RcFrameInfo.z & RcFlagObjectMotion) != 0u && RcLitMotion.Load(int3(p, 0)).x < 1.0;
    if (!character && d > 0.0 && d < 1.0 && z > 0.0 && z < RcParams.x)
    {
        float3 rel = rcWorldFromDepth(p, d);
        float3 n = float3(0.0, 0.0, 0.0);
        if ((RcFrameInfo.z & RcFlagGBuffer) != 0u)
        {
            float4 g = RcGBuffer.Load(int3(p, 0));
            if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.25)
                n = normalize(g.xyz);
        }
        if (dot(n, n) < 0.5)
            n = rcDepthNormal(RcDepth, p, rel);
        uint count = rcLightCount();
        [loop] for (uint i = 0u; i < count; i++)
        {
            float3 lp, lc;
            float lw, lr;
            uint channel;
            rcLightLoad(i, lp, lw, lc, lr, channel);
            if (channel > 3u)
                continue;
            float3 dl = lp - rel;
            float dist = length(dl);
            if (!(dist < lr) || dist < 1e-3)
                continue;
            float3 l = dl / dist;
            if (dot(n, l) <= 0.0)
                continue; // back-facing: the shader's own N.L already zeroes it
            float v = rcVoxelVisibility(rel, n, l, dist, RcVoxSize.x, RcTrDebug.w);
            if (channel == 0u) vis.x = v;
            else if (channel == 1u) vis.y = v;
            else if (channel == 2u) vis.z = v;
            else vis.w = v;
        }
    }
    RcLitShadowW[id.xy] = vis;
}

#elif defined(RC_PASS_DEBUG)
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float4> RcColorCopy : register(t3); // a copy of the scene colour (the original is the render target)
ByteAddressBuffer RcVoxOcc : register(t8);
ByteAddressBuffer RcVoxRad : register(t9);
Texture2D<float> RcHiZ : register(t12);
ByteAddressBuffer RcLights : register(t14);

#define RC_HIZ RcHiZ
#define RC_COLOR RcColorCopy
#define RC_VOX_OCC RcVoxOcc
#define RC_VOX_RAD RcVoxRad
#define RC_LIGHTS RcLights
#include "rc_trace.hlsl"

struct DebugOut { float4 pos : SV_Position; };

DebugOut VSDebug(uint id : SV_VertexID)
{
    DebugOut o;
    float2 uv = float2((id << 1) & 2u, id & 2u);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 rcHeat(float x)
{
    x = saturate(x);
    return saturate(float3(1.5 - abs(4.0 * x - 3.0), 1.5 - abs(4.0 * x - 2.0), 1.5 - abs(4.0 * x - 1.0)));
}

bool rcSurface(uint2 p, out float3 rel, out float3 n, out float z)
{
    rel = n = float3(0.0, 0.0, 0.0);
    float d = RcDepth.Load(int3(p, 0));
    z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(d > 0.0) || !(d < 1.0) || !(z > 0.0) || z > RcParams.x)
        return false;
    rel = rcWorldFromDepth(p, d);
    if ((RcFrameInfo.z & RcFlagGBuffer) != 0u)
    {
        float4 g = RcGBuffer.Load(int3(p, 0));
        if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.25)
            n = normalize(g.xyz);
    }
    if (dot(n, n) < 0.5)
        n = rcDepthNormal(RcDepth, p, rel);
    return true;
}

float3 rcHemisphereDir(uint2 p, float3 n)
{
    uint h = rcHash(p.x ^ rcHash(p.y ^ rcHash(RcFrameInfo.x * 0x9e3779b9u)));
    float u = float(h & 0xffffu) / 65536.0, v = float(h >> 16) / 65536.0;
    float zz = 2.0 * u - 1.0, r = sqrt(max(1.0 - zz * zz, 0.0)), phi = RcTwoPi * v;
    float3 dir = float3(r * cos(phi), r * sin(phi), zz);
    return dot(dir, n) < 0.0 ? -dir : dir;
}

// Primary ray from the camera through pixel p into the voxel grid (finest level that holds the point).
RcVoxHit rcDebugVoxelRay(uint2 p, out float3 dir)
{
    dir = normalize(rcWorldFromDepth(p, 0.5));
    return rcVoxelMarch(float3(0.0, 0.0, 0.0), dir, max(RcCamPos.w, 0.05), 400.0, 0.0, 512u, 0.0);
}

float4 PSDebug(DebugOut i) : SV_Target
{
    uint2 p = uint2(i.pos.xy);
    uint view = RcTrDebug.x;
    if (view == 2u)
    {
        // Occupancy slice at camera height, top-down, 512x512 in the lower-left corner.
        float2 c = float2(i.pos.x, float(RcScreen.y) - i.pos.y);
        if (c.x >= 512.0 || c.y >= 512.0)
            discard;
        uint level = min(RcTrDebug.y, rcVoxLevels() - 1u);
        float3 cam = rcVoxLocal(float3(0.0, 0.0, 0.0), level);
        int3 cell = int3(int(c.x / 4.0), int(floor(cam.y)), int(c.y / 4.0));
        if (all(abs(float2(cell.xz) + 0.5 - cam.xz) < 1.0))
            return float4(1.0, 0.0, 0.0, 1.0);
        if (!rcVoxOccupied(level, cell))
            return float4(0.02, 0.03, 0.08, 0.85);
        uint2 v = rcVoxRadiance(level, cell);
        return rcAuxConfidence(v.y) > 0u ? float4(min(rcUnpackR11G11B10(v.x) * 4.0 + 0.1, 4.0), 1.0)
                                          : float4(0.6, 0.6, 0.6, 1.0);
    }
    if (view == 1u || view == 7u)
    {
        float3 dir;
        RcVoxHit h = rcDebugVoxelRay(p, dir);
        if (!h.hit)
            return float4(0.0, 0.0, 0.0, 1.0);
        uint2 v = rcVoxRadiance(h.level, h.cell);
        float3 n = (rcAuxConfidence(v.y) > 0u || (v.y & RcAuxGradNormal) != 0u) ? rcUnpackOct6(v.y & RcAuxNormalMask) : -dir;
        float shade = 0.25 + 0.75 * saturate(dot(n, -dir));
        if (view == 7u)
            return (v.y & RcAuxSunValid) != 0u ? float4(lerp(float3(0.05, 0.05, 0.2), float3(1.0, 0.9, 0.5), rcAuxSun(v.y)) * shade, 1.0)
                                                : float4(0.3, 0.3, 0.3, 1.0) * shade;
        float3 levelTint = float3(h.level == 0u ? 1.0 : 0.6, h.level == 1u ? 1.0 : 0.6, h.level >= 2u ? 1.0 : 0.6);
        return rcAuxConfidence(v.y) > 0u ? float4(rcUnpackR11G11B10(v.x), 1.0)
                                          : float4(0.35 * shade * levelTint, 1.0);
    }
    if (view == 8u)
    {
        // Phantom voxels: the first voxel on the primary ray vs the visible surface. Green = at the surface (within
        // 1.75 voxels of its level), red = in front of it (depth proves it empty), dark blue = surface with no voxel.
        // Bright = tagged by the caster replay (RcAuxReplayMask), dim = screen inject only.
        float3 dir;
        RcVoxHit h = rcDebugVoxelRay(p, dir);
        float3 srel, sn;
        float sz;
        bool surf = rcSurface(p, srel, sn, sz);
        if (!h.hit)
            return surf ? float4(0.0, 0.0, 0.3, 1.0) : float4(0.0, 0.0, 0.0, 1.0);
        float gap = (surf ? length(srel) : 1.0e4) - h.t;
        float g = gap / rcVoxSizeOf(h.level);
        bool replayed = (rcVoxRadiance(h.level, h.cell).y & RcAuxReplayMask) != 0u;
        float3 c = g > 1.75 ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.8, 0.0);
        return float4(c * (replayed ? 1.0 : 0.35), 1.0);
    }
    float3 rel, n;
    float z;
    if (!rcSurface(p, rel, n, z))
        return float4(0.0, 0.0, 0.0, 1.0);
    float pixelWorld = rcPixelWorld(z, RcParams.z);
    if (view == 3u || view == 4u)
    {
        float3 dir = rcHemisphereDir(p, n);
        float3 origin = rel + n * (2.0 * pixelWorld + 0.002 * z);
        RcTraceResult r = rcTraceRayN(origin, n, dir, min(50.0, RcParams.x));
        if (view == 4u)
            return float4(r.radiance + ((r.flags & RC_RADIANCE_DIRECT) != 0u ? r.direct : float3(0.0, 0.0, 0.0)), 1.0);
        float b = saturate(log2(1.0 + r.t) / log2(51.0));
        float3 c = r.kind == RC_HIT_SCREEN ? float3(0.1, 1.0, 0.1) : r.kind == RC_HIT_VOXEL ? float3(1.0, 0.5, 0.0)
                 : r.kind == RC_HIT_EXIT ? float3(0.1, 0.3, 1.0) : float3(0.0, 0.0, 0.0);
        return float4(c * (0.15 + 0.85 * (1.0 - b)), 1.0);
    }
    if (view == 5u)
    {
        float lit = 0.0, total = 0.0;
        bool inRange = false;
        uint count = rcLightCount();
        [loop] for (uint li = 0u; li < count; li++)
        {
            float3 lp, lc;
            float lw, lr;
            uint channel;
            rcLightLoad(li, lp, lw, lc, lr, channel);
            float3 dl = lp - rel;
            float dist = length(dl);
            if (!(dist < lr) || dist < 1e-3)
                continue;
            float3 l = dl / dist;
            inRange = inRange || rcLightAtten(dist, lr, lw) * rcLuma(lc) > 0.0;
            float w = rcLightAtten(dist, lr, lw) * saturate(dot(n, l)) * rcLuma(lc);
            if (w <= 0.0)
                continue;
            total += w;
            lit += w * rcLightVisibility(rel, n, l, dist);
        }
        if (total <= 0.0)
            return inRange ? float4(0.0, 0.0, 0.25, 1.0) : float4(0.0, 0.0, 0.0, 1.0); // blue: in range, facing away
        float f = lit / total;
        return float4(1.0, f, f, 1.0) * saturate(0.3 + total);
    }
    if (view == 6u)
    {
        if (RcSunDir.w < 0.5)
            return float4(0.3, 0.0, 0.3, 1.0);
        float ndl = dot(n, RcSunDir.xyz);
        if (ndl <= 0.0)
            return float4(0.0, 0.0, 0.25, 1.0);
        float v = rcLightVisibility(rel, n, RcSunDir.xyz, 1.0e4);
        return float4(lerp(float3(0.05, 0.05, 0.05), float3(1.0, 0.95, 0.7), v) * (0.3 + 0.7 * ndl), 1.0);
    }
    discard;
    return float4(0.0, 0.0, 0.0, 0.0);
}

#else
// CSDeposit: contract §10.
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float2> RcObjectMotion : register(t2);
Texture2D<float4> RcColor : register(t3);
ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcRecordProbesRO : register(t6);
ByteAddressBuffer RcVoxOcc : register(t8);
ByteAddressBuffer RcVoxRad : register(t9);
Texture2D<float> RcHiZ : register(t12);
ByteAddressBuffer RcLights : register(t14);
RWByteAddressBuffer RcAccum0 : register(u0);
RWByteAddressBuffer RcAccum1 : register(u1);
RWByteAddressBuffer RcAccum2 : register(u2);
RWByteAddressBuffer RcAccum3 : register(u3);
RWByteAddressBuffer RcCounters : register(u4);
// Tracer diagnostics (contract spare u5), written only on RcTrFlagStats frames (cleared first), reduced per group:
//   [0..7] voxel-hit t histogram, bins < 0.25, 0.5, 1, 2, 4, 8, 16 m, >= 16 m; [8..11] voxel hits per level;
//   [12] sum of voxel-hit t (cm); [13] sum of screen-hit t (cm); [14] near voxel hits (t < 2 start-level voxels);
//   near hits split: [15] after a screen MISS, [16] after a HANDOFF, [17] origin normal |n.y| > 0.7 (floor/ceiling),
//   [18] hit inside the leading occupied run (start embedded), [19] origin pixel is a character, [20..23] near hits
//   by start level; [24] rays traced, [25] voxel marches (MISS + HANDOFF)
RWByteAddressBuffer RcTraceStats : register(u5);
static const uint RcStatWords = 26u;
groupshared uint gsStats[32];
void rcStat(uint i, uint v)
{
    if (v != 0u)
        InterlockedAdd(gsStats[i], v);
}

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"

#define RC_HIZ RcHiZ
#define RC_COLOR RcColor
#define RC_VOX_OCC RcVoxOcc
#define RC_VOX_RAD RcVoxRad
#define RC_LIGHTS RcLights
#include "rc_trace.hlsl"

void rcAccumAdd(uint n, uint address, uint value)
{
    if (n == 0u)
        RcAccum0.InterlockedAdd(address, value);
    else if (n == 1u)
        RcAccum1.InterlockedAdd(address, value);
    else if (n == 2u)
        RcAccum2.InterlockedAdd(address, value);
    else
        RcAccum3.InterlockedAdd(address, value);
}

// units: this ray's weight in count units (RcCountUnit = one full ray). Radiance is scaled by the same weight, so
// the merge's R = sums * RcCountUnit / (scale * rayUnits) and T = passUnits / rayUnits stay unbiased averages.
void rcDepositRay(uint n, uint index, float3 dir, float3 radiance, bool transmit, uint units)
{
    uint address = rcBinSlot(n, index, rcDirectionBin(dir, n)) * 16u;
    if (!transmit)
    {
        float w = float(units) / float(RcCountUnit);
        uint3 q = uint3(min(radiance, RcMaxRayRadiance) * (RcRadianceScale * w) + 0.5);
        if (q.r != 0u) rcAccumAdd(n, address, q.r);
        if (q.g != 0u) rcAccumAdd(n, address + 4u, q.g);
        if (q.b != 0u) rcAccumAdd(n, address + 8u, q.b);
    }
    rcAccumAdd(n, address + 12u, units | (transmit ? (units << 16) : 0u));
}

// Contract sec. 10 deposit rule for one LOD chain (c0 probe c0Index with key `key`, c0 cell size c0Cell).
void rcDepositChain(uint c0Index, int4 key, float c0Cell, RcTraceResult res, float3 dir, float3 L, bool sky, uint units)
{
    bool hit = res.kind == RC_HIT_SCREEN || res.kind == RC_HIT_VOXEL;
    uint k = rcHitCascade(res.t, c0Cell);
    [loop] for (uint c = 0u; c < RcCascades; c++)
    {
        uint index = c == 0u ? c0Index : rcFind(key.xyz >> c, key.w - 1, c);
        if (index == RcNoProbe || index == RcPending)
            continue;
        if (hit)
        {
            if (c > k)
                break;
            rcDepositRay(c, index, dir, L, c < k, units);
        }
        else if (res.kind == RC_HIT_MISS)
        {
            bool last = c == RcCascades - 1u && sky;
            rcDepositRay(c, index, dir, last ? L : float3(0.0, 0.0, 0.0), !last, units);
        }
        else
        {
            if (rcIntervalEnd(c, c0Cell) > res.t)
                break;
            rcDepositRay(c, index, dir, float3(0.0, 0.0, 0.0), true, units);
        }
    }
}

// Same as rcLodUpperWeight (rc_merge_common.hlsl): 0 at the lower level's own octave start, 1 at the next.
float rcTrLodUpperWeightLocal(float wanted, int lower, float overlap)
{
    float f = saturate(log2(max(wanted, 1e-12) / RcBaseCell) - float(lower));
    return overlap > 0.0 ? saturate((f - (1.0 - overlap)) / overlap) : 0.0;
}

void rcCount(uint index)
{
    RcCounters.InterlockedAdd(4u * index, 1u);
}

void rcDepositBody(uint3 id, bool stats)
{
    uint phase = RcFrameInfo.x % 4u;
    uint2 q = id.xy * 2u + uint2(phase & 1u, phase >> 1);
    if (any(q >= RcScreen.zw))
        return;
    uint c0 = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u);
    if (c0 == RcNoProbe || c0 == RcPending || c0 >= RcTotalCapacity)
        return;
    int4 key = rcLoadKey(c0);
    if (key.w == 0)
        return;
    uint2 p = rcRecordSource(q, RcScreen.xy);
    float d = RcDepth.Load(int3(p, 0));
    if (!(d > 0.0) || !(d < 1.0))
        return;
    float z = rcViewZ(d, RcProj.z, RcProj.w);
    if (!(z > 0.0) || z > RcParams.x)
        return;
    float3 rel = rcWorldFromDepth(p, d);
    float cellWanted = RcParams.y * rcPixelWorld(rcLodDistance(rel), RcParams.z);
    if (any(isnan(rel)) || any(isinf(rel)) || !(cellWanted > 0.0) || isinf(cellWanted))
        return;
    int level = rcLevelForCell(cellWanted);
    if (level != key.w - 1)
        return;
    float c0Cell = rcCellSize(level);

    float3 n = float3(0.0, 0.0, 0.0);
    if ((RcFrameInfo.z & RcFlagGBuffer) != 0u)
    {
        float4 g = RcGBuffer.Load(int3(p, 0));
        if (g.w <= 1.5 && dot(g.xyz, g.xyz) > 0.25)
            n = normalize(g.xyz);
    }
    if (dot(n, n) < 0.5)
        n = rcDepthNormal(RcDepth, p, rel);

    uint h = rcHash(q.x ^ rcHash(q.y ^ rcHash(RcFrameInfo.x * 0x9e3779b9u)));
    float u = float(h & 0xffffu) / 65536.0, v = float(h >> 16) / 65536.0;
    float zz = 2.0 * u - 1.0, r = sqrt(max(1.0 - zz * zz, 0.0)), phi = RcTwoPi * v;
    float3 dir = float3(r * cos(phi), r * sin(phi), zz);
    if (dot(dir, n) < 0.0)
        dir = -dir;

    float pixelWorld = rcPixelWorld(z, RcParams.z);
    float3 origin = rel + n * (2.0 * pixelWorld + 0.002 * z);
    float t0 = RcC0Length * c0Cell;
    float tMax = min(2.0 * t0 * 64.0, RcParams.x);
    RcTraceResult res = rcTraceRayN(origin, n, dir, tMax);
    if (stats)
    {
        rcStat(24u, 1u);
        rcStat(25u, g_rcLastScreen != RC_SCREEN_HIT ? 1u : 0u);
        if (res.kind == RC_HIT_VOXEL)
        {
            float tb = max(res.t, 1e-4);
            uint bin = min(uint(max(floor(log2(tb / 0.25)) + 1.0, 0.0)), 7u);
            rcStat(bin, 1u);
            rcStat(8u + min(g_rcLastVoxLevel, 3u), 1u);
            rcStat(12u, uint(min(res.t, 1.0e4) * 100.0));
            if (res.t < 2.0 * rcVoxStartSize(origin))
            {
                rcStat(14u, 1u);
                rcStat(g_rcLastScreen == RC_SCREEN_MISS ? 15u : 16u, 1u);
                rcStat(17u, abs(n.y) > 0.7 ? 1u : 0u);
                rcStat(18u, g_rcLastHitLeading ? 1u : 0u);
                bool character = (RcFrameInfo.z & RcFlagObjectMotion) != 0u && RcObjectMotion.Load(int3(p, 0)).x < 1.0;
                rcStat(19u, character ? 1u : 0u);
                rcStat(20u + min(g_rcLastStartLevel, 3u), 1u);
            }
        }
        else if (res.kind == RC_HIT_SCREEN)
            rcStat(13u, uint(min(res.t, 1.0e4) * 100.0));
    }

    rcCount(RcCntRays);
    bool hit = res.kind == RC_HIT_SCREEN || res.kind == RC_HIT_VOXEL;
    if (res.kind == RC_HIT_SCREEN) rcCount(RcCntHits);
    else if (res.kind == RC_HIT_VOXEL) rcCount(22u);
    else if (res.kind == RC_HIT_MISS) rcCount(RcCntMisses);
    else rcCount(RcCntExits);
    if (hit && (res.flags & RC_RADIANCE_DIRECT) != 0u)
        rcCount(23u);

    float3 L = min(res.radiance + ((res.flags & RC_RADIANCE_DIRECT) != 0u ? res.direct : float3(0.0, 0.0, 0.0)),
        RcMaxRayRadiance);
    bool sky = res.kind == RC_HIT_MISS && any(res.radiance > 0.0);

    // Two-LOD deposit (merge gather blends lower/upper with the floor-based weight): the same ray goes into both c0
    // chains, each weighted like the gather (wLower = 1 - wUpper), in 1/16-ray count units. A chain whose weight
    // rounds to 0 is skipped, so the upper chain only costs atomics inside the blend band. The ray's tMax
    // (2 * t0 * 64) is exactly the upper chain's last interval end, so the trace itself is unchanged.
    uint unitsLower = RcCountUnit, unitsUpper = 0u;
    uint c0Upper = RcNoProbe;
    int4 keyUpper = int4(0, 0, 0, 0);
    if (rcTrDepositUpper())
    {
        float wUpper = rcTrLodUpperWeightLocal(cellWanted, level, rcTrLodOverlap());
        unitsUpper = uint(wUpper * float(RcCountUnit) + 0.5);
        unitsLower = RcCountUnit - unitsUpper;
        if (unitsUpper != 0u)
        {
            c0Upper = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u + 4u);
            if (c0Upper != RcNoProbe && c0Upper != RcPending && c0Upper < RcTotalCapacity)
                keyUpper = rcLoadKey(c0Upper);
            if (keyUpper.w - 1 != level + 1)
            {
                // Upper probe missing (not seeded yet / table full): the whole ray goes to the lower chain.
                unitsUpper = 0u;
                unitsLower = RcCountUnit;
            }
        }
    }
    if (unitsLower != 0u)
        rcDepositChain(c0, key, c0Cell, res, dir, L, sky, unitsLower);
    if (unitsUpper != 0u)
        rcDepositChain(c0Upper, keyUpper, rcCellSize(level + 1), res, dir, L, sky, unitsUpper);
}

[numthreads(8, 8, 1)]
void CSDeposit(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    bool stats = (RcTrFrame.w & RcTrFlagStats) != 0u;
    if (gi < 32u)
        gsStats[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();
    rcDepositBody(id, stats);
    GroupMemoryBarrierWithGroupSync();
    if (stats && gi < RcStatWords && gsStats[gi] != 0u)
        RcTraceStats.InterlockedAdd(4u * gi, gsStats[gi]);
}
#endif
