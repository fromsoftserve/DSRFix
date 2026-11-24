# DSRFix by FSS — 1.0 pre-alpha

A rendering overhaul for DARK SOULS: REMASTERED. It adds:
- path-traced-style GI (radiance cascades) and ambient occlusion
- screen-space reflections, planar reflection fixes and volumetric fog
- PCSS and point-light shadows
- TAA/DLAA with CAS sharpening, plus PTDE-style tone, bloom and depth of field
- skin SSS, wetness and foliage sway
- per-area profiles and an in-game settings menu

It also restores the Prepare to Die look on Re-Remastered assets.

**Pre-alpha:** expect bugs. Some features are still being checked in game.

## Two downloads, both required

| package | where | contents |
|---|---|---|
| `DSRFix-<ver>-core.zip` | GitHub release | The mod's own files: `dsr_dlaa.dll`, the `d3d11.dll` / `dxgi.dll` loaders, NVIDIA DLSS / Streamline runtime, every `dsr_*.ini`, `dsr_maps/` area profiles, the patched shader bundles (`shader/`) and materials (`mtd/`), and the VC++ runtime installer |
| `DSRFix-<ver>-assets.zip` | Nexus Mods | Every texture, model, map, param and effects file that differs from an unmodded install: `chr`, `map`, `parts`, `obj`, `param`, `sfx`, `menu`, `event`, `facegen`. This includes the Dark Souls Re-Remastered content the mod is built on, so no other mod is needed |

## Requirements

- DARK SOULS: REMASTERED on Steam, current version.
- **An NVIDIA RTX GPU** with a current driver. The renderer hooks go through NVIDIA Streamline / DLSS.
  Other GPUs are untested: by design the game should still start with most effects off.
- Microsoft Visual C++ 2015–2022 x64 runtime, version 14.44 or newer. The installer is
  `_DSRFix_README/vc_redist.x64.exe` in the core zip.
- About 15 GB of free disk space.

## Install

1. **Back up the game folder.** At minimum, back up `chr`, `map`, `obj`, `parts`, `param`, `mtd`, `shader`, `sfx`, `menu`,
   `event` and `facegen`.
2. Close the game.
3. Run `_DSRFix_README/vc_redist.x64.exe` once.
4. Extract **both** zips into the game folder, for example `...\steamapps\common\DARK SOULS REMASTERED\`.
   The order doesn't matter. Choose **overwrite all**. `DarkSoulsRemastered.exe` should now sit next to
   `dsr_dlaa.dll`, `d3d11.dll` and `dxgi.dll`.
5. Start the game from Steam.

## In game

- **`** (backtick) opens the settings menu. Settings are saved in the `dsr_*.ini` files next to the exe and
  in `dsr_maps/`.
- **F9** toggles DLAA, which is off at start. **F1** toggles screen-space reflections.
- The mod writes `dsr_dlaa.log` and `sl.log` to the game folder. Both are safe to delete.
  `dsr_dlaa.log` grows every session, so clear it now and then.

## Uninstall

1. Delete the mod's files from the game folder:
   - `d3d11.dll`, `dxgi.dll`, `dsr_dlaa.dll`, `nvngx_dlss.dll`
   - `sl.common.dll`, `sl.dlss.dll`, `sl.interposer.dll`
   - every `dsr_*.ini` and the `dsr_maps` folder
   - `dsr_dlaa.log` and `sl.log`
   - `sfx/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx`
2. Restore your backup. Or, in Steam, right-click the game > Properties > Installed Files >
   **Verify integrity of game files**. Steam then restores every vanilla file. Files the mod added stay
   behind but are never loaded.

## Files and credits

- `_DSRFix_README/manifest-core.json` and `manifest-assets.json` list every file with its size and sha256, and
  whether it overwrites a vanilla file or adds a new one.
- NVIDIA DLSS and Streamline runtime files are © NVIDIA Corporation, redistributed under the NVIDIA
  RTX SDK / Streamline licenses.
- Dear ImGui © Omar Cornut (MIT). AMD FidelityFX (SSSR, CAS) © AMD (MIT). MinHook © Tsuda Kageyu (BSD-2).
- Dark Souls Re-Remastered content belongs to its authors. DARK SOULS is © Bandai Namco / FromSoftware.
