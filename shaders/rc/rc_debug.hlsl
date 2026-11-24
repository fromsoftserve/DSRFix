// Split RC debug view (stage gate): fullscreen triangle alpha-blended (0.6) over the TAA input colour.
// RcFrameInfo.w: 1..4 = tint by the cascade 0..3 probe containing the pixel's record's lower-LOD c0 probe (hashed colour
// per data index; black/white 4-pixel checker = c0 probe without a parent in that cascade); 5 = lower LOD level
// (colour bands, level mod 6). Pixels without a c0 probe (sky, beyond MaxDistance, pending) keep the scene colour.
#include "rc_frame.hlsl"

ByteAddressBuffer RcTableRO : register(t4);
ByteAddressBuffer RcProbesRO : register(t5);
ByteAddressBuffer RcRecordProbesRO : register(t6);

#define RC_TABLE RcTableRO
#define RC_PROBES RcProbesRO
#include "rc_table.hlsl"

float4 VSDebug(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float3 hashColor(uint v)
{
    uint h = rcHash(v ^ 0x51ed270bu);
    return float3(float(h & 255u), float((h >> 8) & 255u), float((h >> 16) & 255u)) / 255.0;
}

float4 PSDebug(float4 position : SV_Position) : SV_Target
{
    uint2 p = uint2(position.xy);
    uint2 q = min(p / RcRecordStride, RcScreen.zw - 1u);
    uint index = RcRecordProbesRO.Load((q.y * RcScreen.z + q.x) * 8u);
    if (index >= RcTotalCapacity)
        discard;
    int4 k = rcLoadKey(index);
    if (k.w == 0)
        discard;
    uint mode = RcFrameInfo.w;
    float3 tint;
    if (mode >= 5u)
    {
        static const float3 bands[6] = { float3(1, 0.2, 0.2), float3(1, 0.7, 0.1), float3(0.3, 1, 0.2),
            float3(0.1, 0.9, 1), float3(0.3, 0.3, 1), float3(1, 0.3, 1) };
        tint = bands[uint(k.w - 1) % 6u];
    }
    else
    {
        uint n = min(mode - 1u, RcCascades - 1u);
        uint shown = n == 0u ? index : rcFind(k.xyz >> int(n), k.w - 1, n);
        tint = shown != RcNoProbe ? hashColor(shown) : float(((p.x >> 2) ^ (p.y >> 2)) & 1u).xxx;
    }
    return float4(tint, 0.6);
}
