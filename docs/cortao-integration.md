# CORTAO Integration in DSRFix

> **2026-11-28: DLAA and NVIDIA Streamline were removed** (see `docs/dlaa-removed.md`). Read the rest as a record:
> `EvaluateDlaa` is now `EvaluateEffects` in core.cpp and runs whenever `dsrfix.ini [Core] Effects=1` (no F9);
> `dsr_dlaa.dll` / `dsr_dlaa.log` / `[DLAA]` are now `dsrfix.dll` / `dsrfix.log` / `[Core]`; there is no post-TAA DLSS pass any more.

This document covers the integration of **CORTAO (Circular Occluder Ray-Traced Ambient Occlusion, v1.0.3)** alongside the game's built-in SSAO and DSRFix's existing visibility-bitmask GTAO.

## Ambient Occlusion Modes (`dsr_rc.ini` `[AO]`)

`[AO] Enabled` selects one of three AO pipelines:

| Value | Mode | Pipeline |
|---:|---|---|
| `0` | **Vanilla (game SSAO)** | Leaves Dark Souls: Remastered's native MiniEngine-style SSAO chain untouched. |
| `1` | **GTAO (visibility bitmask)** | Replaces native SSAO with DSRFix's existing 4-pass compute GTAO (`shaders/rc/ao.hlsl`). |
| `2` | **CORTAO (circular occluder)** | Replaces native SSAO with CORTAO (`shaders/rc/cortao.hlsl`) using a packed depth+normal mip pyramid, 3D circular-occluder bitmask LUT, and sparse bilateral prefilter. |

All three modes are selectable live from the in-game settings menu (backtick key) under **Ambient Occlusion → AO method**, and changes apply immediately via `ao::RequestReload()`.

## Parameters (`dsr_rc.ini` `[AO]`)

Shared controls used by both GTAO and CORTAO:
- `Radius` (default `1.5`): World-space AO search radius in meters.
- `Power` (default `1.0`): Occlusion contrast curve (`AO^Power`).
- `Strength` (default `1.0`): Blend intensity (`lerp(1, AO, Strength)`).
- `FadeDistance` (default `200`): Distance in meters over which AO fades to none across the last quarter (`0` = no fade).
- `FamilyB` (default `1`): Supplies AO at PS `t28` for patched Family B materials.
- `PlayerLight` (default `1.0`) / `PlayerLightSpec` (default `0.5`): Player-attached light diffuse/specular AO strength.

CORTAO-specific controls (active when `Enabled=2`):
- `CortaoSamples` (`4|6|8|12|16|24|32`, default `12`): Samples per pixel (each count compiles an unrolled `cs_5_0` permutation on demand).
- `CortaoFilter` (`0` = Off, `1` = Fast 5-tap, `2` = Large 13-tap, default `1`): Depth-slope and normal-aware sparse spatial prefilter designed for TAA / DLAA.
- `CortaoTemporal` (`0|1`, default `1`): Per-frame temporal sample jittering (disable if playing without TAA/DLAA).
- `CortaoFilterSymmetry` (`0|1`, default `1`): Symmetrical kernel weights for sharper contact shadows.
- `CortaoMaxScreenRadius` (default `0.20`, range `0.01..0.50`): Maximum screen-space sampling radius as a fraction of screen height.
- `CortaoMipBias` (default `-4.0`, range `-8.0..0.0`): Packed depth+normal pyramid mip LOD bias (lower = sharper, slower).
- `CortaoSlopeCompensation` (default `4.0`, range `1.0..16.0`): Max occluder enlargement on grazing surfaces (`1.0` disables compensation).
- `CortaoBackfaceThreshold` (default `0.5`, range `0.0..1.0`): Heuristic threshold separating front-facing and back-facing occluders.
- `CortaoBackfaceBoost` (default `0.0`, range `0.0..1.0`): Extra slope compensation on backfaces to reduce light leaking through thin walls.
- `CortaoFilterDepthSens` (default `512`, range `0..2048`): Filter depth-slope sensitivity (`0` disables depth test).
- `CortaoFilterNormalSens` (default `128`, range `0..512`): Filter normal sensitivity (`0` disables normal test).

## DirectX 11 (`cs_5_0`) Architecture Notes

1. **Embedded 3D Occluder LUT (`include/cortao_lut.h`)**:
   - Embeds CORTAO's precomputed `24x24x16x16_R16_UNORM.bin` table (9,216 `uint16_t` entries = 18 KB) directly in the DLL, uploaded as a `24×24×16` `DXGI_FORMAT_R16_UNORM` 3D texture. No external runtime LUT file is required.
2. **Coordinate System & Normal Reconstruction**:
   - DSR's depth prepass uses standard (non-reversed) D3D depth (`0` = near, `1` = far/sky), and G-buffer normals are not yet rendered when SSAO runs.
   - `CSCortaoPrepass` reconstructs Right-Handed view-space positions (`+X` right, `+Y` up, `-Z` forward) and camera-facing normals (`cross(dy, dx)`, guarded by `dot(N, V) >= 0`) from the hardware depth buffer (`t0`), matching CORTAO's RH view-space convention with `flipY = true`.
3. **Packed Depth+Normal Mip Pyramid**:
   - Uses a `DXGI_FORMAT_R32_FLOAT` mipmapped texture (up to 8 mip levels) packing 22-bit linear depth + 10-bit octahedral normal via `asfloat`/`asuint`. Positive finite linear depths occupy sign+exponent+upper mantissa without producing NaN/Inf/denormal bit patterns.
   - Prepass writes explicit `u0..u7` UAV slots to stay strictly within DX11's 8-UAV limit and avoid FXC `cs_5_0` dynamic `RWTexture2D` indexing errors.
4. **Runtime Permutation Compilation (`include/cortao_shaders.h`)**:
   - `shaders/rc/cortao.hlsl` is embedded in 4 chunks (`<= 8 KB` each to stay under MSVC's C2026 string-literal limit) and compiled on demand via `D3DCompile` (`d3dcompiler` is already linked in `CMakeLists.txt`).
   - `shaders/rc/compile.py` also includes `cortao.hlsl` entries for offline `fxc.exe` verification.
5. **DSR Binding & Skybox Contract**:
   - Skybox pixels (`linearDepth == 0`) explicitly write `1.0` / `float4(1, 1, 1, 1)` because DSR reuses the AO target (`t8`) across frames without clearing it.
   - Main pass explicitly guards `sampleDepth > 0.0` so skybox or out-of-bounds samples are never treated as occluders at the camera origin.
   - Output is published to both DSR's Family B (`t28`) and Player Light AO (`t8.R`) paths, with all touched `CS` pipeline state saved and restored.

## Building

No new third-party dependencies or CMake edits are required. From the repository root on Windows (Visual Studio 2022 + CMake 3.24+):

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```
