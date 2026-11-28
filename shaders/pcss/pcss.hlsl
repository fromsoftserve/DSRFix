// PCSS (percentage-closer soft shadows) for Dark Souls Remastered's cascaded sun shadow (docs/pcss.md).
//
// This file is the single source of the PCSS maths. Two consumers:
//   - shaders/pcss/pcss_patch.py compiles it as a tiny pixel shader (entry PcssSnippet) once per cbuffer family and
//     splices the instructions into the game's cascaded lit programs (FRPG_*Csd*), right after the game's own 3x3 PCF.
//     The snippet's inputs / output are remapped: SV_Position -> the game's v0, TEXCOORD0 -> the game's v1 (camera-
//     relative world xyz, w = view depth), TEXCOORD1 -> a copy of the game's shadow coordinate (u, v, depth after the
//     divide), SV_Target.x -> a new temp. cb0 / t7 / s7 are the game's own registers; b11 is ours (src/pcss.cpp).
//   - tools/rc_merge_test/pcss_test.cpp compiles it as a compute-free pixel shader against synthetic atlases.
//
// Output: -1 = "not active" (cb11 unbound or without the magic, or the pixel is outside its cascade's clamp rect) and
// the game keeps its own PCF value bit for bit; otherwise the PCSS shadow amount in [0, 1] (1 = shadowed, the same
// sense as the game's s7: comparison GREATER, border 0), which replaces the game's 3x3 average before
// `min(facing + pcf, 1)`.
//
// Defines (set by the patcher per family; defaults = family A, gFC_ layout):
//   PCSS_START  StartDist (4 cascade split view depths)      A cb0[23]   B cb0[123]
//   PCSS_MTX    ShadowMapMtxArray[4] (rows)                 A cb0[40]   B cb0[140]
//   PCSS_CLAMP  ShadowMapClamp[4] (u0, v0, u1, v1)          A cb0[56]   B cb0[157]
//   PCSS_HAVE_POS 1 if the program has SV_Position (screen-space noise), else a hash of v1.xyz
#ifndef PCSS_START
#define PCSS_START 23
#endif
#ifndef PCSS_MTX
#define PCSS_MTX 40
#endif
#ifndef PCSS_CLAMP
#define PCSS_CLAMP 56
#endif
#ifndef PCSS_HAVE_POS
#define PCSS_HAVE_POS 1
#endif

#define PCSS_MAGIC 16384.0
#define PCSS_MAX_SAMPLES 64

// b11, written by src/pcss.cpp (include/pcss.h has the C++ mirror). Unbound reads 0 -> c0.x != magic -> inactive.
cbuffer PcssParams : register(b11)
{
    float4 pcssC0;   // x magic 16384, y blocker-search samples, z PCF samples, w noise frame (0..63)
    float4 pcssC1;   // x tan(half light angle), y min radius (atlas texels), z max radius (atlas texels),
                     // w max penumbra radius (m)
    float4 pcssC2;   // x constant bias (m), y slope bias (m of depth per m of lateral offset), z debug, w unused
    float4 pcssDisk[PCSS_MAX_SAMPLES]; // xy blocker-search disk (unit), zw PCF disk (unit)
};

cbuffer GameGlobals : register(b0)
{
    float4 gameCb[210];
};

Texture2D<float> pcssAtlas : register(t7);
SamplerComparisonState pcssCmp : register(s7);

float PcssNoise(float2 pix, float3 pos)
{
#if PCSS_HAVE_POS
    // interleaved gradient noise, animated per frame (the TAA accumulates it)
    const float2 p = pix + pcssC0.w * 5.588238;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
#else
    return frac(sin(dot(pos, float3(12.9898, 78.233, 37.719)) + pcssC0.w * 0.618034) * 43758.5453);
#endif
}

// The PCSS value for a receiver at p (v1.xyz) with shadow coordinate sc (after the divide) in the cascade with matrix
// rows r0..r3 and clamp rect `rect`: 0 when the blocker search finds nothing, else the variable-kernel PCF (or the
// Debug=2 penumbra shade).
float PcssCore(float3 sc, float3 p, float2 pix, float4 r0, float4 r1, float4 r2, float4 r3, float4 rect)
{
    float result;
    // Light direction (sign irrelevant): rows 0 and 1 are perpendicular to it in every cascade matrix (a
    // shadow map's uv does not change along a light ray), so L || cross(row0, row1). Avoids depending on
    // ShadowLightDir, which some programs (the *_Non variants) do not read.
    const float3 L = normalize(cross(r0.xyz, r1.xyz));
    const float w = max(dot(float4(p, 1.0), r3), 1e-6);
    // Local Jacobian of the (perspective, LiSPSM-like) cascade matrix at the receiver. Rows 0, 1 and 3 are
    // perpendicular to the light in the captured matrices, so w is constant along a light ray (also true for an
    // orthographic matrix). ju / jv: gradient of u / v per metre (across the light); gd: gradient of the
    // stored depth per metre.
    const float3 ju = (r0.xyz - sc.x * r3.xyz) / w;
    const float3 jv = (r1.xyz - sc.y * r3.xyz) / w;
    const float3 gd = (r2.xyz - sc.z * r3.xyz) / w;
    const float dpm = max(abs(dot(gd, L)), 1e-9); // depth per metre along the light
    // Taps live in metres in the plane across the light, basis e1 = ju / |ju|, e2 = L x e1. Each tap offset o
    // (metres) maps to an atlas uv offset J o (J has shear under the perspective matrix: ju picks up a part
    // along the warp axis through w) and to a depth change dot(gl, o): under a perspective matrix even a
    // surface facing the light changes depth across the light, so every tap is compared with that plane.
    const float3 e1 = ju * rsqrt(max(dot(ju, ju), 1e-18));
    const float3 e2 = cross(L, e1);
    const float2x2 J = float2x2(dot(ju, e1), dot(ju, e2), dot(jv, e1), dot(jv, e2));
    const float2 gl = float2(dot(gd, e1), dot(gd, e2));
    const float2 upm = float2(length(ju), length(jv)); // atlas uv per metre, for the texel limits
    uint aw, ah;
    pcssAtlas.GetDimensions(aw, ah);
    const float2 size = float2(aw, ah);
    const float2 texel = 1.0 / size;
    const float2 lo = rect.xy + 0.5 * texel;
    const float2 hi = rect.zw - 0.5 * texel;
    // radius limits in metres (the longer uv axis decides, so no tap goes past MaxRadius texels)
    const float umax = max(max(upm.x, upm.y), 1e-9);
    const float capM = min(pcssC1.w, pcssC1.z * texel.x / umax);
    const float minM = min(pcssC1.y * texel.x / umax, capM);
    float s, c;
    sincos(PcssNoise(pix, p) * 6.2831853, s, c);
    const float2x2 rot = float2x2(c, -s, s, c);

    // 1. blocker search over the largest penumbra we allow
    const int nb = (int)pcssC0.y;
    float sum = 0.0, cnt = 0.0;
    [loop] for (int i = 0; i < nb; ++i)
    {
        const float2 o = mul(rot, pcssDisk[i].xy) * capM; // metres
        const float2 uv = clamp(sc.xy + mul(J, o), lo, hi);
        const float z = pcssAtlas.Load(int3(uv * size, 0));
        const float plane = sc.z + dot(o, gl);
        const float bias = dpm * (pcssC2.x + pcssC2.y * length(o));
        [flatten] if (z < plane - bias)
        {
            sum += plane - z; // blocker distance in front of the receiver plane, depth units
            cnt += 1.0;
        }
    }
    result = 0.0;
    [branch] if (cnt > 0.0)
    {
        // 2. penumbra: blocker-to-receiver distance along the light times tan(half angle)
        const float penM = (sum / cnt) / dpm * pcssC1.x;
        const float rM = clamp(penM, minM, capM);
        // 3. variable-kernel PCF with the game's comparison sampler (2x2 bilinear per tap)
        const int np = (int)pcssC0.z;
        float acc = 0.0;
        [loop] for (int j = 0; j < np; ++j)
        {
            const float2 o = mul(rot, pcssDisk[j].zw) * rM;
            const float2 uv = clamp(sc.xy + mul(J, o), lo, hi);
            acc += pcssAtlas.SampleCmpLevelZero(pcssCmp, uv, sc.z + dot(o, gl) - dpm * pcssC2.y * length(o));
        }
        result = acc / max((float)np, 1.0);
        if (pcssC2.z == 2.0)
            result = saturate((rM - minM) / max(capM - minM, 1e-9)); // debug: penumbra size as darkness
    }
    return result;
}

float PcssShadow(float3 sc, float4 v1, float2 pix)
{
    float result = -1.0;
    [branch] if (pcssC0.x == PCSS_MAGIC)
    {
        // The game's cascade select, reproduced: slice = count(StartDist < view depth) - 1.
        const float4 start = gameCb[PCSS_START];
        const float4 past = start < v1.wwww ? 1.0 : 0.0;
        const int slice = clamp(int(dot(past, 1.0) - 1.0), 0, 3);
        const float4 rect = gameCb[PCSS_CLAMP + slice];
        // Pixels the game pushed out of the cascade rect (sampled as border = shadowed) keep the game's value.
        [branch] if (sc.x >= rect.x && sc.y >= rect.y && sc.x <= rect.z && sc.y <= rect.w)
        {
            result = PcssCore(sc, v1.xyz, pix, gameCb[PCSS_MTX + slice * 4 + 0], gameCb[PCSS_MTX + slice * 4 + 1],
                gameCb[PCSS_MTX + slice * 4 + 2], gameCb[PCSS_MTX + slice * 4 + 3], rect);
            if (pcssC2.z == 1.0)
                result = 1.0; // debug: every pixel PCSS handles reads fully shadowed
        }
    }
    return result;
}

// Single-cascade receivers (*_Sdw). The vertex shader picks one cascade per object and writes the homogeneous shadow
// coordinate (gVC_ShadowMapMtx x [v1.xyz, 1]); the pixel shader only knows the clamp rect, ShadowMapClamp[0], which
// the game sets for that cascade. The cascade matrix is found by running p through the four ShadowMapMtxArray
// matrices in this program's $Globals and keeping the one that lands on sc (within PCSS_SDW_TOL texels in u / v and
// PCSS_SDW_ZTOL in depth). No match (array not uploaded for these draws, or stale): -1 = the game's own 3x3, except
// Debug=2, which shades unmatched pixels fully dark so the two cases can be told apart in game.
// Static cb0 indices only: the *_Sdw programs declare cb0 immediateIndexed.
#ifndef PCSS_SDW_TOL
#define PCSS_SDW_TOL 2.0
#endif
#ifndef PCSS_SDW_ZTOL
#define PCSS_SDW_ZTOL 1e-3
#endif
float PcssShadowSdw(float3 sc, float3 p, float2 pix)
{
    float result = -1.0;
    [branch] if (pcssC0.x == PCSS_MAGIC)
    {
        const float4 rect = gameCb[PCSS_CLAMP];
        [branch] if (sc.x >= rect.x && sc.y >= rect.y && sc.x <= rect.z && sc.y <= rect.w)
        {
            uint aw, ah;
            pcssAtlas.GetDimensions(aw, ah);
            const float tol = PCSS_SDW_TOL / (float)max(aw, ah);
            float best = 1e30;
            float4 m0 = 0, m1 = 0, m2 = 0, m3 = 0;
            [unroll] for (int k = 0; k < 4; ++k)
            {
                const float4 c0 = gameCb[PCSS_MTX + k * 4 + 0];
                const float4 c1 = gameCb[PCSS_MTX + k * 4 + 1];
                const float4 c2 = gameCb[PCSS_MTX + k * 4 + 2];
                const float4 c3 = gameCb[PCSS_MTX + k * 4 + 3];
                const float4 q = float4(p, 1.0);
                const float w = dot(q, c3);
                const float3 h = float3(dot(q, c0), dot(q, c1), dot(q, c2)) / (abs(w) > 1e-9 ? w : 1e-9);
                const float e = max(abs(h.x - sc.x), abs(h.y - sc.y));
                const bool ok = w > 1e-9 && e <= tol && abs(h.z - sc.z) <= PCSS_SDW_ZTOL && e < best;
                best = ok ? e : best;
                m0 = ok ? c0 : m0;
                m1 = ok ? c1 : m1;
                m2 = ok ? c2 : m2;
                m3 = ok ? c3 : m3;
            }
            [branch] if (best <= tol)
            {
                result = PcssCore(sc, p, pix, m0, m1, m2, m3, rect);
                if (pcssC2.z == 1.0)
                    result = 1.0; // debug: every pixel PCSS handles reads fully shadowed
            }
            else if (pcssC2.z == 2.0)
                result = 1.0; // debug: a patched single-cascade pixel whose cascade matrix was not found
        }
    }
    return result;
}

struct PcssIn
{
    float4 pos : SV_Position;
    float4 v1 : TEXCOORD0;
    float3 sc : TEXCOORD1;
};

float PcssSnippet(PcssIn i) : SV_Target
{
    return PcssShadow(i.sc, i.v1, i.pos.xy);
}

struct PcssInSdw
{
    float4 pos : SV_Position;
    float3 p : TEXCOORD0;
    float3 sc : TEXCOORD1;
};

float PcssSnippetSdw(PcssInSdw i) : SV_Target
{
    return PcssShadowSdw(i.sc, i.p, i.pos.xy);
}
