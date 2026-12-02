// Split RC bake, gather, history pack and merge debug views (docs/rc-contract.md §11, docs/rc-merge.md).
//
// CSBake (RC_PASS_BAKE, one 64-thread group per active c0 probe, args 4): the probe's 32 merged bins are folded
// into an 8x8 octahedral tile (6x6 interior + border) of the bake atlas. Texel = cosine-weighted mean over the bins
// that hold rays, premultiplied by its coverage (cosine fraction with data):
//     A = (sum c L, sum c V) / sum c (all bins),  B = (sum c (bins with rays) / sum c (all bins), probe ray units)
// so a bilinear fetch of premultiplied values divided by the interpolated coverage stays unbiased at tile texels
// that saw only part of the sphere (B.y is stored / 1024 to stay inside RG16F). rgb is the cosine-weighted mean radiance = irradiance / pi, which is what the
// lit shaders multiply by albedo. V is the sky visibility (fraction of rays that escaped every cascade).
//
// CSGather (RC_PASS_GATHER, 8x8 threads per record): surface at the record's source pixel; for the lower LOD level
// and (blended, floor-based weights) the upper one: trilinear over the 8 c0 probes around the surface, weight =
// trilinear x probe ray count (DepositCount weighting, flag) x coverage, one bilinear atlas fetch each.
// Output RGBA16F per record: rgb mean radiance, a = V; a = -1 where nothing was found, with r = the reason code
// (rc_gather_common.hlsl RcGather*).
//
// CSPack (RC_PASS_PACK, full resolution): depth-aware 2x upsample of the gather into the lit-shader history
// (rc_composite.py): A = (pow(E / exposure, 1 / gamma) * gain, view depth), B = pow(V, 1 / gamma). Where none of the
// 2x2 surrounding records qualifies, the 4x4 around them are tried (depth weight only) before vanilla.
// Dynamic objects (rcDynamicMotion) keep vanilla ambient unless CompositeCharacters. With BackgroundFill their pixels
// do not get history 0: they hold the surrounding background's value and depth (8x8 records around, the farthest surface's depth
// band), so next frame the ground they uncover reprojects onto a matching history instead of a one-frame vanilla strip
// (the ghost trail while panning). The object itself fails the lit shader's depth match there and stays vanilla.
//
// VSDebug/PSDebug (RC_PASS_DEBUG): merge debug views over the TAA input (docs/rc-merge.md).
#include "rc_frame.hlsl"
#include "rc_merge_common.hlsl"

cbuffer RcMergeParams : register(b4)
{
    float4 MpComposite; // x gamma, y exposure, z gain, w upsample depth tolerance (fraction of view depth)
    float4 MpGather;    // x LOD overlap (0 = lower level only, 1 = linear over the octave), y normal offset (c0 cells),
                        // z dynamic-object motion threshold in pixels (0 = every pixel of the velocity pass is dynamic)
    uint4 MpFlags;      // x flags (below), y debug view, z cascade shown, w unused
    float4 MpDebug;     // x display scale, y occlusion reduction (1 - [RCMerge] OcclusionStrength; 0 = full occlusion)
    row_major float4x4 MpClipToPrevClip; // current clip -> previous clip (camera only), for rcDynamicMotion
};
static const uint RcMpSkipCharacters = 1u;
static const uint RcMpCountWeight = 2u;
static const uint RcMpSkyVisibility = 4u;

// Packed sky visibility: [RCMerge] OcclusionStrength s pulls V toward 1 before the gamma encode,
// V' = 1 - s (1 - V). The cb stores the reduction r = 1 - s, so a writer that leaves the field 0 keeps full occlusion.
float rcPackV(float vis, float gamma)
{
    float r = saturate(MpDebug.y);
    return pow(1.0 - (1.0 - r) * (1.0 - saturate(vis)), 1.0 / gamma);
}
static const uint RcMpBackgroundFill = 8u; // CSPack: dynamic pixels hold the background history (BackgroundFill)
// History depth of a dynamic pixel (inside RC range) without a background value: "a surface far behind", so the lit
// shaders see the history behind the current pixel and keep vanilla ambient (the character rule), also with the
// history fill (--rc-fill reads depth 0 as "not seen last frame" and fills it). CSFillBase does not count it. R16F-exact.
static const float RcHistDepthDynamic = 65024.0;
// NeutralDynamic (2026-11-20 review fix D): instead of the sentinel, such a pixel gets its own depth with E = 0, V = 1.
// The object then matches its own history next frame and the composite reproduces vanilla exactly (E + V H = H,
// k' = 1), while background uncovered from behind it sees "history in front" and takes the history fill instead of a
// vanilla strip beside the player while turning. CSFillBase skips these pixels.
static const uint RcMpNeutralDynamic = 16u;
// FillSkipCharacters (2026-12-02): with CompositeCharacters (no RcMpSkipCharacters) a dynamic pixel's history holds its
// own RC value at its own depth, and the fill counted it. Ground a moving / camera-orbited player uncovers reprojects
// onto last frame's player (history in front) and takes the fill, which was then the player's own E/V: a
// silhouette-shaped ghost of the character's lighting trailing it while the camera turns (view 10 yellow). With this
// flag the fill skips dynamic pixels whatever CompositeCharacters says, so uncovered ground gets the surrounding
// background. The history itself is unchanged. With RcMpSkipCharacters set the flag changes nothing.
static const uint RcMpFillSkipDynamic = 128u;
// AO split (docs/rc-ao-design.md): our AO is replacing the game's this frame, so CSPack writes Vfar into history B.y.
// Off: B.y = -1 everywhere and the patched lit shaders keep the full-range AO (t8.R) and V.
static const uint RcMpAoSplit = 32u;
// LVF-AO owns the far visibility (docs/lvf-ao-port.md, RC GI link): with RcMpAoSplit too, the pack takes Vfar from LVF's
// full-res upsampled far field (t27, same pixel grid as p) instead of the probe-resolution ratio. Flag off: bit-identical.
static const uint RcMpLvfFar = 64u;

// Dynamic-object test on the game's TAA motion buffer. x >= 1 is the static marker; everything the game draws in its
// velocity pass (FRPG_*_Vel / VelAlp: o0.xy = 0.5 * (ndc_cur - ndc_prev), y up) carries a vector, which includes
// wind-animated foliage, alpha-tested props and motionless objects, and also the camera's own motion. With
// MpGather.z > 0 a pixel only counts as dynamic when its vector differs from the camera-only reprojection of its depth
// by more than MpGather.z pixels (same conventions as core.cpp's motion vector pass: prev - cur = (-m.x, m.y) in UV).
bool rcDynamicMotion(uint2 p, float d, float2 m)
{
    if (!(m.x < 1.0))
        return false;
    if (!(MpGather.z > 0.0))
        return true;
    float2 uv = (float2(p) + 0.5) / float2(RcScreen.xy);
    float4 prev = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), MpClipToPrevClip);
    if (!(abs(prev.w) > 1e-6))
        return true;
    float2 camera = prev.xy / prev.w * float2(0.5, -0.5) + 0.5 - uv;
    float2 object = float2(-m.x, m.y);
    return length((object - camera) * float2(RcScreen.xy)) > MpGather.z;
}

#if defined(RC_PASS_BAKE)
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcCountersRO : register(t7);
ByteAddressBuffer RcMergedRO : register(t17);
ByteAddressBuffer RcMergedAuxRO : register(t19);
ByteAddressBuffer RcMergedT0RO : register(t20); // per-bin c0 transmittance (float, 0 = none)
RWTexture2D<float4> RcBakeA : register(u0);
RWTexture2D<float4> RcBakeB : register(u1); // cover, ray units / 1024, premultiplied V0, 0

groupshared uint gsIndex;
groupshared float4 gsBin[32];   // rgb merged radiance, a = V
groupshared float4 gsDir[32];   // xyz bin direction, w = 1 if the bin holds rays
groupshared float gsT0[32];     // c0 interval transmittance of the bin
groupshared uint gsRays[32];

[numthreads(64, 1, 1)]
void CSBake(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint entry = group.y * 65535u + group.x;
    if (lane == 0u)
    {
        int active = asint(RcCountersRO.Load(4u * RcCntActive));
        uint index = RcNoProbe;
        if (entry < min(uint(max(active, 0)), rcCapacity(0u)))
        {
            index = RcProbesRO.Load(entry * RcProbeStride + RcProbeActive);
            if (index >= rcDataBase(1u))
                index = RcNoProbe;
        }
        gsIndex = index;
    }
    GroupMemoryBarrierWithGroupSync();
    uint index = gsIndex;
    if (lane < 32u)
    {
        uint slot = index != RcNoProbe ? rcBinSlot(0u, index, lane) : 0u;
        uint aux = index != RcNoProbe ? RcMergedAuxRO.Load(slot * 4u) : 0u;
        uint rays = aux >> 16;
        gsBin[lane] = float4(rays ? rcUnpackR11G11B10(RcMergedRO.Load(slot * 4u)) : 0.0, rcAuxVisibility(aux));
        gsDir[lane] = float4(rcBinDirection(lane, 0u), rays ? 1.0 : 0.0);
        gsRays[lane] = rays;
        gsT0[lane] = rays ? asfloat(RcMergedT0RO.Load(slot * 4u)) : 0.0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (index == RcNoProbe)
        return; // uniform (one probe per group), and no barrier follows
    uint2 t = uint2(lane & 7u, lane >> 3);
    float3 d = rcOctDecode(rcBakeTexelOct(t));
    float3 sumL = 0.0;
    float sumV = 0.0, sumT0 = 0.0, covered = 0.0, all = 0.0, rays = 0.0;
    [unroll] for (uint b = 0u; b < 32u; b++)
    {
        float c = max(dot(gsDir[b].xyz, d), 0.0);
        all += c;
        sumL += c * gsDir[b].w * gsBin[b].rgb;
        sumV += c * gsDir[b].w * gsBin[b].a;
        sumT0 += c * gsDir[b].w * gsT0[b];
        covered += c * gsDir[b].w;
        rays += float(gsRays[b]);
    }
    uint2 texel = rcBakeTileOrigin(index) + t;
    float inv = all > 0.0 ? 1.0 / all : 0.0;
    RcBakeA[texel] = float4(sumL * inv, sumV * inv);
    // probe ray units / 1024: only the relative weight matters, and 32 x 65535 units would overflow RG16F (65504)
    RcBakeB[texel] = float4(covered * inv, rays * (1.0 / 1024.0), sumT0 * inv, 0.0);
}

#elif defined(RC_PASS_GATHER)
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float2> RcMotion : register(t2);
ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
Texture2D<float4> RcBakeARO : register(t21);
Texture2D<float4> RcBakeBRO : register(t22); // cover, ray units / 1024, premultiplied V0
SamplerState RcLinear : register(s1);
RWTexture2D<float4> RcGatherOut : register(u0);
// AO split (docs/rc-ao-design.md section 1): x = Vfar, the visibility beyond the c0 interval given open up to it,
// y = the effective upper-level weight (after the coverage renormalisation). x < 0: no split for this record.
RWTexture2D<float2> RcGatherSplitOut : register(u1);
static const float RcSplitEps = 0.02; // Vfar = (V + eps) / (V0 + eps): 1 where both vanish

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"
#include "rc_gather_common.hlsl"

// Sum of weighted premultiplied atlas values over the 8 probes around rel at `level`. xyzw = rgb, V; out cover and
// the weighted premultiplied V0 sum.
float4 gatherLevel(float3 rel, float3 n, int level, bool countWeight, out float cover, out float v0, inout uint probes)
{
    int3 base;
    float3 f = rcCellCoord(rel, RcCamCell.xyz, RcCamFrac.xyz, level, 0.5, base);
    float4 sum = 0.0;
    cover = 0.0;
    v0 = 0.0;
    [unroll] for (uint corner = 0u; corner < 8u; corner++)
    {
        int3 o = int3(int(corner & 1u), int((corner >> 1) & 1u), int(corner >> 2));
        uint p = rcFind(base + o, level, 0u);
        if (p == RcNoProbe)
            continue;
        probes++;
        float3 tw = o ? f : 1.0 - f;
        float w = tw.x * tw.y * tw.z;
        float2 uv = rcBakeUV(p, n);
        float4 b = RcBakeBRO.SampleLevel(RcLinear, uv, 0);
        if (countWeight)
            w *= b.y;
        if (!(w > 0.0) || !(b.x > 0.0))
            continue;
        sum += w * RcBakeARO.SampleLevel(RcLinear, uv, 0);
        cover += w * b.x;
        v0 += w * b.z;
    }
    return sum;
}

[numthreads(8, 8, 1)]
void CSGather(uint2 q : SV_DispatchThreadID)
{
    if (any(q >= RcScreen.zw))
        return;
    RcSurface s;
    uint reason;
    float4 result = float4(0.0, 0.0, 0.0, -1.0);
    float2 split = float2(-1.0, 0.0);
    if (rcGatherSurfaceReason(q, RcDepth, RcGBuffer, RcMotion, (MpFlags.x & RcMpSkipCharacters) != 0u, s, reason))
    {
        float wanted = RcParams.y * rcPixelWorld(rcLodDistance(s.rel), RcParams.z);
        int lower = rcLevelForCell(wanted);
        float wUpper = rcLodUpperWeight(wanted, lower, MpGather.x);
        bool countWeight = (MpFlags.x & RcMpCountWeight) != 0u;
        float3 p = s.rel + s.normal * (MpGather.y * rcCellSize(lower));
        float coverL = 0.0, coverU = 0.0, v0L = 0.0, v0U = 0.0;
        uint probes = 0u;
        float4 sumL = gatherLevel(p, s.normal, lower, countWeight, coverL, v0L, probes);
        float4 sumU = 0.0;
        if (wUpper > 0.0)
            sumU = gatherLevel(p, s.normal, lower + 1, countWeight, coverU, v0U, probes);
        float4 sum = (1.0 - wUpper) * sumL + wUpper * sumU;
        float cL = (1.0 - wUpper) * coverL, cU = wUpper * coverU;
        // Renormalised over what was found: an empty level (the tracer deposits into the lower level only) falls
        // back cleanly to the other.
        float cover = cL + cU;
        if (cover > 1e-6)
        {
            result = float4(max(sum.rgb / cover, 0.0), saturate(sum.a / cover));
            // Per level Vfar = V / V0 (ratio of the cosine means), blended with the weight the level really got.
            // A level whose c0 interval t0 is not inside the AO radius (MpDebug.w, 0 = no rule) gets no near AO
            // from the AO (it writes R there): V0 = 1 for it, so Vfar = V and the composite is R x V as unsplit.
            float t0L = RcC0Length * rcCellSize(lower);
            bool farL = MpDebug.w > 0.0 && t0L >= MpDebug.w, farU = MpDebug.w > 0.0 && 2.0 * t0L >= MpDebug.w;
            float fL = coverL > 1e-6 ? (sumL.a / coverL + RcSplitEps) / ((farL ? 1.0 : v0L / coverL) + RcSplitEps) : 1.0;
            float fU = coverU > 1e-6 ? (sumU.a / coverU + RcSplitEps) / ((farU ? 1.0 : v0U / coverU) + RcSplitEps) : 1.0;
            float wEff = cU / cover;
            // y = lower + wEff: the pack averages records whose lower levels may differ (a depth step across a level
            // boundary) and takes its own pixel's level off again, so a pixel gets the weight of its own level.
            split = float2(saturate(lerp(fL, fU, wEff)), float(lower) + wEff);
        }
        else
            reason = probes ? RcGatherNoRays : RcGatherNoProbe;
    }
    if (result.a < 0.0)
        result.r = float(reason); // pack and the composite only test a < 0
    RcGatherOut[q] = result;
    RcGatherSplitOut[q] = split;
}

#elif defined(RC_PASS_PACK)
Texture2D<float> RcDepth : register(t0);
Texture2D<float2> RcMotion : register(t2);
Texture2D<float4> RcGatherRO : register(t23);
RWTexture2D<float4> RcHistA : register(u0);
Texture2D<float2> RcGatherSplitRO : register(t20); // CSGather's (Vfar, lower level + effective upper weight), x < 0 = none
Texture2D<float> LvfFarRC : register(t27);         // LVF-AO V_far, full res (RcMpLvfFar)
RWTexture2D<float4> RcHistB : register(u1);        // V', Vfar' (-1 = no AO split here), effective upper weight, 0

// Records that carry a split add into the split upsample with the pack's own weight.
void rcSplitAdd(int2 q, float w, inout float2 sum, inout float weights)
{
    float2 s = RcGatherSplitRO.Load(int3(q, 0));
    if (s.x >= 0.0)
    {
        sum += w * s;
        weights += w;
    }
}

// One history pixel (p inside the screen): a = (E, view depth or a sentinel), b = V, split = (Vfar' or -1, effective
// upper-level weight); dynamicSkip as the fill needs it.
void rcPackPixel(uint2 p, out float4 a, out float b, out float2 split, out bool dynamicSkip)
{
    a = 0.0;
    b = 0.0;
    split = float2(-1.0, 0.0);
    float2 splitSum = 0.0;
    float splitW = 0.0;
    float d = RcDepth.Load(int3(p, 0));
    float z = d < 1.0 ? rcViewZ(d, RcProj.z, RcProj.w) : 0.0;
    dynamicSkip = (MpFlags.x & RcMpSkipCharacters) != 0u && (RcFrameInfo.z & RcFlagObjectMotion) != 0u &&
        rcDynamicMotion(p, d, RcMotion.Load(int3(p, 0)));
    if (z > 0.0 && z <= RcParams.x && dynamicSkip && (MpFlags.x & RcMpBackgroundFill) != 0u)
    {
        // background fill: valid records within 4 records, depth band of the farthest one
        int2 q0 = int2(p) >> 1;
        float zFar = 0.0;
        [loop] for (int dy = -3; dy <= 4; dy++)
        {
            [loop] for (int dx = -3; dx <= 4; dx++)
            {
                int2 q = clamp(q0 + int2(dx, dy), int2(0, 0), int2(RcScreen.zw) - 1);
                if (RcGatherRO.Load(int3(q, 0)).a < 0.0)
                    continue;
                float dq = RcDepth.Load(int3(rcRecordSource(uint2(q), RcScreen.xy), 0));
                float zq = dq < 1.0 ? rcViewZ(dq, RcProj.z, RcProj.w) : 0.0;
                if (zq >= z * (1.0 - 4.0 * max(MpComposite.w, 1e-4)) && zq > zFar) // not in front of the object
                    zFar = zq;
            }
        }
        float4 sum = 0.0;
        float zSum = 0.0, weights = 0.0;
        float tol = max(MpComposite.w, 1e-4) * zFar;
        if (zFar > 0.0)
        {
            [loop] for (int dy = -3; dy <= 4; dy++)
            {
                [loop] for (int dx = -3; dx <= 4; dx++)
                {
                    int2 q = clamp(q0 + int2(dx, dy), int2(0, 0), int2(RcScreen.zw) - 1);
                    float4 g = RcGatherRO.Load(int3(q, 0));
                    if (g.a < 0.0)
                        continue;
                    float dq = RcDepth.Load(int3(rcRecordSource(uint2(q), RcScreen.xy), 0));
                    float zq = dq < 1.0 ? rcViewZ(dq, RcProj.z, RcProj.w) : 0.0;
                    float dz = zFar - zq;
                    if (!(zq > 0.0) || dz > 4.0 * tol)
                        continue;
                    float w = exp(-dz / tol);
                    sum += w * g;
                    zSum += w * zq;
                    weights += w;
                }
            }
        }
        if (weights > 1e-6)
        {
            float4 g = sum / weights;
            float gamma = MpComposite.x > 0.0 ? MpComposite.x : 1.0;
            float exposure = MpComposite.y > 0.0 ? MpComposite.y : 1.0;
            float3 e = pow(abs(max(g.rgb, 0.0) / exposure), 1.0 / gamma) * MpComposite.z;
            float v = (MpFlags.x & RcMpSkyVisibility) != 0u ? rcPackV(g.a, gamma) : 0.0;
            float zb = zSum / weights;
            if (all(isfinite(e)) && isfinite(v) && isfinite(zb))
            {
                a = float4(e, zb);
                b = v;
            }
        }
    }
    else if (z > 0.0 && z <= RcParams.x && !dynamicSkip)
    {
        int2 q0 = int2(p) >> 1;
        float2 f = (float2(p) - float2(q0 * 2)) * 0.5; // 0 or 0.5: records sit on even pixels
        float4 sum = 0.0;
        float weights = 0.0;
        float tol = max(MpComposite.w, 1e-4) * z;
        [unroll] for (uint c = 0u; c < 4u; c++)
        {
            int2 o = int2(int(c & 1u), int(c >> 1));
            int2 q = min(q0 + o, int2(RcScreen.zw) - 1);
            float4 g = RcGatherRO.Load(int3(q, 0));
            if (g.a < 0.0)
                continue;
            uint2 src = rcRecordSource(uint2(q), RcScreen.xy);
            float dq = RcDepth.Load(int3(src, 0));
            float zq = dq < 1.0 ? rcViewZ(dq, RcProj.z, RcProj.w) : 0.0;
            float dz = abs(zq - z);
            if (!(zq > 0.0) || dz > 4.0 * tol)
                continue;
            float2 bw = o ? f : 1.0 - f;
            float w = (bw.x * bw.y + 0.02) * exp(-dz / tol);
            sum += w * g;
            rcSplitAdd(q, w, splitSum, splitW);
            weights += w;
        }
        if (!(weights > 1e-6))
        {
            // Hole fill: none of the 4 records qualified (thin disocclusion lines, starved probes). Widen to the
            // 4x4 records around, depth-weighted only, before giving up to vanilla ambient.
            [loop] for (int dy = -1; dy <= 2; dy++)
            {
                [loop] for (int dx = -1; dx <= 2; dx++)
                {
                    int2 q = clamp(q0 + int2(dx, dy), int2(0, 0), int2(RcScreen.zw) - 1);
                    float4 g = RcGatherRO.Load(int3(q, 0));
                    if (g.a < 0.0)
                        continue;
                    uint2 src = rcRecordSource(uint2(q), RcScreen.xy);
                    float dq = RcDepth.Load(int3(src, 0));
                    float zq = dq < 1.0 ? rcViewZ(dq, RcProj.z, RcProj.w) : 0.0;
                    float dz = abs(zq - z);
                    if (!(zq > 0.0) || dz > 4.0 * tol)
                        continue;
                    float w = exp(-dz / tol);
                    sum += w * g;
                    rcSplitAdd(q, w, splitSum, splitW);
                    weights += w;
                }
            }
        }
        if (weights > 1e-6)
        {
            float4 g = sum / weights;
            float gamma = MpComposite.x > 0.0 ? MpComposite.x : 1.0;
            float exposure = MpComposite.y > 0.0 ? MpComposite.y : 1.0;
            float3 e = pow(abs(max(g.rgb, 0.0) / exposure), 1.0 / gamma) * MpComposite.z;
            float v = (MpFlags.x & RcMpSkyVisibility) != 0u ? rcPackV(g.a, gamma) : 0.0;
            if (all(isfinite(e)) && isfinite(v))
            {
                a = float4(e, z);
                // AO split: Vfar upsampled like V, faded back to V where our AO fades out (MpDebug.z = its
                // FadeDistance), packed like V. Only while our AO is replacing the game's (RcMpAoSplit).
                if ((MpFlags.x & RcMpAoSplit) != 0u && splitW > 1e-6)
                {
                    float2 sp = splitSum / splitW;
                    float fade = MpDebug.z > 0.0 ? saturate((z - 0.75 * MpDebug.z) / (0.25 * MpDebug.z)) : 0.0;
                    float pv = 0.0;
                    if ((MpFlags.x & RcMpSkyVisibility) != 0u)
                    {
                        if ((MpFlags.x & RcMpLvfFar) != 0u)
                        {
                            float farLin = saturate(LvfFarRC.Load(int3(p, 0)));
                            float rcLin = 1.0 - (1.0 - saturate(MpDebug.y)) * (1.0 - saturate(g.a));
                            pv = pow(saturate(lerp(farLin, rcLin, fade)), 1.0 / gamma);
                        }
                        else
                        {
                            float vf = lerp(saturate(sp.x), saturate(g.a), fade);
                            pv = rcPackV(vf, gamma);
                        }
                    }
                    // The upper weight relative to this pixel's own lower level (the AO picks t0 from it too).
                    int own = rcLevelForCell(RcParams.y * rcPixelWorld(rcLodDistance(rcWorldFromDepth(p, d)), RcParams.z));
                    float wOwn = saturate(sp.y - float(own));
                    if (isfinite(pv) && isfinite(sp.y))
                        split = float2(pv, wOwn);
                }
                b = v;
            }
        }
    }
    if (z > 0.0 && z <= RcParams.x && dynamicSkip && !(a.a > 0.0))
    {
        if ((MpFlags.x & RcMpNeutralDynamic) != 0u)
        {
            a = float4(0.0, 0.0, 0.0, z);
            b = 1.0;
        }
        else
        {
            a = float4(0.0, 0.0, 0.0, RcHistDepthDynamic);
            b = 0.0;
        }
    }
}

[numthreads(8, 8, 1)]
void CSPack(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= RcScreen.xy))
        return;
    float4 a;
    float b;
    bool dynamicSkip;
    float2 split;
    rcPackPixel(p, a, b, split, dynamicSkip);
    RcHistA[p] = a;
    RcHistB[p] = float4(b, split, 0.0);
}

// CSPack fused with the fill base (2026-11-21): a pack group is exactly one 8x8 fill level-0 cell, so the group
// reduces its own pixels into RcFillMean / RcFillWeight instead of CSFillBase re-reading the history (one thread per
// cell, 64 serial loads). The validity test is CSFillBase's on the values as stored (fp16), so mean and weight match
// it up to the summation order.
RWTexture2D<float4> RcPackFillMean : register(u2);
RWTexture2D<float> RcPackFillWeight : register(u3);
groupshared float4 gsPackSum[64];
groupshared float gsPackN[64];

float rcHalf(float x) { return f16tof32(f32tof16(x)); }

[numthreads(8, 8, 1)]
void CSPackFill(uint2 p : SV_DispatchThreadID, uint2 cell : SV_GroupID, uint lane : SV_GroupIndex)
{
    float4 v = 0.0;
    float n = 0.0;
    if (all(p < RcScreen.xy))
    {
        float4 a;
        float b;
        bool dynamicSkip;
        float2 split;
        rcPackPixel(p, a, b, split, dynamicSkip);
        RcHistA[p] = a;
        RcHistB[p] = float4(b, split, 0.0);
        float4 q = float4(rcHalf(a.r), rcHalf(a.g), rcHalf(a.b), rcHalf(b));
        float qz = rcHalf(a.a);
        const bool neutral = (MpFlags.x & RcMpNeutralDynamic) != 0u && (MpFlags.x & RcMpSkipCharacters) != 0u;
        bool valid = qz > 0.0 && qz < RcHistDepthDynamic && all(isfinite(q)) &&
            !(neutral && q.a == 1.0 && all(q.rgb == 0.0) && dynamicSkip);
        if (valid && (MpFlags.x & RcMpFillSkipDynamic) != 0u && (MpFlags.x & RcMpSkipCharacters) == 0u &&
            (RcFrameInfo.z & RcFlagObjectMotion) != 0u)
            valid = !rcDynamicMotion(p, RcDepth.Load(int3(p, 0)), RcMotion.Load(int3(p, 0))); // own character value
        if (valid)
        {
            v = q;
            n = 1.0;
        }
    }
    gsPackSum[lane] = v;
    gsPackN[lane] = n;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint step = 32u; step > 0u; step >>= 1u)
    {
        if (lane < step)
        {
            gsPackSum[lane] += gsPackSum[lane + step];
            gsPackN[lane] += gsPackN[lane + step];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0u)
    {
        float count = gsPackN[0];
        RcPackFillMean[cell] = count > 0.0 ? gsPackSum[0] / count : 0.0;
        RcPackFillWeight[cell] = count / 64.0;
    }
}

#elif defined(RC_PASS_FILL_BASE) || defined(RC_PASS_FILL_DOWN) || defined(RC_PASS_FILL_UP)
// History fill (FillFallback, docs/rc-merge.md §4): a push-pull pyramid over the packed history so that every cell
// holds an RC value. Level 0 has one cell per 8x8 history pixels; level k+1 halves level k (rounded up). Each level
// stores the mean of its valid inputs (RcFillMean: rgb = history A rgb, a = history B) and the valid fraction
// (RcFillWeight, 0..1). The up pass resolves level k from the mean where the cell has data and from the bilinear
// parent where it has little or none: fill_k = lerp(up(fill_k+1), mean_k, saturate(2 w_k)); the top is mean_top, or
// a = -1 when no history pixel at all was valid. The lit shaders read fill_0 (t27) where their reprojected history
// was hidden last frame (or off screen) instead of falling back to vanilla ambient (rc_composite.py, --rc-fill).
static const uint RcFillCell = 8u;

#if defined(RC_PASS_FILL_BASE)
Texture2D<float> RcDepth : register(t0);    // NeutralDynamic: the dynamic test of CSPack, to skip neutral pixels
Texture2D<float2> RcMotion : register(t2);
Texture2D<float4> RcHistARO : register(t24);
Texture2D<float> RcHistBRO : register(t25);
RWTexture2D<float4> RcFillMean : register(u0);
RWTexture2D<float> RcFillWeight : register(u1);

[numthreads(8, 8, 1)]
void CSFillBase(uint2 c : SV_DispatchThreadID)
{
    uint2 size;
    RcFillWeight.GetDimensions(size.x, size.y);
    if (any(c >= size))
        return;
    float4 sum = 0.0;
    float n = 0.0;
    const bool neutral = (MpFlags.x & RcMpNeutralDynamic) != 0u && (MpFlags.x & RcMpSkipCharacters) != 0u;
    [loop] for (uint y = 0u; y < RcFillCell; y++)
    {
        [loop] for (uint x = 0u; x < RcFillCell; x++)
        {
            uint2 p = c * RcFillCell + uint2(x, y);
            if (any(p >= RcScreen.xy))
                continue;
            float4 a = RcHistARO.Load(int3(p, 0));
            if (!(a.a > 0.0) || a.a >= RcHistDepthDynamic)
                continue; // pack wrote nothing (sky, beyond range, no gather data) or a dynamic pixel without background
            float4 v = float4(a.rgb, RcHistBRO.Load(int3(p, 0)));
            if (neutral && v.a == 1.0 && all(v.rgb == 0.0) && (RcFrameInfo.z & RcFlagObjectMotion) != 0u)
            {
                // a neutral dynamic pixel (NeutralDynamic), or a background value that is exactly vanilla anyway
                float d = RcDepth.Load(int3(p, 0));
                if (rcDynamicMotion(p, d, RcMotion.Load(int3(p, 0))))
                    continue;
            }
            if ((MpFlags.x & RcMpFillSkipDynamic) != 0u && (MpFlags.x & RcMpSkipCharacters) == 0u &&
                (RcFrameInfo.z & RcFlagObjectMotion) != 0u &&
                rcDynamicMotion(p, RcDepth.Load(int3(p, 0)), RcMotion.Load(int3(p, 0))))
                continue; // FillSkipCharacters: a character's own value (CompositeCharacters)
            if (!all(isfinite(v)))
                continue;
            sum += v;
            n += 1.0;
        }
    }
    RcFillMean[c] = n > 0.0 ? sum / n : 0.0;
    RcFillWeight[c] = n / float(RcFillCell * RcFillCell);
}

#elif defined(RC_PASS_FILL_DOWN)
Texture2D<float4> RcMeanRO : register(t24);  // level k
Texture2D<float> RcWeightRO : register(t25);
RWTexture2D<float4> RcFillMean : register(u0); // level k + 1
RWTexture2D<float> RcFillWeight : register(u1);

[numthreads(8, 8, 1)]
void CSFillDown(uint2 c : SV_DispatchThreadID)
{
    uint2 size, src;
    RcFillWeight.GetDimensions(size.x, size.y);
    RcWeightRO.GetDimensions(src.x, src.y);
    if (any(c >= size))
        return;
    float4 sum = 0.0;
    float w = 0.0;
    [unroll] for (uint k = 0u; k < 4u; k++)
    {
        uint2 q = c * 2u + uint2(k & 1u, k >> 1u);
        if (any(q >= src))
            continue;
        float wq = RcWeightRO.Load(int3(q, 0));
        sum += wq * RcMeanRO.Load(int3(q, 0));
        w += wq;
    }
    RcFillMean[c] = w > 0.0 ? sum / w : 0.0;
    RcFillWeight[c] = w * 0.25;
}

#else // RC_PASS_FILL_UP; RcPassInfo.x = 1 at the top level (no parent)
Texture2D<float4> RcMeanRO : register(t24);   // level k
Texture2D<float> RcWeightRO : register(t25);
Texture2D<float4> RcParentRO : register(t26); // fill k + 1
RWTexture2D<float4> RcFillOut : register(u0); // fill k

[numthreads(8, 8, 1)]
void CSFillUp(uint2 c : SV_DispatchThreadID)
{
    uint2 size;
    RcWeightRO.GetDimensions(size.x, size.y);
    if (any(c >= size))
        return;
    float4 mean = RcMeanRO.Load(int3(c, 0));
    float w = RcWeightRO.Load(int3(c, 0));
    float4 up = float4(0.0, 0.0, 0.0, -1.0);
    if (RcPassInfo.x == 0u)
    {
        uint2 ps;
        RcParentRO.GetDimensions(ps.x, ps.y);
        // bilinear over the 4 nearest parents (cell centres), skipping parents without data
        float2 f = (float2(c) + 0.5) * 0.5 - 0.5;
        int2 b = int2(floor(f));
        float2 t = f - float2(b);
        float4 sum = 0.0;
        float sw = 0.0;
        [unroll] for (uint k = 0u; k < 4u; k++)
        {
            int2 o = int2(int(k & 1u), int(k >> 1u));
            int2 q = clamp(b + o, int2(0, 0), int2(ps) - 1);
            float4 v = RcParentRO.Load(int3(q, 0));
            if (v.a < 0.0)
                continue;
            float2 bw = o ? t : 1.0 - t;
            float ww = bw.x * bw.y + 1e-4;
            sum += ww * v;
            sw += ww;
        }
        if (sw > 0.0)
            up = sum / sw;
    }
    float4 result;
    if (!(w > 0.0))
        result = up;
    else if (up.a < 0.0)
        result = mean;
    else
        result = lerp(up, mean, saturate(2.0 * w));
    RcFillOut[c] = result;
}
#endif

#elif defined(RC_PASS_DEBUG)
Texture2D<float> RcDepth : register(t0);
Texture2D<float4> RcGBuffer : register(t1);
Texture2D<float2> RcMotion : register(t2); // declared for rcGatherSurface; not read (no dynamic skip)
ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcRecordProbesRO : register(t6);
ByteAddressBuffer RcAccum0RO : register(t16);
ByteAddressBuffer RcMergedRO : register(t17);
ByteAddressBuffer RcReducedRO : register(t18);
ByteAddressBuffer RcMergedAuxRO : register(t19);
Texture2D<float4> RcGatherRO : register(t23);

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"
#include "rc_gather_common.hlsl"

float4 VSDebug(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

// Cosine-weighted mean over the bins (or reduced groups) of a probe that hold data, for normal n.
float3 debugProbe(uint view, uint index, float3 n, out bool any)
{
    float3 sum = 0.0;
    float weights = 0.0;
    any = false;
    if (view == 1u || view == 2u) // c0 raw accumulators / merged
    {
        for (uint b = 0u; b < 32u; b++)
        {
            uint slot = rcBinSlot(0u, index, b);
            float3 l;
            if (view == 1u)
            {
                uint4 acc = RcAccum0RO.Load4(slot * 16u);
                uint rays = acc.w & 0xffffu;
                if (!rays)
                    continue;
                l = float3(acc.xyz) * float(RcCountUnit) / (RcRadianceScale * float(rays));
            }
            else
            {
                if (!(RcMergedAuxRO.Load(slot * 4u) >> 16))
                    continue;
                l = rcUnpackR11G11B10(RcMergedRO.Load(slot * 4u));
            }
            float c = max(dot(rcBinDirection(b, 0u), n), 0.0);
            sum += c * l;
            weights += c;
        }
    }
    else // c1..c3: pre-averaged groups (cascade n-1 directions)
    {
        uint n1 = view - 2u;          // cascade 1..3
        uint groups = rcBinCount(n1 - 1u);
        for (uint j = 0u; j < groups; j++)
        {
            uint r = RcReducedRO.Load(rcReducedSlot(n1, index, j) * 4u);
            if (r == RcNoReduced)
                continue;
            float c = max(dot(rcBinDirection(j, n1 - 1u), n), 0.0);
            sum += c * rcUnpackR11G11B10(r);
            weights += c;
        }
    }
    any = weights > 0.0;
    return any ? sum / weights : 0.0;
}

// Markers: diagonal hatching (4 px stripes) of two colours, so none can be mistaken for a V ramp step (solid fills).
// Dim, so the game's post-TAA gain (it maps 0.25 to ~234/255) keeps them apart.
static const float3 RcDbgMagenta = float3(0.25, 0.0, 0.25);
static const float3 RcDbgWhite = float3(0.25, 0.25, 0.25);
static const float3 RcDbgCyan = float3(0.0, 0.25, 0.25);
static const float3 RcDbgBlack = float3(0.0, 0.0, 0.0);
float4 debugHatch(uint2 p, float3 a, float3 b)
{
    return float4((((p.x + p.y) >> 2) & 1u) ? a : b, 1.0);
}
// views 1-5: no valid c0 probe = magenta / black; probe without rays = magenta / white; lower chain empty but the
// upper has data = cyan / black. Views 6/7, gather found nothing: by reason, magenta / white = probes without rays,
// magenta / black = no probe, cyan / black = character, white / black = other (no normal); sky / beyond range discard.

// View 7: V in ten 0.1 steps, distinct hues at low magnitude (a plain grey saturates in the post chain).
float3 debugVisibility(float v)
{
    static const float3 ramp[10] = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.5, 1.0),
        float3(0.0, 1.0, 1.0), float3(0.0, 1.0, 0.0), float3(0.6, 1.0, 0.0), float3(1.0, 1.0, 0.0),
        float3(1.0, 0.5, 0.0), float3(1.0, 0.0, 0.0), float3(1.0, 1.0, 1.0) };
    return ramp[min(uint(saturate(v) * 10.0), 9u)] * 0.12;
}

// Probe shown for `view` on LOD chain `chain` (0 lower, 1 upper) of record q: its c0 probe, or for views 3..5 that
// probe's cascade (view - 2) ancestor key >> c (the probe the tracer deposits into). RcNoProbe if none.
uint debugShown(uint view, uint2 q, uint chain, out bool missingParent)
{
    missingParent = false;
    uint index = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u + 4u * chain);
    if (index >= RcTotalCapacity) // RcNoProbe / RcPending
        return RcNoProbe;
    int4 k = rcLoadKey(index);
    if (k.w == 0)
        return RcNoProbe;
    if (view < 3u)
        return index;
    uint c = view - 2u;
    uint parent = rcFind(k.xyz >> int(c), k.w - 1, c);
    missingParent = parent == RcNoProbe;
    return parent;
}

float4 PSDebug(float4 position : SV_Position) : SV_Target
{
    uint2 p = uint2(position.xy);
    uint view = MpFlags.y;
    uint2 q = min(p / RcRecordStride, RcScreen.zw - 1u);
    float scale = MpDebug.x > 0.0 ? MpDebug.x : 1.0;
    if (view == 7u && p.y < 24u)
    {
        // legend: V = 0.05 .. 0.95 left to right, with dark separators
        uint seg = min(p.x * 10u / RcScreen.x, 9u);
        bool edge = (p.x * 10u) % RcScreen.x < 10u || p.y >= 22u;
        return float4(edge ? 0.0.xxx : debugVisibility((float(seg) + 0.5) / 10.0), 1.0);
    }
    // Same surface (record source pixel, normal) as the tracer and the gather, so a full-resolution pixel of
    // another surface inside the 2x2 block does not look up the record's probe with its own normal.
    RcSurface s;
    if (!rcGatherSurface(q, RcDepth, RcGBuffer, RcMotion, false, s))
        discard;
    if (view == 6u || view == 7u)
    {
        float4 g = RcGatherRO.Load(int3(q, 0));
        if (g.a < 0.0)
        {
            uint reason = uint(g.r + 0.5);
            if (reason == RcGatherNoRays)
                return debugHatch(p, RcDbgMagenta, RcDbgWhite);
            if (reason == RcGatherNoProbe)
                return debugHatch(p, RcDbgMagenta, RcDbgBlack);
            if (reason == RcGatherCharacter)
                return debugHatch(p, RcDbgCyan, RcDbgBlack);
            if (reason == RcGatherBeyond || reason == RcGatherNoSurface)
                discard;
            return debugHatch(p, RcDbgWhite, RcDbgBlack);
        }
        return float4(view == 6u ? g.rgb * scale : debugVisibility(g.a), 1.0);
    }
    bool missingParent;
    uint shown = debugShown(view, q, 0u, missingParent);
    if (missingParent)
        return float4(float(((p.x >> 2) ^ (p.y >> 2)) & 1u).xxx * 0.25, 1.0); // missing ancestor: dark checker
    if (shown == RcNoProbe)
        return debugHatch(p, RcDbgMagenta, RcDbgBlack);
    bool any;
    float3 e = debugProbe(view, shown, s.normal, any);
    if (any)
        return float4(e * scale, 1.0);
    bool anyUpper = false, missingUpper;
    uint upper = debugShown(view, q, 1u, missingUpper);
    if (upper != RcNoProbe)
        debugProbe(view, upper, s.normal, anyUpper);
    return anyUpper ? debugHatch(p, RcDbgCyan, RcDbgBlack) : debugHatch(p, RcDbgMagenta, RcDbgWhite);
}
#endif
