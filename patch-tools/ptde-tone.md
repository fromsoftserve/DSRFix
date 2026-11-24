# PTDE tone curve for DSR: `[Tonemap] Curve=2`

Date: 2026-11-22. Built and verified offline only; **not installed**.

- Branch `ptde-tone` (worktree `dlaa-native/.wt_ptdetone`, from `ptde-bloom` 713fcd7), commits 7548e23 and e565f4a
  (a log2 guard).
- DLL md5 `f8c6f97a290cc426b8e2545ec45500d7`.
- Test output, ramp images and the Firelink preview are in `dsrr shader mod/ptde_tone/`.

Builds on `drawparam-ptde-vs-dsr.md` (§3) and `bloom-ptde-vs-dsr.md`. Evidence labels:

- **[asm]** read from the shipped bytecode of both games (`drawparam_compare/shaders/`).
- **[cap]** DSR runtime capture in `dsr_dlaa.log`.
- **[inf]** inferred, not measured.

## Summary

- **PTDE has no tone curve.** Every material shader multiplies its gamma-space colour by the exposure and saturates it
  (`ToneMap_FS`). The final pass only adds bloom and shafts in display space, then applies the ToneCorrect matrix and
  grain.
- **What Curve=2 does.** It replaces DSR's Hable(W=4) with exactly that: `g = saturate(pow(E·x/G, 1/2.2))`.
  - `G` = 2.368 is the gain that keeps exposed mid-grey where Curve=0 shows it. Midtones do not move: display 0.2 to
    0.6 stays within 0.02.
  - Shadows come out up to +0.024 brighter, because Hable has a toe and PTDE has none. That is a real PTDE difference.
  - Everything Curve=0 shows above about 0.88 clips per channel. Hable reaches white only at exposed 4.0 (W); Curve=2
    reaches it at 2.37, 0.76 stop earlier, with no roll-off.
- **Headline: on the Firelink shot, the tone curve alone will not turn the sky white.**
  - In the DSR screenshot the sky is already (167..225, 255, 255): green and blue clip, and only red is short.
  - With midtones held, red at display 0.65 maps to 0.66. Only the brightest patch near the sun reaches white (225 →
    254). Approximate preview: `ptde_tone/firelink_preview_APPROX.png`.
  - PTDE's sky is (255,255,255), and its neutral (241,241,241) where DSR shows (143,203,224). That needs the red channel
    about 1.2 EV brighter relative to the midtones.
  - So it is **upstream of the curve**: DSR's sky reaches the curve more saturated and, in red, darker than PTDE's
    relative to the ground. The candidates are not checked:
    - the sky/fog/scatter terms (DrawParam study §5);
    - **the light shafts** (§1, "Shafts"). PTDE adds them *after* the clip, in display space. DSR adds them to the
      linear scene before exposure. A display-space white add over the sky would bleach it in PTDE with no scene
      difference. Their input and weights were never captured in either game.
    - A per-channel clip on the same scene does not turn this sky white.
- **`PTDEBleach` (NOT PTDE, default 0)** closes that gap on purpose, if the user wants the look anyway.
  - When a channel is past white, it pulls the others toward white.
  - In the preview, `PTDEBleach=2` turns the upper sky white and leaves the horizon cyan, much like the PTDE shot.
  - The preview is **indicative only**. It inverts Hable on the final pixels, ignoring the matrix and bloom, and treats
    a clipped 255 channel as exposed 4.0 (W). Inverting Firelink's ToneCorrect gives about 3.1 instead, which roughly
    halves the bleach at 2. Try 1 → 2 → 4 in game.
- **Bloom Mode=1 composes in PTDE's place**: the scene is clipped, then bloom is added in display space, then the
  matrix. Mode=0 also works: the game's linear bloom goes in before the gain, as in DSR.
- **Metering: no change.** See §4. A geometric mean commutes with the ^2.2, so the converted window already
  reproduces PTDE's adaptation for neutral content. The residuals are small; a meter option is documented but not
  built.

## 1. The colour chain, PTDE vs DSR

| Stage | PTDE (SM3) | DSR (SM5) | Evidence |
|---|---|---|---|
| Material inputs | textures sampled as stored (gamma), no linearisation | `pow(tex·MulCol, 2.2)` by hand | asm |
| Lighting sum | hemisphere + dir lights + `rgb/a` env cubes, added **in gamma space** | added in linear space | asm |
| Fog / scatter | lerp to FogCol / add scatter in gamma | `pow(1/2.2)` → same gamma-space fog / scatter → `pow(2.2)` | asm (DSR keeps PTDE's gamma fog) |
| **Exposure** | **in every material shader**: `oC0 = saturate(lit_g · c135.x / c135.y)` (`FRPG_Phn_*` ends `mul_pp r0, r2, c135.x; rcp r0.w, c135.y; mul_sat_pp oC0.xyz, r0.w, r0`). A plain gain on gamma colour, **hard clip per channel**, written to the scene RT (8-bit [inf]) | none in materials; `E = key/(clamp(adapted,min,max)+1e-4)` in `HDR_PBL_ColAdj` on linear HDR (R11G11B10F) | asm, cap |
| Tone curve | **none** | Hable A..F = 0.1, 0.3, 0.1, 0.25, 0.02, 0.3, W = 4 (CPU constants), then `saturate` | asm, cap |
| Gamma | none: everything is already display gamma | `pow(1/2.2)` (exp2/log2) after the curve | asm |
| Bloom add | `HDR_ColAdj`: `x = sat(scene·c56.z) + lerp(c56.x, c71.y, bloom.a)·bloom + c56.y·shaft`. Display space, after the clip | added to the linear scene **before** `·E` and the curve, ×0.16. With [Bloom] Mode=1: after curve + gamma, display space (PTDE's place) | asm |
| Colour matrix (ToneCorrect) | `dp4` c62..c65 on `float4(x,1)`, after bloom | same `dp4` c62..c64 after gamma (+ bloom with Mode=1) | asm |
| Grain | overlay blend with s2 noise, weight c68.x | identical overlay, weight c68.x | asm |
| Output | 8-bit backbuffer (saturates) | backbuffer | — |
| Metering | `SampleLumInitial`: 9 taps of `col·c56.z·c56.w` (decoded scene), `ln(dot(col, 0.2125/0.7154/0.0721))`, mean; `SampleLumFinal`: `exp(mean)`. The **geometric mean of gamma luma** of the (clipped [inf]) exposed scene, decoded | same programs with `c56.zw = (1,1)` on the linear pre-exposure scene: **geometric mean of linear luma** | asm, cap |
| Adaptation | `CalcAdaptedLum`: adapts the **exposure** `E += (key/(clamp(L,min,max)+0.001) − E)·(1−2^(−0.874·c54.x))` | `CalcAdaptedLum_PBL` adapts the **luminance**; key/clamp applied in ColAdj | asm |

**Shafts.** `FRPG_Fil_LightShaft` is the same program in both games [asm]: a 10-tap radial blur of t0/s0 toward the
sun's screen position c69, with decay c70.z and output ×c70.y.

- **Where it is added:** PTDE adds the result in `HDR_ColAdj` with weight c56.y, after `mul_sat` (display space, on
  top of the clipped scene, like bloom). DSR adds it with weight c56.y to the linear scene, before `·E` and the curve.
  shaftW = 1 at Firelink in the vanilla capture [cap].
- **The input is not known** for either game. It is probably a sky/occlusion mask [inf]. Without it there is no way
  to tell whether PTDE's shafts are bright enough to whiten the sky.
- **Under Curve=2** DSR's shafts go through the gain and clip like everything else, so this is unchanged by this
  work.
- **The PTDE-faithful alternative to `PTDEBleach`** would be a display-space shaft add, like bloom Mode=1. That is a
  volumetrics-lane question: the vol mod owns the shaft pass. It is not built here.

There is also PTDE's `HDR` (non-ColAdj) filter: the same `sat(scene·c56.z) + c56.x·bloom`, then grain, with no matrix.
It is a variant of the same composite.

**What PTDE's look is made of:**

- a linear gain in gamma space: contrast stays as authored, there is no toe and no shoulder;
- a per-channel clip at 1 **before** bloom and the matrix, so anything bright burns to white and loses its hue as each
  channel saturates;
- display-space bloom added on top of the clipped image.

## 2. Mapping DSR's exposure to PTDE's gain

**Scene parity** (the study's working assumption): DSR's linear radiance `x` relates to PTDE's gamma colour by
`x = lit_g^2.2`.

**PTDE's output** is `sat(lit_g · E_p)`, with `E_p = key_p / (clamp(L_g, min_p, max_p) + 0.001)`.

**The converted ToneMap params** (installed) are `key_d = G·key_p^2.2`, `min_d = min_p^2.2`, `max_d = max_p^2.2`.

- DSR's meter gives `L_d ≈ L_g^2.2` (a geometric mean commutes with a power; §4).
- So DSR's applied exposure is `E = key_d/clamp(L_d) ≈ G · E_p^2.2`.
- The two epsilons differ: `(L+0.001)^2.2` against `L^2.2+1e-4`, which is about 1% at L = 0.1.

Therefore:

```
E_p = (E / G)^(1/2.2)
PTDE out = sat(lit_g · E_p) = sat(x^(1/2.2) · (E/G)^(1/2.2)) = sat(pow(E·x/G, 1/2.2))     <- what Curve=2 computes
```

- **G** = `MidGain(cb)`: it solves `curve(G·0.18) = 0.18` for the **live** curve registers c54..c57. That gives 2.3681
  for Hable W=4, and it is the same G the Mode=1 bright pass uses.
  - The bright-pass image is therefore pixel for pixel the Curve=2 image before bloom (shoulder and bleach excepted).
  - Without a cb snapshot the last G is kept; with none ever, 2.368 is used.
- **Midtones by construction.** Exposed mid-grey 0.18·G displays as 0.18 linear (0.459 gamma) under both curves.
  Measured on the GPU: |PTDE − vanilla| = 3.6e-5.
- **This holds with or without the converted params.**
  - With vanilla DSR params, Curve=2 is still "Curve=0's mid-grey, minus the curve".
  - With the converted params it is also PTDE's own gain.
  - `ExposureEV` stays a pure gain on top, through c54.x.

Grey display values, shipped vanilla vs Curve=2 (GPU, identity matrix, from `ptde_tone/tonemap_test.txt`):

| stops vs mid-grey | −6 | −4 | −3 | −2 | −1 | 0 | +1 | +2 | +2.47 | +3 |
|---|---|---|---|---|---|---|---|---|---|---|
| vanilla | 0.055 | 0.108 | 0.154 | 0.223 | 0.323 | 0.458 | 0.624 | 0.802 | ≈0.88 | 0.966 |
| PTDE | 0.069 | 0.130 | 0.178 | 0.244 | 0.334 | 0.458 | 0.628 | 0.860 | **1.000** | 1.000 |

Saturated cyan `(0.35, 0.8, 1)` (display rgb):

| stop | vanilla | Curve=2 |
|---|---|---|
| +3 | (0.71, 0.92, 0.97) | (0.73, 1, 1) |
| +4 | (0.89, 1, 1) | **white** |

Vanilla reaches white one stop later. `ptde_tone/ptde_ramp_gpu.png` has four panels, top to bottom: vanilla, PTDE,
PTDE shoulder 0.1, PTDE bleach 2. Each panel has three bands (cyan, warm, grey), and each band is an exposure ramp of
−4..+4 stops around mid-grey. The WARP image is pixel-identical.

## 3. What was built (`.wt_ptdetone`, commits 7548e23 + e565f4a)

- **`shaders/tonemap/coladj.hlsl`**: a `PTDE_CURVE` permutation, compiled twice by `compile.py`:
  - `g_tmColAdjPtdePS`, used with bloom Mode=0 or when Mode=1 falls back;
  - `g_tmColAdjPtdeBloomPS`, with `PTDE_BLOOM`, for the Mode=1 display-space bloom.
  - The curve block becomes:
    ```
    gp = exp2(log2(max(E · gain · scene, 1e-12)) / 2.2)   // gain = 1/G; the max guards a negative shaft texel
    if (PTDEBleach > 0)  gp = lerp(gp, max3(gp), saturate((max3(gp) − 1)·PTDEBleach))   // NOT PTDE
    if (PTDEShoulder s > 0)  y = min(gp, 1+s); k = max(y − (1−s), 0); gp = y − k²/(4s)   // C1 knee, 1+s -> 1
    g = saturate(gp)                                   // PTDE's hard clip
    ```
  - Everything around the curve block is the vanilla code: bloom/shaft compose, `Exposure()`, then the
    `PTDE_BLOOM` add, the ToneCorrect matrix, grain and alpha.
  - **The existing `g_tmColAdjPS` / `g_tmColAdjBloomPS` headers are byte-identical** after recompiling, so Curve 0
    and 1 are unchanged.
- **`src/tonemap.cpp`**:
  - Curve is clamped to 0..2, and `PTDEShoulder` / `PTDEBleach` are read (live, every 120 presents).
  - ColAdj substitutes on `curve != 0 || displayBloom`.
  - `SubstituteCurve` has a curve 2 branch: b1 = `{2, 1/G, shoulder, bleach, …, pad0 = bloom scale}`.
  - New log line: `PTDE curve on: substituted N ColAdj draws (no cb snapshot, last G kept n), failed n | … G 2.368`.
  - The GT7 stats now trigger only for Curve=1.
- **Menu** (`menu_catalog.cpp`):
  - Tone curve choice "PTDE (hard clip)", with a tooltip.
  - "PTDE shoulder" slider (0..0.5).
  - "PTDE bleach (not PTDE)" slider, advanced (0..10).
  - The Tone curve preset gains "PTDE".
- **`dsr_tonemap.ini`** (worktree copy): `Curve` documents 2; new keys `PTDEShoulder=0`, `PTDEBleach=0`.

**Knobs** (`[Tonemap]`, all live, Tone & Exposure → Tone curve):

| Key | Range | Default | What |
|---|---|---|---|
| Curve | 0/1/2 | 0 | 2 = PTDE |
| PTDEShoulder | 0..0.5 | 0 | 0 = PTDE hard clip. s > 0 rounds the last s below white (gamma units); 0.1 is gentle. Not PTDE when > 0. |
| PTDEBleach | 0..10 | 0 | **Not PTDE.** A channel past white pulls the others toward it by `(max−1)·Bleach`. 2 is a good first try for the sky. |
| ExposureEV | −4..4 | (user's) | unchanged: a gain on top under every curve |

**Things PTDE had that are already covered:**

- The gamma-space brightness/contrast/saturation is the ToneCorrect matrix, applied after the clip in both games, so
  it stays as is.
- `c135.y` (encode range): the ColAdj decode `×c56.z` saturates again, so the effective clip is at display 1 whatever
  y is. Not a knob.

**Interplay:**

- **Bloom Mode=1:** composite = PTDE `sat(scene) + w·bloom` → matrix → grain. That is exactly PTDE's `HDR_ColAdj`.
  The Mode=1 bright pass already thresholds the same `sat(pow(E·x/G, 1/2.2))` image.
- **Bloom Mode=0:** the game's linear bloom ×0.16 and the shafts are added to the scene before `·E`, as in vanilla.
  They then pass through the gain and clip. That works and is tested (finite, in range, never darker than without
  bloom). But the staged PTDE bloom params under Mode=0 give the weak, non-vanilla bloom described in the bloom doc.
- **Shafts:** still linear and pre-exposure (volumetrics lane), as with every curve.
- **SFX / HUD:** not touched; the HUD is drawn after ColAdj.

## 4. Metering

- **Why no change is needed.** PTDE meters `exp(mean ln Y(g))`; DSR meters `exp(mean ln Y(x))`.
  - For neutral pixels `Y(g) = Y(x)^(1/2.2)`, so the two geometric means are related by exactly ^(1/2.2).
  - The installed window conversion (min/max ^2.2) therefore reproduces PTDE's clamp and target for the same scene.
  - Curve=2 then turns DSR's E back into PTDE's gain (§2).
- **The residuals:**
  1. **Luma of gamma vs gamma of luma for coloured pixels.** Jensen-type, a few percent on saturated content.
  2. **PTDE meters a clipped image [inf].** The 8-bit scene, if `c135.y = 1`. DSR meters unclipped HDR, so a big bright
     sky raises DSR's L and lowers E.
     - Estimate for this shot: about 40% sky at luma ≥ 1.4× the clip level gives `0.4·ln 1.4 ≈ 0.13`, so **at least**
       about 0.2 EV darker than PTDE.
     - It is unbounded from the screenshot: G and B are clipped there, so the true sky luma is unknown.
     - The max clamp limits both games. This case shows up as adapted `AT MAX`.
  3. **The epsilons** 0.001 (gamma) vs 1e-4 (linear): about 1%.
  4. **Adaptation speed.** PTDE adapts E, DSR adapts L, with no dt in DSR. The steady state is the same; already
     handled in the params (`adaptSpeed ÷ 2` at 60 fps).
- **A `PTDEMetering=1` option is feasible but not built.**
  - It would substitute `SampleLumInitial`, clipping each tap's luma at `G/E_prev` (white), like the Mode=1 bright pass
    with its one-frame lag.
  - The expected effect is at least ~0.2 EV in sky-heavy shots (the upper bound is unknown); `ExposureEV` covers a
    constant part of it.
  - Build it if the in-game check (§7 step 3) shows the adapted value pinned `AT MAX` in bright, sky-heavy scenes:
    the unclipped sky then holds exposure down. `AT MIN` means a dark scene below the window, which a clipping meter
    would not change.
- **No Firelink recon exists with the converted params:** the last recon lines in `dsr_dlaa.log` predate them, so
  whether adaptation is live there is unverified.

## 5. Verification (offline)

- **Build:** the DLL builds clean (/W4, no warnings), md5 `f8c6f97a290cc426b8e2545ec45500d7` (3.1 MB). The
  generated headers for Curve 0/1 are unchanged (git: not modified).
- **`tools/tonemap_test`**, hardware (RTX 4060 Ti) and WARP; ALL CHECKS PASSED (`ptde_tone/tonemap_test.txt`):
  - Curve=0: **630/630 bit-exact** against the shipped `HDR_PBL_ColAdj`. Curve=1: GT7 vs CPU unchanged (1.0e-3).
  - Curve=2 vs a CPU model on a random HDR scene (2^-16..2^9, random hue), at shoulder/bleach (0,0), (0.1,0), (0,2)
    and (0.25,4): max error **≤ 7.9e-7** (8-bit step 3.9e-3); no non-finite values.
  - Mid-grey parity with the shipped vanilla: 3.6e-5. At +3 stops: PTDE 1.000, vanilla 0.966.
  - Saturated cyan and warm ramps reach white under PTDE while vanilla is still tinted (cyan at +4, warm at +5).
  - Exposure ramps are monotonic for all knob settings including the maxima (0 decreasing steps). An earlier shoulder
    formula failed this and was fixed.
  - Mode=0 + Curve=2 with bloom and shaft weights: 0 bad channels.
  - Images: `ptde_ramp_gpu.png`, `ptde_ramp_warp.png` (identical).
- **`bloom_test`**, hardware and WARP; ALL BLOOM CHECKS PASSED (`ptde_tone/bloom_test.txt`): for Curve=2, zero bloom
  weights give a memcmp-identical output, and with weights `out − out(no bloom) = w·bloom` to 6e-8. The vanilla and GT7
  rows are unchanged.
- **Menu harness, real catalog: 15/15 passed.** Tone & Exposure shows the PTDE choice and both sliders; no feature ini
  was written; the game-root inis were untouched.
- **Not verified:** anything in game. Curve=2 has never run in DSR.

## 6. Install list (for the lead, after the user's OK)

Game root = `D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED`.

1. **Back up** the current `dsr_dlaa.dll` (md5 `9fad6dcb54ab35207d3c92921011405c`, the `ptde-bloom` build) and
   `dsr_tonemap.ini` to a new folder, e.g. `dsrr shader mod\ptdetone_backup_<date>\`. **No params change.**
2. **DLL:** copy `dlaa-native\.wt_ptdetone\bin\Release\dsr_dlaa.dll` to the game root as `dsr_dlaa.dll`.
   - md5 `f8c6f97a290cc426b8e2545ec45500d7`, branch `ptde-tone` e565f4a.
   - It contains everything in `ptde-bloom` 713fcd7, plus Curve=2.
3. **ini:** edit the installed `dsr_tonemap.ini`; don't replace it. In `[Tonemap]`, add these two lines after `Curve=`:
   ```
   PTDEShoulder=0
   PTDEBleach=0
   ```
   - For the test, set `Curve=2` (or switch it in the menu), and `Recon=1` for the first session.
   - Leave `ExposureEV=0` and `[Bloom] Mode=1`.
   - The keys default to 0 when absent, so the DLL also runs without them; the menu writes them when touched.
4. **Restore:** copy the backup DLL and ini back. For a quick A/B without a file swap, use `Curve=0` in the menu.

## 7. In-game test plan (Firelink, the PTDE screenshot spot)

Use the same camera as screenshots 5/6. Settings: `ExposureEV=0`, `[Bloom] Mode=1`, `Recon=1`.

1. **Plumbing**, in the log within ~10 s of `Curve=2`:
   - `configured: … Curve 2 (PTDE: gain + hard clip in gamma space, no curve), PTDEShoulder 0 (hard clip),
     PTDEBleach 0 (off)`.
   - `PTDE ColAdj substitutes created`.
   - `PTDE curve on: substituted ~N … failed 0 … G 2.368`.
   - The bloom line should still show composites substituted with ~0 fallbacks.
2. **A/B Curve 0 ↔ 2** in the menu, same spot. Expected with 2:
   - ground, walls and armour about the same; deep shadows a touch lighter;
   - the brightest sky near the sun, sunlit edges and the glow cores burn to flat white with hard edges;
   - specular glints clip harder;
   - **the upper sky stays mostly cyan** (§Summary). If it does, that confirms the sky is a scene difference, not tone.
3. **Exposure sanity:** read the `[tonemap] colAdj … adapted … -> E …` lines.
   - Under Curve=2 only `adapted` and `E` mean anything. The `display(…)` and `curve(…)` figures on that line are
     computed with the vanilla curve.
   - `AT MAX` constantly in Firelink or other sky-heavy views means the unclipped sky holds exposure down. Report it;
     that is the trigger for `PTDEMetering`.
   - `AT MIN` means the scene is below the window; it is a param question, not metering.
   - Otherwise check that E is within about ±0.3 EV of E before (Curve 0); exposure itself does not change with the
     curve.
4. **Getting the white sky.** Try these in order, recording what the user settles on:
   - `PTDEBleach` 1 → 2 → 4. The sky should whiten from the top while the horizon and midtones stay put. This is
     not PTDE math, it is a look match.
   - Alternatively `ExposureEV` +0.5 / +1. That whitens the sky through the clip, but lifts everything.
   - If PTDE's shot is also flatter, check the ToneCorrect row (Firelink: contrast 1.15, saturation 1.2, already PTDE's).
5. **Shoulder:** `PTDEShoulder` 0.05 / 0.1, to soften the hard edge if it looks too digital. 0 is PTDE.
6. **Bloom interplay:**
   - Toggle `[Bloom] Mode` 1 → 0 with Curve=2. With 0 the glow is weak (staged PTDE params), which is expected.
   - Then Curve=1 ↔ 2 with Mode=1: the bloom looks the same on a different base image.
7. **Elsewhere:**
   - Burg (bright exterior): watch for large flat white areas in the sky or on sunlit walls.
   - Depths (dark): should be unchanged apart from slightly lighter shadows.
   - One torch-lit interior: flames and torches clip white with a hard edge.

Things to send back: the plumbing lines, the `colAdj … E` line at Firelink under Curve 0 and 2, and the chosen
Bleach/Shoulder/EV values.
