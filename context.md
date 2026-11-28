# DSRFix CORTAO Port — Compact LLM Handoff

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

## State (2026-11-26)
- Repo: `fromsoftserve/DSRFix` @ `67f826e` in `d:\DSRFix google neon test`
- Status: CORTAO v1.0.3 integrated, audited, built (Release x64 `/W4` 0 warnings), offline-verified, deployed to game dir. Next: in-game test & iteration.
- Game dir: `D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED` (fresh vanilla install restored 14:00)
  - Deployed: `dsr_dlaa.dll` (MD5 `C32AAA102F0313CC21CBBEAD80915965`), `d3d11.dll`, `dxgi.dll`, `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll`
  - Configured `dsr_rc.ini`: `[AO] Enabled=2` (CORTAO, `Radius=1.5`, `CortaoSamples=12`, `CortaoFilter=1`, `CortaoTemporal=1`, `FamilyB=0`), `[RCMerge] Enabled=0`, `[Shadows] PCSS=0` (vanilla shaders).

## Architecture & Key Files
- `include/ao.h`, `src/ao.cpp`: `ao::Mode { Vanilla=0, Gtao=1, Cortao=2 }`; `RequestReload()` wired from `src/core.cpp` menu write listener.
- `shaders/rc/cortao.hlsl`: 3-pass `cs_5_0` DX11 pipeline:
  1. `CSCortaoPrepass` (8x8): HW depth `t0` -> RH view-space normal + 22b depth packed into `R32_FLOAT` mip pyramid (`u0..u7`, up to 8 mips, `asfloat`/`asuint`).
  2. `CSCortaoMain` (16x16 deinterleaved): circular occluder raytrace + 24x24x16 `R16_UNORM` 3D LUT (`t2`, 16 rays). `CORTAO_DIRECT_OUTPUT=1` writes `t8` (`RGBA8`), else `R8_UNORM` raw (`u0`).
  3. `CSCortaoFilter` (8x8, 2x2 Gather quad): sparse 5-tap (`CORTAO_LARGE_FILTER=0`) or 13-tap (`=1`), sym/asym (`CORTAO_FILTER_SYMMETRY`), depth-slope + normal bilateral -> `t8`.
- `include/cortao_lut.h`: embedded 9,216x`uint16_t` 3D LUT (no runtime file).
- `include/cortao_parameters.h`: host CB packers (`PrepassParameters` 32B, `MainPassParameters` 80B, `FilterPassParameters` 16B).
- `include/cortao_shaders.h`: auto-generated verbatim from `shaders/rc/cortao.hlsl` in <=7.8KB chunks (`D3DCompile` runtime permutation cache in `ao.cpp`).
- `src/menu/menu_catalog.cpp`: `ao.Enabled` (3 modes), 11 `ao.Cortao*` controls, `CORTAO` / `CORTAO (strong)` presets.
- `shaders/rc/compile.py`: syncs `include/cortao_shaders.h` + compiles all 44 FXC `/O3 /WX` shaders.
- `docs/cortao-integration.md`: full parameter & design reference.

## Contracts & Fixes Applied
- Depth linearization: `depthScale = 1/m32`, `depthOffset = -m22/m32` (matches `ao.hlsl` `AoViewZ` w/o `1-m22` cancellation); skybox `d>=1.0 -> 0.0`.
- Skybox clear: persistent `t8` explicitly written `(1,1,1,1)` when `linearDepth==0`.
- Output channels: `float4(ao, ao, 1, 1)` (matches `ao.hlsl` P1; `g_splitTick=0`, no RC `NearSplit`).
- Family B (`t28`) & PlayerLight AO (`t8.R`): published via `PublishOutput()`.
- Filter guard: `CortaoCalculateWeight` multiplies by `float4(packedData != 0u)` (blocks skybox/border leak even at `depthSens=0` or silhouettes).
- Normal encode: clamped to `[-15, 15]` (prevents 5-bit signed wrap).
- Size mismatch in `BeforeGamePass(BlurUpsample)`: skips frame instead of latching `g_cortaoFailed`.

## Build / Test Commands
- Deps: `third_party/` (`MinHook`, `include`, `bin/x64`, `FidelityFX-SDK/sdk/src/components/sssr`) copied from `<game>\dlaa-native\third_party`.
- Sync + FXC: `py -3 shaders/rc/compile.py`
- Build (VS2022 CMake; **use `/m:1 /nr:false`** to avoid sandbox MSBuild IPC hang):
  `& 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' --build build --config Release --target dsr_dlaa menu_harness_real -- /m:1 /nr:false /p:MultiProcessorCompilation=true`
- Verified: FXC 44/44 OK; `dsr_dlaa.dll` & `menu_harness_real.exe` 0 warnings; WARP D3D11 test (19 `D3DCompile` perms OK, LUT vs analytic diff 0.0014, sky=1, flat=0.998, border ds=0 -> 1.0); `menu_harness_real` 18/18 PASS.

## Next / Open Items
1. In-game visual & GPU timing verification (`dsr_dlaa.log` `[ao]` reports, `Diagnostics` / probe window).
2. Check if TAA/DLAA subpixel jitter offset (`m20`/`m21`) needs forwarding through `AoProjection` into `projectionMatrix[2][0..1]`.
3. Optional: precompile common CORTAO permutations vs runtime `D3DCompile` hitch on first switch; optional GI `NearSplit` if revisited.
4. Keep `context.md` compactly updated; delegate simple/scoped tasks to `flash`/`flash_lite` subagents and review results.
