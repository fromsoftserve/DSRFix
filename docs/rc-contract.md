# Split Radiance Cascades in DSR: shared contract

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

Status: **v3, 2026-11-19 (probe core; v2 = voxel/light tracer tier; v3 = feature-level tiers §13, long-chain counters 48-49, split lifetime timers, AdaptC0 hold, hotkeys).** This is the interface that the probe core, the tracer, merge/gather
and the test harness all code against. Change it only by agreement, and bump the version line when you do.
The algorithm and its fixes come from the PTDE reference, branch `ptde-split-rc`: `docs/PTDE-Split-RC-Plan.md`
and `d3d9_ptde_rc_*.glsl`. Where this file says "as PTDE", the PTDE GLSL is the specification. Every DSR
deviation is listed in §12.

Files:

| File | Owner | Contents |
|---|---|---|
| `shaders/rc/rc_common.hlsl` | probe core | Pure functions and constants only. No resources, no cbuffers. The harness compiles this directly |
| `shaders/rc/rc_frame.hlsl` | probe core | `RcFrame` / `RcPass` cbuffers (§7), canonical register map (§8) |
| `shaders/rc/rc_table.hlsl` | probe core | Read-only probe lookup `rcFind`, written against macros so it works on SRVs and UAVs |
| `shaders/rc/rc_probes.hlsl` | probe core | Lifetime, clear-freed, seed, resolve, fill, args passes |
| `shaders/rc/rc_debug.hlsl` | probe core | Debug-view fullscreen VS/PS |
| `shaders/rc/rc_trace*.hlsl`, `rc_voxel*.hlsl` | tracer | Tracer, voxel clipmap, light visibility, trace + deposit pass (§10) |
| `shaders/rc/rc_merge.hlsl`, `rc_gather.hlsl` | merge/gather | Merge, bake, gather, composite (§11) |
| `shaders/rc/compile.py` → `shaders/rc/generated/*.h` | probe core | One FXC entry point per pass. Add your entries to `PASSES` |
| `src/rc.cpp`, `include/rc.h`, `src/rc_internal.h` | probe core | Resources, probe passes, ini, debug view, timers, readback |
| `src/rc_trace.cpp`, `src/rc_voxel.cpp`, `include/rc_voxel.h` | tracer | trace hook registered with `rc::RegisterTrace(fn)` from a static initialiser (see `src/rc_internal.h`; `src/rc_*.cpp` are globbed into the build, re-run cmake configure once after adding a file), voxel resources, b2 contents |
| `src/rc_merge.cpp` | merge/gather | merge hook registered with `rc::RegisterMerge(fn)` |
| `tools/rc_harness/` | harness | Offline tests |

## 1. Units and spaces

- **World units are metres.** DSR world space is the game's own (y up). Directions are unit vectors in world
  space; the bin mapping does not care which axis is up.
- **Camera-relative world ("rel")** is `g_sssrCamera.clipToWorld` space: the absolute world position minus the
  camera position. All shader positions, ray origins and `t` values are rel/metres, unless a name says
  `Abs` or `Cell`.
- **Absolute probe cells** never go through an absolute float position. The CPU splits the camera position
  (double precision) into an integer and a fraction:
  - `CamCell = floor(camAbs / RcBaseCell)` (int3)
  - `CamFrac = camAbs - CamCell * RcBaseCell`, which lies in `[0, RcBaseCell)`
- The shader then computes the base-level cell exactly in integers, and coarser cells by arithmetic shift:

  ```
  cell0 = CamCell + int3(floor((rel + CamFrac) / RcBaseCell))
  cell(level) = cell0 >> level
  ```

  This is `rcAbsCell(rel, CamCell, CamFrac, level)`. Because `floor(floor(x) / 2^L) == floor(x / 2^L)`, it equals
  `floor(abs / cellSize(level))` exactly.
- **Precision.** The only float rounding is in `rel + CamFrac`, with `|rel| <= MaxDistance` (400 m by default).
  The float ulp at 400 m is about 3e-5 m, which is 0.2 % of the 1/64 m base cell. Keys are stable to that
  level regardless of how far from the map origin the camera is (int range: ±2^31 / 64 ≈ ±33,000 km).
  - Never key from `rel + camPos` in float. At 500 m from the origin the sum is off by up to 3e-5 m, and the
    result would depend on the camera position as well.
- **Radiance** is RT0 scene-colour space: linear HDR R11G11B10, the TAA input exactly as the game lit it, with
  no gamma decode. Unwritten or invalid values are 0.

## 2. Constants (`rc_common.hlsl`, mirrored in `src/rc_internal.h`)

| Name | Value | Meaning |
|---|---|---|
| `RcCascades` | 4 | |
| `RcCapacities[n]` | 49152, 16384, 5120, 1536 | Probe slots per cascade (as PTDE) |
| `RcDataBases[n]` | 0, 49152, 65536, 70656, 72192 | Global data index base of cascade n. `[4]` = `RcTotalCapacity` |
| `RcTableProbes` | 32 | Linear-probing limit |
| `RcBaseCell` | 1/64 m | Level-0 cell. Level L cell = `RcBaseCell * 2^L` |
| `RcMaxLevel` | 20 | Levels 0..19 are valid (the upper LOD may be 20) |
| `RcNoProbe` | 0xffffffff | |
| `RcPending` | 0xfffffffe | Key claimed in this pass, index not yet published |
| `RcBaseDirections` | 4 | Cascade n grid is (2N, N) with N = 4 << n. Bins: 32, 128, 512, 2048 |
| `RcC0Length` | 1.5957691216 | Interval-0 length in c0 cells, sqrt(32 / 4π) |
| `RcRadianceScale` | 1024 | Fixed point per unit of radiance in the accumulators (PTDE: 256) |
| `RcMaxRayRadiance` | 64 | Per-channel clamp of a deposited ray (HDR) |
| `RcCountUnit` | 16 | One ray = 16 count units (lets decay keep fractions) |
| `RcHistoryKeep` | 0.9 | Per-frame accumulator decay (merge pass) |
| `RcRecordStride` | 2 | Seed grid: one record per 2x2 pixels |
| `RcLifetime` | 32 | Frames an unseen probe survives (default, ini `Lifetime`) |
| `RcPressureFrames` | 4 | Under allocation pressure, probes unseen for > 4 frames are freed |

Overflow check: `RcMaxRayRadiance * RcRadianceScale = 65536` per ray. The 16-bit ray field caps a bin at 4095
rays (65535 / 16), so the worst-case sum is 65536 × 4095 ≈ 2.7e8, below 2^32. Steady state is about 10 frames
of rays (decay 0.9). The fill rate per bin per frame is about 1.5 rays in c0 and at most a few tens in c3.

## 3. Probe keys and the hash table

As PTDE (`rcKey`, `touch`, `find`, `lifetime`):

- **Key.** A probe is `(cell int3, level, cascade n)`.

  ```
  rcKey(c, level, n) = uint2(h, max(rcHash(h ^ 0x9e3779b9), 1))
  h = rcHash(uint(c.x) ^ rcHash(uint(c.y) ^ rcHash(uint(c.z) ^ rcHash(uint(level) * 4 + n))))
  ```

  `.x` is the start slot hash and `.y` the non-zero check word.
- **Table.** Cascade n owns slots `[RcTableBase(n), RcTableBase(n) + 2*cap(n))`, with `RcTableBase(n) = 2 * RcDataBases[n]`.
  - Probe `i` looks at slot `base + (key.x + i) % (2*cap(n))` for `i < RcTableProbes`.
  - Each slot is two uints: `check` (0 = empty) and `published` (0 = pending, `RcNoProbe` = failed, otherwise
    data index + 1).
  - A hit needs `check == key.y` **and** the published probe's stored key equal to `(c, level+1)`. Check-word
    collisions fall through to the next slot.
- **Lifetime.** The table is cleared every frame. Probe data is persistent. The lifetime pass re-inserts every
  surviving probe under its existing index (the paper's indirection), so chains never need deletion.
  - Duplicates from an earlier same-pass race are freed.
  - A probe whose chain is full is freed.
- **Insert.** `InterlockedCompareExchange(check, 0, key.y)`, then allocate an index (free stack first, then the
  high-water mark).
  - Write the key and lifetime, `DeviceMemoryBarrier()`, then publish `index + 1`.
  - When allocation fails, publish `RcNoProbe`. A cascade with no free index fails *before* claiming a slot.
  - A reader that sees `published == 0` returns `RcPending`. The resolve pass looks those records up again.
- **Parents.**
  - Fill and deposit parent: `rcParentCell(c) = c >> 1` (arithmetic shift), same level, cascade n+1.
  - Merge trilinear parents: `rcMergeParentBase(c) = ((c - 1) >> 1)`, plus offsets o ∈ {0,1}³. The weight per axis
    is 0.75 when `o == (~c & 1)`, else 0.25 (`rcMergeParentWeight`).
  - The level stays in every parent key (D8).
- **Parent lifetime** = max over its children, so all cascades of a surface expire together (`InterlockedMax`).

## 4. Direction bins and intervals

As PTDE, bit-for-bit (`rcSpread`, `rcCompact`, `rcMorton`, `rcDemorton`, `rcEncodeDirection`, `rcDecodeDirection`,
`rcDirectionBin`, `rcBinDirection`, `rcBinGrid`, `rcBinCount`):

- **Grid.** Equal-area cylindrical: u = `frac(atan2(d.y, d.x) / 2π)`, v = `saturate(0.5 * d.z + 0.5)`.
  - Cascade n is a (2N, N) grid, N = 4 << n.
  - The bin index is the Morton code with x (phi) in the even bits.
  - The children of bin i in cascade n+1 are bins 4i..4i+3.
- **Intervals.** Interval n ends at `RcC0Length * c0Cell * 4^n`, where `c0Cell` is the record's lower-LOD c0 cell
  size in metres (`rcCellSize(level)`).
  - `rcHitCascade(t, c0Cell) = min(ceil(max(0.5 * log2(t / (RcC0Length * c0Cell)), 0)), 3)`.
  - `rcIntervalEnd(n, c0Cell) = RcC0Length * c0Cell * exp2(2n)`.
  - FXC's `log2` is not guaranteed exact, so harness boundary cases must allow a 1e-4 relative band (PTDE did
    the same).
- **LOD per record.**
  - `wanted = C0Pixels * pixelWorld(z)`, where `pixelWorld(z) = 2 z / (Proj.x * width)`.
  - `lower = clamp(floor(log2(wanted / RcBaseCell)), 0, RcMaxLevel - 1)` (`rcLevelForCell`; floor, not the
    article's ceil, per D8). `upper = lower + 1`.
  - Both levels are seeded into c0.
  - Deposit and gather use the **lower** level (PTDE Phase 2). LOD blending is Phase 4.

## 5. Buffers

All buffers are raw (`ByteAddressBuffer` / `RWByteAddressBuffer`, `R32_TYPELESS` views,
`MISC_BUFFER_ALLOW_RAW_VIEWS`) with UAV and SRV binds, because FXC cs_5_0 has no typed UAV loads beyond 32-bit
single-channel formats. They are created once by `rc.cpp`. Persistent ones are zeroed on creation. Byte
offsets:

| Buffer | Size | Layout | Lifetime |
|---|---|---|---|
| `RcTable` | 2·72192 slots × 8 B = 1.10 MiB | slot s: +0 check, +4 published (index + 1) | cleared every frame |
| `RcProbes` | 72192 × 32 B = 2.20 MiB | row i: +0 int4 key (cell xyz, level + 1; w = 0 is free), +16 lifetime, +20 free-stack entry i, +24 active-list entry i, +28 freed-list entry i | persistent (+24 and +28 are per-frame lists) |
| `RcCounters` | 64 × 4 B | §6 | [0, 32) cleared per frame, [32, 64) persistent |
| `RcArgs` | 16 × 12 B | `DispatchIndirect` args, §6. Also `DRAWINDIRECT_ARGS` | rewritten by `CSArgs` |
| `RcRecordProbes` | records × 8 B (1440p: 1280×720 → 7.0 MiB; 4K: 15.8 MiB) | record r = y·RecordsX + x: +0 lower-LOD c0 index, +4 upper (`RcNoProbe` / `RcPending`) | rewritten every frame; recreated on resize |
| `RcAccum[n]` (4 buffers) | cap(n) · bins(n) × 16 B = 24 / 32 / 40 / 48 MiB | slot `rcBinSlot(n, index, bin) = (index - RcDataBases[n]) * rcBinCount(n) + bin` (local to the cascade): +0 R, +4 G, +8 B sums (×RcRadianceScale), +12 counts (low 16 ray units, high 16 pass-through units) | persistent. A freed probe's bins are zeroed by `CSClearFreed` |
| `RcMerged` | 49152 · 32 × 4 B = 6 MiB | c0 bins only, R11G11B10 (`rcPackR11G11B10`), same slot as `RcAccum[0]` | written by merge |
| `RcReduced` | Σ_{n=1..3} cap(n)·bins(n)/4 × 4 B = 7.5 MiB | `rcReducedSlot(n, index, j) = rcReducedBase(n) + (index - RcDataBases[n]) * rcBinCount(n-1) + j` for n ≥ 1, where j is the cascade n-1 bin (the average of cascade-n bins 4j..4j+3). Value: R11G11B10, or `RcNoReduced = 0xffffffff` | written by merge |
| `RcIrradiance` | 49152 × 6 × 8 B = 2.25 MiB | c0 local index i, face f (+x −x +y −y +z −z): `(i*6 + f) * 8`. uint2 = packHalf(rg), packHalf(b, weight) | written by bake |

Total about 170 MiB at 4K. The largest single resource is `RcAccum[3]` at 48 MiB, below D3D11's guaranteed
128 MiB per resource. `rcReducedBase(1..3) = 0, 16384·32, 16384·32 + 5120·128`.

The bin storage is split per cascade (PTDE used one block): it keeps every resource far under 128 MiB, and the
merge of cascade n binds only its own accumulator.

## 6. Counters and indirect args

`RcCounters` (int32 index → meaning). Per frame:

| Index | Meaning |
|---|---|
| 0-3 | Active-list length of cascade n (may exceed capacity; readers clamp) |
| 4-7 | Allocation failures |
| 8-11 | Table-chain-full failures |
| 12 | Seeded records |
| 13 | Pending skips |
| 14-17 | Probes freed this frame per cascade (freed-list length) |
| 18 | Rays traced (tracer) |
| 19 | Hits |
| 20 | Screen exits |
| 21 | Misses |
| 22 | Voxel hits (tracer) |
| 23 | Hits with direct light (tracer) |
| 24-31 | Reserved for merge/gather |

Persistent:

| Index | Meaning |
|---|---|
| 32-35 | High-water mark of cascade n |
| 36-39 | Free-stack top |
| 40-43 | Allocation failures of even frames (pressure) |
| 44-47 | Allocation failures of odd frames (pressure) |
| 48 | Per frame (cleared by its own view `[48, 50)`): `CSLifetime` re-inserts that probed ≥ `RcLongChain` (8) slots |
| 49 | Per frame (same clear): seed/fill `touch()` calls that probed ≥ 8 slots and did not hit chain full (that one has `[8+n]`) |
| 50-63 | Reserved |

Counters 48-49 are a clustering probe for in-game logs (`long chains L/T`). At the table's load (≤ 0.5) they stay
small: the offline 6000-frame churn run saw about 0.5 % of re-inserts and 0.3 % of touches.

Live probes of cascade n = `[32+n] - [36+n]`.

`RcArgs` entries (12 B each: groupsX, 1, 1) are rewritten by `CSArgs` from the current counters:

| Entry | Groups | Used by |
|---|---|---|
| 0 | One group per freed probe, as (min(Σ freed, 32768), max(ceil(Σ freed / 32768), 1), 1), i.e. (freed, 1, 1) up to 32768, because the sum can exceed 65535 when everything expires | `CSClearFreed` |
| 1-3 | ceil(min(active[n-1], cap) / 64) | `CSFill` n = 1..3 |
| 4-7 | min(active[n], cap(n)) (one group per active probe) | merge, cascade n |
| 8-11 | ceil(min(active[n], cap(n)) / 64) | per-probe threads (bake etc.), cascade n |
| 12-15 | Reserved | |

Shaders must still bound-check against the counter, because args are rewritten mid-frame.
`D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION` is 65535, and c0 capacity is 49152, so a single axis is enough.

## 7. Constant buffers (`rc_frame.hlsl`)

```hlsl
cbuffer RcFrame : register(b0)   // 256 B, set once per frame by rc.cpp
{
    row_major float4x4 RcClipToWorld;  // clip (ndc.xy, depth 0..1) -> camera-relative world, unjittered (cb+928)
    row_major float4x4 RcWorldToClip;  // inverse of the above (rel world -> clip)
    int4   RcCamCell;     // xyz floor(camAbs / RcBaseCell) (CPU double), w 0
    float4 RcCamFrac;     // xyz camAbs - RcCamCell * RcBaseCell, in [0, RcBaseCell); w unused
    float4 RcProj;        // x m00, y m11, z m22, w m32: viewZ = RcProj.w / (depth - RcProj.z)
    uint4  RcScreen;      // x width, y height, z records x, w records y
    uint4  RcFrameInfo;   // x frame index, y lifetime, z flags (below), w debug view
    float4 RcParams;      // x max view distance (m), y c0 cell pixels (adaptive), z pixel-world scale = 2/(m00*width), w history keep
    float4 RcCamPos;      // xyz camera abs position (float, informational only: never key from it), w near plane
    float4 RcReserved;
};
cbuffer RcPass : register(b1)    // 16 B, rewritten before each dispatch
{
    uint4 RcPassInfo;     // x cascade n, yzw pass specific
};
// b2: RcVoxel (tracer-owned, include/rc_voxel.h + shaders/rc/rc_voxel*.hlsl). Reserved layout, the tracer may
// extend it up to 512 B; RC passes that do not trace never bind b2.
cbuffer RcVoxel : register(b2)
{
    int4   RcVoxOrigin[4];   // per clipmap level L: xyz = absolute voxel coordinate of the grid's (0,0,0) corner
                             //   (snapped: a multiple of the level's snap step, in voxels of that level), w = level resolution (128)
    float4 RcVoxSize;        // x level-0 voxel size (m, a power-of-two multiple of RcBaseCell), y level count (3-4), zw reserved
    float4 RcVoxOriginRel[4];// xyz = camera-relative position of each level's corner = (origin * voxelSize(L)) - camAbs,
                             //   computed on the CPU in double, so shaders never form absolute float positions; w = voxelSize(L)
    float4 RcSunDir;         // xyz unit direction towards the sun (world), w = 1 if a sun is valid
    float4 RcSunColor;       // rgb sun radiance (scene-colour units), a reserved
    uint4  RcLightInfo;      // x point-light count in the clustered buffer, y flags (bit 0 sun visibility, bit 1 point
                             //   lights, bit 2 voxel radiance valid), zw reserved
    float4 RcVoxReserved[4];
};
// b3: tracer-owned spare (point-light cluster constants etc.). b4+: merge/gather.
```

**Voxel clipmap (tracer-owned).** Camera-centred, 3–4 levels of 128³. Level L's voxel is `RcVoxSize.x · 2^L`.
- **Origins** are absolute voxel coordinates snapped per level. Use the same int/frac split as §1, so a voxel's
  identity never slides with the camera.
- **Addressing** is toroidal: `wrap = absVoxel & 127`. A grid move only re-voxelises the newly exposed slabs.
- **Storage.** Occupancy and radiance per level go in the tracer's SRVs t8–t11 (formats are the tracer's
  choice, documented in `include/rc_voxel.h`). The voxelise and inject passes are the tracer's own passes, with
  their own UAVs.
- **Ordering.** The voxelise and inject passes run inside `rc::RecordTrace`, before deposit.

`RcFrameInfo.z` flags:

| Bit | Value | Meaning |
|---|---|---|
| 0 | 1 | Seed characters (game motion buffer x < 1 pixels get probes) |
| 1 | 2 | G-buffer valid (t1) |
| 2 | 4 | Object-motion valid (t2) |
| 3 | 8 | First frame / state cleared |
| 8-15 | | Reserved for the tracer (e.g. bit 8 voxel grid valid, bit 9 sun valid, bit 10 point lights valid) |
| 16-23 | | Reserved for merge |

## 8. Register map (every RC compute pass)

Shared SRVs. Bind only what the pass reads. **Never bind a buffer as SRV and UAV at once**: D3D11 silently
nulls the SRV. The `rc.cpp` helper unbinds after each dispatch.

| Slot | Resource |
|---|---|
| t0 | Scene depth `Texture2D<float>` (R24_UNORM_X8, 0..1, not inverted) |
| t1 | G-buffer `Texture2D<float4>` RGBA16F: world normal xyz, perceptual roughness w. **w > 1.5 = not written** (characters, sky): use a depth normal |
| t2 | Game object motion `Texture2D<float2>`: x < 1 = dynamic object |
| t3 | Scene colour `Texture2D<float4>` R11G11B10 (TAA input, HDR) |
| t4 | `RcTable` (read-only passes) |
| t5 | `RcProbes` |
| t6 | `RcRecordProbes` |
| t7 | `RcCounters` |
| t8-t11 | Tracer: voxel clipmap (occupancy and radiance; layout in `include/rc_voxel.h`) |
| t12 | Tracer: Hi-Z (may alias SSSR's) |
| t13 | Tracer: sun shadow map / sun visibility |
| t14 | Tracer: clustered point-light buffer (pshadow layout) |
| t15 | Tracer: spare |
| t16-t23 | Merge/gather-owned (`RcAccum[0..3]` read-only, `RcMerged`, `RcReduced`, `RcIrradiance`) |
| s0 | Point clamp |
| s1 | Linear clamp |

UAVs per pass (baseline FL 11_0, so at most 8 CS UAVs; see §13 for higher-FL fast paths; `rc.cpp` logs the real feature level):

| Pass | UAVs | SRVs |
|---|---|---|
| `CSLifetime` | u0 Table, u1 Probes, u2 Counters | — |
| `CSArgs` | u0 Args | t7 Counters |
| `CSClearFreed` | u0..u3 Accum[0..3] | t5 Probes, t7 Counters |
| `CSSeed` / `CSResolve` | u0 Table, u1 Probes, u2 Counters, u3 RecordProbes | t0, t2 |
| `CSFill` | u0 Table, u1 Probes, u2 Counters | — |
| Deposit (tracer) | u0..u3 Accum[0..3], u4 Counters; u5-u7 tracer spare | t0-t3, t4 Table, t5 Probes, t6 RecordProbes, t8-t15; b0, b2, b3 |
| Voxelise / inject (tracer) | tracer's choice (≤ 8) | tracer's choice |
| Merge n (merge) | u0 Accum[n], u1 Merged, u2 Reduced | t4, t5, t7 Counters, t16+ |
| Bake / gather | (owner's choice, ≤ 8) | |
| Debug PS | — | t0 depth, t4 Table, t5 Probes, t6 RecordProbes |

`rc_table.hlsl` reads through the macros `RC_TABLE` and `RC_PROBES`. Define them as your bound resource names,
SRV or UAV, before including it.

## 9. Tracer interface (`rc_trace.hlsl`)

Tier: screen space first, then the voxel clipmap, with analytic light visibility (sun plus clustered point
lights) evaluated through the voxel grid.

```hlsl
#define RC_HIT_SCREEN 0u  // surface hit on screen at t (Hi-Z / depth march). radiance = scene colour at the hit (t3)
#define RC_HIT_VOXEL  1u  // surface hit in the voxel clipmap at t. radiance = voxel radiance (+ direct light, see flags)
#define RC_HIT_MISS   2u  // nothing up to tMax (or left all known space). t = tMax, radiance = sky term (0 by default)
#define RC_HIT_EXIT   3u  // optional: left all known space after covering only [0, t) (t < tMax). radiance 0
                          //   Deposit treats it like PTDE's "left the screen". A tracer that always resolves
                          //   to HIT_* or MISS never returns it.

#define RC_RADIANCE_LIT 1u      // radiance already contains shading and shadowing (scene colour, or lit voxels):
                                //   deposit must NOT add direct light again
#define RC_RADIANCE_DIRECT 2u   // `direct` holds analytic direct light at the hit (sun / point lights times
                                //   voxel-traced visibility times hit albedo). Deposit adds it to radiance
struct RcTraceResult
{
    float  t;          // metres along dir
    float3 radiance;   // HDR scene-colour units, >= 0, finite
    uint   kind;       // RC_HIT_*
    uint   flags;      // RC_RADIANCE_* bits
    float3 direct;     // valid when flags & RC_RADIANCE_DIRECT, else 0
};
RcTraceResult rcTraceRay(float3 originRel, float3 dir, float tMax);
```

- `originRel` is camera-relative world in metres. Deposit has already offset it along the normal (§10). `dir`
  is a unit world direction, and `t` is in metres along `dir`.
- `tMin` is the tracer's own business: for example one pixel footprint at the origin's depth, from
  `RcParams.z`.
- The tracer may use RcFrame (b0), b2, b3, t0-t3 and t8-t15, and declare any other resources its passes need.
- Characters: by default rays pass through dynamic objects (t2), as SSSR does.
- **Deposited radiance** is `L = min(radiance + ((flags & RC_RADIANCE_DIRECT) ? direct : 0), RcMaxRayRadiance)`.
  - `RC_HIT_SCREEN` normally sets `RC_RADIANCE_LIT`, because the scene colour is final lit radiance.
  - Voxel hits may carry unlit albedo × injected light in `radiance`, plus `direct`.
  - Deposit never shades anything itself: the split between `radiance` and `direct` exists only so the tracer
    can report both in one place, and so the debug views and counters can tell them apart.
- **Counters.**
  - Deposit increments `[18]` for each ray traced.
  - It increments `[19]` for screen hits, `[22]` for voxel hits (claimed here from the reserved range), `[21]` for
    misses and `[20]` for exits.
  - `[23]` counts hits with `RC_RADIANCE_DIRECT`.
  - Merge/gather keep `[24, 32)`.

## 10. Trace + deposit pass (tracer). Semantics as PTDE `deposit()`

- **Ray budget.** One ray per 2x2 record block (4x4 pixels) per frame. The record in the block is
  `phase = frame % 4`, offset `(phase & 1, phase >> 1)`.
- **Early outs.**
  - The record's lower c0 index is `RcNoProbe` or `RcPending`.
  - The probe key is free.
  - The record's recomputed lower level differs from the stored key level.
- **Surface.**
  - Position: the record's source pixel `min(RcRecordStride * q, size - 1)` from depth.
  - Normal: G-buffer t1 when w ≤ 1.5, else a depth normal.
- **Direction.** A hashed uniform sphere direction flipped into the normal's hemisphere:
  `h = rcHash(q.x ^ rcHash(q.y ^ rcHash(frame * 0x9e3779b9)))`.
- **Ray.**
  - Origin: `rel + N * (2 * pixelWorld(z) + 0.002 * z)`.
  - `t0 = RcC0Length * c0Cell`, `tMax = min(2 * t0 * 4^3, MaxDistance)`. (PTDE's `tMin = max(pixelWorld, 0.02 * t0)` is a good default for the tracer.)
- **Probe of cascade n.** `n == 0 ? recordProbes.lower : rcFind(key.xyz >> n, key.level, n)`. Skip `RcNoProbe`.
- **Deposit rule** (`k = rcHitCascade(t, c0Cell)`):

  | Result | Cascades n < k | Cascade k | Cascades n > k |
  |---|---|---|---|
  | `HIT_SCREEN` / `HIT_VOXEL` | Pass-through | Radiance L (§9) | Nothing |

  - `MISS`: pass-through in every cascade, plus the sky term as radiance in the last cascade if non-zero.
  - `EXIT`: pass-through only in cascades with `rcIntervalEnd(n) <= t`. Stop at the first other one.
- **Bin.** `rcDirectionBin(dir, n)`.
- **Accumulate.**
  - Radiance ray: `InterlockedAdd` of `uint(min(L, RcMaxRayRadiance) * RcRadianceScale + 0.5)` into +0/+4/+8,
    then `RcCountUnit` into +12.
  - Pass-through ray: `RcCountUnit | (RcCountUnit << 16)` into +12.

## 11. Merge, bake, gather (merge/gather). Semantics as PTDE light modes 1-3

- **Merge.** Top-down, n = 3..0, one group per active probe (args 4+n).
  - `R = sums * RcCountUnit / (RcRadianceScale * rayUnits)`, `T = passUnits / rayUnits`.
  - `L = R + T * parent`. `parent` is the weighted mean over the 8 trilinear parents (§3) of
    `RcReduced[n+1](j = bin)`, skipping `RcNoReduced` and missing parents, with renormalised weights.
  - Store c0 into `RcMerged`. For n ≥ 1, store the groups-of-4 average into `RcReduced[n]`.
  - Then decay with PTDE's ratio-preserving rule (keep the ray count floor(rays · 0.9) and scale the sums and
    pass-through counts by the ratio actually kept).
- **Bake.** Per active c0 probe and face: a cosine-weighted ambient cube over its merged bins that hold rays,
  into `RcIrradiance`.
- **Gather.** Per pixel (or record): trilinear over the 8 c0 probes around the surface at its lower level, using
  `rcCellCoord(rel, CamCell, CamFrac, level, 0.5)` for the base cell and fraction. Evaluate the ambient cube for
  the world normal.
- **Composite target.** Not part of this contract yet. It is the merge/gather engineer's proposal.

## 12. Frame order and DSR deviations from PTDE

**Frame order.** Everything runs inside `EvaluateDlaa` (DLAA must be on, F9), called by `rc::Evaluate`
**before** `sssr::Evaluate`, because SSSR clears the G-buffer at its end. Pipeline state is saved and restored
by the caller.

1. Clear `RcTable`, frame counters `[0, 32)` and `[48, 50)` (`ClearUnorderedAccessViewUint`). On first use, also
   clear all persistent buffers.
2. `CSLifetime`, over all 72192 data indices. Like `touch()`, its probe loop only decides the outcome (expire,
   inserted, duplicate, chain full). All side effects run once after the loop, with a single lifetime store
   (`life - 1` or 0); this works around the FXC 10.0.26100 /O3 dropped-store bug.
   Because the publish happens after the loop, a slot that matches the check word but is still unpublished (0) was
   claimed in this pass by another lifetime thread. That thread always publishes, so the walker frees itself as a
   duplicate. This removes same-group duplicate pairs.
3. `CSArgs`, then `CSClearFreed` (indirect, entry 0).
4. `CSSeed`, then `CSResolve`, over the record grid.
5. `CSArgs`, then for n = 1..3: `CSFill` (indirect, entry n), then `CSArgs`.
6. Trace hook (tracer: voxelise/inject, Hi-Z if needed, trace + deposit). Use `rc::Run` / `rc::Mark` from `rc_internal.h`.
7. Merge hook (merge n = 3..0, bake, gather, composite).
8. Debug view PS into the TAA input colour (before DLAA).
9. Copy `RcCounters` into a staging ring of 3, read back with `MAP_FLAG_DO_NOT_WAIT`.

GPU timestamps are taken after each numbered step (disjoint query ring of 4, `GETDATA_DONOTFLUSH`). Step 1 is
its own interval (`clear`), and so are step 2 (`lifetime`) and step 3 (`freed`). GPU work issued before
`rc::Evaluate` (the mvec pass, game work) may still be draining when the start stamp is written. The working
hypothesis is that this drain lands in `clear`, not in the probe passes. Each interval is logged under `[rc]` as
its mean over the log interval (240 frames) with the max in parentheses. Preemption by other GPU work can hit any
interval: max ≫ mean means a few stalled frames, max ≈ mean means a steady cost. Judge probe-state health by the
counters, not by milliseconds.

**Deviations from PTDE, and why:**

| Change | Reason |
|---|---|
| Raw buffers instead of storage images | D3D11 typed UAV loads |
| Table halves interleaved per slot; keys, lifetime, free, active and freed lists folded into `RcProbes` | Fits the 8-UAV FL 11.0 limit with room to spare |
| Bin clearing on free moved from `lifetime` to a separate indirect `CSClearFreed` pass | Lifetime would need the 4 accumulator UAVs, and PTDE's per-thread loop over 2048 c3 bins is slow |
| Accumulator per cascade, uint4-interleaved per bin | 128 MiB resource limit and locality |
| Absolute integer cell keys via `CamCell`/`CamFrac` | Hash stability under camera motion |
| Seed grid is half resolution (stride 2) from depth | DSR has no AO records |
| No LDR gamma decode, no lightmap subtraction | HDR R11G11B10, no-lightmap shaders |
| Clamp per ray, scale 1024 | HDR fixed point (§2) |
| Indirect dispatch for fill, clear-freed and merge | Replaces fixed dispatch plus early out |
| Tracer tier: screen + voxel clipmap + analytic light visibility; `rcTraceRay` returns hit kind and lit/direct flags | User choice (PTDE used screen + world cache) |
| Optional character seeding (ini) | Uses the free game motion mask |

**Kept from PTDE** (fixes of the article, D8):
- floor-based LOD with clamping;
- integer counts;
- one stride per cascade;
- the level in the parent key;
- ratio-preserving decay;
- capacities halved per cascade;
- fail-fast allocation and pressure eviction;
- adaptive c0 pixel size (24..128 px; shrink ÷1.01 below 60 % c0 occupancy). DSR change: growth is sized by the
  worst cascade's failing fraction f of touches, `clamp(1.05 / sqrt(max(1 - f, 0.25)), 1.1, 1.5)`. After any
  growth step the policy holds for 5 frames (readback latency 2 + `RcPressureFrames` 4 − 1), and it reacts to each
  readback only once. PTDE's ×1.1 every failing frame compounded on stale failures: 24 → 128 px in game, and
  8 → 128 px in the offline empty-to-full run, where this policy peaks at 30 px;
- the 400 m view-depth cutoff (ini `MaxDistance`).

## 13. Feature-level tiers and hotkeys

**Baseline.** The baseline is FL 11_0: at most 8 CS UAVs, no typed UAV loads beyond R32, no ROVs, no conservative
raster, cs/vs/ps/gs 5_0 and no wave ops. Every RC pass must run correctly at this level, and this register map
(§8) is designed for it. Since d4914b0 the core requests up to 12_1 (`[DLAA] MaxFeatureLevel`), so the game's
device is often 11_1 or 12_x. The RC stages must not assume that.

**Fast paths.** A stage may use a higher-FL feature only:
- behind a runtime caps check made at resource/shader creation (`GetFeatureLevel()`, or `CheckFeatureSupport` for
  `D3D11_OPTIONS2` / `OPTIONS3` / typed UAV load formats);
- with the 11_0 path kept, logged, and selectable from the ini.

Examples:
- the tracer's conservative-raster voxelizer (`[RCTrace] Conservative`, docs/rc-tracer.md addendum);
- more than 8 UAVs in one pass at ≥ 11_1;
- typed UAV loads of RGBA16F / R11G11B10 / RGBA8;
- ROVs;
- VS-fed `SV_RenderTargetArrayIndex`.

Shared buffer layouts (§5, §6) and the harness defaults (FL 11_0, WARP fallback) do not change per tier. The probe
core itself uses only the baseline. Its startup line logs the real level, for example
`device feature level 12_1 (0xc100, 64 CS UAV slots; probe core uses the 11_0 baseline)`.

**Hotkeys** (game window focused, edge-triggered; each ini can rebind its own):

| Key | Owner | Action |
|---|---|---|
| none (`[RC] ActiveKey`, default 0; Home is the menu key) | probe core | RC on/off |
| Insert (`[RC] DebugKey`, 0x2D) | probe core | Cycle probe debug views |
| Page Up (`[RCTrace] DebugKey`, 0x21) | tracer | Cycle tracer debug views |
| Page Down (0x22) | merge/gather (reserved) | Merge/gather debug views |

F1-F11 belong to core, SSSR and pshadow.
