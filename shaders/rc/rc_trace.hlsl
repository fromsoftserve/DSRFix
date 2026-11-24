// Split RC tracer (docs/rc-contract.md §9, docs/rc-tracer.md §5-7): screen-space Hi-Z march, voxel clipmap
// continuation, analytic light visibility through the voxel grid.
//
// Written against resource macros (as rc_table.hlsl) so passes and the test harness bind what they like. Define
// before including:
//   RC_HIZ      Texture2D<float>  min-depth hierarchy (device depth, characters = 1 when RcTrFlagCharsPass)
//   RC_COLOR    Texture2D<float4> scene colour (HDR, t3)
//   RC_VOX_OCC  [RW]ByteAddressBuffer voxel occupancy (rc_voxel_common.hlsl layout)
//   RC_VOX_RAD  [RW]ByteAddressBuffer voxel radiance + aux
//   RC_LIGHTS   [RW]ByteAddressBuffer compact point-light list (only read when RcTrFlagLights is set)
// Needs RcFrame (b0) and RcVoxel (b2): include rc_frame.hlsl and rc_voxel_frame.hlsl first (done below).
#ifndef RC_TRACE_HLSL
#define RC_TRACE_HLSL

#include "rc_frame.hlsl"
#include "rc_voxel_frame.hlsl"

#define RC_HIT_SCREEN 0u
#define RC_HIT_VOXEL 1u
#define RC_HIT_MISS 2u
#define RC_HIT_EXIT 3u

#define RC_RADIANCE_LIT 1u
#define RC_RADIANCE_DIRECT 2u

struct RcTraceResult
{
    float t;
    float3 radiance;
    uint kind;
    uint flags;
    float3 direct;
};

// ---------------------------------------------------------------------------------------------------------------
// Voxel grid
// ---------------------------------------------------------------------------------------------------------------

uint rcVoxWordAt(uint level, int3 local)
{
    return RC_VOX_OCC.Load(4u * rcVoxWord(level, rcVoxTexel(rcVoxAbs(local, level))));
}
bool rcVoxOccupied(uint level, int3 local)
{
    if (!rcVoxInside(local))
        return false;
    uint3 t = rcVoxTexel(rcVoxAbs(local, level));
    return (RC_VOX_OCC.Load(4u * rcVoxWord(level, t)) >> rcVoxBit(t)) & 1u;
}
uint2 rcVoxRadiance(uint level, int3 local)
{
    return RC_VOX_RAD.Load2(8u * rcVoxIndex(level, rcVoxTexel(rcVoxAbs(local, level))));
}

// Finest level whose window holds p with a one-voxel margin, at least minLevel; -1 if none.
int rcVoxLevelAt(float3 p, uint minLevel)
{
    uint levels = rcVoxLevels();
    [loop] for (uint l = minLevel; l < levels; l++)
    {
        float3 g = rcVoxLocal(p, l);
        if (all(g >= 1.0) && all(g < float(RcVoxResI - 1)))
            return int(l);
    }
    return -1;
}
// Level the cone wants at distance t: voxel >= t * cone.
uint rcVoxConeLevel(float t, float cone)
{
    float want = max(t * cone / RcVoxSize.x, 1.0);
    return min(uint(max(ceil(log2(want)), 0.0)), rcVoxLevels() - 1u);
}

struct RcVoxHit
{
    bool hit;       // occupied voxel entered at t
    bool left;      // left the top level (t = where)
    bool exhausted; // step budget ran out at t
    float t;
    uint level;
    int3 cell;      // level-local voxel coordinate of the hit
};

// Diagnostics of the last march: the hit voxel was in the leading occupied run (no empty voxel crossed yet).
static bool g_rcLastHitLeading = false;

// Amanatides-Woo DDA through the clipmap from o + dir * tStart to tEnd. The level follows the cone rule and the
// window; empty bricks are skipped in one jump. Hits closer than tSelf are ignored (the origin's own surface).
// leadSkip: up to this many voxels of an occupied run the march *starts in* are ignored. A start point that is
// already inside occupied voxels is embedded in its own (or an adjacent) surface's dilated slab; a real occluder is
// entered from empty space. Bounded so a ray starting inside a thick wall still stops in it.
RcVoxHit rcVoxelMarchEx(float3 o, float3 dir, float tStart, float tEnd, float tSelf, uint maxSteps, float cone,
    uint leadSkip)
{
    g_rcLastHitLeading = false;
    bool crossedEmpty = leadSkip == 0u;
    uint leadCount = 0u;
    RcVoxHit r;
    r.hit = false;
    r.left = false;
    r.exhausted = false;
    r.t = tEnd;
    r.level = 0u;
    r.cell = int3(0, 0, 0);
    uint levels = rcVoxLevels();
    if (levels == 0u || (RcTrFrame.w & RcTrFlagVoxels) == 0u || !(tEnd > tStart))
    {
        r.left = true;
        r.t = tStart;
        return r;
    }
    float3 safeDir = float3(abs(dir.x) > 1e-7 ? dir.x : 1e-7, abs(dir.y) > 1e-7 ? dir.y : 1e-7,
        abs(dir.z) > 1e-7 ? dir.z : 1e-7);
    float3 invDir = 1.0 / safeDir;
    int3 stepDir = int3(safeDir.x > 0.0 ? 1 : -1, safeDir.y > 0.0 ? 1 : -1, safeDir.z > 0.0 ? 1 : -1);
    float3 positive = float3(stepDir > 0);

    float t = tStart;
    uint level = 0u;
    uint minLevel = rcVoxConeLevel(t, cone);
    bool reinit = true;
    float tLevelUp = 0.0;
    int3 cell = int3(0, 0, 0);
    float3 tNext = float3(0.0, 0.0, 0.0), tDelta = float3(0.0, 0.0, 0.0);

    [loop] for (uint i = 0u; i < maxSteps; i++)
    {
        if (t >= tEnd)
        {
            r.t = tEnd;
            return r;
        }
        if (!reinit && level + 1u < levels && t > tLevelUp)
        {
            minLevel = level + 1u;
            reinit = true;
        }
        if (reinit)
        {
            int l = rcVoxLevelAt(o + dir * t, max(minLevel, rcVoxConeLevel(t, cone)));
            if (l < 0)
            {
                r.left = true;
                r.t = t;
                return r;
            }
            level = uint(l);
            float size = rcVoxSizeOf(level);
            float3 g = rcVoxLocal(o + dir * t, level);
            cell = clamp(int3(floor(g)), 0, RcVoxResI - 1);
            tNext = t + (float3(cell) + positive - g) * size * invDir;
            tDelta = abs(size * invDir);
            tLevelUp = size / max(cone, 1e-4);
            reinit = false;
        }
        if (!rcVoxInside(cell))
        {
            minLevel = level + 1u;
            reinit = true;
            if (minLevel >= levels)
            {
                r.left = true;
                r.t = t;
                return r;
            }
            continue;
        }
        uint3 tex = rcVoxTexel(rcVoxAbs(cell, level));
        uint word = RC_VOX_OCC.Load(4u * rcVoxWord(level, tex));
        if (word == 0u)
        {
            // Empty brick: jump to its exit plane (bricks are aligned in absolute coordinates; origins are multiples
            // of 8, so local brick bounds are multiples of the brick size too).
            float size = rcVoxSizeOf(level);
            float3 lo = float3(cell & int3(~3, ~3, ~1));
            float3 plane = lo + positive * float3(RcVoxBrick);
            float3 g = rcVoxLocal(o + dir * t, level);
            float3 ta = (plane - g) * size * invDir;
            float jump = max(min(ta.x, min(ta.y, ta.z)), 0.0);
            t += jump + 1e-4 * size;
            reinit = true;
            minLevel = level;
            crossedEmpty = true;
            continue;
        }
        bool occupied = ((word >> rcVoxBit(tex)) & 1u) != 0u;
        if (!occupied)
            crossedEmpty = true;
        else if (t >= tSelf)
        {
            if (crossedEmpty || leadCount >= leadSkip)
            {
                g_rcLastHitLeading = !crossedEmpty;
                r.hit = true;
                r.t = t;
                r.level = level;
                r.cell = cell;
                return r;
            }
            leadCount++;
        }
        // Step to the next voxel.
        if (tNext.x <= tNext.y && tNext.x <= tNext.z)
        {
            t = tNext.x;
            cell.x += stepDir.x;
            tNext.x += tDelta.x;
        }
        else if (tNext.y <= tNext.z)
        {
            t = tNext.y;
            cell.y += stepDir.y;
            tNext.y += tDelta.y;
        }
        else
        {
            t = tNext.z;
            cell.z += stepDir.z;
            tNext.z += tDelta.z;
        }
    }
    r.exhausted = true;
    r.t = t;
    return r;
}
RcVoxHit rcVoxelMarch(float3 o, float3 dir, float tStart, float tEnd, float tSelf, uint maxSteps, float cone)
{
    return rcVoxelMarchEx(o, dir, tStart, tEnd, tSelf, maxSteps, cone, 0u);
}

// Voxel size of the finest level holding p (the level a march from p starts in).
float rcVoxStartSize(float3 p)
{
    int l = rcVoxLevelAt(p, 0u);
    return l < 0 ? RcVoxSize.x : rcVoxSizeOf(uint(l));
}

// Visibility (0/1) from surface point p (normal n) towards a light at distance dist along l, through the voxels.
// The start is offset along n by NormalOffset voxels and the first SelfSkip voxels along l are ignored, both in
// voxels of the level p lies in (at least startSize): the surface's own voxel slab must not shadow it. The last
// `clear` metres before the light are not tested (a point light sits inside its own fixture's voxels). The march
// uses ShadowCone (sharper than the gather cone: coarse levels over-occlude).
float rcVoxelVisibilityCone(float3 p, float3 n, float3 l, float dist, float startSize, uint maxSteps, float clear,
    float cone)
{
    float size = max(startSize, rcVoxStartSize(p));
    float3 o = p + n * (rcTrNormalOffset() * size);
    float tSelf = RcTrVoxel.y * size;
    float tEnd = dist - max(0.5 * size, clear);
    if (!(tEnd > tSelf))
        return 1.0;
    RcVoxHit h = rcVoxelMarchEx(o, l, tSelf, tEnd, tSelf, maxSteps, cone, rcTrLeadSkip());
    return h.hit ? 0.0 : 1.0;
}
float rcVoxelVisibilityEx(float3 p, float3 n, float3 l, float dist, float startSize, uint maxSteps, float clear)
{
    return rcVoxelVisibilityCone(p, n, l, dist, startSize, maxSteps, clear, rcTrShadowCone());
}
// Point lights (dist < 1e3) keep LightClearRadius clear around the light; the sun (dist 1e4) does not.
float rcVoxelVisibility(float3 p, float3 n, float3 l, float dist, float startSize, uint maxSteps)
{
    return rcVoxelVisibilityEx(p, n, l, dist, startSize, maxSteps, dist < 1.0e3 ? rcTrLightClear() : 0.0);
}
// Debug views and the lit-shadow mask (full quality: LitShadowSteps).
float rcLightVisibility(float3 p, float3 n, float3 l, float dist)
{
    return rcVoxelVisibility(p, n, l, dist, RcVoxSize.x, max(rcTrDebugSteps(), RcTrSteps.z));
}

// ---------------------------------------------------------------------------------------------------------------
// Point lights (RC_LIGHTS, rc-tracer.md §7). Entry: float4 pos.xyz + atten w, float4 rgb + radius, uint4 slot, channel.
// ---------------------------------------------------------------------------------------------------------------

uint rcLightCount()
{
    if ((RcTrFrame.w & RcTrFlagLights) == 0u)
        return 0u;
    return min(RC_LIGHTS.Load(0), RcLightListMax);
}
void rcLightLoad(uint i, out float3 pos, out float attenW, out float3 color, out float radius, out uint channel)
{
    uint base = RcLightHeader + i * RcLightStride;
    float4 a = asfloat(RC_LIGHTS.Load4(base));
    float4 b = asfloat(RC_LIGHTS.Load4(base + 16u));
    uint4 c = RC_LIGHTS.Load4(base + 32u);
    pos = a.xyz;
    attenW = a.w;
    color = b.rgb;
    radius = b.w;
    channel = c.y;
}
// The game's clustered attenuation: sat(((R - d) * w)^3).
float rcLightAtten(float d, float radius, float w)
{
    float a = saturate((radius - d) * w);
    return a * a * a;
}

// ---------------------------------------------------------------------------------------------------------------
// Hit shading
// ---------------------------------------------------------------------------------------------------------------

// Shades a voxel hit. Seen voxels return their cached (lit) radiance; unseen or back-facing ones get the game's
// gamma-space model with the analytic lights and voxel visibility (rc-tracer.md §4).
void rcShadeVoxelHit(RcVoxHit h, float3 o, float3 dir, inout RcTraceResult res)
{
    uint2 v = rcVoxRadiance(h.level, h.cell);
    uint conf = rcAuxConfidence(v.y);
    bool hasNormal = conf > 0u || (v.y & RcAuxGradNormal) != 0u;
    float3 n = hasNormal ? rcUnpackOct6(v.y & RcAuxNormalMask) : -dir;
    bool back = conf > 0u && dot(n, -dir) < -0.3;
    if (conf > 0u && !back)
    {
        res.radiance = rcSanitize(rcUnpackR11G11B10(v.x));
        res.flags = RC_RADIANCE_LIT;
        return;
    }
    if (back)
        n = -n;
    float size = rcVoxSizeOf(h.level);
    float3 p = o + dir * max(h.t - 0.25 * size, 0.0);
    float3 light = RcTrShade.yyy;
    if ((RcTrFrame.w & RcTrFlagSun) != 0u && RcSunDir.w > 0.5)
    {
        float ndl = saturate(dot(n, RcSunDir.xyz));
        if (ndl > 0.0)
        {
            float vis = (v.y & RcAuxSunValid) != 0u ? rcAuxSun(v.y)
                : rcVoxelVisibility(p, n, RcSunDir.xyz, 1.0e4, size, RcTrSteps.z);
            light += RcSunColor.rgb * (ndl * vis);
        }
    }
    if ((RcTrFrame.w & RcTrFlagPoint) != 0u)
    {
        uint count = rcLightCount(), used = 0u;
        [loop] for (uint i = 0u; i < count && used < RcTrSteps.w; i++)
        {
            float3 lp, lc;
            float lw, lr;
            uint channel;
            rcLightLoad(i, lp, lw, lc, lr, channel);
            float3 d = lp - p;
            float dist = length(d);
            if (!(dist < lr) || dist < 1e-3)
                continue;
            float3 l = d / dist;
            float w = rcLightAtten(dist, lr, lw) * saturate(dot(n, l));
            if (w < 1e-3)
                continue;
            used++;
            light += lc * (w * rcVoxelVisibility(p, n, l, dist, size, RcTrSteps.z));
        }
    }
    float albedo = RcTrShade.x;
    float3 base = rcPow(albedo * RcTrShade.yyy, RcTrShade.w) * RcTrShade.z;
    float3 total = rcPow(albedo * light, RcTrShade.w) * RcTrShade.z;
    res.radiance = rcSanitize(base);
    res.direct = rcSanitize(total - base);
    res.flags = RC_RADIANCE_DIRECT;
}

// ---------------------------------------------------------------------------------------------------------------
// Screen march: FidelityFX SSSR hierarchical traversal (ffx_sssr_intersect.h), non-inverted depth, in (uv, depth).
// ---------------------------------------------------------------------------------------------------------------

#define RC_SCREEN_HIT 0u
#define RC_SCREEN_HANDOFF 1u
#define RC_SCREEN_MISS 2u

float rcScreenViewZ(float d) { return rcViewZ(d, RcProj.z, RcProj.w); }

// World t of screen parameter u on the segment (perspective-correct: 1/w is linear in screen space).
float rcScreenT(float u, float w0, float w1, float tStart, float tLen)
{
    float denom = (1.0 - u) * w1 + u * w0;
    float s = denom > 1e-8 ? u * w0 / denom : u;
    return tStart + saturate(s) * tLen;
}

uint rcScreenMarch(float3 o, float3 dir, float tMin, float tMax, out float tOut, out uint2 hitPixel)
{
    tOut = tMin;
    hitPixel = uint2(0, 0);
    float2 size = float2(RcScreen.xy);
    float nearW = max(1.5 * RcCamPos.w, 0.02);
    float4 c0 = mul(float4(o + dir * tMin, 1.0), RcWorldToClip);
    float4 cd = mul(float4(dir, 0.0), RcWorldToClip);
    if (!(c0.w > nearW))
        return RC_SCREEN_HANDOFF;
    float tLen = tMax - tMin;
    if (!(tLen > 0.0))
        return RC_SCREEN_MISS;
    bool clipped = false;
    if (cd.w < 0.0)
    {
        float tn = (nearW - c0.w) / cd.w;
        if (tn < tLen)
        {
            tLen = max(tn, 0.0);
            clipped = true;
        }
    }
    float4 c1 = c0 + cd * tLen;
    float3 s0 = float3(c0.xy / c0.w * float2(0.5, -0.5) + 0.5, c0.z / c0.w);
    float3 s1 = float3(c1.xy / c1.w * float2(0.5, -0.5) + 0.5, c1.z / c1.w);
    if (any(s0.xy < 0.0) || any(s0.xy >= 1.0))
        return RC_SCREEN_HANDOFF;
    float3 D = s1 - s0;
    // Clip the segment to the screen rectangle.
    float uLimit = 1.0;
    if (D.x > 1e-9) uLimit = min(uLimit, (1.0 - s0.x) / D.x);
    if (D.x < -1e-9) uLimit = min(uLimit, -s0.x / D.x);
    if (D.y > 1e-9) uLimit = min(uLimit, (1.0 - s0.y) / D.y);
    if (D.y < -1e-9) uLimit = min(uLimit, -s0.y / D.y);
    bool offScreen = uLimit < 1.0;
    // Degenerate (ray along the view axis through one pixel): treat as one-pixel segment by depth only.
    float3 safeD = float3(abs(D.x) > 1e-12 ? D.x : 1e-12, abs(D.y) > 1e-12 ? D.y : 1e-12, abs(D.z) > 1e-12 ? D.z : 1e-12);
    float3 invD = 1.0 / safeD;

    int maxMip = int(max(RcTrDebug.z, 1u)) - 1;
    int mip = 0;
    float2 mipRes = size;
    float2 mipResInv = 1.0 / mipRes;
    float2 uvOffset = 0.005 / size * float2(D.x < 0.0 ? -1.0 : 1.0, D.y < 0.0 ? -1.0 : 1.0);
    float2 floorOffset = float2(D.x < 0.0 ? 0.0 : 1.0, D.y < 0.0 ? 0.0 : 1.0);

    // Initial advance to the next pixel boundary (skips the origin pixel).
    float2 xyPlane = (floor(mipRes * s0.xy) + floorOffset) * mipResInv + uvOffset;
    float2 tXY = (xyPlane - s0.xy) * invD.xy;
    float u = min(tXY.x, tXY.y);
    float3 pos = s0 + u * D;

    uint iterations = 0u;
    [loop] while (iterations < RcTrSteps.x && mip >= 0 && u < uLimit)
    {
        float2 mipPos = mipRes * pos.xy;
        float surfaceZ = RC_HIZ.Load(int3(int2(mipPos), mip));
        xyPlane = (floor(mipPos) + floorOffset) * mipResInv + uvOffset;
        float3 tb = (float3(xyPlane, surfaceZ) - s0) * invD;
        tb.z = D.z > 0.0 ? tb.z : 3.0e38;
        float tMinB = min(min(tb.x, tb.y), tb.z);
        bool above = surfaceZ > pos.z;
        bool skipped = asuint(tMinB) != asuint(tb.z) && above;
        u = above ? tMinB : u;
        pos = s0 + u * D;
        bool outOfRange = skipped && mip >= maxMip;
        if (!outOfRange)
        {
            mip += skipped ? 1 : -1;
            mipRes *= skipped ? 0.5 : 2.0;
            mipResInv *= skipped ? 2.0 : 0.5;
        }
        iterations++;
    }

    float tAt = rcScreenT(min(u, uLimit), c0.w, c1.w, tMin, tLen);
    tOut = tAt;
    if (mip < 0 && u < uLimit)
    {
        uint2 px = min(uint2(pos.xy * size), RcScreen.xy - 1u);
        float surface = RC_HIZ.Load(int3(px, 0));
        if (surface >= 1.0)
            return RC_SCREEN_HANDOFF;
        float zSurf = rcScreenViewZ(surface);
        float zRay = rcScreenViewZ(pos.z);
        float thickness = RcTrScreen.x + RcTrScreen.y * zSurf;
        if (zSurf > RcParams.x)
            return RC_SCREEN_MISS; // the sky dome
        if (zRay - zSurf <= thickness)
        {
            hitPixel = px;
            return RC_SCREEN_HIT;
        }
        return RC_SCREEN_HANDOFF; // behind the depth layer
    }
    if (u >= uLimit)
    {
        tOut = rcScreenT(uLimit, c0.w, c1.w, tMin, tLen);
        return (offScreen || clipped) ? RC_SCREEN_HANDOFF : RC_SCREEN_MISS;
    }
    return RC_SCREEN_HANDOFF; // iteration budget
}

// ---------------------------------------------------------------------------------------------------------------
// rcTraceRay (contract §9)
// ---------------------------------------------------------------------------------------------------------------

// Diagnostics of the last rcTraceRayN call: voxel-hit level (~0u when not a voxel hit), screen march result
// (RC_SCREEN_*) and the level the voxel continuation started in.
static uint g_rcLastVoxLevel = 0xffffffffu;
static uint g_rcLastScreen = 0u;
static uint g_rcLastStartLevel = 0u;

// rcTraceRay with the origin surface's normal n (0 = unknown). The voxel continuation starts NormalOffset voxels
// off the surface along n and ignores the first SelfSkip voxels, both in voxels of the level the origin lies in,
// so a ray cannot hit the voxel slab of its own surface (grazing rays otherwise stay inside it for metres).
RcTraceResult rcTraceRayN(float3 originRel, float3 n, float3 dir, float tMax)
{
    g_rcLastVoxLevel = 0xffffffffu;
    RcTraceResult res;
    res.t = tMax;
    res.radiance = float3(0.0, 0.0, 0.0);
    res.kind = RC_HIT_MISS;
    res.flags = 0u;
    res.direct = float3(0.0, 0.0, 0.0);
    float z0 = max(mul(float4(originRel, 1.0), RcWorldToClip).w, 0.05);
    float pixelWorld = rcPixelWorld(z0, RcParams.z);
    float tMin = min(max(2.0 * pixelWorld, RcTrScreen.z), 0.5 * tMax);

    float tScreen = tMin;
    uint2 px = uint2(0, 0);
    uint s = rcScreenMarch(originRel, dir, tMin, tMax, tScreen, px);
    g_rcLastScreen = s;
    bool voxels = (RcTrFrame.w & RcTrFlagVoxels) != 0u;
    // Single exit: FXC reports bogus X4000 (uninitialised) warnings for early returns here.
    if (s == RC_SCREEN_HIT)
    {
        res.t = tScreen;
        res.kind = RC_HIT_SCREEN;
        res.flags = RC_RADIANCE_LIT;
        res.radiance = rcSanitize(RC_COLOR.Load(int3(px, 0)).rgb);
    }
    else if (s == RC_SCREEN_MISS && !(voxels && (RcTrFrame.w & RcTrFlagVerifyMiss) != 0u))
    {
        res.radiance = RcTrSky.rgb;
    }
    else if (!voxels)
    {
        res.t = tScreen;
        res.kind = RC_HIT_EXIT;
    }
    else
    {
        float thickness = RcTrScreen.x + RcTrScreen.y * z0;
        float tStart = s == RC_SCREEN_MISS ? tMin : max(tScreen - thickness - RcVoxSize.x - RcTrScreen.w, tMin);
        int startLevel = rcVoxLevelAt(originRel, 0u);
        g_rcLastStartLevel = uint(max(startLevel, 0));
        float size0 = startLevel < 0 ? RcVoxSize.x : rcVoxSizeOf(uint(startLevel));
        float3 vo = originRel + n * (rcTrNormalOffset() * size0);
        float tSelf = RcTrVoxel.y * size0;
        // Leading-occupied skip only when the screen march saw nothing (MISS): after a HANDOFF the march starts just
        // in front of the occluder the screen ray went behind, and that occluder must be hit.
        RcVoxHit h = rcVoxelMarchEx(vo, dir, max(tStart, tSelf), tMax, tSelf, RcTrSteps.y, RcTrVoxel.x,
            s == RC_SCREEN_MISS ? rcTrLeadSkip() : 0u);
        if (h.hit)
        {
            res.t = h.t;
            res.kind = RC_HIT_VOXEL;
            g_rcLastVoxLevel = h.level;
            rcShadeVoxelHit(h, vo, dir, res);
        }
        else if (h.exhausted || (h.left && (RcTrFrame.w & RcTrFlagOutsideExit) != 0u))
        {
            res.t = max(h.t, tMin);
            res.kind = RC_HIT_EXIT;
        }
        else
            res.radiance = RcTrSky.rgb;
    }
    return res;
}

// Contract sec. 9 entry point (no surface normal).
RcTraceResult rcTraceRay(float3 originRel, float3 dir, float tMax)
{
    return rcTraceRayN(originRel, float3(0.0, 0.0, 0.0), dir, tMax);
}

// Depth-derived world normal at pixel p (rel = its position), from the closer of the horizontal / vertical neighbours.
float3 rcDepthNormal(Texture2D<float> depth, uint2 p, float3 rel)
{
    uint2 size = RcScreen.xy;
    int2 ip = int2(p);
    int2 r = int2(min(ip.x + 1, int(size.x) - 1), ip.y), l = int2(max(ip.x - 1, 0), ip.y);
    int2 d = int2(ip.x, min(ip.y + 1, int(size.y) - 1)), u = int2(ip.x, max(ip.y - 1, 0));
    float3 pr = rcWorldFromDepth(uint2(r), depth.Load(int3(r, 0)));
    float3 pl = rcWorldFromDepth(uint2(l), depth.Load(int3(l, 0)));
    float3 pd = rcWorldFromDepth(uint2(d), depth.Load(int3(d, 0)));
    float3 pu = rcWorldFromDepth(uint2(u), depth.Load(int3(u, 0)));
    float3 dx = length(pr - rel) < length(pl - rel) ? pr - rel : rel - pl;
    float3 dy = length(pd - rel) < length(pu - rel) ? pd - rel : rel - pu;
    float3 n = cross(dy, dx);
    float len = length(n);
    float3 view = -normalize(rel);
    n = len > 1e-12 ? n / len : view;
    return dot(n, view) < 0.0 ? -n : n;
}

#endif
