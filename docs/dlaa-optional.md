# DLAA as an optional component (branch `dlaa-optional`, 2026-11-23)

Base: `player-lit` 834849e (DLL 983bde94). Built DLL: **cbb221fa** (`release/dsr_dlaa.dll.md5`).

NVIDIA DLAA stays in `dsr_dlaa.dll` behind `dsr_dlaa.ini [DLAA] Enabled`. It was not removed, because the frame
ordering in core.cpp (the TAA draw capture, command-list split, jitter and effects order) grew around it.
With `Enabled=0`, nothing DLAA-specific runs.

## What is skipped with `[DLAA] Enabled=0`

| Item | Before (983bde94) | Now |
|---|---|---|
| Streamline (`sl.interposer.dll` signature check, LoadLibrary, `slInit` with verbose logging, DLSS plugin + `nvngx_dlss.dll`, `slSetD3DDevice`) | loaded and initialised at every launch | **not loaded at all**. The log says `DLAA is off ([DLAA] Enabled=0): Streamline not loaded...`. No `sl.log` is written. |
| Full-motion-vector compute pass (`mvec`, one 8x8 dispatch at full resolution) | ran every frame | runs only when DLAA evaluates, or when the SSSR FFX denoiser reads it (`sssr::WantsFullMotion()`). The user's SSSR (mirror rays `TraceVariant=3` + `Filter=1` roughness blur) does not use it, so it is skipped. The log says `Full motion vectors skipped: ...` once. |
| DLAA output texture, `slDLSSSetOptions` / `slEvaluateFeature`, the post-TAA split | already skipped when off | unchanged |

These keep running because the TAA and the effects need them:

- **The command-list split at the TAA draw (`SplitCommandList`)** places the effects and the new TAA before the
  draw.
- **The camera constants** feed the jitter matcher and the effects.
- **The device and swapchain hooks** carry Present, the menu and the ini reloads.
- **`ForceVsync`**.

The no-Streamline path is the one AMD/Intel GPUs already used (`taa_hosttest` covers it).

## Measured savings

- **GPU, per frame:** a `[prof]` table from an earlier session in the live `dsr_dlaa.log` (DLAA off, "Native TAA
  mode", 2560x1440) shows `ours: mvec` at **0.10 ms/frame** (0.101 to 0.103 over five windows). The new DLL does
  not run this pass with the user's SSSR settings.
  - An in-game `[prof]` after-number is still pending: it needs the install.
- **Startup:** Streamline is not loaded.
  - With the old DLL and DLAA off, `slInit` still ran NVIDIA's `nvngx_update.exe` (OTA updater) and the NGX
    feature loader, about 2.5 s into init according to the test's `sl.log`.
  - In `taa_hosttest --effects` with the `sl.*` DLLs present, the full test run took 15.3 to 16.5 s with 983bde94
    and 11.3 to 12.8 s with cbb221fa (3 runs each).
  - The test uses `UpgradeSwapchain=1`, so part of that gap is Streamline's present proxy. The user runs
    `UpgradeSwapchain=0`.
  - In-game launch time was not measured.
- **CPU per frame:** nothing measurable was expected. With Streamline loaded but DLAA off, no `sl*` calls ran per frame.

## Re-enabling DLAA

Set `dsr_dlaa.ini [DLAA] Enabled=1` (or pick **NVIDIA DLAA (optional)** in the menu's Anti-aliasing preset), then
restart the game.

- **Restart needed:** `slInit` has to run before the game's device and swapchain exist, so there is no lazy init.
- **F9:** switches DLAA and the TAA in game only when DLAA was on at launch. Otherwise it logs
  `F9: DLAA was off at launch, so Streamline is not loaded; set [DLAA] Enabled=1 and restart.`
- **Behaviour with `Enabled=1`:** identical to before. `taa_hosttest --dlaa` passes 4/4: DLAA evaluates, frames
  from 2 on are jittered, full motion vectors are used, and the new TAA stays out.

## Menu changes (`src/menu/menu_catalog.cpp`; ids and ini keys unchanged)

- **Anti-aliasing preset:** New TAA (`dlaa.Enabled=0`, `taa.Mode=1`) / Vanilla TAA (`0`, `0`) / NVIDIA DLAA
  (optional) (`dlaa.Enabled=1`).
- **`[DLAA] Jitter` and `JitterBoundary`:** now in the **TAA** group. They drive the new TAA's jitter.
- **`ForceVsync`:** now in **Display**. The tooltip no longer blames DLAA.
- **"DLAA (optional, NVIDIA)" group:** last in the category. It holds Enabled, the Streamline present proxy and the
  DLSS jitter flips. `JitterFlipX/Y` only feed the DLSS constants.
- **Developer > Pipeline:** EffectsWithoutDlaa ("Run the mod's effects", advanced), SplitCommandList,
  FullMotionVectors and MaxFeatureLevel. The tooltips say these serve the effects and the TAA.
- **Hotkeys:** the F9 row says it needs DLAA on at launch. The F7/F8 rows no longer say "DLAA".

## Tests (offline; scratch folders, never the game root)

| Test | Result |
|---|---|
| `taa_hosttest`, Enabled=0, `sl.*` present | 18/18, Streamline not loaded |
| `taa_hosttest --effects`, `sl.*` present | 18/18, mvec skipped (default SSSR = blur) |
| `taa_hosttest --effects`, `dsr_sssr.ini Filter=0` (denoiser on) | 18/18, mvec runs (no skip line) |
| `taa_hosttest --effects`, no `sl.*` | 18/18 |
| `taa_hosttest --dlaa`, `sl.*` present | 4/4, Streamline initialised, DLAA evaluates jittered with full motion vectors |
| baseline 983bde94 `--effects` | 18/18, `Streamline initialized` despite Enabled=0 (the old behaviour) |
| `menu_harness_real` | 17/0 |

**Real-game path.** The user's game already ran without Streamline's present proxy (`UpgradeSwapchain=0`). The DXGI
factory and swapchain hooks, Present, and `InitializeDevice` install the same way with or without Streamline (core.cpp
exports). A diff of the stand-in logs, old vs new with DLAA off, shows only these differences:

- the Streamline lines;
- the mvec skip line;
- the `slUpgradeInterface failed` line, which is now gone;
- frame-timing noise in the `[rc]` / `[vol]` lines.

Still, this is the first real-game run of the DLL with Streamline absent.

Not covered offline, so check in game:

1. **Normal play with DLAA off:** the log has `Streamline not loaded` and `Full motion vectors skipped`. Reflections,
   GI, AO and fog look as before.
   Also check: the menu opens (backtick); the log has `ForceVsync=1: presenting with SyncInterval 1`; two-sided sun
   shadows, the player light, CAS and the per-map profiles still work.
2. **Menu:** the Anti-aliasing preset shows **New TAA**. Opening the DLAA group and the Developer > Pipeline rows
   works.
3. **SSSR with the FFX denoiser** (`Filter=0` or a non-mirror `TraceVariant`): the reflections still reproject in
   motion. The mvec pass must run, so the log must have no skip line and no `[sssr] no full motion vectors`.
4. **DLAA on:** `Enabled=1` and a restart, then F9 off/on. DLAA must look as before.

## For the lead

- **Follow-up, not done here:** stale "needs DLAA on" comments remain in `rc.h`, `sssr.h`, `vol.h`, and the
  `dsr_sssr.ini` / `dsr_vol.ini` templates. The `[vol]` configured log line also says "fog and Debug views need
  DLAA F9". All of these predate `EffectsWithoutDlaa`.

- **Code default:** the default for `Enabled` (code and fresh-ini template) is still **1**. The user's file has 0.
  Whether a fresh install should default to 0 is a separate call.
- **Merge with `lightbank-editor`:** the core.cpp changes are four small hunks: a `g_streamlineSkipped` global, an
  early return in `EnsureStreamline`, the mvec gate in `EvaluateDlaa`, and the F9 log text. There are also comment
  lines in the `LoadConfig` template. The menu changes are confined to the AA rows, the hotkey rows, the Developer
  DLAA rows and `preset.aa`.
