# Undead Burg 40 fps (2026-11-22): investigation and fixes

Branch `burg40` (worktree `dlaa-native/.wt_burg40`), head `c42c416` (DLL source = `28c86fe`; the later commit only
touches a test tool), built on `sc-autoexp` f34197c (the installed DLL cc387ecd). New DLL: `dlaa-native/.wt_burg40/bin/Release/dsr_dlaa.dll`, md5 `fbf95aa8849f3c39bd76726c9d398dcb`,
3,458,048 bytes. **Not installed.** DLL only: no shader bundle and no ini change is needed to run it.

Source log: `burg_40fps_log_2026-11-22.txt` (profiler windows 144-191).

## 1. What the log shows

### 1.1 The `RT0 | DSV -` row: most likely the GPU waiting, and not one of our replays

The row jumps between about 0.5 ms and 5-6 ms, but the frame never gets longer or shorter with it:

| State (windows) | frame ms | "busy" | idle | `RT0 \| DSV -` | atlas | busy minus the row | frame minus that |
|---|---|---|---|---|---|---|---|
| 60 fps, lighter view (144-162) | 16.70 | 13.74 | 2.96 | 0.55 | 2.35 | 13.19 | 3.51 |
| cache mask 14, row high (175-182) | 25.75 | 21.98 | 3.77 | 5.63 | 5.39 | 16.35 | 9.40 |
| cache mask 14, row low (183) | 26.20 | 16.75 | 9.45 | 0.58 | 5.36 | 16.17 | 10.03 |
| cache mask 12, row low (184-185, 191) | 25.67 | 19.21 | 6.46 | 0.52 | 7.95 | 18.69 | 6.98 |
| cache mask 12, row high (186-190) | 25.79 | 23.82 | 1.97 | 5.11 | 7.93 | 18.71 | 7.08 |

- Every other row is the same to the digit between "row high" and "row low" (the camera was standing still: 9.8k
  draws, 13.39M primitives in every window).
- The row has 0 draws, 48 segments per frame, and nonsense pipeline statistics. Its label only means "no render
  target and no depth target bound". It has no `| UAV` suffix, so it is not a UAV pass.
- The RC voxel replay, the sun back-face replay and the point-cube replay cannot be in it: they run inside
  `prof::Suppress` during the game's shadow draws, so their GPU time is in the atlas row
  (`RT0 | DSV 4096x4096 f44`).
- How wait time gets there (prof.cpp before this change): a segment opens at every target bind, and
  `OnExecute` closed the immediate context's segment without a stamp. So whatever was open on the immediate
  context, typically a "nothing bound" segment the game opens when it unbinds between command lists, kept
  collecting time until the next command list's first stamp, including time in which the GPU had nothing to do
  because the next list was not submitted yet.

**Conclusion.**

- Certain: the row is not the RC voxel replay, not the back-face replay and not the point-cube replay (they are
  billed to the atlas row), and it does not make the frame longer.
- Likely, not proven: it is GPU idle time inside the frame (waiting for the next command list). The table alone
  cannot prove it. With the frame pinned near 25.7 ms, `idle` is simply frame minus busy, so 5 ms of real work in
  that row would produce the same numbers. What speaks for waiting: nothing else in the report changes when it
  appears, it has no draws, and section 1.2 shows the GPU has 7-10 ms per frame to spare in every one of these
  windows. It would also explain why it was 0.5 ms in earlier sessions (60 fps cap, or the wait landed after
  Present) and why it comes in stretches (where the wait lands depends on the phase between the game's frame loop
  and vsync).
- The new profiler rows (section 2.1) settle it in one capture; section 5 says what to compare.

### 1.2 The frame is not GPU-bound in this view

With the cache at mask 14 the GPU's actual work is 16.3 ms per frame, with mask 12 it is 18.7 ms. The frame takes
25.7 ms in both. Reverting 14 to 12 added 2.4 ms of GPU work and changed nothing, which is what was seen in game.
So 7-10 ms of every frame the GPU is waiting: **the limit is on the CPU side, or in the game's own frame pacing.**
The log cannot say which thread. What changed against the 60 fps views is the sun pass: 9.8k caster draws
instead of 2.8k, and every one of them goes through our draw hook and one constant-buffer write hook, whether the
far-cascade cache then drops it or not (that also explains why the cache mask made no difference to the frame).

Why the hook path is the prime suspect. **None of this is measured in game yet**:

1. Code: every caster draw took global locks shared by all recording threads: `g_contextMutex` on every hooked
   call (draw, Map, Unmap: three per draw), `g_constantWriteMutex` twice per constant write with two map-node
   allocations per Map/Unmap pair, `shadow::g_mutex` three times, `vol::g_mutex` once, `g_rsMutex` once per
   back-face replay.
2. Code plus log: the sun pass is recorded by one context at a time. `sun_cache.cpp` `OpenRun` counts an
   "overlapping pass" whenever a context starts a shadow pass while another context's pass is still open, and the
   game's log shows `overlapping passes 0` in every status line. So the 9.8k draws cost
   9.8k x (game + hooks + D3D) one after another, not spread over four threads. (Whether other passes are
   recorded at the same time on other threads, and so fight for the same locks, is not known.)
3. Offline (section 4): a stand-in that records 10k caster draws on one thread takes 0.56 ms per frame with no
   mod DLL, 6.4 ms with the installed DLL when the casters are one-sided and 12.0-12.5 ms when each gets a
   back-face replay. That is 0.59 us and 1.17 us of hook time per draw. Applied to this view (7743 draws without a
   replay, 2062 with one) it is about 7 ms per frame, before any lock contention and before the game's own work.

### 1.3 Why 9.8k shadow draws, and what the 8 ms are

`[suncache]` stats, per pass: cascade 0/1/2/3 = 1314 / 2309 / 2981 / 3201 caster draws (sum 9805), of them
skinned 87 / 110 / 110 / 110. The shadow reach is 600 m (splits 0 / 60 / 150 / 300 / 600 m), the game culls
casters per cascade by frustum and draw groups only, and this view has the Burg and the Parish in the far slices.
The skinned casters (the dragon among them) are 4% of the draws; they are not what makes the pass expensive.

What the atlas row pays for is executed draw calls, not pixels (overdraw column 0.2-0.5, depth only):

| Part | Draws executed per frame (mask 12) | ms |
|---|---|---|
| Cascade 0: 1314 game + 726 back-face replays | 2040 | about 1.9 (estimated at the cascade 1 rate) |
| Cascade 1: 2309 game + 1336 back-face replays | 3645 | **3.4, measured**: mask 14 redraws it 1 frame in 4 and the row falls from 7.93 to 5.39 ms, so 0.93 us per executed draw |
| Cascades 2+3: redrawn 1 frame in 4, no back faces (SunTwoSidedCascades=3) | 1545 | about 1.4 |
| Rest: RC voxel replays (about 306 per frame at stride 32), clears | | about 1.2 |

- Back-face replays are 2062 of 7230 executed draws (29%), about 2 ms. They are already skipped on cache reuse
  frames (`OnDrawReplays`, `if (!skipped)`); cascades 2 and 3 have none at mask 3.
- RC voxel replays run on reuse frames too (by design: they draw into the voxel grid, not the atlas). At
  9805 draws and stride 32 that is about 306 replays per frame, against 55 in the view the stride was tuned in. Their
  GPU cost is inside the atlas row and cannot be read from this log; from the earlier `Replay=0` test (0.5 ms for
  about 88 replays) it would be about 1.7 ms. Estimate, not measurement.
- A replay budget by primitive count was not built: the row it was meant to fix is not the replay, skinned
  casters are already skipped (`SkipSkinned=1`), and the draw hook does not see index counts.
- Skipping far cascades in the RC replay (`[RCTrace] CascadeMask=7`) is not provably lossless: the clipmap reaches
  128-144 m per axis (222 m at the corners), cascade 3 starts at 300 m, but its caster volume extends toward the
  sun and can pass through the clipmap with a low sun or a steep view. Left as an ini experiment, default
  unchanged.

## 2. What changed

### 2.1 Profiler (task 1): the next capture separates waiting from work

- Stamps around `ExecuteCommandList`: `(between lists: immediate context, GPU waits for the CPU here)` and
  `(list start: before its first target bind)`.
- Target labels bound on the immediate context itself end in ` [imm]`. `RT0 | DSV -` without `[imm]` is inside a
  command list; if that one is ever large, something real runs there.
- A `wait rows:` line sums the three places the GPU can only be waiting, and prints the work that is left.
- New column `maxseg`: the longest single segment of a row.
- `[Prof] Cpu=1` (default 1, only while `Enabled=1`): `[prof] cpu` lines, once for the frames between GPU windows
  and once for the frames inside one (the GPU window itself adds a lock and a state read per draw: offline 1.0-1.1
  against 0.5-0.6 us per draw):
  - frame period, time blocked in Present, time inside `ExecuteCommandList`;
  - draw hooks: count, total ms, of it original D3D draw calls, mod code per draw in us, replays by kind, Map /
    Unmap / UpdateSubresource hook time;
  - sun pass recording per cascade: draws, wall-clock span from first to last draw, us per draw.
- `[Prof] ReplayScopes` (default 0): bit 0 gives each RC voxel replay its own row (`ours: rc voxel replay`), bit 1
  each sun back-face replay. Two GPU queries per replay, so for measuring only.

### 2.2 Per-draw hook path: fewer locks, same output (always on, no key)

| Was | Now |
|---|---|
| `OriginalContextFunctions`: global mutex + map lookup + struct copy on every hooked call | per-thread copy of the table, refreshed when the table changes |
| constant-buffer capture: one mutex, twice per write, two node allocations per pair, `QueryInterface` in Unmap | `include/constant_capture.h`: 64 copy shards by buffer, 32 pending-map shards by context, no allocation, no `QueryInterface` in Unmap |
| `shadow::ShadowBound`: global mutex, three times per draw | read without the lock by the thread that owns the context; asked once per draw |
| `vol::OnDraw`: global mutex on every draw | no lock for draws that record nothing (shadow casters, pre-pass, post) |
| `UpdateSubresource` hook: heap copy of every constant buffer | copy only when the jitter patch can apply (DLAA on) |

### 2.3 `[PointShadow] SunTwoSidedFused` (live, default 0)

- 0: as before. The game's draw (CULL_BACK), plus a replay with a CULL_FRONT state and a GS.
- 1: one draw. The game's own rasterizer state, and a GS that passes every triangle through and emits every
  triangle within `SunTwoSidedMaxDistance` a second time with two vertices swapped. The rasterizer's own back-face
  test keeps exactly one of the pair, so the rasterized set is the game's front faces plus the back faces within
  the cut: the same set as the two draws, with no facing test in the shader.
- 2: the same, and the GS stays bound from one caster to the next. `pshadow::OnDraw`, which every draw passes
  before it is issued, takes it off before any draw that is not a fused caster. The test is the GS actually bound
  on the context, not a remembered flag.

Alpha-tested casters (a PS is bound) and casters the game draws with another cull mode are left exactly as before
in all modes.

### 2.4 `[RCTrace] ReplayMaxPerFrame` (live, default 0 = off)

Upper bound for replays per frame. The stride in use becomes ceil(caster draws last frame / budget), never below
`ReplayStride`, in steps of 8 with hysteresis (`include/rc_replay_budget.h`). Every caster is still replayed once
per stride frames; occupancy persists between replays, so the only effect is that bricks that scroll into the
clipmap fill more slowly in very heavy views (stride 80 instead of 32 in this view at a budget of 128). That is
why it is off by default. The `[rctrace] replay` line now prints the stride in use.

### 2.5 Menu

New rows in `src/menu/menu_catalog.cpp` and `docs/menu-settings.md`: `pshadow.SunTwoSidedFused` (0..2),
`rct.ReplayMaxPerFrame`, `prof.Cpu`, `prof.ReplayScopes`. `include/menu_schema.h` holds no per-key data and is
unchanged.

## 3. Keys and defaults

| File | Key | Default | Suggested for the test | Applied |
|---|---|---|---|---|
| `dsr_pointshadow.ini` `[PointShadow]` | `SunTwoSidedFused` | 0 | 2 | live, about 2 s |
| `dsr_rc_trace.ini` `[RCTrace]` | `ReplayMaxPerFrame` | 0 | 128 | live, about 2 s, while GI runs |
| `dsr_prof.ini` `[Prof]` | `Cpu` | 1 | 1 | live |
| `dsr_prof.ini` `[Prof]` | `ReplayScopes` | 0 | 0 (1 for three windows if the RC replay cost is wanted) | live |

With no ini change the new DLL renders what cc387ecd renders; only the lock changes and the profiler are active.

## 4. Offline tests and measurements

| Test | Result |
|---|---|
| `burg40_test` (new): replay budget logic; sharded constant capture against the old single-mutex code, 6 threads x 20000 writes; fused draw against game draw + replay, 6 scenes (perspective and orthographic light, LESS and GREATER, sky dome beyond the cut, slivers, triangles through the light's near plane) | 55/55 on the RTX 4060 Ti and on WARP. Hardware: 0 texels differ. WARP: the replay's back-facing triangles come out up to 81 steps of 2^-24 away from the same triangles wound the other way, whichever two vertices are swapped; bound set to 128 steps there |
| `burg40_fakegame` (new): the built DLL, loaded through the proxy `d3d11.dll`, hooked into a stand-in that records four cascades on deferred contexts (4 threads, or `serial`), with alpha-tested and CULL_NONE casters mixed in and another pass after the casters on the same context; switches `SunTwoSidedFused` 0, 1, 2 live | 19/19 threaded and serial: atlas identical in all three modes, the following pass unchanged, threaded == serial, profiler rows and CPU lines present, every query resolved. With the GS restore removed on purpose it fails (26855 texels and the following pass differ), so the checks see a leak |
| `suncache_test`, `suncache_sim` | 35/35 and 28/28, hardware and WARP |
| `rc_harness --fl12_1` | 59,563,168 checks, 0 failed (no shader changed) |
| `menu_harness_real` | 17/17 |
| `menu_harness` (stub) | 68/71: the known three `preset.fog` 'Shafts' failures |

Stand-in timings: time to record 10k caster draws per frame (4 cascades x 2500 draws, 24 small triangles each,
one constant write per draw), profiler off, RTX 4060 Ti. Another game was running on the same GPU during these
runs, so the GPU row is indicative:

| ms per frame | no mod DLL | installed cc387ecd | new, Fused=0 | new, Fused=1 | new, Fused=2 |
|---|---|---|---|---|---|
| Recording, one thread, one-sided casters (`SunTwoSided=0`) | 0.56 | 6.4-6.5 | 3.6 | | |
| Recording, one thread, every caster two-sided | 0.56 | 12.0-12.5 | 9.7 | 9.1 | 4.4 |
| Recording, 4 threads at once, one-sided casters (wall) | 0.47 | 9.0-9.2 | 2.3 | | |
| Recording, 4 threads at once, every caster two-sided (wall) | 0.47 | 9.1-9.6 | 3.3-3.6 | 3.1-3.3 | 2.6 |
| Atlas row on the GPU (profiler) | | not measured | 9.3-10.4 | 9.2-10.0 | 0.6 |

- Hook time per caster draw on one thread: installed 0.59 us (one-sided) and 1.17 us (with a replay); new 0.30 us,
  0.91 us with the replay, 0.38 us fused with the GS kept bound.
- With the installed DLL four threads recording at once are slower than one thread doing all of it (9.1 against
  6.4 ms): the global locks. With the new DLL four threads are faster than one, as they should be.
- The GPU row shows what the back-face replay costs: not the second draw but binding and unbinding a geometry
  shader around it, about 1 us per caster on this driver. Mode 1 keeps that; mode 2 removes it while casters
  follow each other.

Scaled to the Burg view (7743 draws without a replay, 2062 with one), hook time on the sun pass alone, one thread,
nothing else contending: installed about 7.0 ms, new about 4.2 ms, new with `SunTwoSidedFused=2` about 3.1 ms.
These are estimates from a stand-in whose casters are trivial; the game's own per-draw work is not in them.

Limits of these estimates:

- **Whether this reaches 60 fps in this view is not known.** The frame has to lose 9 ms. The hook changes give
  3-4 ms on the recording side if nothing contends (more if other passes were fighting for the same locks), and
  0.30 us per draw of hook time is still there afterwards. How much of the rest is the game's own caster
  submission is what the new CPU lines show.
- The atlas-row gain of mode 2 (about 2 ms if every replay's GS bind disappears) needs runs of two-sided casters.
  A caster that is not fused takes the GS off again, and the log has many of them: of the 5170 sun draws issued
  per frame, about 1790 use CULL_NONE and about 280 have a PS bound. If the game interleaves them with the
  CULL_BACK casters, mode 2 falls back toward mode 1, which gains recording time but nothing on the GPU (in the
  stand-in, with every 7th and 11th caster of the other kinds, the GS was bound 23600 times for 93600 fused
  draws). The `[pshadow] status` line prints `fused two-sided draws N with M GS binds`; that ratio decides it.
  If M is close to N, the next step would be to keep the GS bound across CULL_NONE casters too (drawing a
  two-sided caster's triangles twice changes no depth value), which was not built.
- `ReplayMaxPerFrame=128`: about 0.7 ms of the atlas row, extrapolated from the old `Replay=0` test.

Not exercised offline: the RC replay changes (RC needs the game's TAA pass to initialise; the budget logic itself
is unit-tested), and the far-cascade cache together with the fused modes (the cache did not engage in the
stand-in; its own passes set their GS explicitly and pass `OnDraw`'s guard).

## 5. In-game check

Install (lead, with the user's OK, game closed):

1. Back up the installed DLL: copy game-root `dsr_dlaa.dll` (md5 cc387ecd709b50b903abec15dd40914f) to
   `dlaa-native/backup_2026-11-22/dsr_dlaa.pre_burg40_cc387ecd.dll`.
2. Copy `dlaa-native/.wt_burg40/bin/Release/dsr_dlaa.dll` to the game root; check md5 fbf95aa8849f3c39bd76726c9d398dcb.
3. No other file changes. Rollback = copy the backup back.

Capture. Stand at the same spot, same view toward the castle and bridge, do not move the camera. Each step at
least 8 profiler windows (about 20 s at `Every=120`).

| Step | Settings | Read |
|---|---|---|
| A. New DLL, old behaviour | `dsr_prof.ini`: `Enabled=1`, `Frames=32`, `Every=120`, `Cpu=1`, `ReplayScopes=0`. `dsr_shadow.ini`: `FarCascadeStats=1` (to confirm it is the 9.8k view), cache as now (mask 12). Fused 0, budget 0 | fps. `[prof] wait rows:` line and the rows `(between lists...)`, `RT0 \| DSV - [imm]`, `RT0 \| DSV -`. `[prof] cpu between GPU windows`: frame period, blocked in Present, `draw hooks` (us per draw of mod code), `sun pass recording by cascade` (span ms and us per draw) |
| B. Fused | `dsr_pointshadow.ini`: `SunTwoSidedFused=2`; wait for `[pshadow] SunTwoSidedFused 2` in the log | Atlas row ms, recording spans of cascades 0 and 1, fps, and in the `[pshadow] status` line `fused two-sided draws N with M GS binds` (M far below N = long runs, the GPU gain is there; M close to N = the game interleaves other casters). Look at shadows near the player: thin walls and the known leak spots still closed, no scene-wide shadow from the sky, foliage shadows unchanged. Flip to 0 and back to compare |
| C. Replay budget | `dsr_rc_trace.ini`: `ReplayMaxPerFrame=128`; wait for `replay (live): ... max per frame 128` | Atlas row ms. GI while walking into new areas |
| D. Optional | `ReplayScopes=1` for three windows, then 0. `FarCascadeMask=14` for three windows | `ours: rc voxel replay` row; whether mask 14 now moves the frame time |

Afterwards `dsr_prof.ini` `Enabled=0`, `FarCascadeStats=0`.

How to read step A (the `wait rows` total is frame minus work by construction, so it proves nothing by itself;
these comparisons can fail):

- Section 1.1 holds if the 5 ms shows up in `(between lists ...)` or in a `[imm]` row with 0 in the `draws` and
  `disp` columns, and `RT0 | DSV -` without `[imm]` stays small. If the time is in `RT0 | DSV -` without `[imm]`,
  or in a row that has dispatches, it is work inside a command list and section 1.1 is wrong.
- `maxseg` of the wait row: one long segment per frame (close to the row's ms) means the GPU waits once, before
  one late list; many small ones mean it trickles.
- CPU side, same frames: frame period minus `inside ExecuteCommandList` minus `blocked in Present` is the render
  thread's own time between lists. If that is about the size of the wait rows, the render thread is what the GPU
  waits for. Then compare it with the summed `sun pass recording` spans:
  - spans add up to most of it, and `mod code` us per draw is a large part of the span's us per draw: our hooks
    (expect the new DLL to have moved fps already);
  - spans add up to most of it, `mod code` is small next to the span per draw: the game's own caster submission.
    Then only fewer caster draws help (shadow reach, or the static bake idea), not our hooks;
  - spans are small: not the sun pass. Look at `runs/frame` (more than 1 per cascade means the cascade is recorded
    in pieces) and at `blocked in Present`; if that is large it is frame pacing (`ForceVsync`, the game's limiter).

## 6. Risks

- The lock changes rest on two assumptions that hold for D3D11 deferred contexts and held in the stand-in on four
  threads, but are unverified in the game: a context is used by one thread at a time, and a buffer is unmapped on
  the context it was mapped on. If the game broke the second one, the CPU copy of that constant buffer would go
  stale (wrong fog colour or cache origin, not a crash).
- `SunTwoSidedFused` 1 and 2 put the game's front faces through the same GS input signature the back-face replay
  already uses, so a caster program that linked for the replay links here. A program that did not link would so
  far have lost only its back faces and would now lose the whole caster. Depth equality is proven on the 4060 Ti;
  on WARP it is within 5e-6 of the depth range; other vendors are untested.
- Mode 2 relies on every draw passing `pshadow::OnDraw` (all seven draw entry points are hooked). A draw that
  reached the context some other way with the GS still bound would render wrong. Mode 1 does not have this
  exposure and is the fallback.
- `ReplayMaxPerFrame`: slower voxel fill in very heavy views while moving.
- Profiler: report format changed (new column, new rows, `[imm]` labels). `Cpu=1` costs about 0.1 us per draw
  while the profiler is enabled; nothing when it is off.

## 7. Notes

- The commit ends with `Co-Authored-By: Claude Fable 5.2`, the attribution this session is configured with, not the
  `Claude Opus 5.5` line from the task text.
- Offline GPU runs shared the GPU with another running game (not DSR). DSR was not running and nothing in the game
  root was written.
- Files: `include/constant_capture.h`, `include/rc_replay_budget.h`, `include/sun_two_sided_gs.h`,
  `tools/burg40_test/burg40_test.cpp`, `tools/burg40_test/fake_game.cpp` (targets `burg40_test`,
  `burg40_fakegame`, output `bin/test/Release`; the stand-in must run in a scratch folder with the DLLs copied next
  to it, see its header).

---

# Round 2 (2026-11-23): in-game results with fbf95aa8, and the next cut of our hook cost

New DLL: `dlaa-native/.wt_burg40/release/dsr_dlaa_1a8c5187.dll`, md5 `1a8c5187ebcb4739b4896f06345f4b82`, branch
`burg40` commit `7a8c18f`. The previously tested build is kept next to it as `release/dsr_dlaa_fbf95aa8.dll`
(md5 fbf95aa8849f3c39bd76726c9d398dcb). **Not installed.** No new ini keys.

## R2.1 What the in-game capture settled (fbf95aa8, same Burg view)

- Frame period 18.6-21.8 ms (was 25.7 with cc387ecd): the lock changes were worth about 5 ms of frame time.
- Section 1.1 holds: the between-lists row is 0.03 ms and `RT0 | DSV -` inside lists is 0.5 ms. The waiting is
  in `RT0 | DSV - [imm]`.
- With `SunTwoSidedFused=2` the atlas row fell from 7.2 to 4.5 ms (1.14M fused draws with 150.6k GS binds per 600
  frames: runs of about 7.5 casters, so the GPU gain is real) and GPU work to 15.8 ms, but the frame stayed at about
  20 ms: **CPU-bound**.
- The sun pass is recorded one cascade after another (1 run per cascade per frame), 2.8 / 3.3 / 4.2 / 4.5 ms, about
  14.8 ms of a 20 ms frame, at 1.4-2.1 us per draw. Dropped draws (cascades 2 and 3 on reuse frames) cost almost
  as much as drawn ones: the game still submits them.
- Our share of that, from the same lines: draw hook 0.36 us per draw including replays (rc voxel replay 226 per
  frame at 4.3 us each, back-face 1.9k at 0.16 us), Map 0.15 us, Unmap 0.16 us. About 0.1-0.15 us per draw of this
  is the CPU timers themselves (eight clock reads per draw), so the profiler with `Cpu=1` makes the frame about
  1.5 ms slower than normal play. **Judge fps with `dsr_prof.ini Enabled=0`.**

### The `[imm]` wait row with maxseg 15-22 ms

`RT0 | DSV - [imm]` averages 1.5-3 ms per frame over 2.1-2.2 segments per frame, but its longest segment is
15-22 ms, a whole frame. So the GPU does not wait a little every frame: about one frame in seven it sits for a full
frame period after the game's unbind on the immediate context, before the first command list arrives. That is what
a renderer 3-4 ms slower than the display looks like through a present queue: the queue drains a little each
frame, and when it is empty the GPU has nothing for one whole frame (the CPU lines show the same thing from the
other side: frame period average 20.3 ms, maximum 37 ms). This reading is an inference from those numbers, not a
separate measurement. It is not a stall in our code; it goes away when the frame fits in 16.7 ms.

## R2.2 Where our hook time went (stand-in, stage by stage)

Hook stages were switched off one at a time in a scratch build and the stand-in re-run (10k one-sided caster draws
on one thread; ns per draw, fbf95aa8 plus the new constant capture):

| Stage | ns per draw |
|---|---|
| Hook entry and exit, nothing else (all three hooks returning at once) | 49 |
| Map + Unmap hooks | 45 (was about 120 in fbf95aa8) |
| lights + ao probe | 8 |
| `vol::OnDraw` | 18 |
| dof + tonemap draw scopes | 17 |
| reflect draw scope | 24 |
| `pshadow::OnDraw`: ShadowBound + cascade timer 20, far-cascade cache (off here) 3, SunBackFaces 43 (RSGetState, GetDesc, a counter), RC / scene callbacks 11, rest 9 | 86 |
| `IsTaaBound` | about 0 |

State queries (`PSGetShader` and the like) turned out to be cheap on a deferred context (a few ns each); the cost
was locks, table walks and setting up records that are then not used.

## R2.3 Changes (all always on, same output)

| Was | Now |
|---|---|
| Pending Map: a mutex and a vector scan in a shard per context | a per-context record claimed once, remembered per thread, one uncontended flag; still correct when a context changes threads between Map and Unmap (tested) |
| Copy at Unmap: shard mutex + hash lookup + copy | the buffer's slot remembered per thread; flag + copy |
| `QueryInterface` + `Release` on every Map and UpdateSubresource | `GetType` and a cast; compared with `QueryInterface` on the first 256 buffers, with a permanent fallback if they ever differ |
| `reflect::OnUnmap`: a global lock on every Unmap of every thread | a per-context-shard counter first; the lock only when a map of that shard is pending |
| `ReflectionBound` / `NoteReflectionBound`: table walk on every draw and every target bind | a counter first (no reflection pass being recorded anywhere = nothing to do) |
| `vol::OnDraw`: shader record built before the "nothing to record" test | for draws without a pixel shader the test comes first |
| shadow_scale `Get`: a global lock on every hooked bind / viewport call | per-thread copy of the table |
| RC voxel replay: five hooked target / viewport calls per replay, each through the SSSR / RC / PCSS / cache / scale filters | the unhooked calls (`shadow::RawSet...`): hardware viewports saved and put back as they were, so the filters' state is untouched and correct |

Not done, with the reason:

- State tracking from Set hooks instead of Get calls: the Gets measured at a few ns; a tracked copy can go stale
  (ClearState, FinishCommandList, state restored by ExecuteCommandList) and a stale cull mode or pixel shader would
  change which casters get back faces.
- Skipping the scopes / modules for sun-pass draws wholesale: about 40 ns per draw left there, but each skip needs
  its own proof; the cheap exact ones are in.
- More for the draws the cache drops: they already leave the hook right after the cache's decision; what they
  still pay is the common prelude above and the constant write. Not submitting their Map/Unmap to D3D at all (a
  scratch buffer on reuse frames) would save part of the game's own cost, but a later draw or the RC replay may
  read that buffer. Behaviour change, not built.

## R2.4 Measured before and after

Stand-in, time to record 10k caster draws per frame, profiler off, RTX 4060 Ti (ms per frame; per-draw hook cost in
us = (value - 0.56) / 10k):

| | no mod DLL | cc387ecd | fbf95aa8 | 1a8c5187 |
|---|---|---|---|---|
| One thread, one-sided casters | 0.56 | 6.5 (0.60 us) | 3.6-3.8 (0.31 us) | 2.7 (0.21 us) |
| One thread, two-sided, Fused=2 | 0.56 | n/a | 4.1 (0.35 us) | 3.0 (0.24 us) |
| One thread, two-sided, Fused=1 | 0.56 | n/a | 10.0 | 5.1 |
| One thread, two-sided, Fused=0 | 0.56 | 12.5 (1.19 us) | 10.4 (0.98 us) | 8.2 (0.77 us) |
| Four threads, one-sided (wall) | 0.47 | 8.6 | 2.3 | 1.8 |

The RC replay's CPU cost cannot be measured in the stand-in (RC does not start without the game's TAA pass).

Expected in game (estimate): about 0.1 us per draw and per constant write less, so about 1-1.5 ms of the 14.8 ms sun
pass, plus the RC replay calls (about 0.3 ms at 94 replays per frame). That is 20 ms toward 18.5 ms with the profiler
on; it does not reach 16.7 ms by itself. What is left on that thread is mostly the game's own submission of 9.4k
caster draws (about 1 us each), which no hook change removes.

Tests with 1a8c5187: `burg40_test` 62/62 (hardware and WARP; seven new constant-capture checks),
`burg40_fakegame` 19/19 threaded and serial, `suncache_test` 35/35 and `suncache_sim` 28/28 on both,
`menu_harness_real` 17/17, `menu_harness` 68/71 (the known three). `rc_harness` was not re-run: no shader and
nothing it compiles changed since its 59.5M-check pass.

## R2.5 The weak-GI reports

- **Hook changes:** audited every always-on change against what RC / rcmerge / rctrace read (lit sample and its
  constant copy, light-buffer writes, TAA capture constants, scene-draw callback, caster replay, composite binds).
  Found nothing that differs from f34197c. The lead's A/B then showed the same weak bounce with cc387ecd.
- **FarCascadeCache and GI: not found, not fixed.** RC itself reads neither the shadow atlas nor any cascade
  matrix (inject takes scene colour, depth and the G-buffer; the sun term for unseen voxels is traced in the voxel
  grid). And the log of the A/B session says RC's output did not change at the toggle: same view (ray count
  147467 before and after), cache switched off at about frame 8700:

  | `[rcmerge] stats` | frame 8520 (cache on) | frame 8760 (off) | frame 9000 (off) |
  |---|---|---|---|
  | E mean | 0.0126, 0.0106, 0.0085 | 0.0125, 0.0106, 0.0085 | 0.0125, 0.0106, 0.0085 |
  | V mean | 0.7711 | 0.7711 | 0.7713 |
  | E' at (0.25, 0.75) | 0.199, 0.085, 0.063 | 0.187, 0.086, 0.065 | 0.188, 0.083, 0.062 |
  | lit-shader binds per 240 frames | 1680 | 1680 | 1680 |

  So the gathered bounce that is bound for the lit shaders is the same with the cache on and off, 300 frames after
  the switch as well. What the user saw change must come after that: in what the patched lit shader does with
  its sun-shadow sample when the far quadrants hold restored depth, or it was a change of view (the stats show a
  new view from frame 9240). I did not change the cache and there is no failing test, because there is nothing
  yet to reproduce.
- To pin it down in game, same spot, camera still, `[RC] Diagnostics=1`:
  1. Toggle `FarCascadeCache` 1 / 0 / 1 with 10 s each, a screenshot in each state; then the same with the RC
     gather view (Page Down to view 6). If view 6 does not change but the normal view does, it is the lit shader's
     side.
  2. Cache on with `FarCascadeInterval=1` (cache passes run, nothing is reused), and with `FarCascadeMask=8` and
     `=4`: which cascade, and whether reuse or the mere presence of the passes matters.
  3. `[Shadows] PCSS=0` and `Debug=1` in both cache states (the PCSS path samples the atlas with its own radius).

## R2.6 In-game check for 1a8c5187

Back up whatever is installed (cc387ecd at the time of writing), copy `release/dsr_dlaa_1a8c5187.dll` to the game
root as `dsr_dlaa.dll`, check the md5. Settings as agreed (Fused=2, ReplayMaxPerFrame=128, cache on, mask 12).

1. Profiler off: fps at the Burg view, against fbf95aa8 with the same settings.
2. Profiler on (`Every=120`, `Cpu=1`), 8 windows: frame period; `draw hooks ... us/draw`; Map and Unmap ms;
   `rc voxel N x ms`; the cascade spans. Expect Map + Unmap near 1.5-2 ms (was 4.5), rc voxel near 0.1-0.2 ms for
   about 94 replays, spans down by about 1 ms in total.
3. GI and shadows by eye as before. The RC replay now binds its targets through the unhooked calls: if that went
   wrong, the `[rctrace] replay` line would still count replays but voxel hits would fall as you walk into new
   areas.

Risks added in this round: the buffer cast (guarded by the 256-buffer comparison), per-thread remembered pointers in
the constant capture (slots and context records are never freed, so they cannot dangle), and the RC replay's raw
binds (identical GPU state by construction, but not exercised offline).
