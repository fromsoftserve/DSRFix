#pragma once

#include <d3d11.h>
#include <cstdint>
#include <filesystem>
#include <string>

// AMD FidelityFX CAS sharpening ("dsrr shader mod/cas-findings.md", docs/cas-integration.md).
// One full-screen pass right after the game's final tonemap draw (FRPG_Fil_HDR_PBL_ColAdj, DXBC ac68bbad...), in
// place on its render target: display-referred colour, before the HUD / menus / the mod's own overlays are drawn,
// and after the TAA / DLAA resolve, whose input and history are the R11G11B10F HDR scene that ColAdj only reads,
// so the sharpened image never reaches the TAA history. Hooked from tonemap::DrawScope (src/tonemap.cpp); no
// core.cpp change.
//
// dsr_taa.ini, re-read live (the file's write time is checked every 15 presents):
//   [CAS]
//   Sharpness=0.5   ; 0 = off: the pass is skipped entirely (no copy, no draw, no state touched). (0, 1] = on.
//                   ; Ramp=0: the value is CAS's own sharpness knob, CasSetup(sharpness): lobe -1/lerp(8, 5, s),
//                   ; so 0+ = AMD's "default (lower ringing)" -1/8 and 1 = AMD's maximum -1/5.
//   Ramp=0          ; 1 = continuous from off: lobe = -s/5 (s = 0.625 is AMD's default, 1 is still AMD's maximum).
// The file may be absent (built-in defaults); the module never writes it.
namespace cas
{
using LogFn = void (*)(const std::string&);

constexpr float kDefaultSharpness = 0.5f;

void Configure(const std::filesystem::path& root, LogFn log);
// Present thread: ini re-read and the periodic counters line.
void OnPresent();
// True while this thread is inside the CAS pass (its own binds / draw go through the hooks).
bool InPass();
// The configured slider value is > 0 (cheap: one relaxed atomic load).
bool Active();
// After the game's ColAdj draw on this context: sharpens the bound render target 0 when Active().
void AfterColAdj(ID3D11DeviceContext* context);

// --- shared with tools/cas_test --------------------------------------------------------------------------------
struct Constants // the b0 layout of shaders/cas/cas.hlsl
{
    uint32_t const0[4];
    uint32_t const1[4];
    int32_t maxPixel[2];
    int32_t pad[2];
};
static_assert(sizeof(Constants) == 48);
// Slider value (0, 1] -> CAS lobe peak (negative). ramp 0: CasSetup's -1/lerp(8, 5, saturate(s)); 1: -s/5.
float LobePeak(float slider, int ramp);
// ffx_cas.h CasSetup(const0, const1, sharpness, w, h, w, h) with const1.x replaced by LobePeak (identical for ramp 0).
Constants MakeConstants(float slider, int ramp, uint32_t width, uint32_t height);
// The pass on an explicit target (rtv: TEXTURE2D mip 0, single-sample, 8/10-bit UNORM). Returns false without
// touching the context when slider <= 0 or the target is unsupported. Saves and restores the context state.
bool Apply(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, float slider, int ramp);
// Passes issued since the process started (tests).
uint64_t PassCount();
}
