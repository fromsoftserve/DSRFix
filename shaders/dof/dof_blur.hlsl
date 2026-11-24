// Substitutes for the DoF blur passes, [Dof] Mode=1 ("PTDE-matched") and/or Radius != 1 (src/dof.cpp).
//   BLUR_KIND 0: FRPG_Fil_Dof_Unfocus3x3          (DXBC 90d19ebf1b8cab6027fda56dbcf114de)
//   BLUR_KIND 1: FRPG_Fil_Dof_BlurUpSample        (DXBC e8247e1f64459e12b751f222d3509f5d)
//   BLUR_KIND 2: FRPG_Fil_Dof_UnfocusNearRate3x3  (DXBC 011632c9e25a0a8dbc2b8b21e7643293)
// The PS bytecode is the same program in PTDE (SM3) and DSR (SM5). The game's VS places 4 taps around the centre
// (TEXCOORD2) at fixed offsets in texels of gVC_ScreenSize (Unfocus: (1, 0.28) rotated by 90 deg steps; BlurUpSample:
// (+-0.5, +-0.5)). Kinds 0 / 1 blend the taps with weight W unless a tap's alpha (CoC) is below the centre's, the
// centre takes the rest; kind 2 is a max-dilation of the near CoC (alpha), rgb = 1.
//
// Because the offsets are texels, the kernel shrinks on screen as the DoF buffers grow with the resolution: PTDE's
// buffers are fixed (512x360 / 256x180 for its 1024x720 scene), DSR's follow the render resolution. The widened
// path makes every tap stand for one PTDE texel: tap offsets x gBlurScale (scene / RefWidth x RefHeight, x Radius),
// and each tap is the mean (kind 2: max) of the source over a gBlurScale-wide box, so the spread taps leave no gaps.
// gBlurWiden = 0 runs the vanilla maths unchanged (offline bit-exact check in tools/dof_test).
#include "dof_common.hlsl"

#ifndef BLUR_KIND
#define BLUR_KIND 0
#endif

Texture2D t0 : register(t0);
SamplerState s0 : register(s0);

#if BLUR_KIND == 0
static const float kW = 0.212120995; // 0x3e593621, as shipped
#else
static const float kW = 0.25;
#endif

static const int kMaxBox = 4;

float4 BoxMean(float2 p, float2 boxUv, int m)
{
    float4 acc = 0.0;
    [loop] for (int j = 0; j < m; ++j)
        [loop] for (int i = 0; i < m; ++i)
        {
            float2 o = (float2(i, j) + 0.5) / m - 0.5;
            acc += t0.SampleLevel(s0, p + o * boxUv, 0.0);
        }
    return acc / (m * m);
}

float BoxMaxAlpha(float2 p, float2 boxUv, int m)
{
    float r = 0.0;
    [loop] for (int j = 0; j < m; ++j)
        [loop] for (int i = 0; i < m; ++i)
        {
            float2 o = (float2(i, j) + 0.5) / m - 0.5;
            r = max(r, t0.SampleLevel(s0, p + o * boxUv, 0.0).w);
        }
    return r;
}

float4 main(float4 pos : SV_Position, float4 a : TEXCOORD0, float4 b : TEXCOORD1, float2 cuv : TEXCOORD2) : SV_Target
{
    [branch] if (gBlurWiden < 0.5)
    {
#if BLUR_KIND == 2
        float4 r;
        r.x = t0.Sample(s0, a.xy).w;
        r.y = t0.Sample(s0, a.zw).w;
        r.z = t0.Sample(s0, b.xy).w;
        r.w = t0.Sample(s0, b.zw).w;
        r.xy = max(r.zw, r.xy);
        r.x = max(r.y, r.x);
        float centre = t0.Sample(s0, cuv).w;
        return float4(1.0, 1.0, 1.0, max(r.x, centre));
#else
        float4 s0c = t0.Sample(s0, a.xy);
        float4 s1c = t0.Sample(s0, a.zw);
        float4 s2c = t0.Sample(s0, b.xy);
        float4 s3c = t0.Sample(s0, b.zw);
        float4 sc = t0.Sample(s0, cuv);
        float4 w = float4(s0c.w, s1c.w, s2c.w, s3c.w) < sc.w ? 0.0 : kW;
        float4 o = s0c * w.x;
        float cw = 1.0 - dot(w, 1.0);
        o = sc * cw + o;
        o = s1c * w.y + o;
        o = s2c * w.z + o;
        o = s3c * w.w + o;
        return o;
#endif
    }

    float tw, th;
    t0.GetDimensions(tw, th);
    float2 k = max(gBlurScale, 0.0);
    float2 boxUv = k / float2(tw, th);                    // one PTDE texel, in uv
    int m = clamp((int)ceil(max(k.x, k.y) * 0.5), 1, kMaxBox);
    float2 p0 = cuv + (a.xy - cuv) * k;
    float2 p1 = cuv + (a.zw - cuv) * k;
    float2 p2 = cuv + (b.xy - cuv) * k;
    float2 p3 = cuv + (b.zw - cuv) * k;
#if BLUR_KIND == 2
    float r = BoxMaxAlpha(cuv, boxUv, m);
    r = max(r, BoxMaxAlpha(p0, boxUv, m));
    r = max(r, BoxMaxAlpha(p1, boxUv, m));
    r = max(r, BoxMaxAlpha(p2, boxUv, m));
    r = max(r, BoxMaxAlpha(p3, boxUv, m));
    return float4(1.0, 1.0, 1.0, r);
#else
    float4 sc = BoxMean(cuv, boxUv, m);
    float4 q0 = BoxMean(p0, boxUv, m);
    float4 q1 = BoxMean(p1, boxUv, m);
    float4 q2 = BoxMean(p2, boxUv, m);
    float4 q3 = BoxMean(p3, boxUv, m);
    float4 w = float4(q0.w, q1.w, q2.w, q3.w) < sc.w ? 0.0 : kW;
    float cw = 1.0 - dot(w, 1.0);
    return sc * cw + q0 * w.x + q1 * w.y + q2 * w.z + q3 * w.w;
#endif
}
