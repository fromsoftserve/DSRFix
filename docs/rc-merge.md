# Split RC merge, bake, gather and composite (DSR)

Status: 2026-11-19, first complete version. Verified offline only (fixtures below). Nothing here has run in game yet.

Owner files:
- `shaders/rc/rc_merge.hlsl`, `rc_merge_common.hlsl`, `rc_gather.hlsl`, `rc_gather_common.hlsl`;
- `src/rc_merge.cpp`, `include/rc_merge.h`;
- `tools/rc_merge_test/`;
- `metal_roughness_patch/rc_composite.py`, plus the `--rc-composite` / `--rc-lit-shadow` flags in `patch_shaders.py`.

Interfaces it consumes: `docs/rc-contract.md` v3 (§5 buffers, §10 deposits, §11 merge semantics) and
`docs/rc-tracer-integration.md` §3 (lit-shadow tags). What other owners have to do is in `docs/rc-merge-integration.md`.

## 1. Frame flow

The flow runs inside the merge hook (`rc::RegisterMerge(&RecordMerge)`), after the tracer's deposit and before SSSR:

| Step | Pass | Dispatch | Reads | Writes |
|---|---|---|---|---|
| 1 | clear aux + atlas (first frame, or when the core reports `kFlagCleared`) | | | |
| 2 | `CSMerge` c3, c2, c1, c0 (4 permutations `RC_MERGE_CASCADE=n`) | indirect, args 4+n: one 64-thread group per active probe | t4 table, t5 probes, t7 counters | u0 Accum[n] (decay in place), u1 Merged, u2 Reduced, u3 MergedAux, u4 ReducedAux |
| 3 | `CSBake` | indirect, args 4: one group per active c0 probe | t5, t7, t17 Merged, t19 MergedAux | u0 atlas A (RGBA16F), u1 atlas B (RG16F) |
| 4 | `CSGather` | 8×8 threads per record tile (records = `RcScreen.zw`) | t0 depth, t1 G-buffer, t2 motion, t4, t5, t21/t22 atlas (s1 linear) | u0 gather (RGBA16F per record) |
| 5 | `CSPackFill` (`CSPack` + the fill base in one pass) | full resolution; one 8×8 group = one fill level-0 cell | t0, t2, t23 gather | u0 history A (RGBA16F), u1 history B (R16F), u2/u3 fill level-0 mean / weight |
| 6 | b12 update | `UpdateSubresource` (reprojection of this frame for the next frame's lit pass) | | |
| 7 | debug view (views 1-7) | full-screen draw into the TAA input colour | | |

The lit pixel shaders read the history during the next frame's main scene pass (`rc::OnSceneTargets`, §5). The history
is therefore one frame old. It is reprojected and depth-checked like the SSSR history.

History B.y (`Vfar'`, AO split only) is RC's probe-resolution ratio, unless `RcMpLvfFar` (flag 64, `[AO] LvfFeedsRC=1`, LVF-AO's far field ran with the split this frame, same pixel grid) is set: then `CSPackFill` reads LVF-AO's full-res filtered `V_far` at t27 instead, so AO and GI share one far occlusion without writing `V_far` into `t8` or `t28` (`docs/lvf-ao-port.md`, Option A ownership & RC GI link).

## 2. Merge (PTDE light mode 1, plus the DSR changes)

Per active probe of cascade n (top-down, n = 3..0):
- Lane 0 reads the probe's index (the active-list row) into groupshared memory.
- Lanes 0..7 resolve the 8 trilinear parents in cascade n+1 with `rcFind((c - 1) >> 1 + o, level, n + 1)`. They store
  the parent index and weight (0.75 / 0.25 per axis) in groupshared memory.
- Each lane handles bins `lane, lane + 64, ...`.
  - `R = sums * RcCountUnit / (RcRadianceScale * rayUnits)` and `T = passUnits / rayUnits`.
  - `parent` is the weighted mean of `RcReduced[n+1](bin)` over the parents. Missing parents and `RcNoReduced`
    slots are skipped, and the weights are renormalised.
  - With `CountWeight` the weight is trilinear × the parent's ray units (DepositCount weighting, PTDE
    QualityInterpWeight). The ray units come from `RcReducedAux`.
  - `L = R + T * parent`.
  - `V = T * V_parent`, the sky visibility: the fraction of rays that escaped every cascade. Above c3, or where no
    parent has data, `V_parent = 1`.
- **Sparse:** an empty bin (0 ray units) reads only its count word and writes 0. It contributes nothing to its group of 4.
- **Store:**
  - c0 goes to `RcMerged` (R11G11B10) and `RcMergedAux` (V unorm16 | min(rays, 65535) << 16).
  - n ≥ 1 goes to `RcReduced[n]` as the mean of the valid lanes in each group of 4 bins. It uses `RcNoReduced` when
    none of the 4 is valid. `RcReducedAux` holds the group's V and summed rays.
  - `Reduced[n+1]` is read through the UAV, because SRV and UAV views of one buffer cannot both be bound.
- **Decay (ratio-preserving, PTDE):** `keptRays = floor(rays * keep)`, with `keep = RcParams.w` (0.9). The sums and
  pass units are scaled by `keptRays / rays`. Mean radiance and T are preserved, only the confidence drops. The
  `RcPassInfo.y` flag mask 2 (NoDecay) skips the decay, for the harness. Mask 1 is CountWeight.

The PTDE optimisations are all kept:
- one workgroup per probe, with the 8 parents in groupshared memory;
- pre-averaged parents (`RcReduced`, groups of 4 children = 1 parent bin, Morton order);
- sparse empty bins;
- ratio-preserving decay;
- indirect dispatch from the core's args.

## 3. Bake (octahedral, new)

There is one 64-thread group per active c0 probe. The probe gets an 8×8 tile (6×6 octahedral interior plus a 1-texel
folded border) in a 2048×1536 atlas: 256 tiles per row and 49152 tiles, one per c0 local index.

For texel direction d:
- `A = (Σ c·L, Σ c·V) / Σ c` and `B = (Σ c [bin has rays] / Σ c, probe ray units / 1024)` (scaled so 32 × 65535 units stay inside RG16F; only the relative weight is used), with `c = max(dot(bin dir, d), 0)`
  over all 32 bins.
- A is premultiplied by coverage, so a bilinear fetch divided by the interpolated coverage stays unbiased where a
  probe saw only part of the sphere.
- The border texels decode to the folded direction (`rcBakeTexelOct`), so bilinear filtering across the tile edge
  does not need a separate border copy.

**Contract deviation.** The atlas replaces the contract's `RcIrradiance` ambient cube (§5), which nothing writes or
reads. Six faces could not express the 32-bin cosine lobe that the octahedral tile keeps.

## 4. Gather and pack

**Gather** runs at record resolution (`RcScreen.zw`, stride 2).
- Surface: depth, then the camera-relative position. The normal comes from the G-buffer (MRT, w ≤ 1.5), or else
  from a depth normal (the shorter one-sided difference, ignoring a zero one at the screen edge), facing the eye.
- LOD: `wanted = RcParams.y * pixelWorld(z)`, `lower = rcLevelForCell(wanted)` (floor, D8), and
  `wUpper = rcLodUpperWeight(wanted, lower, LodOverlap)`. With `LodOverlap = 1` the blend is linear over the octave.
- At each of the two levels: trilinear over the 8 c0 probes around `p = rel + n * NormalOffset * cellSize(lower)`.
  - The weight is trilinear × probe ray units (`CountWeight`) × coverage. There is one bilinear atlas fetch per probe.
  - The two levels are summed premultiplied and renormalised by the total coverage. A level with no data (the tracer
    deposits into the lower level only, contract §4) falls back cleanly to the other (verified: fixture `field-lower-only`).
- Output: RGBA16F (E = cosine-weighted mean radiance, V). `a = -1` where nothing was found. In that case r holds
  the reason (`rc_gather_common.hlsl` `RcGather*`; pack and the composite test only a < 0):

  | Code | Reason |
  |---|---|
  | 1 | sky / no depth |
  | 2 | beyond `RcParams.x` |
  | 3 | character skipped (`CompositeCharacters=0`) |
  | 4 | degenerate depth normal |
  | 5 | no c0 probe at any of the 16 corners |
  | 6 | probes found, none with rays towards the normal |

**Pack** runs at full resolution. It does a depth-aware 2× upsample of the 4 surrounding records: bilinear + 0.02,
times `exp(-dz / tol)`, with records rejected beyond 4·tol, where `tol = UpsampleTolerance * z`. If none of the 4
qualifies, the 4×4 records around them are tried with the depth weight only, which fills thin disocclusion lines and
isolated starved records. The pixel falls back to vanilla only if that also finds nothing (fixture: a 2×2 record hole
is filled). It then converts to
shading space exactly like the SSSR pack:
- History A = `(pow(|E / CompositeExposure|, 1 / CompositeGamma) * CompositeGain, view depth)`. The default
  `CompositeGamma=1` makes this linear (see colour space).
- History B = `pow(V, 1 / CompositeGamma)`, or 0 with `SkyVisibility=0`.
- Dynamic pixels get no RC unless `CompositeCharacters=1`; the lit shaders keep the vanilla ambient there.
  - Dynamic means: in the game's velocity pass (motion x < 1), and with `DynamicMotionPx > 0` also moving by more
    than that many pixels beyond the camera-only reprojection of the pixel's depth (b4 `MpClipToPrevClip`, the
    conventions of core.cpp's motion vector pass). The velocity pass (`FRPG_*_Vel` / `VelAlp`, o0.xy =
    0.5 (ndc_cur - ndc_prev)) draws more than characters: alpha-tested props and foliage, motionless or not, so with
    the default 0 (the old rule) all of those count as characters. That is the likely source of the 17% "character"
    records (98-162k); `DynamicMotionPx=1` is the in-game A/B (the drop in the stats line's character count is the
    measurement; SSSR debug mode 13 shows which surfaces are in the velocity pass). Not the default yet: a standing
    character's sub-pixel motion would flip it between vanilla and RC ambient.
  - With `BackgroundFill=1` (default) their history pixels are not 0: they hold the background value and depth (valid records within 4 records, depth
    band of the farthest one). Next frame the ground the object uncovers reprojects onto a matching history instead
    of getting one frame of vanilla ambient, which TAA smears into a trail while panning (the tracer's lead (b) of
    the 2026-11-20 ghost review; the same fix as the tracer's lit-shadow mask, 9d3b050). The object itself fails the
    lit shader's depth match there and stays vanilla. Fixture: the moving half of a plane holds the static half's
    value and depth for 6 pixel columns, the sentinel beyond.
  - A dynamic pixel (inside the RC range) left without a background value gets history `(0, 0, 0, 65024)`, the
    sentinel `RcHistDepthDynamic` ("a surface far behind"). The lit shaders then see the history behind the pixel and
    keep vanilla, also with the history fill below, which reads depth 0 as "not seen last frame". Before 2026-11-20
    these pixels had depth 0, which only ever meant vanilla.
  - **`NeutralDynamic=1` (default since the 2026-11-20 review, fix D)** replaces the sentinel: such a pixel gets its
    own depth with E = 0 and V = 1. Next frame the object matches its own history and the composite reproduces vanilla
    exactly (`E + V·H = H`, `k' = 1`; composite_test "fill-neutral-self" and the bit-exact "opensky" case). Background
    uncovered from behind it reprojects onto a history surface in front of it and takes the history fill
    ("fill-uncovered"), instead of the vanilla strip the sentinel produced beside the player while turning (the
    sentinel read as "history behind", which no fill rule touches). `CSFillBase` skips these pixels with CSPack's own
    dynamic test (it binds depth t0 and motion t2), so the fill never averages the neutral values in. Fixtures: pack
    writes the neutral history beyond the 6 background-fill columns and no sentinel; history-fill mode 2 keeps the
    empty cells a convex mix of the real values. `NeutralDynamic=0` restores the sentinel.

**History fill** (`FillFallback`, 2026-11-20). The history is one frame old. A surface hidden last frame has no
matching history: it was behind something nearer (near-camera foliage, the player, a pillar the camera moved past) or
off screen (a fast turn). Until now such pixels fell back to vanilla ambient for a frame. With the rc3 env-diffuse
rule that is a bright flash on a darkened wall (video 2026-11-20 08-48-49). After pack, a push-pull pyramid fills every
gap:
- `CSFillBase`: one level-0 cell per 8×8 history pixels holds the mean of the valid pixels (history A rgb, history B)
  and the valid fraction. Depth 0 and the dynamic sentinel do not count. Since 2026-11-21 the DLL computes this inside
  the pack (`CSPackFill`: the 8×8 pack group reduces its own pixels in groupshared, validity tested on the fp16 values
  as stored); `CSFillBase` remains as the reference that rc_merge_test `pack-fill` compares against (history
  bit-identical, weight identical, mean up to summation order).
- `CSFillDown`: level k+1 = the weighted mean of the 2×2 cells below, weight = mean valid fraction (sizes rounded up,
  down to 1×1).
- `CSFillUp`, from the top: `fill_k = lerp(bilinear(fill_k+1), mean_k, saturate(2 w_k))`. The top is `mean_top`, or
  a = -1 when no history pixel was valid.
- The fill is a plain mean of nearby valid history, with no depth preference.
- The lit shaders read level 0 at PS t27 (§5). At 1440p: 320×180 cells, 9 levels, about 19 small dispatches; timer
  `fill`.
- Fixture `history-fill`: cells over valid history keep their value, empty cells get a convex mix of the valid values
  (no junk, no sentinel), and a history with nothing valid gives a = -1 everywhere.

## 5. Lit-shader composite

`OnSceneTargets(context, mainPass)` binds the following during the main scene pass, and only while the history is less
than 250 ms old. It unbinds them otherwise.

| Slot | Content |
|---|---|
| PS t25 | history A |
| PS t26 | history B |
| PS t20 | `rctrace::LitShadowView()` (if `LitShadows=1` and the tracer has one) |
| PS t27 | history fill, level 0 (§4; RGBA16F E rgb, V, a = -1 = no data) |
| PS b12 | c0 = (CompositeDepthTolerance, Blend or 0 in debug views 8/9, lit-shadow bound 0/1, magic 16384); c1..c4 = reprojection rows (camera-relative world → last frame's clip, with the eye delta, as SSSR); c5 = NDC → pixel (c5.zw includes this frame's subpixel jitter with `JitterCompensation=1`: history texel p holds what the jittered render drew at p); c6.x = 0.5 (lit-shadow mask scale), c6.y / c6.z = 1: ablate the hemisphere / the env diffuse + family-B D (view 9 only), c6.w = RC range (`MaxDistance`); c7 = (FillFallback, 1/8 pixel → fill cell, last fill cell x, y) |

**History fill in the fetch block (`--rc-fill`, bundle rc4).** With `d = history depth - current depth` and
`tol = CompositeDepthTolerance · current depth`:
- `|d| < tol`: the history, as before. The fill does not touch these pixels, which are bit-identical to rc3.
- `d < -tol`, so the history surface lay in front of this pixel or there was none (depth 0, off screen), and the pixel
  is inside the RC range and the fill cell has data: E, V come from t27 at
  `clamp(px / 8, 0, last cell)`, at weight `Blend · FillFallback`.
- Otherwise (the history surface is behind this pixel: a character, foliage or another moving object in front of
  last frame's background, or the dynamic sentinel): vanilla, as before.
- Unbound cb12 still fails the magic test and gives vanilla bit for bit. `FillFallback=0` gives the rc3 behaviour with
  the same files.

These slots are free in all 1988 lit programs: PS t19-t23, t25+ and cb12 are unused by vanilla, t24/cb13 belong to
SSSR, and t19 belongs to pshadow.

**`patch_shaders.py --rc-composite`** (needs `--sssr-gbuffer`; applied to the programs that got the SSSR G-buffer patch).
- A fetch block at the top of the shader (3 new temps):
  - reproject v1 and load E/depth (t25) and V (t26);
  - `w = depth match && magic ? Blend : 0`, `ok = w > 0`, `k = lerp(1, V, w)`.
- **Rule: hemisphere only** (since 2026-11-20; bundle rc2). In both families only the unshadowed hemisphere colour is
  composited: `H = ok ? lerp(H, E + V * H, w) : H`. Every patched program has exactly one hemisphere site with the
  constants checked (A: cb0[7]/[8], B: cb0[98]/[99]); programs without one are skipped.
- **Indirect-diffuse term map** (vanilla disassembly; shares in game: view 9, not measured yet):

  | Term | Family A (gFC_ layout, 601: Phn 294, Gst 150, Sfx 144, Snow 12, NtoA 1) | Family B (DL_FREG layout, 432: Phn 216, Gst 216) | Shadowed? | RC |
  |---|---|---|---|---|
  | hemisphere | `lerp(cb0[8], cb0[7], n.y/2+1/2)` × albedo | `lerp(cb0[99], cb0[98], n.y/2+1/2)` × albedo | no, added after the shadow multiply | `E + V·H` |
  | env diffuse / SH | t11 (and t13 in `EnvLerp`) cube, LOD 0, × cb0[3] × cb0[79].x × albedo | `cb0[187]` branch: SH volume t13 (3D) + t11 cube × cb0[184].x·cb0[194].x·cb0[86], × albedo = D | yes: × shadow/lightmap r5 (A) or × min(lightmap t6, cascade shadow) · cb0[186].y (B) | vanilla |
  | SAO | t8 × the ambient + shadowed sum before the sun lobe (cb0[90].w) | not seen in `Phn_…HemEnvAlp` | | vanilla |
  | env specular | t12 cube (mip by roughness), in the shadowed group | t12 / t14 cubes, seed of the light sum | yes | vanilla |
  | sun / directional | sun lobe r7 (`--sun-spec`), clustered lights | 3 directional lights cb0[92..97] added to D + spec, then shadowed | yes | vanilla |
  | lightmap / vertex colour | lightmap multiplier removed by `--no-lightmap`; vertex inputs v4 / v8 / v9 not traced | lightmap t6 inside the shadow factor; vertex inputs not traced | | vanilla |

- The env-diffuse / D group carries the sunlit-zone light: it is multiplied by the shadow factor, so the earlier rule
  (`C = C·k`, `D = D·k`, k = lerp(1, V, w)) dimmed sunlit surfaces by V (tunnel A/B, tracer review §6 of
  rc-merge-integration.md). Family B's hemisphere was not composited at all before rc2.
- Inference, not measured: the "no change in the passage" Home A/B would follow if those walls are family B (only
  their D was scaled, and D is small where the shadow factor is low). Family B is the `Alp`, `PntSS` and `PntSSSS`
  variants (alpha-tested, and the point-light variants with 2 / 4 shadowed lights, plausible near torches); family A
  is plain `HemEnv`, `Lerp`, `PntS`, `Parallax`, `Subsurf`. It would not follow if the walls are family A (their
  hemisphere was already composited in rc1): then either the hemisphere share is small there or the lit-shader depth
  match fails. View 9 with a stat point on a passage wall separates these: a high hemisphere share with still no
  rc2 A/B change means the depth match.
- So V and E now reach nothing but H: sun, specular, env diffuse, D and the lights are bit-identical to vanilla at any
  blend (composite_test "hemisphere only": with H ablated, blend 1 equals blend 0 bit for bit in all 1033 programs;
  the rc2-pre bundle with the old rule fails it in 1032). A sunlit pixel still gets the hemisphere change
  `albedo · (E - (1 - V) · H)`, as any pixel does; with SkyVisibility=1 and V ≈ 1 in the open that is ≈ albedo · E,
  but at the measured V mean 0.5-0.6 sunlit surfaces still lose `(1 - V)` of their hemisphere share (view 9). Making
  them fully vanilla would need the H change gated by the shadow factor at the final `mad` that adds H · albedo after
  the shadow multiply; not done.
- **Shade-gated env diffuse, `--rc-shade-env`** (2026-11-20; bundle rc3, md5 `53072f6586674bf6b7b46e579227019a`,
  `build/variants/k07_gate_ptde3_nolightmap_sun1_sssr_rc3.dcx`; not installed yet).
  - Why: view 9 in the Undead Burg tunnel (log 2026-11-20 04:15) put the hemisphere at -4..12 % of the lit output
    at three of four stat points (41 % only in a near-black corner), and env diffuse / SH at 25-85 %. So with the
    hemisphere-only rule the RC A/B was ~1.7/255 of mean luminance.
  - Rule: `sigma` = the game's own sun-shadow amount, `min(facing + PCF, 1)`, the scalar fed to
    `1 - fade·cb0[22|122]·sigma` (0 = sunlit, 1 = full shade). Captured into a 4th temp R.w (0 until then).
    `k' = 1 + w·sigma·(V - 1)`.
    - A: every t11 / t13 env sample after the capture: `C = ok ? C·k' : C`.
    - B: D is copied at the cb0[187] endif. The light accumulator ACC (`out = ACC·shadow + H·albedo`) must be seeded
      with D at weight 1 and only accumulated afterwards. Then `ACC = ok ? ACC + D·(k' - 1) : ACC` right before
      the final mad.
  - Sunlit pixels (sigma = 0) are bit-identical to rc2. This is proven with a test build that captures sigma = 0
    (`RC_SHADE_TEST_SIGMA0=1`): composite_test rc2 vs that build gives 0 of 516 programs changed at blend 1. Against
    the real-sigma build, all 516 change.
  - Fallback cases versus the pre-RC bundle stay bit-exact (0 of 1051).
  - Bounce E is still added only through H (outside the shadow multiply).
  - Coverage: 400 of 601 family A, 116 of 432 family B. The rest stay on the hemisphere-only rule; the report json
    `shade` field says why:
    - 364 have no sun-shadow site (Lit____ / no shadow);
    - 136 B programs have ACC scaled after the D seed (`___` variants, PntSS);
    - 16 B programs have no matched final mad.
- At `w = 1` the hemisphere ambient is `albedo * (E + V * hem)`. Open sky keeps the game's own ambient, and an
  enclosed space gets the traced bounce only. That is why V exists: the tracer's miss radiance is 0.
- Term ablation for view 9: `cb12[6].y == 1` zeroes H, `cb12[6].z == 1` zeroes every env-diffuse sample and D, after
  the composite and regardless of the depth match. Unbound cb12 reads 0.
- Skipped (vanilla): 336 magenta stub programs, 24 Snow / FaceEye programs with different branch shapes, and 2
  `NtoA` programs without v1.
- Every write is a `movc` on the game's own register. Unbound slots read 0, so w = 0 and the output is vanilla bit
  for bit (verified, §7).

**`--rc-lit-shadow`** (612 programs with the clustered light loop; it excludes `--point-shadow`, which owns the same
bytes):
- Next to the light's position load, it loads bytes 40..47 (channel, tag).
- Inside the light's range test, if `tag == 'RCLV' && cb12[0].z == 1`, it loads
  `s = t20.Load(int2(v0.xy * cb12[6].x))[channel]`.
- At the contribution accumulate, it applies `contribution = tagged ? contribution * s : contribution`.
- 30 programs with a different loop shape are skipped.

**Colour space: linear, `CompositeGamma=1` (default since the 2026-11-20 review; it was 2.2).** This is a correctness
change and is untested in game. It makes the bounce weaker (E = 0.02 stays 0.02 instead of 0.17), so it does not by
itself make the effect more visible. `CompositeGamma=2.2` restores the old behaviour.
- The patched lit programs sum in linear space. In `Gst_DifSpcBmpMulLitCsd_HemEnv`, for example:
  - the albedo `r11` is `pow(tex × cb0[9], 2.2)`;
  - the hemisphere `lerp(cb0[8], cb0[7], n.y/2 + 1/2)` and the env-diffuse cube are multiplied by it and added to the
    light loop (lights × π);
  - a `pow(x, 2.2)` sky term is added to the same sum;
  - only then is the sum taken to `pow(1/2.2)` for the fog lerp and back with `pow(2.2) × cb0[88].x`.
  So scene colour ≈ lit sum × exposure.
- Family B has the same shape (`Phn_DifSpcBmpMulLitCsd_HemEnvAlp`, the `cb0[187]` SH-volume / env-cube branch):
  - the albedo is `pow(…, 2.2)`;
  - the fog lerp `cb0[103]` runs on the linear sum;
  - `pow(1/2.2)` and `pow(2.2)` appear only around the `cb0[195]` scattering branch. The tracer's E (scene colour, `RC_RADIANCE_LIT`) divided by
  `CompositeExposure` (= cb0[88].x, logged by the tracer: 1.000 at Firelink) is already in the lit-sum space.
- With 2.2, `pow(1/2.2)` inflated both terms: E = 0.02 became 0.17 (×8.4) and V = 0.3 became 0.58.
- E is the cosine-weighted mean radiance, the same quantity the hemisphere colour stands for (ambient = albedo × H), so
  no further π factor applies.
- `CompositeGain` stays as an artistic knob. `CompositeGamma=2.2` is still available for A/B.

### Probe pool and counter readback (`[RC]`, review fixes B and C, 2026-11-20)

- **`EarlyEvict=1` (default).** CSSeed's thread 0 sets the current frame's pressure slot for every cascade whose
  occupancy (high-water − free top, after this frame's lifetime pass) is above 80 % of its capacity. The next
  CSLifetime then frees probes unseen for `RcPressureFrames` (4) frames, as it already did one frame after allocation
  failures. Before, eviction started only after a frame of failures, so a fast turn gave one frame of "no probe"
  holes, a few good frames, then failures again (the 7-frame sawtooth of the review). rc_harness "lifetime": on/off
  × 90 / 80 / 50 % occupancy. `EarlyEvict=0` restores the failure-only rule.
- **Counter readback.** An 8-slot ring of staging copies; every pending copy is polled each frame (DO_NOT_WAIT, oldest
  first) and never overwritten before it maps. The old 3-slot ring tried each copy once, so with a deep GPU queue
  the `[rc] frame N` counters stayed identical for thousands of frames (and `AdaptC0` saw no fresh counters).
- **Interval maxima.** Every `[rc] frame N` line now ends with `Interval: R frames read back (S not sampled, newest
  frame F), frames with alloc fail A, with table full T; max alloc fail …, max table full …, max live …, max pending
  P` over all readbacks since the previous line. One-frame allocation failures are visible in the log without video.
- Side effect: `AdaptC0` now gets fresh counters every frame, as designed. With `C0CellPixels < C0CellPixelsMax` it
  therefore reacts faster than before (shrink 1 % per frame below 60 % occupancy, grow on failures).

### Exact next-frame eye (`[RCMerge] ExactEye`, 2026-11-21)

The composite cb is written at frame N's TAA point, before frame N+1's eye is known there, so it predicted the step
(last frame's step). The analysis below measured that prediction as the main motion-flicker cause (2026-11-21 log:
8-21 % of pixels jumped and 1-10 % fell back to vanilla with the assumed step, 3-10 % and 0.1-0.5 % with the true
step). The game records its frames on deferred contexts, and frame N+1's TAA draw (whose constants carry the eye at
offset 1248) is usually recorded before frame N+1's lists execute. So:
- `rc::OnSceneTargets` marks a deferred context that recorded main-pass composite binds; `FinishCommandList` (and the
  TAA split) moves the mark to the finished list (`rc::OnFinishCommandList`).
- `WriteComposite` keeps frame N's world -> clip and arms the rewrite.
- `ExecuteCommandList` on the immediate context: before the first marked list after the TAA point, the eye of the
  frame it belongs to (the list's own TAA capture, else the oldest recorded capture not yet executed, by a record
  sequence number) gives the true step, and the cb is rewritten (`UpdateSubresource`, ordered before the list). The
  analysis snapshot and the assumed step follow, so the analysis replays what the lit draws used.
- Fallbacks keep the prediction: no eye (no capture recorded yet), a step >= 1 m, no marked list before the next TAA
  point.
- The `[rcmerge] frame` line counts in time / no eye / no lit list / step >= 1 m, and checks at the next TAA point that
  the eye used is that frame's eye (verified / wrong, max error). Mostly "no eye" or "wrong" means the capture is not
  an early enough source. Ordering cannot be tested offline.

### Flicker-cause analysis (`[RCMerge] Analysis`, view 10, 2026-11-21)

Question it answers: when the image flickers during camera motion, which part of the next-frame scheme is responsible?
`rc_analysis.hlsl` CSAnalyze runs after this frame's pack and fill, before `WriteComposite`. Frame N's history (A, B)
and fill level 0 are copied before this frame overwrites them, and the composite cb the lit draws of this frame used
is kept from the previous `WriteComposite`. Per eligible pixel (scene depth inside the RC range, not dynamic) the lit
shader's lookup is repeated (`ftoi` truncation, out-of-range reads 0, depth test, fill condition) twice: with the eye
step the composite assumed (what happened) and with the true step (`T(true - assumed) * M`, what an exact next-frame
eye would do).

Attribution is counterfactual, not by texel identity: a millimetre of eye error already moves the lookup to another
texel, and a texel offset alone changes nothing visible (fix F). Each lookup's value (history texel or fill cell) is
compared with this frame's fresh pack value at the pixel, i.e. what a same-frame RC would use: relative luminance change
`|L0 - L1| / max(L0, L1, AnalysisFloor)` and `|dV|`; above `AnalysisJump` the pixel jumped. Vanilla outcomes (no
history, no fill) are counted apart.
- **jumped + vanilla with the assumed step minus with the exact step** = what an exact next-frame eye would remove;
- **what is left with the exact step**, split by the exact lookup's outcome:

| Outcome | Meaning | Fix it points to |
|---|---|---|
| matched | history matched: the value itself changed | not the reprojection: new probes settling (G), LOD shifts (E) or view-dependent tracing; not distinguished |
| off screen last frame | the lookup left last frame's screen (newly visible) | same-frame RC |
| disoccluded | on screen, no match (hidden last frame; also history holes) | same-frame RC |

The `[rcmerge] causes` line gives these as shares of eligible pixels, with worst frames, separately for frames with the
camera moving (eye step > 1 mm or any change of the camera matrix) and still. The still-camera numbers are the null
test: matched near 100 % with few jumps, or the classifier is wrong. Skipped frames: a cleared or stale history, a
missing previous composite, a step >= 1 m. Readback: 8-slot staging ring, never waits. View 10: red = the eye step
alone, green / blue / yellow = still jumping with the exact step on a matched / off-screen / disoccluded pixel (colours
at the merge views' 0.25 scale so the post chain keeps them apart). Offline: `rc_merge_test` suite `analysis` (still,
pan strip, unpredicted sideways step on a uniform wall and over stripes with and without a changed value, unpredicted
forward step, disocclusion, value change).

## 6. Settings (`dsr_rc.ini [RCMerge]`, read on the first hook call)

| Key | Default | Meaning |
|---|---|---|
| Enabled | 1 | Run merge/bake/gather/pack. 0 skips the hook, and the lit shaders stay vanilla once the history is stale (250 ms) |
| NeutralDynamic | 1 | Dynamic pixels without a background value: own depth, E = 0, V = 1 (vanilla on the object, history fill on what it uncovers), §4. 0 = the 65024 sentinel (vanilla on both) |
| FillSkipCharacters | 1 | With `CompositeCharacters=1`, the history fill skips dynamic pixels' own values (flag 128, CSPackFill / CSFillBase). Without it, ground uncovered beside a player the camera orbits reprojects onto last frame's player (history in front) and takes a fill that is the player's own GI: a silhouette-shaped ghost trailing the character while turning (video 2026-12-02 11-12-38, view 10 yellow). No effect with `CompositeCharacters=0`. The character's own pixels still use the camera-only reprojection, so a character moving in world space misses its history (vanilla or fill) |
| FillFallback | 1 | Weight of the history fill (§4) where last frame hid the surface (needs an `--rc-fill` bundle). 0 = vanilla there (rc3 behaviour) |
| Blend | 1 | Composite blend: 0 = vanilla ambient, 1 = full RC (scales bounce and occlusion together). Live: ReloadKey |
| OcclusionStrength | 1 | How much RC sky visibility darkens: the pack writes V' = 1 − s (1 − V) before the gamma encode, so the fill and the shadow-gated env diffuse see it too. 0 = no RC darkening (bounce only), 1 = full. Stored in the merge cb as the reduction 1 − s (`MpDebug.y`; 0 = full occlusion, so other cb writers keep the old behaviour). Live: ReloadKey |
| ReloadKey | 0x23 (End) | Re-reads Blend, OcclusionStrength and BounceGain from the ini on the render thread and logs `[rcmerge] reloaded: …`; 0 = off |
| Diagnostics | 0 (`[RC]` section) | Master switch for the cost-only diagnostics of all three modules: GPU timer queries, the periodic `[rc]` / `[rcmerge]` / `[rctrace]` lines (startup frames 1..3 always log; `[rcmerge]` also logs periodically while a debug view is shown), Stats, Analysis and TraceStats (each needs Diagnostics=1 whatever its own key says). The probe-counter readback (AdaptC0) and the light-list readback (lit shadows) are functional and stay on |
| SkyVisibility | 1 | Let vanilla ambient through by V. 0 replaces it fully, so the sky goes dark when miss radiance is 0 |
| CompositeCharacters | 0 | Composite RC on dynamic objects (game motion x < 1) too |
| CountWeight | 1 | DepositCount weighting in merge (parents) and gather (probes) |
| VisibilityCascades | 4 | V counts occluders in cascades 0..K-1 only. 4 = every hit within the ray's range (up to 2 × the c3 interval end, about 200 c0 cells) is occlusion. 3 = only within the c2 interval end (25.5 c0 cells: about 2.5 m at 5 m view distance, 10 m at 20 m). Radiance is merged over every cascade either way. Recommended 3 (§11) |
| LodOverlap | 1 | 0 = lower LOD level only; 1 = linear blend over the octave (floor-based) |
| BackgroundFill | 1 | Dynamic pixels' history holds the surrounding background's RC value and depth (8x8 records), so ground they uncover keeps RC next frame. 0 = history 0 there (old). Cost not measured: up to 128 gather + 128 depth loads per velocity-pass pixel; velocity-pass objects whose depth is continuous with static geometry get RC in a fringe of about 6-8 px |
| DynamicMotionPx | 0 | A velocity-pass pixel counts as dynamic only if it moves this many pixels beyond the camera's reprojection. 0 = every velocity-pass pixel (old rule; foliage and props included). 1 is the in-game A/B (§4) |
| NormalOffset | 0.25 | Gather position offset along the normal, in lower-level cells |
| CompositeGamma | 1 | Scene colour → lit-sum space. The lit sum is linear (see colour space); 2.2 was the earlier SSSR-style default |
| CompositeExposure | 1 | Divides E before the gamma |
| BounceGain | 1 | Multiplies E (the RC bounce) after the gamma; falls back to the older name CompositeGain. Live: ReloadKey |
| CompositeDepthTolerance | 0.03 | Reprojection depth match, as a fraction of view depth |
| ExactEye | 1 | Rewrite the composite cb with the true eye step before frame N+1's lit lists execute (§5 "Exact next-frame eye"); 0 = predicted step |
| JitterCompensation | 1 | Review fix F: add the frame's rendered jitter (pixels, x right / y down, from the projection patch; 0 with F10 jitter off) to c5.zw, so the lookup hits the texel the surface was drawn in. Without it 25–65 % of lookups land one texel over (rc_merge_test `jitter-lookup`); visible only where neighbouring history texels differ (depth edges). The `[rcmerge] frame` line also logs the eye-step prediction error (assumed step = last frame's step vs the actual step, mean / max in m, and steps ≥ 1 m dropped) to decide whether an exact eye step is worth building |
| UpsampleTolerance | 0.05 | Pack upsample depth tolerance, as a fraction of view depth |
| LitShadows | 1 | Bind the tracer lit-shadow mask at t20 (patched programs only) |
| DebugView | 0 | Start-up debug view |
| DebugKey | 0x22 (Page Down) | Cycle the debug views (contract §13) |
| DebugScale | 1 | Debug display scale |
| LogInterval | 240 | Frames between `[rcmerge]` log lines |
| Analysis | 0 | Flicker-cause analysis (needs Diagnostics=1; view 10 runs it regardless) (above): per-frame classifier, `[rcmerge] causes` line, view 10. Costs two full-screen copies and one full-screen pass |
| AnalysisJump | 0.1 | Relative luminance or V change above which a pixel counts as jumped |
| AnalysisFloor | 0.02 | Luminance floor of the relative change (keeps dark pixels from counting every small change) |
| Stats | 1 | Needs Diagnostics=1. `[rcmerge] stats` line: a gather readback each interval (copied mid-interval, mapped without waiting) |

## 7. Debug views (Page Down cycles 0..10; drawn over the TAA input)

| View | Shows |
|---|---|
| 0 | off |
| 1 | raw c0: accumulated radiance, before merge |
| 2 | merged c0 |
| 3-5 | merged c1 / c2 / c3 (`RcReduced`) |
| 6 | gathered E |
| 7 | sky visibility V in false colour, with a legend strip along the top edge |
| 8 | composite off: b12 blend = 0, so the shaders stay vanilla, for A/B comparison |
| 9 | term shares: blend 0 (vanilla ambient), and the frames cycle through nothing / hemisphere / env diffuse + D ablated (the picture flickers). The TAA input at the 4 stat points is read back per mask (the cb written at frame N lights frame N+1, which is tracked). The log line gives, per point, the full luminance and the share of each term, `(full - ablated) / full`, and the rest (sun, lights, specular, emissive, fog). Hold the camera still; the SSSR history feeds ablated frames back slightly |
| 10 | flicker causes (§5 "Flicker-cause analysis", alpha-blended): red = jump or vanilla caused by the eye step alone; still jumping with the exact step: green = matched surface whose value changed, blue = off screen last frame, yellow = disoccluded. Other pixels stay clear |

The display goes through the game's post chain after the TAA input, and that chain maps 0.25 to about 234/255. A grey
V view therefore saturates above V ≈ 0.25. The 2026-11-19 review's "V ≈ 1 everywhere" is most likely this saturation:
- the offline doorway case shows the merge drops V where it should;
- the review JPG ranks doorway (~130/255) below ground (~201).
This is an inference, not a measurement. The stats line's V histogram settles it.

**View 7 colours.** V comes in 0.1 steps, from left to right in the legend: black, blue, azure, cyan, green, lime,
yellow, orange, red, white (0.9 to 1). All are at magnitude 0.12. Read colours against the legend, never against
absolute brightness.

**Views 1-7 use the record's surface.** They take the record source pixel and its normal (`rcGatherSurface`), the same
ones the tracer and the gather use. They used to take each full-resolution pixel's own G-buffer normal. That was an
inconsistency with the tracer and the gather. It may explain some of the thin silhouette lines, but that is not
confirmed: the magenta was mostly seen during motion, which points at fill latency instead.

Code reading found no mismatch between seeding, deposit and lookup. All three use the same record position, level and
`key >> c` chain. The markers below classify the remaining magenta in the next capture.

**Markers:**

| Colour | Meaning |
|---|---|
Every marker is a 4 px diagonal hatch of two colours. The V ramp is solid fills only, so the two cannot be confused.
The earlier solid orange marker matched the 0.7 step, and solid blue matched a low step.

| Pattern | Views | Meaning |
|---|---|---|
| dark checker | 3-5 | the cascade ancestor `key >> c` is not allocated |
| magenta / black | 1-5 | the record has no valid c0 probe (`RcNoProbe` / `RcPending`: seed or table) |
| magenta / white | 1-5 | the probe holds no rays in the record's hemisphere, on either LOD chain |
| cyan / black | 1-5 | the lower chain is empty and the upper chain has data |
| magenta / white | 6-7 | gather reason 6: probes without rays |
| magenta / black | 6-7 | gather reason 5: no probe |
| cyan / black | 6-7 | gather reason 3: character |
| white / black | 6-7 | gather reason 4: no normal |
| not drawn | 6-7 | sky, or beyond range (the scene shows through) |

Solid black in view 7 is the ramp's first step, V < 0.1, not a marker.

When the gather finds nothing, pack falls back to the neighbouring records (depth-weighted). If none qualifies,
history depth is 0. The lit shaders keep vanilla ambient bit for bit there (composite_test case `depth0`), unless the
bundle has `--rc-fill` and `FillFallback > 0`; then they take the history fill (§4, §5). No pixel ever composites zero. A pixel that switches between RC and vanilla ambient at an edge can still pop, though.

**Two likely sources of the remaining magenta (hypotheses; offline numbers from the `doorway` starvation runs):**
- **Fill latency.** During camera motion, disocclusion leaves newly seeded probes empty until rays arrive: one ray per
  2×2 block every 4 frames, about 2 rays per c0 probe per frame. These would be the patches behind foreground edges.
- **Low-unit lower chains.** Near the top of an LOD octave, the tracer gives the lower chain only `16 − round(16 wUpper)`
  units, as few as 3. The floor decay removes at least one unit per frame below 10 units, so a 3-unit deposit is gone
  after 3 frames. Measured:
  - one ray every 4 frames: 16 or 10 units leave 0% of probes empty; 3 units leave 25% empty at any time;
  - one ray every 16 frames at 10 units leaves 37% empty.

  Views 1-5 show the lower chain. Where its share is small, the gather weights the upper chain (wUpper ≥ 0.8) and is
  fine; the cyan marker shows exactly this case.
  - Possible merge fix, not made: stochastic rounding in `rcDecayBin` (unbiased 0.9 decay), or a minimum of one kept
    unit per bin for N frames. Either changes CSMerge's decay, which the rc_harness deposit-merge suite pins, so it
    needs a flag and a harness update.

**Stats line** (`Stats=1`): `[rcmerge] stats frame N` gives:
- gather records with data, and records with a = -1 split by reason (sky, beyond range, character, no normal, no
  probe, probes without rays). Sky and beyond range are counted too, so the a = -1 total is not "holes";
- V mean and a 10-step V histogram (%);
- E mean (rgb), and the maximum E luminance with its record;
- at four screen points, (0.5, 0.5), (0.25, 0.75), (0.5, 0.75) and (0.75, 0.75): the record's E and V, and the packed
  history pixel's E', V' and depth.
  - The centre is usually the player character, which gets a = -1 and history 0 with `CompositeCharacters=0`.
  - The lower three sample the ground.

At Blend 1 a pixel's ambient is `albedo × (E' + V' × hemisphere)`, plus V' × env diffuse (family A), or the family-B
equivalent. View 8 gives the vanilla side of the comparison.

**Log.** Every `LogInterval` frames: `[rc] [rcmerge] frame N: view v, lit-shader binds b, history fresh/stale. GPU ms:
merge c3 .. c0, bake, gather, pack, composite, total`. These are its own disjoint timestamp ring (4 frames × 10 marks).

## 8. Feature levels (contract §13)

Every pass fits the 11_0 baseline:
- at most 5 CS UAVs;
- raw buffers only;
- the atlas and the history are written as typed UAVs, but never read back as typed UAVs;
- no typed UAV loads, no ROVs, no wave ops.

The FL 12_1 fast paths (typed UAV loads of RGBA16F / R11G11B10, 64 UAVs, conservative raster) do not remove a pass or a
copy here, so there is no gated path. The 11_0 path is the only one, and the startup line logs the device level. If a
later version merges bake into merge (one dispatch, more UAVs), it needs ≥ 11_1 and an 11_0 fallback.

## 9. Cost estimate (4060 Ti class, 2560×1440, not measured in game)

| Pass | Estimate | Basis |
|---|---|---|
| merge c0..c3 | 0.2-0.4 ms | ~15k active c0 probes. Per bin: 16 B accum + ≤ 8 × 4 B reduced + aux loads, about 30-60 MB of traffic |
| bake | 0.05-0.1 ms | 64 texels × 32 bins of ALU per probe, 12 B write per texel |
| gather | 0.3-0.6 ms | 0.9 M records × 16 `rcFind` + 16 bilinear fetches |
| pack | ~0.1 ms | 3.7 M px × 4 record loads |
| lit shaders | small | +20 ALU + 2 `ld` per pixel (composite), and +1 `ld` per tagged light |

Memory:
- aux buffers 13.5 MiB;
- atlas 36 MiB;
- gather 8 B per record;
- history 10 B per pixel (about 37 MiB at 1440p).

Confirm the timings with the `[rcmerge]` line.

## 10. Offline verification (`tools/rc_merge_test/`, standalone CMake; never touches the game)

**`rc_merge_test.exe [--warp]`** runs the committed bytecode at FL 11_0 against a CPU mirror and closed forms:
- merge mirror: random deposits on a sparse set with negative cells and one missing parent. It compares merged c0,
  reduced c1..c3, aux V/rays and the decayed accumulators;
- rules:
  - T = 0 blocks the parent;
  - T = 1 returns the renormalised 7-parent mean;
  - `RcNoReduced` for an all-empty group;
  - the trilinear weights sum to 1;
  - the decay keeps the mean radiance and T;
- fields:
  - a constant field gives merged = bake = gather = c, and pack = `pow(c, 1/2.2)` at the plane's depth;
  - with different values per LOD chain, gather = the floor-based 0.6 / 0.4 blend;
  - with no deposits on the upper chain (the tracer's current state), every record still finds data and
    gather = the lower level's value;
  - an all-pass field gives L = 0 and V = 1.

  - grey fields at 40 (near the 64 per-ray clamp) and at 0.004 keep R = G = B through accum, R11G11B10, bake,
    gather and pack. So there is no format tint;
- **doorway** (the 2026-11-19 review, "V ≈ 1"). This case tests merge and bake on contract deposits, not the tracer.
  - Setup: a 6 × 6 × 2.5 m box room with a 1.2 × 2 m door, and 1210 floor c0 probes in 0.25 m cells. Each probe
    casts CPU uniform-hemisphere rays, deposited by `rcDepositChain`'s rule.
  - The result is the per-probe cosine-weighted merged V (normal up) against the CPU escape fraction of the same rays:

    | Region | Converged | Live | Escape fraction |
    |---|---|---|---|
    | deep inside | 0.020 | 0.020 | 0.018 |
    | inside at the door | 0.163 | 0.164 | 0.146 |
    | in the doorway | 0.400 | 0.403 | 0.446 |
    | outside the door | 0.652 | 0.643 | 0.654 |
    | open floor | 0.880 | 0.869 | 0.899 |

    "Converged" is 4096 rays per probe. "Live" is 2 rays of 10 units per probe per frame, 0.9 floor decay, 64 frames
    from empty.
  - No transmitting c0 bin ever lacked c1 parent data. The V_parent = 1 fallback did not fire in either mode
    (19170 and 15276 transmitting bins).
  - So V = T × V_parent drops where it should. T is 0 at the hit cascade only, and the product carries the drop down
    to c0.
  - In-game, V counts a hit anywhere within the ray's range as occlusion (`rcHitCascade` clamps far hits to c3).
    Firelink's rays miss only 4.8% of the time, so the true mean V there is low;
- **decay-T:** one decay step moves the kept pass units by at most half a unit, so T never leaves [0, 1].
  - A 16-unit bin that is all-pass or all-blocked keeps T exactly while it decays.
  - Half-up rounding does raise T in the tails: a mixed 32-unit bin with T = 0.5 reaches T = 1 at its last unit.
  - The live doorway run (10-unit rays) shows no measurable V bias from this. It is untested at 1-3 unit rays.

  181511 checks pass on hardware and on WARP. The fixture found an edge bug (depth normal at the screen border), which
  is fixed.

**`--fill`** (bundle built with `--rc-fill`) adds seven cases per composite program, all passing for 1033 of 1033 (rc4):
`fill-depth0` (fill = history values) and `fill-match` (matching history, different fill) equal blend 1 bit for bit;
`fill-dynamic` (sentinel depth), `fill-behind`, `fill-range`, `fill-off` (weight 0) and `fill-nodata` (a = -1) equal
vanilla. With a different fill, depth 0 changes 1032 programs.

**`composite_test.exe <dir> [--warp] [--fill]`** runs every program that differs between the bundle without and with the RC
flags (1051 pairs), on both versions, with a generated VS and synthetic inputs:
- **bit-identical** output with RC slots unbound, with blend 0, with a wrong magic, with an untagged light, with
  blend 1 at E = 0, V = 1 (open sky), and with blend 1 at history depth 0 (pack wrote nothing);
- blend 1 changes the output of 1032 of the 1033 composite programs. The exception is `NtoA_Csd`. Its ambient goes into a final lerp
  toward `cb0[12]`, which most likely saturates with the synthetic constants. This was not investigated further;
- a tagged light changes 390 of the 612 lit-shadow programs. The other 222 do not show the light at all with the
  synthetic inputs.

The pairs come from `tools/rc_merge_test/extract_pairs.py` (writes `<name>.base` / `<name>.rc` from two bundles; see
the integration doc).

**Not verified offline:**
- real deposits from the tracer;
- in-game look and colour space;
- `OnSceneTargets` timing against the game's own PS binds;
- reprojection with real camera motion;
- performance.

## 11. Recommended settings (2026-11-20 Firelink diagnostics)

**Measured in game** (SkyVisibility 0, gain 4, gamma 1):
- E mean ≈ (0.015, 0.008, 0.007), luminance ≈ 0.009. The maximum (0.3–0.97) is the fire;
- V mean 0.25–0.34, almost nothing above 0.7;
- at 4×, RC bounce alone is dimmer than vanilla ambient everywhere except near the fire.

So the vanilla hemisphere term H × albedo is well above 4E × albedo. The traced bounce is a small correction to the
game's fill light; it cannot replace it.

**With `SkyVisibility=1` and every cascade counted, V ≈ 0.3 would cut vanilla ambient to about 30% everywhere.**
- In the doorway fixture, a 10 m wall ring 18 m out lowers the open-floor V from 0.88 to 0.70.
- `VisibilityCascades=3` brings it back to 0.89 and keeps the room interior at 0.02, while the merged radiance stays
  bit-identical.
- The hemisphere term stands for the whole distant environment, not just the sky. Counting distant walls as occluders
  removes the fill light without RC having anything bright enough to put back.
- With K = 3, a direction that hits only beyond the radius keeps vanilla H, and its (dim) traced radiance is in E as
  well. That double count is small, because E ≪ H.

**Recommendation (ini):**

```
Blend=1
SkyVisibility=1
VisibilityCascades=3
CompositeGamma=1
CompositeGain=1        ; 1.5-2 if the bounce should read more; it also scales the fire's (double-counted) bounce
```

This gives AO-style darkening in enclosed and occluded spots (V from near-field occluders only), vanilla ambient in the
open courtyard, and RC colour bleeding on top. `SkyVisibility=0` with a gain is not recommended: it throws away the
game's fill light, which is brighter than anything RC traces.

Not verified in game. Check the stats line's V histogram, and Home A/B for blotchiness at the record holes (reasons 5/6).
