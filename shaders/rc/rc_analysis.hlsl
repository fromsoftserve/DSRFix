// Flicker-cause analysis (docs/rc-merge.md "Flicker-cause analysis", [RCMerge] Analysis, debug view 10).
//
// Runs at frame N+1's TAA point, after this frame's pack and fill, before WriteComposite overwrites the composite cb.
// For every eligible pixel (scene depth, inside the RC range, not dynamic) it repeats the history lookup frame N+1's
// lit shaders made (rc_composite.py fetch block with the fill: cb12 snapshot = AnPred / AnC5 / AnC0 / AnC7, frame N's
// history and fill level 0 copied before this frame overwrote them) twice: with the eye step the composite assumed
// (what the lit shaders really did) and with the true step (AnExact, what an exact next-frame eye would do).
//
// Attribution is counterfactual: each lookup's value (history texel or fill cell) is compared with this frame's fresh
// pack value at the pixel (what a same-frame RC would use); it "jumps" if the relative luminance change
// |L0 - L1| / max(L0, L1, floor) or |dV| exceeds AnJump.y. A vanilla outcome (no history, no fill) is counted apart.
// jumps(assumed) - jumps(exact) is what the exact eye would remove; the jumps left with the exact step are split by
// the exact lookup's outcome:
//   0 matched      history matched: the value itself changed (new probes, LOD shifts, view-dependent tracing)
//   1 off screen   the lookup left last frame's screen (newly visible: fill or vanilla) -> same-frame RC
//   2 disoccluded  on screen, no match (hidden last frame: fill or vanilla) -> same-frame RC
//
// Counters (uint, per frame, cleared by the DLL): [0] eligible, then per category c at 1 + 9c:
//   count, vanilla (assumed), vanilla (exact), compared (assumed), compared (exact), jumps (assumed), jumps (exact),
//   sum(rel * 255) (assumed), sum(rel * 255) (exact).
// Class texture (R8_UINT): 0 = not eligible, else 1 + category, +4 jumped (assumed), +8 jumped (exact),
//   +16 vanilla (assumed), +32 vanilla (exact).
//
// PSAnalysisView: debug view 10 over the TAA input (alpha blended, colours at the 0.25 scale of the merge views so
// the post chain keeps them apart): red = jump or vanilla only because of the eye step, green / blue / yellow = still
// jumps (or vanilla) with the exact step on a matched / off-screen / disoccluded pixel. Unremarkable pixels stay clear.
#include "rc_gather.hlsl"

static const uint AnCategories = 3u;
static const uint AnStride = 9u;
static const uint AnCounterCount = 1u + AnCategories * AnStride;

cbuffer RcAnalysis : register(b3)
{
    row_major float4x4 AnPred;  // cb12 c1..c4 the lit draws used: camera-relative world (this frame) -> last frame's clip
    row_major float4x4 AnExact; // the same with the true eye step
    float4 AnC5;                // cb12 c5 (NDC -> pixel, last frame's jitter included)
    float4 AnC0;                // x depth tolerance, y fill weight (cb12 c7.x, 0 = no fill), z 1 / fill cell, w RC range (cb12 c6.w)
    float4 AnC7;                // xy last fill cell, zw this frame's jitter (pixels, x right / y down)
    float4 AnJump;              // x luminance floor for the relative change, y jump threshold
};

#if defined(RC_PASS_ANALYZE)
Texture2D<float> RcDepth : register(t0);
Texture2D<float2> RcMotion : register(t2);
Texture2D<float4> AnPrevA : register(t24);
Texture2D<float> AnPrevB : register(t25);
Texture2D<float4> AnPrevFill : register(t26);
Texture2D<float4> AnCurA : register(t27);
Texture2D<float> AnCurB : register(t28);
RWByteAddressBuffer AnCounters : register(u0);
RWTexture2D<uint> AnClass : register(u1);

groupshared uint gsCount[AnCounterCount];

struct AnLookup
{
    bool inside;  // truncated index inside last frame's screen
    uint outcome; // 0 history match, 1 fill, 2 vanilla
    float3 e;
    float v;
};

AnLookup anLookup(float3 pos, float4x4 m)
{
    AnLookup r;
    float4 c = mul(float4(pos, 1.0), m);
    float2 px = c.xy / c.w * AnC5.xy + AnC5.zw;
    int2 ip = int2(px); // ftoi: truncation toward zero, as the lit shader
    r.inside = c.w > 0.0 && all(ip >= 0) && all(ip < int2(RcScreen.xy));
    float4 s = r.inside ? AnPrevA.Load(int3(ip, 0)) : 0.0; // out-of-range Load reads 0
    float sv = r.inside ? AnPrevB.Load(int3(ip, 0)) : 0.0;
    float diff = s.a - c.w, tol = c.w * AnC0.x;
    r.e = 0.0;
    r.v = 1.0;
    r.outcome = 2u;
    if (abs(diff) < tol)
    {
        r.outcome = 0u;
        r.e = s.rgb;
        r.v = sv;
    }
    else if (diff < -tol && c.w < AnC0.w)
    {
        int2 cell = int2(clamp(px * AnC0.z, 0.0, AnC7.xy));
        float4 f = AnPrevFill.Load(int3(cell, 0));
        if (f.a >= 0.0 && AnC0.y > 0.0)
        {
            r.outcome = 1u;
            r.e = f.rgb;
            r.v = f.a;
        }
    }
    return r;
}

float anLum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Counts one lookup (o = 0 assumed, 1 exact) against the fresh value; returns the class bits.
uint anCount(AnLookup l, uint base, uint o, bool curValid, float l1, float v1)
{
    uint bits = 0u;
    if (l.outcome == 2u)
    {
        InterlockedAdd(gsCount[base + 1u + o], 1u);
        bits = 16u << o;
    }
    else if (curValid)
    {
        float l0 = anLum(l.e);
        float rel = saturate(abs(l0 - l1) / max(max(l0, l1), AnJump.x));
        float dv = saturate(abs(l.v - v1));
        InterlockedAdd(gsCount[base + 3u + o], 1u);
        InterlockedAdd(gsCount[base + 7u + o], uint(rel * 255.0 + 0.5));
        if (rel > AnJump.y || dv > AnJump.y)
        {
            InterlockedAdd(gsCount[base + 5u + o], 1u);
            bits = 4u << o;
        }
    }
    return bits;
}

[numthreads(8, 8, 1)]
void CSAnalyze(uint2 p : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    if (gi < AnCounterCount)
        gsCount[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint cls = 0u;
    if (all(p < RcScreen.xy))
    {
        float d = RcDepth.Load(int3(p, 0));
        float z = d < 1.0 ? rcViewZ(d, RcProj.z, RcProj.w) : 0.0;
        bool dynamic = (RcFrameInfo.z & RcFlagObjectMotion) != 0u && rcDynamicMotion(p, d, RcMotion.Load(int3(p, 0)));
        if (z > 0.0 && z <= RcParams.x && !dynamic)
        {
            // this frame's surface, with this frame's jitter removed (the image was drawn shifted by +jitter)
            float2 uv = (float2(p) + 0.5 - AnC7.zw) / float2(RcScreen.xy);
            float4 w4 = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), RcClipToWorld);
            float3 pos = w4.xyz / w4.w;
            AnLookup pred = anLookup(pos, AnPred);
            AnLookup exact = anLookup(pos, AnExact);
            uint cat = !exact.inside ? 1u : exact.outcome == 0u ? 0u : 2u;
            uint base = 1u + cat * AnStride;
            InterlockedAdd(gsCount[0], 1u);
            InterlockedAdd(gsCount[base], 1u);
            float4 cur = AnCurA.Load(int3(p, 0));
            bool curValid = cur.a > 0.0 && cur.a < RcHistDepthDynamic;
            float l1 = anLum(cur.rgb), v1 = AnCurB.Load(int3(p, 0));
            cls = 1u + cat;
            cls |= anCount(pred, base, 0u, curValid, l1, v1);
            cls |= anCount(exact, base, 1u, curValid, l1, v1);
        }
        AnClass[p] = cls;
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi < AnCounterCount && gsCount[gi] != 0u)
        AnCounters.InterlockedAdd(4u * gi, gsCount[gi]);
}

#elif defined(RC_PASS_ANALYSIS_VIEW)
Texture2D<uint> AnClassRO : register(t0);

void VSAnalysisView(uint id : SV_VertexID, out float4 pos : SV_Position)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 PSAnalysisView(float4 pos : SV_Position) : SV_Target
{
    uint c = AnClassRO.Load(int3(int2(pos.xy), 0));
    if (c == 0u)
        discard;
    bool badPred = (c & (4u | 16u)) != 0u, badExact = (c & (8u | 32u)) != 0u;
    if (!badPred && !badExact)
        discard;
    if (!badExact)
        return float4(0.25, 0.02, 0.02, 0.9); // the eye step alone
    uint cat = (c & 3u) - 1u;
    static const float3 colours[3] = { float3(0.02, 0.25, 0.02), float3(0.02, 0.06, 0.25), float3(0.25, 0.22, 0.0) };
    return float4(colours[min(cat, 2u)], 0.9);
}
#endif
