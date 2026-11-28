# PCSS soft sun shadows

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

Status, 2026-11-21: built and tested offline, **not run in game yet**, off by default (`[Shadows] PCSS=0`). Branch
`pcss` (worktree `dlaa-native/.wt_pcss`).

PCSS (percentage-closer soft shadows: blocker search, then a penumbra estimate, then a variable-size PCF) replaces the
game's fixed 3×3 PCF on the **cascaded sun shadow**. Shadows get sharp where they touch their caster and soften with
distance from it. The game's cascade select, clamp rects, facing term, fade, ShadowColor and pow exponent stay as
they are. Only the PCF value changes.

Each statement is tagged **[verified]** (bytecode, a log, or an offline test) or **[inferred]**.

## 1. How the game samples the sun shadow (recon)

- **Receivers [verified, bytecode].** 594 of the 1989 `FRPG_FlverPBL_fpo_DX11` programs sample t7 with s7. They split
  into two groups:
  - 297 **cascaded** (`*Csd*`): 237 in family A (the `gFC_*` cbuffer layout), 60 in family B (`DL_FREG_*`);
  - 297 **single-matrix** (`*Sdw*`): the matrix comes from the VS (`gVC_ShadowMapMtx`, `o2`).
- **Cascaded lookup, family A / B registers [verified, bytecode]:**

  ```
  slice = dot(StartDist[cb0[23] | cb0[123]] < v1.w, 1) - 1          v1.w = view depth, v1.xyz = camera-relative world
  p     = rows cb0[40 + 4 slice ..] | cb0[140 + 4 slice ..]  (dp4 with (v1.xyz, 1); dynamic cb0 index)
  rect  = cb0[56 + slice] | cb0[157 + slice];   p.xy pushed out of [0, 1] when outside the rect
  sc    = p.xyz / p.w
  pcf   = sum of 9 sample_c_aoffimmi(-1..1, -1..1) on t7 / s7 at (sc.xy, sc.z), each * 0.111111
  sigma = min(facing + pcf, 1);  shadow = pow(1 - fade * ShadowColor * sigma, k)
  ```

  There is **no blending at cascade borders**: the cascade switch is hard, so PCSS adds no blending either.
- **Atlas and sampler [verified, volumetrics probe log in `dsr_dlaa.log`].**
  - t7 is a 4096² `R24G8` atlas (2048² doubled by `dsr_shadow.ini` Scale=2) holding 4 cascades in 2×2 quadrants.
  - The clamp rects are the quadrants: (0,0,.5,.5), (.5,0,1,.5), …
  - s7: filter 0x94 (comparison, linear), address BORDER, border 0, comparison **GREATER** (1 = shadowed).
  - The splits in Firelink are (0, 10, 25, 50).
- **The cascade matrices are perspective, LiSPSM-like [verified, the captured rows in `[vol] last frame capture`].**
  - Row 3 is not (0,0,0,1).
  - Rows 0, 1 and 3 are perpendicular to ShadowLightDir (dot ≈ 1e-4), so w is constant along a light ray.
  - Row 2 ≈ row 3 + 0.039·L, so depth = row2·P / w grows along the light at about 0.001 per metre at w ≈ 39.
  - Because of this, the penumbra maths uses the local Jacobian of the matrix, not row lengths (section 2).
- **No sampler slot is free** in all lit programs [verified, RDEF counts]. **cb11 is free** in all of them (cb0, cb1, cb12 RC
  and cb13 SSSR are taken). No pixel shader in any installed DX11 bundle (FlverPBL, SfxPBL, Filter, Deferred, Menu,
  DbgFont) declares cb11, and none of the mod's own shaders uses b11, so keeping it bound through the main pass is
  harmless [verified, disassembly scan].
- Out of scope: the 297 `*_Sdw` receivers. Which map they bind is still an open probe question (`vol-contract.md`
  §4.2), and their matrix lives in the VS. They keep the vanilla 3×3. The paused point-light shadow work is unrelated.

## 2. Design

**Shader patch** (`shaders/pcss/pcss_patch.py`, run as the last pass of `patch_shaders.py --pcss`). It is
**insert-only**: every original instruction stays, in order.

1. Right after the shadow-coordinate `div`, one `mov` copies sc into a new temp. The 9th tap overwrites sc.x / sc.y.
2. Right after the game's 3×3 accumulate (`mad rP, tap9, 0.111111, acc`), it inserts the PCSS snippet, then:

   ```
   ge   T.y, T.x, 0
   movc rP, T.y, T.x, rP        // T.x = -1: inactive, rP keeps the game's value bit for bit
   ```

3. It adds `dcl_constantbuffer CB11[67], dynamicIndexed` and raises `dcl_temps` by the snippet's temps + 2 (12 now;
   e.g. `FRPG_Gst_DifSpcBmpMulLitCsd_HemEnv` goes from 583 to 741 instructions, 27 to 39 temps).

The snippet is `PcssShadow` in `shaders/pcss/pcss.hlsl`, compiled with fxc (ps_5_0, O3) once per (family, has
SV_Position). Its tokens are spliced in with a generic SM5 operand remap:
- its temps go to new temps;
- `v2` (sc) goes to the copied temp, `o0` to a temp;
- `v0` / `v1` / cb0 / t7 / s7 are the game's own.

The patcher rejects snippets with an early `ret` or `discard`.

**PCSS maths** (`pcss.hlsl`), at the receiver, for the cascade the game picked:

- **Light direction:** L = normalize(cross(row0, row1)). The sign doesn't matter. This avoids needing ShadowLightDir, which
  the `_Non` variants don't read.
- **Jacobians:**
  - ju = (row0 − u·row3)/w and jv = (row1 − v·row3)/w: uv per metre;
  - gd = (row2 − d·row3)/w: depth per metre;
  - dpm = |gd·L|: depth per metre along the light.
- **Taps:** placed in metres in the plane across the light, basis e1 = ju/|ju|, e2 = L×e1.
  - A tap offset o maps to an atlas offset J·o, with J = [[ju·e1, ju·e2], [jv·e1, jv·e2]]. This handles the shear
    the perspective warp introduces.
  - Each tap is compared with the receiver plane d + (gd·e1, gd·e2)·o. Under the perspective matrix, even a surface
    facing the light changes depth across it.
- **Taps stay in the cascade:** every tap is clamped to the cascade's clamp rect inset by half a texel, so no tap reads a
  neighbouring cascade. Pixels the game pushed outside the rect (where the border reads as shadowed) return −1 and keep
  the game's value.
- **Blocker search:** `BlockerSamples` point loads (`ld` on t7, since there is no free sampler) over a Vogel disk of radius
  capM = min(MaxPenumbra, MaxRadius texels).
  - A texel counts as a blocker if z < plane − dpm·(Bias + SlopeBias·|o|).
  - No blockers: the result is 0 (lit) and the filter is skipped.
- **Penumbra:** radius = mean(plane − z)/dpm · tan(LightAngle/2), clamped to [MinRadius texels, capM].
- **Filter:** `PcfSamples` taps of `SampleCmpLevelZero` with the game's s7 (each a 2×2 bilinear comparison). The reference
  is plane − dpm·SlopeBias·|o|, the same sense as the game.
- **Noise:** both disks are rotated per pixel.
  - With SV_Position: interleaved gradient noise, animated over 16 frames (Jitter=1) for DLAA to average.
  - The 81 programs without SV_Position hash v1.xyz instead.
- Everything is in world metres, so each cascade only changes how many texels a penumbra spans ("scale by cascade
  texel size"). The penumbra is then continuous across cascade borders **as long as the metre cap (MaxPenumbra) binds
  before the texel cap (MaxRadius)**.
  - The atlas density from the captured Firelink rows (|row0| / w at the camera, 4096² atlas) is about 185 / 112 / 58 /
    65 texels per metre for cascades 0 to 3. Cascade 2's v axis is only about 4: the LiSPSM warp is strongly
    anisotropic, and the texel cap uses the denser axis.
  - So the defaults are MaxPenumbra 0.25 m and MaxRadius 48 texels: 0.25 m is 46 texels in cascade 0, and the metre
    cap binds in every cascade. (MaxRadius 24 would cap cascade 0 at 0.13 m and cascade 1 at 0.21 m, so softness
    would step at the 10 m and 25 m splits.)
  - The densities vary per map and with the camera [inferred], so check the split borders in game (section 6).

**DLL** (`src/pcss.cpp`, `include/pcss.h`):
- cb11 holds the magic 16384, the counts and tunables, and both disks.
- It keeps 16 immutable buffers (one per noise frame), rebuilt when the ini changes.
- It binds cb11 from `sssr::FilterTargets` next to `rc::OnSceneTargets`: on every main-scene `OMSetRenderTargets`
  (recording context), with the same main-pass test RC uses. It unbinds when the targets are anything else.
- The ini is re-read every 120 presents. A status line every 1800 presents gives the bind count.
- Shared-file edits: `core.cpp` (+3 lines: include, Configure, OnPresent), `sssr.cpp` (+3 lines: include, call),
  `CMakeLists.txt` (+1).

## 3. Keys (`dsr_rc.ini`, re-read while playing)

```ini
[Shadows]
PCSS=0             ; 1 = PCSS on the cascaded sun shadow (needs a --pcss shader bundle; without one it does nothing)
LightAngle=1.5     ; degrees, full angular diameter of the light (the real sun is about 0.53); softness scale
BlockerSamples=16  ; blocker-search taps (point loads), 1..64
PcfSamples=16      ; filter taps (each a 2x2 hardware comparison), 1..64
MinRadius=1.5      ; atlas texels: the smallest filter radius (the game's 3x3 covers about 1.5)
MaxRadius=48       ; atlas texels: no tap goes further (cost and quadrant-bleed bound). Keep it above
                   ; MaxPenumbra x the near cascade's density (Firelink c0 about 185 texels/m), else the
                   ; softness cap steps at the cascade splits
MaxPenumbra=0.25   ; metres: the largest filter radius, and the blocker-search radius
Bias=0.03          ; metres along the light: a texel must be this much in front to count as a blocker
SlopeBias=1.0      ; metres of extra depth bias per metre of lateral tap offset (search and filter)
Jitter=1           ; 1 = rotate the disks per frame (DLAA averages it), 0 = a fixed per-pixel rotation
Debug=0            ; 1 = every pixel PCSS handles reads fully shadowed (coverage check), 2 = penumbra size as shade
```

The patched bundle with PCSS=0 (cb11 never bound) draws exactly what the unpatched bundle draws (section 5).

## 4. Cost

**Offline bench [verified offline, not an in-game measurement].** `pcss_test --bench`, RTX 4060 Ti, PcssShadow in
compute over 2560x1440 ground receivers generated from the thread id (no input buffer), 1 x 11 m, with a blocker 3 m up
covering half of them. From that geometry [inferred], about three quarters of the receivers find blockers and run the
filter, and the rest exit after the search. Best of 7 dispatches, stable to 0.001 ms over 3 runs.

| BlockerSamples / PcfSamples | ms | minus the inactive row |
|---|---|---|
| inactive (no magic: output write only) | 0.05 | - |
| 1 / 1 | 0.11 | 0.06 |
| 8 / 16 | 0.31 | 0.26 |
| 16 / 16 (default) | 0.42 | 0.37 |
| 16 / 32 | 0.54 | 0.49 |
| 32 / 32 | 0.77 | 0.72 |
| 64 / 64 | 1.50 | 1.45 |

The cost scales with the sample counts (the 1 / 1 row is the fixed part: slice select, Jacobian, one search and one
filter tap). An earlier bench read a 177 MB input buffer per dispatch, and that hid this scaling; its numbers are
dropped.

In game [inferred]:
- only pixels of the 297 cascaded programs pay it;
- receivers with no blocker in the search radius skip the filter;
- the game's own 9 taps still run (insert-only);
- a pixel shader with its other work may hide some of the latency, or not.

So expect about 0.4 ms at 1440p with the defaults when most of the screen is near shadow, and less in typical scenes.
This is unmeasured: in game, compare the frame time with PCSS=1 against PCSS=0.

## 5. Verification

| Check | Result |
|---|---|
| Rebuild without `--pcss` reproduces the installed bundle | md5 92615d06 (= installed rc4), also with the `--pcss` hook in `patch_shaders.py` [verified] |
| `--pcss` bundle, rc4 flags + `--pcss` | md5 98fa1069; pcss: patched 297 (A 204, A no-SV_Position 33, B 12, B no-SV_Position 48); the 297 skips are all `*_Sdw`; rc shade-env counts unchanged [verified] |
| `validate.py` on the `--pcss` bundle | CreatePixelShader OK on all programs (hardware device); corrupted control rejected [verified] |
| `pcss_check.py base pcss` | 1692 programs byte-identical; 297 targets: base instructions unchanged and in order, exactly 2 inserted runs (mov after the div; snippet + ge + movc after the accumulate), declarations differ only by CB11 and dcl_temps [verified] |
| `pcss_test` maths, 31 checks | Edge profile vs the disk area fraction, within 0.08: orthographic (error < 0.001), LiSPSM-like perspective on both axes, and perspective with SlopeBias 0.1, where only the receiver-plane term passes (fails without it). No blocker gives exactly 0, full cover exactly 1. Penumbra grows with blocker height (5 / 10 / 20 m match the analytic fraction). Depth 0 in the neighbouring cascades changes nothing at a cascade border. No magic or outside the rect gives −1. Debug 1 [verified offline] |
| `pcss_test` programs, 297 real patched programs vs base | cb11 unbound, cb11 without magic, and PCSS on with no blocker are **bit-identical**. PCSS on with all blocked is within 1e-3 (identical in practice). Debug 1 changes the output in all 296 programs where the game's own shadow reaches the output with the test inputs [verified offline]. Limit: these use uniform atlases, so they prove the wiring and the off paths of the spliced code, not its tap geometry (the maths suite covers that on the same HLSL) |
| In game | **not done**: look, cost, and whether the ini switch works live |

Reproduce:

```
cd "dsrr shader mod/metal_roughness_patch"
py -3 patch_shaders.py --k 0.7 --spc-gate --ptde-mask 3 --no-lightmap --sun-spec 1 --sssr-gbuffer --sssr-mrt4 --sssr-composite --rc-composite --rc-lit-shadow --rc-shade-env --rc-fill --out build/pcss_base
py -3 patch_shaders.py <same flags> --pcss --pcss-src <repo>/shaders/pcss --out build/pcss
py -3 validate.py build/pcss/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx
py -3 <repo>/shaders/pcss/pcss_check.py build/pcss_base/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx build/pcss/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx --extract <dir>
tools/rc_merge_test/build/bin/Release/pcss_test.exe shaders/pcss/pcss.hlsl <dir> [--bench]
```

`patch_shaders.py` lives outside git. Its `--pcss` hook (about 30 lines, the last pass) is recorded in
`shaders/pcss/patch_shaders.pcss.diff`, and the pre-change copy is `patch_shaders.py.pre_pcss`. `--pcss-src` defaults
to `<game>/dlaa-native/shaders/pcss`, the master path after a merge.

## 6. Install and test plan (needs the user's OK; game closed)

- The DLL and the bundle go together only in the sense that the bundle needs the DLL to turn on. Either one alone is
  harmless: a `--pcss` bundle without this DLL never sees cb11, and this DLL without the bundle binds an unused cb.
- This branch is cut from master 88b6e02 and edits `core.cpp`, `sssr.cpp` and `CMakeLists.txt`. On 2026-11-21 the
  installed DLL was md5 ecdc3167 (the P2 stage 1 build). Merge or rebase onto whatever DLL line is current (for example
  volumetrics) before installing, or this DLL replaces it. The bundle is rc4 + pcss: rebuild it if another bundle line
  lands first.
- Back up the installed `dsr_dlaa.dll` and `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx` (rc4 92615d06) in
  `backup_2026-11-19/`.

Test plan:
1. Firelink, sunny, crisp shadows. Set `Debug=1` with PCSS=1: everything sunlit must turn shadowed (coverage), then
   `Debug=0`.
2. Toggle PCSS 1 / 0 (ini, re-read within about 2 s). Contact shadows should stay sharp and far ones soften. Watch for
   acne and banding on slopes (raise SlopeBias), light leaking at contact (lower Bias / SlopeBias), and noise (DLAA on).
3. Cascade splits (Firelink 10 / 25 / 50 m): walk so that a long shadow from a tall caster crosses a split. Its
   softness must not step there. If it does, raise MaxRadius.
3b. Thin casters in the near cascade (railings, weapons, foliage) [unverified]: the 0.25 m search spans about 46 texels
   in cascade 0 with 16 point taps and no centre tap, and a receiver with no blocker found reads lit. If thin shadows
   break up or shimmer, raise BlockerSamples or lower MaxPenumbra.
4. Read the `[pcss]` lines in `dsr_dlaa.log`: the settings, and the `cb11 bound ... times` status (it must be > 0).
   That line counts binds, not whether the binding reaches the draws; step 1 (Debug=1) is the real check.

Open questions [inferred, check in game]:
- the visible softness per LightAngle;
- whether the forward alpha-tested / blended passes go through the main-pass bind (they do if they keep the R11G11B10
  target + DSV);
- the real frame cost.

## 7. Single-cascade receivers (`*_Sdw`, 2026-11-22)

Seen in game (Anor Londo, `Debug=1`): whole pillars kept the game's sharp PCF, and which ones changed with the camera.
The draw-time cb11 check in `src/pcss.cpp` showed every patched draw had cb11 (237k draws, 0 missing). The cause: every
`*Csd*` program has a `*Sdw*` twin, and the engine picks one per object per frame. The Sdw vertex shader writes the
homogeneous shadow coordinate for a single cascade (`o2 = gVC_ShadowMapMtx x [o1.xyz, 1]`, `o1.xyz` = the world position
the Csd programs read as `v1.xyz`). The pixel shader divides it, clamps with `ShadowMapClamp[0]` (cb0[56] / cb0[157]) and
runs the same 3x3 PCF. It never reads StartDist or the matrix array, and declares cb0 immediateIndexed.

Patch (`pcss_patch.plan_sdw`, entry `PcssSnippetSdw`):
- Same insert-only splice as the Csd programs: copy of the divided coordinate, then the snippet, `ge`, `movc`.
- The cascade matrix is found by running `v1.xyz` through the four ShadowMapMtxArray entries in this program's $Globals
  and keeping the one that lands on the coordinate (within 2 atlas texels in u / v and 1e-3 in depth). This assumes
  the game uploads the whole $Globals for these draws. No match = -1 = the game's value, bit for bit.
- The rect is the program's own `ShadowMapClamp[0]`. Static cb0 indices only (the patcher asserts it).
- `Debug=2` marks a patched single-cascade pixel without a matching matrix as fully shadowed, so "not patched" and
  "patched but no matrix" can be told apart in game.
- Skipped: the 33 `NtoA_Sdw` programs (no `v1` input declared) and 8 Snow / Water `Ncs` programs (different lookup).

Result: 553 targets (297 Csd, byte-identical to the rc6 bundle 44a22dd9, + 196 family A and 60 family B Sdw). pcss_check:
1436 identical, 553 insert-only, 0 failures. pcss_test (hardware and WARP) 38/38, including: matrix only in slot 2 gives
the slot-0 result; a stale array is bit-exact with the game in every case; Debug 2 marks all unmatched pixels.
Bundle: `build/variants/k07_gate_ptde3_nolightmap_sun1_sssr_rc6_pcss_sdw.dcx`, md5 04e7cfca (rc6 flags + `--pcss`).
