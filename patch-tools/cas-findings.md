# AMD FidelityFX CAS sharpening: findings (lane taa-cas, 2026-11-23)

Code: `dlaa-native` branch `taa-cas` (worktree `.wt_cas`), on top of `taa` 9a51a1a. Integration notes:
`dlaa-native/docs/cas-integration.md`. Built DLL, **not installed**: `.wt_cas/release/dsr_dlaa.dll`, md5
`2bb2f70b41a745a2254ade3d103be5a5`. For comparison, the installed DLL's md5 is `2b1f9c5c...`.

## 1. Where the game's post chain ends

| Evidence | Finding |
|---|---|
| `dsr_dlaa.log` "TAA frame" lines | The TAA resolve input is `color=2560x1440 format=26`, i.e. **R11G11B10F, linear HDR before the tonemap**. Its history is HDR too. DLAA (Streamline) takes the same input. |
| `[tonemap] colAdj resources` | `FRPG_Fil_HDR_PBL_ColAdj` (ac68bbad...) reads `t0 2560x1440 R11G11B10F` (the resolved scene), bloom (t1), grain (t2), shafts (t3) and adapted luminance (t5). It writes `rt0 2560x1440 BGRA8`. |
| ColAdj asm (auto-exposure-tonemap-findings.md) | Its output is display-referred: curve, saturate, `pow(1/2.2)`, colour matrix, grain. `o0.a` = Rec.601 luma. |
| Shader binds in the whole log (about 150 sessions) | FxAA2 / FxAA2_High (5f5aaaaa...) **0**, MotionBlurFinal 0, CameraBlur 0, ThruWithDepth 0, BlackBars 2, HDR_Menu 5, ColAdj 150, ResolveTAA 150. |
| ptde-tone.md | The HUD is drawn after ColAdj. |

**Choice: immediately after the ColAdj draw, in place on its render target.**
- It is the last full-screen scene pass. FXAA and motion blur never run in this setup.
- The image is display-referred.
- The HUD, menus, SFX 2D and the mod's ImGui menu are all drawn later, so they stay unsharpened.
- The TAA / DLAA history lives entirely in the HDR R11G11B10F domain, which ColAdj only reads. The sharpened BGRA8
  image can never feed it.
- It works with the game's TAA and with DLAA alike: neither touches ColAdj.

**What I could not prove:** that no other scene-wide draw lands on that target before the HUD. The bind counts make it
very likely, but no RenderDoc capture of the post chain was available. In game, the first run logs
`[cas] first pass: target ... context deferred|immediate`.

## 2. CAS itself (ffx_cas.h 1.20190610, read from source)

- **Sharpness knob:** `CasSetup` turns sharpness into the negative lobe `peak = -1/lerp(8, 5, saturate(s))`.
  - **CAS's own 0 is not off.** It is "default (lower ringing)", lobe -1/8. 1 = "maximum", -1/5.
- **Input space:** "designed to be a linear filter. Running CAS on perceptual inputs will yield over-sharpening". For
  8-bit UNORM, AMD documents squaring in `CasInput` and `sqrt` before the store, as a gamma-2.0 approximation. The game
  writes `pow(x, 1/2.2)` to BGRA8_UNORM, so the pass uses exactly that documented path.
- **Path used:** no-scaling (sharpen only), fp32, AMD's default fast build: 5 taps and the `APrx*` approximate
  rcp/sqrt. CAS_BETTER_DIAGONALS, CAS_SLOW and CAS_GO_SLOWER are all off. The header is included unmodified; only
  `CasLoad` (edge clamp) and `CasInput` are supplied.

## 3. Slider mapping and default

`[CAS] Sharpness` in `dsr_taa.ini`, menu "Sharpening (CAS)", 0..1, live.
- **0** = off. The pass is skipped before any D3D call: no copy, no draw, no state touched. The test checks
  0 vertices / 0 PS invocations.
- **Ramp=0** (default) = the value is AMD's own knob, `CasSetup(s)`, so 1 = AMD's maximum.
  - The catch: anything above 0 starts at AMD's minimum strength, -1/8 (62.5% of the maximum lobe). At 0.05 the
    slider is already at about 64%.
- **Ramp=1** (advanced, user's choice) = lobe `-s/5`, continuous from off. 0.625 = AMD's default and 1 = AMD's maximum.
- **Built-in default: 0.5** (AMD knob, lobe -1/6.5). The TAA-resolved 1440p image is soft, and the game has no
  sharpening of its own. 0.5 sits between AMD's "lower ringing" default and the maximum. That is a moderate, commonly
  used CAS strength that should not ring on the HUD-free scene. **Suggested to the user; the final default is their call.**

## 4. Placement: ruled post-tonemap only (parent session, 2026-11-23)

taa-core's first contract (§5) put CAS inside the TAA draw: on linear HDR (R11G11B10F) before bloom and the tonemap,
on `[TAA] Sharpness`, skipped with DLAA. I built that variant too (`shaders/taa/taa_cas.hlsl`, Reinhard working space).
The parent session ruled for the post-tonemap hook as the **only** path, and the variant is **removed** from the
branch. The reasons:
- CAS is designed for display-referred values. Sharpening linear HDR before bloom amplifies highlights into bloom halos.
- In contract Mode 0 it would overwrite the game's TAA target. Contract §1.2 itself assumes that target becomes next
  frame's history (t1), so the sharpening would compound every frame.
- It would not run with DLAA.

taa-core amends §5 to match; the TAA host draws no CAS pass of its own.

## 5. Test results (`tools/cas_test`, 2026-11-23, RTX 4060 Ti + WARP)

**`cas_test`: 130/130 on HW, 130/130 on WARP. `cas_hook_test`: 5/5 on both.**
- `cas_hook_test` runs the real tonemap.cpp hook on a deferred context with the tonemap module idle:
  - one pass per ColAdj draw (none for a second draw without a re-bind, none for a HUD program);
  - the output equals `cas::Apply`'s;
  - the game's PS / RTV / viewport are bound again;
  - Sharpness 0 is picked up live.
  - Not covered: the DLL hooks re-entering from the pass's own binds, and the game itself.
- BGRA8_UNORM:
  - noise, edges, gradient and photo-like images at 97x61 (edge clamping);
  - sharpness 0.05 / 0.5 / 1, both ramps;
  - matches an independent CPU transcription of ffx_cas.h (bit tricks included) within **1 LSB**, HW and WARP;
  - alpha is exact; the image is actually sharpened.
- Sharpness 0 issues no work (0 vertices / 0 PS invocations) and leaves the target byte-identical. The game's RTV,
  viewport, VS, PS t0/b0 and topology are restored.
- The live ini path works: absent → 0.5; 0 → off; 0.75 → on; -3 → off; file removed → default.
- **`_SRGB` targets are rejected.**
  - A linear-path variant matched on WARP (≤ 1 LSB). On NVIDIA it was off by up to 0.016 linear / 19 LSB, at pixels
    the lobe drives to near black, where the sRGB encode is steep.
  - The game's target is UNORM, so the variant was dropped rather than shipped unverified. It is skipped and logged.

**GPU time, copy + CAS draw** (fastest of 12 batches of 20). DARK SOULS II was running on the same GPU:

| | 1920x1080 | 2560x1440 |
|---|---|---|
| Final run | 0.044 ms | 0.073 ms |
| Range over all runs | 0.044-0.058 ms | 0.073-0.097 ms |

- One series of runs had the GPU down-clocked to 780 MHz (max 3105) and read up to 0.229 ms at 1440p; that tracks
  the clock.
- WARP times (3-7 ms) are not meaningful.
- The number to watch in game is the `[prof]` row with the GPU otherwise idle.

Menu harness:
- `menu_harness_real` 17/17.
- `menu_harness` (stub) 68 pass / 3 fail. The same 3 fail on the unmodified burg40 build: the `preset.fog` 'Shafts'
  checks against the user's current `dsr_vol.ini`.

## 6. Not done / to check in the game (nothing installed)

1. The HUD and menus stay unsharpened; there is no double pass; the `[cas] first pass:` line reads 2560x1440,
   format 87.
2. The look at 0.5 vs 1, Ramp 0 vs 1; no ringing on grain or the fog at 1.
3. With DLAA on and off.
4. The GPU time in game (`[prof]`), with the GPU idle apart from DSR.
