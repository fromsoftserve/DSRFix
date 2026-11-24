// vol_cb.hlsl: the VolFog constant buffer (docs/vol-fog.md section 5). Mirrors struct FogConstants in
// src/vol_fog.cpp (48 float4 = 768 bytes). Shared by vol_fog.hlsl and vol_gate0.hlsl.
#ifndef VOL_CB_HLSL
#define VOL_CB_HLSL

cbuffer VolFog : register(b0)
{
    float4 InvRows[4];   // clip -> receiver space (homogeneous), divide by .w
    float4 ViewRow;      // viewZ = dot(xyz, p) + w
    float4 Eye;          // eye in receiver space
    float4 PrevRows[4];  // previous frame world -> clip rows (row 3 = previous view depth)
    float4 PrevShift;    // xyz eye - eyePrev (abs), w history weight
    float4 AbsOffset;    // xyz receiver -> absolute, w time (s)
    float4 Mtx[16];      // cascade rows (4 per cascade)
    float4 Clamp[4];     // cascade clamp rects
    float4 Splits;       // cascade start distances (view z)
    float4 ShadowFade;   // x fade start, y fade scale, z atlas valid, w one atlas texel (uv)
    float4 SunDir;       // xyz toward the sun, w sun factor
    float4 SunColor;     // rgb, w anisotropy g
    float4 Ambient;      // rgb, w density (1/m)
    float4 Height;       // x base (abs), y falloff, z max factor, w noise amount
    float4 NoiseP;       // xyz wind offset (m), w 1/scale
    float4 Grid;         // X, Y, Z, 1/Z
    float4 Range;        // x zNear, y zFar, z FarAmount, w UncoveredSun
    float4 Jitter;       // jx, jy, jz, frame
    float4 Screen;       // width, height, 1/width, 1/height
    float4 Mode;         // x debug mode, y jitter on, z EdgeFade, w Filter (1 = cubic B-spline in x/y)
    float4 GateColor;    // ShadowColor (GATE-0)
    float4 GateParam;    // x pow exponent (GATE-0)
    float4 FarFade;      // x start (view z, m), y 1/length, z density factor far out, w unused (all 0 = no fade)
    float4 DebugScale;   // x scene white for debug views 4-6 (0 = 1), y CSMeasure: 1 = classify by sun visibility,
                         // 0 = every geometry sample is 'shadowed' (sun off: all light is ambient), zw unused
};

// Receiver-space point for a pixel (ndc, depth). w <= 0 (infinitely far) returns w in .w for the caller.
float4 VolReconstruct(float2 ndc, float depth)
{
    const float4 c = float4(ndc, depth, 1.0);
    return float4(dot(InvRows[0], c), dot(InvRows[1], c), dot(InvRows[2], c), dot(InvRows[3], c));
}

#endif
