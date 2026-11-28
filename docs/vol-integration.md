# Volumetrics: shared-file edits (for the lead's merge)

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.


Branch `volumetrics` (worktree `.wt_vol`), cut from master 7be4627. Everything else the branch adds is a new file
owned by volumetrics:

- `include/vol.h`, `include/vol_fog.h`, `include/vol_shader_table.h`
- `src/vol_probe.cpp`, `src/vol_fog.cpp`
- `shaders/vol/` (`vol_common.hlsl`, `vol_cb.hlsl`, `vol_fog.hlsl`, `vol_gate0.hlsl`, `compile.py`, `generated/g_vol*.h`)
- `docs/vol-*.md`

All shared edits are additive one-liners. None touches rc_*, ao*, sssr*, point_shadow* or light_recon*.
Volumetrics needs none of those modules at runtime. It only calls `shadow::ShadowBound` (shadow_scale.h,
read-only) to recognise shadow-pass draws.

**The fog stage (2026-11-21) added no new shared edits.** The list below is still complete.

- The fog runs inside the existing `vol::Evaluate` call.
- `src/vol_fog.cpp` is picked up by the existing `src/vol*.cpp` glob. Re-run the cmake configure once, so the
  glob sees the new file.
- The generated headers are included as `vol/generated/g_vol*.h` through the existing `shaders` include
  directory.
- The vol shaders are precompiled. GATE-0 no longer uses `D3DCompile`, so vol needs no `d3dcompiler` at runtime.

## CMakeLists.txt (2 lines, after the RC glob)

```cmake
file(GLOB DSR_VOL_STAGES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/vol*.cpp")  # volumetrics (docs/vol-*.md)
target_sources(dsr_dlaa PRIVATE ${DSR_VOL_STAGES})
```

## src/core.cpp (1 include + 8 calls)

| Where | Line added | Why |
|---|---|---|
| includes, after `#include "rc_merge.h"` | `#include "vol.h"` | |
| `CreatePixelShaderHook`, after `g_shaderHashes[*shader] = hash;` block | `vol::OnCreatePixelShader(*shader, bytecode, bytecodeLength);` | RDEF reflection: lit family A/B, cbuffer offsets, TAA/LightShaft/SFX ids |
| `DrawCommon`, after `aoprobe::OnDraw(context);` | `vol::OnDraw(context);` | per-draw capture of lit constants, t7/s7, shadow-pass bookkeeping |
| `ExecuteCommandListHook`, after `aoprobe::OnExecuteCommandList(...)` | `vol::OnExecuteCommandList(context, commandList);` | merge the list's recorded segments into the frame being executed |
| `FinishCommandListHook`, after `aoprobe::OnFinishCommandList(...)` | `vol::OnFinishCommandList(context, SUCCEEDED(result) && commandList ? *commandList : nullptr);` | move the context's segments onto the command list |
| `EvaluateDlaa`, right after the `sssr::Evaluate(...)` call | `vol::Evaluate(context, color.Get(), colorDesc, depthView.Get(), &g_sssrCamera.clipToWorld.m[0][0], &g_sssrCamera.position.x);` | TAA point: frame match, scene detection, GATE-0 view, **the fog** |
| `OnPresent` (core), inside the `DXGI_PRESENT_TEST == 0` block after `aoprobe::OnPresent();` | `vol::OnPresent();` | burst/scene accounting, hotkey, live ini reload |
| `InstallShadowHooks`, after `ao::Configure(...)` | `vol::Configure(g_root, &Log, &ConstantSnapshot);` | ini + log + core's CPU cbuffer copy |

### Notes for the merge onto current master

- **Position of `vol::Evaluate`.** If master has moved the `sssr::Evaluate` call, keep `vol::Evaluate` after
  both `rc::Evaluate` and `sssr::Evaluate` and before `slDLSSSetOptions`. The fog composites over the final lit
  colour.
- **Camera inputs.** The fog relies on two inputs being the TAA camera of the frame being resolved, as filled by
  `BuildConstants`: `g_sssrCamera.clipToWorld` (unjittered, eye-relative) and `g_sssrCamera.position`
  (absolute eye).
  - It does not read `clipToPrevClip`. It keeps its own previous matrix, with the same formula.
- **State.** The caller (`ApplyDeferredTaa` / the immediate TAA path) saves and restores the full pipeline state
  around `EvaluateDlaa`.
  - The fog binds CS t0–t1 / u0 / s0–s1 and PS t0–t2 / s0–s1 / b0, VS, RS, OM (RTV = TAA input colour, no DSV).
  - It unbinds its SRVs and UAVs before returning.
- **`vol::OnDraw`.**
  - It must run on every draw, including deferred contexts, before the original draw.
  - Its position relative to `lights` / `aoprobe` / `pshadow` does not matter.
  - It ignores our own GATE-0 and fog draws with a thread-local guard (`t_inVol`). This guard is required:
    `vol::Evaluate` holds the vol mutex while it draws.
- **TAA command-list split.** The split in `DrawCommon` finishes `preList` with the original
  `FinishCommandList`, not through the hook. Vol does not need a call there: it seals its own segment when it
  sees the TAA pixel shader bound (`vol::OnDraw`).
- **`vol::OnCreatePixelShader`.** It is called only for shaders created on `g_device`, the same condition as the
  TAA hash match. Calls that arrive before `vol::Configure` are fine: classification needs no config.
- **DLAA off.** With F9 off, `vol::Evaluate` is not called. The probe still logs, but GATE-0 and the fog do not
  draw. The fog resets its history after a gap of more than 0.25 s.
