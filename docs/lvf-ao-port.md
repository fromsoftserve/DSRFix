# LVF-AO port to DSRFix (v1 / Option A)

> **2026-12-02: no RC split any more.** The split composite (near AO x Vfar' on history-matched pixels, one frame late)
> left rows of dark copies while panning fast (Anor Londo; GTAO `NearSplit=1` does it too). LVF-AO now never splits:
> CSLvfResolve folds the unshaped V_far into the raw AO (`LvfSplit.z`, raw at u1), so t8 / t28 carry V_near x V_far of
> this frame like GTAO / CORTAO, and RC keeps its own V. `LvfFeedsRC` is now just the far field on / off switch and
> `NearSplit` is ignored in this mode. Trade-off: characters and the player light get far-field darkening too. The
> Option A text below describes the old design (lvf_test G1-G6 still cover the split path; G7 covers the fold).

Source design: `D:\ER claude workspace\lvfao-lab\SPEC.md` (DX12 lab). This is a port of the method, not the code:
DSRFix is a D3D11 proxy (device runs FL 12_1, cs_5_0 / FXC only), it owns no scene geometry, and the game records on
deferred contexts. Branch `lvf-ao`. Do not edit `shaders/rc/ao.hlsl` (uncommitted user WIP); new code goes in new files.

## What v1 is
`[AO] Enabled=3` = "LVF-AO (layered visibility field)", a 4th AO method beside Vanilla / GTAO / CORTAO, using the
Option A strict ownership contract: `t8` and Family B `t28` always carry near-only `V_near`, while filtered `V_far`
feeds only RC's sky/hemisphere term `H` via `t27`.

```
V_near = screen-space horizon visibility ([0, t0))
V_far  = world-voxel visibility in the near field's visible cone ([t_split, R_far])
t8 / t28 = V_near only (R = near-only; G / B = RC c0-interval near AO when split is active)
RC ambient = albedo * (E + Vfar' * H), where Vfar' = filtered V_far (when LvfFeedsRC=1)
```

| LVF piece (lab) | DSRFix v1 (Option A) |
|---|---|
| Front depth + Hi-Z | GTAO's `CSAoDepth` pyramid (`g_depthCs`, `g_mips`), reused as is |
| Near field: 32-sector bitmask, cosine weights G(x), bent normal, t0 | `CSLvfNear`, full res. Heuristic thickness `ThicknessMin + ThicknessScale*z` (no back-face layer in v1) |
| Far field: SDF clipmap sphere tracing | `CSLvfFar`, half res: DDA through the RC tracer's binary occupancy clipmap `RcVoxOcc` (4 levels x 128^3, 0.25 m base, 4x4x2 bit bricks, toroidal) |
| Capsules, work graphs, async voxelizer | Dropped (no skeletons; plain Dispatch; RC's replay + carving keep the grid current) |
| Temporal + à-trous + upsample | `CSLvfFar` temporal accumulation (world reprojection with prev camera), then `CSLvfResolve` full-res bilateral upsample + 4x4 tent filter with depth rejection into the RC feed (`R16F`), while GTAO's blur writes near-only `V_near` to `t8` |
| Sky/bounce split, bent-normal spec occlusion | Handled cleanly via Option A (`V_far` goes only to RC `H`, never to `t8`/`t28` or RC `E`) |

## Option A strict ownership contract (no double counting, no direct-light darkening)
In DSRFix, `t8.R` is consumed by characters, RC record holes, the player-attached light (`[AO] PlayerLight=1`), and
Family B shaders (`t28`), while RC `E` (bounce) is already attenuated by occluders and RC `V` covers far occlusion.
Putting `V_near * V_far` into `t8.R` previously darkened direct-looking player light and Family B surfaces, and caused
double occlusion whenever `NearSplit=0` in `dsr_maps/` profiles.

Option A enforces strict range ownership:
- **`t8` and Family B `t28` are always near-only `V_near`.** `CSLvfResolve` never multiplies `V_far` into the `t8`
  output path. `t8.R` holds near-only `V_near` (and `t8.G` / `t8.B` hold RC's `[0, t0)` / `[0, 2*t0)` near AO when the
  split is active). Characters, record holes, the player light, and Family B therefore see only short-range contact AO.
- **Filtered `V_far` feeds only RC's `H` via `t27`.** `CSLvfResolve` writes the bilaterally upsampled and filtered
  `V_far` (`R16_FLOAT`, `1 = open`) to a dedicated full-res feed texture, exposed via `ao::LvfFarForRc(srv, w, h)` and
  bound at `CSPackFill` CS `t27` (`RcMpLvfFar = 64`). `rcPackPixel` writes `Vfar'` into History B.y so `V_far`
  multiplies **only** RC's unshadowed hemisphere/sky term `H` in `ambient = albedo * (E + Vfar' * H)`.
- **Composite-active gate & auto-split.** `rc_merge.cpp` gates `g_aoTick` on RC compositing actually being active
  (`g_set.blend > 0.0f && view != kViewCompositeOff && view != kViewTermShares`); otherwise `g_aoTick` is stored as 0.
  When `[AO] Enabled=3`, `[AO] LvfFeedsRC=1`, `LvfFarRadius > LvfNearRadius`, and `rc::AoSplitConstants` reports RC
  compositing active, the split **auto-engages** (`ao::SplitActive()` returns true) even if `[AO] NearSplit=0` in
  `dsr_rc.ini` or per-map `dsr_maps/` profiles.
- **When RC compositing is inactive or `LvfFeedsRC=0`:** there is no RC `H` to receive `V_far`, so the far field does
  not run and LVF-AO cleanly outputs pure `V_near` in `t8` / `t28` (no orphan `V_far` darkening).

## The camera problem & telemetry
AO runs at the game's SSAO dispatch on a deferred context, before this frame's TAA point. The only camera available
then is last frame's, and the far field needs this frame's world position per pixel (a 3 deg/frame turn at 20 m = 1 m
error). Use the mechanism RC already uses ([RCMerge] ExactEye, `docs/rc-merge.md` "Exact next-frame eye"):
- AO owns a DEFAULT-usage camera cbuffer (`LvfCamera`, b1) that is ONLY written on the immediate context.
- `core.cpp` `ExecuteCommandList` hook: where it already finds the next frame's TAA capture (`next->constantData`,
  eye at byte 1248, `clipToWorld` stored transposed at byte 928, see `BuildConstants`), also copy the 64-byte
  `clipToWorld` and call `ao::BeforeExecuteList(immediate, list, clipToWorld, eye, seq)` at each place
  `rc::BeforeExecuteList` is called.
- `core.cpp` `FinishCommandList` (and TAA split): calls `ao::OnFinishCommandList(deferred, list)` (mirroring
  `rc::OnFinishCommandList`), tagging deferred command lists that recorded LVF-AO dispatches so `BeforeExecuteList`
  can track whether camera updates landed on a list that actually executed LVF work (in-time / lagged / no-capture
  telemetry in the periodic log line).
- `ao::BeforeExecuteList`: when LVF is active and the capture is new (`seq` changed), shifts current -> previous,
  stores the new camera, and `UpdateSubresource`s `LvfCamera` together with the voxel clipmap state published by
  `rcv::CurrentClipmap` (valid while `BeginFrame` ran within the last 500 ms and voxels are enabled).
- Fallback when no capture is found: keep the last camera (lagged) and count it in the log line.
`LvfCamera` contents: `clipToWorld` (cur), `worldToClip` (prev), eye in each level's local voxel coords (computed in
double on the CPU: `eye / voxelSize - origin[l]`), `voxelSize`, `levels`, valid flags. The capture's `clipToWorld`
already gives eye-relative positions; no extra eye subtraction.

## Far field, exact far start & corner halo fix
- **Ray directions:** cosine-distributed inside the near field's visible cone around the bent normal,
  `sin^2(theta) = V_near * u` (lab v1.1). `LvfFarRays` rays/px (default 2) at half res, per-frame rotated.
- **Exact `lerp(t0, 2*t0, wUpper)` far start:** `rc::AoSplitConstants(wantedCellPerZ, &lodOverlap)` exposes both
  `wantedCellPerZ` and `[RCMerge] LodOverlap`. When the split is active for a pixel, `CSLvfFar` computes the exact
  blended RC c0 radius `t_split = lerp(t0, 2.0 * t0, wUpper)` (using `rcLodUpperWeight(wanted, lower, lodOverlap)`)
  and starts the far march at `min(t_split, LvfNearRadius)` (guarded by `SelfSkip * voxelSize`), matching `CSGather`'s
  actual LOD transition rather than the approximate `1.5 * t0` midpoint.
- **Start offset & corner halo fix:** the ray start point is offset along the normal using the voxel size of the
  finest clipmap level containing the point (avoiding distant floor darkening from level-0 units). At surface corners
  and depth discontinuities, normal-offset / start-skip handling and depth-aware filtering prevent far-field rays from
  self-intersecting adjacent corner walls or leaking halos across depth edges.
- **March:** Amanatides-Woo DDA per level; choose the finest level that contains the point and whose voxel size <=
  `max(v0, t * ConeRatio)`; step to coarser levels as `t` grows; stop at `R_far` (default 8 m, fading over the last
  quarter of `R_far`). Hit = occupied bit; rays starting below the surface or exiting the top level count as open.
- **No voxels (RC tracer disabled, `Voxels=0`, or not created yet):** `V_far = 1`, logged once.
- **Temporal & feed filter:** half-res `R16F` history (+depth) reprojected via `prevW2C`, rejected on off-screen or
  >5% view-depth mismatch, blended by `LvfFarTemporal` (default 0.1), reset on camera cut (eye jump > 2 m) or when
  switching away from LVF mode. `CSLvfResolve` runs a 4x4 half-res tent filter with 10% depth rejection when writing
  the full-res feed texture so 2-ray half-res noise never appears as blotches in `E + Vfar' * H`.

## Frame order & RC GI link
- LVF-AO runs at the game's SSAO dispatch in frame N (before lighting); RC merge / gather / pack runs later in frame N
  (merge hook, before SSSR) and writes the history that frame N+1's lit pass reads. GPU order `AO(N) -> pack(N) ->
  AO(N+1)`, so one (non ping-pong) full-res `R16_FLOAT` feed texture is safe.
- `rc_merge.cpp` sets `RcMpLvfFar` (64, only when `ao::SplitActive()` is also true) if `ao::LvfFarForRc(srv, w, h)`
  returns valid data whose dimensions equal `pass.width x pass.height`, binds `srv` at `CSPackFill` CS `t27` (and
  unbinds `t27` cleanly afterwards), and `rcPackPixel` reads `vf = lerp(saturate(LvfFarRC[p]), saturate(g.a), fade)`.
- Fallbacks (-> RC's own ratio): no voxel clipmap, `LvfFarRadius <= LvfNearRadius`, split inactive (RC compositing off,
  `Blend == 0`, or debug views 8/9), other AO mode, size mismatch, stale (> 500 ms), `LvfFeedsRC=0`.

## Settings (`dsr_rc.ini [AO]`, LVF only)
`LvfNearRadius=1.0` (m, replaces shared `Radius` in LVF mode and published as the RC split radius), `LvfFarRadius=8`
(m, 0 = near only), `LvfFarRays=2` (1..4), `LvfConeRatio=0.08`, `LvfFarTemporal=0.1`, `LvfSlices=2`, `LvfSteps=6`,
`LvfFeedsRC=1`. Shared `Power`, `Strength`, `FadeDistance`, `FamilyB`, `PlayerLight`, `PlayerLightSpec` and GTAO keys
(`MaxRadius`, `ThicknessMin`/`Scale`, `BlurTolerance`, `MipOffset`, `NearSplit`, `NearSteps`) still apply.

## Verification (offline; no game launch, no deploy without the user)
1. `py -3 shaders/rc/compile.py` - all shaders FXC /O3 /WX OK.
2. Release build of `dsrfix`, `lvf_test`, and `menu_harness_real`, /W4 0 warnings; menu harness passes.
3. WARP unit test `tools/lvf_test`: synthetic occupancy + depth/camera -> `V_far` near wall/box < open floor, open sky = 1,
   no voxels = 1, world-position reproduction < 1 cm, `t8` always near-only (`t8.R` unaffected by far field), feed filter
   reduces variance while preserving mean, exact `lerp(t0, 2*t0, wUpper)` far start, and `rc_merge_test` verifies
   `RcMpLvfFar` off bit-identical / on reads `t27` faded by `FadeDistance`.
