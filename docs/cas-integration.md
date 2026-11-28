# CAS sharpening: integration notes (lane taa-cas, branch `taa-cas`)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

Findings and reasoning: `dsrr shader mod/cas-findings.md`. This page is what `taa-core` needs to merge.

**Placement ruling (parent session, 2026-11-23):** CAS runs **only** after the final tonemap
(FRPG_Fil_HDR_PBL_ColAdj), before the HUD, with no `core.cpp` change. The ini is `dsr_taa.ini [CAS] Sharpness`.
The in-TAA-draw variant from the earlier contract §5 (`shaders/taa/taa_cas.hlsl`) is **dropped**, for three reasons:
- CAS is designed for display-referred values. On linear HDR before bloom it would amplify highlights into halos.
- In Mode 0 it would write into what is probably the vanilla history, so the sharpening would compound every frame.
- It would not run with DLAA.

taa-core amends contract §5 to match. The host `taa.cpp` must not draw a CAS pass of its own.

## Files

| What | Where |
|---|---|
| Module | `include/cas.h`, `src/cas.cpp` (new) |
| Shader | `shaders/cas/cas.hlsl` + AMD's `shaders/cas/ffx/ffx_a.h`, `ffx_cas.h` (unmodified, MIT, FidelityFX-CAS 1.20190610); `py -3 shaders/cas/compile.py` -> `shaders/cas/generated/g_casVS.h`, `g_casGamma2PS.h` (committed) |
| Hook | `src/tonemap.cpp` + `include/tonemap.h`, 17 additive lines, see below. **No `core.cpp` change.** |
| CMake | `src/cas.cpp` in `dsr_dlaa`; targets `cas_test` and `cas_hook_test` (EXCLUDE_FROM_ALL, `bin/test`), in a block after `burg40_fakegame` |
| Menu | `src/menu/menu_catalog.cpp`: `kTaaIni`, `kCasRamp`, and rows `cas.Sharpness` / `cas.Ramp` in `kAA` ("Anti-aliasing & Upscaling"), group "Sharpening", in a `// ----- CAS ... // ----- end CAS` block after the DLAA rows; `docs/menu-settings.md` section `dsr_taa.ini [CAS]` |
| Ini | `dsr_taa.ini [CAS] Sharpness` (0..1, built-in default 0.5; the user decides) and `Ramp` (0/1, default 0). Live: the file's write time is checked every 15 presents. The file may be absent; the module never writes it. `[TAA]` is untouched, and taa-core's keys live there. |

## The hook (`tonemap.cpp`, all marked `cas::` / `casColAdj` / `casContext_`)

1. `Configure`: `cas::Configure(root, log)`. `OnPresent`: `cas::OnPresent()` (first line).
2. `OnPSSetShader`: before the `g_enabled` early return, `t_binding.casColAdj = cas::Active() && hash == ColAdj`. This
   is skipped while `cas::InPass()`, and it is tracked even when the tonemap module is idle (Recon=0, neutral settings).
3. `DrawScope` ctor, first lines: when `casColAdj` is set for this context, remember `casContext_` and clear the flag.
4. `~DrawScope`, last lines: `cas::AfterColAdj(casContext_)` (after the GT7 / bloom restores), then clear the flag
   again, because the GT7 restore re-binds ColAdj through the hook. Result: one pass per ColAdj draw.

## The pass

`CopySubresourceRegion` of the ColAdj RTV's texture into a scratch SRV texture, then one `Draw(3,0)` into the same RTV.
- Full-target viewport, no blend, no depth. Alpha (ColAdj's luma) passes through.
- AMD's documented UNORM gamma-2.0 path: square in `CasInput`, `sqrt` on the store.
- The context state is captured and restored with `D3D11State`. The references are then dropped, because a held back
  buffer blocks ResizeBuffers.
- The constants are an IMMUTABLE buffer, recreated only when sharpness or size changes. There is no Map or
  UpdateSubresource on the deferred context.
- Sharpness 0 returns before any API call.
- Supported view formats: R8G8B8A8 / B8G8R8A8 / B8G8R8X8 UNORM and R10G10B10A2 UNORM. Anything else is skipped and
  logged once (`_SRGB`, float, MSAA, mip > 0).
- Logs:
  - `[cas] configured: ...` on change;
  - `[cas] first pass: target WxH format ... context deferred|immediate`, once;
  - a pass count every 3600 presents.

Mapping:
- `Ramp=0`: the slider is AMD's `CasSetup` sharpness, lobe `-1/lerp(8,5,s)`. So 0+ = AMD's "lower ringing" -1/8,
  and 0.05 is already 64% of the maximum. 1 = AMD's maximum -1/5.
- `Ramp=1`: lobe `-s/5`, continuous from off. 0.625 = AMD's -1/8 and 1 = -1/5.

## Tests (exit 0 = pass)

```
cmake --build build --config Release --target cas_test cas_hook_test
bin\test\Release\cas_test.exe           (and: cas_test.exe warp)
bin\test\Release\cas_hook_test.exe      (and: cas_hook_test.exe warp)
```

**`cas_test`** (header lists every check):
- 4 images, sharpness 0.05 / 0.5 / 1, both ramps, BGRA8_UNORM: an independent CPU transcription of ffx_cas.h (APrx bit
  tricks included) within 1 LSB; alpha exact; the image is sharpened.
- Sharpness 0: 0 vertices / 0 PS invocations, target byte-identical.
- `_SRGB` skipped.
- The game's RTV / viewport / VS / PS t0 / b0 / topology restored.
- Live ini: absent → 0.5, 0 → off, 0.75 → on, -3 → off, removed → default.
- The mapping constants.
- GPU ms at 1080p / 1440p (reported).

**`cas_hook_test`**: the real `tonemap.cpp` + `cas.cpp`, ColAdj hash bind → `DrawScope` → draw on a **deferred**
context with the tonemap module idle:
- exactly one pass, including a second draw without a re-bind and a HUD program;
- the output equals `cas::Apply`'s;
- the game's PS / RTV / viewport bound again;
- Sharpness 0 picked up live via `tonemap::OnPresent`;
- another program gives no pass.
- Not covered: the DLL's own hooks re-entering from the pass's binds (the `cas::InPass` guard), and the game.

Results 2026-11-23, RTX 4060 Ti, final run (GPU shared with a running DARK SOULS II):
- `cas_test` 130/130 on HW and 130/130 on WARP; `cas_hook_test` 5/5 on both.
- 0.044 ms at 1920x1080 and 0.073 ms at 2560x1440 (copy + draw, fastest of 12 batches of 20).
- Earlier runs with the GPU down-clocked to 780 MHz read up to 0.229 ms at 1440p.

Menu harnesses:
- `menu_harness_real`: 17/17.
- `menu_harness` (stub): 68 pass, 3 fail. The same 3 fail on the unmodified base `.wt_burg40`: the `preset.fog`
  'Shafts' checks against the user's current `dsr_vol.ini`.

## Build

Frozen, **not installed**: `.wt_cas/release/dsr_dlaa.dll`, md5 `2bb2f70b41a745a2254ade3d103be5a5`
(`release/dsr_dlaa.dll.md5`).

## Not verified

- Nothing has run in the game: HUD unsharpened, no double pass, deferred context, DLAA on / off, the look, `[prof]` time.
- "Nothing scene-wide is drawn between ColAdj and the HUD" rests on the log: FxAA2, MotionBlurFinal, CameraBlur and
  ThruWithDepth were never bound in about 150 sessions; BlackBars twice, a cutscene letterbox drawn after CAS.
- The first in-game run's `[cas] first pass:` line confirms the target (expected 2560x1440, format 87).
