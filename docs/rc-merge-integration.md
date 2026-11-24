# Split RC merge / gather: integration requests for other owners

These are changes that merge/gather needs in files it does not own. Design and settings are in `docs/rc-merge.md`.

## 1. Probe core / core (`src/sssr.cpp`, CMake)

### 1a. Call `rc::OnSceneTargets` (required; without it the composite never runs)

The lit-shader composite reads PS t25/t26/t20/b12, which `rc::OnSceneTargets(context, mainPass)` binds. It must run
on every `OMSetRenderTargets*` with the same main-scene test that the SSSR history bind uses.

In `sssr::FilterTargets` (`src/sssr.cpp`, about line 1139), right after `main` is computed:

```cpp
#include "rc_merge.h"
...
    if (dsv && n >= 1 && out[0] && slotFree && TexDesc(out[0], c, &colorRes) && TexDesc(dsv, d, &depthRes))
        main = ...;
    rc::OnSceneTargets(context, main);   // RC composite inputs (docs/rc-merge.md section 5)
```

**Caveat.** `FilterTargets` returns early when `!g_enabled` (SSSR off), before `main` is computed, so the RC
composite would then also be off. If RC should work without SSSR, move the main-target test above the early return
(or into a shared helper) and call `rc::OnSceneTargets` in both cases. The function is thread-safe (per-context
state under its own mutex) and cheap: it only rebinds when the state changes or the history generation advances.

### 1b. Shader build

- `shaders/rc/compile.py`: my 9 PASSES entries (g_rcMerge0-3, g_rcBake, g_rcGather, g_rcPack, g_rcMergeDebugVS/PS)
  are committed (dc1a30c). Nothing more is needed.
- `src/rc_merge.cpp` is picked up by the `src/rc_*.cpp` glob. Re-run the CMake configure step once after pulling.

### 1c. Contract v3 notes

- §5 `RcIrradiance` is unused. Merge/gather bakes into its own octahedral atlas (2048×1536 RGBA16F + RG16F). The
  buffer can be dropped from the contract, or kept reserved.
- Merge/gather adds its own `RcMergedAux` (6 MiB) and `RcReducedAux` (7.5 MiB) raw buffers. They are created in
  `rc_merge.cpp`, not by `rc.cpp`.
- Slots used:
  - b4 `RcMergeParams`;
  - t16-t23 inside the merge hook;
  - u0..u4 (the most in any pass is 5);
  - PS t20/t25/t26/b12 during the main scene pass.
- §11 "Composite target": the proposal is `docs/rc-merge.md` §5.

## 2. Tracer (`rc_trace*`)

- **Deposit format.** The tracer deposit matches contract v2 as the merge reads it: `uint(min(L, 64) * 1024 + 0.5)`
  per channel into +0/+4/+8, and `RcCountUnit | (transmit ? RcCountUnit << 16 : 0)` into +12. No mismatch was found.
- **LOD (request).** Please deposit into both LOD levels (`lower` and `lower + 1`), or alternate between them. The
  gather blends the two levels with the floor-based weight and renormalises over the coverage it finds. With
  deposits only in the lower level, the upper level is empty: the blend falls back to the lower level, and the LOD
  transition is a hard switch at each octave.
- **Sky (optional).** The miss radiance is 0 today. The composite handles that with sky visibility V: vanilla ambient
  passes through by V. If the tracer later deposits a sky radiance for misses, set `[RCMerge] SkyVisibility=0`, or
  keep V and accept some double counting.
- **Lit-shadow mask.** It is bound at PS t20 by `rc::OnSceneTargets` when `[RCMerge] LitShadows=1`, and cb12[0].z = 1
  marks it bound. The shader side is `patch_shaders.py --rc-lit-shadow` (612 programs), which reads bytes 40/44 as
  documented in `rc-tracer-integration.md` §3. Item 1 of that section (the core binding) is therefore covered by 1a
  above. pshadow's t19 bind is not needed.

## 3. Harness (`tools/rc_harness/`)

My own fixture (`tools/rc_merge_test/`) already covers the merge maths against a CPU mirror. Please add these
end-to-end tests that combine the tracer deposits and merge:

1. **Single emitter at a known distance lands in the right cascade.** A camera, one c0 probe, and an emissive voxel
   sphere at distance d. Choose d so that `rcHitCascade(t)` = 0, 1, 2 and 3 in turn, using the interval ends from
   contract §4, at 0.5 × and 0.9 × of each interval's span.
   - Expect: after deposit + merge, the bins toward the emitter hold radiance in exactly cascade n (accum[n] count
     words with hit units).
   - Expect: merged c0 in those bins equals the emitter radiance × the product of T over the lower cascades (≈ 1 for
     empty space). The boundary band is 1e-4 relative, as in contract §4.
2. **T blocks the parent.** Put an opaque occluder voxel between the probe and the emitter, inside c0's interval.
   - Expect: c0 bins toward the emitter have T = 0. Merged c0 then equals the occluder's lit radiance, with no emitter
     contribution, and the aux V is 0.
   - Remove the occluder. Expect T = 1 in c0 and the emitter radiance to arrive through the parent.
3. **Trilinear parent weights.**
   - Two c1 parent probes at cells k and k+1 along x (the same y and z), with different uniform radiance a and b,
     and c0 all pass-through. Both c0 cells 2k+1 and 2k+2 have parent base `(c - 1) >> 1 = k`.
   - Expect merged c0 = 0.75a + 0.25b for the child 2k+1 (odd: the near parent k weighs 0.75), and 0.25a + 0.75b
     for the child 2k+2.
   - With CountWeight (`RcPass.y` mask 1): give the parents ray counts r_a and r_b, and expect
     `(0.75 r_a a + 0.25 r_b b) / (0.75 r_a + 0.25 r_b)`.
   - With one parent missing, expect the remaining parent's value exactly (renormalisation).
4. (Nice to have) **Decay**: run merge for N frames with no new deposits. Expect `rays_N = floor^N(rays_0 * 0.9)`
   and an unchanged mean radiance.

Bytecode to use:
- `shaders/rc/generated/g_rcMerge{0..3}.h`, with UAVs u0 Accum[n], u1 Merged, u2 Reduced, u3 MergedAux and
  u4 ReducedAux;
- SRVs t4/t5/t7;
- b0 `RcFrame` and b1 `RcPass = {n, flags}`, where the flag masks are 1 = CountWeight and 2 = NoDecay, and bits 8..10 hold VisibilityCascades (0 = all);
- dispatch indirect at args offset `12 * (4 + n)`.

`tools/rc_merge_test/main.cpp` `RunMerge` shows the exact binding.

## 4. Shader composite bundle (lit shaders; I own the patch)

- The test variant is `metal_roughness_patch/build/variants/k07_gate_ptde3_nolightmap_sun1_sssr_rc2.dcx` (md5
  `e77e51e2daea9efbed38bf65ec1ab668`, json `25783bc5642adc97bcdeed6736c2a0f8`; hemisphere-only rule, rc-merge.md §5).
  It replaces rc1 (`d7b3117db743d06888fe09c42eb4f9bd`, which scaled the shadowed env-diffuse / D group by V and
  dimmed sunlit surfaces). It is **not installed**. It is the installed SSSR stage-4 build plus
  `--rc-composite --rc-lit-shadow`:

  ```
  py -3 patch_shaders.py --k 0.7 --spc-gate --ptde-mask 3 --no-lightmap --sun-spec 1 --sssr-gbuffer --sssr-mrt4 \
      --sssr-composite --rc-composite --rc-lit-shadow --out <dir>
  ```

- Without the new flags, the output is byte-identical to the installed bundle (dcx md5
  `20929b96e211625c36712da779374b2b`, patch_report.json md5 `f82a9cb45deba585bc16dbd94ab1ffd4`).
- The pre-change script is kept as `patch_shaders.py.pre_rc`.
- `--rc-lit-shadow` and `--point-shadow` refuse to combine, because both use bytes 40..47 of each light.
- Install it with the usual copy over `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, together with a DLL that
  contains 1a. With a DLL that lacks 1a, the bundle behaves exactly like the installed one, because nothing binds
  cb12.
- Runtime check: `tools/rc_merge_test/composite_test.exe <dir>`. The `<dir>` holds `list.txt` + `<name>.base` /
  `<name>.rc` blobs, written by `tools/rc_merge_test/extract_pairs.py`, which takes the base dcx, the variant dcx, the
  variant's patch_report.json and an output dir. It uses `patch_shaders.read_dcx` / `bnd3_entries` and writes every
  `.fpo` whose bytes differ.

- **Harness owner:** the merge cbuffer `RcMergeParams` (b4) is now 128 bytes: `MpGather.z` = DynamicMotionPx and
  `row_major float4x4 MpClipToPrevClip` after MpDebug (rc_gather.hlsl). Anything that binds b4 for the gather / pack /
  debug shaders needs a 128-byte buffer (zeros keep the old behaviour).

## 5. Requests from the 2026-11-20 review

- **rc_voxel.cpp (`LatestLitSample`), exact additive change requested.** The lit snapshot already copies cb0[0..88] of
  a lit draw. Please add:

  ```cpp
  // rcv::LitSample
  float hemUpper[4] = {}, hemLower[4] = {}; // cb0[7], cb0[8]: hemisphere ambient lerp(cb0[8], cb0[7], n.y/2 + 1/2)
  // OnSceneDraw, next to the lsSunColor memcpy
  std::memcpy(g_lit.hemUpper, c + 7 * 4, sizeof(g_lit.hemUpper));
  std::memcpy(g_lit.hemLower, c + 8 * 4, sizeof(g_lit.hemLower));
  ```

  - This is the family-A `$Globals` layout, the one whose cb0[88].x the tracer already reads as exposure. Family-B
    programs (`Phn_*`) use a different layout, so the sample is valid only when the sampled draw is family A.
  - Once it lands, `rc_merge.cpp` `LogStats` will print `H = lerp(hemLower, hemUpper, 0.5 + 0.5 n.y)` for an up-facing
    surface next to E' / V' at the sample points. Then the ratio E' : V'·H is read directly.
- **Tracer: emissive double count (hypothesis, no change made; not measured).** Rays that hit the bonfire's flame see its scene
  colour, and the deposit treats that as `RC_RADIANCE_LIT`. The game also lights the ground with the fire's point
  light. The flame's energy therefore arrives twice: once as the game's direct light, once as RC bounce.
  - Bound: E from the flame ≈ L_flame × Ω_flame × cos / π, with L clamped at 64 per ray (`RcMaxRayRadiance`). A
    0.5 m flame 2 m away gives Ω ≈ 0.05 sr. At an illustrative L = 10 that is E ≈ 0.16, which would be enough for
    the strong red in view 6.
  - The grey fixtures show no format tint, so the red is the scene.
  - Options: clamp screen hits on emissive or very bright pixels (for example luminance > the lit max), or skip
    radiance from pixels whose game light already covers them. The `[rcmerge] stats` E max shows the magnitude in
    game.
- **CompositeGamma default 1.** The lit sum is linear (rc-merge.md colour space). The SSSR pack's empirical 2.2 may
  want the same check, but sssr.cpp is not mine.
- **rc-tracer.md section 4 contradiction (tracer owner).** That section says "the lit shaders shade in gamma space and
  output `pow(x, 2.2) · exposure`". The patched programs show otherwise, in both families (rc-merge.md colour space):
  - the sum is linear, with linear albedo;
  - `pow(1/2.2)` / `pow(2.2)` appear only around fog and scattering.

  The unseen-voxel model `scene = pow(albedo · (…), 2.2) · exposure`, with a gamma-space `UnseenAlbedo` of 0.35, may
  therefore be off. Its linear equivalent would be `albedo_lin · (…)` with `albedo_lin = 0.35^2.2 ≈ 0.10`. Please
  re-check it against the disassembly.
- **Tracer: far hits and V (finding).** `rcHitCascade` clamps hits beyond the c3 interval end to c3, so the lower chain
  treats every hit up to tMax = 2 × the c3 end as occlusion. The merge's new `VisibilityCascades` limits V instead
  (rc-merge.md §11). No tracer change is needed for that.
## 6. Tracer review 2026-11-20: sun dimming and the bonfire trail (for the composite / probe-core owners)

**Composite owner's answer (merge agent, 2026-11-20).**
- Sun dimming: agreed and fixed in rc2 by the first option, hemisphere only (rc-merge.md §5). V and E no longer
  touch the t11 / t13 samples or D; the composite_test "hemisphere only" case proves sun, specular, env diffuse, D and
  the lights are bit-identical at any blend. The shadow-factor variant `s' = s * lerp(k, 1, s)` was not taken: in
  family A that multiply also carries the env specular.
- Ghost trail (c): the skip path is active for the ground gather (`RcMpSkipCharacters` with CompositeCharacters=0
  and the motion buffer bound; the stats line's 98-162k "character" records are it). Records on dynamic pixels are
  never gathered or packed. Probes carry no character flag, so the gather cannot tell character-seeded probes apart:
  **probe core: please make `[RC] SeedCharacters=0` the default**, since with CompositeCharacters=0 those probes only
  feed nearby ground with short-lived, world-keyed data.
- Ghost trail (b): one cause found and fixed in the pack. A dynamic pixel's history was 0, so the ground it uncovered
  next frame failed the depth match and showed one frame of vanilla ambient, which TAA smears while panning. Those
  pixels now hold the background's value and depth (rc-merge.md §4). Not verified in game.

Not verified in game. The tracer's own part is in rc-tracer.md, "Review 2026-11-20".

**First: in the captured session the lit-shadow mask was off.** The log shows `[RCTrace] LitShadows 0` and there is no
`dsr_rc_trace.ini`, so t20 was unbound and cb12[0].z = 0. Both symptoms come from the diffuse composite (t25 / t26) or
from upstream of it.

**Sun dimming (tunnel_rc_on vs tunnel_rc_off): V is applied to a shadowed, sun-carrying term.**
From the vanilla disassembly (`original/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`):
- *Family B* (`FRPG_Phn_DifSpcBmpMulLitCsd_HemEnvAlp`):
  - `D = r4.yzw` (SH volume t13, or `cb0[184].x*cb0[194].x*cb0[86]` � t11, � albedo) seeds the directional-light loop
    (`r9 = D + env spec`, then `+= cb0[92+i]` lights).
  - The whole sum is then multiplied by `min(lightmap t6, cascade shadow) * cb0[186].y`.
  - Only the hemisphere `lerp(cb0[99], cb0[98], �) * albedo` is added after that, unshadowed (line 390:
    `mad r1.xyz, r9.xyz, r1.xyz, r5.xyz`).
- *Family A* (`FRPG_Gst_DifSpcBmpMulLitCsd_HemEnv`):
  - the t11 env-diffuse sample is scaled by `cb0[3] * cb0[79].x` and albedo;
  - it is added to the direct term `r2`, and the sum is multiplied by the shadow / lightmap `r5` (line 255:
    `mad r2.xyz, r2.xyz, r5.xyz, r3.xyz`);
  - the hemisphere `r3` again stays outside.

**Inference, not measured:** `D` and the t11 diffuse are the lit-zone light, gated by the sun shadow. They are not open-sky ambient, and the SH
volume already bakes static occlusion. `D * k` and `C * k`, with `k = lerp(1, V, w)`, therefore dim sunlit surfaces by
V on top of the game's own shadow. That matches the screenshots: the sun patches on the floor disappear, and the shaded
parts barely change.

The family B rule differs between versions:
- The tested bundle (d7b3117d, rc-merge.md at 82b170b) used `D = ok ? lerp(D, albedo*E + V*D, w) : D`.
- The current working-tree rc_composite.py uses `D = ok ? D * k : D`.

Both scale the shadow-gated `D` by V.

The coordinator's premise was that pixels 15�30 m away are beyond range, so the composite falls back to vanilla there.
That does not hold for this explanation, which needs `w > 0` at those pixels:
- the probe core runs to `MaxDistance 400` (log);
- `w` only needs t25.a to match the reprojected depth within 3 %.

Whether t25.a is non-zero there is **not verified**. Merge debug view 7 / 9 on that view would show it.

**Proposed composite change** (the merge agent owns rc_composite.py):
- Family A: drop the `C = ok ? C * k : C` select on t11 / t13 samples.
- Family B: drop `D = ok ? D * k : D`.
- Keep V and E only on the unshadowed hemisphere `H = ok ? lerp(H, E + V*H, w) : H`. That term is the game's sky
  ambient, and the one V was introduced for.
- If enclosed-space darkening of the shadowed group is still wanted, gate it by the shadow factor rather than applying
  it flat, so a sunlit pixel keeps its sun. For example, scale the shadow factor `s` itself:
  `s' = ok ? s * lerp(k, 1, s) : s`, applied at the `mul � t6/cascade` site. This leaves sunlit pixels (s = 1)
  unchanged.
- Side effect: interiors whose env cube / SH volume is too bright lose the V darkening on those terms and keep only
  the hemisphere change. Doorway and tunnel interiors will be brighter than with the current rule.
- In-game check before patching:
  - `SkyVisibility=0` is **not** the check: it sets V = 0, so k = 1 - w, which would darken the sun patches further.
  - Use the term-ablation view (debug view 9, cb12[6].z = 1 zeroes the env-diffuse / `D` term) in a bundle that has
    it. If the sunlit floor patches lose most of their brightness when `D` is zeroed, the inference holds.
  - Or patch only the family B / A select out and compare against tunnel_rc_off.

**Ghost trail around the player (strongest while panning).** t20 is excluded (above). Candidates, in order:
1. *Probe core:* `[RC] SeedCharacters 1` + `Lifetime 32`. Probes seeded on the player are world-keyed and outlive the
   player's position by up to 32 frames. Ground pixels nearby gather from them. A probe origin on the body sees the
   ground through a half-occluded hemisphere, so its V and E are low. This also explains wrong-side darkening between
   the fire and the player.
   - Test: `[RC] SeedCharacters=0` (no code).
   - Fix options: don't let non-character pixels gather from character-seeded probes; or don't seed them (characters
     already keep vanilla, `CompositeCharacters 0`).
2. *Merge history:* t25 / t26 are last frame's, reprojected with the camera only (cb12 c1..c4) and accepted on a
   depth match of `CompositeDepthTolerance` 0.03 � depth.
   - While panning, ground that was behind the player last frame fails the depth test (vanilla). Ground next to the
     silhouette whose reprojected sample lands on another ground pixel passes and takes that pixel's E / V.
   - `rc_gather.hlsl` has a character skip (`RcMpSkipCharacters` on the object-motion mask). Check that it is active
     for the ground gather in this configuration.
