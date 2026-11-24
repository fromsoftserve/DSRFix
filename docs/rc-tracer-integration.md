# RC tracer: integration notes

Changes the tracer needs in files it does not own. The design is in `docs/rc-tracer.md`.

## 1. core.cpp

No change needed.
- The trace hook registers itself: `rc::RegisterTrace` runs from a static initialiser in `src/rc_trace.cpp`.
- The point-shadow callbacks also register themselves, from `src/rc_voxel.cpp`.
- Both new `.cpp` files are picked up by the `src/rc_*.cpp` glob, so re-run the cmake configure step once.

Requirements on core, all already true at d4914b0 (checked in source, not in game):
- `pshadow::OnDraw`, `OnMap` and `OnUnmap` are called from core unconditionally, and the extension callbacks run
  before pshadow's own `g_ready` checks. `pshadow::HookDevice/HookContext` early-out when point shadows are off, but
  they only hook `PSSetShaderResources` for pshadow's cube binding, which the tracer does not use.
- Caster detection is `shadow::ShadowBound`, which works at `[Shadow] Scale=1`: shadow_scale tags every candidate
  depth texture (pow2, single mip, SRV-bindable, >= `[Shadow] MinSize`, default 512) whatever the scale. MinSize must
  stay <= 2048 (the sun atlas size) or caster replay sees no draws.
- `pshadow::Configure`, `HookDevice` and `HookContext` must run whether or not point shadows are enabled. The tracer needs the caster-draw, scene-draw and light-Unmap hooks.
  - `HookDevice` now records the immediate context before its `Enabled()` check.
  - If core ever skips `pshadow::HookContext` when `[PointShadow] Enabled=0`, caster replay silently stops. The `[rctrace] replay ... seen 0/0/0/0` log line shows this.
- `ConstantSnapshot` must keep a copy of the lit PS `$Globals` (89 × 16 B or more). Otherwise `[rctrace] no lit sample yet` stays in the log, and the sun direction then needs `SunDir=` in the ini.
- `MaxFeatureLevel` (d4914b0) is used at runtime with no further change:
  - At 11_3 or above with `ConservativeRasterizationTier >= 1`, the voxelizer uses `CreateRasterizerState2(ConservativeRaster = ON)` and turns off its GS dilation (`RcVoxSize.w = 1`).
  - Otherwise it falls back to the 11_0 GS dilation path.
  - The log line `voxel clipmap ... feature level 0x..., conservative raster on/off` reports which path is active. `[RCTrace] Conservative=0` forces the fallback.

Additions after the 2026-11-19 review (additive, in point_shadow):
- `pshadow::SetDeviceCallback` runs once from `pshadow::HookDevice`, before its `Enabled()` check. The tracer uses it to
  hook `ID3D11Device::CreateInputLayout` (vtable 11) for skinned-caster detection. If core ever calls
  `pshadow::HookDevice` after the game has created its input layouts, the log shows `input layouts 0 skinned` and
  characters are voxelized again.
- The deposit pass binds tracer diagnostics at u5 (contract spare).

## 2. compile.py

Add these entries to `PASSES`. The generated headers are committed already. They were built with the same FXC flags (`/O3 /WX`, `/I shaders/rc`).

```python
('rc_voxel.hlsl',        'GSVoxelize',   'gs_5_0', 'g_rcVoxelizeGS',   ['RC_PASS_VOXELIZE=1']),
('rc_voxel.hlsl',        'PSVoxelize',   'ps_5_0', 'g_rcVoxelizePS',   ['RC_PASS_VOXELIZE=1']),
('rc_voxel.hlsl',        'CSVoxelClear', 'cs_5_0', 'g_rcVoxelClear',   ['RC_PASS_VOXEL_CLEAR=1']),
('rc_voxel.hlsl',        'CSVoxelInject','cs_5_0', 'g_rcVoxelInject',  ['RC_PASS_VOXEL_INJECT=1']),
('rc_voxel.hlsl',        'CSVoxelUpdate','cs_5_0', 'g_rcVoxelUpdate',  ['RC_PASS_VOXEL_UPDATE=1']),
('rc_voxel.hlsl',        'CSLightList',  'cs_5_0', 'g_rcLightList',    ['RC_PASS_LIGHT_LIST=1']),
('rc_trace_passes.hlsl', 'CSHiZCopy',    'cs_5_0', 'g_rcHiZCopy',      ['RC_PASS_HIZ=1']),
('rc_trace_passes.hlsl', 'CSHiZReduce',  'cs_5_0', 'g_rcHiZReduce',    ['RC_PASS_HIZ=1']),
('rc_trace_passes.hlsl', 'CSDeposit',    'cs_5_0', 'g_rcDeposit',      []),
('rc_trace_passes.hlsl', 'CSLitShadow',  'cs_5_0', 'g_rcLitShadow',    ['RC_PASS_LIT_SHADOW=1']),
('rc_trace_passes.hlsl', 'VSDebug',      'vs_5_0', 'g_rcTraceDebugVS', ['RC_PASS_DEBUG=1']),
('rc_trace_passes.hlsl', 'PSDebug',      'ps_5_0', 'g_rcTraceDebugPS', ['RC_PASS_DEBUG=1']),
```

## 3. Lit-shadow composite (owner: lit-shader patch / composite)

The tracer produces the shadow data. Something else must consume it in the game's lit pixel shaders.

**What the tracer writes:**
- At the `lightParamBuffer` (t18) Unmap, it tags up to 4 referenced point lights. Each tagged light gets:
  - `uint` at byte 44 = `0x564c4352` ('RCLV');
  - `uint` at byte 40 = channel 0..3.
- Bytes 40..47 of every other light are zeroed.
- Tagging is off when `pshadow::Enabled()`, because pshadow owns the same bytes with 'SHDW'.
- `rctrace::LitShadowView()` returns a half-resolution `R8G8B8A8_UNORM` SRV each frame. Channel c holds the voxel-traced visibility of the light tagged c, where 1 means lit.
- The view is written during Evaluate, at the TAA input stage, so it is **one frame old** when the next frame's lit pass runs.

**Needed on the consumer side:**
1. Core binds `rctrace::LitShadowView()` at a free PS slot (t20 suggested; pshadow uses t19) wherever t18 is bound. This is the same hook point pshadow uses to bind its cube.
2. The patched clustered-light loop (the `pointshadow_patch.py` style) does the following:
   - Reads tag bytes 40/44 of the light.
   - If the magic matches, samples the mask at the pixel's previous-frame UV and multiplies that light's diffuse and specular term by the channel.
   - For a static scene the plain `SV_Position.xy * 0.5` is acceptable as a first step, because the mask is very low frequency.
   - Unbound slot or no magic: keep the vanilla path.
3. Optional: an albedo MRT from the G-buffer pass would let voxel injection divide the lit colour by albedo. Unseen-voxel shading would then not need the constant `UnseenAlbedo`. This is not required.

## 4. Probe core / merge

- Slots used by the tracer: b2 (RcVoxel, 432 B), t8/t9 (voxel occupancy and radiance), t12 (Hi-Z), t14 (light list), and u0..u4 inside the deposit pass. b3, t10, t11, t13, t15 and u5..u7 are unused.
- b2 is unbound when the hook returns. All SRVs and UAVs are unbound by `rc::Run`.
- The debug views (`[RCTrace] Debug=` / Page Up) draw over the TAA input colour inside the trace hook, so merge composites on top of them. Use them with merge disabled, or with the probe-core debug view off.

## 5. Harness tests wanted

- **Clipmap math:** CPU `BeginFrame` origins vs `rcVoxAbsOfTexel` for camera positions at ±1e4 m and across snap boundaries. CSVoxelClear clears exactly the bricks that left, and none that stayed.
- **DDA:** `rcVoxelMarch` against a CPU reference for random rays over a random occupancy grid, including brick skip, level-up, and toroidal wrap.
- **Screen march:** a synthetic depth plane and a box. HIT where expected, HANDOFF behind thin geometry, MISS off-screen.
- **Deposit:** a fixed record grid and constant sky, so that every MISS ray lands in the last cascade, and counters 18..23 add up (rays = hits + exits + misses + voxel hits).
- **Voxelizer:** replay a few triangles (thin wall 1 cm, sliver triangle) through GS+PS with conservative raster on and off. Both must give gap-free occupancy. Run at FL 11_0 (WARP) and 12_1.
- **Light list:** synthetic t16/t17/t18 buffers, including garbage in unreferenced slots, produce exactly the referenced set.
