// vol_fog.hlsl: volumetric fog passes (docs/vol-fog.md). cs_5_0 / vs_5_0 / ps_5_0, no wave ops.
//   CSInject     density x in-scatter per froxel (sun via the game's shadow atlas) + temporal reprojection
//   CSIntegrate  front-to-back integration per froxel column
//   VSFull / PSComposite  colour' = colour * T + S at the opaque depth (blend ONE, SRC_ALPHA), debug views 4-6
#include "vol_common.hlsl"
#include "vol_cb.hlsl"

SamplerComparisonState Cmp : register(s0);  // the game's s7 (comparison, linear, border 0, GREATER)
SamplerState Linear : register(s1);         // linear clamp

// ------------------------------------------------------------------------------------------------ helpers
// Ray direction (not normalised) of the grid position `cell` (in froxel units) from the eye.
float3 FroxelRay(float2 cell)
{
    const float2 ndc = float2(cell.x / Grid.x * 2.0 - 1.0, 1.0 - cell.y / Grid.y * 2.0);
    const float4 h = VolReconstruct(ndc, 0.5);
    return h.xyz / h.w - Eye.xyz;
}

float3 PixelRay(float2 ndc)
{
    const float4 h = VolReconstruct(ndc, 0.5);
    return h.xyz / h.w - Eye.xyz;
}

// Sun visibility (1 lit, 0 shadowed) of a receiver-space point at main-camera view depth viewZ.
float SunVisibility(Texture2D<float> atlas, float3 p, float viewZ)
{
    if (ShadowFade.z < 0.5)
        return 1.0;
    const int c0 = VolCascade(viewZ, Splits);
    if (c0 < 0)
        return 1.0;
    // The selected cascade, else the next coarser one that covers the point (rect inset by 1 texel for the 2x2
    // PCF tap). Near the edge of the cascade used, if no coarser cascade covers the point (so leaving the rect
    // means uncovered air), the visibility fades into UncoveredSun over EdgeFade; the same over the last EdgeFade of
    // the cascade's depth range (past its far split the next cascade is selected and nothing covers the point);
    // past every cascade the air gets UncoveredSun.
    const float inset = ShadowFade.w;
    [loop] for (int c = c0; c < 4; ++c)
    {
        const float4 q = VolShadowCoordInset(p, Mtx[c * 4 + 0], Mtx[c * 4 + 1], Mtx[c * 4 + 2], Mtx[c * 4 + 3],
            Clamp[c], inset);
        if (q.w > 0.5)
        {
            const float cmp = atlas.SampleCmpLevelZero(Cmp, q.xy, q.z);
            const float vis = VolSunVisibility(cmp, 1.0, VolShadowFade(length(p - Eye.xyz), ShadowFade.x, ShadowFade.y));
            // Rect edge and depth edge (far split, R4) together: the nearer one sets the fade.
            const float edge = min(VolCoverEdge(q.xy, Clamp[c], inset), VolCascadeDepthEdge(viewZ, c, Splits));
            if (edge >= Mode.z)
                return vis;
            bool behind = false;  // a coarser cascade covers this point: no fade (R1 rule)
            [loop] for (int k = c + 1; k < 4 && !behind; ++k)
                behind = VolShadowCoordInset(p, Mtx[k * 4 + 0], Mtx[k * 4 + 1], Mtx[k * 4 + 2], Mtx[k * 4 + 3],
                    Clamp[k], inset).w > 0.5;
            return behind ? vis : VolUncoveredVisibility(vis, Range.w, edge, Mode.z);
        }
    }
    return Range.w;
}

uint Hash3(int3 c)
{
    uint3 p = uint3(c) * uint3(1597334673u, 3812015801u, 2798796415u);
    uint n = (p.x ^ p.y ^ p.z) * 1597334673u;
    return n ^ (n >> 16);
}

float Hash01(int3 c)
{
    return (float)(Hash3(c) >> 8) * (1.0 / 16777216.0);
}

float ValueNoise(float3 x)
{
    const float3 i = floor(x);
    float3 f = x - i;
    f = f * f * (3.0 - 2.0 * f);
    const int3 c = int3(i);
    const float a = lerp(Hash01(c + int3(0, 0, 0)), Hash01(c + int3(1, 0, 0)), f.x);
    const float b = lerp(Hash01(c + int3(0, 1, 0)), Hash01(c + int3(1, 1, 0)), f.x);
    const float e = lerp(Hash01(c + int3(0, 0, 1)), Hash01(c + int3(1, 0, 1)), f.x);
    const float g = lerp(Hash01(c + int3(0, 1, 1)), Hash01(c + int3(1, 1, 1)), f.x);
    return lerp(lerp(a, b, f.y), lerp(e, g, f.y), f.z);
}

// Two octaves, 0..1.
float FogNoise(float3 x)
{
    return ValueNoise(x) * 0.65 + ValueNoise(x * 2.03 + 17.3) * 0.35;
}

// ------------------------------------------------------------------------------------------------ inject
Texture3D<float4> History : register(t0);
Texture2D<float> AtlasInject : register(t1);
RWTexture3D<float4> OutInject : register(u0);

[numthreads(8, 8, 1)]
void CSInject(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)Grid.x || id.y >= (uint)Grid.y || id.z >= (uint)Grid.z)
        return;
    // Jitter: R2 in x/y (shared), R1 + interleaved gradient noise in z (decorrelates columns).
    const float ign = frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715))));
    // Jitter=0 (Mode.y = 0): froxel centre in all three axes (Jitter.xyz = 0.5 from the CPU).
    const float3 j = Mode.y > 0.5 ? float3(Jitter.xy, frac(Jitter.z + ign)) : Jitter.xyz;
    const float3 dir = FroxelRay(float2(id.xy) + j.xy);
    const float viewZ = VolSliceToViewZ((float)id.z + j.z, Grid.z, Range.x, Range.y);
    const float3 p = VolRayPoint(Eye.xyz, dir, ViewRow, viewZ);
    const float3 pAbs = p + AbsOffset.xyz;

    const float n01 = Height.w > 0.0 ? FogNoise((pAbs + NoiseP.xyz) * NoiseP.w) : 0.5;
    const float sigma = VolDensity(Ambient.w, pAbs.y, Height.x, Height.y, Height.z, n01, Height.w) *
        VolFarDensity(viewZ, FarFade);
    float3 L = Ambient.rgb;
    if (SunDir.w > 0.0)
    {
        const float cosT = dot(normalize(p - Eye.xyz), SunDir.xyz);
        L += SunColor.rgb * (SunDir.w * VolPhaseHG(cosT, SunColor.w) * SunVisibility(AtlasInject, p, viewZ));
    }
    float4 cur = float4(sigma * L, sigma);

    if (PrevShift.w > 0.0)
    {
        const float3 dirC = FroxelRay(float2(id.xy) + 0.5);
        const float zC = VolSliceToViewZ((float)id.z + 0.5, Grid.z, Range.x, Range.y);
        const float3 pc = VolRayPoint(Eye.xyz, dirC, ViewRow, zC);
        const float4 hc = VolHistoryCoord(pc + PrevShift.xyz, PrevRows[0], PrevRows[1], PrevRows[2], PrevRows[3],
            Grid.z, Range.x, Range.y);
        if (hc.w > 0.5)
        {
            const float4 hist = History.SampleLevel(Linear, hc.xyz, 0);
            cur = lerp(cur, hist, PrevShift.w);
        }
    }
    // Never let a NaN/Inf into the history (it would persist).
    // (exponent bits all set = NaN or Inf; isnan() is folded away by fxc without /Gis)
    if (any((asuint(cur) & 0x7f800000u) == 0x7f800000u))
        cur = float4(0, 0, 0, 0);
    OutInject[id] = max(cur, 0.0);
}

// ------------------------------------------------------------------------------------------------ integrate
Texture3D<float4> InjectIn : register(t0);
RWTexture3D<float4> OutIntegrated : register(u0);

[numthreads(8, 8, 1)]
void CSIntegrate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)Grid.x || id.y >= (uint)Grid.y)
        return;
    const float stretch = VolRayStretch(FroxelRay(float2(id.xy) + 0.5), ViewRow);
    float4 acc = float4(0, 0, 0, 1);
    float z0 = 0.0;  // slice 0 integrates from the eye
    const uint count = (uint)Grid.z;
    [loop] for (uint z = 0; z < count; ++z)
    {
        const float z1 = VolSliceToViewZ((float)(z + 1), Grid.z, Range.x, Range.y);
        const float4 f = InjectIn.Load(int4(id.xy, z, 0));
        acc = VolIntegrateStep(acc, f.rgb, f.a, (z1 - z0) * stretch);
        OutIntegrated[uint3(id.xy, z)] = acc;
        z0 = z1;
    }
}

// ------------------------------------------------------------------------------------------------ composite
Texture2D<float> Depth : register(t0);
Texture3D<float4> Integrated : register(t1);
Texture2D<float> AtlasComposite : register(t2);

float4 VSFull(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

// The integrated volume at uvw: Filter=1 (Mode.w) = cubic B-spline in x/y (4 bilinear taps, Sigg & Hadwiger),
// linear in depth. Froxels are 16 px at 160x90 / 1440p; trilinear shows their edges as steps along thin shafts.
float4 SampleIntegrated(float3 uvw)
{
    float4 r = Integrated.SampleLevel(Linear, uvw, 0);
    [branch] if (Mode.w > 0.5)
    {
        const float2 size = Grid.xy;
        const float2 tc = uvw.xy * size - 0.5;
        const float2 i = floor(tc);
        const float2 f = tc - i;
        const float2 f2 = f * f, f3 = f2 * f;
        const float2 w0 = (-f3 + 3.0 * f2 - 3.0 * f + 1.0) / 6.0;
        const float2 w1 = (3.0 * f3 - 6.0 * f2 + 4.0) / 6.0;
        const float2 w2 = (-3.0 * f3 + 3.0 * f2 + 3.0 * f + 1.0) / 6.0;
        const float2 w3 = f3 / 6.0;
        const float2 g0 = w0 + w1, g1 = w2 + w3;
        const float2 p0 = (i - 1.0 + w1 / g0 + 0.5) / size;
        const float2 p1 = (i + 1.0 + w3 / g1 + 0.5) / size;
        r = g0.y * (g0.x * Integrated.SampleLevel(Linear, float3(p0.x, p0.y, uvw.z), 0) +
                    g1.x * Integrated.SampleLevel(Linear, float3(p1.x, p0.y, uvw.z), 0)) +
            g1.y * (g0.x * Integrated.SampleLevel(Linear, float3(p0.x, p1.y, uvw.z), 0) +
                    g1.x * Integrated.SampleLevel(Linear, float3(p1.x, p1.y, uvw.z), 0));
    }
    return r;
}

// Fog (in-scatter rgb, transmittance) at pixel uv with depth d, exactly as composited; viewZ out (1e9 = sky),
// p out = the surface point in receiver space (valid when viewZ < 1e8).
float4 FogAt(float2 uv, float d, out float viewZ, out float3 p)
{
    const float2 ndc = uv * float2(2, -2) + float2(-1, 1);
    const float4 h = VolReconstruct(ndc, d);
    viewZ = 1e9;
    p = Eye.xyz;
    if (d < 1.0 && h.w > 0.0)
    {
        p = h.xyz / h.w;
        viewZ = dot(ViewRow.xyz, p) + ViewRow.w;
    }
    const float zc = min(max(viewZ, 0.0), Range.y);
    const float4 st = SampleIntegrated(float3(uv, VolIntegratedW(zc, Grid.z, Range.x, Range.y)));
    return lerp(float4(0, 0, 0, 1), st, VolNearFade(zc, Grid.z, Range.x, Range.y) *
        VolFarAmount(viewZ, Range.y, Range.z));
}

float4 PSComposite(float4 pos : SV_Position) : SV_Target
{
    const int mode = (int)Mode.x;
    const float d = Depth.Load(int3(pos.xy, 0));
    const float2 uv = pos.xy * Screen.zw;
    float viewZ;
    float3 pSurf;
    const float4 st = FogAt(uv, d, viewZ, pSurf);
    // Debug views write into the scene-referred buffer before the tonemap: scale 1.0 to the scene white
    // (DebugScale.x = 2 x mean scene luminance when calibrated), else they saturate (white T, yellow mode 6).
    const float white = DebugScale.x > 0.0 ? DebugScale.x : 1.0;

    if (mode == 4)  // fog only (scene units)
        return float4(st.rgb, 0);
    if (mode == 5)  // transmittance, 1 = scene white
        return float4(st.aaa * white, 0);
    if (mode == 6)  // mean sun visibility over the shadowed part of the view ray, contrast-stretched
    {
        const float2 ndc = uv * float2(2, -2) + float2(-1, 1);
        const float3 dir = PixelRay(ndc);
        const float zc = min(max(viewZ, 0.0), Range.y);
        // Only the part of the ray the cascades can cover (FarFade.x = shadow reach); air past it is UncoveredSun
        // everywhere and averaged in it flattens the view.
        const float zEnd = FarFade.x > 0.0 ? min(zc, FarFade.x) : zc;
        float vis = 0.0;
        [loop] for (int k = 0; k < 32; ++k)
        {
            const float z = zEnd * ((float)k + 0.5) / 32.0;
            vis += SunVisibility(AtlasComposite, VolRayPoint(Eye.xyz, dir, ViewRow, z), z);
        }
        vis /= 32.0;
        const float shown = vis * vis * vis;  // stretch near 1: lit air with a few shadowed metres reads darker
        const float3 c = lerp(float3(0.05, 0.1, 0.4), float3(1.0, 0.85, 0.5), shown) * (0.25 + 0.75 * SunDir.w);
        return float4(c * white, 0);
    }
    return st;
}
