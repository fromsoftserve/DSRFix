// vol_common.hlsl: the pure maths of the volumetric fog (docs/vol-fog.md section 4).
//
// Shared by the fog passes (vol_fog.hlsl), the GATE-0 view (vol_gate0.hlsl) and the offline harness
// (tools/vol_harness), which mirrors these functions on the CPU. Rules for this file:
//   - no resources, no cbuffers, no globals other than the constants below;
//   - every input is an argument; every function is deterministic;
//   - intrinsics limited to exp, log, pow, sqrt, abs, min, max, clamp, saturate, dot, length, lerp.
// Conventions (pinned; the harness tests against them):
//   - "receiver space" = the TAA camera's eye-relative world space (core's clipToWorld). The game's lit draws
//     and the cascade matrices live in the same space (docs/vol-fog.md section 2).
//   - Matrices are passed as ROWS for column vectors: q.i = dot(row_i, float4(p, 1)).
//   - viewZ = dot(viewRow.xyz, p) + viewRow.w (= clip.w of the main camera, metres along the view axis).
//   - Shadow compare result 1 = SHADOWED (the game's s7 uses compare GREATER: reference > stored depth).
#ifndef VOL_COMMON_HLSL
#define VOL_COMMON_HLSL

static const float VOL_PI = 3.14159265;

// ------------------------------------------------------------------------------------------------ froxel slices
// Exponential slices in view depth. Slice coordinate s in [0, gridZ]; slice i covers [i, i+1], centre i + 0.5.
//   viewZ(s) = zNear * (zFar / zNear)^(s / gridZ)
float VolSliceToViewZ(float s, float gridZ, float zNear, float zFar)
{
    return zNear * exp(log(zFar / zNear) * (s / gridZ));  // = zNear * (zFar/zNear)^(s/gridZ)
}

float VolViewZToSlice(float viewZ, float gridZ, float zNear, float zFar)
{
    return gridZ * log(max(viewZ, 1e-6) / zNear) / log(zFar / zNear);
}

// Texture coordinate w of the INTEGRATED volume for the fog accumulated from the eye to viewZ.
// Integrated texel i holds the accumulation to the far edge of slice i (s = i + 1), whose texel centre is
// (i + 0.5) / gridZ, so the edge s maps to (s - 0.5) / gridZ. Clamped to the grid; for s < 1 the caller blends
// toward "no fog" with VolNearFade (hardware clamping would otherwise give the whole first slice).
float VolIntegratedW(float viewZ, float gridZ, float zNear, float zFar)
{
    const float s = clamp(VolViewZToSlice(viewZ, gridZ, zNear, zFar), 0.0, gridZ);
    return (s - 0.5) / gridZ;
}

float VolNearFade(float viewZ, float gridZ, float zNear, float zFar)
{
    return saturate(VolViewZToSlice(viewZ, gridZ, zNear, zFar));
}

// Texture coordinate w of the INJECTED (per-froxel) volume for a point at viewZ: texel i centre = slice centre.
float VolFroxelW(float viewZ, float gridZ, float zNear, float zFar)
{
    return VolViewZToSlice(viewZ, gridZ, zNear, zFar) / gridZ;
}

// ------------------------------------------------------------------------------------------------ rays
// Point at view depth viewZ on the ray eye + t * dir (dir need not be normalised).
float3 VolRayPoint(float3 eye, float3 dir, float4 viewRow, float viewZ)
{
    const float vzEye = dot(viewRow.xyz, eye) + viewRow.w;
    const float t = (viewZ - vzEye) / dot(viewRow.xyz, dir);
    return eye + dir * t;
}

// Path length (metres) along the ray per metre of view depth: |dir| / (viewRow.xyz . dir). >= 1 off-centre.
float VolRayStretch(float3 dir, float4 viewRow)
{
    return length(dir) / max(dot(viewRow.xyz, dir), 1e-6);
}

// ------------------------------------------------------------------------------------------------ sun shadow
// The game's cascade select (FRPG_ShadowFunc.fxh): slice = count(splits < viewZ) - 1; -1 = before split 0.
int VolCascade(float viewZ, float4 splits)
{
    float n = 0.0;
    n += splits.x < viewZ ? 1.0 : 0.0;
    n += splits.y < viewZ ? 1.0 : 0.0;
    n += splits.z < viewZ ? 1.0 : 0.0;
    n += splits.w < viewZ ? 1.0 : 0.0;
    return (int)n - 1;
}

// Atlas coordinate of receiver-space point p for one cascade (rows m0..m3, clamp rect cl = (x0, y0, x1, y1)),
// with the rect shrunk by `inset` (atlas uv units) on every side so a filtered tap never reads the neighbouring
// cascade's quadrant (fog 2x2 hardware PCF: 1 texel; GATE-0 3x3 offsets + 2x2: 2.5 texels).
// Returns (u, v, depth, covered). covered = 0 when the light-space w <= 0 or (u, v) falls outside the inset rect.
// The game pushes such points out of [0, 1], where the border (0) under compare GREATER reads as SHADOWED; that
// is why sky and far vistas went red in the old gate-0 view. Callers fall back to the next cascade, and past the
// last one use VolUncoveredVisibility (docs/vol-fog.md section 4).
float4 VolShadowCoordInset(float3 p, float4 m0, float4 m1, float4 m2, float4 m3, float4 cl, float inset)
{
    const float4 q = float4(p, 1.0);
    const float w = dot(m3, q);
    if (!(w > 1e-6))
        return float4(0.0, 0.0, 0.0, 0.0);
    const float3 sc = float3(dot(m0, q), dot(m1, q), dot(m2, q)) / w;
    const float covered = (sc.x >= cl.x + inset && sc.y >= cl.y + inset && sc.x <= cl.z - inset &&
        sc.y <= cl.w - inset) ? 1.0 : 0.0;
    return float4(sc, covered);
}

float4 VolShadowCoord(float3 p, float4 m0, float4 m1, float4 m2, float4 m3, float4 cl)
{
    return VolShadowCoordInset(p, m0, m1, m2, m3, cl, 0.0);
}

// Distance of uv from the edge of the inset rect, as a fraction of the rect's smaller side (0 at the edge,
// 0.5 at the centre of a square rect). Used to fade the last cascade into the uncovered value.
float VolCoverEdge(float2 uv, float4 cl, float inset)
{
    const float2 d = min(uv - cl.xy, cl.zw - uv) - inset;
    return saturate(min(d.x, d.y) / max(min(cl.z - cl.x, cl.w - cl.y), 1e-6));
}

// Depth analogue of VolCoverEdge for cascade c (R4): distance from viewZ to the cascade's far split, as a fraction
// of its depth range [splits[c], splits[c+1]], saturated. 1 for the last cascade (no far split) and for points
// before the cascade's range (a coarser fallback cascade). Past splits[c+1] the main camera selects c+1.
float VolCascadeDepthEdge(float viewZ, int c, float4 splits)
{
    if (c >= 3)
        return 1.0;
    const float z0 = c == 0 ? splits.x : (c == 1 ? splits.y : splits.z);
    const float z1 = c == 0 ? splits.y : (c == 1 ? splits.z : splits.w);
    return saturate((z1 - viewZ) / max(z1 - z0, 1e-6));
}

// Sun visibility for air near and past the coverage of the LAST cascade: inside the rect the measured value,
// blended toward `uncoveredVis` over the outer `edgeFade` fraction of the rect (so shafts neither cut off hard
// nor make distant air glow evenly). edge01 = VolCoverEdge(...).
float VolUncoveredVisibility(float visCovered, float uncoveredVis, float edge01, float edgeFade)
{
    return lerp(uncoveredVis, visCovered, saturate(edge01 / max(edgeFade, 1e-6)));
}

// Fog amount multiplier for pixels toward MaxDistance: 1 up to 0.75 zFar, smoothstep to farAmount at zFar and
// beyond (no ring at MaxDistance when farAmount < 1).
float VolFarAmount(float viewZ, float zFar, float farAmount)
{
    float t = saturate((viewZ - 0.75 * zFar) / (0.25 * zFar));
    t = t * t * (3.0 - 2.0 * t);
    return lerp(1.0, farAmount, t);
}

// The game's distance fade (ShadowMapParam.y start, .z scale) on the eye distance (|v3| in the game).
float VolShadowFade(float eyeDistance, float fadeStart, float fadeScale)
{
    return saturate((fadeStart - eyeDistance) * fadeScale);
}

// Sun visibility 0..1 from a compare result (1 = shadowed), coverage and fade.
float VolSunVisibility(float compareShadowed, float covered, float fade)
{
    return 1.0 - covered * fade * saturate(compareShadowed);
}

// ------------------------------------------------------------------------------------------------ medium
// Henyey-Greenstein phase, normalised so the isotropic phase (g = 0) is exactly 1 (= 4 pi p_HG).
// cosTheta = dot(viewDir, L): viewDir from the eye toward the sample, L toward the sun (= -ShadowLightDir).
// g > 0 brightens looking into the sun. Peak (cosTheta = 1) = (1 + g) / (1 - g)^2.
float VolPhaseHG(float cosTheta, float g)
{
    const float g2 = g * g;
    const float d = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (d * sqrt(d));
}

// Extinction sigma_t (1/m) at absolute height heightAbs:
//   base * min(exp(-falloff * (heightAbs - heightBase)), maxFactor) * max(1 + noiseAmount * (2 noise01 - 1), 0)
// Far density fade (round 2): the medium thins from FarFade.x over 1/FarFade.y metres of view depth to the factor
// FarFade.z (smoothstep), so uniformly lit air past the shadow cascades does not wash the far scene out (vanilla
// fog already handles distance). FarFade.y = 0 -> factor 1 (no fade).
float VolFarDensity(float viewZ, float4 farFade)
{
    float t = saturate((viewZ - farFade.x) * farFade.y);
    t = t * t * (3.0 - 2.0 * t);
    return lerp(1.0, farFade.z, t);
}

float VolDensity(float base, float heightAbs, float heightBase, float falloff, float maxFactor, float noise01,
    float noiseAmount)
{
    const float h = min(exp(-falloff * (heightAbs - heightBase)), maxFactor);
    const float n = max(1.0 + noiseAmount * (2.0 * noise01 - 1.0), 0.0);
    return base * h * n;
}

// One slice of front-to-back integration, energy conserving (Hillaire 2015, "Physically based and unified
// volumetric rendering in Frostbite"). acc = (in-scatter rgb, transmittance) up to the slice's near edge;
// scat = sigma_s * L (radiance per metre), ext = sigma_t (1/m), len = path length through the slice (m).
// Returns the accumulation to the far edge. Scene composite: colour * acc.a + acc.rgb.
float4 VolIntegrateStep(float4 acc, float3 scat, float ext, float len)
{
    const float tr = exp(-ext * len);
    const float3 sInt = ext > 1e-7 ? (scat - scat * tr) / ext : scat * len;
    return float4(acc.rgb + acc.a * sInt, acc.a * tr);
}

// History reprojection: texture coordinate in the previous frame's injected volume of point pPrev (previous
// receiver space), from the previous world->clip rows. Returns (u, v, w, valid).
float4 VolHistoryCoord(float3 pPrev, float4 r0, float4 r1, float4 r2, float4 r3, float gridZ, float zNear,
    float zFar)
{
    const float4 q = float4(pPrev, 1.0);
    const float cw = dot(r3, q);
    if (!(cw > zNear * 0.5))
        return float4(0.0, 0.0, 0.0, 0.0);
    const float2 ndc = float2(dot(r0, q), dot(r1, q)) / cw;
    const float3 uvw = float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, VolFroxelW(cw, gridZ, zNear, zFar));
    const float valid = (uvw.x >= 0.0 && uvw.y >= 0.0 && uvw.z >= 0.0 && uvw.x <= 1.0 && uvw.y <= 1.0 &&
        uvw.z <= 1.0) ? 1.0 : 0.0;
    return float4(uvw, valid);
}

#endif
