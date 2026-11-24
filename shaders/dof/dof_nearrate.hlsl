// Substitute for FRPG_Fil_Dof_NearRate (DXBC 97290615b823bfb31b1a7f1047b46e82): near CoC into alpha.
// Vanilla: o.w = saturate((zr - c10.x / c8.y) / (c10.y / c8.y - c10.x / c8.y)) * c10.z, o.xyz = 0 (no final saturate).
// Here: the same with DofNearBand (dof_common.hlsl). Bound under the same conditions as dof_composite.hlsl.
#include "dof_common.hlsl"

cbuffer Globals : register(b0)
{
    float4 c[11];
};

Texture2D t1 : register(t1);
SamplerState s1 : register(s1);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float d = t1.Sample(s1, uv).x;
    float zr = c[8].x / (d * (c[8].x - c[8].y) + c[8].y);
    float nb = c[10].x, ne = c[10].y, nm = c[10].z;
    DofNearBand(nb, ne, nm);
    float2 be = float2(nb, ne) / c[8].y;
    float r = saturate((zr - be.x) / (be.y - be.x));
    return float4(0.0, 0.0, 0.0, r * nm);
}
