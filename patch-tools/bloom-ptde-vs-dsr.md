# Bloom: PTDE vs DSR, and a PTDE-style bloom for DSR

Date: 2026-11-22. Built, not installed. DLL branch `ptde-bloom` (worktree `dlaa-native/.wt_bloom`, from `ingame-menu`
d5ae4c3), commits 881b05f, 58fc948, 713fcd7. DLL md5 `9fad6dcb54ab35207d3c92921011405c`. Staged params: `drawparam_compare/staging_bloom/`.

Builds on `drawparam-ptde-vs-dsr.md` (§3.4 there). Evidence labels: **[asm]** read from the shipped bytecode of both
games (`drawparam_compare/shaders/`), **[cap]** DSR runtime capture in `dsr_dlaa.log` (the DLL's `[tonemap]` recon),
**[inf]** inferred, not measured.

## Summary

- **The two games run the same bloom programs.** Both have BrightPassFilter, DownScale4x4/2x2, GaussBlur5x5, Bloom
  (15 taps) and Star (8 taps) with the same structure, register numbers and depth-dependent near/far lerp [asm]. The
  blur kernels are CPU constants in both.
- **What changed is where the bloom sits.**
  - PTDE thresholds the exposed, clipped, gamma-encoded LDR image and adds the bloom in display space.
  - DSR thresholds the raw linear HDR scene before exposure. It then adds the bloom before exposure and the Hable
    curve, scaled by a hidden ×0.16.
  - So in DSR the threshold does not follow exposure, and the curve compresses the halo.
  - With today's Firelink row (installed set: near weight 0, far 10%) almost nothing glows.
- **The blur is also narrower on screen in DSR [inf].** The kernel is defined in bloom-texture texels. DSR's bloom
  texture grows with the resolution (320×180 at 1440p [cap]); PTDE's bloom texture is fixed to the 1024×720 internal
  render (128×90 if it is the same 1/8 [inf]). At 1440p the same kernel is 2.5× narrower horizontally and 2× narrower
  vertically.
- **Mode=1 (built) moves the bloom back to PTDE's place.**
  - The bright pass thresholds the exposed, clipped gamma image.
  - The composite adds the bloom after the curve and gamma, with the ×0.16 divided out.
  - The blur is widened to PTDE's on-screen width.
  - With that math the PTDE DrawParam bloom fields mean the same thing again, so the param conversion is a straight
    copy.
- **The white sky in the PTDE screenshot is mostly the tone curve, not bloom.** PTDE has no tone curve: a linear gain
  and a hard clip (study §3.3/§5.1). DSR's Hable curve rolls the sky off. Mode=1 bloom adds on top in display space,
  so it pushes bright sky toward white and spills over edges. It does not turn the Hable shoulder into a hard clip;
  that is a tone-curve option (a "PTDE curve" in the ColAdj substitute), not a bloom one.

## 1. PTDE pipeline (FRPG_Filter, ps_3_0)

| Step | Program | Math | Evidence |
|---|---|---|---|
| Scene | every forward shader, `ToneMap_FS` | `scene = saturate(lit_gamma · c135.x / c135.y)`, written to an 8-bit target: exposed, **clipped at 1**, gamma | asm (study §3.1); 8-bit target [inf] |
| Downscale | `DownScale4x4` (16 taps ÷16), `DownScale2x2` (4 taps ÷4) | box average, offsets c22.. from the CPU | asm |
| Bright pass | `BrightPassFilter` | `rate = sat((z − near/c8.y)/(far/c8.y − near/c8.y))` with `z = c8.x/(d·(c8.x−c8.y)+c8.y)` from the RGB-packed depth (s2, dot with `(0.996, 0.0039, 1.5e-5)`); `T = lerp(c11.x, c71.x, rate)`; `o.rgb = max(s − T, 0)/(1 − T)` (no saturate, but `s ≤ 1` so `o ≤ 1`); `o.a = rate` | asm |
| Blur | `GaussBlur5x5` (13 taps, c22..c34 / c38..c50), `Bloom` (15 taps, offsets c22..c36, weights c38..c52, one axis per draw), `Star` (8 taps) | weighted tap sums, all weights CPU-side | asm; pass order and count not captured [inf: bright → gauss → down2x2 → bloom H → bloom V, the DirectX SDK HDRLighting layout these names follow] |
| Composite | `HDR_ColAdj` | `x = sat(scene·c56.z) + lerp(c56.x, c71.y, bloom.a)·bloom + c56.y·shaft`, then `dp4` with the ToneCorrect matrix c62..c65, then grain overlay `c68.x`; output to an 8-bit target (saturates) | asm |

PTDE runtime constants were never captured (no DX9 capture tool locally). That covers c56.x and c71.y (assumed
`bloomMul/100` and `bloomMulFar/100`), c11.x/c71.x (assumed `bloomBegin/100` / `bloomBeginFar/100`, as captured in
DSR), c135, the resolutions and the kernel weights.

## 2. DSR pipeline (FRPG_Filter_DX11, ps_5_0)

| Step | Program (DXBC hash) | Math | Evidence |
|---|---|---|---|
| Scene | `HDR_PBL` / deferred + forward | linear HDR, R11G11B10F, **before exposure**. Volumetric fog (ours) and SFX are already in it: the post chain runs after the TAA/DLAA point. | asm, cap (`t0 2560x1440 R11G11B10F`), vol-contract §5 |
| Downscale | `DownScale4x4` d1165889…, `DownScale2x2` 64f20e6d… | same as PTDE | asm |
| Bright pass | `BrightPassFilter` f7e5e42b… | same depth rate / `T` as PTDE, but on the **linear pre-exposure** scene, and `div_sat`: `o.rgb = sat(max(s−T,0)/(1−T))`, `o.a = rate` | asm |
| | | input `t0 640x360 RGBA16F` (1/4 res), depth `t2 1280x720`, output `640x360 RGBA16F` at 2560×1440 | cap |
| | | 1 draw/frame in 6,266 lines, **2 draws/frame in 5,870** (second one unidentified) | cap |
| Blur | `GaussBlur5x5` 45a485d1…, `Bloom` dbab53bb… (**byte-identical to `Sfx_Glow_Blur`**), `Star` 2c1756fd… | same as PTDE | asm |
| | | Bloom: 2 draws/frame, `320x180 RGBA16F` → `320x180` (1/8 res) | cap |
| Composite | `HDR_PBL_ColAdj` ac68bbad… | `x = scene + lerp(c56.x, c71.y, sat(bloom.a))·bloom + c56.y·shaft`, then `·E` with `E = key/(clamp(adapted, min, max)+1e-4)`, Hable (W 4), `sat`, `pow(1/2.2)`, matrix, grain | asm, cap |
| | | bloom `t1 320x180 RGBA16F`, shaft `t3 640x360` | cap |
| Weights | — | `c11 = (bloomBegin/100, bloomMul/100·0.16)` and `c71 = (bloomBeginFar/100, bloomMulFar/100·0.16, bloomNearDist, bloomFarDist)`, e.g. `c11 (0.9, 0.08) c71 (0.9, 0.08, 10, 60)` for begin 90, mul 50 | cap |
| | | ×0.16 = `m_dbgBloomStrengthMultiplier` (RVA 0x1A2A134) | cap + exe table |

Side by side:

| | PTDE | DSR |
|---|---|---|
| Bright-pass input | exposed, clipped, gamma | raw linear, before exposure |
| `bloomBegin = 60` means | display value 0.6 | radiance 0.6 (×E 5–40 → far past white) |
| Threshold follows exposure | yes | no |
| Composite space | display (after "exposure", no curve) | linear, before exposure and curve |
| Weight for `bloomMul = 50` | 0.5 [inf] | 0.08 |
| Kernel width on screen | fixed (bloom texture fixed) [inf] | shrinks with resolution |

Not captured in DSR either: the kernel offsets/weights (c22..c52), the pass order between the bright pass and the
bloom, and what the second bright-pass draw feeds. The new recon (below) logs all of them.

**c8 anomaly [cap].** In Firelink and Burg captures the bright-pass c8 looks like a colour, e.g. `(0.1061, 0.1061,
0.1061, 0)` and `(0.1998, 0.1669, 0.1236, 0)`. Elsewhere it is a depth decode, `(0.05007, 3100, −3100, 155.2)`.

- With `c8.x ≈ c8.y` the depth decode is constant (z ≈ 1), so `rate` is pinned at 0 or 1 by the sign of
  `far − near`.
- Firelink's installed row has near 41 > far 40, giving rate 1 (far values). PTDE's 20/60 would give rate 0 (near
  values everywhere).
- The CPU snapshot may be stale (the cb comes from the Map hook), so this is unconfirmed.
- Mode=1 reuses the game's exact depth-rate code on the live GPU constants, so it behaves like vanilla here either
  way. Test plan step 4 checks it.

## 3. Mode=1 (built): `dsr_tonemap.ini [Bloom]`

Three substitutions. Each one is bound only on draws that a per-frame resource trace links to the bloom ColAdj
composites.

How the trace works:

- From a bright-pass draw to the ColAdj draw on the same context, every draw records render target 0, PS inputs
  t0..t3 and its program.
- At ColAdj the trace walks back from t1, through the writers of what each step read, to the bright pass.
- The bright-pass target and the blur targets on that path are remembered. From the next frame on, only draws writing
  them are substituted, and blur draws only inside the bright→ColAdj window.
- The known filter programs follow t0 only; an unknown program in the window follows t0..t3.
- A chain expires after 2 presents without a ColAdj reconfirming it. While one is known, only its own bright pass opens
  a trace window, so the per-draw queries stay off an unrelated second bright pass. The window restarts every present
  and is capped at 256 draws.
- This guards against the `Sfx_Glow_Blur` hash collision and the unidentified second bright draw.

**Coupling.** ColAdj goes display-space only when the Mode=1 bright pass drew in the same window on the same context.
Otherwise, on the first frame, after a lost trace or with an expired chain, ColAdj stays vanilla (or GT7). The game's
linear bloom is therefore never re-read as display-space; the log counts these as "vanilla fallbacks". The exposure
inputs (ColAdj cb0 and t5) are snapshotted at every Mode=1 ColAdj regardless.

**Bright pass** (`shaders/tonemap/bright.hlsl`):
```
E  = key·2^ExposureEV / (clamp(adapted, min, max) + 1e-4)       // exactly what ColAdj applies this frame
g  = saturate(pow(E · scene_lin / G, 1/2.2))                     // PTDE's exposed, clipped, gamma image
T  = lerp(c11.x, c71.x, rate) + ThresholdBias                   // = bloomBegin/100, PTDE units
o  = T < 1 ? saturate(max(g − T, 0)/(1 − T)) : 0,  o.a = rate   // depth rate: vanilla asm, identical output
```
- key, min and max come from the last ColAdj cb0 snapshot. `adapted` is ColAdj's own t5 texture, bound at t5; one
  frame of lag.
- `G` solves `curve(G·0.18) = 0.18` for the live curve (Hable W=4: 2.368). Mid-tones therefore enter the bright pass
  where the displayed image has them, and highlights clip like PTDE at display ≈ 0.88.
- It is curve-independent, so it is the same under GT7.

| displayed (Hable) | 0.60 | 0.70 | 0.80 | 0.90 |
|---|---|---|---|---|
| bright-pass `g` | 0.60 | 0.72 | 0.86 | 1.00 |
| `bp` far (T 0.5) / near (T 0.6) | 0.20 / 0.00 | 0.44 / 0.30 | 0.72 / 0.64 | 1 / 1 |

**Blur** (`bloomblur.hlsl`): the game's 15-tap kernel is read from its own cb0 at the draw and refit as a Gaussian:
```
gain  = Σ w_i                                    // total weight kept (per channel)
sigma = sqrt(Σ w_i |o_i|² / Σ w_i)               // in texels along the draw's axis
out   = gain · normalised Gaussian(sigma · k)    // 97 taps over ±3σ, bilinear
k     = Radius · (bloomTexW / (RefWidth/8))  horizontally,  Radius · (bloomTexH / (RefHeight/8))  vertically
```
- At 1440p with Ref 1024×720: k = 2.5 / 2.0. At 1080p: 1.875 / 1.5.
- k = 1 keeps the game's own program.
- Stretching the 15 game taps instead would leave 2.5-texel gaps, which shows as ringing on small bright sources.

**Composite** (`coladj.hlsl`, `PTDE_BLOOM` permutation, for both curves):
```
x   = scene + shaftW·shaft                                       // bloom no longer added here
col = curve(E·x)  (vanilla Hable or GT7)
g   = pow(sat(col), 1/2.2) + lerp(c56.x, c71.y, bloom.a) · Strength / m_dbgBloomStrengthMultiplier · bloom
out = ToneCorrect matrix(g), grain                               // PTDE's order: bloom before the matrix
```
- The engine multiplier is read in-process from the exe's m_dbg table: the name is checked, and the pointer must
  equal base + 0x1A2A134. If the table does not match, the log says NOT FOUND and the fallback is 0.16.
- `EngineMul` overrides it.

**Knobs** (`[Bloom]`, all live, in the menu under Tone & Exposure / Bloom):

| Key | Range | Default |
|---|---|---|
| Mode | 0/1 | 0 |
| Strength | 0..10 | 1 |
| ThresholdBias | −1..1 | 0 |
| Radius | 0.1..4 | 1 |
| RefWidth (adv) | | 1024 |
| RefHeight (adv) | | 720 |
| EngineMul (adv) | 0 = live | 0 |

### Exact vs assumed

- **Exact by construction:** the threshold space (exposed, gamma), the composite space and order, the ×0.16 undo, the
  near/far depth lerp, and the parameter meaning.
- **Assumed:**
  - PTDE c56.x = bloomMul/100, and PTDE c135.y = 1.
  - The same kernel weights in both games (both CPU-side, uncaptured).
  - PTDE's bloom texture = 1/8 of 1024×720.
  - G maps DSR's linear scene to PTDE's gamma scene. This is scene parity, as in the drawparam study.
- **Differences that remain:**
  - DSR averages the 1/4-res scene in linear space before the bright pass; PTDE averaged clipped gamma texels. Small
    hot spots therefore feed slightly more bloom in DSR.
  - Light shafts stay linear and pre-exposure (the volumetrics lane owns them). PTDE added them in display space as
    well.

### Interplay

- **Curve=1 (GT7):** works. The composite uses the GT7 path with the bloom added after it. Bloom can clip highlights
  GT7 would have kept; that is PTDE's behaviour.
- **ExposureEV:**
  - Mode=1 thresholds follow it, as in PTDE.
  - Vanilla bloom scales with it but its threshold does not.
  - **The installed `dsr_tonemap.ini` has `ExposureEV=4` (×16), not 0.** Mode=1 handles any EV. The lead should know
    the user is running +4 EV on top of the converted tone-map params: the study's "converted set looks darker" turned
    out to be about 4 EV.
- **DLAA/TAA:** the bloom chain runs after the TAA/DLAA resolve, on the anti-aliased image, so there is no jitter
  shimmer from the bright pass.
- **Volumetric fog:** it is in the scene before the TAA, so bright fog, especially sun-lit shafts near the sun, now
  glows by its displayed brightness. Expect more glow in thick sunlit fog than vanilla. `ThresholdBias` +0.05..0.1 is
  the knob.
- **SFX glow:** untouched. It shares the Bloom program; the trace keeps it out.
- **Cost:** two 320×180 passes of 97 taps plus a handful of resource queries per frame. Negligible.

## 4. DrawParam conversion for Mode=1

With Mode=1 the PTDE bloom fields mean the same thing in DSR, so the conversion is the identity:

- `bloomBegin/BeginFar/Mul/MulFar` (s8 → s16, same %), `bloomNearDist/FarDist` copied from the PTDE row the same MSB
  parts use (the study's row pairing).
- PTDE filler rows are skipped and DSR-only rows are kept.

Command:
```
py -3 convert.py --groups bloom_ptde --out staging_bloom --csv proposed_values_bloom.csv
```

- The new group is `bloom_ptde`; the old `bloom` group is the Mode=0 approximation and is kept.
- New `--base` option, defaulting to the game folder, which is read only. The run therefore sits on top of the
  **installed** set (= `staging/`, md5s match).
- New `--csv` option so the installed set's `proposed_values.csv` / `source_ambiguity.csv` are not overwritten. The
  change table now has a `base` column (the value being replaced).
- 135 fields in 44 ToneMapBank rows changed (`out/proposed_values_bloom.csv`); many rows already held PTDE's
  values.
- **Coverage** (`bloom_coverage.py` → `out/bloom_coverage.csv`, using convert.py's own row sourcing): all 65
  ToneMapBank rows that DSR map parts use get a non-filler PTDE source; 27 of them change. No used row keeps a QLOC
  linear-space threshold that Mode=1 would misread.
- `convert.py --identity` (new base logic) still rebuilds all 11 bundles byte-identical to the game folder.
- `verify_staging.py staging_bloom bloomBegin,...` re-parses staged vs installed. Only those six fields differ; a11
  and default are byte-identical.

| Firelink (a10 row 20) | begin / far | mul / far | near / far dist |
|---|---|---|---|
| installed (= DSR vanilla) | 0 / 5 | 0 / 10 | 41 / 40 |
| staged (= PTDE) | 60 / 50 | 30 / 50 | 20 / 60 |

**Mode=0 with these params is not vanilla.** Begin 60 on the raw linear scene ×0.16 gives a weak bloom that differs
from vanilla. Install the staged params together with Mode=1, and restore them if Mode=1 is dropped.

## 5. Verification done (offline)

- DLL builds clean (/W4). md5 `9fad6dcb54ab35207d3c92921011405c` (3.1 MB, commit 713fcd7).
- **Mode=0 is vanilla:**
  - No program, cb, SRV or state is substituted. The trace and the extra queries do not run when Mode=0 and Recon=0.
  - `g_tmColAdjPS.h` (the GT7 / Curve=1 substitute) is byte-identical to `ingame-menu`.
  - `tools/tonemap_test`: 630/630 bit-exact vs the shipped ColAdj on hardware and WARP; GT7 vs CPU ok.
- `tools/tonemap_test/bloom_test`, hardware + WARP, all pass:
  - **Bright pass:** depth rate identical to the shipped program (0 diff); RGB vs CPU PTDE model 3.6e-7. A threshold
    of 1 or more passes nothing, even for clipped input.
  - **Composite:** zero weights give memcmp-identical output to the default permutation (both curves). With weights,
    `out − out(no bloom) = w·bloom` to 6e-8.
  - **Blur:** a flat input keeps the kernel gain. Impulse σ = k·σ_game within 1.1%. At k = 1 the refit vs the shipped
    program differs by 0.009 of a 0.27 peak, which is why k = 1 keeps the game's program.
- The menu harness with the real catalog passes 15/15 and shows the Bloom group. No feature ini was written.

## 6. Open items (the first in-game run with `Recon=1` closes them)

- `bloom chain: …` gives the real pass sequence and sizes, bright → ColAdj t1.
- `bloom kernel: …` gives the game's c22..c52: weight sum and σ in uv. Multiply σ by the RT width for texels.
- `down4x4/down2x2/gauss5x5/star` draw counts and resources.
- `bright: c8 …` settles the c8 anomaly (§2). Only the first bright draw per log interval is captured; test plan
  step 4 checks it visually.
- **The PTDE side stays uncaptured.** If the glow width or strength is off against the screenshot, it is set by eye
  with `Radius` and `Strength`.
- The PTDE screenshot may be from DSfix at a higher internal resolution. If DSfix also scaled the bloom buffers, PTDE's
  glow was narrower than vanilla PTDE's: set `RefWidth/RefHeight` to the DSfix render size, or lower `Radius`.

**Mode=1 has only been verified offline.** Nothing of it has run in the game yet.

## 7. Install list (for the lead, after the user's OK)

Game root = `D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED`.

1. **Back up**: copy the current `dsr_dlaa.dll` (md5 `040769fbba22d739a8755b6dbcdbad33`, the ingame-menu build),
   `dsr_tonemap.ini`, and `param\DrawParam\{a10,a12,a13,a14,a15,a16,a17,a18,a99}_DrawParam.parambnd.dcx` to a new
   folder, e.g. `dsrr shader mod\bloom_backup_<date>\`.
   - Do **not** restore DrawParams from `drawparam_backup_2026-11-22`. That folder is vanilla and would also undo the
     installed tone-map conversion.
   - `drawparam_compare\staging\` equals the installed set (same md5s) and is the second restore source.
2. **DLL**: `dlaa-native\.wt_bloom\bin\Release\dsr_dlaa.dll` → game root `dsr_dlaa.dll`.
   - md5 `9fad6dcb54ab35207d3c92921011405c`, branch `ptde-bloom` 713fcd7.
   - It contains everything in `ingame-menu` d5ae4c3, plus bloom.
3. **ini**: append to the installed `dsr_tonemap.ini`; don't replace it, it holds the user's ExposureEV=4.
   ```
   [Bloom]
   Mode=1
   Strength=1.0
   ThresholdBias=0.0
   Radius=1.0
   RefWidth=1024
   RefHeight=720
   EngineMul=0
   ```
   Commented copy in `.wt_bloom/dsr_tonemap.ini`. Keys are live and in the menu (Tone & Exposure → Bloom).
4. **Params**: `dsrr shader mod\drawparam_compare\staging_bloom\param\DrawParam\*` → `param\DrawParam\`. Only these 9
   change; a11 and default are identical to the installed files.

| file | installed md5 | staged md5 |
|---|---|---|
| a10 | a3e9d13a97e8ba079d71e4ba4a4b4be0 | 002f8abf3131831c974cb91b3f2119fa |
| a12 | 8953fb031907cedc8f94a6cc340fed3f | eba88fea141f95ccaa9bd227462a7e76 |
| a13 | 4219b74354dc7e2b3632cda552a8adc8 | c621ca2524105be31becaa14c231d90c |
| a14 | fe8c3e8d93af232d71d7633f256300da | 050b59dfef007789e9836855d8c0de63 |
| a15 | b5fa76a93c512652586608b49415a26b | 0b5867171466c0247cf4e841233edf03 |
| a16 | 48b202058ad5d7a370d76eef9275e73f | 9805f5eb3d266306a9c63ef640bcc8ef |
| a17 | 736c939efc57850954a59f551ed9d3fb | 31ca6e5dc356ac39238cf9261fcef8b8 |
| a18 | 6e4315be8971967432858a181e46076d | db1a1c9513a35ab6d423cdb11291bf0b |
| a99 | 3a8792987e953647576c359ebd3b40ed | 7f7494d617b30a8b2bf1d5b52e73a219 |

**Restore:**

- Copy the backup back (DLL, ini, 9 param files).
- For a quick A/B with no file swap, set `Mode=0` in the menu. Note that the staged params under Mode=0 give a weak,
  non-vanilla bloom; restore the params if Mode=1 is dropped.

## 8. In-game test plan (Firelink, against the PTDE screenshot)

Set `Recon=1` in `[Tonemap]` for the session. All lines are `[tonemap]` in `dsr_dlaa.log`.

1. **Plumbing, Mode=1**, first 10 s at Firelink:
   - `bloom configured: Mode 1 … m_dbgBloomStrengthMultiplier 0.160000`. NOT FOUND means the table check failed and
     the 0.16 fallback is in use.
   - `bloom chain: bright 640x360 -> … -> bloom 320x180 -> bloom 320x180 -> colAdj t1`, the real pass order. Send this
     line back.
   - `bloom Mode 1: substituted bright ~N, blur ~2N, composite ~N`. Vanilla fallbacks should stay near 0 after the
     first second, and chain trace failures should be 0.
   - `bloom kernel: weight sum … sigma(uv) …`, the game's kernel. Send it back.
2. **A/B Mode 0 ↔ 1** in the menu at the PTDE screenshot spot and camera.
   - Expected with Mode=1: a wide soft glow over the tree branches, wall tops and arch edges against the sky, and the
     brightest sky pushed toward white.
   - Mode=0 on the staged params: little glow.
3. **Width and strength vs the screenshot**:
   - Glow too narrow or wide: `Radius` (0.5–2).
   - Too strong or weak: `Strength`.
   - Too much of the sky or fog glowing: `ThresholdBias` +0.05..0.15.
   - If the PTDE screenshot used DSfix at a high internal resolution, also try `RefWidth/RefHeight` = the DSfix render
     size.
   - Record the values the user settles on.
4. **Near/far (c8 anomaly)**:
   - Firelink near = threshold 60, weight 30%; far (beyond 60 m) = threshold 50, weight 50%.
   - Glow on distant sky/walls should be stronger than on nearby bright surfaces (the bonfire, a lit wall at 5 m).
   - If everything blooms like near or everything like far, the depth rate is pinned. Report the `bright: c8` line.
5. **Interplay**:
   - Toggle `Curve` 0/1 with Mode=1; bloom should look the same, on GT7's base image.
   - Change `ExposureEV` ±1; with Mode=1 the glow amount follows the brightness, as in PTDE.
   - Toggle DLAA (F9); no shimmer in the glow either way.
   - Watch sunlit volumetric fog for over-glow.
6. **Elsewhere**: Burg (row 10), Depths (dark, should barely glow), and one interior plus one bright exterior from
   another area. Check that nothing hazes the whole screen; that would point to a threshold read in the wrong space.
7. **The sky clip itself**: with bloom matched, if the PTDE sky is still whiter, that is the tone curve (PTDE: linear +
   hard clip). It is a separate change ("PTDE curve" in the ColAdj substitute, drawparam study §5.1).
