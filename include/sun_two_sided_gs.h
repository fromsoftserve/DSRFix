#pragma once

// Geometry shaders of SunTwoSided (point_shadow.cpp), in a header so tools/suntwosided_test compiles the same text.
//
// Both read the game's caster VS output (SV_Position only; the *_Dep VS also writes TEXCOORD0, unused without a PS)
// and the game's VS cb0 at b1 (gVC_WorldViewClipMtx rows; world = inverse(VP) * clip, camera-relative).
namespace pshadow
{
// Shared text: constants, the 4x4 inverse and the cut test.
#define DSR_SUN_GS_COMMON R"(
cbuffer SunTwoSided : register(b0)
{
    float4 gCut; // x: max distance from the camera (m)
};
cbuffer GameVS : register(b1)
{
    float4 gVP[4];
};
struct VSOut { float4 pos : SV_Position; };
float4x4 Inverse(float4x4 m)
{
    float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
    float b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
    float b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    float4x4 r;
    r[0] = float4(a11 * b11 - a12 * b10 + a13 * b09, a02 * b10 - a01 * b11 - a03 * b09,
                  a31 * b05 - a32 * b04 + a33 * b03, a22 * b04 - a21 * b05 - a23 * b03);
    r[1] = float4(a12 * b08 - a10 * b11 - a13 * b07, a00 * b11 - a02 * b08 + a03 * b07,
                  a32 * b02 - a30 * b05 - a33 * b01, a20 * b05 - a22 * b02 + a23 * b01);
    r[2] = float4(a10 * b10 - a11 * b08 + a13 * b06, a01 * b08 - a00 * b10 - a03 * b06,
                  a30 * b04 - a31 * b02 + a33 * b00, a21 * b02 - a20 * b04 - a23 * b00);
    r[3] = float4(a11 * b07 - a10 * b09 - a12 * b06, a00 * b09 - a01 * b07 + a02 * b06,
                  a31 * b01 - a30 * b03 - a32 * b00, a20 * b03 - a21 * b01 + a22 * b00);
    return r / det;
}

float3 World(float4x4 inv, float4 clip)
{
    float4 w = mul(inv, clip);
    return w.xyz / w.w;
}
// true: all three vertices are farther from the camera than the cut (the sky dome): no back face for this triangle.
bool BeyondCut(VSOut v[3])
{
    float4x4 inv = Inverse(float4x4(gVP[0], gVP[1], gVP[2], gVP[3]));
    float3 p0 = World(inv, v[0].pos), p1 = World(inv, v[1].pos), p2 = World(inv, v[2].pos);
    float c2 = gCut.x * gCut.x;
    return dot(p0, p0) > c2 && dot(p1, p1) > c2 && dot(p2, p2) > c2;
}
)"

// Back-face replay (SunTwoSidedFused=0): the game's draw stays as it is; this GS runs on a second draw with a
// CULL_FRONT copy of the game's rasterizer state. Pass-through of the triangles within the cut.
inline const char kSunGeometryShader[] = DSR_SUN_GS_COMMON R"(
[maxvertexcount(3)]
void main(triangle VSOut v[3], inout TriangleStream<VSOut> stream)
{
    if (BeyondCut(v))
        return;
    stream.Append(v[0]);
    stream.Append(v[1]);
    stream.Append(v[2]);
}
)";

// Fused draw (SunTwoSidedFused=1, 2026-11-22): ONE draw with the game's own rasterizer state (CULL_BACK) replaces the
// game's draw and the replay. Every triangle is passed through unchanged (what the game's draw rasterizes), and
// every triangle within the cut is emitted a second time with two vertices swapped. The rasterizer's own back-face
// test then keeps exactly one of the pair: the original when it faces the light, the swapped copy when it faces
// away. So the set of rasterized triangles is the game's front faces plus the back faces within the cut, the same
// set as the two draws, with no facing test in the shader.
inline const char kSunFusedGeometryShader[] = DSR_SUN_GS_COMMON R"(
[maxvertexcount(6)]
void main(triangle VSOut v[3], inout TriangleStream<VSOut> stream)
{
    stream.Append(v[0]);
    stream.Append(v[1]);
    stream.Append(v[2]);
    if (BeyondCut(v))
        return;
    stream.RestartStrip();
    stream.Append(v[0]);
    stream.Append(v[2]);
    stream.Append(v[1]);
}
)";
#undef DSR_SUN_GS_COMMON
}
