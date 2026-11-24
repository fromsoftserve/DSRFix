// vol_measure.hlsl: calibration readout pass (cs_5_0; docs/vol-fog.md section 7). Own file because groupshared
// is not allowed in the vs/ps profiles compiled from vol_fog.hlsl.
#include "vol_fog.hlsl"

// ------------------------------------------------------------------------------------------------ measure
// Calibration readout (round 2): scene luminance BEFORE our composite and the fog that will be composited, on a
// 64x32 grid of pixels. One group; out[0] = (sum lum geometry, n geometry, sum lum all, n all),
// out[1] = (sum fog S lum at depth over geometry, sum S lum at 50 m over all, sum T at 50 m, sum T at depth geo),
// out[2] = (sum lum sunlit, n sunlit, sum lum shadowed, n shadowed): geometry samples whose own surface point has
// sun visibility > 0.9 / < 0.1 (the fog's SunVisibility lookup: atlas t2, cmp s0); in between (penumbra, cascade
// edge fades, UncoveredSun) counts in neither. DebugScale.y = 0 (sun off): every geometry sample is 'shadowed'.
Texture2D<float4> SceneColor : register(t3);
RWStructuredBuffer<float4> OutMeasure : register(u0);
groupshared float4 gA[256];
groupshared float4 gB[256];
groupshared float4 gC[256];

float LumOf(float3 c)
{
    const float l = dot(max(c, 0.0), float3(0.2126, 0.7152, 0.0722));
    return (asuint(l) & 0x7f800000u) == 0x7f800000u ? 0.0 : min(l, 1e4);
}

[numthreads(16, 16, 1)]
void CSMeasure(uint3 gt : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    float4 a = 0, b = 0, cc = 0;
    const float w50 = VolIntegratedW(min(50.0, Range.y), Grid.z, Range.x, Range.y);
    [unroll] for (uint i = 0; i < 4; ++i)
        [unroll] for (uint j = 0; j < 2; ++j)
        {
            const float2 uv = (float2(gt.x * 4 + i, gt.y * 2 + j) + 0.5) / float2(64.0, 32.0);
            const int2 px = min(int2(uv * Screen.xy), int2(Screen.xy) - 1);
            const float d = Depth.Load(int3(px, 0));
            const float l = LumOf(SceneColor.Load(int3(px, 0)).rgb);
            float viewZ;
            float3 p;
            const float4 st = FogAt(uv, d, viewZ, p);
            const float4 s50 = Integrated.SampleLevel(Linear, float3(uv, w50), 0);
            const bool geo = viewZ < 1e8;
            a += float4(geo ? l : 0.0, geo ? 1.0 : 0.0, l, 1.0);
            b += float4(geo ? LumOf(st.rgb) : 0.0, LumOf(s50.rgb), s50.a, geo ? st.a : 0.0);
            if (geo)
            {
                const float vis = DebugScale.y > 0.5 ? SunVisibility(AtlasComposite, p, viewZ) : 0.0;
                if (vis > 0.9)
                    cc.xy += float2(l, 1.0);
                else if (vis < 0.1)
                    cc.zw += float2(l, 1.0);
            }
        }
    gA[gi] = a;
    gB[gi] = b;
    gC[gi] = cc;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 128; s > 0; s >>= 1)
    {
        if (gi < s)
        {
            gA[gi] += gA[gi + s];
            gB[gi] += gB[gi + s];
            gC[gi] += gC[gi + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0)
    {
        OutMeasure[0] = gA[0];
        OutMeasure[1] = gB[0];
        OutMeasure[2] = gC[0];
    }
}
