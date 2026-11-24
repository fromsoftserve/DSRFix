# Depth of field: PTDE vs DSR

Date: 2026-11-22. Everything here was built and verified offline. **Nothing is installed.**

- Branch `ptde-dof` (worktree `dlaa-native/.wt_dof`), commits `c80a689` + `364ec6b` (test only), on top of `ptde-tone` e565f4a.
  e565f4a is the commit that built the installed DLL f8c6f97a, so the new DLL is a strict superset of what is installed.
- DLL: `dlaa-native/.wt_dof/bin/Release/dsr_dlaa.dll`, md5 `1929c21c69460b15fd70bfcc48792afe`.
- Tests: `tools/dof_test` 67/67 pass on hardware and on WARP. The menu harness (`menu_harness_real`) passes 16/16.
- Labels: **[ver]** means checked against bytes, files or a test. **[inf]** means inferred and needs a capture or an in-game look.

## 1. Summary

1. **The DoF shader programs are the same in both games [ver].**
   - DSR's FRPG_Fil_Dof* programs are PTDE's SM3 programs recompiled to SM5.
   - They use the same constants, the same CoC maths and the same blur kernels.
   - The one new pass is DSR's `WeightedDownsample`, a 5-tap ring.
2. **The DofBank was not matched [ver].**
   - The installed DrawParam bundles equal vanilla DSR in all 768 DofBank rows.
   - 37 rows differ from PTDE (paired with `convert.source_map`).
   - In most of those rows DSR is *stronger* on paper: higher mul, earlier far start, near blur added.
   - So the bank does not explain "DSR DoF looks weaker". Section 4 has the per-area table.
3. **Why DSR looks weaker: kernel width [inf, strong].**
   - Every blur pass places its taps a fixed number of *texels* from the centre: Unfocus3x3 at (1, 0.28), BlurUpSample at (±0.5, ±0.5).
   - PTDE ran its DoF buffers at a fixed 512x360 and 256x180 (scene 1024x720).
   - DSR's buffers follow the render resolution. At 2560x1440 the same kernel covers 2.5x less screen width and 2.0x less screen height.
   - The CoC (how much blur) is the same; the blur *radius* on screen is 2–2.5x smaller.
   - A smaller second candidate **[inf, unverified]**: DSR never binds `GaussX/Y`, `StretchAlpha` or the `DofRate*` / `*_CB` programs, but both executables contain their names. If PTDE ran the dispersionSq-weighted Gauss pass, DSR lost a wider blur stage on top of that. Only a PTDE capture can settle this (section 7).
4. **What was built [ver, offline]**, in the new `dsr_dof.ini` `[Dof]`:
   - `Mode=1`: blur taps spread back to PTDE's on-screen width.
   - Sliders that change the map's DofBank band after the game has loaded it.
   - GPU autofocus.
   - Defaults bind nothing, so the output is bit-exact vanilla.
   - Menu: Post-processing > Depth of field.
5. **Converted DofBank params are staged, not installed:** `drawparam_compare/staging_dof`, 7 bundles.
   - On their own they make DoF *weaker* in the 37 changed rows, because PTDE's values are milder there.
   - Install them only with Mode=1 and only if the user wants PTDE's exact per-area tuning.

## 2. Shader comparison

Sources:
- DSR: `drawparam_compare/shaders/dsr/FRPG_Filter_DX11/FRPG_Fil_Dof*.fpo/.vpo`, SM5 DXBC, disassembled.
- PTDE: the matching SM3 programs.

The two match instruction for instruction: same registers, same literals (e.g. the Unfocus weight 0x3e593621 = 0.212121).

### Constants (PS cb0, the c-registers in PTDE)

| reg | content | source |
|---|---|---|
| c7 | screen-edge term: threshold x, gain y, weight z | engine constant |
| c8 | x = n, y = f (projection near/far) | camera |
| c9 | far band: x = farDofBegin, y = farDofEnd, z = farDofMul/100 | DofBank |
| c10 | near band: x = nearDofBegin, y = nearDofEnd, z = nearDofMul/100 | DofBank |
| c12 | xy = edge-term aspect scale (PS); VS cb0[12] = gVC_ScreenSize | engine |
| c13..c17 | Gauss weights, from dispersionSq (GaussX/Y only, never bound in DSR) | DofBank [inf] |
| c66, c67 | blend ramp: w = sat(r·c66 + c67) per level | engine |

### Maths, identical in both games [ver]

Depth is standard Z: d = 1 is the far plane or sky, not reverse-Z.

```
zr       = c8.x / (d·(c8.x − c8.y) + c8.y)          ; distance = zr·c8.y (metres)
far      = sat( sat((zr − c9.x/c8.y) / (c9.y/c8.y − c9.x/c8.y)) · c9.z )
         + sat((|(uv − 0.5)·c12.xy| − c7.x)·c7.y)·c7.z      ; screen-edge blur
near     = sat((zr − c10.x/c8.y) / (c10.y/c8.y − c10.x/c8.y)) · c10.z   ; NearRate pass (end < begin: ramp toward camera)
nearCoC  = UnfocusNearRate3x3 = max-dilation of near (alpha)
w        = sat(max(far, nearCoC)·c66 + c67);  w.yzw −= w.xyz
out      = t0·w.x + t1·w.y + t2·w.z + t3·w.w        ; t0 sharp, t1..t3 blur levels
```

### Chain and buffers

| pass | DSR at 2560x1440 [ver: hashes, order] | PTDE (1024x720) |
|---|---|---|
| WeightedDownsample (DSR only) | 5-tap ring, radius cb0[12].zw, mean, max(0) | n/a (plain downsample) |
| Unfocus3x3 | 4 taps at (1, 0.28) texels rotated 90°, weight 0.2121 unless tap CoC < centre | same, at 512x360 / 256x180 |
| BlurUpSample | 4 taps (±0.5, ±0.5), weight 0.25 | same |
| NearRate + UnfocusNearRate3x3 | near CoC, dilated by 1 texel | same |
| FRPG_Fil_Dof (composite) | blend sharp + 3 blur levels | same; the VS hard-codes 1/1280, 1/720 half-texel offsets (console constants) |
| GaussX/Y, StretchAlpha, DofRate, *_CB | **never bound** (in all 788 programs logged across sessions) | [inf] possibly used |

The order within a DSR frame (first binds) is TAA → WeightedDown → Unfocus3x3 → BlurUpSample → NearRate → UnfocusNear → composite → DofDownSample → BrightPass → ColAdj. So DoF runs after TAA/DLAA and before bloom and tonemap. The AA does not soften it.

**DSR buffer sizes are [inf]** until a Recon=1 capture. `Recon` logs each pass's RT size and its scene ratio. The width loss assumes DSR's DoF buffers are fixed fractions of the scene (½, ¼).

### The DXVK fork caveat

The user plays PTDE through a custom DXVK fork (`D:\ds1 ptde project`, `ptde.renderPreset=1440p`). Its log shows:
- the 512x360 attachment being promoted to 2560x1440 and 256x180 to 640x360;
- "Overriding PS c12 constants from 640x360 to native 2560x1440".

So the PTDE the user *remembers* may not be stock 1024x720. A fork that upscales the buffers without widening the texel offsets would itself shrink the blur. The installed `d3d9.dll` (Nov 15) is newer than the fork source on disk, so it is not clear which buffers it promotes. `RefWidth/RefHeight` default to stock PTDE (1024x720). If the user's memory comes from the fork, their reference may be narrower; lower Mode=1's spread with `Radius` (e.g. 0.6).

## 3. What was built

Files:
- `src/dof.cpp`, `include/dof.h`: the module.
- `include/dof_model.h`: the CPU model shared with the test.
- `shaders/dof/*.hlsl`, plus the bytecode in `shaders/dof/generated`.
- `dsr_dof.ini`.
- Menu rows in `src/menu/menu_catalog.cpp` (Post-processing > Depth of field, all Live; Recon is under Developer).
- `tools/dof_test`.

How it works:
- Programs are identified by DXBC hash in the PSSetShader hook. The substitutes are scoped to one draw, like tonemap.
- The substitutes read the game's own cb0 unchanged. The sliders go in a separate b1 (`DofParams`), so no game buffer is rewritten.
- With defaults nothing is bound. The `Active()` test proves this, and each substitute is bit-exact against the shipped program when its params are neutral.

### ini keys (`dsr_dof.ini` [Dof], re-read every 120 presents, all live)

| key | default | range | meaning |
|---|---|---|---|
| Recon | 0 | 0/1 | log chain, RT sizes, constants, bank → applied bands, autofocus every LogSeconds |
| LogSeconds | 1.0 | 0.05.. | |
| Mode | 0 | 0/1 | 1 = PTDE-matched blur width: taps × (scene / Ref), each tap a box mean (max for near) over one PTDE texel (BlurUpSample ends up ~15% narrow, see Tests) |
| Radius | 1.0 | 0.25..4 | × blur width in either mode (Mode 0 + Radius ≠ 1 also substitutes) |
| RefWidth / RefHeight | 1024 / 720 | | PTDE internal size for Mode=1 |
| Strength | 1.0 | 0..4 | × farDofMul and × nearDofMul |
| NearStrength / FarStrength | 1.0 | 0..4 | × on top of Strength |
| FocusDistanceScale | 1.0 | 0.1..10 | far begin × scale (+ offset); near begin × scale |
| FocusDistanceOffset | 0 m | −100..500 | added to the far begin (focus distance) |
| TransitionScale | 1.0 | 0.1..10 | × (end − begin) of both ramps |
| MaxBlur | 1.0 | 0..1 | ceiling on the blur rate before the blend (1 = off) |
| Autofocus | 0 | 0/1 | far begin = measured focus F (× scale + offset). The near band's begin is capped at NearRatio × that |
| AutofocusSpeed | 4 /s | 0..30 | exponential: F += (target − F)(1 − e^(−speed·dt)); 0 = instant |
| AutofocusRegion | 0.1 | 0.01..0.5 | centred square, side = fraction of screen height |
| AutofocusMin / Max | 1 / 500 m | | clamp. Sky only (d ≥ 1) → Max |
| AutofocusNearRatio | 0.5 | 0..1 | near blur may not start farther than ratio × focus |

The band maths (HLSL `dof_common.hlsl` = `dofmodel::Far/Near`):
```
far:  b' = max(F·FocusScale + FocusOffset, 0)   (F = autofocus ? measured : farDofBegin)
      e' = e + (b' − b) + (e − b)·(TransitionScale − 1);  mul' = mul·Strength·FarStrength
near: b' = b·FocusScale  (autofocus: min(b', NearRatio·max(F·FocusScale+FocusOffset,0)))
      e' likewise;  mul' = mul·Strength·NearStrength
composite: r = min(max(nearCoC, far), MaxBlur)
```

**Autofocus.**
- One 8x8-thread compute dispatch per frame, before the first NearRate (depth t1) or the composite (depth t5).
- It takes the harmonic mean of distance over a 32x32 grid in the region, skipping sky. The harmonic mean favours near objects.
- It clamps the result and applies the smoothing above.
- State lives in a 1x1 RGBA32F texture bound at PS t7. There is no CPU readback. Recon reads it 3 frames late, with DO_NOT_WAIT.
- dt is measured on the CPU at present and clamped to 0..0.1 s. The CS state is saved and restored around the dispatch.

**Mode=1 sizing.**
- k = Radius × (sceneW/RefW, sceneH/RefH): 2.5 x 2.0 at 2560x1440, 1.875 x 1.5 at 1080p.
- The scene size comes from the composite's render target. In the very first frame after load the blur passes run vanilla; the Recon counter "blur skipped (scene size unknown)" shows this.
- Box sub-samples: ceil(max k / 2), capped at 4 per axis. That is at most 5 taps × 9 = 45 fetches per pixel at 1440p, on the downsampled buffers.
- WeightedDownsample and DofDownSample are not substituted.

### Tests (`tools/dof_test`, hardware + WARP, 67/67)

- Defaults activate nothing. Each key activates only its own substitute. Neutral bands are the identity, bit for bit (100k random bands).
- The composite and NearRate substitutes with neutral params are **bit-exact** against the shipped `FRPG_Fil_Dof` / `_NearRate`, under point and linear sampling, using the shipped VS.
- The Unfocus3x3, BlurUpSample and UnfocusNearRate3x3 substitutes with widening off are **bit-exact** against the shipped programs.
- 7 slider sets (Strength, Near/Far, focus scale+offset, transition, MaxBlur, autofocus ×2) vs the CPU model: max error 5e-5 on hardware, 0 on WARP.
- Widened blur at k = 2.5 x 2.0:
  - a flat field is preserved;
  - the impulse std-dev ratio is 2.50 / 2.03 for Unfocus and 2.06 / 1.73 for BlurUpSample;
  - the near dilation reach goes 1 → 4 texels in x and 1 → 3 in y, within [k·r, k·(r+1)];
  - Unfocus and BlurUpSample still reject a lower-CoC neighbour, and mix one with equal CoC.
  - **BlurUpSample comes out about 15% narrower than k** (2.06 x 1.73 vs 2.5 x 2.0). A box mean over one PTDE texel is narrower than PTDE's bilinear tap halfway between texels. Unfocus3x3 is on target. If Mode=1 still looks a bit tight, `Radius 1.1–1.2` compensates.
- Autofocus:
  - harmonic mean of 4 m / 20 m = 6.667 is exact;
  - reset jumps straight to the target;
  - 120 frames of mixed dt vs `dofmodel::Smooth` give max relative error 1.5e-6;
  - sky → Max, a 0.5 m wall → Min, speed 0 = instant.

## 4. DofBank: installed vs PTDE, per area [ver]

Script: `drawparam_compare/dof_compare.py`, output `out/dof_compare.csv`.
- Installed = vanilla DSR in 768/768 rows.
- Installed = PTDE in 731 rows; 37 rows differ.
- Format below: far `begin/end/mul`, near `begin/end/mul`, PTDE → DSR. The mul is ×1/100 in the shader.
- Rows whose shown values are equal differ in a field not shown here (e.g. a float ulp, or dispersionSq).

| area | rows that differ | notable |
|---|---|---|
| a10 (Depths / Burg / Firelink) | 7 | r0 far mul 15→100, near mul 0→100; r2/r3 far 5/400/40 → 10/100/100; r4 the same (disp 2→1); **Burg r10** far mul 20→60, near begin 1.8→0.8, mul 40→60; r11 40/180/30 → 10/100/100, near 40→100; r26 far begin 20→25 |
| a11 (Painted World) | 3 | r0 far mul 40→50; r10 50→60; r45 far mul 100→**10** (weaker in DSR) |
| a12 (Darkroot) | 3 | r0 far mul 27→47; r10 (paired with PTDE r0) 0/60/27 → 60/360/100, disp 0→5 |
| a13 (Catacombs / Tomb / Ash Lake) | 7 | r8 far 300/700/10 → 10/200/50, near added (mul 0→50); r13 far 330/500/50 → 20/200/75, near added; r18 far mul 60→100 |
| a14 (Blighttown / Izalith) | 7 | r0–r2 near blur added (mul 0→50); r4/r6/r8 far 230–300 → 10, near added (75–100); r5 far mul 0→50 |
| a15 (Sen's / Anor Londo) | 6 | r0 5/200/20 → 10/100/50; r1 5/400/40 → 10/100/75; r10/r12 far mul → 120; r11 0/1000/20 → 10/200/75; r15 25/50/50 → 10/200/75 |
| a16 (New Londo), a17 (Archives), a99, default | 0 | identical |
| a18 (Kiln / Asylum) | 4 | r0 far mul 10→50; r51 (paired with PTDE r25, shared by 7 DSR rows) 500/4000/10 → 10/100/50 |

Reading this: DSR's bank mostly asks for *more* DoF, earlier and stronger. DSR still looks weaker, which points at the blur width, not the bank. DispersionSq differs in 8 rows. It only matters if a Gauss pass runs, and in DSR none does.

### Staged params (not installed)

- Built with `py -3 convert.py --groups dof --out staging_dof --csv proposed_values_dof.csv`, on top of the live bundles. The live bundles are the staging_bloom set.
- 122 fields change, listed in `out/proposed_values_dof.csv`. Only the DofBank entry changes in each bundle.
- After the change all 768 rows equal PTDE (`out/dof_compare_staged.csv`).

| bundle | live md5 | staged md5 |
|---|---|---|
| a10 | 002f8abf | c071e747d3a0c3eaa722db7d68aa57ba |
| a11 | af0f6858 | 38aa9855f5a9a4580c21cea12c94401c |
| a12 | eba88fea | 975be30ead2a9763c170bdcd8ed6bd3d |
| a13 | c621ca25 | e45c808868faaa8aea6a3f9cea373bbc |
| a14 | 050b59df | dd2e8416fa10769518ee5fa1e2a1a20a |
| a15 | 0b586717 | e79c7eb96c28e32f926057faf0816bf2 |
| a18 | db1a1c95 | d9b64f0dee99aa99397924f37af0c1eb |
| a16, a17, a99, default | unchanged | (identical; do not copy) |

## 5. Install list (for the lead, after the user's OK)

1. **Back up the DLL:** copy the game-root `dsr_dlaa.dll` (md5 f8c6f97a) to `dlaa-native/backup_2026-11-22/dsr_dlaa.pre_dof_f8c6f97a.dll`.
2. **DLL:** copy `dlaa-native/.wt_dof/bin/Release/dsr_dlaa.dll` (md5 `1929c21c69460b15fd70bfcc48792afe`) to the game root.
3. **ini:** copy `dlaa-native/.wt_dof/dsr_dof.ini` to the game root. It is a new file, and its defaults are vanilla. If the file is missing the defaults still apply. Suggested first test values are in section 6.
4. **Optional, only if the user wants PTDE's per-area values:**
   - Copy the 7 changed bundles from `dsrr shader mod/drawparam_compare/staging_dof/param/DrawParam/` (a10–a15, a18) to `param/DrawParam/`.
   - First back up the live 7 (md5s above), e.g. to `drawparam_compare/drawparam_backup_pre_dof/`.
   - The vanilla set is in `drawparam_backup_2026-11-22`.

### Restore

- DLL: copy `backup_2026-11-22/dsr_dlaa.pre_dof_f8c6f97a.dll` back to the game root as `dsr_dlaa.dll`.
- Or keep the new DLL and set `Mode=0`, `Autofocus=0` and all sliders to 1 / 0. Then nothing is bound (proved offline).
- Params: copy the 7 backed-up bundles back.

## 6. In-game test plan

1. **Recon first** (`Recon=1`, Mode=0), in Undead Burg (a10 r10) or Darkroot. Load in, wait about 5 s, quit, and send `dsr_dlaa.log` lines starting `[dof]`:
   - `chain (...)` lists the passes and each RT size. This confirms the DoF buffer sizes vs the scene. If DSR's buffers turn out to be fixed-size and not scaled, Mode=1's premise is wrong; tell me.
   - Per-pass lines carry c8, c9, c10, the bank bands and the Gauss weights. GaussX should never appear.
   - `draws/frame` and the chain line show every bind of the three blur programs in the frame. Each hash is unique to its FRPG_Fil_Dof_* file among all 2850 shipped DSR programs [ver], and no other module substitutes them [ver]. They appeared only between TAA and the composite in the first-bind logs [ver]. A bind after the composite would mean another filter reuses them, and Mode=1 would widen it too [inf: not expected].
2. **Mode 0 vs 1** at the same spot. Look at far scenery behind the focus and the near-blur edge on close objects. Expect Mode=1 to look about 2–2.5x softer, with no change to where blur starts. If it's too much (DXVK-fork memory), try `Radius=0.6–0.8`.
3. **Sliders**, all live through the menu. `Strength 2`, `FarStrength 0` (removes background blur), `FocusDistanceOffset +20`, `TransitionScale 0.3` (hard ramp), `MaxBlur 0.5`.
4. **Autofocus=1.**
   - Walk up to a wall or NPC: the background should blur and the focus should follow within about 0.5 s (Speed 4).
   - Look at the sky: the focus goes to AutofocusMax (500 m), so the far blur **mostly disappears** (it starts at 500 m). This is expected, not a bug. Lower AutofocusMax (e.g. 100) to keep some distant blur with the camera aimed at the sky.
   - Watch for pumping at Speed 4; lower it to 1–2 if needed.
   - Check menus and loading screens for flashes.
   - With Recon=1 the `autofocus:` line shows focus, target and the valid sample count.
5. **Perf.** Mode=1 adds at most 45 fetches per pixel on the half and quarter buffers; expect well under 0.1 ms. Autofocus is 1 dispatch of 64 threads.
6. **Optional params.** Only after 1–4, install the staged bundles and compare Burg r10 / Darkroot with Mode=1. The PTDE values are milder in those rows.

## 7. Open questions

- [inf] PTDE's Gauss stage. A PTDE capture (apitrace or the DXVK fork log) of the FRPG_Fil_Dof* draws would tell whether GaussX/Y run.
- [inf] DSR's DoF buffer sizes, pending the Recon log.
- The DXVK fork: which buffers it promotes, and whether the user's reference look is stock PTDE.
