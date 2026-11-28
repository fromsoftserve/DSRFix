# AO replacement matched to Split RC (design, 2026-11-21)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

Goal: replace the game's SSAO with an AO that
1. **adds to RC without double counting**: our AO covers only the near interval `[0, t0)` at pixel resolution, and RC
   covers `[t0, ...)`. Where the two agree, the approved RC look stays the same;
2. **looks good on its own**: wherever RC has nothing (characters, record holes, RC off, `Blend=0`), a full-range AO
   that is better than vanilla (normal-aware, thickness-aware, no halos);
3. **costs about what the game's chain costs**, because we skip that chain.

Background: [game-ao.md](game-ao.md) (the game's AO: where it is applied, what runs), [rc-contract.md](rc-contract.md)
§4 (intervals), [rc-merge.md](rc-merge.md) §2 / §4 / §5 (merge, gather, composite).

## 0. Verify first (probe extension, before any AO code)

The probe established the producer chain and t8. These points were **not** measured, and each one changes the design:

| # | Question | Why it matters | How (add to `ao_probe.cpp`) |
|---|---|---|---|
| V1 | Do the SSAO dispatches come before the first lit draw that reads t8, in the same frame? Which context records them (immediate or deferred), and in which command list order? | Whether we can replace the chain in place, and what is current at that point (depth, RC history) | Per window: a sequence number per context for the SSAO dispatches and the first t8 draw, plus the context pointer; command-list ids at `ExecuteCommandList` |
| V2 | What is bound as input at `SSAO_PrepareDepthBuffers1` (the game's depth buffer? size, format)? | Our input: its 2560×1440 R32_FLOAT output looks like linear depth, which we would reuse | SRV t0..t3 descriptions at that dispatch, and the cb0 contents (near/far) |
| V3 | Is the G-buffer normal (t1, written by the lit pass MRT, `--sssr-gbuffer`) available when the AO runs? | If the AO runs before the lit pass, this frame has no normals: we need depth normals or last frame's reprojected | Follows from V1 |
| V4 | What the in-game AO setting changes (`cb0[90].w` only, or the chain) | The "AO off" path of our replacement | Log `cb0[90].w` and the chain with the setting toggled between two reports |
| V5 | GPU cost of the game's chain | Budget, and what replacing it saves | Timestamp queries around the first and last SSAO dispatch (the RC timer helpers) |

### P0 results (probe a0827d2, 2026-11-21, 2560x1440; 7 reports of 8 frames)

- **V1 order.** The SSAO chain is recorded on its **own deferred context** (two contexts alternating frame to frame,
  5 dispatches each frame). Lit draws (t8 + MRT) are recorded on other deferred contexts. On the immediate context,
  every observed frame executes about 4 lists, then the AO list, then about 6 more, among them the large lit lists.
  Lit-type lists also execute *before* the AO list in the same Present interval, so whether every lit draw reads
  this frame's AO or the previous one is **not settled**. This doesn't matter for the design: replacing the chain
  inside the AO list keeps the game's own latency exactly.
- **V2 inputs.** `PrepareDepthBuffers1` reads the scene depth buffer (`t0` = the same resource as the lit pass DSV,
  2560x1440, R24G8 typeless), so a depth prepass exists before the AO. It writes linear depth R32F at full, 1/2, 1/4
  and 1/8 size (u0..u3; the 1/8 level is unused by the two-level chain). cb0[0] = (0.050, 3100, 0, 0): near and far
  plane, most likely.
- **V3 normals.** At the first t8 draw, the lit pass writes RT0 R11G11B10F (colour), RT1 B8G8R8A8, and RT4/RT5
  RGBA16F (the `--sssr-gbuffer` targets). **The normals are written after the AO runs**, so at AO time only last
  frame's G-buffer exists. P1 uses depth normals from full-size depth, with the gather's rule (the shorter
  one-sided difference). A reprojected G-buffer normal is a later option.
- **V4 AO setting.** Turning AO off sets lit `cb0[90].w = 0` on every draw (frame 13200: 0 of 3872), but **the whole
  SSAO chain keeps running** at the same cost. Our replacement should respect `cb0[90].w` (the game skips the t8
  multiply when it is 0) and could skip our passes when the setting is off.
- **V5 cost.** The chain costs **0.24-0.35 ms** per frame (stamp to stamp, typical about 0.25): `PrepareDepthBuffers1`
  0.08, `Render1` x2 0.066, `BlendOut` 0.023, `BlurUpsample` 0.066. That is the budget, and it is tight for a
  full-size bitmask AO at 1440p. Expect the full-size version to cost more than vanilla; measure P1 and decide (the
  `HalfSize` fallback stays).

## 1. The split, exactly

Per pixel, the RC c0 interval length is **not a constant**:

- `t0 = RcC0Length · c0Cell(level)`, with `RcC0Length = 1.596`, `c0Cell = RcBaseCell · 2^level`, and
  `level = rcLevelForCell(C0Pixels · pixelWorld(z))` (floor). `C0Pixels` is `RcParams.y`: AdaptC0 moves it between
  24 and 128 px (the test ini locks it at 32).
- The gather blends two levels (`lower`, `lower + 1`) with `wUpper = rcLodUpperWeight(wanted, lower, LodOverlap)`.
  So each pixel has two c0 radii, `t0` and `2·t0`.
- In screen terms, `t0` spans 0.8 to 1.6 × `C0Pixels` pixels, about 26 to 51 px at 32.

The AO pass computes **the same** `level`, `t0` and `wUpper` from the same constants (shared HLSL include, same
`RcParams` cb for that frame), and blends `AO_near = lerp(AO(t0), AO(2·t0), wUpper)`. Both radii come from one
march (section 3), so the second one costs only a second bitmask.

**Visibility split (V).** Keeping RC's V as is and multiplying by `AO_near` would count `[0, t0)` twice. Making
c0 report `V = parentV` instead is **biased**: in the merge, a bin with `transmittance == 0` never fetches its parent,
so `parentV` stays 1, and directions blocked near the surface would count as open.

Use the **conditional form** instead:

```
V0      = c0-only visibility (cosine-weighted mean of c0 bin transmittance)     at probe resolution
Vtotal  = today's V (c0 .. K-1)                                                  at probe resolution
Vfar    = clamp(Vtotal / max(V0, eps), 0, 1)        ; visibility beyond t0, given open up to t0
final   = AO_near(pixel) · Vfar
```

- Where the pixel AO equals the probe's own near visibility (`AO_near ≈ V0`), `final = Vtotal`: **the approved RC
  look is unchanged**, and only the detail inside a probe cell is new.
- `V0 < eps` (the probe sees almost everything blocked within t0): `Vfar = 1`, so the pixel AO alone decides. That
  is right for contact detail, and is the case the probe resolution gets wrong anyway.
- Ratio of means, not mean of ratios: an approximation. The seam test (section 6) measures it.

**Radiance (E) keeps c0 transmittance.** Dropping it would let a bright emitter behind a near occluder leak through,
dimmed only by a scalar. The side effect: E stays under the game's t8 multiply in family A, so near bounce is
darkened by `AO_near`. Measured E is small next to H (luminance ≈ 0.009). Decide in phase 4, from view 9's E share,
whether to move E after the t8 block.

## 2. Where the AO goes (channels, who selects)

All 600 family A lit programs read only **t8.R** (checked on every t8 sample in the dump). The texture is RGBA8, so
G, B and A are free.

| Channel | Content | Read by |
|---|---|---|
| R | `AO_full`: full-range AO, radius `RFull` (stand-alone quality) | unpatched programs, and patched ones wherever RC has no valid composite |
| G | `AO_near`: near-only AO, `[0, t0)` blended over the two LODs | patched programs where the composite is valid |
| B, A | free (for example a bent-normal cone or the sector-mask coverage, later) | — |

**Selection happens in the lit shader, with the composite's own `ok` and `w`**, so it can never disagree with the
composite:

- **Family A** (`patch_shaders.py --rc-composite`): rewrite the existing t8 sample to fetch `.xy`, then use
  `ao = ok ? lerp(R, G, w) : R`. The multiply stays where the game has it (env diffuse + `E + Vfar·H`, sun and point
  lights untouched).
- **Family B** (no AO in vanilla): bind our texture at a free slot (t27) and multiply the composited hemisphere by
  `ok ? lerp(R, G, w) : R`. Optionally (ini) also D, the shadowed env diffuse, which is what family A's multiply
  covers. This needs a new shader bundle install. **It must not depend on `w` alone**: with RC off, family B gets
  R (full AO), which vanilla never had there.
- With RC disabled, or `Blend=0`: `ok` is false everywhere, so the result is R everywhere. This is the stand-alone AO.

The RC composite then switches from `V` to `Vfar` (section 1). The pack stores `Vfar` in place of V (`rcPackV`). One
extra channel through bake and gather (V0) is needed to compute it.

## 3. The AO algorithm: visibility bitmask (GTAO family)

Screen-space horizon tracing with a 32-sector visibility bitmask per slice (Therrien, Levesque, Gilet 2023, "Screen
Space Indirect Lighting with Visibility Bitmask"):

- **Occluder model matches the RC tracer:** a depth sample occludes the sectors it covers, from its front face to
  `thickness = ThicknessMin + ThicknessScale·z` (0.15 + 0.03z, the tracer's `[RCTrace]` values) behind it. Thin
  objects do not become infinite walls, which the plain horizon-based method gets wrong (halos behind bars and
  railings).
- **Cosine weighting**, as in GTAO: the slice's sector distribution is cosine-weighted around the projected normal,
  matching how RC's gather weights V (cosine-weighted mean).
- **Normal:** per V3, either the G-buffer (if current) or depth normals. The game's chain is depth-only today.
- **Two masks per march:** samples are accepted into the far mask while their 3D distance is below `RFull`, into
  near mask 1 below `t0`, and into near mask 2 below `2·t0`. R = far, G = `lerp(near1, near2, wUpper)`.
- **Origin offset:** match the gather's `NormalOffset` / the deposit origin offset (`2·pixelWorld + 0.002z`), so a
  surface does not occlude itself differently in the two systems.
- **Characters** are in the depth buffer, so they get contact AO in R. RC skips them (`SeedCharacters=0`), so this
  is new occlusion the game currently gets only from the vanilla SSAO.
- **Resolution: full size (2560×1440), no quarter-size level** (your call, 2026-11-21). The game's chain renders at
  half and quarter size and upsamples, which loses contact detail and leaves blocky halos at depth edges. Start with
  1-2 slices × 6-8 steps per pixel, a 4-frame slice rotation, and a small depth-aware blur at full size. A half-size
  march with a joint-bilateral upsample stays as a fallback option (`HalfSize=1`) if V5 shows the full-size pass
  doesn't fit the budget.
- **Temporal:** t8 is sampled before TAA/DLAA. First check whether DLAA resolves the per-frame rotation noise.
  Write our own temporal filter only if it does not. We have motion vectors (the mvec pass) and the RC history
  reprojection code.

## 4. Integration in the DLL

- **Hook point:** the game's final `SSAO_BlurUpsample` dispatch. The probe already hooks `CSSetShader` /
  `Dispatch` and matches the shader by hash. When `[AO] Enabled=1`:
  - skip `PrepareDepthBuffers1`, `Render1` and the `BlendOut` blur (saving their cost; per V1, the depth
    preparation may stay if we reuse its linear depth);
  - in place of `BlurUpsample`, run our passes on the same context, writing the same full-size UAV.
  - We restore the CS state we change (`d3d11_state` helpers), as the other modules do.
- If V1 shows the chain is recorded on a deferred context, our dispatches are recorded into the same command list,
  which is fine. Constants from RC (`RcParams.y`, LOD constants) are read from the CPU side when we record.
- **`[AO]` ini (`dsr_rc.ini`), as implemented in P1** (`include/ao.h`; re-read every 120 frames): `Enabled` (0 =
  the game's chain, for A/B), `Radius` (= RFull, m), `MaxRadius` (screen cap, fraction of the height), `Slices`,
  `Steps`, `ThicknessMin`, `ThicknessScale`, `Power`, `Strength`, `BlurTolerance`, `FadeDistance`, `MipOffset`
  (added with the speed-up below).
- **Speed-up (2026-11-21, after the first in-game timing of 2.4-3.1 ms):** a third pass `CSAoDepth` builds a
  5-mip R32F view-depth pyramid (XeGTAO filter, sky 0), and each sample reads the mip that matches its offset.
  Raw is packed in R32_UINT (half z, 8-bit visibility and slice weight), and the blur weights by the slice weight,
  so a pixel's slices are weighted as GTAO does even across the blur. Default 2 slices x 4 steps: as cheap as
  1 x 8 and less noisy (blurred output, corner row std 2.3 vs 3.3/255, frame to frame 0.5 vs 1.2/255). `rc_merge_test --bench-ao` (2560x1440,
  floor/wall scene, near (0% sky) / far (45% sky): P1 about 3.1 / 1.56 ms, now 2 x 4 about 1.47 / 0.84 ms, 2 x 8 about
  2.2 / 1.28 ms. Still 4-6x the vanilla chain (0.25 ms): the P1 cost row below is not met. The cost is per sample:
  fetches without the maths are at most about half (an upper bound: that run keeps the centre / normal fetches and
  the sector loop), the rest is the maths. Not
  helped: per-pixel-coherent directions, an R16F pyramid, batched fetches, cheaper sample maths.
- **P2 stage 1 (2026-11-21, DLL only; the lit-shader select is stage 2):**
  - *RC side.* The c0 merge also writes each bin's own interval transmittance T0 (u5, float). The bake folds it to
    `V0` (bake B is RGBA16F: cover, rays, premultiplied V0). The gather writes `Vfar = (V + 0.02) / (V0 + 0.02)` per
    level, blended by the effective upper weight `wEff` (an empty upper level drops out of the coverage, so `wEff` is
    not the nominal LOD weight), into a split texture (RG16F, u1) as `(Vfar, lower + wEff)`. A level whose t0 is not
    inside the AO radius (MergeParams debug.w) gets V0 = 1 there, so Vfar = V: the AO has no near AO for it either.
    With the AO's flag (`RcMpAoSplit`, set while our AO ran with the split within 500 ms) the pack writes history B
    as RGBA16F `(V', Vfar' or -1, w, 0)`, with w = the upsampled `lower + wEff` minus the pixel's own lower level
    (records across a level boundary would otherwise average two levels' weights), and fades Vfar back to V over
    the AO `FadeDistance`. Without the flag Vfar is -1 (the stage-2 shaders then keep R).
  - *AO side.* RC hands over its wanted c0 cell per metre of depth (`C0CellPixels * 2 / (m00 W)`), so the AO picks
    the same lower LOD level, hence the same t0, per pixel as `CSGather`. R keeps the P1 pass (its own schedule and
    samples). Measured in rc_merge_test: R is bit-identical with and without the split, and against b364e6b9's
    shader the output differs on 36 of 230400 pixels by 1/255 plus the 3-pixel screen border, where P1 took a zero
    one-sided difference (a NaN normal) and this build takes the in-screen side. G (within t0) and B (within 2 t0)
    come from one extra slice per pixel at angle `noiseSlice * pi` with `NearSteps` samples per side, one per octave
    inward from 2 t0. The octave schedule is the same relative to the radius at every level, so B below a level
    boundary and G above it (the same radius) match: 0.760 / 0.764 in the test. Near AO goes in a second R32_UINT
    and a split blur variant writes (R, G, B, 1); without the split the raw, the blur and the output (R, R, 1, 1)
    are P1's, at P1 cost (bench equal within noise).
  - *Tried first.* The near samples on R's schedule made R depend on t0, so it would change at every LOD boundary
    (by construction; not measured; dropped). G / B on one of R's slices: limited to that slice's quarter circle,
    a gradient across the corner row (G 214 to 180 / 255). The same with a per-pixel slice choice from a third IGN
    term (IGN(p + c) = frac(IGN(p) + k), the same noise shifted) or a checkerboard: corner row std 7-16/255. The
    extra slice: G 2.5, B 3.0 (R 2.3).
  - *Measured (rc_merge_test).* Corner G / B vs 32 steps: NearSteps 1 0.999 / 0.897, 2 0.923 / 0.764, 3 0.854 / 0.760,
    converged 0.831 / 0.744 (t0 about 7 px in that scene; not checked at 1440p scale). Cost of the split at NearSteps
    3: about +0.8 / +0.45 ms (near / far scene), split blur included.
- **P2 stage 2 (2026-11-21, shader bundle only; `patch_shaders.py --rc-ao-split`, rc_composite.py `ao_plan`):**
  - *Rule, family A.* `split = t26.y >= 0 && t26.w == 0 && ok && (history match, not the fill) && cb0[90].w != 0`.
    The `t26.w == 0` test rejects an older DLL's R16F t26 (it reads w = 1). Where split: V := Vfar before k (so the
    hemisphere and the shade-gated env diffuse use Vfar), and at the game's AO multiply (`S *= t8.x` inside
    `if cb0[90].w`, S = env part + H * albedo) `S = S * a1 + K * (a2 - a1)` with the game's factor set to 1, where
    near = lerp(G, B, wl), aoH = lerp(R, near, w), aoEnv = lerp(R, near, w * sigma) (R in programs without the
    shade-env capture). K is H * albedo when the mad adds it (a1 = aoEnv, a2 = aoH), or the env addend captured before
    the mad when the mad multiplies H (a1 = aoH, a2 = aoEnv). So the hemisphere gets near x Vfar; the env diffuse keeps
    R where sunlit (vanilla's artist-lit zone) and gets near x Vfar in shade.
  - *Coverage.* 600 of 601 family A programs (400 with the shade-env capture, 200 hemisphere only; `NtoA_Csd` has no
    t8 read). Sum masks `.xyz` / `.yzw`, UV before or inside the gate, both mad shapes. Family B (432) unchanged: it
    has no AO and keeps V. Without the flag the bundle is rc4 bit for bit (md5 92615d06 rebuilt).
  - *Measured (composite_test --split --fill, rc4 vs rc5 pairs, 600 programs).* Bit-identical to rc4: the 10 standard
    cases with an R16F t26, G = B = R with Vfar = V, marker w = 1, Vfar = -1, blend 0, history depth 0, the game's AO
    off, the history fill in use (WARP: all; hardware: all except the fill case in 4 `...Lit____HemEnv*PntS` programs,
    max abs diff 2.8e-9; exact on WARP, so most likely the driver's code generation: inferred, not shown). Formula: rc5 at (V 0.5,
    Vfar 0.8, wl 0.5, R 0.8, G 0.9, B 0.7) equals rc4 at V = 0.8, R = 0.8 within 7.6e-7 relative in all 600. With
    R = 0.4 the split changes all 600 and darkens none. Which term gets which factor (`--sigma0`: both bundles built
    with `RC_SHADE_TEST_SIGMA0=1`): with the hemisphere ablated rc5 == rc4 in all 600 (max rel 6.8e-7: the env part
    keeps R), and near 0.8 vs near = R changes all 600 (near reaches the hemisphere). With `--pcss` (the installed
    rc4_pcss 98fa1069, rebuilt bit for bit, vs rc5_pcss b6f3ab45, hardware): the same results.
  - *Expected look (inference, not measured):* the split only lightens. For the hemisphere, screen-space AO between t0
    and the AO Radius (1.5 m) is replaced by RC's V at OcclusionStrength 0.5. t0 is small (about 5 cm at 3 m, 20 cm
    at 10 m, estimated with an assumed m00 of about 1.42). A/B live with `[AO] NearSplit=0/1`.
  - *Not verified offline:* the look in game.
  - Bundle `build/variants/k07_gate_ptde3_nolightmap_sun1_sssr_rc5.dcx` (md5 9a47d988) = rc4 flags + `--rc-ao-split`;
    works with the DLL from P2 stage 1 (ecdc3167). Script backups `*.pre_ao_split`.
  - *In game (2026-11-21, rc5_pcss b6f3ab45):* approved at first, then black flashes on small props next to walls
    (pots in a row along a wall). `[AO] Enabled=0` and `NearSplit=0` each remove them; `NearSteps=16` does not, so
    near-AO sampling noise is ruled out. Suspected, not shown: the `Vfar = V / V0` ratio under heavy near occlusion
    (risk 1 in section 7). **Working setup: `NearSplit=0`** (the P1 output plus RC's V, as before stage 2). The
    split stays in the bundle and is inert without Vfar. Next step if revisited: the R / G / `Vfar` debug view.
- **P3 family B (2026-11-21; `patch_shaders.py --rc-ao-b`, rc_composite.py `_ao_b`, ao.cpp `OnSceneTargets`):**
  - *Slot.* t27 (planned above) is the history fill, and family B's own t8 is a different resource (`ld … t8.yzwx` in
    the point-light variants), so the AO goes to **t28**, free in all 432 programs. The DLL binds an SRV on the AO
    output texture (format and mip of the BlurUpsample UAV) at PS t28 from the scene-target hook, in the main scene
    pass only, while our AO replaced the game's SSAO within the last 250 ms. Otherwise unbound. Independent of RC
    and of cb12.
  - *Shader.* Right after the hemisphere composite and its ablation select: `a = t28.Load(int2(v0.xy))`,
    `H *= (a.w != 0 ? a.x : 1)`. Our AO writes A = 1; unbound reads 0, so the factor is 1 and the program is rc5 bit
    for bit. Applies with RC on and off. D (the env / SH ambient that seeds the shadow-multiplied accumulator) gets no
    AO in this first cut, so family B reads lighter than family A, whose game multiply also covers the env diffuse.
    D is reachable in all 432 (the ablation edit already writes it at the `cb0[187]` endif): a possible next step.
    Live A/B: `[AO] FamilyB=0/1` (re-read with the other AO keys).
  - *Position.* 144 programs (`...Alp`-style variants without point lights) list SV_Position at register 0 in their
    ISGN with read mask 0. The patch sets the read mask to xy and declares `v0.xy` (no layout change), so all 432 are
    covered.
  - *Measured (composite_test --aob --fill, rc5_pcss vs rc6 pairs).* All other 1557 programs byte-identical to
    rc5_pcss. Bit-identical in the 10 standard cases with t28 unbound, AO = 1, and the marker off; AO 0.4 with the
    hemisphere ablated (blend 0, and blend 1 against itself without AO) bit-identical; AO 0.4 changes all 432 with RC
    unbound and at blend 1, and brightens none (hardware and WARP). The AO textures are uniform, so the per-pixel
    lookup is only shown to be in range, not aligned with geometry (in game: check AO lines up on family B surfaces).
  - *Not verified offline:* the look in game, and that the family B draws run after this frame's AO (if one ran
    before, it would read last frame's AO: a one-frame lag, not an error).
- **Keys:** `NearSplit=1` (0 = the P1 output even with RC on, the A/B), `NearSteps=3`. Planned: `HalfSize`
  (fallback), and a debug view in the RC Page Down cycle showing R, G and `Vfar`.

## 5. Phases

| Phase | Scope | Done when |
|---|---|---|
| P0 | Probe extension (section 0) | V1-V5 answered in `game-ao.md` |
| P1 | Stand-alone AO into t8.R, game chain skipped, `[AO] Enabled` A/B. No shader patch | Looks better than vanilla in your A/B; cost ≤ the vanilla chain |
| P2 | Near AO into t8.G, V0 through bake/gather, `Vfar` in the pack, family A t8 select patch | Seam test passes; in game the RC look is unchanged where AO ≈ V0, with contact detail added |
| P3 | Family B patch (t27 multiply) | Family B surfaces get AO; no change with AO disabled |
| P4 | Re-balance `OcclusionStrength` / `BounceGain`, because 0.5 was approved while family A was double-occluded. Decide E-after-AO from view 9 | Your approval |
| P5 (optional) | Per-sector coupling: gate E and V per direction sector with the bitmask instead of a scalar; near-field indirect from the bitmask (the SSIL half of the paper) | — |

## 6. Verification

- **Offline (`tools/rc_merge_test`):**
  - AO kernel on synthetic depth: a flat floor = 1; a 90° corner; a thin bar (thickness model: no full block
    behind it); characters' depth.
  - **Seam test:** on the doorway fixture, `AO_near(pixel) · Vfar` against `Vtotal` at probe resolution, where the
    pixel AO is sampled at the probe points. They must agree within a tolerance, which also measures the
    ratio-of-means error.
  - LOD consistency: `t0` / `wUpper` from the AO include equal the gather's for random depths and `C0Pixels`.
- **In game:** Page Down views for R, G and `Vfar`; `[AO] Enabled` 0/1 A/B; GPU timers (with `Diagnostics=1`) against
  the vanilla chain time from V5.

## 7. Risks

- **The ratio form under heavy near occlusion** (`V0` small, noisy): clamp and `eps`. The seam test measures it.
- **Mismatch in `C0Pixels` timing** (AdaptC0 changing between the frame the history was packed and the frame the
  AO is computed): small, because AdaptC0 moves slowly. The composite's `ok` still decides where RC applies.
- **The deferred-context ordering** (V1) could force the AO into a different place than the game's chain.
- **Family B** needs a new shader bundle, so its install is separate from the DLL install.
