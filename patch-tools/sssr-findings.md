# Screen-space reflections (SSSR) in Dark Souls Remastered

Status 2026-11-19: **working, user-approved look.** The known-good install is:

| File | Hash | Backup copy |
|---|---|---|
| `dsr_dlaa.dll` (game root) | sha256 `28bd45f3…` | `dlaa-native/backup_2026-11-19/dsr_dlaa.sssr_good_28bd45f3.dll` |
| `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx` | md5 `20929b96…` | `dlaa-native/backup_2026-11-19/FRPG_FlverPBL_fpo_DX11.shaderbnd.sssr_good.dcx` |
| `dsr_sssr.ini` (game root) | — | settings below |

SSSR needs DLAA on (it runs inside the DLAA evaluate hook). F1 turns it fully on or off at runtime.

## What it does

AMD FidelityFX SSSR 1.5, ported to D3D11 inside `dsr_dlaa.dll`. The reflections **replace** the game's probe
(cubemap) specular in the lit shaders, so the probe and the SSSR result are never added together.

Each frame, in order:

1. **G-buffer.** The patched FlverPBL shaders write world normal and perceptual roughness to an extra target,
   SV_Target4. The DLL injects that target at slot 4. The shaders also write their probe reflection to RT5, which
   becomes the FFX environment fallback.
2. **Depth hierarchy.** A min-reduce chain built from scene depth. Pixels where the game's TAA motion buffer has
   x < 1 are dynamic objects (characters, enemies, anything animated). They are written as the far plane, so rays
   pass straight through them. This narrows the hole that used to appear around the player.
3. **Classify and intersect.** FFX classify and Hi-Z trace, using the **mirror rays + strict hits** variant
   (deterministic `reflect()` rays; a ray that runs out of steps counts as a miss). Misses fall back to the
   pixel's own probe radiance.
4. **Filter.** A separable Gaussian blur written for DSR, in the style of the ER mod. It replaces the FFX
   temporal denoiser. Its size comes from roughness and the reflection cone footprint (hit distance × roughness ÷
   view depth). Samples are weighted by depth, by normal (pow 64), and by 1/(1+luma) (Karis weighting). It keeps
   no history, so nothing trails behind a moving player; DLAA does the temporal smoothing.
5. **Pack.** The reflections are converted from scene colour to the shaders' gamma space, then the grout-glint
   clamp is applied. Dynamic objects are written as 0, so characters keep their vanilla probe reflection exactly.
   The result goes into an RGBA16F history texture (rgb = reflection, a = view depth).
6. **Composite (next frame).** The lit shaders reproject into the history (camera motion only), check that the
   depth matches, and blend from the probe to SSSR by roughness. If the history is unbound or 0, the output is
   vanilla bit-exact.

## Controls and overlay

- **F1** turns SSSR fully on or off. Off means no trace cost and the vanilla probe.
- **F2** cycles the debug views, 0–13 (listed in the ini).
- **F11** cycles the trace variant. Keep it on 3 (mirror rays); the blur only runs with mirror rays.
- The overlay at the top right shows the state, the debug mode, the variant, the filter and the settings
  (`Overlay=` 0/1/2).

Mode 4 is labelled "SSSR (denoised)" but shows the blurred result when `Filter=1`.

## Settings that matter (`dsr_sssr.ini` in the game root, section [SSSR])

| Key | Value | Effect |
|---|---|---|
| `TraceVariant` | 3 | Mirror rays. Required for the blur filter |
| `Filter` | 1 | Roughness blur. 0 = FFX temporal denoiser (trails behind the player) |
| `FilterSoftness` | 1 | 0 = sharp mirror, 2 = softer |
| `FilterMaxRadius` | 12 | Largest blur radius in pixels |
| `SamplesPerQuad` | 4 | Forced to 4 while the blur is active |
| `TraceCharacters` | 0 | Rays pass through characters |
| `CompositeCharacters` | 0 | No SSSR on armour (vanilla probe) |
| `CompositeGlintClamp` | 2 | Grout sparkle limit (lower it to 1.5 if sparkles return) |
| `CompositeGain` | 1 | 1 = physically matched. It applies before pow 2.2, so 2 is about 4.6× brighter |
| `CompositeGamma` / `CompositeExposure` | 2.2 / 1 | Must match the shaders' output pow. 1 = no conversion (wrong) |
| `RoughnessThreshold` | 0.2 | Linear roughness below which surfaces get rays |

## Findings that took effort to establish

- **Colour space.** The lit shaders shade in gamma space and output `pow(x, 2.2) * cb0[88].x`, with optional
  auto-exposure from t6. Without converting between the two spaces, SSSR was invisible.
- **Game TAA motion buffer** (TAA PS t3) holds object motion only. x ≥ 1 means a static pixel; x < 1 means a
  dynamic object, and that is true even while the player stands still. It works as a free character mask.
- **The "rectangle" around the player** came from rays failing the thickness test behind the player. The
  temporal denoiser then spread it into a trail while the player moved. The fix was to let rays pass through
  characters and drop temporal filtering.
- **Grout sparkles and streaks.** The grout bevels have tilted normals and reflect the bright windows as
  1-pixel spikes. The fix is a strict normal weight plus Karis weighting in the blur, and a 5×5 luminance clamp
  in the pack step. A plain blur smeared them into vertical streaks.
- **Camera.** Hi-Z/FFX use cb+928 clipToWorld, which is camera-relative world space. G-buffer normals are
  world space. Near plane 0.05, effectively infinite far.
- **Wall "self-texture"** in the raw trace is stone reflecting stone, not self-hits (hit-distance view, mode 8).

## Known limitations

- The composite lags one frame and reprojects with camera motion only. A static pixel that a character covered
  last frame falls back to vanilla for one frame.
- Anything off screen cannot be reflected; those rays fall back to the probe.
- SSSR also receives the game's AO, shadow and lightmap multipliers, so shadowed floors dim their reflections,
  and reflections get double fog.
- The cost of tracing every glossy pixel (4 samples per quad) has not been measured.

## Rollback

With the game closed, copy one of the files below over `dsr_dlaa.dll`. All are in `dlaa-native/backup_2026-11-19/`.

| File | What it is |
|---|---|
| `dsr_dlaa.sssr_good_28bd45f3.dll` | The current known-good build |
| `dsr_dlaa.stage4charskip.dll` | FFX denoiser, before the blur |
| `dsr_dlaa.pre_sssr.dll` | No SSSR at all |

For the no-SSSR build, also restore the pre-SSSR shader bundle. `dsr_dlaa.stage3.dll` together with
`FRPG_FlverPBL_fpo_DX11.shaderbnd.sssr1b.dcx` is the pair from before the composite.

## Source

- `dlaa-native/src/sssr.cpp`: G-buffer injection, the embedded debug/pack/env/blur compute shaders
  (`kDebugShader`), the overlay, hotkeys, ini.
- `dlaa-native/src/sssr_ffx.cpp`, `shaders/sssr/*.hlsl` (`py -3 shaders/sssr/compile.py`): the FFX passes.
- `metal_roughness_patch/sssr_composite.py` + `patch_shaders.py --sssr-gbuffer --sssr-mrt4 --sssr-composite`:
  the shader-side composite.
- Build: `cmake --build build --config Release --target dsr_dlaa` in `dlaa-native` (VS 2022 cmake).
