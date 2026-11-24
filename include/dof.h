#pragma once

#include <d3d11.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

// Depth of field ("dsrr shader mod/dof-ptde-vs-dsr.md"). The game's DoF chain (FRPG_Fil_Dof_* programs, identified
// by DXBC hash) runs after the TAA / DLAA resolve and before bloom / tonemap. This module
//  - logs the chain (Recon=1): per DoF draw the program, render target, inputs, the CPU constants (c7..c17, c66/c67)
//    and the VS gVC_ScreenSize, plus where TAA and ColAdj sit in the same frame;
//  - Mode=1 / Radius: substitutes the blur passes (Unfocus3x3, BlurUpSample, UnfocusNearRate3x3) with
//    shaders/dof/dof_blur.hlsl, which spreads the taps to PTDE's on-screen width (scene / RefWidth x RefHeight);
//  - sliders / Autofocus: substitutes the composite (FRPG_Fil_Dof) and FRPG_Fil_Dof_NearRate with versions that
//    modify the map's DofBank band (c9 far, c10 near) after the game has loaded it; Autofocus runs one compute
//    dispatch per frame (dof_autofocus.hlsl) that measures and smooths the centre depth on the GPU.
// Defaults (Mode=0, neutral sliders, Autofocus=0) bind nothing: bit-exact vanilla.
// dsr_dof.ini [Dof], re-read every 120 presents (every key is live):
//   Recon=0 LogSeconds=1.0
//   Mode=0              ; 0 vanilla, 1 PTDE-matched blur width
//   Radius=1.0          ; x blur width (any mode)
//   RefWidth=1024 RefHeight=720   ; PTDE internal resolution for Mode=1
//   Strength=1.0 NearStrength=1.0 FarStrength=1.0   ; x DofBank nearDofMul / farDofMul
//   FocusDistanceScale=1.0 FocusDistanceOffset=0.0   ; focus distance (far begin) x scale + offset (m); near begin x scale
//   TransitionScale=1.0 ; x (end - begin) of both bands
//   MaxBlur=1.0         ; ceiling on the blend rate (1 = off)
//   Autofocus=0 AutofocusSpeed=4 AutofocusRegion=0.1 AutofocusMin=1 AutofocusMax=500 AutofocusNearRatio=0.5
namespace dof
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants);
void OnPresent(ID3D11DeviceContext* immediate);
void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash);

class DrawScope
{
public:
    explicit DrawScope(ID3D11DeviceContext* context);
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

private:
    ID3D11DeviceContext* context_ = nullptr;
    bool substituted_ = false;
    ID3D11PixelShader* restorePs_ = nullptr;
    ID3D11Buffer* restoreB1_ = nullptr;
    bool t7Bound_ = false;
    ID3D11ShaderResourceView* restoreT7_ = nullptr;
};
}
