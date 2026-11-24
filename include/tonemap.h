#pragma once

#include <d3d11.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

// Tonemap / exposure module (dsrr shader mod/auto-exposure-tonemap-findings.md).
// Gate 0 = recon: it identifies the vanilla luminance / adaptation / tonemap passes by DXBC hash, snapshots their
// $Globals (CPU copy from the Map hook) and copies the centre texel of the measured and adapted luminance textures
// into staging for readback. Plus one adjustment: ExposureEV scales the game's own exposure (key / adapted lum, as
// the vanilla shader computes it from the loaded ToneMapBank) by 2^EV at the final tonemap draw, by binding a copy
// of its cb0 whose c54.x (key) is scaled. EV 0 = no substitution, bit-exact vanilla.
// dsr_tonemap.ini, re-read every 120 presents:
//   [Tonemap]
//   Recon=1          ; 1 = log "[tonemap]" lines every LogSeconds
//   LogSeconds=1.0
//   ExposureEV=0.0   ; stops on top of the game's exposure, -4..+4 (+1 = twice as bright, -1 = half)
//   Curve=0          ; 0 = vanilla (the game's own program, no substitution), 1 = GT7: the ColAdj draw binds
//                    ; shaders/tonemap/coladj.hlsl (vanilla bloom / exposure / post chain, GT7 curve in Rec.2020)
//   GT7PeakNits=250        ; curve peak (SDR: = paper white)
//   GT7PaperWhiteNits=250  ; luminance shown as display white
//   GT7MatchMidGrey=1      ; 1 = gain so GT7 grey at the exposed key matches the vanilla curve; 0 = GT7Gain
//   GT7Gain=1.0            ; exposed scene -> GT7 framebuffer units (1.0 = 100 nits), when GT7MatchMidGrey=0
//   GT7Blend=0.6           ; share of the chroma-preserving (ICtCp) result in GT7's final blend
//   Curve=2          ; PTDE ("dsrr shader mod/ptde-tone.md"): coladj.hlsl PTDE_CURVE, no curve:
//                    ; g = saturate(pow(E * x / G, 1/2.2)), G = the vanilla curve's mid-grey gain (Hable: 2.368)
//   PTDEShoulder=0   ; 0 = hard clip (PTDE); 0 < s <= 0.5 = quadratic soft knee from 1 - s to 1 + s (gamma units)
//   PTDEBleach=0     ; NOT PTDE, 0 = off: a channel past white pulls the others toward it, (max - 1) * PTDEBleach
// ExposureEV works with every curve (it scales cb0 c54.x, which all programs read).
//   [Bloom]          ; "dsrr shader mod/bloom-menu.md", bloom-ptde-vs-dsr.md; the maths: include/bloom_model.h
//   Mode=0           ; 0 = DSR default: the game's passes and values (neutral sliders: no substitution, bit-exact).
//                    ; 1 = PTDE: the bright pass thresholds the
//                    ; exposed, clipped, gamma-encoded image (shaders/tonemap/bright.hlsl), the composite adds the
//                    ; bloom after the curve and gamma, in display space (coladj.hlsl PTDE_BLOOM), with the
//                    ; engine's hidden x0.16 (m_dbgBloomStrengthMultiplier) divided out, and the blur is widened to
//                    ; PTDE's on-screen width (bloomblur.hlsl). Only the draws a resource trace ties to ColAdj's
//                    ; bloom input are touched. Works with Curve 0 and 1 and with ExposureEV. The bloom fields in
//                    ; cb0 are replaced by PTDE's for the current ToneMap row (looked up from the loaded values,
//                    ; include/bloom_rows.inc) unless they already are PTDE's.
//   Strength=1.0     ; both: x the bloomMul / bloomMulFar weights (1 = the mode's own weight)
//   NearStrength=1.0 ; both: x the near / far weight, on top of Strength
//   FarStrength=1.0
//   ThresholdBias=0  ; both: added to bloomBegin/100 (Mode 1 display units, Mode 0 scene units capped at 0.99)
//   Radius=1.0       ; both: Mode 1 x the PTDE-matched blur width, Mode 0 x the game's own blur
//   RefWidth=1024    ; PTDE internal resolution whose 1/8 bloom texture the width is matched to
//   RefHeight=720
//   EngineMul=0      ; 0 = read m_dbgBloomStrengthMultiplier live (0.16), else divide by this
//   [AutoExposure]   ; "dsrr shader mod/auto-exposure-sliders.md"; the maths: include/autoexp_model.h. Neutral at the
//                    ; defaults: no rewrite. Values reach the game only through the cb0 it already sends.
//   Enabled=1        ; 0 = ignore the keys below
//   Lock=0           ; 1 = freeze the adapted luminance (CalcAdaptedLum_PBL c54.x = 0)
//   AdaptSpeed=1.0   ; x the area's adaptSpeed (CalcAdaptedLum_PBL c54.x), 0.05..10; one rate both ways (as the game)
//   MinEV=0          ; stops on the darkest exposure (bright scenes, ColAdj c56.w = maxAdaptedLum), -4..+4
//   MaxEV=0          ; stops on the brightest exposure (dark scenes, ColAdj c56.z = minAdaptedLum), -4..+4
//                    ; + = brighter at that limit; also applied to the [Bloom] Mode=1 bright pass's copy
namespace tonemap
{
using LogFn = void (*)(const std::string&);
using ConstantsFn = bool (*)(ID3D11Buffer* buffer, void* out, size_t bytes);

void Configure(const std::filesystem::path& root, LogFn log, ConstantsFn constants);
// Present hook (immediate context): staging readback, periodic log line, ini re-read.
void OnPresent(ID3D11DeviceContext* immediate);
// PSSetShader hook: the hash of the bound pixel shader on this context (nullptr = unknown / none).
void OnPSSetShader(ID3D11DeviceContext* context, const std::array<uint8_t, 16>* hash);

// Draw hooks (any context): construct before the original draw; the destructor (after the draw) restores any cb0
// we substituted.
class DrawScope
{
public:
    explicit DrawScope(ID3D11DeviceContext* context);
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

private:
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11Buffer* restore_ = nullptr; // the game's cb0 (one reference held while substituted)
    bool substituted_ = false;
    ID3D11PixelShader* restorePs_ = nullptr; // the game's ColAdj program while the GT7 substitute is bound
    ID3D11Buffer* restoreB1_ = nullptr;      // the game's PS b1 (usually null)
    bool curveSubstituted_ = false;          // a substitute PS + b1 is bound (GT7 / bloom composite / bright / blur)
    ID3D11ShaderResourceView* restoreT5_ = nullptr; // the game's PS t5 while the Mode=1 bright pass is bound
    bool t5Substituted_ = false;
    ID3D11DeviceContext* casContext_ = nullptr; // [CAS] (include/cas.h): ColAdj drawn here, sharpen afterwards
};
}
