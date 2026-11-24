#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// PCSS soft sun shadows (docs/pcss.md). The lit-shader patch (shaders/pcss/pcss_patch.py, patch_shaders.py --pcss)
// reads cb11; this module binds it during the main scene pass only. Unbound (or PCSS=0) = the game's 3x3 PCF, bit
// for bit. dsr_rc.ini, re-read every 120 presents while playing:
//   [Shadows]
//   PCSS=0             ; 1 = PCSS on the cascaded sun shadow (needs a --pcss shader bundle; without one it does nothing)
//   LightAngle=1.5     ; degrees, full angular diameter of the light (the real sun is about 0.53); softness scale
//   BlockerSamples=16  ; blocker-search taps (point loads), 1..64
//   PcfSamples=16      ; filter taps (each a 2x2 hardware comparison), 1..64
//   MinRadius=1.5      ; atlas texels: the smallest filter radius (the game's 3x3 is about 1.5)
//   MaxRadius=48       ; atlas texels: no tap goes further (cost and quadrant bleed bound). Keep it above
//                      ; MaxPenumbra x the near cascade's density (Firelink c0 about 185 texels/m), else the
//                      ; softness cap steps at the cascade splits
//   MaxPenumbra=0.25   ; metres: the largest filter radius, and the blocker-search radius
//   Bias=0.03          ; metres along the light: a texel must be this much in front to count as a blocker
//   SlopeBias=1.0      ; metres of extra depth bias per metre of lateral tap offset (search and filter)
//   Jitter=1           ; 1 = rotate the sample disks per frame (DLAA averages it), 0 = fixed per-pixel rotation
//   Debug=0            ; 1 = every pixel PCSS handles reads fully shadowed (coverage check), 2 = penumbra size as shade
namespace pcss
{
using LogFn = void (*)(const std::string&);

constexpr UINT kCbSlot = 11;
constexpr UINT kMaxSamples = 64;
constexpr float kMagic = 16384.0f;

// cb11 layout, mirrors pcss.hlsl PcssParams.
struct Constants
{
    float c0[4]; // magic, blocker samples, pcf samples, noise frame
    float c1[4]; // tan(half angle), min radius texels, max radius texels, max penumbra m
    float c2[4]; // bias m, slope bias, debug, 0
    float disk[kMaxSamples][4]; // xy blocker disk, zw pcf disk (unit)
};
static_assert(sizeof(Constants) == 16 * (3 + kMaxSamples));

struct Settings
{
    bool enabled = false;
    float lightAngle = 1.5f;
    int blockerSamples = 16;
    int pcfSamples = 16;
    float minRadius = 1.5f;
    float maxRadius = 48.0f;
    float maxPenumbra = 0.25f;
    float bias = 0.03f;
    float slopeBias = 1.0f;
    bool jitter = true;
    int debug = 0;
};

// Fills cb11 for one noise frame (also used by tools/rc_merge_test/pcss_test.cpp).
void BuildConstants(const Settings& s, uint32_t frame, Constants& out);

void Configure(const std::filesystem::path& root, LogFn log);
// Present hook (immediate context, not touched): frame counter, periodic ini re-read, status line.
void OnPresent();
// From sssr::FilterTargets (OMSetRenderTargets hook, recording context): binds cb11 for the main scene pass, unbinds
// it elsewhere.
void OnSceneTargets(ID3D11DeviceContext* context, bool mainPass);
}
