// Replacement for FRPG_Fil_ResolveTAA (docs/taa-contract.md, route A): same VS and input signature, the game's
// t0..t4 / s1..s4 / b0, plus our history t5 (RGBA16F) through s0 and TaaParams b1. Outputs: o0 = game target,
// o1 = vanilla o1 byte for byte (the vanilla velocity block of taa_game.hlsli, unchanged), o2 = our history
// (.a = thin-feature lock lifetime). Measured against vanilla in tools/taa_harness; write-up in
// "dsrr shader mod/taa-resolve-findings.md"; host notes in docs/taa-resolve-integration.md.
//
// Techniques and their sources (read from the published code / papers, not recalled):
//   * Reinhard-space working colour c / (1 + luma) as the shipped resolve, then YCoCg
//     (Karis, "High Quality Temporal Supersampling", SIGGRAPH 2014; Playdead "temporal", MIT)
//   * variance box mean +- gamma * sigma intersected with the shipped "rounded" 3x3 min/max; box widened when
//     still, tightened with motion (Salvi, "An Excursion in Temporal Supersampling", GDC 2016; FSR2
//     RectifyHistory box scale by velocity, FidelityFX-FSR2 ffx_fsr2_accumulate.h, MIT); clip toward the box
//     centre (Playdead clip_aabb fast path)
//   * 5-tap bilinear Catmull-Rom history (Jimenez, "Filmic SMAA", SIGGRAPH 2016), blended with a single
//     bilinear tap by HistorySharpness
//   * jitter-aware current frame: where history is rejected, the colour is unjittered (one bilinear tap at
//     uv + Jitter) and deringed to the 3x3 range (spatial fallback; FSR2 ComputeUpsampledColorAndWeight does this
//     with Lanczos2, measured equal here and 0.07 ms dearer); the per-frame weight is scaled by the centre sample's
//     proximity to the pixel centre (jitter-weighted accumulation, after FSR2's per-frame Lanczos weight)
//   * depth disocclusion from the previous o1 (t4.y = previous signed linear depth; farthest of a 2x2 gather):
//     the surface we reproject was hidden last frame -> reject (new; t4 = previous o1 per the contract)
//   * vanilla forced-current rule (previous pixel moving, current 3x3 not) kept
//   * thin-feature lock (after FSR2 ComputeThinFeatureConfidence, ffx_fsr2_lock.h, cheaper ridge test; lifetime and kill
//     rules after UpdateLockStatus, ffx_fsr2_postprocess_lock_status.h), lifetime kept in history alpha; a locked
//     history skips the variance clip but is still clamped to the rounded 3x3 min/max (no stale-ember trails)
//   * velocity-adaptive, frame-rate-independent current weight 1 - (1 - a)^(dt * 60)
//   * reactive heuristic for pixels without motion vectors (particles): weight raised with the clip distance
//   * anti-flicker: Karis luma weighting of the blend in Reinhard space
#include "taa_game.hlsli"

SamplerState sLinear : register(s0);
Texture2D<float4> tHistory : register(t5);

cbuffer TaaParams : register(b1)
{
    float4 Size;              // W, H, 1/W, 1/H of the target
    float4 Jitter;            // xy = this frame's jitter in px as rendered (+x right, +y down); zw = previous
    float4 ObjMotionJitterUv; // xy = added to t3 object vectors after the (x, -y) flip; zw = 0
    float4 Params0;           // x = CurrentWeightMin, y = CurrentWeightMax, z = ClipGamma, w = HistorySharpness
    float4 Params1;           // x = Reset, y = AntiFlicker, z = t4IsPrevO1, w = Debug
    float4 Params2;           // x = frame index, y = JitterPhases, zw = 0
    // appended by the resolve lane (docs/taa-resolve-integration.md); all 0 = built-in defaults
    float4 Params3;           // x = VelRefPx, y = LockStrength, z = Reactive, w = JitterWeight
    float4 Params4;           // x = SpatialFallback, y = 0 (reserved), z = ClipGammaMotion (x ClipGamma), w = DisoccTol
    float4 Params5;           // x = LockFrames, y = LockMaxVelPx, z = FrameScale (dt * 60), w = 0
};

// appended fields: a host that writes zeros gets these defaults (tuned in tools/taa_harness)
float Def(float v, float d) { return v > 0.0 ? v : d; }
#define VelRefPx        Def(Params3.x, 8.0)
#define LockStrength    (Params3.y < 0.0 ? 0.0 : Def(Params3.y, 1.0))
#define ReactiveK       (Params3.z < 0.0 ? 0.0 : Def(Params3.z, 0.5))
#define JitterWeight    (Params3.w < 0.0 ? 0.0 : Def(Params3.w, 0.5))
#define SpatialFallback (Params4.x < 0.0 ? 0.0 : Def(Params4.x, 1.0))
#define GammaMotionK    Def(Params4.z, 0.75)
#define DisoccTol       (Params4.w < 0.0 ? 0.0 : Def(Params4.w, 0.1))
#define LockFrames      Def(Params5.x, 12.0)
#define LockMaxVelPx    Def(Params5.y, 1.5)
#define FrameScale      Def(Params5.z, 1.0)

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

float3 ToT(float3 c)
{
    c = min(c, 65504.0); // R11G11B10 inf
    c *= rcp(dot(c, kLuma) + 1.0);
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 FromT(float3 t)
{
    float3 c = max(float3(t.x + t.y - t.z, t.x + t.z, t.x - t.y - t.z), 0.0);
    float l = min(dot(c, kLuma), 0.9999);
    return min(c / (1.0 - l), 65504.0);
}

// Jimenez 5-tap Catmull-Rom through the bilinear sampler (corner taps dropped, weights renormalised).
// HistorySharpness scales the outer (negative) lobes: 1 = Catmull-Rom, 0 = the single centre-pair tap
// (a soft cubic-weighted bilinear). .a = the centre tap's alpha (lock lifetime).
float4 SampleHistory(float2 uv)
{
    float2 sp = uv * Size.xy;
    float2 tc1 = floor(sp - 0.5) + 0.5;
    float2 f = sp - tc1;
    float k = saturate(Params0.w);
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)) * k;
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f) * k;
    float2 w12 = w1 + w2;
    float2 tc0 = (tc1 - 1.0) * Size.zw;
    float2 tc3 = (tc1 + 2.0) * Size.zw;
    float2 tc12 = (tc1 + w2 / w12) * Size.zw;
    float4 c = tHistory.SampleLevel(sLinear, tc12, 0.0);
    float3 s = c.rgb * (w12.x * w12.y);
    float wsum = w12.x * w12.y;
    [branch] if (k > 0.0)
    {
        s += tHistory.SampleLevel(sLinear, float2(tc12.x, tc0.y), 0.0).rgb * (w12.x * w0.y);
        s += tHistory.SampleLevel(sLinear, float2(tc0.x, tc12.y), 0.0).rgb * (w0.x * w12.y);
        s += tHistory.SampleLevel(sLinear, float2(tc3.x, tc12.y), 0.0).rgb * (w3.x * w12.y);
        s += tHistory.SampleLevel(sLinear, float2(tc12.x, tc3.y), 0.0).rgb * (w12.x * w3.y);
        wsum += w12.x * w0.y + w0.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    }
    return float4(max(s / wsum, 0.0), c.a);
}

float3 ClipTowardCentre(float3 h, float3 centre, float3 extent)
{
    float3 v = h - centre;
    float3 a = abs(v / max(extent, 1e-5));
    float m = max(a.x, max(a.y, a.z));
    return m > 1.0 ? centre + v / m : h;
}

struct PSOut
{
    float4 colour : SV_Target0;
    float2 o1 : SV_Target1;
    float4 history : SV_Target2;
};

PSOut main(float4 pos : SV_Position, float2 uv : TEXCOORD0)
{
    VanillaVel v = VanillaVelocity(uv);
    int2 p = int2(uv * DL_FREG_012.xy);

    // 3x3: moments, rounded min/max, Reinhard luma for the ridge test
    float lum[9];
    float3 cC = 0.0, m1 = 0.0, m2 = 0.0;
    float3 crossMin = 1e5, crossMax = -1e5, fullMin = 1e5, fullMax = -1e5;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        int2 o = int2(i % 3 - 1, i / 3 - 1);
        float3 t = ToT(gSMP_0.Load(int3(p + o, 0)).xyz);
        if (i == 4)
            cC = t;
        lum[i] = t.x;
        m1 += t;
        m2 += t * t;
        fullMin = min(fullMin, t);
        fullMax = max(fullMax, t);
        if (o.x == 0 || o.y == 0)
        {
            crossMin = min(crossMin, t);
            crossMax = max(crossMax, t);
        }
    }
    m1 *= (1.0 / 9.0);
    float3 sigma = sqrt(max(m2 * (1.0 / 9.0) - m1 * m1, 0.0));
    float3 boxMin = 0.5 * (crossMin + fullMin);
    float3 boxMax = 0.5 * (crossMax + fullMax);

    // vanilla motion flags (forced-current rule): 3x3 of t3.x < 1 from four gathers at the pixel corners
    // (gather order x = (-,+), y = (+,+), z = (+,-), w = (-,-) around the corner)
    float2 tx = Size.zw;
    bool4 gNW = gSMP_3.GatherRed(sLinear, uv + float2(-0.5, -0.5) * tx) < 1.0; // texels (-1,-1)..(0,0)
    bool4 gNE = gSMP_3.GatherRed(sLinear, uv + float2(0.5, -0.5) * tx) < 1.0;  // (0,-1)..(1,0)
    bool4 gSW = gSMP_3.GatherRed(sLinear, uv + float2(-0.5, 0.5) * tx) < 1.0;  // (-1,0)..(0,1)
    bool4 gSE = gSMP_3.GatherRed(sLinear, uv + float2(0.5, 0.5) * tx) < 1.0;   // (0,0)..(1,1)
    bool fC = gNW.y;
    bool4 fX = bool4(gNW.z, gSE.x, gNW.x, gSE.z);   // N, S, W, E
    bool4 fD = bool4(gNW.w, gNE.z, gSW.x, gSE.y);   // NW, NE, SW, SE
    bool uniformFlags = !(any(fX != fC) || any(fD != fC));
    bool anyObject = fC || any(fX) || any(fD);

    // our velocity: vanilla's, minus the jitter baked into object vectors
    bool objVel = v.object;
    float2 vel = objVel ? v.vel + ObjMotionJitterUv.xy : v.vel;
    float2 histUv = uv - vel;
    float velPx = length(vel * Size.xy);
    float motionT = saturate(velPx / VelRefPx);
    bool offscreen = any(histUv < 0.0) || any(histUv > 1.0);

    // previous o1 at the history uv: .y < 0 = was moving (vanilla rule), |.y| = previous linear depth
    bool t4ok = Params1.z > 0.5;
    float4 prevZ = gSMP_4.GatherGreen(sLinear, histUv);
    // vanilla point-samples t4 at the history uv: the nearest texel of the gather
    float2 fh = frac(histUv * Size.xy - 0.5);
    float2 rowPick = fh.y >= 0.5 ? prevZ.xy : prevZ.wz; // gather .xy = lower row, .wz = upper row
    bool wasMoving = (fh.x >= 0.5 ? rowPick.y : rowPick.x) < 0.0;
    bool forced = !fC && wasMoving && uniformFlags;
    // expected previous depth of this point: w of the previous clip position (camera path), else current
    float expectZ = v.linZ;
    if (!objVel)
    {
        float4 clip = float4((v.closestUv * 2.0 - 1.0) * float2(1.0, -1.0), v.closestZ, 1.0);
        float4 q = float4(dot(clip, DL_FREG_058[0]), dot(clip, DL_FREG_058[1]), dot(clip, DL_FREG_058[2]),
                          dot(clip, DL_FREG_058[3]));
        expectZ = dot(float4(q.xyz / q.w + DL_FREG_078.xyz, 1.0), DL_FREG_074[3]);
    }
    float farPrev = max(max(abs(prevZ.x), abs(prevZ.y)), max(abs(prevZ.z), abs(prevZ.w)));
    bool disoccluded = t4ok && DisoccTol > 0.0 && farPrev < expectZ * (1.0 - DisoccTol) && !offscreen;
    bool rejected = offscreen || (t4ok && forced) || Params1.x > 0.5;
    float rejectT = rejected || disoccluded ? 1.0 : 0.0;

    float4 hs = SampleHistory(histUv);
    float3 h = ToT(hs.rgb);

    // rectification
    float gamma = Params0.z * lerp(1.0, GammaMotionK, motionT);
    float3 vMin = max(boxMin, m1 - gamma * sigma);
    float3 vMax = min(boxMax, m1 + gamma * sigma);
    float3 centre = clamp(m1, vMin, vMax);
    float3 hClip = ClipTowardCentre(h, centre, 0.5 * (vMax - vMin) + 1e-5);

    // thin-feature lock. FSR2's ridge test (ComputeThinFeatureConfidence, 8 ratio tests + 2x2 masks) cost
    // 0.08 ms at 1440p; this one keeps its intent at a fraction: the centre is a > 5 % luma extremum along one
    // of the four lines through it (1 px lines and dots).
    float nucleus = lum[4];
    float4 da = nucleus - float4(lum[1], lum[3], lum[0], lum[2]);
    float4 db = nucleus - float4(lum[7], lum[5], lum[8], lum[6]);
    bool ridge = any(da * db > 0.0 && min(abs(da), abs(db)) > 0.05 * max(nucleus, 1e-3));
    float lumaDiff = 1.0 - min(m1.x, h.x) * rcp(max(max(m1.x, h.x), 1e-6));
    bool killLock = rejectT > 0.0 || velPx > LockMaxVelPx || lumaDiff > 0.2 || anyObject;
    float life = killLock ? 0.0 : max(saturate(hs.a) - FrameScale / LockFrames, 0.0);
    float lock = (ridge && velPx <= LockMaxVelPx && rejectT == 0.0) ? 1.0 : life;
    float3 hClipPre = hClip;
    // a lock only skips the variance clip: the history stays inside this frame's rounded 3x3 min/max (the vanilla
    // box). A locked thin feature is in the current 3x3, so it survives; a stale ember (small bright sprite without
    // motion vectors that has moved on, over a detailed background where the ridge test fires on texture) does not.
    // (In-game report 2026-11-23: unclipped locked history left ember trails; harness scenes embers / embers-pan.)
    hClip = lerp(hClip, clamp(h, boxMin, boxMax), LockStrength * saturate(lock * 2.0));

    // current weight: velocity adaptive, jitter weighted, reactive, frame-rate independent
    float alpha = lerp(Params0.x, Params0.y, motionT);
    float jw = exp(-2.0 * dot(Jitter.xy, Jitter.xy)) * 1.43; // E[exp(-2 r^2)] over the [-.5,.5]^2 jitter ~ 0.70
    alpha *= lerp(1.0, jw, JitterWeight);
    float clipDist = length((h - hClipPre) / (sigma + 0.02)); // before the lock, so a lock cannot hide a stale sample
    float reactive = fC ? 0.0 : saturate(ReactiveK * (clipDist - 1.0) * 0.25);
    alpha = max(alpha, reactive);
    alpha = 1.0 - pow(saturate(1.0 - alpha), FrameScale);
    alpha = max(alpha, rejectT);

    // spatial fallback where history is rejected: unjitter with one bilinear tap of t0 at the pixel centre's
    // position in this frame's samples (uv + Jitter), deringed to the 3x3 range. A Lanczos2 / Gaussian 3x3 was
    // measured: same quality in the harness, 0.07 ms more at 1440p.
    float3 rec = clamp(ToT(gSMP_0.SampleLevel(sLinear, uv + Jitter.xy * Size.zw, 0.0).xyz), fullMin, fullMax);
    float3 cur = lerp(cC, rec, rejectT * SpatialFallback);
    // Karis anti-flicker: weight each side by 1 / (1 + luma) (Reinhard luma in [0, 1))
    float wc = alpha * lerp(1.0, 1.0 / (1.0 + cur.x), Params1.y);
    float wh = (1.0 - alpha) * lerp(1.0, 1.0 / (1.0 + hClip.x), Params1.y);
    float3 r = (cur * wc + hClip * wh) / (wc + wh);

    PSOut o;
    o.colour = float4(FromT(r), 1.0);
    o.history = float4(o.colour.rgb, lock);
    if (Params1.w > 0.5)
        o.colour.rgb = Params1.w < 1.5 ? float3(saturate(velPx / 16.0), lock, 0.0)
                     : Params1.w < 2.5 ? alpha.xxx : float3(rejected, disoccluded, reactive);
    o.o1 = VanillaO1(v, fC);
    return o;
}
