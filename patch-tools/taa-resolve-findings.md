# TAA resolve lane: findings (2026-11-23)

Lane taa-resolve of the TAA project (contract: `dlaa-native/docs/taa-contract.md` on branch `taa`). Code on
`dlaa-native` branch `taa-resolve` (worktree `.wt_taares`): `shaders/taa/taa_resolve.hlsl` + `taa_game.hlsli`,
harness `tools/taa_harness/`, host notes `docs/taa-resolve-integration.md`. Nothing was installed in the game.

## 1. What the shipped resolve does (from the disassembly, verified byte-exact)

`FRPG_Fil_ResolveTAA` was ported to HLSL (`tools/taa_harness/vanilla_port.hlsl`). The port produces the same o0
and o1 bytes as the shipped `.fpo` on random inputs with the logged cb0 rows, on the RTX 4060 Ti and on WARP. Its
behaviour, which differs from the generic "Karis TAA" description in places:

- velocity: 2x2 depth gather at the pixel, the closest of the four picks a diagonal ±1 texel offset (whole
  texels, not the gathered texels), object vector from t3 there, else depth reprojection;
- neighbourhood: 3x3 in Reinhard space c / (1 + luma), "rounded" box = mean of the plus-shaped (5-tap) and full
  3x3 min / max;
- rectification: per-channel **clamp** of a single bilinear history tap (no clip toward the centre, no variance);
- feedback: current weight = k·d / (k·d + contrast), k = 0.125·(1 + cb56.x·min(|v| px, 1)), d = distance of the
  clamped history luma to the nearer box bound, contrast = the box luma range. There is **no minimum current
  weight**: when the clamped history sits on a box bound, the current frame gets weight 0. With a static camera the
  history therefore freezes on whatever the clamp left (zero flicker, and almost no anti-aliasing even with
  jitter: the edge rise stays at 0.1-0.2 px, i.e. aliased stairs);
- forced current: history uv off screen, or previous o1.y < 0 (previous pixel was a moving object) while the 3x3
  around the pixel has a uniform "has object motion" flag and the centre has none (disocclusion behind characters);
- o1 = (1 / motion-blur length, ± linear depth), consumed by the next TAA and the motion-blur passes.

Harness artifact worth knowing: a black history stays black at the screen border forever in vanilla, because the
out-of-bounds loads (0) keep 0 inside the clamp box and the weight is 0 there. In the game the history always holds
earlier frames, so the harness seeds vanilla's history with the first frame.

## 2. Sources read (not recalled)

| technique | source |
|---|---|
| Reinhard-space neighbourhood, luma-weighted blend (anti-flicker) | Karis, "High Quality Temporal Supersampling", SIGGRAPH 2014; the shipped resolve itself |
| YCoCg box, clip toward the box centre (`clip_aabb` fast path), chroma handling | Playdead `temporal` (MIT), `TemporalReprojection.shader` (github.com/playdeadgames/temporal) |
| variance clipping mean ± γσ | Salvi, "An Excursion in Temporal Supersampling", GDC 2016 |
| box scale by velocity, rectification lerp by lock, accumulation weight per frame from the Lanczos weight | FidelityFX FSR2 2.2 (MIT), `ffx_fsr2_accumulate.h` (`RectifyHistory`, `ComputeBaseAccumulationWeight`), `ffx_fsr2_upsample.h` |
| Lanczos2 approximation (`Lanczos2ApproxSq`), deringing clamp, jitter-aware reconstruction | FSR2 `ffx_fsr2_upsample.h` / `ffx_fsr2_common.h` |
| thin-feature lock (ridge test, lifetime, kill on luma change) | FSR2 `ffx_fsr2_lock.h` (`ComputeThinFeatureConfidence`), `ffx_fsr2_postprocess_lock_status.h` (`UpdateLockStatus`) |
| 5-tap bilinear Catmull-Rom history | Jimenez, "Filmic SMAA", SIGGRAPH 2016 (the 9 → 5 tap reduction) |
| Gaussian fit to Blackman-Harris, exp(−2.29 d²) | UE4 TAA (Karis 2014) |

FSR2 has no DX11 backend in its public repo (dx12 / vk only) and is a 5-pass compute pipeline (reconstruct
depth, depth clip, lock, accumulate, RCAS) plus a luminance pyramid. See section 5 for why it was not ported whole.

## 3. Harness (`tools/taa_harness`, `taa_harness [warp|table|sweep|bench|dump] [only=<scene>]`)

- 8 ray-traced scenes at 1920x1080, 64 frames (metrics from frame 24): static slanted edge + railing (wires of
  0.2-1.4 px) + HDR edge, the same with a slow pan, a moire floor, a moving crate with object vectors over a panning
  wall, pillar disocclusion, a fast 1.5 °/frame turn, alpha particles without motion vectors, HDR glints (sparkles).
- Ground truth: 8x8 stratified supersampling of the pixel, unjittered. Inputs as the game has them: R11G11B10
  colour, D24 depth (game near / far), R16G16F motion in the vanilla convention with the current jitter baked into
  object vectors (the contract's assumption), previous o1 as t4, the jitter as the DLL's patch applies it
  (Halton 2,3, 8 phases).
- Metrics in display space (x / (1 + x), gamma 2.2): PSNR, block SSIM, flicker = mean |Δoutput − Δreference|
  between frames (×100), ghost = error in the 8 frames behind dynamic content (×100), edge 10-90 % rise in px from the
  slanted-edge ESF (reference 0.74 px).
- Checks (exit 0 = pass): byte-exactness above, NaN / inf / 65504 inputs, convergence, ghosting ≤ vanilla, timing
  ≤ 0.45 ms at 2560x1440 (hardware only).

## 4. Results (recommended settings, commit d86429b)

| scene | PSNR vanilla (no jitter, today) | vanilla + jitter | **new** | flicker van / new | ghost van-jit / new |
|---|---|---|---|---|---|
| static edge + railing | 37.8 | 37.6 | **43.4** | 0.000 / 0.004 | |
| railing pan | 38.8 | 38.9 | **42.1** | 0.044 / 0.038 | |
| moire floor | 22.4 | 22.1 | **24.1** | 2.35 / 2.20 | |
| moving crate | 36.2 | 35.9 | **42.0** | 0.34 / 0.26 | 0.67 / 0.42 |
| disocclusion | 27.8 | 29.0 | **39.6** | 0.62 / 0.29 | |
| fast turn | 37.1 | 37.2 | **41.6** | 0.83 / 0.41 | |
| particles (no MV) | 36.3 | 36.6 | **44.5** | 0.006 / 0.050 | 0.78 / 0.52 |
| HDR sparkles | 28.5 | 28.5 | **29.0** | 0.001 / 0.037 | |

Edge sharpness: new 0.73 px rise vs reference 0.74 px (not soft); vanilla 0.08-0.18 px (aliased steps).

Honest caveats:
- Static flicker is higher than vanilla on particles and sparkles. Vanilla gets ~0 by freezing its history, which
  is also why it does not anti-alias. In absolute terms it is small (0.04-0.05 of a display unit ×100), but HDR
  glints are the one scene where the new resolve gains little (+0.5 dB). Blend 0.04 halves that flicker at
  −0.3 dB elsewhere. It is the knob to try in game if bonfire embers or wet floors shimmer.
- Thin-feature lock: measurable only on sparkles (flicker 0.044 → 0.039). Kept because it is cheap now.
- Reactive (no-MV particles): no measurable effect in the harness, because the variance clip already handles the
  particles. Kept at 0.5 for in-game A/B.

Sweep (deltas vs recommended): full Catmull-Rom (HistorySharpness 1) beats 0.5 on every scene (+0.8 dB pan,
+0.5 dB moving) and 0 is worse again. Clip 1.5 is slightly worse (more ghosting). Blend 0.1 is sharper in motion
(+0.4 dB) but has about 2x the static flicker. Gaussian vs Lanczos2 reconstruction and AntiFlicker 0 / 1 are
within ±0.3 dB.

## 5. Cost and the FSR2 question

`taa_harness bench` on the RTX 4060 Ti (game formats, 100 draws per query, median): 2560x1440 vanilla 0.19-0.20
ms, **new 0.40 ms (+0.20)**; 1920x1080 0.10 → 0.22 ms. The contract budget is ≤ 0.45 ms.

The perf pass, by ablation:
- An FSR2-style 3x3 Lanczos reconstruction costs 0.07 ms. It was replaced by one bilinear unjitter tap with equal
  quality.
- FSR2's ridge test costs 0.08 ms with the lock. It was replaced by a 4-line extremum test.
- A dynamic branch around the reconstruction made it slower (register pressure).
- The shader is ALU / latency bound, not fetch bound.

A full FSR2 port (5 compute passes + luminance pyramid; no DX11 backend in the public repo) was **not built or
measured**. The single-pass version already uses most of the budget, and the multi-pass version would need a
separate dispatch route, which contract route A excludes. FSR2's ideas that pay off at native resolution were
taken (box scale by velocity, lock, Lanczos-weighted accumulation, deringing).

## 6. Outside-the-box items used / left
- Used: previous o1 (t4) as a free previous-depth buffer for depth disocclusion; history alpha as the lock
  lifetime; an RGBA16F private history (no R11G11B10 quantisation drift).
- Left: G-buffer normals for rejection (not bound at the TAA draw under route A), a 4-frame luma history (FSR2
  luma instability, needs a second target).

## 7. In-game things the harness cannot settle
`cb0[56].x` (velocity feedback gain) is not in the log. The harness uses 1.0, which only affects the vanilla
baseline. Whether t3 object vectors really carry the jitter: `UnjitterObjectMotion` A/B. Real particles and fog.
Bonfire / wet-floor glints (Blend 0.04 if they shimmer).

## 8. Ember ghosting fix (2026-11-23, in-game report on DLL 57c5b273)

Report: "small fire / orange particles floating on screen ghost way worse than base TAA". The user had Blend 0.25 and
Reactive 2 (both at the max) and it still ghosted. The lead confirmed **ThinLock=0 fixes it** in game.

**Cause.** The thin-feature lock replaced the clipped history with the *unclipped* one
(`hClip = lerp(hClip, h, lock)`). Embers write no motion vectors and no depth (contract 1.3). So at an ember
pixel velPx is about 0, there is no object flag and t4 never fires, and nothing rejects the stale history. Over a
detailed background, the 4-line ridge test fires on ordinary texture pixels, so pixels the ember had just left
stayed locked. They kept the bright ember history unclipped, which decayed only at the blend rate: a trail. The
first ember scene used a smooth brick wall without per-pixel ridges and did *not* reproduce it: ours beat vanilla
there.

**Repro** (`taa_harness`, scenes `embers` and `embers-pan`):
- 64 additive HDR sprites, 1-4 px, intensity 3-14, orange.
- They drift up at 0.2-3 px/frame with a wobble and respawn at the bottom.
- No motion vectors and no depth, over a dark brick wall with 1-2 px stone detail.
- Camera static, or panning about 0.4 px/frame.

Trail metric: positive display-luma excess over the reference, on pixels the reference left 1-32 frames ago, more
than 2 px from any current ember. `trailPx` counts pixels with excess > 0.02 per frame; `trailE` is the summed
excess per frame. New check 6: new <= vanilla-nojit on both.

**Fix.** A locked history still skips the variance clip, but is clamped to this frame's rounded 3x3 min/max (the
vanilla box). A real thin feature is in the current 3x3 and survives; a stale ember does not. The reactive clip
distance is now measured before the lock. Cost: two clamps.

| scene | vanilla-nojit trailPx / trailE | before (d86429b) | **after** | ThinLock 0 |
|---|---|---|---|---|
| embers (static) | 1469 / 96.2 | 1772 / 128.3 (FAIL) | **394 / 42.1** | 93 / 17.4 |
| embers-pan | 967 / 60.2 | 1475 / 113.1 (FAIL) | **424 / 46.4** | 193 / 34.7 |

Ghost (age 1-8 abs error ×100), embers: vanilla 2.03, before 3.40, after 1.49. Embers-pan: 2.07, 3.32 before,
1.40 after.

The other eight scenes are unchanged to ±0.01 dB. The one cost is sparkles flicker: 0.037 before, 0.041 after
(PSNR 29.01 to 29.00), because the lock now holds HDR glints only inside the box.
