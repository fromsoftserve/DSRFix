#pragma once
// Far-cascade cache shaders (compiled at run time by src/sun_cache.cpp and by tools/suncache_test).
//   VS         full-screen triangle from SV_VertexID
//   PSCapture  copies one atlas quadrant (t0, depth as R24/R32 float) into the cache target (R32_FLOAT)
//   PSRestore  writes a cached cascade back into the live atlas quadrant as SV_Depth, reprojected from the matrix
//              it was rendered with to the live one (include/sun_cache_math.h). Empty texels (1.0) and texels the
//              cache does not cover are discarded, so the pass merges with whatever is already in the quadrant
//              (depth test LESS_EQUAL).
// Constant buffer (b0), 12 float4:
//   [0..3]  R rows     live clip -> cached clip
//   [4..7]  Rinv rows  cached clip -> live clip
//   [8]     Rect       x, y, width, height of the atlas quadrant in hardware texels
//   [9]     Param      x cache size (texels), y slack (texels the live cascade may reach past the cached edge; the
//                      edge texel is repeated there), z depth bias added on restore, w continuity (largest depth
//                      range of the 4 nearest cached texels that is still interpolated; above it the nearest is used)
namespace suncache
{
struct ShaderConstants
{
    float r[16];
    float rinv[16];
    float rect[4];
    float param[4];
    float pad[8];
};

inline constexpr char kShaderSource[] = R"(
cbuffer K : register(b0)
{
    float4 gR[4];
    float4 gRinv[4];
    float4 gRect;
    float4 gParam;
    float4 gPad[2];
};
Texture2D<float> gTex : register(t0);

float4 VS(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.5, 1.0);
}

float PSCapture(float4 pos : SV_Position) : SV_Target
{
    return gTex.Load(int3(int2(pos.xy) + int2(gRect.xy), 0));
}

void PSRestore(float4 pos : SV_Position, out float depth : SV_Depth)
{
    float2 uv = (pos.xy - gRect.xy) / gRect.zw;
    float4 c = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.5, 1.0);
    float4 q = float4(dot(gR[0], c), dot(gR[1], c), dot(gR[2], c), dot(gR[3], c));
    if (q.w <= 1e-9)
        discard;
    float size = gParam.x;
    float2 n = q.xy / q.w;
    float2 t = float2(0.5 + 0.5 * n.x, 0.5 - 0.5 * n.y) * size;
    float2 over = max(-t, t - size);
    if (max(over.x, over.y) > gParam.y)
        discard;
    t = clamp(t, 0.5, size - 0.5);
    float2 f = t - 0.5;
    float2 i0 = floor(f);
    float2 w = f - i0;
    int2 a = int2(i0);
    int2 b = min(a + 1, int(size) - 1);
    float d00 = gTex.Load(int3(a.x, a.y, 0));
    float d10 = gTex.Load(int3(b.x, a.y, 0));
    float d01 = gTex.Load(int3(a.x, b.y, 0));
    float d11 = gTex.Load(int3(b.x, b.y, 0));
    bool2 hi = w >= 0.5;
    float dn = hi.x ? (hi.y ? d11 : d10) : (hi.y ? d01 : d00);
    float2 tn = float2(hi.x ? b.x : a.x, hi.y ? b.y : a.y) + 0.5;
    float dmin = min(min(d00, d10), min(d01, d11));
    float dmax = max(max(d00, d10), max(d01, d11));
    float d = dn;
    float2 ts = tn;
    if (dmax < 1.0 && dmax - dmin <= gParam.w)
    {
        d = lerp(lerp(d00, d10, w.x), lerp(d01, d11, w.x), w.y);
        ts = t;
    }
    if (d >= 1.0)
        discard;
    float4 o = float4(ts.x / size * 2.0 - 1.0, 1.0 - ts.y / size * 2.0, d, 1.0);
    float4 p = float4(dot(gRinv[0], o), dot(gRinv[1], o), dot(gRinv[2], o), dot(gRinv[3], o));
    if (p.w <= 1e-9)
        discard;
    float z = p.z / p.w;
    if (z < 0.0 || z > 1.0)
        discard;
    depth = saturate(z + gParam.z);
}
)";
}
