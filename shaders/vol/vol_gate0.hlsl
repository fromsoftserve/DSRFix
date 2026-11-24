// vol_gate0.hlsl: GATE-0 sun-shadow debug view (docs/vol-contract.md 4.4, docs/vol-fog.md section 10).
// Reconstructs the receiver-space position from depth with the TAA camera (not the capture's view-clip, which
// can be a mirrored camera) and runs the game's cascaded lookup with the captured matrices.
// Modes (Mode.x): 1 red tint where shadowed (multiply blend), 2 visibility rate (opaque), 3 cascades (multiply).
#include "vol_common.hlsl"
#include "vol_cb.hlsl"

Texture2D<float> Depth : register(t0);
Texture2D<float> Atlas : register(t1);
SamplerComparisonState Cmp : register(s0);

float4 VS(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 PS(float4 pos : SV_Position) : SV_Target
{
    const int mode = (int)Mode.x;
    const float d = Depth.Load(int3(pos.xy, 0));
    const float2 ndc = pos.xy * Screen.zw * float2(2, -2) + float2(-1, 1);
    const float4 h = VolReconstruct(ndc, d);
    if (d >= 1.0 || !(h.w > 0.0))
        return mode == 2 ? float4(0.2, 0.2, 0.6, 1) : float4(1, 1, 1, 1);
    const float3 p = h.xyz / h.w;
    const float viewZ = dot(ViewRow.xyz, p) + ViewRow.w;
    const int c0 = VolCascade(viewZ, Splits);
    if (c0 < 0)
        return mode == 2 ? float4(1, 0, 1, 1) : float4(1, 0.3, 1, 1);
    // Selected cascade, else the next coarser one covering the point; the rect is inset by 2.5 texels so the
    // 3x3 offset taps (+ the 2x2 PCF footprint) stay inside the quadrant.
    const float inset = 2.5 * ShadowFade.w;
    int slice = -1;
    float4 q = float4(0, 0, 0, 0);
    [loop] for (int c = c0; c < 4 && slice < 0; ++c)
    {
        q = VolShadowCoordInset(p, Mtx[c * 4 + 0], Mtx[c * 4 + 1], Mtx[c * 4 + 2], Mtx[c * 4 + 3], Clamp[c], inset);
        if (q.w > 0.5)
            slice = c;
    }
    if (slice < 0)  // outside every cascade: the game reads it as shadowed (border); we call it uncovered
        return mode == 1 ? float4(1, 1, 1, 1) : mode == 2 ? float4(0.6, 0.8, 1.0, 1) : float4(0.2, 0.55, 0.6, 1);
    float s = 0;
    [unroll] for (int j = -1; j <= 1; ++j)
        [unroll] for (int i = -1; i <= 1; ++i)
            s += Atlas.SampleCmpLevelZero(Cmp, q.xy, q.z, int2(i, j));
    s = min(s / 9.0, 1.0);
    const float fade = VolShadowFade(length(p - Eye.xyz), ShadowFade.x, ShadowFade.y);
    const float3 rate = pow(max(1.0 - fade * GateColor.xyz * s, 1e-4), GateParam.x);
    const float amount = s * fade;
    if (mode == 1)
        return float4(lerp(float3(1, 1, 1), float3(1.0, 0.15, 0.15), amount), 1);
    if (mode == 2)
        return float4(rate, 1);
    float3 tint[4] = { float3(1, 0.45, 0.45), float3(0.45, 1, 0.45), float3(0.5, 0.6, 1), float3(1, 1, 0.4) };
    return float4(tint[slice] * (1.0 - 0.5 * amount), 1);
}
