# Far-cascade cache for the sun shadow atlas

2026-11-22. Branch `cascade-cache` (worktree `dlaa-native/.wt_cascache`, from `bloom-menu` 0f03dcb), head `0bdb856`.
DLL `dlaa-native/.wt_cascache/bin/Release/dsr_dlaa.dll`, md5 `aa3cdd2914b7dc50af06efdc1c59a121`. **Not installed.**
The code default is off (`FarCascadeCache=0`); nothing in the game root was touched.

**Status in one paragraph.** Built: an interval cache for whole cascades ("redraw the far cascade every N frames,
reuse its depth in between"), done by reprojecting the cached depth into the live cascade matrix, so the lit
shaders are not patched at all. It passes the offline tests (maths, the two GPU passes, and the unmodified module
against a simulated game, on hardware and WARP). It has **not run in the game**. Three things can only be settled
there: whether the origin vote finds its majority on real caster data, how visible the resampling is at shadow
edges, and how much is gained (nothing is gained while the camera turns). Not built: the static/dynamic split
across all cascades with our own snapped matrices. Section 3 says why, and what the viable form of it is.

## 1. What the recon found

Sources: the code, `dsr_dlaa.log` in the game root (2026-11-22), the shader disassembly in
`drawparam_compare/shaders/dsr/FRPG_FlverPBL_vpo_DX11`.

| Question | Finding | Evidence |
|---|---|---|
| Atlas | One depth texture, format 44 (R24G8 typeless), 2048² in the game, created x2 = 4096² by `[Shadow] Scale=2` | `[shadow] depth texture 2048x2048 fmt 44 ... created x2` |
| Layout | Four cascades in the 2 x 2 quadrants. Game viewports 1024² at (0,0), (1024,0), (0,1024), (1024,1024) = cascade 0 (nearest) .. 3 (farthest); bit 0 = x, bit 1 = y | `[shadow] viewport while shadow DSV bound` lines |
| Order / threads | All four cascades are recorded one after the other on ONE deferred context per frame; two contexts alternate from frame to frame. **Seen only in the first 64 logged binds at startup**; the module counts `overlapping passes` in case it is ever otherwise | the same lines: bind, then three viewport changes, per context |
| Clear | Not logged by any existing facility (no hook sees the atlas clear). The design does not depend on how it is cleared | - |
| Splits | Logged split sets: (0,10,25,50), (0,20,50,100), (0,60,150,300) and others, always in the ratio 0.1 : 0.25 : 0.5. **Inferred, not logged:** these are fractions of the end distance, so (0,60,150,300) is the 600 m row, the far cascade is 300-600 m and cascade 2 is 150-300 m | `[vol] last frame capture: ... splits (...)` |
| Draws per cascade | Not in the log for the 600 m reach. Before it: back-face replays per frame by cascade about 340/580/690/935. **Which of cascade 2 and 3 holds the 5-8k draws is unknown**; `FarCascadeStats=1` logs it | `[pshadow] status` lines |
| Receivers | Cascaded lit shaders read `ShadowMapMtxArray[4]` from their per-draw `$Globals` (family A `cb0[40..55]`, family B `cb0[140..155]`), clamp rects at `[56..59]` / `[157..160]`, splits at `[23]` / `[123]`. The `*Sdw*` twins get ONE matrix per object in the VS (`cb0[16..19]`). The fog reads the same capture; PCSS adds cb11 | `docs/vol-contract.md`, `docs/pcss.md` |
| Matrices | Light-space perspective (LiSPSM-like), recomputed every frame from the view. Rows 0, 1 and 3 are perpendicular to the sun (max \|cos\| 3e-6 on the logged matrices), so atlas uv is constant along a light ray. Logged cascade-0 matrices a few metres apart have completely different rows: the fit turns with the camera | `[vol] last frame capture` c0..c3, `[pshadow] shadow-pass VS cb0` |
| Casters | `FRPG_*_Dep` / `_DepAlp` vertex shaders (Phn, Wind, Ivy, NtoA, and `Inst_` variants). VS cb0 is 2288 bytes: `gVC_WorldViewClipMtx` at 0 (the cascade matrix, the same for every caster of a cascade), `gVC_LocalWorldMtxArray[38]` (3x4, row major) at byte 448. Positions are relative to a per-frame origin | disassembly, `[rctrace] caster draw signatures` |
| What can move | Skinned casters have `BLENDWEIGHT` in the layout (characters). `Wind` / `Ivy` programs animate vertices from `gVC_WindParam`. `Inst_` programs take their matrices from an instance stream. **Inferred:** doors, lifts and breakables use the same rigid `Phn_Dep` path as map pieces (there is no separate caster program family for objects; not checked against a capture) | disassembly |
| Caster culling | The caster set depends on the view (about 800 draws one way, 5-8k the other); the game creates one occlusion query and uses no predication. **Inferred:** casters are culled against the cascade volumes | profiler reports, `undead-burg-perf` notes |

## 2. What was built

### 2.1 Mechanism

For each cascade in `FarCascadeMask`:

- **Redraw frame** (every `FarCascadeInterval` frames, or forced): the game draws the cascade as always. When the
  cascade ends (render targets change, next cascade starts, or the command list is finished), one full-screen pass
  copies the finished quadrant into an R32F texture of its own (`suncache capture`). The cascade matrix and the
  frame's origin are stored with it. The copy holds everything that was in the quadrant: all casters, skinned ones
  and the two-sided back faces included.
- **Reuse frames**: after the first two caster draws of the cascade (needed to read its live matrix), one
  full-screen pass (`suncache restore`) writes the cached depth into the quadrant as `SV_Depth` with depth test
  LESS_EQUAL, and every further caster draw of that cascade is dropped, together with its back-face replay.

The restore pass **reprojects**. With `R = VP_cached · Translate(origin_now − origin_cached) · inverse(VP_now)`:
a live texel goes through `R` to a cached texel, the cached depth is read, and that point goes back through
`inverse(R)` to the live depth. Because uv is constant along a light ray in both matrices, this is exact per ray;
the only error is one resampling step (nearest cached texel at silhouettes, bilinear on continuous surfaces).

Consequences:

- **Receivers are not touched.** No constant buffer of a lit shader is patched. Cascaded and single-matrix lit
  shaders, PCSS, the fog and RC keep sampling the atlas with the game's live matrices. Shadows cannot "swim"
  from a matrix mismatch, because there is no second matrix on the receiver side.
- **The clear does not matter.** The restore pass runs after it, like the draws it replaces.
- Casters drawn before the decision (the first two) merge with the restored depth; the offline test checks that the
  order does not change the result.

### 2.2 The origin, measured not assumed

`R` needs the shift of the game's caster-space origin between the two frames. Nothing in the logs says what that
origin is (it is not simply the eye: the lit pass has the eye at (0, −8.11, 0)). So it is measured each pass:
casters that are not skinned are followed by vertex + index buffer; one whose rotation is unchanged votes with the
change of its translation in `gVC_LocalWorldMtxArray[0]`. A cluster of at least 5 votes within 3 mm that is at
least 70 % of all votes gives the origin. Movers, recycled buffers and models placed several times are outvoted or
excluded. **No majority means no reuse in that pass** (the cascade is drawn normally). If the space turns out to be
absolute, every vote is zero and it works the same.

### 2.3 When a cached cascade is redrawn early

Decided at the cascade's first draws, before anything is dropped, so there are no holes:

| Reason (as logged) | Trigger |
|---|---|
| `interval` | `FarCascadeInterval` passes since the capture (two cached cascades alternate) |
| `coverage` | the live cascade reaches more than `FarCascadeSlack` texels past the cached one (camera turned or moved). Inside the slack the edge texel is repeated |
| `scale` | texel density changed by more than `FarCascadeMaxScale` either way |
| `light direction` | uv depends on depth through `R` (> 0.5 texel): another sun, i.e. another area / draw-param row |
| `no cache`, `atlas changed` | first use, key change, new atlas or resolution |
| `no origin`, `no matrix` | the vote failed, or the cascade matrix could not be read twice identically |
| `overlapping passes` | two contexts recorded a shadow pass at once (not expected; reuse is then off for 600 passes) |
| gap | 30 presents without a shadow pass (loading screen, menu): all caches dropped |

The matrix comparison covers map changes, warps and the Anor Londo darkening as far as they change the sun
direction or the cascade fit. A draw-param change that alters only depth bias or shadow colour needs nothing
(colour is on the receiver side; a bias change shows at the next redraw, at most `Interval` frames later).

### 2.4 What deviates from the task text

- **RC caster replays are not skipped.** The RC voxel replay (1 of 32 draws per frame, about 55 replays) and the
  point-light cube captures still see every caster draw of a reused cascade. They draw into their own targets, and
  skipping them would starve the voxel occupancy (the stride phase would alias with the interval). Cost: unchanged
  from today.
- **Default is 0**, not 1, because nothing has run in the game yet.
- **Commit trailer.** The commits end with `Co-Authored-By: Claude Fable 5.2`, the model that wrote them, not the
  Opus 5.5 line the task named.

### 2.5 Known costs

- Everything in a cached cascade lags by up to `Interval − 1` frames: characters, doors, lifts, swaying foliage.
  With mask 8 that is 300-600 m away.
- **No gain while the camera turns.** By estimate (not measured in game), a turn of about 1° already moves the
  edge of the far cascade by more than the default slack, so every frame is then a redraw (plus the capture pass,
  one 2048² copy). The gain is for standing, walking and slow pans. Raising `FarCascadeSlack` trades this against
  smeared shadow edges at the rim of the cascade. The `cascade motion per frame` numbers in the log give the real
  figures.
- Reuse frames resample the depth once: shadow edges in the cached cascade can crawl by up to a texel between
  redraws, and a little more acne is possible on steep surfaces (`FarCascadeBias` is the knob; default 0).
- 16 MB of video memory per cached cascade at 2048².

## 3. Static/dynamic split across all cascades: not built, and why

The request was: cache static casters per cascade, draw only dynamic ones each frame, and snap the cascade
matrices to a world grid so the cache stays valid. What the recon says against doing that now:

1. **The game culls casters to its own cascade volumes.** A snapped, larger or differently oriented cascade needs
   casters the game never submits. We can only skip or redirect draws the game issues, not invent them.
2. **Overriding the matrices means patching every consumer**: the caster VS constants of thousands of draws, the
   per-draw `$Globals` of about 300 cascaded pixel programs, the single matrix of the 633 `*Sdw*` twins (which
   cascade a given object got is not labelled), the fog capture and PCSS, consistently within one frame across
   recording threads. One missed path means swimming shadows.
3. **The fit is view-dependent by design** (light-space perspective, turning with the camera). Replacing it with a
   stable orthographic fit changes the shadow resolution distribution the art was tuned for.
4. **The classifier is weak.** Only `BLENDWEIGHT` (characters) is certain. Doors, lifts and breakables share the
   rigid path with map pieces; wind shaders animate vertices; instanced casters hide their matrices in a vertex
   stream. Separating them needs transform tracking over time, which only the game can validate.

The premise "the sun never moves, so static shadows never change" is true in world space, but the game's shadow
maps are not in world space: they are refitted to the view every frame.

**The viable form** is the mechanism built here, extended (phase 2):

- Keep the game's matrices; bring a cached **static layer** into each frame by the same reprojection, and let
  dynamic casters draw on top (the merge is already order-independent and tested).
- Classify per draw with the table this build already keeps: a caster whose local-to-world matrix has not changed
  for several frames is static; skinned layouts, wind/ivy programs (found by reflecting the VS), instanced draws
  and anything that moved recently are dynamic; unknown = dynamic.
- Capture the static layer by replaying static draws into the cascade's cache target on redraw frames.
- Invalidate by coverage, as now. That limit does not go away: after a turn the cache lacks the newly visible
  region, so the static layer of a cascade must still be redrawn while turning (it can be spread, one cascade per
  frame, nearest first).

This build already logs what phase 2 needs to be judged (`FarCascadeStats=1`): draws and skinned draws per
cascade, how many followed casters agree / moved / are placed more than once, and how far each cascade moves per
frame in texels. If the "moved" count is high for non-skinned casters, or the motion per frame is large even when
walking straight, phase 2 would save little.

## 4. Keys

`dsr_shadow.ini`, section `[Shadow]`, all re-read about every 2 s (120 presents). Absent keys = defaults.

| Key | Default | Meaning |
|---|---|---|
| `FarCascadeCache` | 0 | 1 = cache the cascades in the mask. 0 = the shadow pass is exactly as before (the per-draw hook returns at once; cache textures are released) |
| `FarCascadeMask` | 8 | bit per atlas quadrant: 1 nearest, 2, 4, 8 farthest. 12 = the two far ones |
| `FarCascadeInterval` | 4 | frames from one redraw of a cached cascade to the next |
| `FarCascadeSlack` | 16 | cached texels the live cascade may reach past the cached edge before a forced redraw |
| `FarCascadeMaxScale` | 1.5 | largest texel-density change before a forced redraw |
| `FarCascadeBias` | 0 | depth bias on restored texels, in 1e-6 of the depth range |
| `FarCascadeStats` | 0 | 1 = log the `[suncache]` line with the cache off too (counters only, nothing is skipped) |

Menu: Shadows > "Far cascade cache" (Cache far sun cascades, Cached cascades, Redraw every N frames; advanced:
Edge slack, Max density change, Restore depth bias) and Developer > Shadows > "Far-cascade cache statistics".
`docs/menu-settings.md` has the rows (230 rows, 208 settings now).

Log, every 600 presents while the cache or the stats are on:

```
[suncache] N shadow passes: atlas draws/pass by cascade a/b/c/d (skinned ...); cache mask M interval I:
  reused r0/r1/r2/r3, redrawn u0/u1/u2/u3 (interval x, coverage y, ...), draws skipped S (s/pass),
  captures failed F; last reuse check by cascade (excess texels, scale): ...; origin: found in P passes,
  no majority in Q, new epochs E, casters followed K (checks agree A, moved M, placed more than once D);
  overlapping passes O, gaps G; cascade motion per frame (texels past the previous frame, avg/max): ...;
  light shift max (texels) ...
```

Profiler scopes: `suncache restore`, `suncache capture`.

## 5. Tests (all offline)

| Test | Result |
|---|---|
| `suncache_test` (maths + the two passes on a D24S8 atlas, with cascade matrices from the log) | 35/35 on the RTX 4060 Ti and on WARP |
| `suncache_sim` (the unmodified module against a simulated game: alternating deferred contexts, 4 cascades, shifting origin) | 28/28 on hardware and on WARP |
| `menu_harness_real` (real catalog) | 17/17 |
| `menu_harness` (stub catalog) | 68/71: the same 3 `preset.fog` 'Shafts' failures as before this change |
| Release build | no warnings in the new files |

What the two cache tests show:

- Same matrix: capture + restore returns the quadrant bit for bit (0 differing texels of 1 M); the other three
  quadrants are untouched; both passes leave the pipeline state as they found it.
- Logged frame A to logged frame B (same sun, camera turned, origin moved 3 m): 99.99 % of surface texels within
  half a texel of slope of the directly drawn depth; coverage differs on 0.1 % of covered texels (caster edges).
  Nothing is written where the cache has no data; the edge band inside the slack is filled.
- A logged pair from another area with a large view change is refused by the coverage / density check; a matrix
  with another sun direction is refused.
- Origin vote: 9 agreeing casters against 3 outliers are found; no 70 % majority or fewer than 5 agreeing are refused.
- Module simulation: camera still (reuse 15 of 21 frames, every frame equal to the every-frame reference);
  walking (reuse 30 of 40, surfaces 99.999 %); turning 3° per frame (no reuse, every frame exact); a moving and a
  skinned caster (reuse continues, the lag is visible as expected); sun change (redrawn in that very frame, exact);
  key written 0 (no draw dropped after the re-read); mask 12 over 448 frames (cascade 2 and 3 alternate).

What the tests do **not** cover: the real hook chain (shadow-scale viewport virtualisation, the sssr / reflect
target filters, the profiler), the game's real caster constants, and the picture.

## 6. Risks

1. **Origin vote on real data.** The simulation writes entry 0 of the matrix array exactly the way the module
   reads it, so it cannot show how the game fills it. Two ways it can be wrong:
   - entry 0 is not the transform of most rigid casters, or is unstable: no majority, the cache never engages
     (log: `no origin`, `no majority in N`). Harmless, no gain.
   - most rigid casters carry a CONSTANT entry 0 while the space really moves with the camera: the vote then
     agrees on "no shift", which is wrong, and reused depth slides with the camera by the distance walked since
     the last redraw. At interval 4 and mask 8 that is under a texel, so it would not be seen in normal use. It
     is caught by step A (cascade motion while walking) and by the freeze check in section 7; both come before
     the cache is judged.
2. **Restore pass in the real hook chain.** If it does not land, the far shadows vanish on reuse frames. This is
   the first thing to look at in game.
3. **Edge crawl / acne** in reused cascades (resampling). Knobs: interval, mask, bias.
4. **A command list that is recorded but never executed** would leave a capture that never happened. The gap rule
   and the next interval redraw bound it to a few frames; not seen offline.
5. **CPU cost per caster draw**: one map lookup; in the first draws of a pass also a 496-byte constant read.
   Not measured in game.
6. The profiler's `draws` column counts draws before the skip, so it does not drop on reuse frames. Read `ms`
   and `prims`.

## 7. Install and verify (lead; only after the user's OK, game closed)

1. Back up the installed DLL (md5 757f3aea):
   `copy "D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\dsr_dlaa.dll" "D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\dlaa-native\backup_2026-11-22\dsr_dlaa.pre_cascache_757f3aea.dll"`
2. Check `dlaa-native\.wt_cascache\bin\Release\dsr_dlaa.dll` is md5 `aa3cdd2914b7dc50af06efdc1c59a121`, copy it to
   the game root, check the md5 again there.
3. Back up `dsr_shadow.ini` (e.g. `backup_2026-11-22\dsr_shadow.pre_cascache.ini`). Leave it unchanged for the
   first start: without the new keys the DLL behaves as 757f3aea.
4. **Step A, statistics only.** Add `FarCascadeStats=1` under `[Shadow]`. At the heavy Burg view, read the
   `[suncache]` line:
   - draws per cascade: is the load in cascade 3, or in 2 as well?
   - `origin: found in N passes` should be nearly all passes;
   - `cascade motion per frame`: about 0 when standing. **Walking straight without turning, c0 must be clearly
     above zero.** Near zero while walking means the vote is reading a constant (risk 1): stop there and report.
5. **Step B, freeze check: the gate.** It proves the reprojection and the origin on the game's real matrices.
   `FarCascadeCache=1`, `FarCascadeInterval=100000`, `FarCascadeSlack=100000`, `FarCascadeMaxScale=1000`. Stand at
   an open view, then walk forward 20-30 m without turning: the far shadows are never redrawn and must stay glued
   to the geometry. If they slide along with the camera, the origin is wrong: set `FarCascadeCache=0` and report.
   Turning will smear the rim of the far cascade; that is the slack being off, not a fault. Also check that the
   far shadows are there at all (risk 2). Put the three keys back to their defaults afterwards.
6. **Step C, normal use.** `FarCascadeCache=1` (mask 8, interval 4, defaults otherwise). Look for: far shadows
   present and stable when standing and walking; no SSSR / GI / AO glitch on redraw frames (the capture pass binds
   its own target); log `reused` about 3 of 4 passes when standing, `redrawn (coverage ...)` while turning,
   `captures failed 0`, `no origin 0`.
7. **Profile.** `dsr_prof.ini` `Enabled=1`, `Every=120`; compare the `RT0 | DSV 4096x4096 f44` row (ms, prims) at
   the heavy view with `FarCascadeCache` 0 and 1, standing still. Rows `suncache restore` and `suncache capture`
   are the cost of the cache. If cascade 2 holds much of the load, try `FarCascadeMask=12`. Set the profiler back
   to `Enabled=0` afterwards.
8. Roll back: `FarCascadeCache=0` (live), or restore the backed-up DLL.

## 8. Files

- `dlaa-native/.wt_cascache/include/sun_cache.h`, `src/sun_cache.cpp`: the module (tracking, vote, decisions, keys, log)
- `include/sun_cache_math.h`: reprojection, coverage check, vote (shared with the tests)
- `include/sun_cache_passes.h`, `src/sun_cache_passes.cpp`, `include/sun_cache_shaders.h`: capture and restore passes
- `src/core.cpp` (skip path in `DrawCommon`, list-end hook, Present), `src/point_shadow.cpp` (`OnDraw` returns the
  skip; back-face replay gated), `src/shadow_scale.cpp` (cascade-end hook, `ShadowBound` reports the scale)
- `src/menu/menu_catalog.cpp`, `docs/menu-settings.md`: 7 rows
- `tools/suncache_test/suncache_test.cpp`, `suncache_sim.cpp`; CMake targets `suncache_test`, `suncache_sim`
  (output in `bin/test/Release`; run each with and without `warp`; `suncache_sim` takes a scratch folder first)
