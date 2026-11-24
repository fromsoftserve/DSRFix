#pragma once
// Scene wetness (2026-11-23; "dsrr shader mod/metal_roughness_patch/wet_patch.py").
//
// wet_patch.py adds a block to ~880 FLVER PBR programs (opaque, Alp, PntS/PntSS) that reads PS b6. This module flags
// every pixel shader whose bytecode declares cb6 and binds (see wet_patch.py for the shader side):
//     b6[0] = (active, wet * Gloss, WetRoughness, -0.6 * wet * Darkening)
//     b6[1] = (puddles, -thr / (1 - thr), 1 / (1 - thr), -4 * PuddleBreakup)    puddles = PuddleAmount * ramp past PuddleStart
//     b6[2] = (dry * DryRoughness * 0.6, dry * Dust * 0.35, -0.35, PuddleRoughness)
//     b6[3] = (Debug, PuddleFlatten, 0, 0)
// with wet = max(Amount, 0), dry = max(-Amount, 0). active = 0 (Enabled = 0, or Amount = 0 without Debug) skips the
// whole block, so the image is exactly vanilla; unbound b6 reads 0 = the same.
//
// dsr_lights.ini [Wetness] (all live, ~0.5 s; saved per map by the menu's map profiles, reset to default when a
// profile has no wetness keys):
//   Enabled=1            ; master switch
//   Amount=0             ; -1 = bone dry (dusty, matte), 0 = as authored, +1 = soaked (dark, glossy, puddles)
//   Darkening=1          ; how much wet porous surfaces (stone, wood, earth, cloth) darken (0 .. 2)
//   Gloss=1              ; how far wet surfaces move to WetRoughness (0 .. 2)
//   WetRoughness=0.12    ; roughness of fully wet surfaces (0.02 .. 0.6)
//   Puddles=1            ; standing water on up-facing surfaces once wetness passes PuddleStart
//   PuddleAmount=1       ; (0 .. 2)
//   PuddleStart=0.5      ; wetness where puddles begin (0 .. 0.95)
//   PuddleSlope=0.9      ; how flat a surface must be for water to stand (vertex normal up >= this; 0.5 .. 0.99)
//   PuddleBreakup=0.5    ; 0 = whole flat surfaces flood, 1 = only the darkest texels (cracks, grout) (0 .. 1)
//   PuddleRoughness=0.03 ; (0.02 .. 0.3)
//   PuddleFlatten=1      ; puddles are level water: 1 = flat mirror (normal -> up), 0 = keeps the surface bump (0 .. 1)
//   DryRoughness=1       ; dry side: how matte surfaces get (0 .. 1)
//   Dust=0.5             ; dry side: desaturate / lighten towards dusty (0 .. 1)
//   Debug=0              ; 1 = albedo shows the masks: red = wet porous, green = puddle, blue = up-facing
// Log: "[wet] ..." on change and every 600 presents.
#include <d3d11.h>

#include <filesystem>
#include <string>

namespace wet
{
using LogFn = void (*)(const std::string&);
void Configure(const std::filesystem::path& root, LogFn log);
void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t length);
void OnPSSetShader(ID3D11DeviceContext* context, ID3D11PixelShader* shader);
void OnPresent(); // present thread
} // namespace wet
