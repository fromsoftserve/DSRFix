# TAA resolve: host integration notes (lane taa-resolve → lead)

Branch `taa-resolve` (from `taa` 9a51a1a). Contract: `docs/taa-contract.md`. Findings and the metric table:
`dsrr shader mod/taa-resolve-findings.md`.

## Files
- `shaders/taa/taa_resolve.hlsl`: entry `main`, ps_5_0, compiled by the lead's `shaders/taa/compile.py` as is
  (no defines). It includes `shaders/taa/taa_game.hlsli` (game cb0 layout, bindings and the vanilla velocity / o1
  block, shared with the harness port).
- `tools/taa_harness/taa_harness.cpp` (single .cpp, matches the root CMake GLOB), `scene.hlsl` and
  `vanilla_port.hlsl` (both compiled at run time, found next to the .cpp through `__FILE__`). The shipped
  `FRPG_Fil_ResolveTAA.fpo/.vpo` are found by walking up from the repo to `analysis/shaders` (the folder is
  gitignored and lives in the main checkout, so worktrees find it too). The `CMakeLists.txt` in that folder is a
  standalone build for the lane and is not used by the root build.

## Bindings used (all as in contract §4.2)
t0 (Load 3x3 + one bilinear tap through s0 for the spatial fallback), t2, t3, t4, t5, s0, s2 (vanilla depth
gather), s3 (vanilla t3 sample), b0, b1. **t1, s1 and s4 are not read.**
t3 flags come from four `GatherRed` through s0 (the gather ignores filtering). t4 is read through s0 with
`GatherGreen` (previous depth and the vanilla "was moving" sign, nearest texel picked in the shader).

## Outputs
- o0: linear HDR, finite, >= 0 (inputs clamped to 65504, the Reinhard inverse is clamped).
- o1: the vanilla block verbatim, byte-exact with the shipped program (harness check 1, R16G16F and R32G32F,
  hardware and WARP).
- o2: same rgb as o0, **.a = thin-feature lock lifetime** (0..1). Keep the history RGBA16F so the alpha survives.
  Debug views (`Params1.w` > 0) write into o0 only, so the history stays clean.

## TaaParams: three appended float4 (please add them to `struct TaaParams` in taa.cpp, after Params2)
A host that leaves them 0 (or binds the 96-byte buffer) gets the built-in defaults: the shader treats 0 as
"default" and < 0 as "off" for the switches. Reading past a smaller bound cbuffer returns 0 in D3D11, but the
debug layer warns, so please size the buffer to 144 bytes.

| field | meaning | range | default (0 →) | ini key proposal |
|---|---|---|---|---|
| Params3.x | VelRefPx: motion (px/frame) at which CurrentWeightMax and the motion clip width are reached | 1..64 | 8 | `VelRef` (advanced) |
| Params3.y | LockStrength: thin-feature lock, < 0 = off | -1, 0..1 | 1 | `ThinLock` |
| Params3.z | Reactive: extra current weight where the history was clipped far and there is no object motion (particles), < 0 = off | -1, 0..2 | 0.5 | `Reactive` |
| Params3.w | JitterWeight: per-frame weight scaled by the sample's distance to the pixel centre, < 0 = off | -1, 0..1 | 0.5 | advanced |
| Params4.x | SpatialFallback: jitter-aware 3x3 reconstruction where history is rejected, < 0 = raw sample | -1, 0..1 | 1 | advanced |
| Params4.y | reserved (was KernelSharp; the 3x3 kernel was replaced by one bilinear tap, see findings) | | 0 | none |
| Params4.z | ClipGammaMotion: clip width multiplier at VelRefPx (times ClipGamma) | 0.25..2 | 0.75 | advanced |
| Params4.w | DisoccTol: depth disocclusion tolerance (relative), < 0 = off; needs `Params1.z` = 1 | -1, 0.02..0.5 | 0.1 | advanced |
| Params5.x | LockFrames: lock lifetime in frames | 2..32 | 12 | advanced |
| Params5.y | LockMaxVelPx: lock off above this motion | 0..8 | 1.5 | advanced |
| Params5.z | FrameScale = frame time × 60 (frame-rate-independent weights); measure at execute time, clamp 0.25..4 | | 1 | not a key |
| Params5.w | 0 (reserved) | | | |

## Existing fields as the shader reads them
- `Jitter.xy`: used for the reconstruction kernel and the jitter weight (offset o of a 3x3 sample shows the scene
  at o − Jitter, as the patch moves geometry by +Jitter). `Jitter.zw` is not needed (the history is stored at pixel
  centres).
- `ObjMotionJitterUv.xy`: added to the dilated object vector for our history lookup only (never to o1).
- `Params0`: x/y current weight still/moving, z ClipGamma, w HistorySharpness (scales the Catmull-Rom outer
  lobes; 0 drops four of the five history taps, which is also the cheapest setting).
- `Params1`: x Reset (history ignored, spatial reconstruction output), y AntiFlicker, z t4 verified (gates the
  t4 rules: the vanilla forced-current rule and our depth disocclusion), w Debug (1 = velocity red / lock green,
  2 = current weight, 3 = rejected red / disoccluded green / reactive blue).
- `Params2` is not read.

## Recommended defaults (ini / menu)
| key | default | note |
|---|---|---|
| Blend (Params0.x) | 0.06 | 0.04 = steadier statics, slower to clean up; 0.1 = sharper in motion, about 2x the static flicker |
| CurrentWeightMax (Params0.y) | 0.25 | |
| Clip (Params0.z) | 1.0 | 1.5 measured slightly worse (more ghosting) |
| **HistorySharpness (Params0.w)** | **1.0** | full Catmull-Rom won every scene (+0.8 dB wire pan, +0.5 dB moving); 0 is cheapest (1 tap instead of 5) |
| AntiFlicker (Params1.y) | 0.5 | 0 / 1 within �0.3 dB |
| Params3..5 | 0 (built-in) | VelRef 8, ThinLock 1, Reactive 0.5, JitterWeight 0.5, SpatialFallback 1, ClipGammaMotion 0.75, DisoccTol 0.1, LockFrames 12, LockMaxVel 1.5 |

## Timing (`taa_harness bench`, RTX 4060 Ti, game formats, 100 draws per query, median)
2560x1440: vanilla 0.19-0.20 ms, new 0.40 ms (+0.20). 1920x1080: vanilla 0.10 ms, new 0.22 ms.

## Ember ghosting fix (2026-11-23)
The thin-feature lock no longer restores unclipped history: a locked history skips the variance clip but is clamped
to the rounded 3x3 min/max (vanilla box). No host change, no new keys; ThinLock can stay at 1. Harness scenes
`embers` / `embers-pan` + check 6 (trail <= vanilla-nojit). Numbers in `dsrr shader mod/taa-resolve-findings.md` section 8.
