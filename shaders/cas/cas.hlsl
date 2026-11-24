// AMD FidelityFX CAS (Contrast Adaptive Sharpening), sharpen-only path, as a full-screen pixel pass.
// The filter itself is AMD's: shaders/cas/ffx/ffx_a.h + ffx_cas.h (FidelityFX-CAS 1.20190610, MIT, unmodified,
// default build: no CAS_BETTER_DIAGONALS / CAS_SLOW / CAS_GO_SLOWER, i.e. the fast 5-tap path with AMD's
// approximate rcp / sqrt). This file only supplies CasLoad / CasInput and the store, as the header asks.
//
// Input: a copy of FRPG_Fil_HDR_PBL_ColAdj's render target (display-referred, after tonemap + gamma + grade + grain),
// bound at t0. Output: the same render target. Alpha (ColAdj stores Rec.601 luma there) passes through unchanged.
//
// CAS_GAMMA2=1 (UNORM target, the game's case: ColAdj writes pow(x, 1/2.2) to BGRA8_UNORM): AMD's documented
// "UNORM with linear conversion approximation" - square in CasInput, sqrt on store (ffx_cas.h, INPUT FORMAT
// SPECIFIC CASES). CAS_GAMMA2=0 (an _SRGB view, linear on load) compiles but is not used by src/cas.cpp: it did
// not match the CPU reference on NVIDIA hardware near black, and the game's target is UNORM.
#define A_GPU 1
#define A_HLSL 1
#include "ffx/ffx_a.h"

Texture2D<float4> g_src : register(t0);

cbuffer CasConstants : register(b0)
{
    uint4 g_const0;  // CasSetup const0 (scaling terms; unused by the noScaling path)
    uint4 g_const1;  // CasSetup const1 (.x = asfloat peak = -1/lerp(8,5,sharpness))
    int2 g_maxPixel; // width - 1, height - 1: loads clamp to the edge (out-of-range Load would return 0 = dark rim)
    int2 g_pad;
};

AF3 CasLoad(ASU2 p)
{
    p = clamp(p, ASU2(0, 0), g_maxPixel);
    return g_src.Load(int3(p, 0)).rgb;
}

#if CAS_GAMMA2
void CasInput(inout AF1 r, inout AF1 g, inout AF1 b) { r *= r; g *= g; b *= b; }
#else
void CasInput(inout AF1 r, inout AF1 g, inout AF1 b) {}
#endif

#include "ffx/ffx_cas.h"

void vs_main(uint id : SV_VertexID, out float4 pos : SV_Position)
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 ps_main(float4 pos : SV_Position) : SV_Target
{
    const AU2 ip = AU2(pos.xy);
    AF1 r, g, b;
    CasFilter(r, g, b, ip, g_const0, g_const1, true);
#if CAS_GAMMA2
    r = sqrt(r);
    g = sqrt(g);
    b = sqrt(b);
#endif
    return float4(r, g, b, g_src.Load(int3(ip, 0)).a);
}
