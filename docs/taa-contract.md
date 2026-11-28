# TAA contract (branch `taa`, lead lane; v1 2026-11-23)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.


Goal: replace the game's 2014-style TAA resolve with the best vendor-neutral TAA we can build (no DLSS / XeSS-XMX),
plus AMD CAS sharpening (after the tonemap, section 5), live A/B against vanilla from the ini / in-game menu. The Streamline DLAA path
(`[DLAA] Enabled=1`) stays as it is and wins over everything here when it is on.

Lanes: **lead** (`taa`, `.wt_taa`) owns `src/core.cpp`, `CMakeLists.txt`, `include/taa.h`, `src/taa.cpp`,
`shaders/taa/compile.py`, the menu rows, merging and the frozen DLL. **taa-resolve** owns
`shaders/taa/taa_resolve.hlsl` (+ any `shaders/taa/*.hlsli` it includes) and `tools/taa_harness/`.
**taa-cas** owns `shaders/taa/taa_cas.hlsl` and `tools/cas_test/`. Branch both lanes from `taa` at this contract's commit,
and touch nothing else. Ask the lead for any change to this file.

## 1. Recon facts

Sources: `src/core.cpp` (7a8c18f), `analysis/ResolveTAA.dxbc.txt` and fxc `/dumpbin` of `analysis/shaders/*.fpo|vpo|cpo`,
and `dsr_dlaa.log` in the game root (sessions 399587, 401547 and 404365, all with `Enabled=0 EffectsWithoutDlaa=1 Jitter=1`).
There are no RenderDoc captures on disk (`analysis/captures` is empty). Items marked **assumed** are checked at runtime
by `taa.cpp` (section 4.6), which falls back to vanilla if a check fails.

### 1.1 Jitter
- **Vanilla DSR does not jitter.** ResolveTAA has no jitter or unjitter term, and `gFC_FrameIndex` / `gVC_NoiseParam`
  are declared but unused. The only jitter in the frame is the DLL's patch.
- **The DLL's patch is off when `[DLAA] Enabled=0`.** `JitterSceneConstants` returns early on `!g_dlaaEnabled` or
  `g_outputWidth == 0`, and `g_outputWidth` is set only by the DLAA-only `EnsureOutput`. The UpdateSubresource /
  Map `mayJitter` gates and the Present-boundary advance check `g_dlaaEnabled` too. The live log agrees: every
  "Jitter consistency" line reads "this frame 0 patches". So the user has been playing unjittered since 2026-11-21.
- Sequence: `JitterForEpoch(e)` = Halton(2,3) at phase `e % 8 + 1`, minus 0.5, in pixels (x right, y down). The epoch
  advances at TAA execute (`JitterBoundary=2`). The patch is row0 += dx·row3 and row1 −= dy·row3 on the camera
  view-projection at cbuffer offset 0 (`gVC_WorldViewClipMtx`), with dx = 2·jx/W and dy = 2·jy/H.
- **Mixed epochs** (19-28 draws per frame on the previous epoch; parked by the user): for a custom TAA these draws are
  off by one Halton step (< 1 px), so they act as a slightly different jitter sequence on a few objects. Clamping
  absorbs that. It is not a blocker. `ResolveFrameJitter` still reports the dominant epoch, which is what the resolve
  must use.
- **Effects under jitter:** RC merge (`JitterCompensation`) and SSSR take `camera.jitterPx`. Vol fog compares only the
  unjittered z/w rows. RC / SSSR / vol / AO ran jittered under DLAA until 2026-11-21. **Never run with jitter:** planar
  reflections (reflect clip/scale), PCSS, POM, PTDE DoF and bloom, bonfire, the AO P2/P3 work, and the point-light
  shadows. Post-TAA depth readers (DoF `DofRate` reads raw depth t1.x; LightShaft) see jittered depth under any route.
  These are A/B risks (section 7), not known breakages.
- **Assumed: object motion t3 carries the current jitter.** The velocity pass's current matrix is the patched
  offset-0 camera matrix, while its previous-frame matrix is not patched, because the matcher patches only the
  camera buffer. So t3 (object pixels only) would hold `(curr_jittered − prev)`. The resolve gets
  `ObjMotionJitterUv` (host-set) to subtract this. Its ini switch `[TAA] UnjitterObjectMotion` lets the user A/B it.

### 1.2 Inputs and outputs of the TAA draw (`FRPG_Fil_ResolveTAA`, hash 65ececa0…)
- VS: vertex-id strip (`Draw(4,0)`), o1 = uv in [0,1] (v = 0 at the top). PS input: `SV_Position`, `TEXCOORD0.xy`.
- **t0** current HDR colour, 2560x1440 **R11G11B10_FLOAT (26)**. It already holds RC / SSSR / AO / fog (the split runs
  them before the draw) and the particles. **t2** depth, **R24G8_TYPELESS (44)**, standard Z (near = 0), read as
  `.x`. It is linearised by `cb0[8].w / (d·cb0[8].z + cb0[8].y)`. **t3** motion, **R16G16_FLOAT (34)**:
  `t3.x < 1` means an object vector (uv curr − prev, +y down after the shader's `(x, −y)` flip). `t3.x >= 1` means
  "reproject from depth" through `cb0[58..61]` (clip → world, camera-relative), `+cb0[78]` (camera delta), then
  `cb0[74..77]` (previous view-clip).
- **t1** history. The vanilla shader reads it bilinear through s1. Format and ownership **assumed**: it is the game's
  own ping-pong, last frame's TAA RTV0, R11G11B10.
- **t4: assumed = last frame's o1** (R16G16_FLOAT). Vanilla reads `t4.y < 0` at the history uv: "the previous pixel was
  a moving object". If the current pixel and its 3x3 are not moving, that forces the current frame (disocclusion behind
  characters).
- **RTV0** = the TAA target, same size and format as t0 (R11G11B10). The profiler row `RT2 2560x1440 f26,f34 | DSV -`
  is this draw: no DSV, **RTV1 = R16G16_FLOAT**.
- **o1 (RTV1), must stay bit-compatible:**
  `o1.y = (centre t3.x < 1) ? −linZ : +linZ`, where linZ is the linear depth of the **closest-depth texel in the 2x2
  gather** (vanilla dilation).
  `o1.x = 1 / length( v · saturate(cb0[57].z / |v|) · cb0[57].xy )`, where v = the dilated uv velocity of vanilla
  (object vector or depth reprojection, before any unjitter).
  Consumers: the next frame's TAA (t4), `FRPG_Compute_MotionBlurTiles` (t1.y) and `FRPG_Fil_MotionBlurFinal` (t2.yx).
  `FRPG_Fil_MotionBlurPre` computes the same pair when TAA is off. Motion blur is never bound in the user's logs
  (setting off), but the pair must stay exact so turning it on still works. `Dof*` read raw depth, not o1.
- cb0 is the game's `$Globals` (1264+ bytes; `kRequiredConstantBytes`). Used: `[8]` depth linearisation, `[12]`
  (W, H, 1/W, 1/H), `[56].x` velocity-length feedback gain, `[57].xyz` blur scale and clamp, `[58..61]` clip→world,
  `[74..77]` previous view-clip, `[78]` camera delta.

### 1.3 Post chain and particles
- First-bind order, identical in all three sessions (per-frame order is not logged; DoF and tonemap module logs agree):
  `SubsurfX/Y > (Sfx sprites) > DepthCopy > Bilateral > ResolveTAA > Dof_* > SampleLumInitial > DownScale4x4 >
  SampleLumFinal > CalcAdaptedLum_PBL > BrightPassFilter > GaussBlur5x5 > Bloom > LightShaft > HDR_PBL_ColAdj
  (tonemap; o0.a = luma) > UI`.
- **FxAA2 / FxAA2_High, MotionBlur* and CameraBlur are never bound** in any session. FxAA does not run with TAA on,
  and the game has no sharpening pass.
- **Particles:** `Sfx_SimpleSprite*` / `Sfx_SimpleSprite_Depth*` bind before ResolveTAA, so they are in t0. The
  `_Depth` variants read depth (soft particles). The velocity pass is the separate `RT1 f34 | DSV f44` segment (about
  80 draws per frame, characters and objects), so **particles and alpha write neither depth nor motion**: they
  reproject with the background. The resolve must keep them from smearing (luma/variance clamp, and more current-frame
  weight where t0 differs strongly from the clamped history). A reactive mask would need its own capture pass, which
  v1 does not have.

## 2. Route: **A, a pixel-shader swap at the game's TAA draw**

At the TAA draw, `taa.cpp` binds our PS and adds our own history, sampler and cbuffer. It issues the same
`Draw(4,0)` into the same RTV0 / RTV1, with RTV2 = our history, then restores the state. **Why not B:** B (the DLAA
split slot with our evaluator, history and the 0.1 ms mvec compute pass) must still run or re-create the vanilla draw
for o1, then copy the result. That costs more than vanilla (0.25 ms) plus the 0.3 ms budget. A costs one fullscreen
pass, reads the motion directly (no mvec pass), and keeps o1 in the same draw.

Requirements and how the host meets them:
- **Works without Streamline / nvngx.** Today `InitializeDevice` returns false without `g_streamlineReady`, so no
  hooks install (RC, SSSR and this TAA would be dead on AMD or Intel). Lead change in core.cpp: install the D3D hooks
  whenever the device is created, and run the Streamline / DLSS setup only if Streamline initialised. Without it,
  `g_dlaaEnabled` is forced false (F9 no-op, logged). Test: `sl.interposer.dll` renamed.
- **`Enabled=1` path untouched.** When DLAA is on, `taa::` does nothing: no PS swap, the jitter as today (CAS, after the tonemap, still runs).
- Needs the native pre-TAA split (`SplitCommandList=1`), which exists. Mode=1 forces the native split and
  `BuildConstants` even with `EffectsWithoutDlaa=0` (the effects themselves stay off in that case).

## 3. Jitter plan
- Jitter active ⇔ `[DLAA] Jitter=1` and (DLAA on, or `[TAA] Mode=1`). **Mode=0 stays unjittered** (= today, exact
  vanilla). Switching Mode resets our history.
- Sequence: Halton(2,3), `[TAA] JitterPhases` (default **8**, range 4..32, live), `[TAA] JitterScale` (default 1.0, range
  0..1, live; 0 = no jitter, still the new resolve). At native resolution, 8 phases already match the effective
  history length (current weight 0.05-0.1). The resolve must not depend on the phase count.
- The jitter width and height come from the TAA target (a new `g_jitterW/H`, set at the TAA draw), not from DLAA's
  `g_outputWidth`.
- The resolve gets the **current and previous jitter in pixels, as rendered** (the dominant executed epoch, written
  at execute time; section 4.3).
- Texture LOD bias: `[TAA] MipBias` (default **0**, range −1..0, **Restart**). A `CreateSamplerState` hook adds it to
  anisotropic and mip-linear samplers. It is optional: the lead builds it only after the core works, and the A/B decides
  the default (−0.5 is the usual native-TAA value).

## 4. What the resolve shader gets (taa-resolve lane)

### 4.1 Program
`shaders/taa/taa_resolve.hlsl`, entry `main`, `ps_5_0`, compiled by `shaders/taa/compile.py` (/O3 /WX) into
`shaders/taa/generated/g_taaResolvePS.h` (variable `g_taaResolvePS`). Input signature exactly the vanilla one:
`float4 pos : SV_Position, float2 uv : TEXCOORD0`.

### 4.2 Bindings (the host guarantees these; the vanilla ones are left as the game bound them)
| slot | what | format |
|---|---|---|
| t0 | current colour (jittered, linear HDR) | R11G11B10F |
| t1 | game history (vanilla). **Do not use** | R11G11B10F |
| t2 | depth (`.x`, standard Z) | R24_UNORM_X8 view |
| t3 | game motion (section 1.2 convention) | R16G16F |
| t4 | previous o1 (**assumed**; `Params1.z` says whether the host verified it) | R16G16F |
| t5 | **our history**: last frame's resolved, unsharpened, linear HDR; `.a` free for the resolve | R16G16B16A16F |
| s0 | ours: linear, clamp, no mips | |
| s1-s4 | the game's (as vanilla) | |
| b0 | game `$Globals` (section 1.2) | |
| b1 | ours, `TaaParams` (4.3) | |

Outputs: `SV_Target0` → the game target (R11G11B10F, linear HDR, ≥ 0, finite). `SV_Target1` → **o1, bit-exact
vanilla** (1.2). `SV_Target2` → our history (R16G16B16A16F, the next frame's t5).
o0 = o2.rgb is fine.

### 4.3 `cbuffer TaaParams : register(b1)` (written on the immediate context just before the TAA draw executes)
```hlsl
cbuffer TaaParams : register(b1)
{
    float4 Size;             // W, H, 1/W, 1/H of the target
    float4 Jitter;           // xy = this frame's jitter in pixels as rendered (+x right, +y down); zw = previous frame's
    float4 ObjMotionJitterUv;// xy = add to t3 object vectors (after vanilla's (x,-y) flip) to remove the baked jitter;
                             //      0 when UnjitterObjectMotion=0 or no jitter. zw = 0 (reserved)
    float4 Params0;          // x = CurrentWeightMin (default 0.06; [TAA] Blend), y = CurrentWeightMax (default 0.25),
                             // z = ClipGamma (variance clip sigma, default 1.0; [TAA] Clip), w = HistorySharpness
                             //     (Catmull-Rom 0 = bilinear .. 1 = full, default 1.0; [TAA] HistorySharpness)
    float4 Params1;          // x = Reset (1 = ignore t5, output current), y = AntiFlicker 0..1 ([TAA] AntiFlicker,
                             //     default 0.5), z = t4IsPrevO1 (1 = verified), w = Debug view ([TAA] Debug: 0 off,
                             //     1 velocity, 2 current weight, 3 disocclusion/reject)
    float4 Params2;          // x = frame index (uint as float, wraps 2^24), y = JitterPhases, zw = reserved (0)
    // Appended 2026-11-23 for lane taa-resolve (docs/taa-resolve-integration.md). Switches: < 0 = off (ini 0).
    float4 Params3;          // x = VelRefPx ([TAA] VelRef), y = LockStrength (ThinLock), z = Reactive, w = JitterWeight
    float4 Params4;          // x = SpatialFallback, y = reserved (0), z = ClipGammaMotion, w = DisoccTol
    float4 Params5;          // x = LockFrames, y = LockMaxVelPx (LockMaxVel), z = FrameScale (frame time x 60, host
                             //     measured at execute time, 0.25..4), w = 0
};                           // 144 bytes
```
The resolve lane may ask for more fields. It **appends** them, the lead updates this section and `taa.cpp`, and
nothing is reordered.

### 4.4 Behaviour the lead expects (taa-resolve owns the algorithm)
Reverse-reprojected history from t5 (Catmull-Rom, 5-tap), velocity dilation of vanilla (closest depth over 3x3 or
2x2), the vanilla t3/depth velocity convention, and the jitter-aware current-sample reconstruction (unjittered via
`Jitter.xy`, Blackman-Harris or similar weights). Variance or YCoCg clipping in a perceptual space, luma-weighted
blending (anti-flicker), disocclusion from t4 and the depth or velocity confidence. Output and history finite and
≥ 0. No NaN from R11G11B10 inputs (no negatives exist; inf is possible: clamp to 65504 before use).

### 4.5 Harness (taa-resolve lane, `tools/taa_harness/`)
CMake target `taa_harness`. The lead adds it with a GLOB over `tools/taa_harness/*.cpp`, `EXCLUDE_FROM_ALL`, output
`bin/test`, linking `d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib` like `burg40_test`. Run as `taa_harness [warp]`,
exit code 0 = pass. Minimum checks:
- **o1 bit-exact** against the shipped vanilla bytecode (`analysis/shaders/FRPG_Fil_ResolveTAA.fpo`) on random t0, t2,
  t3 and t4 and a real cb0 (the log's "Raw TAA constants" rows). This is the same idea as `tools/tonemap_test`.
- Convergence on a static jittered scene (edge error falls); a moving-edge ghosting test; NaN/inf input; timing at
  2560x1440 on the real GPU.

### 4.6 Host side (`taa.cpp`, lead)
- **Record time** (deferred context, in `DrawCommon` at the TAA draw, after the native split). If Mode=1, DLAA off,
  the program is built and the checks pass:
  - bind PS `g_taaResolvePS`, t5 = H[read], s0 and b1;
  - set the OM to RTV0, RTV1 and H[write] (no DSV, as vanilla);
  - issue the game's draw;
  - restore PS, t5, s0, b1 and the OM.
  The ping-pong parity is `capture.seq & 1`: write H[p], read H[p^1]. Both histories are re-created when the target
  size changes.
- **Execute time** (immediate context, `ApplyDeferredTaa` for a native capture): `UpdateSubresource(b1)` with the
  resolved jitter (`ResolveFrameJitter`), the previous frame's jitter, the knobs, and Reset. Reset = mode just
  switched, size changed, the capture reads an H that the last executed capture did not write, or a camera cut
  (`g_resetDlaa`-style).
- **Fallbacks.** Immediate-context TAA draw: everything at draw time. Split failed: b1 written at record time with
  the record epoch (logged once).
- **Runtime checks** (logged once, plus a 600-frame summary): the descs of t0, t1, t2, t3, t4, RTV0 and RTV1. Is t1(N)
  the resource of RTV0(N−1), and is t4(N) that of RTV1(N−1)? On a format or size mismatch, the frame falls back to
  vanilla (game PS, no swap). `Params1.z` = the t4 verdict.
- GPU timer: `prof::Scope(context, "taa resolve")` (an `ours: …` row; on deferred contexts the profiler segments by
  draw). CAS has its own timing in `cas.cpp`.

## 5. CAS (taa-cas lane) - AMENDED 2026-11-23 (placement ruling, parent session)
CAS does **not** run at the TAA draw. It runs once, after the final tonemap (`FRPG_Fil_HDR_PBL_ColAdj`) and before the
HUD, in `src/cas.cpp`, hooked from `tonemap.cpp` (`docs/cas-integration.md`). The reasons:
- CAS is made for display-referred values;
- a pre-bloom HDR pass would halo highlights;
- in Mode 0 it would feed the vanilla history;
- it also runs with DLAA.

The ini is `dsr_taa.ini [CAS] Sharpness` (0..1) and `Ramp`; the menu group is "Sharpening". The TAA host (`taa.cpp`)
draws no CAS pass and has no `[TAA] Sharpness` key. The earlier in-TAA-draw design (`shaders/taa/taa_cas.hlsl`, host
copy in Mode 0, fullscreen VS) is dropped.

## 6. GPU budget
User resolution **2560x1440** (log). Vanilla TAA draw ≈ **0.25 ms** (`[prof]` row `RT2 2560x1440 f26,f34`). Target:
new resolve + CAS (after the tonemap) ≤ **0.55 ms**, i.e. ≤ 0.3 ms over vanilla: resolve ≤ 0.45 ms, CAS ≤ 0.08 ms. The extra memory is two
2560x1440 RGBA16F histories (2 × 29.5 MB). The Undead Burg dragon view runs at 76-81 % GPU at 60 fps, so there is
about 3 ms of headroom there and the TAA budget holds.

## 7. ini and menu (`dsr_taa.ini`, section `[TAA]`, all live unless marked; re-read about every 30 frames and on
menu writes)
| key | default | range | meaning |
|---|---|---|---|
| Mode | 1 | 0/1 | 0 = vanilla game TAA, 1 = new resolve (default since 2026-11-23; DLAA Enabled=1 still wins) |
| Blend | 0.06 | 0.02..0.25 | minimum current-frame weight (lower = steadier, more ghosting) |
| BlendMax | 0.25 | Blend..1 | current-frame weight for fast motion (Params0.y, CurrentWeightMax; advanced) |
| Clip | 1.0 | 0.5..2.0 | variance clip width |
| HistorySharpness | 1.0 | 0..1 | history resampling sharpness (1.0 won every harness scene) |
| AntiFlicker | 0.5 | 0..1 | luma-weighted blend strength |
| UnjitterObjectMotion | 1 | 0/1 | subtract the jitter baked into t3 object vectors |
| JitterPhases | 8 | 4..32 | Halton length |
| JitterScale | 1.0 | 0..1 | jitter amplitude |
| Debug | 0 | 0..3 | resolve debug views |
| ThinLock | 1.0 | 0..1 | thin-feature lock, 0 = off |
| Reactive | 0.5 | 0..2 | particle / fog responsiveness, 0 = off |
| VelRef | 8 | 1..64 | px/frame for the moving-pixel settings (advanced) |
| JitterWeight | 0.5 | 0..1 | weight by sample distance, 0 = off (advanced) |
| SpatialFallback | 1.0 | 0..1 | 3x3 reconstruction on rejection, 0 = off (advanced) |
| ClipGammaMotion | 0.75 | 0.25..2 | clip width multiplier in motion (advanced) |
| DisoccTol | 0.1 | 0, 0.02..0.5 | depth disocclusion tolerance, 0 = off (advanced) |
| LockFrames | 12 | 2..32 | lock lifetime (advanced) |
| LockMaxVel | 1.5 | 0..8 | lock off above this motion (advanced) |
| MipBias | 0 | −1..0 | texture LOD bias (**Restart**, optional, later) |

Menu: category `Anti-aliasing & Upscaling`, group `TAA`. Mode as a dropdown (Vanilla / New). CAS has its own group,
`Sharpening` (`[CAS] Sharpness` 0..1, section 5).
Blend, Clip, HistorySharpness and AntiFlicker as sliders; the rest under advanced.

## 8. In-game A/B list (for the report)
Static camera on edges (railings, Firelink roofs), with Mode 0 ↔ 1 and `[CAS] Sharpness` 0 / 0.3 / 0.6. Walking with
foliage and railings in view (ghosting, shimmer). Fast camera turns (smearing, disocclusion). Particles and fog
(bonfire embers, Depths fog, sprite ghosting). Bonfires (flicker). Characters moving against bright backgrounds
(`UnjitterObjectMotion` 0 ↔ 1). Jitter-only regressions to watch: planar water reflections, PCSS edges, POM, DoF
focus edge, light shafts.
