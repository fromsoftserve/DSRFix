# Auto-exposure sliders (2026-11-22)

- **Branch:** `auto-exposure`, worktree `dlaa-native/.wt_autoexp`, commits **3c53b3e** + **510a003**, based on bloom-menu 0f03dcb.
- **DLL:** `dlaa-native/.wt_autoexp/bin/Release/dsr_dlaa.dll`, md5 **6d852b566bad855393d6468ae1100730**, 3,387,904 bytes. It is built, tested offline and NOT installed.
- **Defaults:** neutral. With the defaults the DLL rewrites nothing, so it behaves exactly like the installed 757f3aea, plus one log line at start-up. This rests on how the code is built and on the tests, not on a hash: a plain rebuild of 0f03dcb also hashes differently (2eb39323…, MSVC builds are not reproducible).

## 1. How the game's eye adaptation works

This comes from the shipped DXBC in `drawparam_compare/shaders/dsr/FRPG_Filter_DX11/*.asm` and the cb values captured in `dsr_dlaa.log` by the tonemap recon. The passes run once per frame:

| Pass | What it does | cb0 it reads |
|---|---|---|
| FRPG_Fil_SampleLumInitial | Turns the 640x360 scene into a 64x64 R32F target. Each texel is the mean of ln(max(lum709, 1e-4)) over 9 taps. | c22..c30 tap offsets; c56.z × c56.w colour scale (logged (0,0,1,1), i.e. 1). |
| DownScale4x4 ×2 | 64x64 → 16x16 (logged), then 16x16 → 4x4 (inferred: lumFinal reads a 4x4). | – |
| FRPG_Fil_SampleLumFinal | Turns the 4x4 into 1x1: `L = exp(mean of 16 taps)`, the geometric-mean scene luminance. The grid is uniform; there is no centre weighting. | none |
| FRPG_Fil_CalcAdaptedLum_PBL | Updates the 1x1 R32F ping-pong: `A = prev + (L − prev) · (1 − 2^(−0.029146 · c54.x))`. A NaN result becomes 0.25. | **only c54.x**. The CPU sends `c54 = (adaptSpeed, minAdaptedLum, maxAdaptedLum, grayKeyValue)`, but y, z and w are unused here. |
| FRPG_Fil_HDR_PBL_ColAdj | Exposure: `E = c54.x / (clamp(A, c56.z, c56.w) + 1e-4)`, then the curve. | c54.x = grayKeyValue; c56.z = minAdaptedLum; c56.w = maxAdaptedLum. |

ToneMapBank field → cb mapping, from matching the captured values against the param rows (`drawparam-ptde-vs-dsr.md` §3.2; the captured c54 values are raw ToneMapBank values):

| ToneMapBank field | Adapt pass | ColAdj |
|---|---|---|
| adaptSpeed | c54.x (the only value used) | – |
| minAdaptedLum | c54.y (unused) | c56.z |
| maxAdaptedLum | c54.z (unused) | c56.w |
| grayKeyValue | c54.w (unused) | c54.x |

On area changes the CPU blends all four between rows. The log shows in-between values such as 2.267 / 0.03683 / 0.1683.

Key facts:

- **There is one adaptation rate for both directions.** Eye adaptation is symmetric: there is no separate brighten or darken speed.
- **The rate is per frame, with no frame time.** The blend per frame is `1 − 0.98^adaptSpeed`, which gives a half-life of `34.3 / adaptSpeed` frames.
  - At the 60 fps cap that is 1.14 s at adaptSpeed 0.5, 0.57 s at 1, 0.38 s at 1.5 and 0.19 s at 3.
  - Above 60 fps it would adapt faster in wall-clock time.
- **The window is narrow.** Typical rows (E at the bright limit .. E at the dark limit):

| adaptSpeed / min / max / key | E range | Width |
|---|---|---|
| 1 / 0.15 / 0.21 / 0.15 | 0.71..1.00 | 0.49 stops |
| 1.5 / 0.00631 / 0.0154 / 0.06133 | 3.96..9.57 | 1.27 stops |
| 0.5 / 0.0154 / 0.03228 / 0.05445 | 1.68..3.51 | 1.06 stops |
| 3 / 0.04 / 0.2 / 0.18 | 0.90..4.49 | 2.32 stops |
| 1.5 / 0.00631 / 0.04737 / 0.06865 | 1.45..10.71 | 2.89 stops |

- **The adapted value usually sits on a limit.** Over 17,739 ColAdj recon lines in the current log:
  - 81% at MIN (the dark-scene limit, i.e. the brightest exposure);
  - 3% at MAX;
  - 16% inside the window.
  - So the dark-scene limit (MaxEV) is the slider you will see most. Speed and Lock only show where the value is inside the window, or after the window is widened.
- **Other readers of the adapted texture.** About 728 FlverPBL and 28 SfxPBL shaders read it for ReverseToneMap glow, using their own c89 clamp. Speed and Lock change the texture, so those glows follow. MinEV and MaxEV change only the ColAdj clamp, so glow compensation does not follow them, which is the same as with ExposureEV.

## 2. Keys: `dsr_tonemap.ini` `[AutoExposure]`

These keys have their own section, because `[Tonemap]` already holds the curve keys. They are live (re-read every 120 frames, about 2 s). Values reach the game only by rewriting cb0 values it already sends; nothing edits the params.

| Key | Default | Range | Effect | What it rewrites |
|---|---|---|---|---|
| Enabled | 1 | 0/1 | 0 = ignore the keys below (A/B bypass). Default and 0 both behave as vanilla. | – |
| Lock | 0 | 0/1 | Freezes the adapted luminance where it is. | Adapt c54.x = 0, so the blend is 0 and A = prev bit-exactly. |
| AdaptSpeed | 1.0 | 0.05..10 | × the area's adaptSpeed (2 = twice as fast). | Adapt c54.x × k |
| MinEV | 0 | −4..+4 | "Bright-scene limit": stops on the darkest exposure (E at maxAdaptedLum). −1 lets bright scenes go one stop darker. | ColAdj c56.w |
| MaxEV | 0 | −4..+4 | "Dark-scene limit": stops on the brightest exposure (E at minAdaptedLum). +1 lets dark scenes go one stop brighter. | ColAdj c56.z |

How MinEV and MaxEV are applied:

- **Formula:** `bound' = (bound + 1e-4) · 2^−EV − 1e-4`, kept ≥ 0, so E at that limit changes by exactly 2^EV with the shader's +1e-4 included. Inside the window nothing changes.
- **Crossed limits:** if they cross, min' = max', which gives a fixed exposure at the MinEV limit; the log says so.
- **Merged rewrite:** they are written into the same c56 rewrite as the [Bloom] weights, which own c56.x.
- **Bloom Mode=1:** the bright pass uses the same moved limits, so its threshold matches the composite.

What was left out, and why:

- **Key / middle-grey slider:** not added because it is redundant. E is linear in ColAdj c54.x, and ExposureEV already scales exactly that register on the same draw. Nothing else reads the ColAdj key; the adapt pass's c54.w copy is unused.
- **Separate brighten / darken speeds:** not possible from the cb alone, because the game has one rate. Splitting them would need a substitute adapt shader that picks the rate from sign(L − prev); a CPU readback would lag about 3 frames. That shader would be about 10 instructions if wanted later.
- **Centre-weighted metering:** skipped. It would need a substitute SampleLumFinal (16 uniform taps of a 4x4, odd corner sampling), not a cb rewrite, so it is not cheap and safe in the sense asked.

Logging (`dsr_dlaa.log`, `[tonemap]`):

- `auto exposure configured: ...` at start-up and whenever the keys change.
- `auto exposure: adaptSpeed g -> ours = blend/frame ..., half-life ... | clamp [min,max] -> [min',max'] = exposure range a..b -> c..d (key k, before ExposureEV) | rewrites adapt N (failed F), colAdj N (failed F)`:
  - when the effective values change, at most every 2 s, since area blends change them every frame;
  - plus the counts every 3600 presents, or every LogSeconds with Recon=1.

Notes:

- **Naming.** The names are in exposure terms. MinEV moves maxAdaptedLum (c56.w), and MaxEV moves minAdaptedLum (c56.z).
- **Lock** freezes the adapted luminance, not E. Key and limits still follow area changes.
- **Recon line.** The recon `colAdj: ... -> E` line still shows the game's clamp, as it does with ExposureEV. The `auto exposure:` line shows the effective clamp.

## 3. Menu

Tone & Exposure → **Auto exposure**, between Tone curve and Bloom:

- Rows: "Apply auto-exposure sliders" (Enabled), "Lock exposure", "Adaptation speed" (x0.05..x10), "Bright-scene limit (EV)" (MinEV), "Dark-scene limit (EV)" (MaxEV). Each has a tooltip.
- Preset `preset.autoExposure`, "Auto exposure (reset)":
  - **Game default:** 1 / 0 / 1 / 0 / 0.
  - **Wide range:** MinEV −2, MaxEV +2.
  - Shows "Custom" once a slider moves.
- `docs/menu-settings.md` is updated.
- The catalog edits are two localized insertions (a settings block after GT7Gain, a preset after toneCurve), with nothing at the table ends, to merge easily with `cascade-cache`. No shadow code was touched.

## 4. Tests (offline, hardware + WARP)

- **`tools/tonemap_test/autoexp_test` (new): ALL PASSED.**
  - CPU checks:
    - the defaults and Enabled=0 rewrite nothing;
    - the neutral clamp and speed are bitwise the game's values;
    - MinEV/MaxEV move E at the limit by 2^EV within 1.8e-7 stops over all rows and −4..+4;
    - crossed limits collapse;
    - +4 stays ≥ 0.
  - Shipped CalcAdaptedLum_PBL (64 cases):
    - matches the model within 7e-7 of the step;
    - the neutral term gives bit-identical output;
    - Lock returns prev bitwise;
    - speed ×0.05/0.5/2/10 matches the model within 3.6e-6.
  - Shipped HDR_PBL_ColAdj:
    - a sanity check confirms the image responds to exposure;
    - with the adapted value inside both windows the output is bit-identical (86 cases);
    - past a limit the output equals the game clamp with the key ×2^EV (178 cases including fractional MinEV −1.7 / MaxEV +0.3; worst diff 8.8e-7 in display units).
- **`tonemap_test`: ALL CHECKS PASSED**, including vanilla ColAdj bit-exact 630/630. The ColAdj substitute shaders are unchanged.
- **`bloom_test`: ALL BLOOM CHECKS PASSED.**
- **`menu_harness_real`:** 17/17 passed. It only browses, but its Tone & Exposure screenshot shows the 5 Auto exposure rows, and the preset reads "Game default" while the game-root ini has no [AutoExposure] section.
- **`menu_harness` (stub):** 68 passed, 3 failed. The failures are the 3 known pre-existing `preset.fog 'Shafts'` ones.

Not tested: anything in game.

## 5. Risks

- **Narrow windows.** Speed and Lock are often invisible, because the adapted value sits on a limit most of the time (81% at the dark limit). The tooltip says so.
- **Lock across loads.** The frozen value carries into the next area. If the engine resets the 1x1 texture on load (not observed; unknown), the exposure would jump to a limit until unlocked.
- **MaxEV > 0 brightens most of the game.** Because the value sits at the dark limit 81% of the time, MaxEV > 0 brightens most of the game, which is close to ExposureEV in effect. MinEV < 0 only acts in bright scenes (3%).
- **Wide windows bring back real adaptation.** That is closer to PTDE's live adaptation (drawparam-ptde-vs-dsr.md), but it pumps faster at high adaptSpeed rows. The rate is per frame, so it is faster above 60 fps.
- **Glows do not follow MinEV/MaxEV.** Glow compensation (ReverseToneMap, own c89 clamp) does not follow them, as with ExposureEV.
- **Deferred contexts.** On a deferred context without driver command lists the cb rewrite is skipped (the existing BindPatchedCb0 rule). It is counted as "failed" in the log.
- **The repo template had broken keys.** The repo `dsr_tonemap.ini` template had lost its Curve/PTDE/GT7 keys and the `[Bloom]` header in the bloom-menu commit; this branch restores them. The installed game-root ini is a separate file and is fine.
- **Merging.** The branch is based on bloom-menu 0f03dcb, so it must be merged with `cascade-cache` before both are installed. The overlap should only be `menu_catalog.cpp` and `docs/menu-settings.md`, as separate insertions.

## 6. Install (lead, after the user's OK, game closed)

1. Back up the installed DLL: copy `dsr_dlaa.dll` (md5 757f3aea…) to `dlaa-native/backup_2026-11-22/dsr_dlaa.pre_autoexp_757f3aea.dll`, and `dsr_tonemap.ini` to `dsr_tonemap.pre_autoexp.ini`.
2. Copy `dlaa-native/.wt_autoexp/bin/Release/dsr_dlaa.dll` to the game root and check its md5 is 6d852b56…. If cascade-cache is also going in, build a merged DLL instead.
3. Optional: the DLL treats a missing section as the defaults. To expose the keys in the file, append the `[AutoExposure]` section from `dlaa-native/.wt_autoexp/dsr_tonemap.ini` to the game-root `dsr_tonemap.ini`, keeping the user's own [Tonemap] and [Bloom] values. The menu writes the keys itself when they are changed.
4. In game:
   - check the log shows `auto exposure configured: Enabled 1, Lock 0, AdaptSpeed x1, MinEV 0, MaxEV 0 (neutral...)`;
   - then try Lock, MaxEV ±1 in a dark area, and MinEV −1 outdoors, watching the `auto exposure:` effective lines.
5. Roll back by restoring the backed-up DLL and ini.
