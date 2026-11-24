# rc_harness: offline D3D11 tests for the Split RC shaders

`rc_harness.exe` is a headless console program. It checks the Split Radiance Cascades HLSL in `shaders/rc/`
without the game. It:

- creates a D3D11 device;
- compiles the shaders at runtime with `D3DCompile`, using the same flags as `shaders/rc/compile.py`
  (`cs_5_0`, `/O3`, `/WX`);
- runs compute dispatches on synthetic inputs;
- reads the results back and compares them with a C++ mirror.

The reference is the PTDE implementation (branch `ptde-split-rc`) together with `docs/rc-contract.md`.

It never touches the game folder and never starts the game.

## Build

Use the CMake that ships with VS 2022:
`C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`.

From `dlaa-native/`:

```
cmake -S tools/rc_harness -B tools/rc_harness/build -G "Visual Studio 17 2022" -A x64
cmake --build tools/rc_harness/build --config Release
```

This is a standalone project. The top-level DSRDLAA build does not include it. The `build/` folder is git-ignored.

## Run

```
tools/rc_harness/build/bin/rc_harness.exe [options]
```

| Option | Meaning |
|---|---|
| `--warp` | Force the WARP software rasterizer. By default the harness picks the hardware adapter with the most VRAM, and falls back to WARP only if there is none |
| `--fl11_1` | Allow feature level 11_1. The default is 11_0, which allows 8 CS UAVs, the conservative limit the contract assumes |
| `--fl12_1` | Allow feature level up to 12_1 (the game's device) |
| `--filter <s>` | Run only the suites whose name contains `s` |
| `--rc-dir <dir>` | Test the shaders in another directory instead of `shaders/rc`. Use this to try a patched copy without touching the real files |
| `--allow-skip` | Exit 0 even if required suites SKIP (useful before the probe-core files land) |
| `--verbose` | Print every passing check |
| `--list` | List the suites |

The harness finds the shaders through the path compiled into the exe (`RC_HARNESS_DEFAULT_ROOT`). If you move
the exe, pass `--root <tools/rc_harness>`.

Exit code 0 means every suite PASSed. Optional TODO suites are ignored. A required suite that SKIPs (shader
file missing) fails the run unless you pass `--allow-skip`. The run ends with a per-suite summary table.

## Suites

| Suite | Needs | What it checks |
|---|---|---|
| `contract` | CPU only | Formulas in `rc-contract.md`, against an independent derivation (see below) |
| `mirror` | CPU only | Port of PTDE's `rcMirrorTests`, which validates the C++ mirror itself (see below) |
| `selftest-parity` | GPU | Harness plumbing: compile, dispatch, readback and compare. Runs `shaders/rc_parity.hlsl` against `shaders/ref/rc_common_ref.hlsl`, a harness-local HLSL port of PTDE's GLSL. It says nothing about the real shaders |
| `parity` | `rc_common.hlsl` | Real `rc_common.hlsl` against the C++ mirror (see below) |
| `selftest-scene` | GPU | The analytic scene is self-consistent and its textures round-trip (see below) |
| `fixture-d24` / `fixture-d32` | `rc_probes.hlsl`, `rc_frame.hlsl`, `rc_table.hlsl` | Port of PTDE's `rcGpuTests` probe fixture (see below). `d24` binds depth as the contract does; `d32` binds it as D32_FLOAT / R32_FLOAT |
| `touch` | `rc_probes.hlsl` | Deterministic single-thread white-box cases of `touch()` (see below) |
| `lifetime` | `rc_probes.hlsl`, `rc_frame.hlsl`, `rc_table.hlsl` | White-box `CSLifetime` on hand-built tables: expiry and re-insert per cascade, pressure on/off at the lifetime edge, a full chain (32 foreign slots), the long-chain counter 48 (7 / 8 / 31 steps), duplicate keys in one thread group and 600 groups apart |
| `churn` | same | 3000 fixture frames in 300-frame phases (walk, stand, sprint, turn, walk + turn) with empty (sky-only) stretches at 1–100 and 1501–1600. Every 25 frames, after lifetime and at end of frame: table / free-stack / probe invariants, no duplicates, no leaked slots, counters 48 / 49 |
| `deposit-merge` | `rc_merge.hlsl` (+ tracer files for e2e) | `CSMerge` white-box (trilinear parent weights, CountWeight, missing parent, 8-frame decay, bit-exact against a CPU mirror), then end to end (`docs/rc-merge-integration.md` §3.1–3.2): real `CSDeposit` through the voxel tracer into voxel emitter shells, then `CSMerge`. An emitter at 0.5 and 0.9 of interval k = 0..3 lands in cascade k, the chain below holds pass-through only, merged c0 = emitter radiance with V = 0; an occluder in c0's interval blocks an emitter in interval 2 and an injected c1 parent, and both arrive once it is removed |
| `tracer-lights` | `rc_voxel.hlsl` | `CSLightList` over synthetic t16/t17/t18 with garbage in unreferenced slots: the list is exactly the referenced, sane lights, each once (plus overflow and empty cases) |
| `tracer-clipmap` | `rc_voxel*.hlsl` | Clipmap origins (snap 8, ±1e4 m) against a double mirror, occupancy/radiance addressing and oct6 parity, `rcVoxLocal` at 1e4 m, `CSVoxelClear` toroidal scroll (newly exposed slabs cleared, the rest kept) over 4 moves including a 40 m jump |
| `tracer-march` | `rc_trace.hlsl` | `rcVoxelMarch`: exact single-level DDA comparison, analytic solids at all levels (no pass-through, tSelf, left/exhausted), step budget, negative control |
| `tracer-screen` | `rc_trace*.hlsl` | Hi-Z build (odd sizes, character mask), `rcScreenMarch` against a brute-force depth reference (thickness heuristic, HANDOFF on budget/off-screen), `rcTraceRay` colour on screen hits and voxel continuation for off-screen boxes |
| `tracer-deposit` | `rc_trace_passes.hlsl` | `CSDeposit` (sky, scene, Voxels=0): counter identities rays = screen + voxel + exit + miss, per-kind counts and accumulators predicted exactly from a replay of the ray set-up (`shaders/rc_deposit_rays.hlsl`) and the contract §10 rule |
| `tracer-voxelize` | `rc_voxel.hlsl` | `GSVoxelize`/`PSVoxelize` caster replay of 1 cm walls (axis, 30°, (1,1,1)) and a sliver at ±1e4 m, on the run's device, a FL 12_1 device and WARP 11_0: leaks, face holes, strict triangle/voxel SAT coverage, over-coverage; every case strict under conservative raster and the 11_0 fallback, thin mode a negative control. Diagnosis notes rerun with patched copies (`build/voxdiag`) |

**`contract`** checks:
- the merge parents `(c-1)>>1 + o` with weights 0.75 / 0.25 are the two nearest parent centres with weights 1 − d;
- the fill parent `c >> 1` contains the child cell;
- `floor(floor(x) / 2^L) == floor(x / 2^L)`;
- the `rcKey` check word is never 0, and there are no 64-bit collisions in a dense neighbourhood;
- the §5 buffer sizes and offsets.

**`mirror`** checks:
- the bin round trip for every bin of every cascade;
- children `4b..4b+3` map into parent bin `b`;
- Morton encode and decode;
- interval boundaries at 1×, 4×, 16× and 64× the c0 length, plus a monotonic sweep;
- R11G11B10 exactness, error bounds and clamping;
- `c >> 1 == floor(c / 2)` for negative cells.

**`parity`** compares the real `rc_common.hlsl` bit for bit against the C++ mirror:
- `rcDirectionBin(rcBinDirection)` for all 2720 bins, plus the child mapping;
- `rcHitCascade` over 2003 distances;
- R11G11B10 pack and unpack;
- Morton;
- `rcHash`;
- `rcBinDirection` (within 1e-5).

Section 7 adds:
- `rcKey` with negative, huge and INT_MIN / INT_MAX cells at levels 0..20;
- `rcParentCell`, `rcMergeParentBase` and `rcMergeParentWeight`;
- `rcBaseCell`, `rcAbsCell` and `rcCellCoord`, with the camera far from the origin;
- `rcLevelForCell`, `rcCellSize` and `rcIntervalEnd`;
- `rcBinSlot` and `rcReducedSlot`;
- `rcCascadeOf` and the base functions;
- `rcViewZ`, `rcRecordSource` and `rcRecordsExtent`.

Float inputs stay away from cell, LOD and interval boundaries, so the integer results are deterministic on any
device.

**`selftest-scene`** checks:
- depth-to-world reconstruction and the view-projection both agree with the analytic hit;
- the D32 depth and the RGBA16F world normals read back bit for bit through the SRVs.

**`fixture-d24` / `fixture-d32`** run all six probe passes in the contract §12 frame order over a 128×96 plane +
box. The camera sits about 10 km from the origin, at negative z. Over several frames the fixture checks:
- the c0 keys equal the CPU-mirrored record cells;
- cascade n is exactly the `(c >> 1, same level)` parents of cascade n−1;
- the keys are unique, and the live / active / high-water counters agree with the data;
- every probe is found by a CPU `rcFind` over the read-back table, and every claimed slot publishes a live index
  with a matching check word;
- the `CSArgs` entries match §6;
- every record's lower and upper index holds its expected cell;
- a second identical frame allocates nothing;
- the object-motion band is masked, and the seed-characters flag lifts the mask;
- after the last seed, every cascade expires on exactly frame lifetime + 1, never earlier;
- the free stacks refill;
- `CSClearFreed` zeroes the freed bins and leaves the others alone;
- reseeding reuses the freed indices.

**`touch`** cases:
- a fresh insert in each cascade (index, published value, key, life, active list, counters);
- a found probe (life becomes the max of the two);
- pending, which counts counter 13;
- a failed publish;
- check-word collisions;
- a full chain, which counts table-full;
- cascade full fail-fast, which counts the allocation failure and the even / odd pressure slot;
- a free-stack pop;
- chain wrap-around within the cascade.

## Findings (open, for the shader owners)

**`PSVoxelize` (`shaders/rc/rc_voxel.hlsl`, `tracer-voxelize`). RESOLVED 2026-11-20 by the tracer:** 1 and 2 by
`dc = 0.5 * (|ddx| + |ddy|)` with the derivatives taken before any exit (AABB clip folded into the loop bound); 3 by
emitting the triangle's +0.5 px AABB as a quad on the 11_0 path and testing each pixel square against the triangle's
edges in the PS. All walls and the sliver now pass strictly in every mode with 0 leaks. Original report: holes on the game's path (FL 12_1, conservative
raster) as well as on the 11_0 dilation fallback. Crossing rays do not leak (0 leaks everywhere: the 1 cm wall's
two faces and the thickened span cover each other), but voxels the surface passes through are left empty.

1. **Depth span too narrow (line 137).** `dc = 0.5 * max(|ddx c|, |ddy c|)`. The plane's depth over a pixel
   varies by `±0.5 (|ddx c| + |ddy c|)`, so a wall tilted on both projection axes (normal near (1,1,1)) loses
   voxels: about 1610/5617 strict misses and 389–544 face holes per camera under conservative raster.
2. **Derivatives after an early return (lines 137–140).** The AABB clip `return` comes before `dc` is used.
   FXC emits `deriv_rtx_coarse` / `deriv_rty_coarse` after the `ret`, so when a quad partner returned, the
   derivative is undefined. On NVIDIA it reads 0, so edge-row columns get a one-voxel span. This is why the 30°
   wall has holes on hardware in dilation mode (68–71 holes) but not on WARP.

Patch evidence (the diagnosis notes in the suite):
- span = sum and no early return (compute an `rcOut` flag, skip the loop): every wall and the sliver reach
  0 misses and 0 holes under conservative raster, on both NVIDIA 12_1 and WARP 12_1;
- the same patch clears every wall in dilation mode;
- either patch alone leaves failures.

3. **Sliver under GS dilation (11_0 fallback).** About 66/93 strict misses with or without the 3 px miter clamp.
   Not pinned by a patch. Likely cause: at the two acute tips the vertex offset `(nPrev + nCur) / (1 + dot)`
   points along the sliver's axis, so vertex-only dilation adds almost no width there. Fixing this needs a
   different construction, such as an AABB quad clipped in the PS, or extra vertices.

**`CSLifetime` duplicate keys (`lifetime`).** Two re-inserts of the same key in one thread group both survive
(16/16 pairs, on NVIDIA and WARP). The loser walks the chain before the winner publishes (publishing happens after
the loop), sees `published == 0` on the matching slot and inserts at the next one. 600 groups apart, hardware
resolves 6–15 of 16 pairs and WARP 16/16. Neither slot is ever freed twice and a resolved pair keeps the published
index, so this is a duplicate, not corruption. Possible fixes: treat a matching but unpublished slot as a
duplicate, or run a dedupe pass after lifetime. The suite checks the safe properties strictly and reports the
duplicate count as a note. `churn` never produced one (0 duplicates over 3000 frames).

**Voxel-only geometry near the origin (`deposit-merge` e2e, design limits, not bugs).** Geometry that exists only
in the voxels (no depth) is unreachable in two ways:
- The voxel continuation ignores the first SelfSkip (1.5) start voxels and a leading occupied run of LeadSkip (2)
  voxels. At level 0 (0.25 m), a shell voxel can reach in to r − 2·(half diagonal), so voxel-only geometry within
  roughly 0.8 m can be skipped.
- `rcScreenMarch` with `HiZIterations = 0` still makes its initial one-pixel advance and returns HANDOFF there.
  The voxel march then starts at that t minus thickness + voxel + backoff, which for rays near the view axis is
  past a 0.4 m shell (1 ray in 64).

The e2e cases therefore run with SelfSkip = LeadSkip = 0 and `RcWorldToClip` = 0 in the trace frames, which makes
`rcScreenMarch` hand off at tMin. They test cascade assignment and merge, not these guards. In the game, emitters
are drawn, so the screen march sees them.

The "T blocks the parent" case overwrites every c1 bin with a parent of radiance P before merging. Merged c0 must
stay the occluder's radiance, and the same injection without the occluder must give P. A mutated `rc_merge.hlsl`
with T forced to 1 fails both checks (`--rc-dir` copy).

**Doc vs code.**
- rc-tracer.md §5 says the screen-march thickness includes a one-pixel step. The code uses
  `ThicknessMin + ThicknessScale·zSurf` only.
- An on-screen MISS skips the voxel check unless `VerifyMiss` is set.
- §3 lists the GS cbuffers as b0 = RcVoxel and b2 = camera. The code binds b0 = camera and b2 = RcVoxel; the code
  is self-consistent.

## Layout

```
tools/rc_harness/
  CMakeLists.txt
  src/harness.h, main.cpp, gpu.cpp   suite registry and D3D11 helpers (device, D3DCompile + include handler,
                                     raw / structured buffers, D24 / D32 depth, readback, indirect dispatch)
  src/rc_mirror.h                    PTDE-generic math mirror (bins, Morton, intervals, R11G11B10, hash)
  src/rc_contract.h/.cpp             DSR contract mirror (keys, cells, LOD, parents, slots, layout) + parity vectors
  src/scene.h/.cpp                   analytic plane + box: camera, D32 / D24 depth, RGBA16F normals, CPU ray cast
  src/suite_*.cpp                    one file per suite family
  shaders/rc_parity.hlsl             parity test shader (sections 0-7)
  shaders/rc_parity_adapter.hlsl     the ONLY place that names rc_common.hlsl functions for the parity shader
  shaders/rc_parity_keys.hlsl        parity section 7 (contract functions)
  shaders/rc_touch_test.hlsl         includes the real rc_probes.hlsl and calls touch() once
  shaders/rc_texcopy.hlsl            reads depth / normals back through SRVs
  shaders/ref/rc_common_ref.hlsl     harness-local PTDE port (self-test only)
```

Shader search order: `--rc-dir` (default `shaders/rc`) first, then `tools/rc_harness/shaders`. Harness test
shaders therefore `#include` the real probe-core files.

### Adapting to rc_common.hlsl

If the probe core renames a function, update `shaders/rc_parity_adapter.hlsl` (the bins, hash and intervals)
or `shaders/rc_parity_keys.hlsl` (the contract functions). The C++ mirrors are written from the contract text
and from PTDE, not from the shader, so a disagreement is a finding. Do not "fix" the mirror to match the
shader without checking the contract first.

### Adding a suite

1. Add `src/suite_<name>.cpp` and list it in `CMakeLists.txt`.
2. Register it: `Register r({ "name", "description", required, needsGpu, [](Context& ctx) { ... } });`.
3. Use the context:
   - `ctx.check(ok, what)` for single checks;
   - `ctx.checkMany(count, failures, what, firstFailure)` for exhaustive loops;
   - `ctx.skip(reason)` when a shader file is missing (`rcFileExists`);
   - `ctx.todo(reason)` for stubs.
4. Compile with `ctx.gpu->compileCs(file, entry, defines, shaderDirs(ctx.options), error)`.
5. Bind with `dispatch` / `dispatchIndirect` and SRV / UAV vectors in slot order (use `nullptr` for gaps), and
   read results back with `readBuffer`.

`Rig` in `src/probe_rig.h` builds a live probe set and the scene textures (`beginFrame` / `endFrame` for
suites that need to act between the probe passes, `setView` to move the camera). `src/tracer.h` holds the CPU
clipmap / voxel grid mirror and the tracer constants.
