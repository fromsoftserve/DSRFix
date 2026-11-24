# Planar water reflections: sky bleeding through

## Problem

Water in interiors (for example the Depths) shows the sky in its reflection. The cause is the reflection height
stored in each map's MSB. When it sits above the real water surface, the lower parts of walls and stairs are cut
out of the mirrored render, and the sky dome behind them shows through. Setting an exact height per map in the MSB
is slow and fragile.

## Offline findings (shader bundles, 2026-11-22)

- **The clip plane is a vertex-shader constant, not fixed function.** Lit vertex shaders in
  `FRPG_FlverPBL_vpo_DX11` declare `cbuffer ClipPlaneBuffer` at **VS b2**. The families are Inst, Phn, Ivy, Wind
  and Gst in their `_Non` / `_Sdw` variants, plus NtoA and Ghost (232 of 676 vertex shaders). The buffer holds
  `int ClipPlaneEnabled` at byte 0 and `float4 ClipPlane` at byte 16. The output is
  `SV_ClipDistance0 = (Enabled == 1) ? dot(ClipPlane, clipPos) : 0`, where `clipPos` is
  `gVC_WorldViewClipMtx` (VS cb0 c0–c3) times the world position. The plane is therefore in **clip space** of the
  reflection camera.
- The world plane is `sum_i ClipPlane[i] * row_i` of that matrix.
- `_Dep`, `_Vel`, Water, Snow, Dbg and Sfx vertex shaders have **no** clip distance. Anything drawn into the
  reflection with them can't be clipped.
- `FRPG_Water_Reflect_*` pixel shaders sample the reflection at **PS t0**, using screen UV with y flipped plus a
  normal offset. `FRPG_Water_Env_*` and the WWS (`WaterWave`) shaders are the other water families.
- **Consequence:** the DLL can rewrite `ClipPlane` per draw, for example by lowering it by an offset in world units,
  or by moving it to the real water height. This needs no shader or MSB edits.

## Recon build (DLL 5a7283b0, branch `reflect`, worktree `dlaa-native/.wt_reflect`)

- **Module:** `src/reflect_recon.cpp`. It is read-only and controlled by `dsr_reflect.ini`.
- **Captures:** at frame 600, every 3600 frames, and on **Shift+F12**.
- **Log:** `[reflect]` lines in `dsr_dlaa.log`. Annotate the hashes with
  `py -3 metal_roughness_patch/shader_names.py ../dsr_dlaa.log`.
- **Built from:** the installed build (replay-perf 9ce3d3b, DLL 19695fe2) plus the recon. Rollback copy:
  `dlaa-native/backup_2026-11-22/dsr_dlaa.pre_reflect_19695fe2.dll`.

What to read in a capture:

- **`target #N ... clipVS (enabled E ...)`**: the target with E > 0 is the reflection render. Its
  `distinct clip plane heights` give the MSB height in the VS world frame.
- **`unclippable draws`**: draws with no clip VS in that target. The sky is expected among these, or among the
  per-draw lines with depth write off.
- **`WATER <shader> ... t0=... (target #N)`**: confirms which target the water reads.
- **`eye`**: the reflection camera compared with the main camera. The mirror height is `(eye_main.y + eye_refl.y) / 2`.

## Capture 8 (Shift+F12, the Depths water spot, 2026-11-22)

- **The reflection is target #21: 640x360 R16G16B16A16_FLOAT** (quarter resolution) with its own 640x360 depth.
  It is drawn on 2 contexts. `FRPG_Water_Reflect_Csd` and `FRPG_Water_Mask` read it at t0, so it's confirmed. The
  water also reads t1 = scene colour (2560x1440 R11G11B10), t2 = a 1280x720 R16G16 wave height map (target #1,
  drawn by `FRPG_Water_HeightMap`) and t3 = a 2560x1440 BGRA8 buffer.
- **All but 2 of the 154 draws in the reflection clip with `ClipPlaneEnabled=1`.** The clip buffer is 48 bytes,
  DYNAMIC, and is Mapped per pass. The main pass binds other b2 buffers with `Enabled=0`. The 2 unclippable draws
  are `FRPG_Snow____CsdPntS` + `FRPG_Snow_______.vpo`.
- **The VS world frame is camera-relative** (eye = 0 in the main pass). The clip plane is `world n (0 1 0)`,
  `d 1.1799`, which means it keeps y >= -1.18 m relative to the camera. The core camera was at y = 190.871, so the
  MSB plane is at **absolute y ~ 189.69**.
- **The mirror plane is the same plane.** The reflection eye is at (0, -2.36, 0) camera-relative, which puts the
  mirror at -1.18. So the reflection camera mirrors about the MSB height exactly, and the clip plane equals the
  mirror plane.
- **There is no separate sky pass in the reflection.** The likely sky dome is `FRPG_Phn_Dif________________Non`
  with `FRPG_Gst_PIN_D_Non.vpo`. It is one clip-enabled draw per frame, at world0 = the map origin, using the same
  shaders as in the main pass (2 draws per frame there). It is clipped like everything else. So the bleed is the
  sky dome behind wall and stair geometry that got cut away below the plane. It is not an unclipped sky.
- **Map pieces in this area all have world0 = absolute (0, 200, 0)**, so the water height lives in the water mesh
  vertices, not in a transform.

**Implication for the fix:** offsetting the clip plane down (in world units, decoded via the draw's VP) puts the
cut geometry back. A per-plane key works as a "per map" key: the absolute MSB plane height (camera-relative plane +
camera y) identifies the water region. An exact automatic height needs the water vertex buffer (read it back once
per water mesh).

## Half-resolution reflection (DLL 787c3f97, branch `reflect` 9080619, built 2026-11-22, not yet installed)

- **How it works:** the target pair is swapped when bound, not resized when created, because the bloom chain
  creates 640x360 RGBA16F targets too. `reflect_scale.cpp` recognises a bind of an RGBA16F colour (width up to
  2048) with a same-size depth, and binds its own `Scale` x pair instead.
  - `shadow::SetDepthScale` registers the substitute depth, so `shadow_scale` scales the game's viewports and
    scissors while it is bound.
  - Clears of the game's views (`ClearRenderTargetView` / `ClearDepthStencilView`, context slots 50/53) are
    redirected to the substitute pair.
  - Pixel-shader views of the game's textures are swapped inside `point_shadow`'s `PSSetShaderResources` hook.
    That hook is now installed even when point shadows are off.
- **Setting:** `dsr_reflect.ini` `Scale=1/2/4` (vanilla quarter / half / full). It is re-read every 120 frames,
  so you can A/B live by editing the ini.
- **Offline check:** the lit shaders drawn into the reflection index clustered lights from world position
  (resolution independent). Their noise uses `SV_Position` (harmless). The game AO is the one exposure: `t8` is
  sampled at `SV_Position * gFC_SAOParams.xy` (c90) when c90.w != 0. The recon now logs c90 and the `t8` size on
  the first clip-enabled draw, to see whether the reflection pass has AO on and at what scale. The water shaders
  sample the reflection by UV.
- **Log lines:**
  - `[reflect] scale: reflection 640x360 fmt 10 -> 1280x720 (x2)`
  - counters (target binds / view swaps / clears redirected)
  - warnings if the colour is bound without its depth, or bound together with other targets
- **Rollback:** `backup_2026-11-22/dsr_dlaa.reflect_recon_5a7283b0.dll`, or the pre-reflect
  `dsr_dlaa.pre_reflect_19695fe2.dll`.

**In-game log (787c3f97, scheduled capture 2):** `reflection 640x360 fmt 10 -> 1280x720 (x2)`. Target #21 is now
1280x720 with 374 clip-enabled draws. `FRPG_Water_Reflect_Csd` and `FRPG_Water_Mask` read the 1280x720 texture at
t0. About 1 substituted bind per frame, and every clear was redirected. No without-depth or extra-target warnings.
The reflection pass has the game AO **off** (PS c90 = (1/2560, 1/1440, 0, 0), w = 0), so the `SV_Position` AO
lookup is a non-issue.

## Clip offset (DLL e3ddba2a, branch `reflect` 51bb29b, built 2026-11-22, not yet installed)

- **Where it hooks:** `reflect_clip.cpp`, via a `DrawScope` in core's `DrawCommon`. `FilterTargets` marks a
  context as "in the reflection pass" when the RGBA16F + same-size depth pair (game's or ours) is bound. This also
  works at `Scale=1`.
- **What it changes:** for each clip-enabled draw it reads the context's ClipPlaneBuffer (falling back to the last
  write on any context) and the draw's VP. It decodes the world plane, lowers it by the plane's offset
  (`Pw.w += Pw.y * offset`), and transforms it back with `(M^T)^-1`. Then it binds a per-context DYNAMIC copy at
  VS b2, mapped every draw because a command list needs its own write, and restores the game's buffer after the
  draw. The mirror itself is unchanged.
- **Plane key:** the absolute plane height (camera-relative + core camera y) at 0.1 m resolution. A height within
  0.3 m of a key already seen snaps to that key.
- **Hotkeys:** Ctrl + Numpad− lowers the cut by `StepCm` (5 cm), Ctrl + Numpad+ raises it, Ctrl + Numpad* resets
  it. Values are written to `dsr_reflect.ini` `[Offsets]`. The ini is re-read every 120 frames, so hand edits
  work too.
- **Log:**
  - `current plane X m`
  - `plane X m: offset -> Y m (cut now at Z m)`
  - about 2 s after the first reflection draw, and then every 3600 frames: draws and rewrites, plus skip counters
    (no VS cb0, b2 unknown or disabled, not horizontal, no camera).
- **Not in this build:** an on-screen readout and the option to move the mirror height together with the cut.
- **Rollback:** `backup_2026-11-22/dsr_dlaa.reflect_halfres_787c3f97.dll`.

**In-game result (e3ddba2a, 2026-11-22):** the user lowered the cut by two steps in the Depths: `[Offsets]
189.7=0.10`. Verdict: "looks perfect". Log: 9801 of 9922 clip-enabled reflection draws were rewritten. The other
121 per stats window (one per frame) were the pass's first draw: its VS cb0 VP was written before the reflection
targets were bound, so the on-entry drop discarded it. The fix in **ccefac5a** (built, install when the game is
closed) gives that draw the previous reflection VP; with a 0.1 m offset the error from a one-frame-old VP is
negligible. The stats line also no longer repeats every 2 s.

**Merged 2026-11-22:** branch `reflect` (84f565f) fast-forwarded into `replay-perf`, so builds from replay-perf include the half-res reflection and the clip offset.
