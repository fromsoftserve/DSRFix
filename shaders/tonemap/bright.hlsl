// Substitute for FRPG_Fil_BrightPassFilter (DXBC f7e5e42bbef9ea66439359efea45365e), bound only while
// dsr_tonemap.ini [Bloom] Mode=1, and only on the bright-pass draw whose output the DLL traced into the bloom that
// HDR_PBL_ColAdj reads (tonemap.cpp, bloom chain trace).
//
// Vanilla DSR (asm):  T  = lerp(c11.x, c71.x, rate)         rate = depth rate between bloomNearDist / bloomFarDist
//                     o  = saturate(max(scene_lin - T, 0) / (1 - T)),  o.a = rate
// scene_lin is the 1/4-res linear HDR scene BEFORE exposure, so bloomBegin is a raw radiance threshold.
//
// PTDE (FRPG_Fil_BrightPassFilter, ps_3_0, same structure) thresholds the exposed, gamma-encoded LDR scene that the
// forward shaders wrote with saturate(lit_gamma * exposure): no tone curve, a hard clip at 1. This substitute
// rebuilds that image from DSR's linear scene with the exposure HDR_PBL_ColAdj applies this frame:
//     E  = key * 2^ExposureEV / (clamp(adapted, min, max) + 1e-4)      (gKey already holds key * 2^EV)
//     g  = saturate(pow(E * scene_lin / G, 1/2.2))
// G = gInvMidGain^-1 is the gain DSR's curve needs to put exposed mid-grey (0.18) where an identity map would
// (Hable W=4: 2.37), so mid-tones land where the displayed image has them and highlights clip like PTDE.
// Then the PTDE / DSR bright pass on g with T + gBias (T >= 1 passes nothing). The depth-rate code is the vanilla
// asm, unchanged.
cbuffer Globals : register(b0)
{
    float4 c[72];
};

cbuffer BrightParams : register(b1)
{
    float gKey;         // ColAdj c54.x (grayKeyValue) * 2^ExposureEV
    float gMinLum;      // ColAdj c56.z (minAdaptedLum)
    float gMaxLum;      // ColAdj c56.w (maxAdapredLum)
    float gInvMidGain;  // 1 / G
    float gBias;        // added to the threshold (display units)
    float3 gPad;
};

Texture2D t0 : register(t0);          // 1/4-res linear scene (the game's)
Texture2D t2 : register(t2);          // depth (the game's)
Texture2D<float> t5 : register(t5);   // 1x1 adapted luminance, the texture ColAdj reads at t5 (bound by the DLL)
SamplerState s0 : register(s0);
SamplerState s2 : register(s2);

float4 main(float4 pos : SV_Position, float4 v1 : TEXCOORD1) : SV_Target
{
    // ---- vanilla depth rate / threshold (FRPG_Fil_BrightPassFilter asm, instruction for instruction)
    float d = t2.Sample(s2, v1.xy).x;
    float z = c[8].x / (d * (c[8].x - c[8].y) + c[8].y);
    float2 nf = c[71].zw / c[8].y;
    float rate = saturate((z - nf.x) / (nf.y - nf.x));
    float threshold = rate * (c[71].x - c[11].x) + c[11].x;

    // ---- PTDE: the exposed, clipped, gamma-encoded scene
    float a = t5.Load(int3(0, 0, 0));
    float e = gKey / (min(max(a, gMinLum), gMaxLum) + 0.0001);
    float3 lin = max(t0.Sample(s0, v1.xy).xyz, 0.0) * (e * gInvMidGain);
    float3 g = saturate(exp2(log2(max(lin, 1e-12)) * (1.0 / 2.2)));

    // T >= 1: nothing passes (PTDE: g <= 1; begin 100 rows exist). The vanilla program would divide by zero.
    float t = max(threshold + gBias, 0.0);
    float3 o = t < 1.0 ? saturate(max(g - t, 0.0) / (1.0 - t)) : 0.0;
    return float4(o, rate);
}
