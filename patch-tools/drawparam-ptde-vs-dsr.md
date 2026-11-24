# PTDE vs DSR DrawParams: what differs, why, and how to convert

Date: 2026-11-22. Analysis only: nothing was written to either game folder and nothing was installed. Paramdex XMLs were already on disk (`D:\download\DSMapStudio-1.11.1.hotfix3\Assets\Paramdex\DS1` and `DS1R`), so nothing was downloaded.

Work folder: `dsrr shader mod\drawparam_compare\` (scripts, raw params, disassembly, diffs, staging output).

## Summary

**The parameters are not the main problem. The engine around them changed.** Across the rows that the same map parts actually use, the DSR values are hand-retuned PTDE values: most fields are the same, and where they differ there is no global constant (log-ratio spread 0.4 to 1.0). The large systematic differences come from five engine-side changes. These are read from the shaders and decoded from the DLL's runtime cbuffer captures in `dsr_dlaa.log`:

| # | Engine change in DSR | Evidence | Effect |
|---|---|---|---|
| 1 | **Exposure is metered on linear HDR luminance.** PTDE metered gamma-space LDR colour. | asm for both games; 12,385 captured DSR frames | The same scene reads about `L^2.2` lower. DSR's min/max window ([0.025 to 0.1], [0.04 to 0.2]) sits far above the real scene (median 0.0096), so the adapted luminance is **pinned at minAdaptedLum in 97% of the captured frames** (12,019 Gate-0 recon frames from modded sessions, mostly Firelink/Burg/Parish). DSR's exposure is a constant `key/min`: there is effectively no auto exposure. This is the "avg/max luminance differ greatly" effect. |
| 2 | **Exposure moved from every material shader (PTDE `ToneMap_FS`: `sat(col·c135.x/c135.y)`, a linear gain with a hard clip in gamma space) into post.** DSR applies `key/L` to linear HDR, then the Hable curve (A..F = 0.1, 0.3, 0.1, 0.25, 0.02, 0.3, W = 4, hard-coded on the CPU), then `pow(1/2.2)`. | asm, capture | PTDE had no tone curve. Hable at W=4 puts exposed 0.18 at 0.068, so DSR needs about ×2.37 (+1.24 EV) more linear gain to hit the same mid-grey. |
| 3 | **Bloom moved into linear pre-exposure space and gained a hidden ×0.16** (`m_dbgBloomStrengthMultiplier`). The threshold is compared with the raw pre-exposure linear scene and the bright pass saturates at 1. | capture: `bloomW = bloomMul/100 × 0.16` holds exactly in every logged set (for example 70% gives 0.112) | The same bloomBegin/bloomMul mean very different things. The DSR threshold no longer follows exposure. |
| 4 | **LightBank colours are linearised on the CPU:** `((c/255)·(a/100))^2.2`. The hemisphere ambient is also ×1.5 (`m_dbgAmbientStrength`). | every distinct logged value matched against all bank rows (`match_captures.py`, `out/capture_matches.txt`): HemAmbCol 85/85 = `1.5·lin(c·a)`, SpcLightCol 35/38 and EnvDifMapMulCol 40/43 = `lin(c·a)` (the rest are transition blends) | Single-term lights round-trip exactly through DSR's gamma. Ambient is 1.5^(1/2.2) = **1.20× brighter** for the same param. |
| 5 | **IBL comes from baked GI probes (HDR, GGX mips + DFG LUT), scaled by `gFC_LightProbeParam.x`.** PTDE used legacy RGBD-ish 8-bit cubes decoded as `rgb/a`, with no roughness mips. | asm, armor-specular-findings | Cube content and scale are not a DrawParam. EnvLightTexBank rows are **byte-identical** in both games. |

Also found: **DSR fog colour is linearised on the CPU, but the shader lerps fog after `pow(1/2.2)`, in gamma space.** DSR fog is therefore `(c·a)^2.2` instead of PTDE's `c·a`, which is far darker. For example, m15 fog `[150,140,120,15]` gives 0.0048 in DSR against 0.088 in PTDE. All 28 distinct logged FogCol values are `lin(c·a)`; FogCol.w = `degRotW/100` (max fog amount) in all 28. This looks like a QLOC port bug, and the DrawParam can compensate for it exactly.

### Conversion formulas, PTDE → DSR

Notation: `c` = colour field (0..255), `a` = alpha/intensity field (%). `G = 2.368`, the Hable gain at display-linear 0.18 (`tonemodel.hable_gain`). `EV` = the DLL's `ExposureEV` that stays on top.

| Group | Formula | Confidence |
|---|---|---|
| ToneMap window | `min_d = min_p^2.2`, `max_d = max_p^2.2` | **High** that this is the right fix (linear vs gamma metering is in the asm). Exact if DSR scene radiance ≈ PTDE's^2.2. |
| ToneMap key | `key_d = G · key_p^2.2 / 2^EV` | **Medium**: exact for the exposure term, approximate for the curve (G varies 2.37 to 2.57 over display 0.1 to 0.5). |
| adaptSpeed | `speed_d = speed_p · 30/fps` (÷2 at 60 fps). `0.874390/0.029146 = 30.000`: DSR baked PTDE's 1/30 s into a per-frame constant with no dt. | **Medium**: PTDE's c54.x was not captured. It must contain dt, otherwise PTDE would adapt 84% per frame. |
| Bloom threshold | `T_d = (T_p · s / E_p)^2.2` (%: ×100), with `E_p = key_p/(clamp(L_g,min_p,max_p)+0.001)` at the reference scene `L_g = 0.0096^(1/2.2)`, and `s = c135.y` (assumed 1) | **Low to medium**: exact at the reference exposure only, because PTDE's threshold moved with exposure. |
| Bloom strength | `bloomMul_d` solved numerically (`convert.bloom_weight`) so that a just-white source adds the same display-space halo over a 0.3 background. It comes out at roughly 5 to 15× PTDE's %. | **Low**: kernel shapes are CPU constants (c38..c52) and were not compared. Tune by eye. |
| Hemisphere ambient (`col*_u/_d`) | RGB = PTDE; `colA_d = colA_p / 1.5^(1/2.2) = 0.832·colA_p` | **High** for this term on its own. |
| Spec light `_s` | copy PTDE unchanged (`lin(c·a)` captured; `(c·a)^2.2` then `pow(1/2.2)` is the identity for one term) | **Medium** |
| Directional lights 0..2, angles | copy PTDE unchanged | **Low**: no dir-light constant was captured, and DSR's 96 `*_HemDir3*` programs are the *legacy PTDE path* compiled for DX11 (`DL_FREG_092..097` names, no linearisation, in-shader `ToneMap_FS` `sat(col·c135.x/c135.y)`). How DSR's CPU feeds c92..c97/c135 to them is unknown. |
| envDif/envSpc colours | RGB and A = PTDE (optionally `colA × 2^(−ibl_ev/2.2)`); keep DSR's cube ids | **Low**: the probe content and `LightProbeParam.x` are unknown. **The `light` group as a whole is therefore Low**: QLOC rebalanced ambient vs probe (e.g. a10 row 0: hemisphere colA_u 10 → 100 while envDif 400 → 300), so the converted rows lean on the probe term. |
| Fog colour | `colA' = 100`, `c'_i = 255·((c_i/255)·(a/100))^(1/2.2)`; distances and `degRotW` copied | **Medium to high**: asm + capture, assuming PTDE's c103 = `c·a` unlinearised. |
| LightScattering | copy PTDE. `LsSunColor` is the unlinearised `c·a/100` (captured `6, 3.529, 1.882` = `[255,150,80]×600%`), used in gamma space as in PTDE. | **High** |
| ToneCorrect | copy PTDE; keep DSR's `sfxMultiplier`. The matrix is applied after gamma in both games. | **High** |
| Shadow | copy PTDE colour/density/angles. The shader raises `(1−col·fade·sdw)` to `cb0[101].z` (probably 2.2), so it round-trips. Keep DSR's distances (DSR uses 4 cascades; PTDE's 40 m `endDist` would break them). | **Medium** |
| Dof, LensFlare(Ex), PointLight | copy PTDE | **Medium/low**: DSR's point lights are clustered GGX with its own falloff (`attenuation`, `falloffMode`), and PTDE's dwindle mapping wasn't traced. No filter or SFX program in either game is a lens-flare pass, so LensFlare(Ex)Bank is consumed CPU-side (sprites); not traced. |
| EnvLightTex, Lod | keep DSR's (identical, or perf-only) | n/a |

**A caution for the summed result.** PTDE adds ambient, env and direct light in gamma space. DSR adds them in linear space and applies gamma once, and `(a+b)^(1/2.2) < a^(1/2.2)+b^(1/2.2)`. Mixed lighting is therefore darker in DSR even when every term is matched. No DrawParam can fix this exactly; it is a shader change, and partly the reason the hand-tuned DSR values tend to be larger.

## 1. Data and method

- `extract.py`: DSR bundles from `param\DrawParam`; PTDE from dvdbnd via `/param/DrawParam/aXX_DrawParam.parambnd` (no `.dcx`; `souls_io.PtdeArchive`). Both games have the same 11 bundles and the same file names (m15 has `m15_1_*`, and each area has an `sXX_LightBank`).
- `paramlib.py` parses PARAM with the Paramdex defs (DS1 for PTDE, DS1R for DSR).
  - Layout differences: **ToneMapBank** bloom fields went from s8 to **s16**, and `inverseToneMapMul` was added (40 → 48 bytes). **ToneCorrectBank** added `sfxMultiplier` (32 → 36). Every other bank has the same layout.
  - DSR's a99 and default bundles still use transitional rows: ToneMap is 44 bytes (s16 bloom without `inverseToneMapMul`) and ToneCorrect is 32. The parser handles both.
- `diff.py` produces the raw id-to-id diff: `out/diff_all.csv` (6,053 differing fields), `out/field_summary.csv` and `out/drawparams_both.json` (full dump of both games). DSR adds rows 64+ ("…_1" copies) in several banks and re-points map parts to them, so an id-to-id diff is misleading.
- `match_captures.py` checks the CPU transforms against every distinct captured lit-cbuffer value (`out/capture_matches.txt`).
- `refs.py` collects the row ids every MSB part references in both games (`out/used_rows.json`), and pairs **the same part name** in the PTDE and DSR MSBs (`out/part_pairs.json`).
- `diff_eff.py` produces the **effective diff**: each PTDE row against the DSR row the same parts use, weighted by Collision parts, since collisions select the active DrawParam set. Output: `out/eff_pairs.csv` and `out/eff_field_summary.csv`.
- Shaders: `extract_shaders.py` disassembles everything with d3dcompiler_47 into `drawparam_compare/shaders/`. That covers PTDE `FRPG_Filter`, `FRPG_Sfx`, `FRPG_Flver_fpo`/`vpo` (SM3), plus the DSR `Filter_DX11`, `Deferred`, `SfxPBL`, `FlverPBL_vpo` and the **vanilla** `FlverPBL_fpo` from `metal_roughness_patch/original/`.
- Runtime truth: the DLL's existing Gate-0 `[tonemap]` capture lines (49,712) and the `[vol]` lit-cbuffer lines in `DARK SOULS REMASTERED\dsr_dlaa.log`. These were read only.

Coverage gaps: the effective diff skips `sXX_LightBank` (no MSB references; the converter maps it id-to-id), `EnvLightTexBank` (identical anyway) and `LodBank`. Weighting is by Collision parts. Whether map pieces render with their own light/fog ids was not verified (MapPiece counts are in `part_pairs.json`).

## 2. Effective differences (same parts, Collision-weighted)

Full table: `out/eff_field_summary.csv`. Main points:

| Bank.field | % of weight that differs | PTDE median → DSR median (mean) | Notes |
|---|---|---|---|
| ToneMap.minAdaptedLum | 64% | 0.10 → 0.05 (0.104 → 0.065) | DSR lowered it to about 0.4×, still far above the linear scene |
| ToneMap.maxAdapredLum | 26% | 0.25 → 0.25 | |
| ToneMap.grayKeyValue | 44% | 0.18 → 0.18; changed rows ×1.11 | Firelink/Burg 0.19–0.2 → 0.25 |
| ToneMap.bloomBegin / Far | 42% / 46% | 57 → 50 / 30 → 17 | thresholds lowered |
| ToneMap.bloomMul | 33% | 40 → 35 | then ×0.16 in the engine |
| ToneMap.adaptSpeed | 9% | 3 → 3 | |
| LightBank.colA_u / colA_d (hemisphere) | 66% / 62% | 20 → 30 / 10 → 25 (×1.5–2.5) | on top of the engine ×1.5 |
| LightBank.envDif_colA | 68% | 100 → 129 (mean 120 → 137) | |
| LightBank.envSpc_colA | 59% | 100 → 100 (mean 117 → 97) | |
| LightBank.colA_0 (main dir light) | 31% | 70 → 80 | |
| PointLightBank.colA / dwindle | 57% / 36–44% | 150 → 100 median, dwindleBegin 0.5 → 1.0 | |
| FogBank.colA | 43% | 80 → 82 (mean 71 → 85) | does not offset the ^2.2 darkening |
| ShadowBank.endDist / fadeBeginDist / fadeDist / shadowVolumeDepth | 92–96% | 40 → 350 / 20 → 99999 / 10 → 99999 / 10 → 1000 | cascaded shadow maps replaced PTDE's single map |
| ShadowBank.calibulateFar | 65% | 5 → 0 | |
| DofBank.farDofMul / nearDofMul | 47% / 30% | 27 → 50 / 40 → 60 | |
| LightScattering.sunA | 25% | 150 → 150 (mean 222 → 269) | |
| ToneCorrect.* | 1–13% | ≈ same | |
| EnvLightTexBank, LensFlareExBank | 0% | identical in all areas (EnvLightTexBank: raw row bytes identical too; files differ only by 3 header/name bytes) | |

Ratios are never consistent: changed rows' log-ratio SD is ≥ 0.3 almost everywhere. **There is no per-field `DSR = k × PTDE`.** The systematic factors are the engine changes in the summary.

## 3. Shader math, side by side

### 3.1 Material output and exposure

PTDE (`FRPG_Phn_*`, 1285/1301 Flver programs and 40 Sfx, source label `ToneMap_FS`, FRPG_Sfx_Pre.fxh:416):
```
lit_g   = albedo_g*(lerp(HemD,HemU,n.y*.5+.5) + envDif(N)*c86*sdw) + spec_g*envSpc(R)*c87*sdw    // all gamma space
lit_g   = fog/scatter(lit_g)                                                                      // gamma
out_enc = saturate(lit_g * c135.x / c135.y)          // c135 = gFC_ToneMap: x = exposure, y = encode range
```
DSR (`FRPG_Phn_*_HemEnv`, vanilla):
```
alb_l = pow(tex*DifMapMulCol, 2.2); spc_l = pow(sat(tex*SpcMapMulCol), 2.2)                 // explicit linearisation
lit_l = alb_l*lerp(HemD,HemU,..) + [alb_l*probeDif(N)*EnvDif*LPx + probeSpc(R, mip)*EnvSpc*LPx*DFG]*sdw^k + GGX point lights
g     = pow(lit_l, 1/2.2); g = lerp(g, FogCol, fog); g = scatter(g);  out_l = pow(g, 2.2)       // fog+scatter kept in gamma
```
Exposure is not applied here (`gFC_ToneMap` is unused). Textures are sampled UNORM and linearised by hand, which is why the gamma-space fog/scatter round-trip is there: QLOC kept PTDE's gamma-space fog. PTDE being gamma space is an inference: SM3 bytecode can't show sRGB sampler state. The support for it is that DSR's port hand-linearises exactly these inputs and that PTDE saturates the output into an 8-bit target. Confidence: high.

### 3.2 Luminance metering and adaptation

| | PTDE | DSR |
|---|---|---|
| Measure | `SampleLumInitial`: 9 taps of `col·c56.z·c56.w` (decode: undoes exposure and encoding), mean of `ln(luma)`; `SampleLumFinal`: `exp(mean)`. The **geometric mean of gamma-space luma**. | Same programs, `c56.zw = (1,1)` (captured), on a linear RGBA16F scene. The **geometric mean of linear luma** ≈ `L_g^2.2`. |
| Adapt | `CalcAdaptedLum`: `tgt = key/(clamp(L,min,max)+0.001)`; `E += (tgt−E)(1−2^(−0.87439·c54.x))`. It adapts the **exposure**. No GPU program reads the result back: the CPU feeds it into c135.x (assumed). | `CalcAdaptedLum_PBL`: `A += (L−A)(1−2^(−0.029146·adaptSpeed))`, per frame with no dt. It adapts the **luminance**. The clamp and key are applied in ColAdj: `E = key/(clamp(A,min,max)+1e-4)`. |
| Captured | n/a | `c54 = (adaptSpeed, min, max, key)`, raw ToneMapBank values. Measured L: p5/50/95 = 0.0013/0.0096/0.031. Gamma-equivalent: 0.05/0.12/0.21, which is right inside PTDE's [0.1, 0.25] window. |

The adapted value sits at the min clamp in 11,685 of 12,019 frames. This is why DSR's min/max look "wrong" next to PTDE's. They are in a different space, and the shipped DSR values were not converted (0.1 → 0.04 is a token change; 0.1^2.2 would be 0.0063).

### 3.3 Final composite

- **PTDE `HDR_ColAdj`:** `x = sat(scene·c56.z) + lerp(c56.x, c71.y, depthRate)·bloom + c56.y·shaft`, then the 4×4 colour matrix (ToneCorrect), then grain overlay (c68). There is no curve and no gamma: everything is already display gamma.
- **DSR `HDR_PBL_ColAdj`:** `x = scene_l + lerp(bloomW, farBloomW)·bloom_l + shaftW·shaft`, then `·E`, then the Hable curve (switch `cb57.x`: 0 Hable / 1 Reinhard / 2 extended Reinhard), then `sat`, `pow(1/2.2)`, the matrix and grain.
- **Captured DSR values:** curve 0, Hable `(0.1, 0.3, 0.1, 0.25 | 0.02, 0.3)`, W 4, `shaftW ∈ {0,1}`. The DLL's GT7 swap (Curve=1) replaces only the curve.

### 3.4 Bloom

- **Bright pass** (same structure in both): `T = lerp(nearBegin, farBegin, depthRate(bloomNearDist, bloomFarDist))`, `bp = max(c−T, 0)/(1−T)`. In DSR the result is saturated.
- **PTDE** thresholds the exposed, encoded gamma scene, so the threshold moves with exposure.
- **DSR** thresholds the raw pre-exposure linear scene, so `bloomBegin = 60` means linear radiance 0.6. That is about display 0.9+ after the typical ×5–10 exposure, which is why QLOC lowered thresholds.
- **Weights:** PTDE is `bloomMul/100` added in display space. DSR is `bloomMul/100·0.16` added before `·E` and the curve.
- **Blur:** 16-tap `Bloom` and `Star` kernels with CPU weights (c38..c52) in both games; not compared.

### 3.5 IBL and cubemaps

- **PTDE:** `texCUBE(s11, N)`, `rgb/a × c86` (diffuse) and `texCUBE(s12, R)`, `rgb/a × c87 × specmap` (specular). These are 8-bit cubes with a divide-by-alpha HDR decode, no mip/roughness selection, and the result is added in gamma space. The cubes come from the EnvLightTexBank slots (LightBank `envDif`, `envSpc_0..3` ids).
- **DSR:** `t11` irradiance at N (lod 0) × `EnvDifMapMulCol × LightProbeParam.x`, plus `t12` at the dominant direction with `mip = (LP.w−1) + 1.2·log2(rough) − 2`, × `EnvSpcMapMulCol × LP.x ×` the split-sum DFG LUT (t9) × a horizon term. The probes are the baked GI probes (`GI_EnvSpc_mXX…`). No alpha decode: HDR float. Captured `EnvDifMapMulCol` = `lin(c·a)`; for example `[255,170,140,300%]` gives `(11.21, 4.595, 2.998)`.
- **What is not known:** `LightProbeParam.x` and the probes' absolute radiance relative to PTDE's decoded cubes. The IBL conversion is therefore copy-plus-free-EV (`--ibl-ev`), not a derived number.

## 4. Converter

`drawparam_compare/convert.py` writes **only** to `drawparam_compare/staging/param/DrawParam/` and refuses any other target.

- **Source rows:** for every DSR row, the PTDE source row is the one the same MSB parts use (the dominant pair, Collision-weighted for screen-wide banks). If no part uses the row it falls back to the same id. DSR-only rows are left alone, and so are PTDE filler rows (zero key).
- **Preserved and clamped:** DSR-only fields (`inverseToneMapMul`, `sfxMultiplier`, the shadow cascade distances, the cube ids) are kept. Values are clamped to the paramdef min/max and the field type. Short a99/default rows are handled.
- **Self-test:** `--identity` rebuilds all 11 bundles byte-identical to vanilla (checked). Every staged file is re-parsed.
- **Options:** `--groups tonemap,bloom,light,fog,scatter,tonecorrect,shadow,dof,lensflare,pointlight`, `--exposure-ev` (the EV the DLL keeps adding; key ÷ 2^EV), `--fps`, `--x-ref`, `--ibl-ev`, `--ptde-encode`.
- **Source rows (detail):** see the row-sourcing note under the test area below.
- **Runs done:** `staging/` = recommended groups (4,588 fields), `staging_all_groups/` = all groups (13,098 fields). See "Staged output" below.

### Test area: a10 (B0 = Depths, B1 = Undead Burg, B2 = Firelink)

Rows were identified by matching the captured `c54` sets: Firelink `(3, 0.025, 0.08, 0.25)` = row 20 (3,317 frames, median L 0.0138); Burg `(3, 0.035, 0.15, 0.25)` = row 10.

| m10 row | field | PTDE | DSR vanilla | proposed |
|---|---|---|---|---|
| ToneMap 20 (Firelink) | grayKeyValue | 0.20 | 0.25 | 0.0687 |
| | minAdaptedLum | 0.10 | 0.025 | 0.00631 |
| | maxAdapredLum | 0.25 | 0.08 | 0.0474 |
| | adaptSpeed | 3 | 3 | 1.5 |
| | bloomBegin / Far | 60 / 50 | 0 / 5 | 11 / 7 |
| | bloomMul / Far | 30 / 50 | 0 / 10 | 203 / 466 |
| ToneMap 10 (Burg) | key / min / max | 0.19 / 0.10 / 0.15 | 0.25 / 0.035 / 0.15 | 0.0613 / 0.00631 / 0.0154 |
| | bloomBegin / Mul (near, far) | 80/40, 60/50 | 80/40, 60/50 | 23/498, 12/511 |
| Light 20 (Firelink, from PTDE 20) | colA_u / colA_d (hemisphere) | 10 / 0 | 30 / 30 | 8 / 0 |
| | colA_0 | 150 | 100 | 150 |
| | envDif_colA / envSpc_colA | 150 / 150 | 125 / 25 | 150 / 150 |
| Fog 20 (Firelink) | col RGBA | 90,110,110,80 | 100,100,80,78 | 144,157,157,100 |
| | fogEndZ / degRotW | 70 / 20 | 2500 / 58 | 70 / 20 |

**Firelink display model** (`tonemodel.py`; scene parity `c_lin = c_g^2.2`; display value for gamma input c_g):

| c_g | PTDE | DSR vanilla | DSR vanilla + EV2 | proposed |
|---|---|---|---|---|
| 0.10 | 0.139 | 0.168 | 0.352 | 0.117 |
| 0.20 | 0.278 | 0.378 | 0.702 | 0.261 |
| 0.30 | 0.417 | 0.577 | 0.925 | 0.416 |
| 0.45 | 0.626 | 0.805 | 1.000 | 0.624 |
| 0.60 | 0.835 | 0.956 | 1.000 | 0.787 |

In Burg, vanilla DSR is about 15% darker than PTDE and the proposed values land within about 0.05 (0.003 at c_g 0.3).

Under parity, the current `ExposureEV=2` badly overexposes. Since the user set it by eye, the real DSR scene is darker than parity. That is plausible: summing lights in linear space, the darker fog and the baked probes all darken it. With the converted window, adaptation is live again, so a uniform scene-radiance difference cancels out inside the window. Run with `--exposure-ev 2` if EV2 stays in the ini (it divides the key by 4). Better: set `ExposureEV=0` when testing converted params.

**These model tables are circular.** They assume the same scene parity used to derive the formula, so they only check the Hable-gain fit; no PTDE luminance was measured. The real prediction is in the exposure: at Firelink the proposed E is 4.9, against 10 for vanilla DSR and about 40 as the game runs today (vanilla × ExposureEV=2). That is about 1 EV below vanilla and 3 EV below the current setup. If DSR's scene really is darker than parity, the live adaptation window absorbs part of it, but expect the converted set to look darker than what you play with now. **Question for the lead: why is ExposureEV=2?** If it was set by eye to match PTDE, that is direct evidence of a scene-radiance gap and should become `--exposure-ev 2` (key ÷ 4) or a scene-side fix.

Row sourcing: screen-wide banks (ToneMap, Fog, Scatter, ToneCorrect, Dof, Shadow, LensFlare) take the PTDE row by Collision parts; per-drawable banks (LightBank, PointLightBank) by all parts. 126 DSR rows are fed by more than one PTDE row (`out/source_ambiguity.csv`, with shares). Example: Burg LightBank row 10 is sourced from PTDE row 16 (210 objects) over PTDE row 10 (208 parts incl. map pieces), with 74 more from row 17.

**The bloom and IBL values are a starting point, not a result.** They are the lowest-confidence numbers.

**Staged output:**
- `drawparam_compare/staging/param/DrawParam/`: the **recommended first test**, groups `tonemap,fog,scatter,tonecorrect`, `--exposure-ev 0` (set `ExposureEV=0` in the ini for it). Changes: `out/proposed_values.csv` (4,588 fields).
- `drawparam_compare/staging_all_groups/param/DrawParam/`: every group, EV 0. Changes: `out/proposed_values_all_groups.csv` (13,098 fields). It includes the Low-rated `light`, `bloom` and `pointlight` groups; use it as a reference.

## 5. What a DrawParam can't express (needs a shader or DLL change)

1. **The tone curve.** PTDE is a linear gain with a hard clip in gamma space; DSR's Hable(W=4) is CPU-hard-coded. Matching PTDE needs a "PTDE curve" in the DLL's ColAdj substitute: `out = sat(pow(x·E, 1/2.2))` with `E` from a gamma-space meter. The GT7 path shows the substitution works.
2. **Metering space.** The ^2.2 window conversion assumes the shape of the scene histogram is preserved. An exact match means metering `pow(luma, 1/2.2)` like PTDE (a one-line change in the DLL's own meter).
3. **Summing lights in gamma vs linear space** (ambient + IBL + direct). Inherent to the DSR shaders.
4. **The bloom ×0.16** (`m_dbgBloomStrengthMultiplier`, settable with `dsr_dbgvars.py`), the pre-exposure bloom placement, the saturating bright pass and the blur kernel weights.
5. **IBL:** baked GI probes vs legacy cubes, `LightProbeParam.x`, `m_dbgAmbientStrength` 1.5 (affects the hemisphere; whether it also feeds `LP.x` is unknown), GGX mips/DFG vs PTDE's single-mip `rgb/a` cubes.
6. **The fog gamma bug.** The param workaround above is exact but uses up colA headroom (colA is fixed at 100). The cleaner fix is in the shader or CPU.
7. **Frame-rate-dependent adaptation** (no dt in DSR). The param fix assumes a fixed fps.
8. **Point-light falloff model** (clustered, `attenuation`/`falloffMode`) vs PTDE dwindle.
9. **Row merges.** DSR merged several PTDE rows into one in 126 places, and re-pointed parts to new rows 64+. Restoring PTDE per-part variety needs MSB re-pointing, not just new values.
10. **Legacy HemDir3 materials** use the PTDE in-shader tone map (c135) inside DSR. Their look depends on CPU constants not captured here.

## 6. Open items and how to close them

- **Capture PTDE runtime constants:** c135 (x = exposure? y = encode range), c56, c54.x, c86/c87/c98/c99, c103. This turns several "assumed" entries into exact ones. It needs a DX9 capture tool (for example a d3d9 proxy or RenderDoc on PTDE), which is not available locally. Ask before downloading one.
- **Capture `gFC_LightProbeParam` in DSR** with the existing vol probe; it reads the same cbuffer. Then fix `--ibl-ev`.
- **Test in game:** the `staging/` set (`tonemap,fog,scatter,tonecorrect`) with `ExposureEV=0`, then A/B Firelink and Burg against PTDE screenshots. Add bloom next, and light last.
- Read the CPU path for HemDir3 materials (or capture c92..c97/c135 in DSR).
