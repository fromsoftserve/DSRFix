# DLAA and Streamline removed (2026-11-28)

Supersedes `dlaa-optional.md` (2026-11-23, which kept DLAA behind `[DLAA] Enabled`; see git history).

## Why

- DLAA went through NVIDIA Streamline / DLSS, so the mod's hook path depended on an NVIDIA runtime.
- With DLAA on, it cost about 6 ms a frame (perf audit 2026-11-28, `[prof]`); turning it off fixed the frame rate.
- Without Streamline the mod needs only D3D11 (feature level 11_0 or newer), so AMD and Intel cards can run it.
  Only NVIDIA has been tested so far.

## What changed

| Area | Before | Now |
|---|---|---|
| Core DLL | `dsr_dlaa.dll`, exports `DSRDLAA_*` | `dsrfix.dll`, exports `DSRFIX_*` (`src/dsrfix.def`, `include/proxy_api.h`) |
| Proxies | `d3d11.dll` / `dxgi.dll` load `dsr_dlaa.dll` | load `dsrfix.dll` |
| Config | `dsr_dlaa.ini [DLAA]` | `dsrfix.ini [Core]`: Jitter, SplitCommandList, FullMotionVectors, JitterBoundary, ForceVsync, MaxFeatureLevel, Effects |
| Migration | | if `dsrfix.ini` is missing, it is written from the old `[DLAA]` values (`EffectsWithoutDlaa` -> `Effects`); `dsr_dlaa.ini` is left in place and never read again |
| Log | `dsr_dlaa.log`, `sl.log` | `dsrfix.log` |
| Streamline | `sl.interposer.dll` + `sl.common.dll` + `sl.dlss.dll` + `nvngx_dlss.dll`, interface upgrade, `slInit` | gone. The Present hook sits on the native swap chain |
| DLAA evaluate | `EvaluateDlaa`: effects, DLSS evaluate, post-TAA split | `EvaluateEffects` (core.cpp): RC, AO, SSSR, fog at the TAA point, then the TAA constants |
| Hotkeys | F9 toggled DLAA | F9 unused. F10 jitter, F7 split, F8 full motion vectors, F6 jitter boundary are unchanged |
| Menu | AA preset had an "NVIDIA DLAA" option; DLAA group; `dlaa.*` ids | AA preset New TAA / Vanilla TAA; ids `core.*`; new row `core.Effects` |
| SSSR debug views 4/7/8/9 | drawn into the DLAA output by a compute pass (`DrawPost`, `CSRaw`) | drawn into the TAA input like the other views |
| Full motion vectors | built for DLAA or the SSSR FFX denoiser | built only when the SSSR FFX denoiser reads them |
| Build | `third_party/include` + `bin/x64` Streamline SDK, runtime copied to `bin/` | no Streamline dependency. The SDK was moved to `<game>/_DSRFix_backup_20261128/streamline_sdk/` |

## Behaviour change: camera history reset

The TAA camera history used to reset on every frame in the native (non-DLAA) path, so the motion-vector,
SSSR denoiser and RC merge reprojection always saw a fresh history. It now resets only on F6 / F7 / F8 / F10
and when the TAA target size changes (`g_resetCamera`, consumed once in `BuildConstants`).
To check in game: pan the camera and look for ghosting or trails on edges and reflections.

## Verified offline (2026-11-28)

- Build clean: `dsrfix.dll`, both proxies, `menu_harness_real`, `menu_harness`, `taa_hosttest`.
- `menu_harness_real` 18/18. `menu_harness` (stub) 84 passed / 10 failed, the same 10 vol/AO/RC fixture failures as
  the pre-change baseline (c880e5a).
- `taa_hosttest` (the game's own `FRPG_Fil_ResolveTAA` bytecode, real `dsrfix.dll` and proxies, no Streamline
  files present): 18/18 with `Effects=0` and 18/18 with `--effects`. The log shows "Present hooked", the split
  command list and "Effects ran before the game TAA", and no shader compile errors.
- That run caught a regression from the removal: the shared SSSR shader lost its `RWTexture2D O` declaration along
  with `CSRaw`, so the history pack, env and blur kernels failed to compile. Fixed before deploy.

Not verified offline: everything in game (look, camera-pan ghosting, vsync, menu draw, per-effect timing).
