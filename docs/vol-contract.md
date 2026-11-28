# Volumetrics contract (fog, sun shadows in the medium, light shafts)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.


Owner: volumetrics recon. Status 2026-11-21: **stage 0**. The facts below come from static analysis of the
game's shaders. A probe build is committed but has **not been run in game yet**. Every item is marked
**[verified]** (seen in bytecode or in an existing game log), **[probe]** (the probe logs it, needs the run) or
**[assumed]**.

Hard requirement from the user: the fog's light direction must be the directional light of the loaded map, so
that the shafts line up with the shadows on screen.

Sources: the vanilla `FRPG_FlverPBL_fpo_DX11` (1989 programs, `metal_roughness_patch/original/`), the installed
`FRPG_FlverPBL_vpo_DX11`, `FRPG_Filter_DX11`, `FRPG_SfxPBL_DX11` and `FRPG_Deferred_DX11`, disassembled with
`patch_shaders.disassemble`. Twelve `FRPG_Sfx_DifSpcBmp*` programs keep `#line` and variable names
(`FRPG_ShadowFunc.fxh`, `FRPG_Common.fxh`, `FRPG_Common_ForwardPBL.fxh`), and those names the code below.

---------------------------------------------------------------------------------------------------------

## 1. Two lit `$Globals` layouts [verified]

The forward FLVER pixel programs come in two cbuffer layouts. Reading `cb0[73]` is valid only for family A.

| Constant | Family A (named `gFC_*`, CB0[103]) | Family B (`DL_FREG_nnn`, CB0[183..209]) |
|---|---|---|
| ShadowLightDir (direction the light travels) | `cb0[73]` `gFC_ShadowLightDir` | `cb0[175]` `DL_FREG_175` |
| ShadowMapParam (x NdotL bias, y fade start, z fade scale, w NdotL scale) | `cb0[21]` | `cb0[121]` |
| ShadowColor | `cb0[22]` | `cb0[122]` |
| ShadowStartDist (4 cascade splits, view z) | `cb0[23]` | `cb0[123]` |
| ShadowMapMtxArray[4] (rows, dp4 with camera-space world) | `cb0[40..55]` | `cb0[140..155]` |
| ShadowMapClamp[4] | `cb0[56..59]` | `cb0[157..160]` |
| shadow-rate exponent (`.z`) | `cb0[101]` (`gFC_DebugPointLightParams`) | `cb0[186]` |
| view-clip of `v1` (cluster lookup) | `cb0[63..66]` `gFC_WorldViewClipMtx` | `cb0[165..168]` |
| FogCol (rgb, w = max fog) | `cb0[12]` | `cb0[103]` |
| Ls* scattering block | `cb0[13..18]` | `cb0[104..109]` |
| LsSunColor (rgb, w = scatter blend) | `cb0[19]` | `cb0[110]` |
| LsLightDir (w = distance scale) | `cb0[20]` | `cb0[111]` |
| DirLightVec[3] / DirLightCol[3] / count | (HemDir3 only) | `cb0[92..94]` / `cb0[95..97]` / `cb0[198].x` |
| exposure | `cb0[88].x` | not in this layout (`cb0[205].x` in the Sfx variant) |

Program counts, from RDEF reflection of all 1989 programs: 919 family A (237 with the cascaded lookup), 919
family B (60 cascaded through the `DL_FREG_140A` array, plus 228 legacy `HemDir3` programs that declare the same
registers as `DL_FREG_140/144/148/152` and read t7 as **RGB-packed depth**, not a comparison sample), and 150
with neither layout. The probe classifies every program at `CreatePixelShader` from its RDEF, by variable name.
It does not use a unit-length heuristic.

The same split is visible in `metal_roughness_patch/build/patch_report.json`. The sun-lobe planner found the
ShadowLightDir register at 73 in 238 programs and at 175 in 130.

## 2. The sun direction is the shadow light (question 1)

### 2.1 What the lit shaders use

- **Shadow and NdotL term** [verified]. In the cascaded receivers (`FRPG_ShadowFunc.fxh` lines 434–442):
  ```
  dp3 r1.x, cb0[175].xyzx, r5.xyzx     // NdotL = dot(ShadowLightDir, N)
  add r1.x, r1.x, cb0[121].x
  mul_sat r1.xz, r1.xxzx, cb0[121].wwzw  // fShadow (back-facing = shadowed), dist fade
  ```
  The family A twin (`FRPG_Gst_DifSpcBmpMul___Csd_HemEnv`) has the same code with `cb0[73]` / `cb0[21]`. So the
  receivers bias and back-face their shadows along `ShadowLightDir` [verified]. Light arrives from
  `L = -ShadowLightDir`. That sign matches `lighting_patch.py --sun-sign` and the first RC capture,
  (0.372, -0.866, -0.335), which points down.

  Whether the **caster pass** renders the atlas along the same direction is **verified** offline by the vol
  harness (2026-11-21): it matches to within 0.0005° in every fixture.

  The light axis of a cascade matrix is **`normalize(cross(row0.xyz, row1.xyz))`**: the direction along which
  atlas u and v do not change. It is **not** the z-row.
  - Rows 2 and 3 are perspective-warped; row 3 is not `(0,0,0,1)`.
  - In Firelink, the z-row is almost perpendicular to the light.

  The probe logs that cross product (`light axis`) next to ShadowLightDir. It must equal ±ShadowLightDir.
- **No analytic sun lobe in `HemEnv`** [verified; ggx-lighting-findings]. Outdoor "sunlight" is baked into
  lightmaps and probes. The 48 family B programs with `gFC_DirLightVec` run a GGX loop over up to 3 directional
  lights, `L = -cb0[92+i]`, colour `cb0[95+i]`, count `min(3, cb0[198].x)`.
- **Atmospheric scattering uses its own direction** [verified]. The phase is
  `cosθ = dot(V, gFC_LsLightDir)` (A `cb0[20]`, B `cb0[111]`). That is the direction of the visible sun in the
  sky, and it can differ from the shadow light.

### 2.2 Decision

The fog light direction is `L = -ShadowLightDir`, taken from the cascaded lit capture of the same frame (§4.3).
That is the only choice that lines the shafts up with the shadows, because the shadow map was rendered with it.
The probe cross-checks it against the cascade-0 light axis `normalize(cross(row0.xyz, row1.xyz))`, logged as
`light axis`. The z-row is not the light axis (see §2.1). The two must be parallel [verified offline]. `LsLightDir` and `DirLightVec[0]` are logged for comparison only.

### 2.3 Variation within a frame [probe]

During a burst the probe reads every lit draw's cbuffer. It reports the distinct ShadowLightDir values per
family, with draw counts. One value per family means there are no per-mesh banks. More than one means we
must use the value of the cascaded draws (the ones that sample the atlas). We do **not** average.

### 2.4 Colour and intensity [assumed, probe logs the candidates]

- There is no "sun colour" for direct light in `HemEnv`.
- The candidates are `LsSunColor.rgb` (scattering sun colour; `.w` is the scatter blend amount, so 0 means no
  scattering), `DirLightCol[0]` (family B only) and `ShadowColor` (how strongly shadows darken the scene).
- Proposal: in-scatter colour = `LsSunColor.rgb × SunIntensity` (ini), with the ini key `SunColor` as an
  override. Decide after the probe run.

### 2.5 Maps with no sun [probe]

Per scene, the probe logs the number of shadow-pass draws into the atlas, the number of cascaded lit draws,
ShadowColor, ShadowMapParam and `LsSunColor.w`. The sun term will be switched off when any of these holds:

- no atlas draws or no cascaded lit capture this frame;
- `max(ShadowColor.rgb) < 0.01`;
- the ini key `Sun=0`.

The ambient fog stays on in all of these cases. Which signal is reliable will be decided from the Tomb, the
Depths and an interior.

## 3. Vanilla fog (question 3) [verified]

**No fog post pass [assumed].** The `FRPG_Filter` constants are unnamed (`DL_FREG_*`), so this rests on reading
the programs. None of them has the lerp-to-constant / extinction shape below, but this was not checked
exhaustively.

**Fog in the lit programs [verified].** Fog is applied at the end of the lit forward programs that read
`FogCol`, in gamma space, before the exposure multiply. In family A, `gFC_FogCol` is used in 712 of the 920
programs that declare it. The others are mostly the shadow-less variants.

1. **Distance fog**, in `CalcGetFogCol` (`FRPG_Common.fxh` lines 826–827). The VS computes
   `fog = (clip.w - gVC_FogParam.x) * gVC_FogParam.y`. `gVC_FogParam` is VS `cb0[7]` in all 676 vertex
   programs. The PS then does:
   ```
   mov_sat r1.w, v2.w ; mul_sat r1.w, r1.w, cb0[103].w    // rate = sat(sat(fog) * FogCol.a)
   lerp(colour, FogCol.rgb, rate)
   ```
   The fog is linear in view depth, with a start and a scale. It has no height term.
2. **Light scattering**, a Hoffman–Preetham daylight model (`FRPG_Common.fxh` 842–867):
   - extinction = `exp2(-d * Beta1PlusBeta2 * LsLightDir.w * 2.0814)`;
   - in-scatter = `(BetaDash1·(1+cos²θ) + BetaDash2·HG(g, cosθ)) · OneOverBeta1PlusBeta2 · (1 - ext) · LsSunColor.rgb · TerrainReflectance.w`;
   - result = `lerp(c, c·ext·TerrainReflectance.rgb + inscatter, LsSunColor.w)`.

   So vanilla already has a homogeneous, unshadowed sun in-scatter term, with its own direction.

`FRPG_Fil_LightShaft` exists in vanilla. It is a 10-tap radial blur toward a screen point `cb0[69].xy`, with
length / intensity / decay in `cb0[70]`. The probe counts its draws [probe]. If it draws, `cb0[69]` is the
game's on-screen sun position.

**Recommendation: layer on top of vanilla for v1. Do not replace it.**

- Vanilla fog and scattering are already in the colour at the TAA point. They carry each map's colour and mood.
- Our medium adds only the shadowed sun in-scatter (the shafts) and an optional small extra density.
- The in-scatter is tinted by `FogCol.rgb` / `LsSunColor.rgb` of the frame, so it follows each map.
- If replacement is wanted later, the method is a **constant write** at Unmap (zero `FogCol.w` and
  `LsSunColor.w` in the lit cbuffers), not a shader patch. Our integrator would then take over both terms using
  the same constants.

## 4. Sun shadow source (question 2)

### 4.1 Layout [verified from bytecode and the existing game log]

- The atlas is created at 2048² `R24G8_TYPELESS` (fmt 44) and enlarged x2 by `dsr_shadow.ini Scale=2`. Log:
  `[shadow] depth texture 2048x2048 fmt 44 ... -> SHADOW MAP, created x2`. **The atlas is really 4096².**
- It holds 4 cascades in 2×2 quadrants. Casters set game viewports `[0,0 1024²]`, `[1024,0]`, `[0,1024]`, …
  (pshadow derives the cascade index as `(x>0) + 2·(y>0)`).
- There are two more `512²` shadow maps (also x2).
- The cascade matrices map camera-space world (`v1.xyz`) straight to **atlas** UV and depth. Shaders sample in UV
  space with immediate-offset PCF, which is why the x2 scale needs no matrix change.

### 4.2 Receiver lookup [verified, family B names; family A identical]

```
slice = dot(StartDist < v1.w, 1) - 1                          // v1.w = clip.w = view depth
p     = (dp4 Mtx[slice*4+0..3], (v1.xyz,1))                     // position_in_light
cl    = Clamp[slice] * p.w
p.x  -= (p.x < cl.x)·p.w ; p.y -= (p.y < cl.y)·p.w             // outside the cascade's rect:
p.x  += (cl.z < p.x)·p.w ; p.y += (cl.w < p.y)·p.w             //   pushed out of [0,1]
sc    = p.xyz / p.w
pcf   = Σ_{i,j∈-1..1} t7.SampleCmp(s7, sc.xy, sc.z, offset(i,j)) / 9     // 1 = shadowed
fShadow = min(sat((dot(Dir,N)+Param.x)·Param.w) + pcf, 1)
fade  = sat((Param.y - |v3|)·Param.z)      // |v3| = eye distance (vecEye.w, `dp3 r0.x, v3, v3; sqrt`), not view z
rate  = pow(1 - fade·ShadowColor.rgb·fShadow, Pow.z)            // multiplies the env/ambient term
```

The sampler `s7` is declared `mode_comparison`. Its comparison function, filter, address mode and border are
logged [probe]. The "push out" plus the border colour decide what is outside a cascade.

The `*_Sdw` receivers (`gVC_ShadowMapMtx`, VS `cb0[16..19]`, output in `o2`) use a single matrix. The probe logs
which texture they bind at t7 (atlas or a 512² map) [probe].

### 4.3 Getting it at the TAA point (the implemented capture)

- **Record time.** On every deferred context, the first cascaded lit draw of each command-list segment snapshots
  its `$Globals` through core's CPU cbuffer shadow (`ConstantSnapshot`). It keeps the t7 SRV and the s7 sampler
  (ref-counted). Programs that read the view-clip rows themselves are preferred.
- **Segments.** A context's recording is split at the TAA draw (the TAA list is split there), and segments move
  with the command list at `FinishCommandList`.
- **Execute time.** At `ExecuteCommandList` on the immediate context the segments are merged into the frame in
  execution order. So the capture used at the TAA point belongs to the frame that is being resolved, not to the
  frame being recorded.
- **Frame match [probe].** The capture's view-clip z and w rows (unjittered) are compared with the inverse of the
  TAA's `clipToWorld`. The log reports matched / total, the max residual and the w-row offsets. A non-zero w
  offset with a zero residual on xyz means the two spaces differ by a translation.
- **Atlas intact at TAA [probe].** For every executed segment the probe knows whether shadow-pass draws into the
  atlas came after the first cascaded lit draw. The log reports `atlas drawn after a lit read before TAA in n/N
  frames`. `0/N` means the atlas at the TAA point holds this frame's cascades.
- **View-clip source.** No family B Phn/Gst cascaded program reads its view-clip rows (`DL_FREG_165`), and 17
  family A Phn programs don't read theirs. So with each capture the probe also snapshots VS `cb0[0..4]`: the
  view-clip of the same world space plus `gVC_CameraPos`. GATE-0 uses the PS rows when the program reads them,
  else the VS rows. The log line `GATE-0 uses PS|VS` says which.
- **Translation check [probe].** Rotation rows cannot see a one-frame lag while walking straight. The captured VS
  `gVC_CameraPos` is compared with the TAA's absolute eye. The log reports `within 1 cm in n frames` and the
  max delta. A delta equal to the camera's distance from the origin would mean the VS position is
  camera-relative.
- **Race caveat [assumed].** `ConstantSnapshot` is keyed per buffer, not per context. If two deferred contexts
  share one `$Globals` buffer, a snapshot can be the other context's bytes. A frame-match miss shows this up.

**Recommendation:** sample the game's own atlas, with the frame's capture (t7 + s7 + rows), at the TAA point.

The fallback, RC voxel sun visibility (0.25 m voxels, needs RC on), is not recommended:

- it is coarse;
- it cannot reproduce the exact shadow edges;
- it violates "works with RC off".

GATE-0 decides.

### 4.4 GATE-0 debug view (implemented in the probe, default off)

**What it does.** At the TAA point, after `rc::Evaluate` and `sssr::Evaluate` and before DLAA, it draws one
full-screen triangle into the TAA input colour:

1. reconstruct the receiver-space world position from depth with the **inverse of the captured view-clip**,
   which is space-agnostic (the eye is the inverse applied to clip `(0,0,1,0)`);
2. run §4.2 exactly: cascade select, clamp push, 3×3 `SampleCmpLevelZero` with the game's own s7, fade,
   ShadowColor and the pow exponent.

The NdotL back-face term is left out, because it is not a cast shadow and volumetrics do not need it.

**Modes** (`Debug` ini key, or cycle with **Delete**):

| Mode | View |
|---|---|
| 1 | Multiplies the scene by a red tint where the reconstruction says "shadowed". The red must sit **exactly** on the game's cast shadows and nowhere else. Faces turned away from the sun are dark in the game but not red, which is expected. |
| 2 | Shows the reconstructed `rate` (grey). Sky is blue; magenta means before the first split. |
| 3 | Cascade index colours (red / green / blue / yellow for 0–3), darkened in shadow. Shows the split distances and the cascade borders. |

**Pass criteria.**

- In mode 1, there is no offset between the red and the dark shadows, including while the camera moves.
- Mode 1 does not lag by one frame while turning.

**Failure modes.**

| What you see | Cause |
|---|---|
| A constant offset | A position-space error (§4.3 w offset). |
| Correct when still, sliding while turning | A frame mismatch. |
| Noise or missing shadows | The atlas was overwritten. |
| Nothing at all | No capture. The log says `GATE-0 skipped: ...`. |

**Cost:** one full-screen pass with 9 comparison taps. That is well under 0.2 ms, and only while it is on.

## 5. Injection point and grid (question 4)

**Where.** `EvaluateDlaa` in core.cpp, after `rc::Evaluate` / `sssr::Evaluate`, before the DLSS evaluate.
HDR colour (R11G11B10, render-target bindable [probe: GATE-0 says so if not]), depth (`R24_UNORM_X8` SRV) and the
TAA camera are all available there.

**Dependency, stated plainly [verified]:** this path runs only when DLAA (F9) is on. `ApplyDeferredTaa` and the
immediate path both return early when `g_dlaaEnabled` is false. With F9 off the probe still logs, but GATE-0 and
any future fog do not draw. The probe and the fog do not need RC, AO or SSSR (they use `g_sssrCamera`, which
`BuildConstants` fills whether or not SSSR is on).

**What is already in the colour [probe].** All lit forward draws are recorded before the TAA draw (vanilla fog
included). The TAA list carries ~142 draws after the TAA (log: `Draws recorded after the TAA draw in its command
list: 142 (split)`): bloom, DOF, HDR and UI. During a burst the probe counts, before and after the TAA:

- blended lit draws;
- `FRPG_SfxPBL` particle draws;
- other blended draws;
- `LightShaft`.

Expectation: transparents and SFX are already in the colour at the TAA point.

**Recommended behaviour:**

- Integrate to the **opaque depth only** (the depth buffer does not hold particles).
- Composite with `colour·T + inscatter`.
- At sky pixels (depth == 1), clamp the ray at `MaxDistance` (ini, default 150 m) so the sky gets a bounded,
  horizon-fading amount. Vanilla scattering already tints the sky.
- Accept the known artefact: a transparent surface gets the fog of the opaque behind it. This is small for thin
  media.

**Grid recommendation: a froxel grid, not a per-pixel raymarch.**

- **Layout:** 160×90×64 froxels at 1440p (16-px tiles), exponential depth from 0.5 m to MaxDistance, R16G16B16A16F.
- **Passes:**
  1. *Inject:* one shadow comparison tap per froxel with a per-frame jittered depth.
  2. *Temporal blend:* reproject with the TAA `clipToPrevClip`, history weight about 0.9.
  3. *Integrate front to back:* one CS pass, 160×90 threads.
  4. *Apply:* one full-screen pass with a trilinear lookup.
- **Cost estimate:** about 0.4–0.7 ms on a 4060 Ti, against the 1.5 ms budget.
- **Why froxels:**
  - Cheaper.
  - Temporally stable; DLAA runs after us and smooths further.
  - Extends to clustered point lights later (§6).
  - Gives a 3D texture that a later shader patch could use to fog transparents correctly.
- **Shaft sharpness:** limited by the 16-px tiles. If GATE-1 shows they are too soft, add a half-resolution
  per-pixel refinement (12–16 steps, blue noise) as a second tier.
- **API limits:** D3D11 FL 12_1, SM 5.0, no wave ops. None of these passes need them.

## 6. Clustered point lights (stretch, question 5) [verified layout, assumed usability]

The cluster lookup is in the lit PS (`FRPG_Common_ForwardPBL.fxh` 476–527).

**Cluster grid** (16 × 8 × 24):

| Axis | Mapping |
|---|---|
| x, y | Screen tiles: `clusterCoords.xy = floor((clip.xy·0.5+0.5)·(16,8))` |
| z | `log2(viewZ / cb[203].x) · cb[204].x`, with `viewZ = cb[203].w / (z·cb[203].z + cb[203].y)` (Sfx layout; A `gFC_ClipInfo` / `gFC_ClusterParam`) |

**Buffers:**

- `t16` (stride 4): cluster `offset<<8 | count`;
- `t17` (stride 4): light ids;
- `t18` (stride 48): position xyz camera-relative, w radius; colour rgb, w ...

The lights and pshadow modules already parse `t18`, and the memory notes say positions are camera-relative.

Froxel injection could walk the same clusters, because froxel and cluster space are both screen tiles plus log
depth. Bonfire in-scatter is feasible later, unshadowed or with the pshadow cube. Not in v1.

## 7. Resources, slots, keys

**Our passes** run on the immediate context at the TAA point. The caller saves and restores all state, so they
bind their own slots: `t0` depth, `t1` atlas (the game's SRV), `s0` the game's comparison sampler, `b0` our
constants, and RTV = TAA input colour. Planned for the fog: `t2` froxel volume, `t3` history, `s1` linear clamp,
`u0`/`u1` for the CS passes.

**Game shader slots:** none claimed. Volumetrics does not patch game shaders, so the mod's PS slots t8, t19, t20
and t27 are untouched. If a transparent-fog patch is ever needed, the candidate is `t21`; check it against
`patch_shaders.py` first.

**Hotkey:** `Delete` (0x2E) cycles Debug 0→1→2→3→0, set by `DebugKey`. Already taken: F1, F2, F3–F11, Insert,
Home, End, Page Up and Page Down. F12 is Steam's screenshot key.

**Log tag:** `[vol]`.

### dsr_vol.ini (next to the DLL; optional, the defaults below apply when it is missing; re-read live ~1 s after saving)

```ini
[Vol]
; probe build: log only, plus the GATE-0 debug view
Enabled=1          ; 0 = every vol hook returns at once
Debug=0            ; 0 off, 1 reconstructed shadow (red), 2 visibility, 3 cascades. Needs F9 DLAA on.
DebugKey=46        ; 46 = Delete; cycles Debug and starts a log burst
BurstFrames=6      ; frames of full per-draw inspection per burst
PeriodFrames=1800  ; periodic burst every N frames (0 = only scene change / hotkey / ini save)
JumpMeters=40      ; camera teleport that counts as a scene change
LoadGapFrames=20   ; frames with no lit draws that count as a loading screen
```

Planned fog keys. These are not in the probe. All are live-reloadable so that the in-game menu can drive them:

- `Fog=1`, `Sun=1`
- `Density=0.02` (1/m), `HeightFalloff=0`
- `Anisotropy=0.6` (HG g)
- `SunIntensity=1`, `SunColor=auto|r,g,b`, `TintFromFog=1`
- `MaxDistance=150`
- `GridX=160`, `GridY=90`, `GridZ=64`, `History=0.9`, `Jitter=1`

## 8. Probe: what it logs

| When | Lines (all prefixed `[vol]`) |
|---|---|
| start / ini change | `configured: ...` / `dsr_vol.ini reloaded: ...` |
| scene change | `scene #N (reason) at frame F, camera abs (x, y, z)`. The reason is one of: `lit draws resumed after N frames without` (loading screen / warp), `camera jump N m`, `sun/fog parameters changed` |
| each burst (startup, scene change, hotkey, ini save, every PeriodFrames) | `burst #b [...] scene #N: ... per frame: draws, lit A/B (cascaded, legacy, Sdw, none), blended, SfxPBL, LightShaft, shadow-pass draws atlas/small/other` |
| | `  sun: ShadowLightDir A {...} B {...}; LsLightDir {...}; DirLightVec[i] {...}; cascade-0 light axis normalize(cross(row0,row1)) {...}`: distinct values ×draw count |
| | `  colour: LsSunColor; FogCol; VS FogParam; VS CameraPos; ToneCorrect(A)` |
| | `  shadow: t7 [texture desc ATLAS: csd n, sdw m]...; s7 <sampler desc>; ShadowColor; ShadowMapParam; StartDist; pow` |
| | `  order/match: atlas drawn after a lit read before TAA in n/N frames; capture matched to TAA view n, residual, w offsets` |
| | `  after TAA (same list): draws, lit, blended, SfxPBL, Filter, LightShaft` |
| | `  last frame capture: family, dir, splits, param, color, c0..c3 mtx rows + clamp, vc rows, t7, s7` |
| | `  programs reflected: ...` |
| GATE-0 | `GATE-0 view ready`, `GATE-0 drew its first frame`, or `GATE-0 skipped: <why>` |

**Cost.** Outside bursts: one `PSGetShader` and a map lookup per draw, plus one cbuffer snapshot per command
list. During a burst (6 frames): a full snapshot per lit draw. Expect a short hitch.

## 9. Open questions (to settle from the probe run)

1. Is ShadowLightDir a single value per frame across all cascaded draws, in both families? Is it parallel to the
   cascade light axis cross(row0, row1) (not the z-row)? Does it equal `-LsLightDir`?
2. The s7 comparison function and border colour. What are the clamp rectangles? Is the split x of cascade 0
   ≤ near?
3. Does the capture match the TAA view every frame? What is the w-row offset, if any (position space)?
4. Is the atlas ever drawn after the lit pass, before the TAA?
5. Interiors and dark maps: atlas draws, ShadowColor and `LsSunColor.w`. Which one is the "no sun" signal?
6. Does `FRPG_Fil_LightShaft` ever draw? If so, `cb0[69]` gives the screen sun position.
7. Do `*_Sdw` receivers use the atlas or the 512² maps? What are the 512² maps for?
8. Do two deferred contexts share one `$Globals` buffer (race caveat §4.3)?
9. Is the TAA input colour render-target bindable (GATE-0 needs it)?

## 10. `include/vol_shader_table.h` recipe

The table holds the DXBC hash (blob bytes 4..19) and the name of every `.fpo` in the installed
`shader/FRPG_Filter_DX11.shaderbnd.dcx` and `shader/FRPG_SfxPBL_DX11.shaderbnd.dcx`: 93 programs. Its
`FRPG_Fil_ResolveTAA` entry equals core's `kTaaHash`, which cross-checks the method.

To regenerate, use `souls_io.maybe_dcx` + `souls_io.bnd3_read` from `metal_roughness_patch/`. For every entry
(DCX-unwrapped), if the name ends in `.fpo` and the data starts with `DXBC`, emit
`{ kind, basename-without-.fpo, data[4:20] }`.

FLVER programs are not listed: they are classified by RDEF reflection, which still works on the mod's patched
fpo bundle.

## 11. In-game test (one run, probe build)

**Prerequisites:**

- The lead installs the probe DLL (rebuilt on current master).
- DLAA F9 on (the default).
- No `dsr_vol.ini` needed.

**1. Firelink Shrine, outdoors, daytime sun.**

- Load in and stand still 10 s. The startup and scene bursts log by themselves.
- Face a sunlit wall or steps with crisp cast shadows.
- Press **Delete** (Debug 1). The red must cover exactly the cast shadows. Take a screenshot.
- Turn the camera slowly left and right, then walk forward ~10 m. The red must not slide or lag.
- Press **Delete** (2, visibility grey), then **Delete** (3, cascade colours). Take a screenshot of each. Walk
  until a cascade colour boundary is visible.
- Press **Delete** again to switch it off.

**2. An interior.**

Warp, or walk into a closed building with no sky: for example the Undead Parish church interior, or the Undead
Burg tavern / houses. Wait 10 s, then cycle Delete 1→2→3→off. Note whether any red appears.

**3. A dark area.**

Go to the Depths, or to Tomb of the Giants / Blighttown. Wait 10 s, then cycle Delete 1→2→3→off.

**4.** Quit the game. Send the `[vol]` lines of `dsr_dlaa.log`, plus which map you were on at roughly which
`scene #N`.

**What to read:**

| Lines | What they answer |
|---|---|
| `[vol] scene #N (...)` | Map changes |
| `[vol] burst #...` | Draw mix, Q4 |
| `  sun:` | Q1: one ShadowLightDir per family? parallel to the light axis cross(row0,row1)? vs LsLightDir |
| `  colour:` | Q1/Q3 per map |
| `  shadow:` | Q2: atlas desc, s7 desc, splits, clamp |
| `  order/match:` | Q2/Q3: atlas intact, frame match, camera delta |
| `  after TAA` | Q4 |
| `  last frame capture:` | Raw rows for offline checks |
| `GATE-0 drew` / `GATE-0 skipped: ...` | Whether the debug view could run |
