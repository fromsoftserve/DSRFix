# TAA upgrade: findings (lead lane, 2026-11-23)

Branch `taa` in `dlaa-native/.wt_taa`, head **d2e0cab** (New TAA default; on 0533abb, merge d7e7b7a). Contract: `docs/taa-contract.md`.

Frozen DLL, **not installed**: `.wt_taa/release/dsr_dlaa.dll`, md5 **57c5b273d49b30f29328657d24163db8**.
- It is 41726971 (installed 2026-11-23, 06:21) plus one change: `[TAA] Mode` defaults to 1 (New).
- The proxies frozen next to it, `d3d11.dll` 712e4beb and `dxgi.dll` 40a818f0, are only rebuilds.
- Install `dsr_dlaa.dll` alone, as before.

The lanes:
- `taa-resolve` (d86429b): the resolve algorithm and the offline harness. Write-up: `taa-resolve-findings.md`.
- `taa-cas` (bd10033): AMD CAS after the tonemap. Write-up: `cas-findings.md`.
- `map-profiles` (be9f824: per-map profiles, Save to all maps, hero-light player light): the line installed now is
  c4d62b24. It is merged in so this freeze does not drop the
  per-map profiles. That merge goes beyond the brief. The pure-TAA build without it (`286b439`, md5 6c60d33f) can be
  rebuilt if wanted.

## What it does
- **`[TAA] Mode=0`: vanilla.** The game's own resolve, unjittered, exactly as the game ships it.
- **`[TAA] Mode=1` (default since d2e0cab, user request): the new resolve.** An absent key, a fresh `dsr_taa.ini`
  and the menu row's default all mean Mode 1. DLAA `Enabled=1` still wins. It runs in place of the game's pixel shader at the `FRPG_Fil_ResolveTAA` draw.
  - It uses subpixel jitter: Halton(2,3), 8 phases.
  - It keeps its own RGBA16F history.
  - Mode switches apply live from the ini or the menu (Anti-aliasing & Upscaling > TAA).
- **CAS sharpening.** `[CAS] Sharpness`, 0.5 by default (the user confirmed 0.5). It runs on the final image after the
  tonemap, before the HUD.
  - It works with Mode 0, Mode 1 and DLAA.
  - It never touches any history.
- **DLAA (`[DLAA] Enabled=1`) keeps working and wins when on.** With DLAA on, the new TAA does nothing. This is checked
  offline (`--dlaa`): DLAA evaluates jittered in the stand-in. It is not yet checked in the game.
- **Streamline is no longer required.** With no Streamline or nvngx files the DLL still hooks everything and runs the new
  TAA; F9 then does nothing (logged).

## Recon (see contract section 1)
- **Vanilla DSR never jitters.** The DLL's jitter patch (on `gVC_WorldViewClipMtx`) only ran with DLAA, and the
  log showed 0 patches. So the user has been playing with unjittered vanilla TAA.
  - The resolve lane found why this costs AA: vanilla has no minimum current-frame weight, so a static history
    freezes.
  - Flicker is near zero, but there is almost no AA. The edge 10-90 % rise is 0.1-0.2 px, against a 0.74 px
    reference; the new resolve gives 0.73.
- **TAA draw bindings:**

  | Slot | Holds | Format |
  |---|---|---|
  | t0 | colour | R11G11B10 |
  | t1 | last frame's output, verified at run time | |
  | t2 | depth | R24G8 |
  | t3 | object motion | R16G16F |
  | t4 | last frame's o1, verified | |
  | RTV1 = o1 | ±linear depth and 1/blur length | |

  - o1 is consumed by motion blur, which is never bound in DSR, and by the next TAA, which reads only the sign of .y.
  - The new resolve writes o1 byte-exact.
  - Resolution in the log: 2560x1440.
- **Post chain:** TAA > DoF > luminance/adapt > bright > gauss > bloom > LightShaft > ColAdj (the tonemap) > UI.
  Particles draw before the TAA and write no depth or motion.

## Host design (`src/taa.cpp`, `include/taa.h`, hooks in `src/core.cpp`)
- **Record time:** at the game's TAA draw (deferred context, after the native command-list split), `MakePlan` checks the
  bindings, then the PS is swapped.
  - Shape checks: sizes, and RTV1 R16G16F.
  - Identity checks: t1 is the previous RTV0, t4 the previous RTV1. They are logged as VERIFIED after 32 draws, then
    every 1800.
  - Any mismatch keeps the frame on vanilla.
  - The swap binds t5 = H[read], s0 = our linear clamp sampler, b1 = TaaParams, and RTV2 = H[write].
  - Everything it touched is restored afterwards.
- **Execute time:** the immediate context writes b1 between the two halves of the split list. b1 holds:
  - the jitter actually applied and the previous jitter;
  - the knobs;
  - Reset (on a mode change, a size change, a parity break or a DLAA frame);
  - FrameScale (frame time × 60).

  b1 is 144 bytes (Params0..5).
- **Jitter** is on only for Mode 1 with JitterScale > 0, and with DLAA as before. Object motion vectors get the baked
  jitter removed (UnjitterObjectMotion).
- **GPU timer:** `prof::Scope "taa resolve"`, shown as an `ours:` row in the `[prof]` overlay.
- **Every tunable is a live `[TAA]` key.** It is re-read every 30 presents and on menu writes. A missing
  `dsr_taa.ini` is written with the shipped defaults, `[CAS]` included.

## Shipped defaults (`dsr_taa.ini`)
- **`[TAA]`**

  | Key | Default |
  |---|---|
  | Mode | 0 |
  | Blend | 0.06 |
  | BlendMax | 0.25 (current-frame weight for fast motion; advanced) |
  | Clip | 1.0 |
  | HistorySharpness | 1.0 (full Catmull-Rom won every harness scene) |
  | AntiFlicker | 0.5 |
  | ThinLock | 1.0 |
  | Reactive | 0.5 |
  | VelRef | 8 |
  | JitterWeight | 0.5 |
  | SpatialFallback | 1.0 |
  | ClipGammaMotion | 0.75 |
  | DisoccTol | 0.1 |
  | LockFrames | 12 |
  | LockMaxVel | 1.5 |
  | UnjitterObjectMotion | 1 |
  | JitterPhases | 8 |
  | JitterScale | 1.0 |
  | Debug | 0 |

  - 0 means off for ThinLock, Reactive, JitterWeight, SpatialFallback and DisoccTol.
  - KernelSharp was dropped: Params4.y is reserved.
  - MipBias is not implemented.
- **`[CAS]`:** Sharpness 0.5, Ramp 0.
- **Menu:** Mode, Blend, Clip, HistorySharpness, AntiFlicker, ThinLock and Reactive are visible; the rest are under
  advanced. CAS is in its own group, Sharpening.

## Tests (all on the frozen DLL's tree, RTX 4060 Ti)

| Test | Result |
|---|---|
| `taa_harness` (resolve lane, offline) | HW 7/7 (1440p 0.393-0.403 ms; one run at 0.459 ms with the game running, 2 reruns pass), WARP 6/6 |
| `taa_hosttest` (lead: the built DLL in a fake game through the proxy) | 18/18, run 3 times each: no Streamline, Streamline, and both again with `EffectsWithoutDlaa=1` (the user's setting) |
| `taa_hosttest --dlaa` | With Streamline 4/4: DLAA evaluates, from frame 2 jittered (patches 1), and the new TAA stays out. Without Streamline 2/2: Enabled forced to 0 (logged). |
| `taa_hosttest`, no DLL (baseline) | 3/3 |
| `taa_hosttest --fresh-ini` | 4/4: the DLL writes a fresh `dsr_taa.ini` with Mode=1, HistorySharpness=1.0 and `[CAS]` Sharpness=0.5, and logs Mode 1 |
| `taa_hosttest --no-mode-key` | 2/2: a `dsr_taa.ini` with no Mode key runs Mode 1 |
| `cas_test` | all passed (0.068 ms at 1440p) |
| `cas_hook_test` | all passed |
| `burg40_test warp` | 62/0 |
| `map_detect_test` | 26/0 |
| `player_light_test` (built with `cl`, see its header) | all pass |
| `menu_harness_real` | 17/0 |
| `menu_harness` (stub) | 84/5 |

- **`taa_harness`:**
  - Vanilla port and the new resolve's o1 are byte-exact against the shipped `.fpo` (3 seeds, R16G16F + R32G32F).
  - NaN, inf and 65504 inputs give safe output.
  - Convergence and ghosting checks pass.
  - Timing at 2560x1440: vanilla 0.196 ms, new 0.393 ms (+0.20). Budget 0.45.
- **`taa_hosttest`:** the fake game uses a deferred context, the game's real ResolveTAA bytecode and the game's cb0
  layout. It checks:
  - the program is matched and the hooks install without Streamline;
  - the bindings are verified;
  - Mode 0 has no jitter and is stable;
  - Mode 1 o1 equals the game program's;
  - jitter reaches the scene;
  - output is finite;
  - `[CAS]` keys don't disturb the TAA draw;
  - switching back to Mode 0 is settled and unjittered;
  - Mode switches apply live.
- **`menu_harness` (stub):** the 5 failures compare against the user's live `dsr_vol.ini` and `dsr_rc.ini`. The unmodified
  burg40 base fails the same 5.

**Quality** (resolve lane, 1080p, PSNR dB, new vs today's unjittered vanilla):

| Scene | New | Vanilla |
|---|---|---|
| Edge | 43.4 | 37.8 |
| Railing pan | 42.1 | 38.8 |
| Moire | 24.1 | 22.4 |
| Moving | 42.0 | 36.2 |
| Disocclusion | 39.6 | 27.8 |
| Fast turn | 41.6 | 37.1 |
| Particles | 44.5 | 36.3 |
| Sparkles | 29.0 | 28.5 |

The moving-object trail is 0.42 (vanilla 0.67).

## Findings worth keeping
- **How to run `taa_hosttest`:** copy `taa_hosttest.exe` and `bin/Release/{dsr_dlaa.dll,d3d11.dll,dxgi.dll}` into an empty
  scratch folder (never the game root). Add `sl.*.dll` and `nvngx_dlss.dll` only for the Streamline variant.
  - Run `taa_hosttest.exe "<dlaa-native>/analysis/shaders" [--effects|--dlaa|--fresh-ini|--no-mode-key]`.
  - Without that first argument it looks for `<folder>/shaders` and stops with "could not load the game's ResolveTAA
    program ... device / resources failed".
- **The test's fake scene was entirely back-face culled at first** (CCW triangles), so early checks compared black
  images. The scene now uses CULL_NONE.
- **The game's TAA settles at a history-dependent point.** It blends about 5 % per frame into R11G11B10 and stops moving
  within a few ulps of the target. Where it settles depends on the starting history.
  - Its two ping-pong targets also differ by a few ulps.
  - So vanilla-vs-vanilla compares must be ulp-tolerant.
  - Switching Mode 1 → 0 lands on a different but equally valid fixed point: about 17k texels sit more than 3 ulps
    away from a cold-started vanilla.
- **o1.x on static pixels (1/blur length of zero velocity) flips between +inf and 65504.** On this stand-in,
  47846 texels of the static back wall flip frame to frame in some runs. The control rules out the DLL: the game's own
  program does it with **no DLL loaded and no jitter** (no-DLL baseline, same flip count), while in other runs it is
  stable.
  - The velocity there is exactly 0 or a ~1e-6 px residual, and the fp16 store turns that into +inf or 65504.
  - The resolve lane shows its o1 is byte-exact against the shipped program on identical inputs (taa-resolve 6b69b70).
  - Nothing in DSR reads o1.x (motion blur is never bound), so the host test treats the two values as equal. Every
    other o1 bit is compared exactly.
- **With `EffectsWithoutDlaa=1` the image changes every frame even in vanilla Mode 0.** The volumetric fog's temporal
  noise does it: about 207k texels are not bit-equal frame to frame, but all are within 3 ulps. Stability checks in that
  mode are ulp-tolerant, plus a log check that no jitter patches follow a switch back to Mode 0.
- **MSBuild did not rebuild `taa.cpp` when a `__has_include`'d generated header first appeared.** Touch the file after
  `compile.py` produces a new header.
- **Before this branch, the factory hooks and the Present hook only installed with Streamline.** The Present hook also
  failed with MH_ERROR_NOT_INITIALIZED without it. Both now install regardless.

## Install (not done; needs the user's OK)
1. Close the game. Check that `DarkSoulsRemastered` is not running (it was running during this work);
   DarkSoulsII.exe is a different game and can stay open.
2. Back up the installed `dsr_dlaa.dll` (41726971, taa 0533abb).
3. Copy `.wt_taa/release/dsr_dlaa.dll` and check md5 57c5b273d49b30f29328657d24163db8 before and after the copy.
4. The game root's `dsr_taa.ini` already has Mode=1, so nothing changes there. The new default only matters for
   fresh installs.
5. Check the log for:
   - `[taa] ready: resolve built`
   - `[taa] bindings over 32 TAA draws ... t1 VERIFIED, t4 VERIFIED`
   - `[cas] first pass: target 2560x1440`

## In-game A/B (toggle Mode Vanilla ↔ New in the menu; it is live)
0. **DLAA first:** F9 / `Enabled=1` must still work as before. The DLAA code in `core.cpp` was restructured
   (`InitializeDlss` split, `EvaluateDlaa` flags, jitter gates). It passes offline but has not been run in the game.
1. **Static edges:** stand still at Firelink and look at the roof edges, railings and the aqueduct. New should be
   visibly smoother with no crawl. Try `[CAS] Sharpness` 0 / 0.3 / 0.6.
2. **Foliage and railings while walking:** Undead Burg railings, Darkroot grass. Watch for shimmer, ghost trails and
   thin lines breaking up. ThinLock 0 ↔ 1 isolates the thin-feature lock.
3. **Fast camera turns:** watch for smearing and disocclusion fringes. If trails are visible, lower Clip or
   ClipGammaMotion.
4. **Particles and fog:** bonfire embers, Depths fog, Blighttown. Watch for smeared sparks (raise Reactive) and
   shimmer on glints or wet floors (the resolve lane's watch item: try Blend 0.04).
5. **Bonfires:** flicker of the fire and embers.
6. **Characters moving against bright backgrounds:** ghosting. UnjitterObjectMotion 0 ↔ 1.
7. **Jitter side effects on other passes:** planar water reflections, PCSS shadow edges, POM, the DoF focus edge,
   light shafts and SSSR. Look for wobble or sizzle that appears only in New.
8. **Cost:** the `[prof]` overlay `ours: taa resolve` row should read about 0.4 ms at 1440p.
9. **Debug views:** Debug 1 shows velocity and lock, 2 the current weight, 3 rejected / disoccluded / reactive.
10. **DLAA with Mode 1 set:** DLAA wins while it is on; turning it off (F9) brings the new TAA back with a history reset.

## Open items
- Nothing has been checked in the game: the look, the cost, the `[prof]` row, or jitter interaction with the other
  mod passes.
- **Per-map profiles save Live keys,** so `taa.Mode` and the other TAA keys can now differ per map once a profile is
  saved.
- **MipBias** for sharper textures under jitter would need a CreateSamplerState hook. Not done.
