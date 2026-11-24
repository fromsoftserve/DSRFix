#pragma once
// Skin subsurface scattering (2026-11-23; "dsrr shader mod/metal_roughness_patch/skin_patch.py", "skin_sss/bake.py").
//
// skin_patch.py rewrites the 48 FRPG_Phn_DifSpc*_HemEnv[Lerp]Subsurf.fpo programs (the game's Jimenez transmittance
// on ambient light) to read PS b5. It only changes texels whose subsurf map (t10, *_t) carries the skin tag
// (blue = 16/31, written by bake.py into the player / NPC body, back-of-head and FaceGen maps), so foliage, ivy and
// other vanilla Subsurf users stay vanilla. This module flags every pixel shader whose bytecode declares cb5 and binds
//     b5[0] = (Intensity - 1, sqrt(0.06) * Thickness - 1, 1 / Limit, AO)      (Enabled = 0: x = -1, y = 0, z = 0)
//     b5[1] = (PointLights, Wrap, 1 / Wetness - 1, 0)                         (Enabled = 0: x = 0)
// whenever one is bound. Unbound, b5 reads 0 = vanilla shader result (the baked maps then fall back to ~off).
//
// dsr_lights.ini [Skin] (all live, ~0.5 s):
//   Enabled=1        ; 0 = no subsurface light on skin
//   Intensity=1.0    ; strength of the light that comes through thin skin (ears, nostrils, fingers) (0 .. 3)
//   Thickness=1.0    ; scales the baked skin thickness: 2 = twice as thick (less light through), 0.5 = thinner (0.25 .. 4)
//   PointLights=1.0  ; transmission of bonfires / torches / the player light seen through skin (0 .. 3)
//   Wrap=0.3         ; how far round the back the point-light transmission reaches (0 .. 1; Jimenez uses 0.3)
//   Limit=0.6        ; soft cap on the ambient transmitted light (linear HDR units; 0 = no cap)
//   AO=1.0           ; how much the game AO darkens transmitted light (0 .. 1)
//   Wetness=1.6      ; skin gloss: divides the skin roughness (flat 0.72 in the _s maps); 1 = vanilla, 2 = half as
//                    ; rough (wetter, sharper highlights). Independent of Enabled. (0.5 .. 4)
// Also counts binds of the game's screen-space SSS blur (FRPG_Fil_SubsurfX/Y), to show whether that pass runs.
// Log: "[skin] ..." on change and every 600 presents.
#include <d3d11.h>

#include <filesystem>
#include <string>

namespace skin
{
using LogFn = void (*)(const std::string&);
void Configure(const std::filesystem::path& root, LogFn log);
void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t length);
void OnPSSetShader(ID3D11DeviceContext* context, ID3D11PixelShader* shader);
void OnPresent(); // present thread
} // namespace skin
