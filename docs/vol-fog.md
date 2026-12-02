# Volumetric fog: passes, resources, maths

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.


Owner: volumetrics implementer. Status 2026-11-21: **v1 tested once in game (too bright, round-2 calibration below), round 2 untested**.
Facts on the game's data: `docs/vol-contract.md`. Shared-file edits: `docs/vol-integration.md`.

The fog is a froxel volume, built at the TAA point and lit by the map's own sun: `L = -ShadowLightDir`, with
the game's own shadow atlas and cascade matrices. It is layered **on top of** the vanilla fog. No game shader is
patched. It needs DLAA (F9) on (it runs inside the DLAA evaluate), and it does not need RC, AO or SSSR.

Source files:

| File | What |
|---|---|
| `shaders/vol/vol_common.hlsl` | Pure maths (slices, rays, cascade select, coverage, HG, density, integration, reprojection). The harness mirrors it. |
| `shaders/vol/vol_fog.hlsl` | `CSInject`, `CSIntegrate`, `VSFull`, `PSComposite` |
| `shaders/vol/vol_measure.hlsl` | `CSMeasure` calibration readout (own file: `groupshared` is CS-only) |
| `shaders/vol/vol_gate0.hlsl` | GATE-0 debug view `VS` / `PS` (moved out of `vol_probe.cpp`; the `kGate0` raw string is gone) |
| `shaders/vol/compile.py` | fxc to `shaders/vol/generated/g_vol*.h` |
| `src/vol_fog.cpp`, `include/vol_fog.h` | Resources, constants, dispatches, timers, ini keys of the fog |
| `src/vol_probe.cpp` | Capture (unchanged mechanism), GATE-0, hotkey, ini reload, calls `fog::Evaluate` |

---------------------------------------------------------------------------------------------------------

## 1. Frame flow (at the TAA point, immediate context)

`vol::Evaluate` is called from core's `EvaluateDlaa` after RC and SSSR, before DLSS. Core saves and restores
the whole pipeline state around it. Vol unbinds everything it bound before it returns.

1. The probe finishes the frame match and picks this frame's capture (section 2).
2. Debug 1–3: GATE-0 draws, and the fog is skipped.
3. Otherwise, with `Fog=1`: `fog::Evaluate` runs:
   - **Inject**: `CSInject`, 8×8×1 groups over X×Y×Z;
   - **Integrate**: `CSIntegrate`, 8×8 groups over X×Y, 64-step loop;
   - **Composite**: a full-screen triangle into the TAA input colour, blend `ONE, SRC_ALPHA`.

Our own draws run under the probe's `t_inVol` guard, so `vol::OnDraw` ignores them (and does not re-lock).

## 2. Spaces and which matrix is used for what

**Finding (log of 2026-11-21, Firelink).** The capture is not always the main camera.

- Some cascaded lit draws in Firelink come from a camera mirrored about a horizontal plane (y ≈ -55.5 abs),
  most likely a planar reflection.
- Their VS `gVC_CameraPos.y` is `2·(plane - eye.y)`, and the capture-vs-TAA row residual equals `2·|forward.y|`.
  This is the `order/match` residual of up to ~1.0 that gate-0 defect 2 was about. **It is not a one-frame lag.**
- The mirrored draws use the same receiver space and the same cascade matrices as the main draws.

Decision:

| Use | Source |
|---|---|
| Froxel rays, depth reconstruction, composite, reprojection, GATE-0 reconstruction | **TAA camera**: core's unjittered `clipToWorld` (eye-relative space) + absolute eye. Previous frame: vol stores its own copy (same formula as core's `clipToPrevClip`: `p_prev = p + (eye - eyePrev)`). |
| Cascade matrices, clamp rects, splits, ShadowLightDir, shadow fade, ShadowColor, FogCol, LsSunColor, exposure | **Capture** of the same frame (`$Globals` of a cascaded family A/B lit draw) |
| Atlas (t7) and comparison sampler (s7) | The capture's bound SRV and sampler |

- The cascade select uses `viewZ` of the **main** camera (TAA view row). This equals the game's `v1.w` for the
  main draws (residual 1e-7 in Burg and Tomb).
- Each frame, the probe also logs whether the capture's view matched the TAA view (`[vol] fog frames:` line,
  section 9). Mirrored captures are fine for light data.
- **Capture validation** (`vol_probe.cpp CaptureLit`):
  - a capture is kept only if `| |ShadowLightDir| - 1 | < 0.05`, the 16 cascade rows are not all zero and t7/s7
    are bound;
  - otherwise the next cascaded draw is tried. One draw per frame in Firelink has an all-zero `$Globals`.

## 3. Resources and bindings

All created on first use and recreated when the grid size changes. X, Y, Z = `GridX`, `GridY`, `GridZ`.

| Resource | Format | Size | Views |
|---|---|---|---|
| `inject[2]` (ping-pong; one is this frame, the other is history) | R16G16B16A16_FLOAT, Texture3D | X×Y×Z | SRV + UAV |
| `integrated` | R16G16B16A16_FLOAT, Texture3D | X×Y×Z | SRV + UAV |
| constants | 1 dynamic cbuffer (`VolFog`, section 5) | 768 B | |
| linear-clamp sampler | own | | |
| comparison sampler | **the game's s7** (filter 0x94 = comparison min/mag linear, border 0, GREATER) | | |
| timers | 1 disjoint + 4 timestamp queries × 8 frames (only with `Diagnostics=1`) | | |
| measure | structured buffer 2 × float4 (UAV) + 4 staging copies, read with `DO_NOT_WAIT` | 32 B | |
| colour SRV | own SRV of the TAA colour (typeless formats mapped to their typed format) | | |

Each inject texel holds `rgb = sigma_s · L_in` (in-scatter radiance per metre) and `a = sigma_t` (1/m).

Each integrated texel `i` holds, for the far edge of slice `i`, `rgb =` the in-scatter accumulated from the eye
and `a =` the transmittance.

With the default grid of 160×90×64, each volume is 7.4 MB (22 MB total).

History is read through an SRV, and the volume being written goes through a UAV. There are no typed UAV loads,
so FL 11_0 works.

| Pass | SRVs | Samplers | UAV | Output |
|---|---|---|---|---|
| CSInject | t0 history inject, t1 atlas | s0 cmp (game), s1 linear clamp | u0 inject[cur] | |
| CSIntegrate | t0 inject[cur] | | u0 integrated | |
| PSComposite | t0 depth (R24 X8), t1 integrated, t2 atlas | s0 cmp, s1 linear clamp | | RTV = TAA input colour |
| CSMeasure (every 8th frame, before inject, outside the timers) | t0 depth, t1 integrated (last frame's), t3 colour | s1 linear clamp | u0 measure | copied to staging |

## 4. Maths (all in `vol_common.hlsl`)

**Slices.** These are exponential in the main camera's view depth. `zNear = 0.5 m` and `zFar = MaxDistance`:

```
viewZ(s) = zNear · (zFar/zNear)^(s/Z)
s(viewZ) = Z · ln(viewZ/zNear) / ln(zFar/zNear)
```

- Slice `i` spans `s ∈ [i, i+1]`.
- The injected texel `i` is sampled at `s = i + 0.5 + (jz - 0.5)`.
- The integrated texel `i` = accumulation to `s = i+1`. A lookup at depth `viewZ` uses `w = (s - 0.5)/Z`,
  clamped. Below `s = 1`, the result is blended toward (0, 1) by `saturate(s)`.

**Froxel ray.**

- `ndc = ((x + jx)/X · 2 - 1, 1 - (y + jy)/Y · 2)`.
- The far point is `P = InvRows · (ndc, 0.5, 1)`, divided by w, and `dir = P - Eye`.
- The sample is `p = Eye + dir · t`, where `t` puts `viewZ(p)` on the slice depth (`VolRayPoint`).
- The path length through slice `i` is `(viewZ(i+1) - viewZ(i)) · |dir| / (viewRow.xyz · dir)`
  (`VolRayStretch`, taken at the column centre).

**Jitter.**

- `(jx, jy) = R2(frame)`, the plastic-constant sequence.
- `jz = frac(R1(frame) + IGN(x, y))`, where IGN is interleaved gradient noise. It decorrelates the columns.
- With `Jitter=0` (`Mode.y = 0`), all three are 0.5 (froxel centre); the IGN offset is not applied either.

**Sun visibility** at the froxel sample:

```
c0    = VolCascade(viewZ, Splits)                     // count(splits < viewZ) - 1
if c0 < 0: vis = 1
inset = 1 atlas texel (ShadowFade.w = 1/atlasWidth)   // the 2×2 hw PCF never reads the next quadrant
for c = c0..3:                                        // selected cascade, else the next coarser one covering p
    q = VolShadowCoordInset(p, Mtx[4c..4c+3], Clamp[c], inset)  // covered = w > 0 and inside the inset rect
    if covered:
        cmp  = Atlas.SampleCmpLevelZero(s7, q.xy, q.z)          // 1 = shadowed (GREATER)
        fade = saturate((Param.y - |p - Eye|) · Param.z)
        vis  = 1 - fade · cmp
        if c == 3: vis = VolUncoveredVisibility(vis, UncoveredSun, VolCoverEdge(q.xy, Clamp[3], inset), EdgeFade)
        return vis
return UncoveredSun                                   // outside every cascade
```

This is one comparison tap per froxel; temporal accumulation does the rest.

**Air beyond the shadow coverage.** The harness (F2) measured 8–34 % of the volume outside every cascade in its
fixtures.

- The game itself reads such points as shadowed (border 0). That caused the red sky in the old gate-0 view.
- Treating them as fully lit (v1) cut the shafts off at the cascade edge and made distant air glow evenly.

The rule now:

- **Outside every cascade's (inset) rect:** `vis = UncoveredSun` (ini, default 0.5: half-lit air, a neutral
  middle between shafts and shadow).
- **Near the edge of the cascade used, when no coarser cascade covers the point** (always for cascade 3; for
  cascades 0-2 where their rect borders uncovered air, R1): the measured `vis` is blended toward `UncoveredSun`
  over the outer `EdgeFade` fraction (ini, default 0.1) of the rect's smaller side.
- **Near the far split of the cascade used, when no coarser cascade covers the point (R4):** the same blend over
  the last `EdgeFade` fraction of the cascade's depth range `[Splits[c], Splits[c+1]]` (none for cascade 3). Past
  the split the camera selects c+1, and if nothing covers the point it is `UncoveredSun`, so without this there is
  a 0.5 shell at each split. Mirror rule, for cascade c actually sampled at view depth viewZ:
  `edge = min(VolCoverEdge(uv, Clamp[c], inset), VolCascadeDepthEdge(viewZ, c, Splits))`, where
  `VolCascadeDepthEdge = c == 3 ? 1 : saturate((Splits[c+1] - viewZ) / (Splits[c+1] - Splits[c]))`;
  `behind = some k > c whose inset rect covers p` (any coarser cascade, not only c+1: if c+2 covers the point, the
  far froxel samples c+2);
  `vis = (edge >= EdgeFade || behind) ? measured : lerp(UncoveredSun, measured, edge / EdgeFade)`.
  (Final rule. A fallback cascade c > c0 has depth edge 1, since viewZ lies before its range. Where two cascade edges
  end together and a coarser cascade covers the point, there is no fade and a 0.5 step remains: 1-37 pairs in the
  harness fixtures. Fading there would also fade 2k-3k froxels near the top rows, so it is deliberately not done.) `VolCoverEdge` is 0 at the edge and 0.5 at the centre.
  So there is no hard edge.
- **Outside its own cascade's rect but inside a coarser cascade:** the point uses the coarser cascade, with no
  fade.

GATE-0 uses the same fallback with a 2.5-texel inset (3×3 offset taps + 2×2 PCF). Points outside every cascade
show as "uncovered" (untinted / light blue / dark cyan), not as shadowed.

**Phase.** `cosθ = dot(normalize(p - Eye), L)`, and the HG phase is normalised so that isotropic = 1:

```
phase(cosθ, g) = (1 - g²) / (1 + g² - 2g·cosθ)^1.5
```

The peak is `(1+g)/(1-g)²`: 3.9 at the default g = 0.4 (6.0 at g = 0.5).

**Density** (sigma_t, 1/m):

```
heightAbs = p.y + AbsOffset.y                    // absolute world height (y up)
noise01   = value noise 3D at (p + AbsOffset + wind·time) / NoiseScale   (2 octaves, trilinear, 0..1)
sigma_t   = Density · min(exp(-HeightFalloff · (heightAbs - heightBase)), 4) · max(1 + Noise·(2·noise01 - 1), 0)
            · VolFarDensity(viewZ, FarFade)
```

- `heightBase` = the absolute camera height, smoothed with a 4 s time constant, plus `HeightOffset`. It snaps on
  a scene change. Maps span hundreds of metres of absolute height, so a fixed base height cannot work.
- Albedo is 1, so `sigma_s = sigma_t`.

**Far density fade (round 2, `VolFarDensity` in `vol_common.hlsl`).** `t = saturate((viewZ - FarFade.x) ·
FarFade.y)`, `t = t²(3 - 2t)`, factor `= lerp(1, FarFade.z, t)`, applied to sigma (extinction and scatter
together, so it is a thinner medium, not a darker one). `viewZ` is the froxel's (jittered) view depth.
`FarFade = 0` (the harness rig's zero-filled registers) gives factor 1. The CPU sets:

- `FarFade.x` (start) = the **shadow reach**: the largest view depth on the TAA camera's centre ray (ndc 0,0) that
  some cascade's 1-texel-inset rect covers (`ShadowReach` in `vol_fog.cpp`, 128 steps to MaxDistance, the same
  test as `VolShadowCoordInset`), smoothed over 0.5 s and snapped on a scene change. Keyed on coverage, not on
  `Splits.w`, because cascade 3 can reach far past the last split (fixture s6_b13: ~199 m with the split at 100).
  `FarFadeStart > 0` overrides it; with no usable capture (sunless, menus) it is `FarFadeNoSun`.
- `FarFade.y = 1 / FarFadeLength`, `FarFade.z = FarDensity`.

So past the cascades the air, which can only be `UncoveredSun`-lit, thins to `FarDensity` over `FarFadeLength`
metres. The vanilla distance fog already handles the far scene.

**In-scatter.**

```
L_in = SunColor · sunOn · phase(cosθ, g) · vis + AmbientColor
inject = float4(sigma_t · L_in, sigma_t)
```

**Temporal reprojection** (inject pass, at the froxel **centre**):

- `p_prev = p_centre + (eye - eye_prev)`, then `VolHistoryCoord(p_prev, PrevRows)` gives `(uvw, valid)`.
- The history value is sampled trilinearly from `inject[prev]`.
- `out = lerp(current, history, valid · HistoryWeight)`.
- HistoryWeight = `History` (0.9). It is 0 on a reset: first frame, grid change, scene change (camera jump >
  JumpMeters, a frame gap > 0.25 s such as a loading screen or warp, or sun direction changed by more than 0.5°),
  or the previous frame had no fog. A scene change also snaps heightBase, the colours and the sun decision.

**Integration** (one thread per X×Y column, slices front to back):

```
acc = (0,0,0, 1), z0 = 0                      // slice 0 integrates from the eye (covers the first 0.5 m too)
for i in 0..Z-1:  len_i = (viewZ(i+1) - z_i) * stretch;  z_{i+1} = viewZ(i+1)
                    acc = VolIntegrateStep(acc, inject[i].rgb, inject[i].a, len_i);  integrated[i] = acc
VolIntegrateStep: tr = exp(-ext·len); S = ext > 1e-7 ? (scat - scat·tr)/ext : scat·len; acc.rgb += acc.a·S; acc.a *= tr
```

**Composite** (per pixel):

- `p = InvRows · (ndc, depth, 1) / w` and `viewZ = viewRow · p`.
- Depth ≥ 1 or a non-positive w counts as infinitely far.
- `zc = min(viewZ, MaxDistance)`, and `(S, T)` = the integrated volume trilinear at `(uv, VolIntegratedW(zc))`,
  blended toward `(0, 1)` by `VolNearFade`.
- The result is blended toward `(0, 1)` by `VolFarAmount(viewZ, MaxDistance, FarAmount)`:
  - 1 up to 0.75·MaxDistance;
  - a smoothstep down to `FarAmount` at MaxDistance and beyond (sky, far vistas).

  There is no ring at MaxDistance when FarAmount < 1.
- Output `float4(S, T)` with blend `ONE, SRC_ALPHA`: `colour' = colour·T + S`.

## 5. Constant buffer `VolFog` (b0, all passes and GATE-0; 48 float4 = 768 B)

| Reg | Name | Content |
|---|---|---|
| 0–3 | `InvRows[4]` | clip → receiver: `p_h = (dot(InvRows[i], clip))`, divide by `.w` (transpose of core's row-vector clipToWorld) |
| 4 | `ViewRow` | view depth row: `viewZ = dot(xyz, p) + w` |
| 5 | `Eye` | xyz eye in receiver space (≈ 0), w unused |
| 6–9 | `PrevRows[4]` | previous frame world → clip rows (row 3 = previous view depth) |
| 10 | `PrevShift` | xyz `eye - eye_prev` (absolute), w history weight |
| 11 | `AbsOffset` | xyz receiver → absolute (`eyeAbs - Eye`), w time (s, wrapped at 3600) |
| 12–27 | `Mtx[16]` | cascade rows (capture) |
| 28–31 | `Clamp[4]` | cascade clamp rects |
| 32 | `Splits` | ShadowStartDist |
| 33 | `ShadowFade` | x fade start (ShadowMapParam.y), y fade scale (.z), z 1 if the atlas is valid, w one atlas texel in uv (1/width) |
| 34 | `SunDir` | xyz L (toward the sun), w sun factor 0..1 |
| 35 | `SunColor` | rgb (intensity included), w anisotropy g |
| 36 | `Ambient` | rgb (intensity included), w Density |
| 37 | `Height` | x heightBase (abs), y HeightFalloff, z max factor (4), w Noise |
| 38 | `NoiseP` | xyz wind offset (m), w 1/NoiseScale |
| 39 | `Grid` | X, Y, Z, 1/Z |
| 40 | `Range` | x zNear, y zFar, z FarAmount, w UncoveredSun |
| 41 | `Jitter` | jx, jy, jz, frame |
| 42 | `Screen` | width, height, 1/width, 1/height |
| 43 | `Mode` | x debug mode, y 1 = jitter on, z EdgeFade, w unused |
| 44 | `GateColor` | ShadowColor (GATE-0 only) |
| 45 | `GateParam` | x pow exponent (GATE-0 only) |
| 46 | `FarFade` | x start (view z, m), y 1/length, z far density factor, w unused (all 0 = no fade) |
| 47 | `DebugScale` | x scene white for debug views 4–6 (2 × the smoothed mean scene luminance; 0 = 1), y CSMeasure classification (1 = by sun visibility, 0 = all shadowed), zw unused |

## 6. Sun on/off (sunless maps)

For each frame, the target sun factor is **0** when any of the following holds. Otherwise it is 1.

| Rule | Why |
|---|---|
| `Sun=0` in the ini | user |
| no valid capture this frame (section 2), or no t7/s7 | no matrices: the atlas cannot be read |
| ShadowLightDir is the dummy straight-down vector: `|x| < 1e-4`, `|z| < 1e-4`, `y < -0.999` | Tomb of the Giants (`(1.4e-7, -1, 2e-14)`) |
| `SunlessShadowW=1` (default 0) and `ShadowColor.w > 0.01` on more than half of the frame's cascaded draws | Tomb has 0.102 / 0.1275. Firelink, Burg and the title screen have 0. Off by default since 2026-11-29: Oolacile Sanctuary has a real sun with ShadowColor `(0.72,0.72,0.72,0.072)` and lost its shafts; the Tomb is caught by the dummy-dir rule. |
| `max(ShadowColor.rgb) < 0.01` on **every** cascaded draw of the frame (frame-wide max) | title screen / menus (`(0,0,0,0)`) |

**The ShadowColor rules are frame-wide.** The harness (F6) found that one draw's ShadowColor can be 0 while the
rest are not: 24 of 348 draws in scene #1.

- The probe snapshots ShadowColor for every cascaded lit draw executed before the TAA.
- It passes three values: the count, the max of `max(rgb)`, and the fraction with `.w > 0.01`
  (`fog::Light::frame*`).
- Without that count, the rule falls back to the captured draw.

**Hysteresis.** The raw per-frame decision must hold for 15 consecutive frames before the target flips. It snaps
on the first frame and on a history reset. Then the factor eases as below.

- While the hold keeps the old target (raw differs from target), the ShadowColor strength and the frame max are
  not updated either, so the sun keeps its last strength until the flip.

- The factor eases toward the target at 4 per second (~0.25 s ramp), so a single bad frame does not pop.
- On a frame with no valid capture the sun is not sampled at all, because there are no matrices.
- Ambient fog stays in every case.
- The rule is logged on every change (`[vol] fog sun on|off (reason)`).
- In the Tomb, the cascade matrices are not a sun either: row 3 is `(1, 0, 0, ...)`, a perspective light (the
  lantern?). The atlas reads everything as occluded, so the rule is needed even without the ShadowColor.w hint.

## 7. Colour and calibration (round 2)

Every input is smoothed with a 0.5 s exponential time constant and snaps on a scene change, because the
captured draw's `FogCol` / `LsSunColor` / `ShadowColor` vary between draws within a frame.

**Why calibrate against the scene.** The first in-game run (Firelink, 2026-11-21) was a milky wash: the sun term
was `tint · max(ShadowColor) · exposure` ≈ 0.95 in absolute units, the game's FogCol is ≈ 0.005, and
`cb0[88].x` reads 1. There is no game constant that is the sun's radiance in TAA-buffer units:

- Family A (`HemEnv`, the live world/armour path) has **no analytic sun light**. Sun diffuse is baked into
  lightmaps / probes, and the shadow rate multiplies the env/ambient term (`ggx-lighting-findings.md`,
  vol-contract §3). `DirLightVec`/`DirLightCol` exist only in family B / `HemDir3`, never seen cascaded in game.
- `LsSunColor` (Firelink (6, 3.53, 1.88)) is the Hoffman–Preetham scatter colour, applied in gamma space inside
  `lerp(c, c·ext·R + inscatter, LsSunColor.w)`. It is a blend input, not a radiance.
- Lit shaders shade in a gamma-like space and end with `pow(x, 2.2) · cb0[88].x`, with an optional t6
  auto-exposure when `cb0[91].x != 0` (sssr notes, 288/912 programs). `cb0[88].x` read 1 throughout the one
  Firelink run (one map, one run: not proven constant). `cb0[91].x` is now logged.

So the units are **measured from the light**, not from what the camera looks at (round 2, revised after review):

- `CSMeasure` (`vol_measure.hlsl`) samples a 64×32 grid every 8th frame, BEFORE our composite, so our fog never
  feeds back into it. Results come back through a 4-deep staging ring read with `DO_NOT_WAIT`: no stall.
- For every geometry sample (`depth < 1`) it reconstructs the surface point and evaluates the fog's own
  `SunVisibility` there (atlas + game comparison sampler; the same lookup the froxels use, 1-texel inset, cascade
  fallback, edge fades). Samples with `vis > 0.9` are **sunlit**, `vis < 0.1` **shadowed**; penumbra, edge-fade
  and `UncoveredSun` samples count in neither. While the sun is off (sunless map, no capture; `DebugScale.y` = 0)
  every geometry sample counts as shadowed.
- **`sunUnit` = mean lum(sunlit) − mean lum(shadowed)** ≈ the sun's irradiance × typical albedo × N·L.
  **`ambientUnit` = mean lum(shadowed)** ≈ the ambient irradiance × albedo. Rec.709 luminance.
- Update rule per readback: `ambientUnit` needs ≥ 64 shadowed samples; `sunUnit` needs ≥ 64 of each class.
  A class with too few samples (sky, fully indoors, fully lit view) keeps its last value. Both are clamped to
  [0, 1e3] and smoothed with `CalibrationTime` (4 s) exponential smoothing, so turning toward a dark wall does not
  dim the shafts.
- **Scene change** (history reset, section 4): the previous scene's units are kept (no blank frames, no fade-in)
  and the readbacks in flight are dropped; each unit then **snaps** to the new scene's first valid measurement of
  its class. Before the very first measurement of the session a unit is 0.
- On sunless maps `sunUnit` is unused (the sun factor is 0); `ambientUnit` follows the whole scene.
- Needs the immediate context and an SRV-bindable colour. Otherwise it logs `fog calibration readout unavailable
  (...)` once and `Calibrate` uses absolute units.
- The mean scene luminance is still measured (1 s smoothing), only for the debug-view white (`DebugScale.x`) and
  the log.

**Sun** (both modes).

- `hue = LsSunColor.rgb / lum(LsSunColor.rgb)`, or white when that luminance is under 1e-3.
- `tint = lerp(white, hue, SunSaturation)`, then renormalised to luminance 1. The ini override `SunColor=r,g,b`
  replaces the tint.
- `strength = max(ShadowColor.rgb)`, frame-wide (section 6): Firelink 0.8, Burg 1.0, the map's shadow contrast.

| | `Calibrate=1` (default) | `Calibrate=0` (absolute, v1) |
|---|---|---|
| `SunColor.rgb` | `tint · SunIntensity · sunUnit · strength` | `tint · SunIntensity · strength · exposure` |
| `Ambient.rgb` | `ambTint · AmbientIntensity · ambientUnit` | `FogCol.rgb · AmbientIntensity · exposure` (`TintFromFog=0`: 0.05 grey) |

- `ambTint` = FogCol's chroma, like the sun's: `lerp(white, FogCol/lum(FogCol), SunSaturation)` renormalised to
  luminance 1; white when `TintFromFog=0` or FogCol is black.
- Sun and ambient are independent: a map with weak sun / strong ambient (overcast, interiors lit through
  openings) gets correspondingly weak shafts and its own haze level.
- `exposure` = family A `cb0[88].x` clamped to [0.05, 20] when `UseExposure=1`; only absolute mode uses it (the
  measurement already includes it).

**Default budget (Calibrate=1).** Physically, isotropic single scattering of albedo-1 fog over a surface of
albedo ρ lit at N·L gives fog in-scatter per unit (1 − T) ≈ `E/(4π)` against the surface's `ρ·E·N·L/π`, i.e.
SunIntensity ≈ 1/(4ρ·N·L) ≈ 1.4 for ρ 0.3. The defaults are deliberately below that (a modest haze):
`SunIntensity` 0.75, `AmbientIntensity` 0.5.

Scratch smoke test (two-tone scene: shadowed half 0.25·g, sunlit half 1.25·g, g = 0.2 and 0.02; the atlas
shadows the same half; geometry at 50 m; sun from the side; Firelink's FogCol / LsSunColor / ShadowColor 0.8):
sunUnit = g and ambientUnit = 0.25·g exactly, 1024 / 1024 samples, independent of g. Fog at 50 m = **5.0 % of
the scene with SunIntensity 0.5, 6.1 % with 0.75** (half the air shadowed), T 0.83; shadow reach 58.6 m for a
60 m rect. Per view at 50 m (`1 − T` ≈ 0.17, HG g = 0.4: phase 0.67 at 90°, 3.9 toward the sun, 0.31 away;
this sun : shade contrast 5 : 1):

| View | lit air | shadowed air |
|---|---|---|
| side (90°) | ~9.5 % | ~2.5 % |
| toward the sun | ~55 % | ~2.5 % |
| away from the sun | ~5 % | ~2.5 % |

Lit : shadowed air ≈ 4 : 1 sideways, so shafts read. Toward the sun the forward lobe dominates (usually against
the bright sky). **Not verified in game**: read the `fog calib:` line (section 9) and tune `SunIntensity` /
`AmbientIntensity` / `Density` from its percentages.

## 8. ini `dsr_vol.ini` `[Vol]`

The file sits next to the DLL and is optional. It is re-read about 1 s after it is saved. Every key below is
live except where noted; a grid change rebuilds the volumes.

```ini
[Vol]
Enabled=1           ; 0/1   master switch; 0 = every vol hook returns at once (needs a restart to turn back on fully)
Fog=1               ; 0/1   volumetric fog (0 = probe + GATE-0 only)
Sun=1               ; 0/1   sun in-scatter (shafts); 0 = ambient fog only
Density=0.003       ; 0..0.1     extinction at the base height, 1/m (0.003 = 26 % over 100 m)
HeightFalloff=0.04  ; 0..1       1/m; density e-folds every 1/HeightFalloff m above the base height
HeightOffset=0      ; -200..200  m; base height relative to the (smoothed) camera height
Anisotropy=0.4      ; -0.9..0.9  HG g; >0 = brighter looking toward the sun (0.4: 3.9x peak, 0.67 at 90 deg)
Calibrate=1         ; 0/1        1 = units measured from the light (sunlit/shadowed surfaces, section 7); 0 = absolute v1 units
CalibrationTime=4   ; 0.5..60    s; smoothing of the measured units
SunIntensity=0.75   ; 0..20      sun radiance: x sunUnit (Calibrate=1; ~1.4 = physical for albedo 0.3) or absolute scale (Calibrate=0)
SunSaturation=0.35  ; 0..1       how much of the map's LsSunColor hue tints the sun (0 = white)
SunColor=auto       ; auto | r,g,b   override of the sun tint (renormalised to luminance 1)
AmbientIntensity=0.5; 0..20      ambient radiance: x ambientUnit (Calibrate=1) or x FogCol (Calibrate=0)
TintFromFog=1       ; 0/1        ambient colour = the map's FogCol (1) or neutral grey (0)
UseExposure=1       ; 0/1        Calibrate=0 only: multiply sun and ambient by the game's exposure (family A cb0[88].x)
MaxDistance=150     ; 20..1000   m; froxel grid depth; sky and far pixels clamp here
FarAmount=1.0       ; 0..1       fog strength at/beyond MaxDistance (sky, vistas); smooth ramp from 0.75*MaxDistance
FarFadeStart=0      ; 0..1000    m; where the medium starts to thin; 0 = auto (shadow reach on the centre ray)
FarFadeLength=25    ; 1..500     m; length of the thinning ramp (smoothstep)
FarDensity=0.25     ; 0..1       density factor past the ramp (1 = no far fade)
FarFadeNoSun=40     ; 1..1000    m; ramp start when there is no usable capture (sunless maps, menus)
Noise=0.3           ; 0..1       density noise amplitude
NoiseScale=12       ; 1..200     m; noise feature size
WindX=0.6           ; -20..20    m/s noise scroll (x)
WindY=0.0           ; -20..20    m/s noise scroll (y, up)
WindZ=0.25          ; -20..20    m/s noise scroll (z)
History=0.9         ; 0..0.98    temporal blend weight of the reprojected history
UncoveredSun=0.15   ; 0..1       sun visibility of air outside every shadow cascade (0 dark, 1 fully lit)
EdgeFade=0.1        ; 0.01..0.5  fraction of a cascade rect (edge with no coarser cascade behind) over which visibility fades to UncoveredSun
Jitter=1            ; 0/1        per-frame froxel jitter (needs History > 0 to be smooth)
GridX=160           ; 32..320    froxel columns
GridY=90            ; 16..180    froxel rows
GridZ=64            ; 16..128    depth slices
Diagnostics=0       ; 0/1        GPU timers + per-frame match stats, logged every 600 frames
Debug=0             ; 0..6       see section 10; also cycled by DebugKey
DebugKey=46         ; VK code; 46 = Delete
; probe (docs/vol-contract.md section 8)
BurstFrames=6
PeriodFrames=1800
JumpMeters=40
LoadGapFrames=20
```

## 9. Log lines (`[vol]`)

| Line | When |
|---|---|
| `fog settings: ...` | start and every ini reload: all fog keys as parsed |
| `fog ready: grid XxYxZ, N MB` / `fog init failed: ...` | first fog frame / on failure |
| `fog sun on (...)` / `fog sun off (reason)` | each change of the target |
| `fog history reset (reason)` | camera jump, sun direction change, grid change |
| `fog colour: sun (...) ambient (...) exposure e, ShadowColor (...), LsSunColor (...), FogCol (...)` | about every 10 s while the fog runs, and on scene change |
| `fog frames: n, capture matched TAA view m (mirrored/other k, max residual r), no capture c, sun on s` | every 600 frames |
| `fog GPU ms: inject a, integrate b, composite c, total t (avg over n)` | every 600 frames with `Diagnostics=1` |
| `fog calib: sunUnit s, ambientUnit a; samples sunlit n (lum), shadowed m (lum) [sun off: all geometry = shadowed], scene lum L (geometry g % of 2048); fog at 50 m S50 = q % of scene, T t50; at depth S = p %, T t; sun lum, ambient lum, far fade from z m; exposure, auto-exposure flag cb0[91].x` | every 120 frames with `Diagnostics=1`, else every 600. `(none yet)` = that unit has never been measured. Fog figures lag one frame. |
| `fog calibration readout unavailable (why): ...` | once, when the readout cannot run |

## 10. Debug views (`Debug`, cycled by Delete: 0 → 1 → … → 6 → 0)

| Mode | View |
|---|---|
| 1 | GATE-0: the scene tinted red where the game's sun shadow is (TAA-camera reconstruction). Uncovered = untinted. |
| 2 | GATE-0: visibility `rate` (grey). Magenta = before split 0. Uncovered = light blue. |
| 3 | GATE-0: cascade colours (red, green, blue, yellow), darkened in shadow. Uncovered = dark cyan. |
| 4 | **Fog only**: the in-scatter `S` over black, in scene units (as composited) |
| 5 | **Transmittance** `T`, scaled so T = 1 is `DebugScale.x` = 2 × the mean scene luminance (raw 0–1 values saturate in the HDR buffer: the round-1 "white" view did not mean T ≈ 0.9) |
| 6 | **Sun visibility in the volume**: the average of `vis` over the ray's shadowed part, 32 steps from the eye to `min(surface, FarFade.x)` (the shadow reach), shown as `vis³` (stretched near 1) from blue (shadowed) to warm (lit), scaled like mode 5. Uncovered air past the reach is left out: averaged in, it flattened the round-1 view. The sun factor shows as overall brightness. |

The fog is skipped in modes 1–3, so GATE-0 stays readable. Leaving mode 3 for mode 4 is not a scene change: the
frame gap after GATE-0 frames only drops the history (no snap, no `fog history reset` line). Camera jumps and
sun-direction changes still reset. The probe's hotkey bursts do not stall (round-1 log: the reset came only on
3 → 4, never on 4 → 5 or at periodic bursts).

## 11. Cost (estimate, 1440p, 4060 Ti, 160×90×64)

| Pass | Estimate | Main costs |
|---|---|---|
| Inject (922k froxels) | ~0.25–0.35 ms | 1 compare tap + 1 trilinear history + 16 hash noise |
| Integrate | ~0.05–0.1 ms | 14.4k threads × 64 serial steps |
| Composite (3.7 Mpx) | ~0.1 ms | 1 depth load + 1 trilinear |
| **Total** | **~0.4–0.6 ms** | Budget: 1 ms. Mode 6 costs extra (32 compare taps/px); it is debug only. |

Measure it with `Diagnostics=1`.

## 12. Notes for the harness (`tools/vol_harness`)

- GATE-0 is now `shaders/vol/vol_gate0.hlsl` (entry points `VS`, `PS`, `vs_5_0` / `ps_5_0`). The `kGate0` raw
  string in `vol_probe.cpp` no longer exists.
- The GATE-0 cbuffer `C` (b0) is the first 44 float4 of `VolFog` (section 5): the same names and the same
  registers. GATE-0 reads `InvRows`, `ViewRow`, `Eye`, `Mtx`, `Clamp`, `Splits`, `ShadowFade` and `Mode`, plus
  `GateColor` (reg 44: ShadowColor) and `GateParam` (reg 45: x pow exponent).
- All maths to mirror: `vol_common.hlsl`. Every function there is pure.
- Round 2: `VolFarDensity` (section 4) multiplies sigma in `CSInject`; registers 46/47 are `FarFade` /
  `DebugScale` and zero means the old behaviour, so the rig's zero-filled `reserved` keeps v1 results.
- Round 2, module tests: with the default `Calibrate=1` the brightness follows units measured from the test
  colour and atlas, asynchronously (0 until the first readback of each class, then `CalibrationTime` smoothing).
  `CSMeasure` also uses `DebugScale.y` (1 = classify by sun visibility). Module cases that compare
  absolute output (sun peak direction, Tomb == Sun=0) need `Calibrate=0` in the test ini, or several frames
  with a non-black colour for the calibrated path.
- The fog passes include `vol_common.hlsl` and use the bindings in section 3.

## 13. Not in v1

- **Point-light in-scatter** (t16–t18): not implemented, deferred. The cluster walk per froxel needs the lit
  pass's cluster constants and a capture of three structured buffers. It is not cheap enough to fit v1
  alongside validation.
- **Fog on transparents**: they get the fog of the opaque surface behind them (contract section 5).
- **Replacing the vanilla fog**: not done; we layer on top of it.

## 14. Verification status

**Verified offline**, with a scratch smoke test linking the real `src/vol_fog.cpp` on a D3D11 device. It ran on
the 4060 Ti at FL 11_0 and FL 12_1, and on WARP at FL 11_0.

- All six precompiled shaders pass `CreateComputeShader` / `CreateVertexShader` / `CreatePixelShader`.
- **Uniform ambient fog**, sigma 0.01 at viewZ 50: the composite gives 0.626 against the analytic
  `T + 0.05·(1-T)` = 0.6262. Debug 5 gives T = 0.6064 against `exp(-0.5)` = 0.6065.
- **Sun through a synthetic half-shadowed atlas** (compare GREATER, border):
  - fog-only in-scatter: shadowed half 0.022, lit half 0.156;
  - debug 6: blue on the shadowed half, warm on the lit half;
  - GATE-0 mode 1: red on the shadowed half, white on the lit half.
- **30 jittered frames with history and noise**: the output stays finite.
- **GPU time**: about 0.3 ms total at 2560×1440 in the cleanest window (inject 0.10, integrate 0.03, composite
  0.17). The game was running on the same GPU (99 % load), so the later windows are contaminated and not
  meaningful. The in-game `Diagnostics=1` line is the real number.

**Harness review fixes (F1–F6, 2026-11-21).**

- **F4:** Jitter=0 now samples the exact froxel centre, keyed on `Mode.y`.
- **F2:** uncovered air uses `UncoveredSun`, with an `EdgeFade` fade at the edge of the last cascade.
- **F3:** clamp rects are inset by 1 texel (2.5 for GATE-0), with fallback to the next coarser cascade.
- **F5:** `FarAmount` ramps smoothly from 0.75·MaxDistance.
- **F6:** the ShadowColor rules are frame-wide, with 15-frame hysteresis.
- **F1:** the light axis is `cross(row0,row1)`, in the contract and the probe log.

The harness checks that encode the v1 rules now fail by design: uncovered = lit, single tap without inset or
fallback, IGN with `Mode.y` unset, a hard FarAmount step, and null atlas = lit with `Range.w` = 0. They need the
harness's mirror updated to this section.

**Harness review fixes (N1, R3, 2026-11-21).**

- **N1:** a frame gap > 0.25 s counts as a scene change (it used to only clear the history, so the jump test never
  ran and heightBase, colours and the sun decision eased in).
- **R3:** the sun strength is held while the 15-frame hysteresis holds the old target.
- **R1:** the EdgeFade toward UncoveredSun applies at any cascade edge with no coarser cascade behind it, not only
  cascade 3. The harness mirror at ff44274 still models the cascade-3-only fade, so its suite 2 / suite 6
  coverage checks fail on the cascade 0-2 edge band until the mirror is updated (R2: no change).
- **R4:** the same fade over the last EdgeFade of a cascade's depth range when no coarser cascade covers the point
  (rule above). A covering coarser cascade still means no fade (the R1 rule; the 667ea7c "max of covering edges"
  variant was reverted). GATE-0 is unchanged. At 64 slices the depth fade is narrower than one slice near
  31/62 m, like R2. At 512 slices the harness split-boundary step drops from 0.5 to <= 0.1.

**Not verified (needs the game):**

- whether the reconstruction matches in game (TAA camera);
- shaft alignment;
- the mirrored-capture handling;
- brightness and colour scale (exposure, FogCol, LsSunColor);
- the sunless rule in maps other than the Tomb;
- the cost under real load.

## 15. In-game test plan (lead installs; DLAA F9 on)

Optional `dsr_vol.ini` for the first run:

```ini
[Vol]
Diagnostics=1
```

### 1. Firelink Shrine, daytime

1. Stand 10 s where the sun casts crisp shadows, for example the steps and the ruined arches.
   - The fog should be a subtle haze.
   - Looking toward the sun (up and toward the aqueduct), there is a soft glow, and darker streaks behind the
     arches and pillars.
2. Press **Delete** once (1, red).
   - The red must sit on the cast shadows as before.
   - **The sky must not be red any more** (defect 1).
   - Turn and walk: the red must not slide. GATE-0 now reconstructs with the TAA camera.
3. Press **Delete** 3 more times (4, fog only).
   - Light and dark shafts must run parallel to the cast-shadow direction on the ground, and start at the shadow
     casters.
   - Turn and walk: the shafts stay fixed in the world, with no lag and no smearing trails.
4. Press **Delete** (5, transmittance): a smooth grey gradient, darker with distance. No blocks and no flicker.
5. Press **Delete** (6, sun visibility): blue where the air is in shadow, and the blue must line up with the red of
   mode 1. Press **Delete** (0, off).
6. **Log**:
   - `fog sun on (ShadowLightDir (0.3716,-0.866,-0.3346))`.
   - `fog colour: ...`: note the values.
   - `fog frames: ... capture matched TAA view m (mirrored/other view k ...)`. `k > 0` is expected in Firelink,
     and is harmless.
   - `fog GPU ms: ... total` must be ≤ ~1 ms.

### 2. Undead Burg, an interior with doors or windows (e.g. the tavern / houses)

- Shafts appear only where sunlight comes through openings. No glow through walls or the roof.
- Mode 6 is mostly blue inside.
- **Log**: `fog sun on (ShadowLightDir (-0.152,-0.682,0.715))` after the scene change.

### 3. Tomb of the Giants

- **Log**: `fog sun off (dummy straight-down ShadowLightDir (sunless map))` or `(ShadowColor.w > 0 ...)`.
- Mode 4 shows only a faint ambient fog in the map's own dark fog colour. Mode 6 is dim overall, because the sun
  factor is 0.
- No uniform shaft glow anywhere.

### 4. Live tuning (optional; the ini reloads ~1 s after saving)

- Contrast: `Fog=0` against `Fog=1`.
- Make the shafts obvious: `Density=0.01`.
- Ambient only: `Sun=0`.
- **Brightness**: read the `fog calib:` line. `at 50 m ... %` should be roughly 5–15 % in daylight. Scale
  `SunIntensity` (shafts and glow) and `AmbientIntensity` (flat haze) from it; `Density` scales both and the
  extinction. `Calibrate=0` returns to the absolute v1 units.
- Far air: `FarDensity=1` disables the far thinning; `UncoveredSun` sets how lit the air past the cascades is.

### 5. Send the log

Send the `[vol]` lines of `dsr_dlaa.log`, with roughly which map each `scene #N` was.
