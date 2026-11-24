#pragma once
// Metal gloss (2026-11-23; "dsrr shader mod/metal_roughness_patch/gloss_patch.py").
//
// The fpo post-pass gloss_patch.py makes every metal-roughness-remapped FLVER pixel program read PS b4:
//     rough = sat(rough * lerp(1, 1 + cb4[0].x, metal * gate))
// This module flags each pixel shader whose bytecode declares cb4 (CreatePixelShader) and, whenever one is bound
// (PSSetShader), binds b4 = (1 / MetalGloss - 1, MetalDiffuse, 0, 0). metal_diffuse_patch.py --live reads .y as its
// strength P: diffuse on metal = lerp(QLOC's base * (1 - metal), PTDE's full albedo diffuse, P). No stock game pixel
// shader declares b4. An unbound b4 reads 0: gloss unchanged, metal diffuse = QLOC's cut (the shaders work without
// this DLL).
//
// dsr_lights.ini [Gloss]:
//   MetalGloss=1.0   ; 1 = as installed, 2 = metal half as rough (glossier, sharper reflections), 0.5 = twice as rough
//                    ; (0.25 .. 4, live ~0.5 s)
//   MetalDiffuse=1.0 ; 0 = QLOC PBR (metal has no diffuse, colour comes from reflections), 1 = PTDE-style full albedo
//                    ; diffuse on metal (0 .. 1, live)
// Log: "[gloss] ..." on change and every 600 presents (flagged shaders, binds).
#include <d3d11.h>

#include <filesystem>
#include <string>

namespace gloss
{
using LogFn = void (*)(const std::string&);
void Configure(const std::filesystem::path& root, LogFn log);
void OnCreatePixelShader(ID3D11PixelShader* shader, const void* bytecode, size_t length);
void OnPSSetShader(ID3D11DeviceContext* context, ID3D11PixelShader* shader);
void OnPresent(); // present thread
} // namespace gloss
