#pragma once

#include <d3d11.h>

#include "sssr_ffx.h"
#include <filesystem>
#include <string>

// Split Radiance Cascades GI (sparse world-space probe cascades, see docs/rc-contract.md). Runs at the TAA
// point (effects on), before sssr::Evaluate (which clears the G-buffer RC reads).
// dsr_rc.ini next to the DLL, section [RC]:
//   Enabled=1          ; create resources and run the RC passes at all
//   Active=1           ; runtime on/off (ActiveKey toggles)
//   C0CellPixels=24    ; minimum (default) c0 cell size in screen pixels; grows adaptively up to C0CellPixelsMax
//   C0CellPixelsMax=128
//   MaxDistance=400    ; metres of view depth beyond which surfaces get no probes (sky dome)
//   Lifetime=32        ; frames an unseen probe survives
//   SeedCharacters=1   ; 0 = no probes on dynamic objects (game motion mask)
//   DebugView=0        ; 0 off, 1-4 = c0..c3 probe ids, 5 = c0 LOD level (DebugKey cycles)
//   DebugKey=45        ; virtual key (45 = Insert)
//   ActiveKey=0        ; virtual key, 0 = none (Home = 36 is the menu hotkey). Page Up = tracer debug, Page Down = merge (docs/rc-contract.md 13)
//   LogInterval=240    ; frames between [rc] stats lines in dsrfix.log
namespace rc
{
using LogFn = void (*)(const std::string&);

void Configure(const std::filesystem::path& root, LogFn log);

// At the TAA point (pipeline state saved/restored by the caller). color/colorSrv: TAA input (scene RT0,
// R11G11B10); gbuffer: SSSR's RT4 (world normal, roughness; may be null); objectMotion: game TAA motion buffer.
void Evaluate(ID3D11DeviceContext* context, ID3D11Texture2D* color, const D3D11_TEXTURE2D_DESC& colorDesc,
    ID3D11ShaderResourceView* colorSrv, ID3D11ShaderResourceView* depthSrv, ID3D11ShaderResourceView* gbuffer,
    ID3D11ShaderResourceView* objectMotion, const sssr::ffx::Camera& camera);

// Status lines for the SSSR overlay (empty when RC is disabled), and whether the overlay should be shown for RC.
std::wstring OverlayText();
bool OverlayWanted();
}
