# Split RC tracer for DSR: screen space + voxel clipmap + light visibility

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.


Status: **v1, 2026-11-19 (tracer).** This implements `rcTraceRay` and the trace + deposit pass of
`docs/rc-contract.md` (v2, §9, §10). Shared definitions live in `include/rc_voxel.h` and
`shaders/rc/rc_voxel_common.hlsl`. Nothing here has run in game yet. The last section lists what must be checked
there.

Files (all tracer-owned):

| File | Contents |
|---|---|
| `include/rc_voxel.h` | CPU mirror of the clipmap constants, buffer layouts, the b2 `RcVoxel` cbuffer struct, voxel API |
| `src/rc_voxel.cpp` | Ini, voxel resources, caster replay (voxelizer GS/PS), lit-draw constant sampling, scroll bookkeeping |
| `src/rc_trace.cpp` | Trace hook (`rc::RegisterTrace`): inject, scroll clear, voxel update, Hi-Z, lights, deposit, lit shadows, debug, timers |
| `include/rc_trace.h` | Tracer-side API used by `rc_trace.cpp` (debug names, stats) |
| `shaders/rc/rc_voxel_common.hlsl` | Pure addressing, packing and the voxel DDA, written against resource macros (harness-compilable) |
| `shaders/rc/rc_voxel.hlsl` | Voxelizer GS/PS, `CSVoxelClear`, `CSVoxelInject`, `CSVoxelUpdate` (carve, normals, sun visibility), `CSLightList` |
| `shaders/rc/rc_trace.hlsl` | `rcTraceRay`: Hi-Z screen march, voxel continuation, hit shading, `rcLightVisibility` |
| `shaders/rc/rc_trace_passes.hlsl` | `CSHiZCopy` / `CSHiZReduce`, `CSDeposit`, `CSLitShadow`, debug VS/PS |
| `docs/rc-tracer-integration.md` | What other owners need to do (compile entries, composite needs, nothing in core.cpp) |

## 1. Pipeline per frame

The trace hook runs inside `rc::Evaluate`, after the probe passes (contract §12, step 6). On the immediate
context, in order:

| # | Pass | What it does |
|---|---|---|
| 0 | (CPU) | New clipmap origins from this frame's camera (snapped). Update the b2 `RcVoxel` cbuffer. Reset everything on teleport (> `ResetDistance` m) or on the first frame |
| 1 | `CSVoxelClear` | Zero the bricks whose toroidal texel now belongs to a different absolute brick (newly exposed slabs) |
| 2 | `CSVoxelInject` | Visible static pixels set their voxel's occupancy bit and blend their lit HDR colour and normal into its radiance |
| 3 | `CSVoxelUpdate` | Amortised over `UpdateFrames` frames: carve voxels the depth buffer proves empty, normals for never-seen voxels, sun visibility |
| 4 | `CSHiZCopy` / `CSHiZReduce` | Own min-depth chain (characters written as the far plane), full mip chain, t12 |
| 5 | `CSLightList` | Compact the referenced clustered point lights (t16/t17/t18 of the lit pass) into a ≤ 64-entry list, t14 |
| 6 | `CSDeposit` | One ray per 2x2 record block: `rcTraceRay`, then the contract §10 deposit rule into `RcAccum[0..3]` |
| 7 | `CSLitShadow` | Optional (`LitShadows=1`): voxel-traced visibility of up to 4 tagged point lights per pixel, for the lit shaders |
| 8 | Debug PS | Optional (`Debug=1..7`): writes a view over the TAA input colour |

The **voxelizer** is not part of the hook. It runs inside the game's sun-shadow pass, on whichever deferred
context records a caster draw: `pshadow::OnDraw` calls our callback before its own early-out. The callback
replays the draw once with our GS/PS (§3).

## 2. Voxel clipmap

### Size: 4 levels × 128³, level-0 voxel 0.25 m

| Level | Voxel | Window | Covers (from the camera) |
|---|---|---|---|
| 0 | 0.25 m | 32 m | ±16 m |
| 1 | 0.5 m | 64 m | ±32 m |
| 2 | 1 m | 128 m | ±64 m |
| 3 | 2 m | 256 m | ±128 m |

Why 0.25 m:

- **DSR is in metres** (sssr-findings: near 0.05, a character is about 1.8 m). Walls in Firelink, the Asylum and the
  Burg are 0.3–1 m of stone, doorways are about 2 m wide and corridors 3–4 m. Planks, railings and chains are
  thinner than any affordable voxel. Conservative voxelization (§3) still marks them, at the price of
  thickening.
- **RC intervals set the range.** At the typical adaptive c0 size (24–60 px at 1440p, view depth 5–20 m), the c0
  cell is 1/16–1/2 m. Interval ends are `1.596 · c0 · 4^n`: for c0 = 0.25 m they are 0.4, 1.6, 6.4 and 25.6 m,
  and the contract `tMax` is 51 m.
  - The screen tracer handles interval 0, where the voxel grid is too coarse anyway.
  - L0 resolves interval 1 with 6+ voxels.
  - L3 (±128 m) covers the whole `tMax` of every record closer than about 40 m.
  - With 0.125 m, four levels would reach only ±64 m. A fifth level would cost another 16 MiB of radiance.
- `VoxelSize` (power-of-two multiple of 1/64 m, so 0.125 / 0.25 / 0.5) and `Levels` (3–4) are ini keys. The
  contract fixes the resolution at 128.

### Addressing

- **Absolute voxel coordinates.** Level L voxel `a = floor(abs / v_L)`, with `v_L = v0 · 2^L`. Origins are absolute
  voxel coordinates of the window's minimum corner, snapped to multiples of 8 voxels:
  `origin_L = floor(camVoxel_L / 8) * 8 - 64`. The camera then stays within [64, 72) voxels of the corner.
- **Toroidal wrap.** `texel = a & 127`, so a grid move never copies data.
- **Camera-relative maths.** Shaders compute `local = (rel - RcVoxOriginRel[L].xyz) / v_L`. The CPU computes
  `RcVoxOriginRel = origin · v_L - camAbs` in double, so no absolute float position is ever formed (contract §1).
  The voxelizer GS has no camera of its own and uses an equivalent integer split (§3).
- **Validity.** A voxel is inside level L iff `0 <= a - origin_L < 128`. Everything outside reads as empty.

### Formats (D3D11 FL 11.0: no typed UAV loads except R32 single-channel, so all raw buffers)

| Buffer | Layout | Size (4 levels) | Slot |
|---|---|---|---|
| `RcVoxOcc` | Per level 65536 uint words. Word = one 4×4×2 brick of 32 voxels. Word index `L·65536 + ((tz>>1)·32 + (ty>>2))·32 + (tx>>2)`, bit `((tz&1)·4 + (ty&3))·4 + (tx&3)` | 1 MiB | t8 |
| `RcVoxRad` | Per level 128³ uint2, voxel index `L·128³ + (tz·128 + ty)·128 + tx`. `.x` = RGB R11G11B10 (`rcPackR11G11B10`, scene-colour units), `.y` = aux (below) | 64 MiB | t9 |
| `RcLightList` | Header uint4 (count, flags, 0, 0), then ≤ 64 entries of 48 B: game light rows 0–1 (`pos.xyz + atten w`, `rgb + radius`), row 2 = (slot, tag channel, 0, 0) | 3 KiB | t14 |
| `RcHiZ` | `Texture2D<float>` R32_FLOAT, full mip chain, min depth, characters = 1 | 19.7 MiB at 1440p | t12 |
| `RcLitShadow` | `Texture2D` RGBA8_UNORM, half resolution, channel c = visibility of the light tagged c | 3.5 MiB | (composite) |

`aux` bits:

| Bits | Meaning |
|---|---|
| 0–11 | Octahedral normal, 6+6 bits |
| 12–15 | Injection confidence 0–15. 0 = never seen on screen, so the radiance is invalid |
| 16–23 | Sun visibility × 255 |
| 24 | Sun visibility valid |
| 25 | Normal is from the occupancy gradient (not seen) |
| 26–31 | Reserved |

Total memory is about 88 MiB at 1440p (64 MiB of radiance, 20 MiB Hi-Z, 1 MiB occupancy, 3.5 MiB optional
lit-shadow texture), on top of the probe core's ~170 MiB. `Levels=3` saves 16 MiB. The largest single resource is
64 MiB, under the 128 MiB guarantee.

### Scroll

- Every frame the CPU computes the new origins.
- `CSVoxelClear` runs one thread per brick and level. It reconstructs the brick's absolute coordinate under the
  new origin, then zeroes its occupancy word and its 32 radiance texels when that coordinate was outside the old
  window. Snapping in 8-voxel steps keeps slabs brick-aligned (bricks are 4×4×2).
- **Occupancy is additive over time.** Caster draws are culled to the sun cascades' light frusta, so a slab that
  scrolls in beside or behind the camera may get no casters for a while. It fills when the camera, or the shadow
  frusta, next cover it. There is no "slab complete" state.
- **Ordering with the voxelizer.** The GS reads the origins from b2 = `RcVoxel`, which is updated on the
  immediate context. A deferred command list executed later sees the origins current at execution time. Clears
  and replays therefore always agree, even when a list was recorded before the origin moved.

### Ghosts, doors, characters: carving

Persistent occupancy never forgets on its own. `CSVoxelUpdate` therefore carves.

- **The test.** A voxel is cleared when all 8 of its corners project on screen in front of the depth buffer by
  more than `CarveMargin` (max(0.05 m, 2 % of view depth)). That proves the camera sees past the whole voxel.
  - A voxel that contains any surface has corners on both sides of it, or on it within the margin, so it survives.
    This also holds at grazing angles.
- **What it fixes.** Characters voxelized from their shadow casters disappear once they move and the camera
  sees where they were. Opened doors and destroyed walls are fixed the same way.
- **Raw depth, not the Hi-Z.** It uses raw depth (characters occlude), so a wall behind a character is never carved.
- **Foliage.** Gaps between leaves carve alpha-tested canopies over time, which is the desired direction.

**Dynamic characters.** The injection skips character pixels (t2.x < 1). Caster draws can't be classified
offline, so the replay logs a one-time histogram of draw signatures (VS pointer, VB stride, VS cbuffer sizes,
whether a PS is bound). Two ini filters are available: `AlphaCasters` and `SkipVsCbSlot`/`SkipVsCbMinBytes`.
Until a filter is confirmed in game, characters show up in the grid while they stand somewhere, and carving
removes them afterwards. Rays from the screen tracer pass through characters as SSSR's do. Only the voxel
continuation can hit a character's voxels.

## 3. Voxelization by caster replay

**The hook.** `pshadow::SetCasterCallback`: an additive hook in `point_shadow.cpp`, called for every draw while a
sun shadow map is the bound DSV, before pshadow's own `g_ready` check.

**The callback.** It runs on the recording thread and touches only atomics, immutable pointers and the context it
is given.

1. **Filter.** Cascade c (from the viewport quadrant) is replayed when `CascadeMask` has bit c and
   `c % ReplaySpread == frame % ReplaySpread`. Within it, a draw is replayed when
   `(its index among this context's draws of cascade c this frame + frame / ReplaySpread) % ReplayStride == 0`.
   The default (spread 1, stride 32) replays every caster draw about once per 32 frames, about 100 draws per frame
   in the Undead Burg instead of one whole cascade (400-1100). Occupancy is persistent, so re-replaying a static
   caster only re-sets its bits. The cost is fill lag: a newly seen caster takes up to about 0.5 s to enter the
   grid. The four keys are re-read about every 120 frames (`replay (live): ...` in the log). Then apply the
   alpha / VS-cbuffer filters (ini).
   - **2026-11-21 finding.** The old default (spread 4, stride 1) was the Undead Burg slowdown. With `Replay=0` the
     slow camera direction held 60 fps; the replay has no GPU timer, and neither F9 nor Home stops it.
   - The PS reads the occupancy word before its `InterlockedOr` and skips the atomic when the bit is already set.
2. **Per-context camera cbuffer.** On the first caster draw of a frame on this context, `UpdateSubresource` a
   32-byte cbuffer (b0, `RcCasterCamera`): `int4 camCell0` (w = 1 for a thin caster), `float4 camFrac0`. Two
   buffers per context (normal and thin). These are the camera in level-0 voxel units, an
   integer part plus a fraction, computed in double. The buffer is under 80 bytes on purpose: core.cpp's jitter
   matcher only inspects constant buffers of 80 bytes or more.
3. **Replay.** Save OM/RS/GS/PS state.
   - Bind: no RTV/DSV and our occupancy UAV at u0 (`OMSetRenderTargetsAndUnorderedAccessViews(0, …, 0, 1)`), a
     128×128 viewport, the no-cull / no-depth-clip rasterizer (conservative when available), our GS (b0 = camera,
     b1 = the game's VS cb0, b2 = `RcVoxel`) and our PS (b2 = `RcVoxel`).
   - Draw through the thunk.
   - Unbind the UAV, then restore targets before viewports (shadow_scale rescales viewports on DSV binds,
     same order as pshadow).

**GS** (`rc_voxel.hlsl` `GSVoxelize`):

- **World position.** `inverse(gVC_WorldViewClipMtx) · SV_Position` gives the camera-relative world position (the
  pshadow-verified recovery).
- **To level-0 voxel units.** `u0 = rel / v0 + camFrac0`. Level L local coordinates are
  `(u0 + float3(camCell0 - (origin_L << L))) / 2^L`. The integer difference is small, so the conversion is exact.
- **Dominant axis.** One projection axis per triangle, from its normal.
- **Per level** (up to 4 primitives, `maxvertexcount 16`):
  - Cull by AABB against [0, 128)³.
  - Project to the 2D plane, one pixel per voxel.
  - Conservative raster (FL 11.3+ cap) or a thin caster: emit the triangle as is.
  - 11_0 fallback: emit the triangle's 2D AABB (+0.5 px) as a quad, plus the three edge lines (outward unit normal,
    offset) as `nointerpolation`; the PS keeps a pixel unless its square lies entirely outside an edge
    (centre distance > 0.5 · (|n.x| + |n.y|)). This is exact square-vs-triangle coverage. (The earlier vertex-miter
    dilation could not widen slivers at their acute tips.)
  - Extrapolate the third coordinate from the triangle's plane.
  - Pass the triangle's 2D AABB (+0.5 px) and depth range as `nointerpolation`.

**PS** (`PSVoxelize`):

- Derivatives first, before any exit: `ddx`/`ddy` after a quad partner returned are undefined (FXC places the
  coarse derivatives after the `ret`). Pixels outside the AABB or the edges run an empty loop instead of returning.
- The voxel column is `floor(SV_Position.xy)`. The depth span is `c ± 0.5 · (|ddx c| + |ddy c|)` (the plane's
  depth range over the pixel square; `max` missed walls tilted on both axes), clamped to the triangle's depth range
  and to at most 4 voxels.
- Verified by `rc_harness` `tracer-voxelize`: 1 cm walls (axis, 30°, (1,1,1)) and a sliver, strict coverage with
  0 misses and 0 leaks under conservative raster (NVIDIA / WARP 12_1) and the 11_0 fallback.
- `InterlockedOr` the bits into `RcVoxOcc` after the window validity check.

**Known approximations:**

- **Alpha-tested casters (`*_DepAlp`).** Their own PS is replaced, so they are solid. `AlphaCasters=0` skips
  draws that have a game PS bound, assuming opaque `_Dep` draws bind none. That assumption is unverified, and
  the histogram will show it.
- **Camera lag.** The per-context camera is the latest TAA camera, the same source pshadow uses. If deferred
  lists record before that frame's TAA, it lags one frame, and walls smear by one frame of motion (about 0.1 m
  while running, under half a voxel). `CasterCameraLead` (frames, default 0) extrapolates by camera velocity, if
  the debug slice shows doubling while moving.

## 4. Voxel radiance

**Injection** (`CSVoxelInject`). One thread per pixel of the stride-2 grid, with a 2×2 phase that rotates per frame.

- **Which levels.** Level L takes 1 in 4^L of those threads (rotating), so all levels see roughly the same
  number of samples per voxel.
- **Skipped pixels.** Sky, depth ≥ 1, view depth > `MaxDistance` (`RcParams.x`) and character pixels.
- **Position.** `p = rel − N · 0.25 · v_L`, where N is the G-buffer normal or else a depth-derived normal.
  `p` lands inside the surface's voxel.
- **Occupancy.** `InterlockedOr` sets the bit. On-screen geometry is in the grid even when no caster covers it.
- **Radiance.** A non-atomic read-modify-write of `uint2`. The last writer wins inside a frame, which is fine
  because the writers are neighbouring pixels of the same voxel. The update is
  `rgb = lerp(old, sceneColour, max(1 / (conf + 1), InjectAlpha))`, the normal is blended the same way, and
  `conf = min(conf + 1, 15)`.
- **Units.** Radiance stays in scene-colour units (linear HDR R11G11B10, as the game lit it). It already contains
  the game's direct light, its sun shadow, its point lights and its ambient. A seen voxel is therefore
  `RC_RADIANCE_LIT`, and no direct light is added to it.

**Unseen voxels** (`conf == 0`) can't use cached radiance, so the hit shades them analytically, in the game's own
model:

- **Gamma space.** The lit shaders shade in gamma space and output `pow(x, 2.2) · exposure`
  (sssr-findings). A torch's colour (3.0, 1.96, 0.93) only makes sense in that space. The analytic hit is
  therefore `g = albedo · (sun · ndl · sunVis + Σ light · atten · ndl · vis + ambient)`, then
  `scene = pow(g, 2.2) · exposure`.
  - The result is reported as `radiance = pow(albedo · ambient, 2.2) · exposure` and `direct` = the remainder,
    with flag `RC_RADIANCE_DIRECT`. Deposit adds the two back up (contract §9).
- **Albedo.** No albedo exists off screen, and DSR has no albedo target. `UnseenAlbedo` is a constant grey,
  default 0.35 in gamma space.
  - An albedo-ish ratio, lit colour ÷ estimated incident light, needs the incident light, and the game doesn't
    expose it. Patching the lit shaders to write albedo into a spare MRT channel would provide it. That is a
    candidate for the composite engineer (integration doc).
- **Normal.** The stored octahedral normal if the voxel was ever seen. Otherwise the occupancy gradient (central
  differences of the 6 neighbours, pointing to empty space), computed by `CSVoxelUpdate`. Otherwise `-dir`.
- **Back faces.** If a seen voxel's normal faces away from the ray (`dot(n, -dir) < -0.3`), the ray hit the back
  of a thin wall. Its cached radiance belongs to the other side, so the hit is shaded analytically with `-n`.
- **Exposure.** `cb0[88].x` of the lit PS, sampled once per `SampleEvery` frames from a lit draw's CPU cbuffer
  copy (core's `ConstantSnapshot`). Auto-exposure (t6) is not applied. If the sample fails, `Exposure` comes
  from the ini.

## 5. Screen tracer (`rcScreenMarch`)

A FidelityFX-style hierarchical traversal in (uv, device depth) space. Device depth is linear along a screen-space
segment, so the min-Hi-Z skip logic of `ffx_sssr_intersect` applies unchanged. The depth is non-inverted.

**Segment setup.**

- `S0 = proj(o + dir · tMin)`.
- `tEnd = min(tMax, tNear)`, where `tNear` is where the ray would cross 1.5× the near plane.
- `S1 = proj(o + dir · tEnd)`. Then clip `[S0, S1]` to the screen rectangle, giving `uLimit ≤ 1`.
- `tMin = max(2 · pixelWorld(z0), 0.02 m)`.

**Traversal.**

- Start at mip 0, then advance to the next pixel boundary.
- Each iteration loads the min depth of the current cell. It either advances to the cell boundary (tile
  skipped, mip + 1) or to the depth plane (mip − 1).
- At most `HiZIterations` (default 64) iterations.

**Result.**

- **Mip drops below 0.** The ray is at or behind the depth surface of a mip-0 pixel. Compare view depths:
  `0 ≤ zRay − zSurf ≤ thickness`, with `thickness = ThicknessMin + ThicknessScale · zSurf` (defaults 0.15 m and
  0.03; no extra one-pixel step term).
  - Inside the thickness: **HIT_SCREEN** at the reconstructed world t. Radiance = t3 at that pixel,
    `RC_RADIANCE_LIT`.
  - Otherwise: **behind the depth layer**. Hand off to the voxels from `t − backoff`.
- **The parameter reaches `uLimit`.**
  - At `uLimit == 1` with `tEnd == tMax`: the ray stayed in front of the depth buffer all the way, so the result is
    a **MISS**: `rcTraceRay` returns the sky radiance **without** a voxel check, unless `VerifyScreenMiss=1`
    (`RcTrFlagVerifyMiss`), which re-marches the whole segment in the voxels. Consequence: geometry hidden only
    behind characters (written as far) or off-screen inside the segment is not seen on an on-screen MISS by
    default.
  - Otherwise it left the screen, crossed the near plane, or ran out of iterations: hand off to the voxels at
    that t.
- **Characters** are far in the Hi-Z, so rays pass through them. Their pixels never return a screen hit.

## 6. Voxel continuation (`rcVoxelMarch`)

**Level selection.** `L = max(level whose window contains p, ceil(log2(t · ConeRatio / v0)))`, clamped to
[0, Levels − 1]. `ConeRatio` is 0.08 by default, so a voxel is at least 8 % of the distance travelled:
L0 out to about 3 m, L1 to 6 m, L2 to 12 m, L3 beyond. That roughly matches the angular resolution of the
cascade whose interval the ray is in.

**Traversal.**

- An Amanatides–Woo DDA in level-L voxels.
- An empty brick word means the ray jumps to the brick's exit plane (empty-space skip).
- A level change re-initialises the DDA at the current t.
- A ray that leaves the window of level L moves up a level. Leaving the top level ends the march.

**Start.**

- Handoff from the screen: `tStart = max(tExit − backoff, tMin)`, with `backoff = thickness + v0`. This re-checks
  what the screen trace couldn't resolve, for example behind a character.
- Plus the self-skip: a hit before `SelfSkip · v_L` (default 1.5 voxels) from the origin is ignored. The origin's
  own surface is always in the grid.

**Result.**

- Occupied voxel: **HIT_VOXEL** at the voxel entry t. Radiance from §4.
- `t ≥ tMax`: **MISS**.
- Left the top level before `tMax`: **MISS**, with `t = tMax` and the sky term. With `OutsideIsExit=1` it returns
  **EXIT** at that t instead. The default is MISS, because beyond ±128 m DSR is sky or far terrain, and the
  contract's MISS passes through every cascade.

**Steps.** At most `VoxelSteps` (default 96, empty-brick jumps included). Running out counts as EXIT at the
current t, which is honest: unknown beyond.

The sky term is `RcTrSky` (ini `SkyColor`, default 0). The contract deposits it into the last cascade on MISS.
DSR's sky is a mesh with depth < 1 beyond `MaxDistance`. Screen hits on it beyond `MaxDistance` count as MISS,
and their colour is not used.

## 7. Light visibility

`rcLightVisibility(posRel, dirToLight, dist)` is a voxel shadow ray: the same DDA as §6, in occupancy-only mode.

- It starts `SelfSkip` voxels off the surface along the normal and the light direction, and ends half a voxel
  short of the light.
- The cone rule makes it softer and cheaper with distance.
- It returns 0 or 1. That is binary per sample, but the cone level gives coarse penumbrae.

Point lights:

- **The list.** `CSLightList` reads the game's t16 `numLightsBuffer` (3072 clusters: count A bits 0–5, count B
  bits 6–11, offset bits 12+) and t17 `lightIDBuffer` (index A bits 0–8, B bits 9–17).
  - It marks referenced slots in a 512-bit groupshared mask, then copies their t18 rows into `RcLightList`.
  - Unreferenced slots hold garbage (recon), so this is the only safe way to know which lights are real.
- **The views.** They are the game's own SRVs, grabbed from a lit draw (any draw with PS t18 bound) by the draw
  observer.

Sun:

- **Direction.** `L = -gFC_ShadowLightDir`, which is `cb0[73].xyz` of the lit PS, sign −1 as in
  `lighting_patch.py --sun-sign`. It is sampled with the exposure (§4). Until it has been sampled, `RcSunDir.w = 0`
  and no sun is used.
- **Colour.** Unknown. `gFC_LsSunColor` (`cb0[19]`) belongs to the fog group (ggx-lighting-findings), so the
  colour comes from `SunColor` (default 1, 1, 1) × `SunIntensity` (default 1.0) in gamma-space light units.
  The live value of `cb0[19]` is logged for comparison.
- **Visibility.** The voxel shadow ray, cached per voxel by `CSVoxelUpdate`, refreshed every `UpdateFrames`
  frames.
  - The game's shadow map is not used: its cascades cover only the view frustum, which is exactly where screen
    hits already carry the game's shadowing. The caster VP is perspective (pshadow test 2), and the receiver
    matrix `ShadowMapMtx` sits in the main-pass VS cbuffer with an unknown atlas layout.
  - Slot t13 stays reserved. A later shadow-map path can bind there.

Uses:

- **(a) At voxel hits** (unseen radiance only, §4): the sun with its cached visibility, plus up to
  `MaxLightsPerHit` (default 4) lights in range, each with a live visibility ray.
- **(b) Lit-shader soft shadows** (`CSLitShadow`, `LitShadows=1`, default off). Per half-resolution pixel, it
  computes the visibility of the up to 4 tagged lights, written to RGBA8, one channel per light.
  - The CPU tags lights in the t18 Unmap (bytes 40–47: channel, magic `'RCLV'`). It matches the previous frames'
    referenced lights by absolute position and keeps channels by hysteresis. Slots are not stable, positions are.
  - This could replace the paused cube-shadow prototype. The lit-shader side is in
    `docs/rc-tracer-integration.md`.
  - With `dsr_pointshadow.ini` `Enabled=1` (2026-11-22) the tags feed the 4 cube shadows instead (`point_shadow.cpp`, bundle `--point-shadow`): tagging and the referenced readback run even with `LitShadows=0`, and the voxel mask pass is skipped.

## 8. Deposit (`CSDeposit`)

Exactly contract §10:

- One thread per 2×2 record block, record `phase = frame % 4`.
- Early outs on `RcNoProbe` / `RcPending`, a free key and a level mismatch.
- Position from the record source pixel, the normal from the G-buffer (w ≤ 1.5) or depth.
- Hashed hemisphere direction, origin offset `N · (2 · pixelWorld + 0.002 · z)`, `t0 = 1.596 · c0Cell`,
  `tMax = min(2 · t0 · 64, MaxDistance)`.
- Then `rcTraceRay`.
- `L = min(radiance + direct, 64)`.
- `HIT_*`: pass-through below k, radiance at k.
- `MISS`: pass-through everywhere, plus sky in cascade 3 if non-zero.
- `EXIT`: pass-through while `rcIntervalEnd(n) <= t`.
- Counters 18–23.

## 9. Cost (estimates, RTX 4060 Ti, 1440p, not measured)

| Pass | Work | Estimate |
|---|---|---|
| Replay (GPU) | was 400-1100 caster draws/frame (spread 4) through GS (inverse VP, 4 levels) + PS atomics into 128^2; now about 1/32 of the caster draws per frame | estimated 0.2-0.5 ms, WRONG: in the Undead Burg it dropped the game far below 60 fps (2026-11-21, `Replay=0` test). Not timed |
| Replay (CPU) | about 10 state calls per replay on the recording threads | 1–2 ms spread over 4 threads |
| `CSVoxelClear` | 262k brick threads (4 levels), almost all early-out | 0.02 ms |
| `CSVoxelInject` | 921k + 230k + 58k + 14k threads, 1 atomic + 8 B RMW each | 0.15–0.3 ms |
| `CSVoxelUpdate` | 1/32 of the bricks (8192 words), carve + gradient + sun ray for set bits. Work-balanced since 2026-11-21: each 64-lane group flattens its 64 words into a list of occupied voxels (groupshared prefix sum) and the lanes stride over it; `CSVoxelUpdateSerial` (one thread per word) is the reference of the harness `voxel-update` suite (bit-identical with carve off; 0.45 -> 0.175 ms on a 4060 Ti, synthetic scene; 0.48 ms measured in game before) | 0.05–0.15 ms |
| Hi-Z | 12 mips | 0.1 ms |
| `CSLightList` | 1 group | < 0.01 ms |
| `CSDeposit` | 230k rays: ≤ 64 Hi-Z iterations, about 40 % continue ≤ 96 voxel steps, unseen hits add ≤ 4 shadow rays, ≤ 4 cascade atomics | 0.7–1.1 ms |
| `CSLitShadow` | 921k half-res pixels × ≤ 4 lights × ≤ 48 steps, mostly out of range | 0.3–1.0 ms (opt-in) |
| **Total** | without lit shadows | **about 1.3–2.2 ms GPU** |

GPU timestamps for every pass are logged every `LogInterval` frames as `[rc] [rctrace] …`, through
`rc::LogLine`. Replay counts per cascade and accepted draws are in the same line.

## 10. Ini: `dsr_rc_trace.ini`, section `[RCTrace]`

The file is read once, on the first trace-hook call, from `pass.root`. Everything defaults so that the tracer runs
as soon as RC runs. `Enabled=0` turns the whole tracer off, and with it deposit, so RC gets no light.

| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 1 | Master switch (the trace hook returns at once) |
| `Voxels` | 1 | 0 = screen tracer only: no voxelizer, injection or continuation |
| `Levels` / `VoxelSize` | 4 / 0.25 | Clipmap shape (resources are recreated when changed) |
| `Replay` / `ReplaySpread` / `ReplayStride` / `CascadeMask` | 1 / 1 / 32 / 15 | Caster voxelization (live, about every 120 frames): cascades spread over frames, then 1 of every `ReplayStride` draws (section 3) |
| `ReplayMaxPerFrame` | 0 | Live. 0 = off. Otherwise an upper bound for replays per frame: the stride in use becomes ceil(eligible caster draws last frame / this), never below `ReplayStride`, with hysteresis and in steps of 8 (`include/rc_replay_budget.h`, tested in `burg40_test`). Every draw is still replayed once per stride frames; occupancy persists, so only the fill of newly scrolled-in bricks slows down. 2026-11-22: a 9.8k-draw Undead Burg view replays about 306 draws per frame at stride 32; 128 makes that stride 80. The `[rctrace] replay` line prints the stride in use |
| `AlphaCasters` | 0 | Caster draws with a game PS bound (alpha-tested foliage, grass, fences): 0 skip, 1 thin (centre-sampled raster, no GS dilation: blades thinner than a voxel rarely mark one), 2 solid (pre-review behaviour: every blade marks full 0.25 m voxels) |
| `SkipSkinned` | 1 | Skip casters whose input layout has `BLENDWEIGHT` (characters). Needs the CreateInputLayout hook (installed through `pshadow::SetDeviceCallback` at device creation); the log reports `input layouts N skinned of M` |
| `SkipVsCbSlot` / `SkipVsCbMinBytes` | -1 / 0 | Skip caster draws whose VS cbuffer at the slot is at least this big (skinning palettes) |
| `CasterCameraLead` | 0 | Frames of camera-velocity extrapolation for the replay camera |
| `Inject` / `InjectAlpha` | 1 / 0.1 | Screen injection, minimum blend weight |
| `InjectOccupancy` / `InjectOccupancyMinDistance` | 1 / 40 | Injection also marks occupancy, only for samples beyond this view distance (m). Nearer geometry comes from replay only, so visible grass and foliage no longer become blocks |
| `UpdateFrames` / `Carve` / `CarveMargin` | 32 / 1 / 0.05 | Amortised voxel update period, carving, carve margin (m) |
| `ResetDistance` | 50 | Camera jump (m) that clears the grid |
| `HiZIterations` / `ThicknessMin` / `ThicknessScale` | 64 / 0.15 / 0.03 | Screen march |
| `VoxelSteps` / `ConeRatio` / `SelfSkip` / `OutsideIsExit` | 96 / 0.08 / 1.5 / 0 | Voxel march. SelfSkip is in voxels of the level the origin lies in |
| `NormalOffset` | 1.5 | Voxel-ray and shadow-ray start offset along the surface normal, in start-level voxels |
| `ShadowCone` / `LightClearRadius` | 0.02 / 0.75 | Visibility rays: cone ratio (sharper than ConeRatio; coarse levels over-occlude), metres around a point light not tested (the light sits inside its fixture's voxels) |
| `ShadowSteps` / `MaxLightsPerHit` | 48 / 4 | Visibility rays at unseen voxel hits in deposit (an exhausted ray counts as lit) |
| `SunCacheSteps` / `SunCacheCone` | 48 / 0.06 | CSVoxelUpdate sun-visibility cache (low frequency, coarser cone) |
| `LeadSkip` | 2 | Voxels of an occupied run a march *starts in* that are ignored (start embedded in a dilated surface slab). Visibility rays always; trace rays only after a screen MISS |
| `DepositUpper` / `LodOverlap` | 1 / 1 | Deposit each ray into both LOD chains (lower and lower + 1, recordProbes +0/+4), weighted 1 - wUpper / wUpper like the merge gather, in 1/16-ray count units; a chain whose weight rounds to 0 is skipped. `LodOverlap` must equal `[RCMerge] LodOverlap`. If the upper probe is missing, the whole ray goes to the lower chain |
| `TraceStats` | 0 | Needs `[RC] Diagnostics=1` in `dsr_rc.ini` (also gates the tracer GPU timers and periodic `[rctrace]` lines). Deposit diagnostics (u5, `[rctrace] voxel hits/frame` and `near voxel hits` lines): 0 off, N = every Nth frame |
| `Sun` / `SunColor` / `SunIntensity` | 1 / 1,1,1 / 1 | Sun at unseen voxel hits |
| `PointLights` | 1 | Point lights at unseen voxel hits |
| `UnseenAlbedo` / `Ambient` / `Exposure` / `Gamma` | 0.35 / 0.05 / 1 / 2.2 | Analytic shading of unseen voxels (exposure is replaced by the sampled cb0[88].x) |
| `SkyColor` | 0,0,0 | MISS radiance (scene-colour units) |
| `LitShadows` / `LitShadowSteps` | 0 / 96 | Part (b) tagging + visibility texture; also the step budget of debug views 5/6 |
| `Debug` / `DebugKey` / `DebugLevel` | 0 / 0x21 (Page Up; F1-F11 are taken by core/SSSR/pshadow, Insert/Home by the probe core, Page Down is reserved for merge) / 0 | Debug view, cycle key, slice level |
| `SampleEvery` / `LogInterval` | 60 / 240 | Lit-constant sampling, log period |

Debug views (`Debug`, DebugKey cycles):

| View | Shows |
|---|---|
| 1 | Voxel raymarch from the camera. Seen voxels: their injected radiance (scene colour). Unseen voxels: grey normal shading tinted by level (level 0 pink, 1 green-ish, 2+ blue-ish). Black: no voxel along the ray |
| 2 | Occupancy slice at camera height (level `DebugLevel`), top-down in the lower-left 512² corner: dark blue empty, grey occupied-unseen, colour occupied-seen, red the camera |
| 3 | Trace kind per pixel: green screen hit, orange voxel hit, blue exit, black miss. Brightness = 1 - log(1 + t) / log(51): bright = short t. Expected after the self-hit fix: mostly green near geometry, orange darkens (longer t) |
| 4 | Trace radiance per pixel (radiance + direct of unseen hits) |
| 5 | Point-light visibility at the pixel's surface, weighted over all lights in range: white lit, red shadowed, pink partly; dark blue = lights in range but the surface faces away from all of them; black = no light in range. Brightness scales with the summed light weight |
| 6 | Sun visibility at the pixel's surface: warm white lit (brightness = N·L), neutral dark grey shadowed, dark blue facing away from the sun (N·L <= 0), purple no sun direction. After tone mapping a shadowed pixel shows as mid grey (about 114/255 in the 2026-11-19 capture) |
| 7 | Voxel raymarch coloured by the cached sun visibility: dark blue shadowed, warm yellow lit, grey not computed yet |

### Review 2026-11-19 (first in-game capture at Firelink) and fixes

- **Player voxelized.** Characters cast into the sun shadow pass, so replay turned the player into a column. The
  signature histogram could not separate them (all 22 caster kinds have VS cbuffers 2288/0/48/0). Fix: a
  CreateInputLayout hook records layouts with `BLENDWEIGHT` (the FRPG skinned vertex format, `WITH_Skin` in
  FRPG_Common_VTX_IN.fxh); caster draws with such a layout are skipped (`SkipSkinned=1`). Injection already skipped
  motion-masked pixels, and the Hi-Z already lets rays pass through characters.
- **Foliage and grass as blocks.** Alpha-tested casters were replayed as solid, and visible grass was injected as
  occupancy. Fix: `AlphaCasters=0` by default (1 = thin centre-sampled mode), injection marks occupancy only beyond
  40 m. Cost: foliage and fences no longer occlude rays or the sun in the near field (light leaks through bushes and
  tree canopies); their screen-space hits are unaffected. Sampling the game PS's alpha texture in the voxelizer was
  not done: the DepAlp VS output layout (where its UV is) is unverified offline.
- **Point-light visibility red everywhere.** The bonfire light sits inside the bonfire's voxels, and the shadow ray
  started only one level-0 voxel off the ground slab. Fix: the last `LightClearRadius` metres before a point light
  are not tested, and shadow rays start `NormalOffset` + `SelfSkip` voxels of the start level off the surface.
- **Self-hits (view 3 bright orange, 65% voxel hits).** Voxel continuation started at the screen-ray origin with a
  level-0 self skip even when the origin was in a coarser level, so grazing rays hit their own surface slab. Fix:
  `rcTraceRayN(origin, n, dir, tMax)` (contract `rcTraceRay` forwards with n = 0) offsets by NormalOffset and skips
  SelfSkip voxels of the start level. The deposit now logs a voxel-hit t histogram, per-level counts, mean t and the
  share of hits within two start voxels (`[rctrace] voxel hits/frame ...`).
- **Sun.** `shadowLightDir` (0.372, -0.866, -0.335) is the direction light travels; the tracer uses its negation,
  which points up. View 6 confirms the sign: upward ground is not blue (N·L > 0), while grass blades and the
  sun-averted wall faces are. The ground was mid grey, which is the *shadowed* branch: the sun was occluded nearly
  everywhere by the foliage blocks, the surface's own slab and coarse-level (2 m) voxels from the 0.08 cone. Fixed
  by the items above plus `ShadowCone=0.02`.

### Review round 2 (DLL at cd6477d)

- **Near voxel hits (15% within 2 start voxels, 13% in the 0.25-0.5 m bin).** With SelfSkip 1.5 and NormalOffset 1.5
  the march starts at least 1.5 start-level voxels above the origin's tangent plane, so a hit at the very first
  step means the start voxel itself is occupied. A real occluder that close would normally be on screen and found
  by the screen march (these rays come after a screen MISS/HANDOFF). The likely sources are origins embedded in a
  dilated surface slab: grass-blade and character pixels a few decimetres above the ground (the ground's voxels
  reach up to 2 voxels above the surface after conservative raster + depth-span marking), and wall-floor junctions.
  Fix: `LeadSkip=2`, which ignores up to 2 voxels of an occupied run the march starts in (only after a screen MISS
  for trace rays; always for visibility rays). The `near voxel hits` log line (with `TraceStats=N`) splits the
  remaining near hits by screen result, floor-like origin, leading-run, character origin and start level. The
  level-3 share (44%) is long-range (t > 16 m bins), not near hits.
- **Cost (1.12 -> 1.8 ms).** Deposit doubled mainly from the u5 diagnostics (four global atomics on the same few
  words for ~130k voxel hits per frame); they are now off by default (`TraceStats`) and reduced per group in
  groupshared memory when on. Update doubled from ShadowSteps 96 + the 0.02 cone in the sun cache; the cache now has
  its own `SunCacheSteps=48` / `SunCacheCone=0.06`, and deposit hit shading is back to `ShadowSteps=48`. Debug views
  5/6 and the lit-shadow mask keep 96 (`LitShadowSteps`).
- **View 5 grass red.** Back-facing surfaces already got weight 0 (black), so red grass was occlusion, not N.L < 0:
  the same embedded-start problem (blade origins inside the ground's voxel slab), addressed by LeadSkip. Back-facing
  now has its own colour (dark blue) to tell it from "no light in range" (black).

### Review 2026-11-20: bonfire ghost trail and dimmed sun (Undead Burg; not re-tested in game)

**The tracer's lit-shadow mask was off in the captured session.** `dsr_dlaa.log` (sessions at 01:50 to 01:56,
`dsr_dlaa.dll` from 01:32) prints `[rctrace] configured: ... LitShadows 0 ...` on every configure line. The game folder
has no `dsr_rc_trace.ini`, so the defaults apply, and `[RCTrace] LitShadows` defaults to 0. `[RCMerge] LitShadows=1`
only lets the merge *bind* the mask. The tracer never tags a light and never builds the mask, so `LitShadowView()` is
null, t20 is unbound, cb12[0].z = 0 and the patched light loop runs vanilla. Point shadows were off too
(`[pshadow] Enabled 0`). Neither symptom in that capture can come from t20.
- To actually test the mask, put `[RCTrace]` / `LitShadows=1` in `dsr_rc_trace.ini`.
- Answers to the three questions:
  - (a) t20 only scales tagged *clustered point lights* (bytes 40/44 of t18). It is never applied to the sun term.
  - (b) The voxel sun visibility (sun cache) only shades voxel radiance, which reaches the image as traced bounce E.
    It never multiplies the game's direct sun.
  - (c) The mask is 1 outside the light's range, beyond `RcParams.x`, on sky and for untagged channels. A pixel
    beyond the clipmap starts no voxel march, so it reads as lit; a ray that *leaves* the clipmap counts as
    unoccluded. This is read from the code, not tested.

**Hardening anyway (`CSLitShadow`).** The mask is consumed one frame late at the same pixel, with no reprojection.
Characters are not voxelized, so a value computed on a character pixel describes the body, not the ground behind it.
When the player moves or the camera pans, the next frame's ground pixels there would read it. Character pixels
(object motion x < 1 under `RcFlagObjectMotion`) now write 1 in every channel, and t2 is bound for that pass. The new
harness suite `tracer-litshadow` checks this; it fails, as intended, on the old shader:
- ground under a voxel slab is shadowed;
- the character band is exactly 1;
- untagged channels are exactly 1;
- with the flag off the band is ordinary ground.

A known limit: the shadow ray starts `NormalOffset` (1.5) voxels of the origin's level off the surface, so an occluder
closer to a far surface than that (1.5 m at level 2, 3 m at level 3) is missed. The suite checks only level-0 origins.

**Where the trail and the dimming come from instead (other owners; see rc-merge-integration.md �6):**
- *Dimmed sun.* In both lit-shader families the env-diffuse term that the composite scales by V sits inside the group
  the game multiplies by the lightmap / cascade-shadow factor:
  - family A: `cb0[3] * cb0[79].x * t11`;
  - family B: `D` = SH volume t13 + `cb0[86]` � t11.

  On a sunlit surface that term is most of what reads as "sunlight", so `k = lerp(1, V, w)` dims sunlit ground by V.
  This is an inference from the disassembly; it is not measured. If it holds, the fix belongs in the composite,
  not the tracer.
- *Ghost trail.* The only tracer outputs that reach the lit shaders in that capture are the probe radiance and V,
  through the merge's E / V history (t25 / t26, one frame late, depth-matched reprojection). The tracer already lets
  rays pass through characters in the Hi-Z (`CharactersPass=1`), and characters are not voxelized (`SkipSkinned=1`).
  A screen ray that crosses a character's silhouette is not stopped there:
  - `CSHiZCopy` writes depth 1 on character pixels;
  - in `rcScreenMarch` that pixel is never "below the surface", so the march keeps going past the silhouette;
  - only if it ends on a character pixel at mip 0 does it hand off (`surface >= 1.0`). `rcTraceRayN` then continues
    in the voxels (characters are absent there).

  One view-dependent effect remains. Ground hidden behind the player is missing from the depth buffer, so a ray that
  should hit it is caught later, behind visible ground, and the voxel march starts from there (`tStart = tScreen -
  thickness - ...`). It then hits that ground's voxel instead of the hidden ground. Both are ground voxels with cached
  radiance, so this shifts the hit point but should not darken anything. It is not tested.

  The remaining character dependence is upstream of the tracer:
  - `[RC] SeedCharacters 1` seeds world-keyed probes on the player;
  - those probes live for `Lifetime 32` frames (about 0.5 s);
  - ground pixels next to the player gather from them.

## 11. Verification

**Offline** (harness, see the integration doc):

- `rc_voxel_common.hlsl`: packing, toroidal addressing, brick bits, and the DDA against a CPU DDA.
- `rcScreenMarch` on the analytic plane + box against `scene::raycast`.
- `rcVoxelMarch` on a voxelized box.
- `rcLightVisibility` against analytic occlusion.
- Deposit on synthetic rays.

**In game only:**

- The replay: callback count, GS world recovery for the voxelizer, state restore, camera lag.
- Caster classes.
- The `cb0[73]` / `cb0[88]` samples.
- The light SRV capture.
- Carving behaviour.
- Cost.

## 12. Risks

| Risk | Mitigation |
|---|---|
| Voxel memory (88 MiB plus RC's 170 MiB) | `Levels=3`, a `VoxelSize` change; radiance could go to 4 B/voxel without aux at the cost of normals and back-face checks |
| Replay cost (pshadow saw 2.3-3.5k draws) | 1 of 32 draws per frame (`ReplayStride=32`, 2026-11-21; one cascade per frame was still far too slow); `Replay=0` keeps screen + inject-only voxels |
| Thin walls | Conservative dilation + depth span thickens rather than drops them. Back-face radiance check; cone level growth over-occludes at grazing angles rather than leaking |
| Casters only near the view and sun frusta | Additive occupancy plus screen injection; carving keeps it honest |
| Sun shadow-matrix extraction | Not needed: direction from `cb0[73]`, visibility from voxels. A shadow-map path stays possible at t13 |
| Camera lag of the replay | `CasterCameraLead`, debug view 2 while running |
| Characters in casters | Carving plus ini filters after the histogram |
| `cb0[73]` sign or index wrong for some shader | Ini override `SunDir` (x, y, z, world, towards the sun) |

## Addendum: feature level 12_1 (core d4914b0)

When `ID3D11Device3` is present and `D3D11_FEATURE_D3D11_OPTIONS2.ConservativeRasterizationTier >= 1`, the voxelizer
uses a conservative rasterizer state and the GS emits plain triangles (`RcVoxSize.w = 1`). The AABB clip and
the depth-span rule are unchanged. Otherwise (`MaxFeatureLevel=0` / 11_0) the GS emits AABB quads with a PS edge
test (§3). Ini key
`Conservative=1` (0 forces the fallback).

Typed UAV loads (R11G11B10 / RGBA16F) are deliberately not used. The radiance store is one `uint2` per voxel (colour
plus aux bits: normal, confidence, sun cache) Inject does read-modify-write it (blend with the stored colour), but raw R32 loads/stores already allow that in place at
11_0, so a typed format would remove no packing and no ping-pong (and would split the aux bits into a second resource). The tracer binds at most 5 UAVs, so the 8-UAV limit of
11_0 does not apply.
