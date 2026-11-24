# DSR exposure and tonemapping: what the game does, and adding modern auto exposure and GT7

Date: 2026-11-22. This is analysis only. Nothing was built or installed, and no files were changed outside this doc.

## TL;DR

- **DSR already has eye adaptation, but it is clamped to about one stop.** In most map rows of the per-map ToneMapBank, `minAdaptedLum` is 0.1 and `maxAdapredLum` is 0.2, with a key of 0.18. Exposure is computed as `key / clamp(avgLum, min, max)`, so it can only move between 0.9× and 1.8×. In practice the game behaves like fixed exposure with a small nudge in dark areas.
- **A modern auto exposure option is very feasible.** It fits the existing DLL with low risk. The best route is a DLL replacement for the one tonemap pixel shader (`FRPG_Fil_HDR_PBL_ColAdj`). It would read our own histogram-metered exposure and keep everything else in the pass the same. Vanilla stays the default (`Mode=0`).
- **The GT7 tonemapper fits into the same replacement shader.** Polyphony's published sample is MIT-licensed and short. It needs a Rec.709 to Rec.2020 conversion and a calibration gain, and it should be SDR-only for now.
- **Gate 0, before writing any code:** a small runtime capture of the tonemap pass constants. A few register meanings below are inferred from assembly and need a live check.

## 1. The live chain (verified)

Each filter shader's DXBC hash was checked against the `Pixel shader bound:` lines in `dsr_dlaa.log`:

| Shader | Hash (DXBC bytes 4..20) | Bound in log |
|---|---|---|
| FRPG_Fil_SampleLumInitial | ff230612b5d9c2e5f1f8013345b6d72b | yes (88) |
| FRPG_Fil_SampleLumFinal | 3046ad5daff286c36dd855a334dfca20 | yes |
| FRPG_Fil_CalcAdaptedLum_PBL | d8c03cc52b1a115bd59476a09c582f3b | yes |
| FRPG_Fil_HDR_PBL_ColAdj (final tonemap) | ac68bbadfa6bb64ba08b383cc33ac017 | yes |
| FRPG_Fil_BrightPassFilter / Bloom / DownScale4x4 | f7e5e42b… / dbab53bb… / d1165889… | yes |
| FRPG_Fil_HDR_PBL, HDR_ColAdj, CalcAdaptedLum (non-PBL) | 1025fb00… / b22a6f6f… / 517e23fe… | **never** |
| FRPG_Fil_HDR_Menu | 8873c221… | yes (5, menus) |

This is the classic DX9 "HDRLighting" design: measure luminance, adapt over time, then tonemap.

1. **SampleLumInitial** takes 9 taps on a downscaled scene (offsets `cb0[22..30]`). For each tap it scales the colour by `cb0[56].z * cb0[56].w`, computes Rec.709 luma, and averages `ln(max(luma, 1e-4))`.
2. **SampleLumFinal** takes 16 taps on the 4×4 result and outputs `exp2(avg)`. The result is the **geometric mean** of scene luminance, with no centre weighting and no highlight or shadow rejection.
3. **CalcAdaptedLum_PBL** computes `adapted = prev + (cur − prev) · (1 − 2^(−0.029146 · cb0[54].x))`, with prev in t0 and cur in t1. If the result is NaN it falls back to 0.25.
   - The rate constant is hard-coded, so `cb0[54].x` must be the CPU's time term (likely dt × adaptSpeed). This is inferred.
   - The adapted value sits in a ping-ponged 1×1 texture.
4. **HDR_PBL_ColAdj** is the final tonemap (asm reading; I trust this more than the .fxh comments, which disagree with it):
   - `scene = max(t0, 1e-6) + lerp(cb56.x, cb71.y, sat(t1.a)) · t1.rgb + cb56.y · t3.rgb`. This adds bloom (t1, with a near/far blend) and light shafts or star (t3) **before** exposure.
   - `E = cb54.x / (clamp(t5@(0.5,0.5), cb56.z, cb56.w) + 1e-4)`. Here cb54.x is the key and t5 is the adapted luminance.
   - A `switch (uint)cb57.x` selects the curve:
     - **0** is Hable/Uncharted 2 filmic, with A..F in cb55.xyzw and cb54.zw, and white point W in cb54.y.
     - **1** is luminance Reinhard.
     - **2** is extended Reinhard (white = cb54.y).
     - Any other value outputs **magenta** (no spare slot to reuse).
   - `saturate`, then `pow(1/2.2)` (pure gamma, not sRGB), then a colour-adjust 3×4 matrix (cb62..64, from ToneCorrectBank brightness, contrast, saturation and hue).
   - Then an overlay blend with a noise or grain texture (t2 at v1.zw, weight cb68.x).
   - Output `o0.a` = Rec.601 luma, presumably for FXAA.

### Who else reads the adapted luminance

- **728 of 1989 FlverPBL pixel shaders and 28 of 63 SfxPBL shaders** sample a 1×1 texture at (0.5, 0.5). This was counted in the original bundles; it is a heuristic match. This is `ReverseToneMap` (FRPG_Common_Tonemap.fxh), which multiplies emissive or glow by `clamp(L, …) / middleGray` so that glows keep a constant on-screen brightness whatever the exposure. The lit-shader copy has its own clamp (`gFC_AdaptParam` c89, `InverseToneMapEnable` c91, ToneMapBank `inverseToneMapMul = 3`).
- **BrightPassFilter** thresholds the *raw* scene (cb11.x and cb71.x, with a depth-based near/far blend), not the exposed one. Bloom is then exposed along with the scene in ColAdj. This is vanilla behaviour and is fine to keep.

### What the maps actually ask for (ToneMapBank, all 11 DrawParam bundles)

Most common rows (key / min / max / speed):

| Rows | grayKey | minAdaptedLum | maxAdaptedLum | adaptSpeed | Exposure range |
|---|---|---|---|---|---|
| 330 | 0.18 | 0.10 | 0.20 | 1 | 0.9–1.8 (1 stop) |
| 100 | 0.18 | 0.04 | 0.20 | 1 | 0.9–4.5 (2.3 stops) |
| 66 | 0.18–0.21 | 0.10 | 0.25 | 1–3 | 0.72–1.8 (1.3 stops) |

A few rows are odd, for example m12 rows 7–26 have a denormal in grayKey, and some unused slots are all zeros. The parser layout is consistent (48-byte rows), so these look like stale editor data and are excluded above. We still assume the ToneMapBank fields map to cb54.x and cb56.zw; that is inferred and gate 0 confirms it.

**Conclusion:** the vanilla system is meant as an art-directed fixed exposure with a gentle lift in the dark, not real eye adaptation. That is a good reason to keep it as the default and add a modern mode alongside it.

## 2. Modern auto exposure: design

### Where it plugs in

The DLL already has everything needed:

- `CreatePixelShaderHook` stores a hash for every PS.
- `PSSetShaderHook` can see each bind.
- `DrawHook` exists.
- The device runs at feature level 12_1.

**Recommended approach: substitute the tonemap PS.**

1. When `ac68bbad…` is bound and `[Exposure] Mode=1` or `[Tonemap] Curve>0`, bind our own pixel shader instead. It is an HLSL rewrite of the 227-line asm above, with the same inputs, constants and output, plus:
   - an extra SRV (our 1×1 exposure texture, in a free slot such as t6 or t7);
   - a small extra cbuffer (b1) for mode, curve, EV compensation and the GT7 gain.
2. Our shader computes `E` from our texture with **no** game clamp. Everything else stays as it was: bloom, shafts, colour adjust, grain and the alpha luma.
3. We don't need to edit the game's cbuffer, its shader bundle, or the 756 lit and SFX shaders.

**Glow consistency (optional):** after CalcAdaptedLum_PBL draws, copy `key / E` into the game's adapted-luminance render target. `ReverseToneMap` in lit and SFX shaders then tracks our exposure within their own c89 clamp. Outside that clamp, glows under-compensate a little. They get somewhat brighter in very dark scenes, which is arguably fine. Fixing that fully means a c89 override in the lit shader patch (a follow-up, if anyone notices).

**Mode=0 must be bit-exact vanilla.** No substitution, no copy.

### Metering (compute, before the tonemap draw)

1. Input is the ColAdj t0 scene colour (post-TAA HDR, R11G11B10), with bloom left out.
2. Build a **log2 luminance histogram** at ¼ resolution, with 128 bins over roughly −10..+6 EV relative.
3. Use **centre weighting** (a Gaussian or ellipse, `MeterCenterWeight`).
4. Take a **percentile mean**: discard the bottom 50% and top 5%, as in UE's `LowPercent` / `HighPercent`. This stops a bonfire or the sky driving exposure.
5. Compute the target as `E_t = key / L_meter · 2^EVComp`, clamped to `[MinEV, MaxEV]`. The key defaults to the map's own `cb54.x`, so each map's art direction carries over.
6. Use **asymmetric temporal smoothing** in EV space with QPC dt: brightening (leaving a cave) is faster, around 3 EV/s, and darkening is slower, around 1 EV/s. Add an optional small deadband so it doesn't "breathe".
7. Cost: one 1440p→360p read, a 128-bin `InterlockedAdd` histogram and a 1-thread reduce. That is well under 0.1 ms on the 4060 Ti.

The default target should land near vanilla in typical lit scenes. Then switching modes in places like Firelink or the Burg looks similar, and the difference shows up where it should: Blighttown, the Tomb of the Giants, the Depths, and doorways into the sun.

### Proposed ini (`dsr_tonemap.ini`, live re-read like `dsr_rc.ini`)

```
[Exposure]
Mode=0            ; 0 = vanilla (default, bit-exact), 1 = histogram auto exposure
EVComp=0.0
MinEV=-2.0        ; relative to vanilla's fixed point
MaxEV=3.0
LowPercent=50
HighPercent=95
CenterWeight=0.5
SpeedUp=3.0       ; EV/s when brightening
SpeedDown=1.0     ; EV/s when darkening
Debug=0           ; 1 = histogram + meter overlay
[Tonemap]
Curve=0           ; 0 = vanilla (map-selected Hable/Reinhard), 1 = GT7
GT7Gain=0         ; 0 = auto-match vanilla mid-grey, else manual
```

## 3. GT7 tonemapper

**Source:** Polyphony Digital's SIGGRAPH 2025 course talk, "Driving Toward Reality: Physically Based Tone Mapping and Perceptual Fidelity in Gran Turismo 7" (Yasutomi, Suzuki, Uchimura). The course page links `gt7_tone_mapping.cpp`, which is **MIT** licensed (`Copyright (c) 2025 Polyphony Digital Inc.`, v1.0, 2025-08-10). BeamNG has shipped it since 0.39. Porting it is a direct C++→HLSL translation.

How it works:

1. **Curve (`GTToneMappingCurveV2`).** The defaults are alpha 0.25, midPoint 0.538, linearSection 0.444 and toeStrength 1.28, with peak = 2.5 for SDR.
   - Below midPoint there is a smoothstep-blended power toe.
   - From midPoint to 0.444·peak the curve is the identity.
   - Above that is an exponential shoulder `kA + kB·exp(kC·x)` up to the peak. The join is C1-continuous.
2. **Chroma handling.**
   - Apply the curve per channel ("skewed" RGB).
   - Separately, take the skewed result's ICtCp intensity together with the *original* chroma. Fade that chroma out between 98% and 116% of peak.
   - Blend the two results 40% / 60%. This keeps saturated lights from hue-shifting or going flat, and lets very bright light desaturate to white naturally.
3. **SDR output.** Clamp to 2.5 and multiply by 0.4 to get 0..1. The sample assumes SDR 1.0 is 250 nits, with input `1.0 = 100 cd/m²`.

**Changes needed for DSR:**

- **Gamut:** convert Rec.709 to Rec.2020 before the curve and back after, then clamp. The sample works in linear Rec.2020.
- **Units and calibration:** DSR's exposed scene `E·x` is in arbitrary units.
  - Map it with `fb = GT7Gain · E·x`.
  - Auto mode solves for the gain so that GT7 output at exposed mid-grey matches the vanilla curve's output. The DLL can evaluate the vanilla Hable or Reinhard curve on the CPU from the captured cb54/cb55 values.
  - Without this, people would compare GT7 to vanilla on brightness instead of on curve shape.
- **Keep the game's post chain after it:** `pow(1/2.2)`, the colour-adjust matrix, the grain overlay and the alpha luma. That keeps the game's brightness slider, per-map colour grading and FXAA working.
- **Cost:** about three RGB↔ICtCp conversions with PQ `pow` per pixel. That should be a fraction of a millisecond at 1440p. If not, bake it into a 32³ 3D LUT in log space, rebuilt by the DLL when the parameters change.
- **HDR output is out of scope for now.** The sample also has an HDR mode (250 to 10,000 nits), but that needs a 10-bit or FP16 PQ swapchain and UI paper-white handling. It is a possible later step.

Curve and exposure are independent switches: you can run GT7 with vanilla exposure, auto exposure with the vanilla curve, or both.

## 4. Risks and unknowns

1. **Register semantics are inferred** (cb54.x as key, cb56.zw as clamp, cb57.x as mode, A..F placement), as is the ToneMapBank→register mapping.
   - **Gate 0:** a recon build logs, once per second, cb0[54..57], cb0[62..64] and cb0[71] at the ColAdj draw, plus a readback of the t5 value, and the adapted RT's format and size.
   - Look at Firelink, a cave and Blighttown.
   - This also tells us which curve each map uses (if the maps are on Hable, GT7 auto-gain needs A..F).
2. **Menu and HDR_Menu path:** don't substitute there. It uses a different hash, so nothing happens by default.
3. **Integration with other work:** `core.cpp` is shared by the RC, volumetrics and PCSS sessions.
   - The new module (`src/tonemap*.cpp`, `shaders/tonemap/`, `dsr_tonemap.ini`, log tag `[tonemap]`) should live on its own branch or worktree.
   - It needs only a small hook: one line in `PSSetShaderHook` and one in `DrawHook`.
   - The volumetric fog and SSSR passes write into the scene before this point, so they are metered automatically.
4. **Native TAA mode (DLAA off)** doesn't matter here. ColAdj is the game's own pass, downstream of either AA path.

## 4b. Gate 0 build + ExposureEV (2026-11-22)

- **Branch and build:** branch `tonemap` in `dlaa-native/.wt_tonemap`, cut from 93e6956 (the source of the installed DLL d83fcf9c), commits 0995bb0 and e025da5. DLL md5 **76afecfb**, not installed. The module is `src/tonemap.cpp` plus `include/tonemap.h`, with four one-line hooks in core.cpp. Ini is `dsr_tonemap.ini`; log tag `[tonemap]`.
- **Recon (`Recon=1`)** logs this once per LogSeconds:
  - draws per frame for each pass;
  - the bound resources (formats and sizes);
  - for ColAdj: the curve, key, W, A..F, clamp, bloom and shaft weights, the decoded adapted value, the resulting E (and whether the adapted value is at the min or max clamp), and the display value for scene grey and for the metered mean;
  - the adapt pass's time term and the measured and previous adapted values;
  - the lumInit colour scale and the bright-pass threshold.
- **`ExposureEV` (−4..+4, live):** this is a top-level adjustment applied after the game has worked out its exposure. At the ColAdj draw only, cb0 is swapped for a copy whose c54.x (the key) is multiplied by 2^EV. The copy is made on the GPU with CopyResource, and only register 54 is filled from the CPU snapshot; the game's cb0 is restored after the draw. Because E = key / clamp(adapted), this scales whatever exposure the shader and the loaded ToneMapBank produce, adaptation included. With EV at 0 nothing is swapped. Notes:
  - Bloom, light shafts and glows scale with it, which is the right behaviour for a top-level adjustment.
  - Menus use HDR_Menu and are not affected, so brightness can jump when a menu opens while EV is not 0.
  - On a deferred context without driver command lists, the swap is skipped and counted as failed. The log line `driver command lists:` shows which case applies.

## 4c. GT7 curve build (2026-11-22)

- **Commit** 62a240d on branch `tonemap` (`.wt_tonemap`), cut after a fast-forward to replay-perf 4856152. DLL md5 **7e5c40c6**, not installed.
- **Substitute program:** `shaders/tonemap/coladj.hlsl`, compiled to the generated header `g_tmColAdjPS.h`.
  - It uses the same slots, $Globals and signatures as ac68bbad, plus a b1 cbuffer.
  - Its Curve 0 path matches the shipped asm instruction for instruction, and its Rec.709 luma constants are bit-copied from it.
- **`tools/tonemap_test`** checks the following:
  - Curve 0 is bit-exact against the shipped .fpo on the RTX 4060 Ti and on WARP: 630/630 cases, memcmp on RGBA32F.
  - A negative control.
  - GT7 on the GPU against the CPU reference in `include/gt7.h`.
  - It also prints the curve table.
- **In game:** Curve=0 binds nothing. Curve=1 swaps the PS and b1 for the ColAdj draw only, then restores them.
- **Ini keys:** `Curve`, `GT7PeakNits`, `GT7PaperWhiteNits`, `GT7MatchMidGrey`, `GT7Gain`, `GT7Blend`. All are live.
- **Auto gain:** it matches GT7 grey at exposed = key to the vanilla curve at key. It is solved from the game's unscaled cb0. For the logged Hable curve at key 0.18 it comes to 1.13.
- **Result compared with vanilla:**
  - GT7 is 0.3–1.8 stops darker below −2 stops.
  - It is about 0.1–0.2 stops brighter from +1 to +4.
  - It clips at about +4.2 stops, against +4.5 for vanilla.
- **GT7 constants are reconstructed from the published algorithm.** They still need a diff against the MIT sample.

## 5. Suggested phases

1. **Gate 0:** recon logging, then confirm the constants (about half a day).
2. **P1:** replacement ColAdj PS with Mode=0 and Curve=0. It must be **pixel-identical** to vanilla (A/B screenshot diff), which proves the rewrite is correct.
3. **P2:** histogram auto exposure, plus the debug overlay and live ini.
4. **P3:** GT7 curve, with auto-gain calibration.
5. **P4 (optional):** glow consistency (adapted-RT copy, then the c89 override), the LUT bake, and HDR output.

## Sources

- [SIGGRAPH 2025 Physically Based Shading course page (slides + code)](https://blog.selfshadow.com/publications/s2025-shading-course/)
- [GT7 tone mapping sample (MIT)](https://blog.selfshadow.com/publications/s2025-shading-course/pdi/supplemental/gt7_tone_mapping.cpp)
- [PDI slides](https://blog.selfshadow.com/publications/s2025-shading-course/pdi/s2025_pbs_pdi_slides.pdf)
- [BeamNG tone mapping docs (GT7 adoption)](https://documentation.beamng.com/modding/lighting/tonemapping/)
- [GTPlanet: BeamNG using GT7 tone mapping](https://www.gtplanet.net/beamng-drive-is-using-gran-turismo-7s-hdr-tone-mapping-technology-20260803/)
- Local: `dlaa-native/analysis/shaders/FRPG_Fil_*.fpo` (disassembled), `dlaa-native/reference/dsr-shader-mods/source/` (QLOC .fxh), `param/DrawParam/*` + `paramdef/` (ToneMapBank, ToneCorrectBank).
