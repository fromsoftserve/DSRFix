# DSRFix by FSS

A rendering overhaul for **DARK SOULS: REMASTERED**. It adds:
- radiance-cascade GI and ambient occlusion
- screen-space reflections and planar reflection fixes
- volumetric fog with light shafts
- PCSS sun shadows and point-light shadows
- TAA/DLAA with CAS sharpening
- PTDE-style tone curve, bloom and depth of field
- skin SSS, wetness and foliage sway
- per-area profiles and an in-game settings menu (backtick key)

It also restores the Prepare to Die look on Dark Souls Re-Remastered assets.

> **Status: 1.0 pre-alpha.** Expect bugs. Some features are still being checked in game.

## Download and install

You need **both** packages:

1. **Core**, from [Releases](../../releases): `DSRFix-<ver>-core.zip`. It holds the renderer DLL and loaders,
   the NVIDIA DLSS / Streamline runtime, the settings inis, area profiles, the patched shader bundles and
   materials, and the VC++ runtime installer.
2. **Assets**, from Nexus Mods: `DSRFix-<ver>-assets.zip`. It holds every modified texture, model, map, param
   and effects file, including the Re-Remastered content the mod is built on.

Back up your game folder, run `_DSRFix_README/vc_redist.x64.exe`, then extract both zips into
`...\steamapps\common\DARK SOULS REMASTERED\` and overwrite everything. The full instructions are in the
`README.md` inside the zips, and in [`patch-tools/release_tools/README.md`](patch-tools/release_tools/README.md).

**You need an NVIDIA RTX GPU.** The hooks run through NVIDIA Streamline. Other GPUs are untested.

## Repository layout

| path | what |
|---|---|
| `src/`, `include/`, `shaders/` | `dsr_dlaa.dll` (the renderer) and the `d3d11.dll` / `dxgi.dll` proxy loaders. C++20 / D3D11 / HLSL |
| `extern/imgui/` | Dear ImGui 1.92.9b (MIT), unmodified, for the settings menu |
| `docs/` | design notes and contracts for each effect |
| `tools/` | offline test harnesses (TAA, RC, volumetrics, DoF, tonemap, ...) |
| `patch-tools/` | Python and PowerShell tools that patch the game's shader bundles, FLVERs, textures, params and MTDs, plus the research write-ups (`*-findings.md`) behind each feature |
| `patch-tools/release_tools/` | how a release is built: inventory against a vanilla install, zip build, verification |

## Building the DLL

You need Visual Studio 2022 (MSVC 14.44, x64) and CMake 3.24 or newer.

Put these third-party dependencies in `third_party/` (they are not committed):
- [NVIDIA Streamline SDK 2.14.16](https://github.com/NVIDIA-RTX/Streamline): `include/` and `bin/x64/`
  (`sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll`)
- [MinHook](https://github.com/TsudaKageyu/minhook) in `third_party/MinHook`
- [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) in `third_party/FidelityFX-SDK`
  (SSSR component)

Then build:

```
cmake -S . -B build -A x64
cmake --build build --config Release
```

The output goes to `bin/Release/`.

## Credits and licenses

- NVIDIA DLSS / Streamline © NVIDIA Corporation, under their SDK licenses.
- AMD FidelityFX (SSSR, CAS) © AMD, MIT.
- Dear ImGui © Omar Cornut, MIT.
- MinHook © Tsuda Kageyu, BSD-2-Clause.
- CORTAO (Circular Occluder Ray-Traced Ambient Occlusion) © theagentd, MIT.
- Dark Souls Re-Remastered content belongs to its authors.
- DARK SOULS is © Bandai Namco Entertainment / FromSoftware. This is an unofficial fan mod.
