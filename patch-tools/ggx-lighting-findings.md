# DSR lighting model: is it Phong or GGX?

Read-only investigation, 2026-11-18. Nothing in the game install was modified.
Sources: all 1989 programs of `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx` (vanilla snapshot in `metal_roughness_patch/original/`), the debug-info builds in `shader/FRPG_Deferred_DX11.shaderbnd.dcx` / `_DX9`, and `mtd/Mtd.mtdbnd.dcx`.

## Short answer

The live PBR path that armor, characters and most map geometry use (`*_HemEnv*`) **already uses GGX**. It is a fairly standard UE4/Frostbite implementation. Phong survives only in the legacy `HemDir3` variants, which few materials select.

The real gap isn't the BRDF. **`HemEnv` has no analytic directional (sun/key) light at all.** Direct specular comes only from clustered point lights. Everything else, including outdoor "sunlight" on armor, is baked lightmap/probe lighting plus prefiltered cubemap reflections, darkened by the shadow map.

## What each forward variant does (classified from bytecode)

| Variant group | Programs | Specular model |
|---|---|---|
| `DifSpc…HemEnv` (+`Lerp/Alp/Parallax/Subsurf`) | 456 | GGX point lights (clustered) + split-sum GGX IBL |
| `DifSpc…HemEnvPntS/SS/SSSS` | 408 | same |
| `FaceEye` etc. | 72 | same |
| `DifSpc…HemDir3[PntS…]` | 192 | **Phong**: `pow(max(dot(reflect(-V,N), -L_i), 0), cb0[102].x)` over 3 directional lights, gamma space, no Fresnel |
| `Dif___…HemDir3*` | 192 | diffuse only (3 dir lights + hemisphere) |
| `Dif___…HemEnv*` | 336 | **magenta stub**: outputs `(1,0,1)`. That combo was never built for PBR |
| `Dif___Bmp___…HemEnv*` | 144 | diffuse + IBL diffuse, no spec |
| `*_Non` | 96 | unlit: albedo × lightmap/shadow + fog, no spec |

### The GGX code, named from QLOC's own debug build

`FRPG_Deferred_PointLight.fx` / `FRPG_Deferred_Common.fxh` (DX11 build keeps `#line` and variable names) matches the forward `HemEnv` point-light loop constant for constant:

```
r       = max(roughness, 0.014)
alpha   = r*r                                         // normal_distrib
D       = (alpha / (ndh²(alpha²−1)+1))² / π           // GGX / Trowbridge-Reitz
k       = alpha * 0.5                                 // visibility / G1
V       = 1/(ndl(1−k)+k) · 1/(ndv(1−k)+k) · 0.25      // Schlick-Smith, already divided by 4·nl·nv
F       = F0 + (F90−F0)·2^((−5.55473·vdh − 6.98316)·vdh)   // fresnel, spherical-Gaussian Schlick
F90     = sat(50·lum(F0))                             // calcSpecularF90 (Frostbite)
out     = (albedo/π + D·V·F) · lightCol · atten · ndl · π  // Lambert diffuse
```

Attenuation choices in the deferred build are `qlocAttenuation`, `unrealOffsetAttenuation`, `perceivedLinear`, `linearAttenuation` and `buggedLinearAttenuation`, selected by `cb0[7].x`.

The IBL is split-sum (`evaluateIBLSpecular`, `CalcSpecularLD`, `CalcSpecularDFG`, `getSpecularDominantDir_forLightProbe`, `linearRoughnessToMipLevel`): prefiltered cube `t12`, mip `(mips−1) + 1.2·log2(r) − 2`, DFG LUT `t9`, horizon occlusion `sat(1+1.3·dot(Ngeom,R))²`.

## Which materials pick which variant

`g_LightingType` across the 595 MTDs (int param, read from the vanilla mtdbnd):

| Value | MTDs | Examples |
|---|---|---|
| 3 | 379 | every base `P_*` armor MTD, `C_*`, `M_*`, most `A*` |
| 0 | 54 | additive clouds, vol-light, `S[D]_Add_test` |
| 1 | 18 | `A02_C5000_Slime*`, `S[DSB]_Opacity` and other `S_*` effects |
| not present / unparsed | ~144 | water, snow, ghost, `NormalToAlpha` (other spx families) and some MTDs whose param block didn't parse |

Inferred mapping: 0 → `_Non`, 1 → `HemDir3`, 3 → `HemEnv`. The counts and names fit, but this isn't traced in the exe. If it holds, Phong is effectively limited to slime and a few effects. `m_dbgLightingModel` (default 1; menu labels Directional / EnvMap / HDR EnvMap / EnvMap Plus) may also force the choice globally. That's untested.

## Where "full GGX" falls short today (upgrade candidates)

1. **No analytic sun/key light in `HemEnv`.** This is the biggest gap. Outdoors, armor has no real specular highlight, only blurred probe reflections. `cb0[73]` `gFC_ShadowLightDir` is already read in these shaders (shadow bias, `dp3 cb0[73], N`), and the shadow-map PCF result is already computed. A GGX lobe with `L = −ShadowLightDir`, masked by that shadow term, is roughly 25 instructions per shader. Use **specular only**: the sun's diffuse is already baked into the lightmaps and probes, so adding diffuse would double-count it.
   - Light colour/intensity is unknown. `gFC_LsSunColor` (`cb0[19]`) exists but belongs to the atmospheric-scattering (fog) group and is used there as a blend factor. Whether it's a usable intensity, and whether the shadow light direction matches the visible sun in each area, needs a live read of the constant buffer first. Fallback: a constant colour, optionally tied to an `m_dbg*` variable.
   - This targets the "crisp highlights on edges/ridges, dark flat faces" look in the PTDE reference better than any F0 or roughness tweak, because a sharp punctual lobe is view- and normal-dependent.
2. **Multi-scatter energy compensation** (Fdez-Agüera / Kulla-Conty using the existing DFG LUT: `spec *= 1 + F0·(1/(DFG.x+DFG.y) − 1)`). Single-scatter GGX loses roughly 20–40% of energy at roughness 0.6–0.85, where most DSR armor sits. Note: on rough metal this works as a brightness gain, and earlier tests found plates already too reflective, so this goes after item 1, if at all.
3. **Punctual-light `k`.** QLOC uses `k = α/2` (the IBL remap) for point lights too. UE4 uses `k = (r+1)²/8` for analytic lights. Minor, slightly different grazing response.
4. **Convert the 18 `HemDir3` MTDs.** Low value (slime and effects).

### How to implement

- **Bytecode insertion** (what `metal_roughness_patch/` already does): realistic. It reuses the existing analyzer and fresh-temp-register approach in roughly 864 `DifSpc…HemEnv*` programs. Validation stays on a D3D11 device, as now.
- **Recompile from HLSL:** the reflection data gives exact signatures and cbuffer layouts, and the debug deferred shaders give QLOC's function bodies. But there's no source for the 1989 forward permutations, so rewriting them means re-deriving each variant. Only worth it for a handful of shaders, not all of them.

## Not verified

- `g_LightingType` → variant mapping (inferred from counts and names).
- Runtime values of `gFC_ShadowLightDir` / `gFC_LsSunColor`, and whether they're set for character draws in interiors.
- No in-game test of anything in this file.
