# DSRFix fidelity-neutral performance audit (2026-11-28)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

These findings come from reading the code only. Nothing was edited, built or profiled. `[prof] Enabled 0` in the last session, so impact figures are estimates (**not measured in game**).

Filter: every item should leave the rendered output bit-identical. Possible reasons are an unused result, a recomputed value, redundant state, work for a disabled feature, or work at the wrong time or on the wrong thread.

Live config used: CORTAO, PCSS=1, DLAA, SSSR active, point shadows on, shadow Scale 2, **FarCascadeCache=1** (the handoff says 0, but `dsr_shadow.ini` has 1), `[RCMerge] Enabled=0`, tonemap module idle. All 17 `dsr_maps/*.ini` profiles agree:
- `shadow.FarCascadeCache=1`
- `pshadow.SunTwoSidedFused=0`
- `ao.Enabled=2`
- `pcss.PCSS=1`
- no `RCMerge` or `rc.*` keys, so RC runs with merge off on every map

`dsr_prof.ini` doesn't exist.

Legend:
- ✔ = I re-opened the code myself.
- ◐ = agent-verified with a line citation, not re-checked by me.
- ⚠ = needs a proof step before shipping.

## Tier 1: big wins
| # | Where | What | Why neutral | Class | Size |
|---|---|---|---|---|---|
| 1 ✔ | `src/rc.cpp:715,745`, `src/rc_trace.cpp:577-655`, `src/rc_voxel.cpp:429-545` | With `RCMerge=0`, `[RC] Enabled` still defaults to 1. Lifetime/seed/resolve/fill, voxel inject/update, Hi-Z, deposit and caster voxel replays all run, about 20-25 dispatches per frame. They also hold ~210 MiB: accumulators 144 MiB, voxel radiance 64 MiB, plus an unused 2.25 MiB irradiance buffer (`rc.cpp:179`). Only merge reads the output (`rc_merge.cpp:1320` returns). | The output is only read by merge and debug views. **Do not just set `[RC] Enabled=0`.** The light-list dispatch and readback (`rc_trace.cpp:620-630`, `rcv::Tagging`) choose which lights get point-shadow cubes. Add a *tagging-only* mode for when merge and LitShadows are off: run only lightList and readback (and the OnLightWrite player-light path), skip the rest, and don't allocate the big buffers. Two things make this M rather than S. First, lightList currently runs inside `Evaluate` after `CreateResources`, which allocates the 144 MiB, so resource creation has to be split out; an early return won't free the VRAM. Second, the readback slot and latency must stay the same so the tags picked are identical frame for frame. | GPU, VRAM, CPU | M |
| 2 ✔ | `src/ao.cpp:403-533` | CORTAO compiles at runtime with `D3DCompile` (a hitch under `g_mutex`). `generated/g_cortaoPrepass.h`, `g_cortaoMain12.h` and `g_cortaoFilter5Sym.h` are already built by `compile.py` and never included. | Same source and macros. Byte-compare the blobs against the runtime compile to confirm. Keep `D3DCompile` as the fallback for the other 16 permutations. | hitch | S |
| 3 ✔/◐ | `src/core.cpp:1262-1268, 1666` (✔) | `DrawCommon` calls `IsTaaBound` → `PSGetShader` (AddRef/Release) on every draw on every context. The other re-query sites are ◐: `vol_probe.cpp:799`, `playerlit.cpp:112`, `point_shadow.cpp:795/1234` and `rc_voxel.cpp:453` also re-query the bound PS each draw. | The bound shader doesn't change between binds. Keep one thread-local per-context record filled by the existing PSSetShader hook. ⚠ Invalidate it on ClearState, FinishCommandList(restore) and ExecuteCommandList, which bypass the hook. | per-draw CPU | M |
| 4 ✔ | `src/point_shadow.cpp:444-450` | `PSSetShaderResourcesHook` takes a global `g_mutex` plus a map find on **every** SRV bind from all recording threads. `reflect_scale.cpp:458-485` adds a shared_lock and a lookup per view. | Same original called; only the lookup changes. Use the thread-local vtable cache already in `shadow_scale.cpp:116`. Probably the most contended lock left. | per-call CPU | S |
| 5 ✔/◐ | `ao_probe.cpp:704-709` (✔); `src/core.cpp:587-596`, `gloss.cpp:179-187`, `skin.cpp:196-203`, `wet.cpp:199-207`, and the `ao_probe.cpp:272-300` CSSetShader and `:411-428` Dispatch hooks (◐) | Every PS bind takes 4-5 mutexes and 4-5 hash lookups. That includes a `g_loggedShaderBindings` set insert, and `ao_probe` locking even with `g_collect=false`. `ao_probe` also locks on every game CS bind and dispatch, in every mode. | Lookups only. Do one lookup that returns a per-shader flag record, and gate or thread-local-cache the `ao_probe` hooks. | per-bind CPU | S-M |

## Tier 2: solid CPU or GPU savings
| # | Where | What | Why neutral | Class | Size |
|---|---|---|---|---|---|
| 6 ✔ | `src/reflect_recon.cpp:733-805` | Every Map/Unmap/UpdateSubresource on a constant buffer of 256 B or less is copied into two `std::vector` mirrors under `g_cbMutex`, every frame. | It only observes. ⚠ Narrow it to the buffers that `ReadSmallCb`/`ReadContextCb` actually read (the clip b2 and VS cb0 set); confirm that reader set first. | per-write CPU | M |
| 7 ◐ | `include/constant_capture.h:261` | `FindSlot` (the read path) takes a shard mutex plus a map find. Writes already use the lock-free `SlotOf` cache. Playerlit alone does about 1,750 reads per frame. | Slots never move or get erased, so the same bytes come back. Give reads the same thread-local cache. | per-draw CPU | S |
| 8 ◐ | `src/point_shadow.cpp:795-809, 877-893`, `rc_voxel.cpp:132-144` | Each sun-shadow draw (~2,500 per frame) does `RSGetState`, `GetDesc`, `g_rsMutex` and a map find. `IsSkinned` does an input-layout get plus a mutex. | Cull mode and skinned-ness are fixed properties of the object. Memoize them thread-locally and guard against pointer reuse. Also move the cascade-mask test above the `RSGetState` (797→803). | per-draw CPU | S |
| 9 ◐ | `src/sssr_ffx.cpp:481-490` vs `rc_trace.cpp:611-615` | SSSR rebuilds the same R32 min Hi-Z that RC built just before it (`core.cpp:1137-1146`). That's 7 dispatches and ~19.6 MiB. | Same formats, same copy mask under default flags, same 2×2 min, mips 0-6. ⚠ Gate this on the flags and size matching, with a fallback. **This only applies when RC GI is on (`RCMerge=1`).** In the live config, #1 removes the RC Hi-Z entirely. | GPU, VRAM | S-M |
| 9b ◐ | `src/core.cpp:1911-1922` (UnmapHook) | Every Unmap of a constant buffer of 80 B or more copies the whole buffer into the constant mirror. FLVER VS cb0 is at least 2,288 B, an estimated ~10 MB/frame of memcpy, so this may be one of the larger CPU items. | ⚠ Needs a reader audit first: cap each mirror at the largest prefix any of the ~14 `g_constants`/`SnapshotConstants` readers requests. The TAA cb stays whole. | per-draw CPU | M |
| 10 ◐ | `src/sssr_ffx.cpp:651-653` | Three full-res history copies per denoised frame: normals RGBA16F, roughness and depth. | Roughness and the depth hierarchy are fully rewritten each frame, so ping-pong them instead of copying. Normals need two G-buffers, so do those later. | GPU | S (rough/depth) |
| 11 ◐ | `src/vol_probe.cpp:835-862` | Every lit draw takes the global `g_mutex` and `g_rec[context]` to bump counters. | Sums and max commute, so per-thread accumulation merged at FinishCommandList gives identical results. | per-draw CPU | M |
| 12 ◐ | `src/point_shadow.cpp:1336-1343` | The back cube array is re-copied from the static cache every frame for each valid channel (18 faces, ~19 MiB), even on frames with no tagged light. | A clean array already equals the static cube. ⚠ Track per-array dirty bits (dynamic replay, static capture/clear) over the union of the last 2 frames. | GPU | S-M |
| 13 ◐ | `src/ao.cpp:932` | In CORTAO mode the game's `SSAO_PrepareDepthBuffers` still runs (~0.08 ms), and CORTAO doesn't read it. | ⚠ Only neutral if nothing else reads those UAV targets. Probe their SRV binds first. | GPU | S |

## Tier 3: hitches and housekeeping (low risk, easy)
| # | Where | What | Fix |
|---|---|---|---|
| 14 ✔/◐ | `taa.cpp:365` (✔; the rest ◐) (19 keys every 30 presents), `ao.cpp:938` (~35 keys), `tonemap.cpp:1948`, `pcss.cpp:150`, `dof.cpp:779`, `sun_cache.cpp:870`, `point_shadow.cpp:1295`, `foliage.cpp:745`, `reflect_clip.cpp:290`, `prof.cpp:899` (a failed open on a missing ini) | `GetPrivateProfile*` re-reads the file for every key, every 30-120 presents, on the render thread, without checking whether the file changed. | Gate on mtime+size (the `StampOf` pattern from `gloss.cpp:79`/`cas.cpp:254`). Menu writes still bump the mtime. |
| 15 ✔ | `src/core.cpp:296-300` | `Log` opens, appends to and closes `dsr_dlaa.log` for every line, under a mutex. Reflection captures log hundreds of lines in a burst. | Keep one stream open and flush periodically. |
| 16 ◐ | `point_shadow.cpp:1381-1384, 620-652` | Every 600 frames there's a synchronous `Map(READ)` on 6 faces per cube, only for a status line. | Read the staging copy a frame late, or put it behind a debug key. |
| 17 ◐ | `prof.cpp:669-700` | The Begin/SetPredication hooks lock, look up, QueryInterface and GetDesc even with `Enabled=0`. | Return early when disabled. |
| 18 ◐ | `foliage.cpp:520-589` | With Recon=1, per-draw IA/VS gets plus 2 locks plus a map insert keep running after the log cap (400). | Gate on `tool || g_reconLogged < 400`. |
| 19 ◐ | `shadow_scale.cpp:381-410` | `RSSetViewports` takes a lock and copies 0.6 KB per call, even when scale is 1. | Copy only in the scaled branch. |
| 20 ◐ | small constant-buffer rewrites | `rc.cpp:645` (passCb per dispatch), `ao.cpp:879` (filter cb), `point_shadow.cpp:781` (light consts), `reflect_clip.cpp:434` (immediate contexts only), `dof.cpp:661/679`, `sssr.cpp:1586/1609` (overlay RTV and cb per Present) | Compare against the last write and skip when the bytes are identical. |
| 21 ◐ | `core.cpp:1170` | `slDLSSSetOptions` is called every frame with unchanged options. | Call it on size change or reset only. |
| 22 ◐ | `ao.cpp:310-398` | GTAO textures stay allocated after switching to CORTAO. | Release them on mode switch. |

Minor items, not ranked (◐):
- `rc_merge.cpp:1468-1490`: a lock and lookup per command list while merge is off.
- `shadow_scale.cpp:164-222`: a lock and `GetResource` COM churn per DSV bind.
- `point_shadow.cpp:1099`: `OnMap` does a QueryInterface before checking `GetType`.
- `gloss`, `skin`, `wet` and `dbgvars` each stat `dsr_lights.ini` every 30 frames; one shared stamp would do.
- `reflect_scale.cpp:59,507`: `s_srvHeld` can grow without bound.

## Existing switch to A/B
`pshadow.SunTwoSidedFused`:
- Live value is 0 on the globals and all 17 maps: the game's draw plus a back-face replay.
- `1` is one fused draw per caster.
- `2` is the same with the GS kept bound between casters. `docs/menu-settings.md:460` suggests 2.

Either 1 or 2 removes the ~634 replay draws per frame. The same doc line says the depth map was identical for 0, 1 and 2 in the author's 4060 Ti tests. That's measured, not proven, so confirm with a depth diff. It also has to go into all 17 map profiles, or each map will revert it.

## Checked clean (don't re-audit)
- Custom TAA does nothing with DLAA on.
- The tonemap module is idle.
- DOF autofocus is off.
- RC merge costs nothing when off.
- The closed menu builds no ImGui frame.
- Per-frame `Create*View` calls are all cached.
- PCSS cb11 is immutable.
- The sun cache only allocates cascade 3.
- The vol_fog readback is DO_NOT_WAIT.
- CORTAO grids are exact, and every mip is read.
- D3D11State does a full save/restore only a handful of times per frame.

## Rejected (would change pixels)
- Sharing the CORTAO pyramid with Hi-Z: the formats are packed differently.
- Moving GS `Inverse()` to the CPU: the fp32 results differ.
- Replacing the two-sided GS with a raster state: BeyondCut changes the output.
- Deferring caster replays: VS cb0 is re-mapped per draw.
- Skipping CORTAO when the game's AO toggle is 0: Family B and the player light still read it.
- Reusing CORTAO's normal: it's dithered to 10 bits.

## Suggested order
1. Get a baseline from the profiler. `dsr_prof.ini` has to be **created** in the game folder with `[Prof] Enabled=1`, which is a game-folder write the user approves. The profiler's hooks add their own overhead, so leave it on for both the before and after runs.
2. Do the low-risk S items: 2, 4, 14, 15, 17, 5.
3. Do #1 (RC tagging-only), the biggest single GPU and VRAM win.
4. Do 3 and 7, the per-draw bound-state record.
5. Then the GPU copy items 10 and 12.
6. Verify each with a depth or colour diff, or a RenderDoc capture.
