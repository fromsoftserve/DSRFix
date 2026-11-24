// Substitute for FRPG_Fil_Dof (DXBC c775431343d23349322bb6021dcb455a), the DoF composite. Bound only when a
// [Dof] slider is off its neutral value or Autofocus=1 (src/dof.cpp); otherwise the game's program runs.
//
// Vanilla (asm, ps_5_0): far rate from the full-res depth t5 and c8 / c9, plus a radial screen-edge term c7 / c12;
// blurW = max(far, near rate in t4.w); w = saturate(blurW * c66 + c67); w.yzw -= w.xyz;
// out = t0 * w.x + t1 * w.y + t2 * w.z + t3 * w.w  (t0 sharp scene, t1..t3 the blur levels).
// Here: the same, with the DofBank far band replaced by DofFarBand (dof_common.hlsl) and blurW clamped to MaxBlur.
#include "dof_common.hlsl"

cbuffer Globals : register(b0)
{
    float4 c[68];
};

Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
Texture2D t4 : register(t4);
Texture2D t5 : register(t5);
SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
SamplerState s5 : register(s5);

float4 main(float4 pos : SV_Position, float4 uv0 : TEXCOORD0, float4 uv1 : TEXCOORD1) : SV_Target
{
    float2 uv = uv0.xy;
    float d = t5.Sample(s5, uv).x;
    float zr = c[8].x / (d * (c[8].x - c[8].y) + c[8].y);
    float fb = c[9].x, fe = c[9].y, fm = c[9].z;
    DofFarBand(fb, fe, fm);
    float2 be = float2(fb, fe) / c[8].y;
    float far = saturate((zr - be.x) / (be.y - be.x));
    far = saturate(far * fm);
    float2 e = (uv - 0.5) * c[12].xy;
    float edge = saturate((sqrt(dot(e, e)) - c[7].x) * c[7].y);
    far = edge * c[7].z + far;
    float near = t4.Sample(s4, uv).w;
    float r = min(max(near, far), gMaxBlur);
    float4 w = saturate(r * c[66] + c[67]);
    w.yzw = w.yzw - w.xyz;
    float4 o = t1.Sample(s1, uv) * w.y;
    o = t0.Sample(s0, uv) * w.x + o;
    o = t2.Sample(s2, uv) * w.z + o;
    o = t3.Sample(s3, uv) * w.w + o;
    return o;
}
