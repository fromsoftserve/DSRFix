# DSRFix by FSS — 1.0 pre-alpha 4

A rendering overhaul for DARK SOULS: REMASTERED. It adds:
- path-traced-style GI (radiance cascades) and ambient occlusion
- screen-space reflections, planar reflection fixes and volumetric fog
- PCSS and point-light shadows
- a jittered TAA with CAS sharpening, plus PTDE-style tone, bloom and depth of field
- skin SSS, wetness and foliage sway
- per-area profiles and an in-game settings menu

It also restores the Prepare to Die look on Re-Remastered assets.

**Pre-alpha:** expect bugs. Some features are still being checked in game.

## What's new since 1.0 pre-alpha

**Only the core zip changed in pre-alpha 4.** The assets zip is the same as pre-alpha 3's.
- Coming from pre-alpha 3: install the new core zip only.
- Coming from pre-alpha or pre-alpha 2: install the new core zip *and* the pre-alpha 3 assets zip.

### 1.0 pre-alpha 4

- **The settings menu now opens with Home.** It used to be the backtick key, which is a different key (or missing)
  on many non-US keyboards. An old `Hotkey=192` in `dsr_menu.ini` is moved to Home automatically. The GI on/off key,
  which used to be Home, is now unbound; GI can still be turned on and off in the menu.
- **New ambient occlusion mode: LVF-AO** (layered visibility field), now the default (`[AO] Enabled=3`). It
  combines screen-space AO for nearby contact shadowing with a far field traced through the GI's voxel grid, so
  large structures can occlude each other even when the occluder is off screen. GTAO and CORTAO are still in the
  menu.
- **Fix: lighting ghost behind your character.** With GI on, ground uncovered behind a moving player (or while
  the camera orbits) could briefly take on the character's lighting and trail behind them.
- **New default settings.** The shipped settings and every menu default (what "reset" goes back to) are now the
  tuned set from testing. Highlights:
  - LVF ambient occlusion
  - PCSS soft shadows, 2x sun shadow resolution, far-cascade cache
  - the GT7 tone curve with slightly higher saturation, auto exposure between -2 and +2 EV
  - finer volumetric fog, autofocus depth of field, the PTDE bonfire look
  - the player's light on
- **Saturation slider** (Tone & Exposure > Colour). It works with every tone curve; 1 = vanilla.
- **Sun direction offsets** (Shadows > Sun direction). They turn the area's dynamic sun shadows by a number of
  degrees in elevation and heading. Baked lighting stays as it is.
- **Two-sided alpha casters** (Shadows > Two-sided casters). Leaves, foliage cards and grates can also cast shadows
  from their back faces. Off by default.
- Volumetric fog no longer treats Oolacile Sanctuary as an area without a sun.

**Known issue:** with the LVF far field on, some walls and building fronts are darker than they should be. If it
bothers you, set Ambient Occlusion > LVF-AO > Far field radius to 0, or pick another AO mode.

### 1.0 pre-alpha 3

- **Boss hero lights.** Ornstein, Smough and the Stray Demon (Northern Undead Asylum) now carry a soft light of their
  own, like the player's, so they read well in dark arenas.
  - It sits in front of the boss, where they are looking, and turns with them.
  - It is scaled to the boss's size: Ornstein, Smough and the much larger Stray Demon each get their own size,
    strength and reach.
  - The colour is fixed and less saturated than firelight.
  - It goes out when the boss dies.
  - Bonfires use the same effect and keep their vanilla light.
  - Settings are the `BossLight*` keys in `dsr_rc_trace.ini`; `BossLight=0` turns it off. More bosses can be added
    with the `BossLightNpc*` lists.
- Assets: `param/GameParam/GameParam.parambnd.dcx` gives those bosses the light. Both
  `sfx/FRPG_SfxBnd_CommonEffects*.ffxbnd.dcx` files raise that light's reach; DSRfix sets bonfires back to vanilla.
- The shipped settings are the tuned ones from the test runs: area profiles (`dsr_maps/`), lights, GI, fog,
  tone and menu defaults.

### 1.0 pre-alpha 2

- NVIDIA DLAA / Streamline removed. The mod now only needs a DirectX 11 (feature level 11_0) GPU; tested on NVIDIA only so far.
- `dsr_dlaa.dll` is now `dsrfix.dll`, and its settings moved to `dsrfix.ini`. F9 is gone; use the menu's Effects toggle.
- New CORTAO ambient occlusion mode, a faster alternative to GTAO.
- Anti-aliasing presets are now New TAA and Vanilla TAA.
- Diagnostics, probes and tracers are off by default, so the log stays small and there are no periodic captures.

## Two downloads, both required

| package | where | contents |
|---|---|---|
| `DSRFix-<ver>-core.zip` | GitHub release | The mod's own files: `dsrfix.dll`, the `d3d11.dll` / `dxgi.dll` loaders, `dsrfix.ini` and every `dsr_*.ini`, `dsr_maps/` area profiles, the patched shader bundles (`shader/`) and materials (`mtd/`), and the VC++ runtime installer |
| `DSRFix-<ver>-assets.zip` | Nexus Mods | Every texture, model, map, param and effects file that differs from an unmodded install: `chr`, `map`, `parts`, `obj`, `param`, `sfx`, `menu`, `event`, `facegen`. This includes the Dark Souls Re-Remastered content the mod is built on, so no other mod is needed |

## Requirements

- DARK SOULS: REMASTERED on Steam, current version.
- A **DirectX 11 GPU** (feature level 11_0 or newer) with a current driver. The mod no longer uses NVIDIA
  Streamline / DLSS, so it is meant to run on AMD and Intel cards too, but so far it has only been tested on NVIDIA.
- Microsoft Visual C++ 2015–2022 x64 runtime, version 14.44 or newer. The installer is
  `_DSRFix_README/vc_redist.x64.exe` in the core zip.
- About 15 GB of free disk space.

## Install

1. **Back up the game folder.** At minimum, back up `chr`, `map`, `obj`, `parts`, `param`, `mtd`, `shader`, `sfx`, `menu`,
   `event` and `facegen`.
2. Close the game.
3. Run `_DSRFix_README/vc_redist.x64.exe` once.
4. Extract **both** zips into the game folder, for example `...\steamapps\common\DARK SOULS REMASTERED\`.
   The order doesn't matter. Choose **overwrite all**.
   Updating from a build older than the rename? Delete `dsr_dlaa.dll`, `sl.common.dll`, `sl.dlss.dll`,
   `sl.interposer.dll`, `nvngx_dlss.dll` and `sl.log`; they are no longer used. Keep `dsr_dlaa.ini` until the
   first start: the mod copies its settings into the new `dsrfix.ini`, then it can go too. `DarkSoulsRemastered.exe` should now sit next to
   `dsrfix.dll`, `d3d11.dll` and `dxgi.dll`.
5. Start the game from Steam.

## In game

- **Home** opens the settings menu (it was backtick before pre-alpha 4; the key can be changed in `dsr_menu.ini`). Settings are saved in `dsrfix.ini` and the `dsr_*.ini` files next to
  the exe, and in `dsr_maps/`.
- **F1** toggles screen-space reflections.
- The mod writes `dsrfix.log` to the game folder. It is safe to delete and grows every session, so clear it
  now and then.

## Uninstall

1. Delete the mod's files from the game folder:
   - `d3d11.dll`, `dxgi.dll`, `dsrfix.dll`
   - `dsrfix.ini`, every `dsr_*.ini` and the `dsr_maps` folder
   - `dsrfix.log`
   - from older builds, if still there: `dsr_dlaa.dll`, `nvngx_dlss.dll`, `sl.*.dll`, `dsr_dlaa.log`, `sl.log`
   - `sfx/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx`
   - If you use other param mods: this mod replaces `param/GameParam/GameParam.parambnd.dcx`, so restore yours after
     uninstalling, or re-apply your edits on top of this one while it is installed.
2. Restore your backup. Or, in Steam, right-click the game > Properties > Installed Files >
   **Verify integrity of game files**. Steam then restores every vanilla file. Files the mod added stay
   behind but are never loaded.

## Files and credits

- `_DSRFix_README/manifest-core.json` and `manifest-assets.json` list every file with its size and sha256, and
  whether it overwrites a vanilla file or adds a new one.
- Dear ImGui © Omar Cornut (MIT). AMD FidelityFX (SSSR, CAS) © AMD (MIT). MinHook © Tsuda Kageyu (BSD-2).
- Dark Souls Re-Remastered content belongs to its authors. DARK SOULS is © Bandai Namco / FromSoftware.
