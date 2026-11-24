# Armor specular: PTDE vs DSR (QLOC) — findings

Read-only investigation, 2026-11-17. Nothing in either game install was modified.
Scratch extraction (unpacked shaders, disassembly, scripts) lives in the session scratchpad and may be cleared.

## Sources examined

| What | PTDE | DSR |
|---|---|---|
| Armor pixel shader | `FRPG_Phn_DifSpcBmpMulLitCsd_HemEnv.fpo` from `/shader/FRPG_Flver_fpo.shaderbnd.dcx` (pulled from `dvdbnd1.bdt`), ps_3_0, 254 slots | same name in `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, ps_5_0, 413 slots, full `$Globals` RDEF names |
| Material (MTD) | `/mtd/Mtd.mtdbnd.dcx` | `mtd/Mtd.mtdbnd.dcx` |
| Armor textures | `/parts/BD_M_*.partsbnd.dcx` | `parts/BD_M_*.partsbnd.dcx` |
| Env cubemaps | per-area TPF, `EnvSpc_mXX_NNN` | `map/mXX/GI_EnvM_mXX.tpfbhd` → `GI_EnvSpc_*` / `GI_EnvDif_*` |
| "Debug" shaders | — (PTDE has no `FRPG_Deferred` archive at all) | `FRPG_Deferred_DX9` / `_DX11` LightProbe, PointLight, DebugGBuffer |

The DX9 archives left in the DSR `shader` folder are a **debug-symbol recompile of the shared FRPG shader source tree**. All 69 entries in Filter, Menu and DbgFont carry a `DBUG` chunk. Compared with PTDE's archives of the same names, some entries are code-identical: Filter 28/55, Menu 3/6, DbgFont 7/8. The rest (Bloom, BrightPass, Bilateral, CameraBlur, menu colour, …) were changed. `FRPG_Deferred_DX9` has no PTDE counterpart at all and contains the PBR IBL code. `FRPG_Deferred_LightProbe.fpo` keeps function names and line numbers: `n:\FRPG\Source\Shader\FRPG_Deferred\FRPG_Deferred_LightProbe.fx`, `evaluateIBLSpecular`, `CalcSpecularDFG`, `CalcSpecularLD`, `getSpecularDominantDir_forLightProbe`, `linearRoughnessToMipLevel`, `calcSpecularF90`. Those are the Frostbite "Moving Frostbite to PBR" (Lagarde 2014) IBL functions. The DX11 deferred LightProbe also has `#line` info (`C:\J_noAV\Fantasy_BUILD\FRPG\Source\Shader\...`).

**Which path armor actually uses:** none of the 595 DSR MTDs reference a Deferred or `DeferredDisney` spx. Armor MTDs use `FRPG_Phn_ColDifSpcBmp`, so the forward `FRPG_Phn_*` shaders below are the live armor path. The deferred LightProbe/Disney programs look like an experimental or unused path.

## The armor shader, side by side

### PTDE (forward, gamma-space, "spec × mirror cubemap")

```
R      = reflect(-V, N)
spec   = texCUBE(EnvSpc[slot], R).rgb / .a      // single lookup, no LOD, no roughness
       * c87  (env-spec multiplier)
       * min(lightmap, shadow)
       * lerp(spec_s1, spec_s4, vtx.a).rgb * c101 (SpecularMapColor * SpecularMapColorPower)
       * vertexColor
diff   = (texCUBE(EnvDif, N)/a * c86 * min(lightmap,shadow) + hemisphere(c98,c99)) * albedo * c100
out    = diff + spec   (then fog, then /c135 exposure)
```

- No Fresnel, no DFG, no energy conservation, no blur. The `_s` map is a grayscale spec intensity that scales a mirror reflection directly.
- `P_Metal[DSB].mtd`: **SpecularMapColorPower = 2.5**, DiffuseMapColorPower = 0.5, EnvSpcSlotNo = 2. Metal had its diffuse halved and its spec multiplied by 2.5.
- Each area has **four hand-made specular cubemaps** (`EnvSpc_m10_000..003`, also `_010..013` etc.). `g_EnvSpcSlotNo` picks one per material (0 = dull leather/cloth, 1 = leather, 2 = metal, 3 = wet). Metal armor got a cubemap made for metal.
- Those cubemaps are **32×32 per face, 1 mip, uncompressed 24-bit RGB with no alpha channel** (raw DDS header: 24 bpp, masks ff0000/ff00/ff/0, cube caps). The hardware returns a = 1, so the shader's `/a` HDR decode does nothing: they are LDR. Across all 6 faces of 132 maps in 9 areas, the mean is about 0.07–0.13 and many maps reach 1.0. Slot 2 (metal) is the darkest on average (0.069) and isn't noticeably more "hot-spotty" than the others. So they are **not** high-res. Most of the "boldness" most likely came from the multipliers (2.5× MTD, the env-spec colour, no attenuation), not the texture.

### DSR (forward, linear, split-sum PBR)

```
spec_tex = lerp(t1, t4, vtx.a)           // the _s map
if gFC_MaterialWorkflow == 0:            // "metal/rough" (default MTDs)
    rough   = spec_tex.r
    metal   = spec_tex.g
    f0_diel = spec_tex.b * 0.2 * lum(SpcMapMulCol)
    ao      = spec_tex.a
    base    = (albedo * lerp(DifMapMulCol, SpcMapMulCol, metal))^2.2
    diffCol = base * (1-metal) * ao
    F0      = lerp(f0_diel, base, metal) * ao
else:                                    // workflow 1, "_Spec" MTDs (legacy spec-gloss)
    F0      = saturate(spec_tex.rgb * SpcMapMulCol)^2.2
    rough   = spec_tex.a
mip  = (LightProbeParam.w - 1) + 1.2*log2(rough) - 2          // UE4-style
LD   = cubeLOD(t12, dominantDir(N,R,rough), mip).rgb * EnvSpcMapMulCol * LightProbeParam.x
DFG  = t9 LUT(rough, NdotV)
spec = LD * horizonOcc(sat(1+1.3*dot(Ngeom,R))^2) * (F0*DFG.x + sat(50*lum(F0))*DFG.y)
diff = cubeLOD(t11, N, 0) * EnvDifMapMulCol * LightProbeParam.x * diffCol
out  = ((spec + diff) * ao) * min(lightmap^p, shadow^p) * mul + hemisphere * diffCol + clustered point lights (GGX)
```

The cbuffer offsets give the names directly: cb0[3] `gFC_EnvDifMapMulCol`, cb0[4] `gFC_EnvSpcMapMulCol`, cb0[9]/[10] `gFC_DifMapMulCol`/`gFC_SpcMapMulCol`, cb0[79] `gFC_LightProbeParam`, cb0[85] `gFC_MaterialWorkflow`, cb0[100] `gFC_MaterialOverrideParams`, cb0[101] `gFC_DebugPointLightParams`, cb0[102] `gFC_DebugDraw`.

## What QLOC changed that dims the armor

1. **The `_s` textures were re-authored as packed PBR maps.** Measured on `BD_M_2560`: PTDE `_s` is grayscale (R=G=B ≈ 0.10). DSR `_s` is R≈0.43 (roughness), G≈0.79 (metal), B≈0.06 (constant), A=1. 800+ armor material slots use the base MTDs (`P_Metal[DSB]` 331, `P_DullLeather[DSB]` 303, `P_Leather[DSB]` 205, …), so they all take the workflow-0 path. Only about 70 use the `_Spec` (workflow 1) variants.
2. **The authored roughness is high.** On metal pixels (G > 0.5) across 14 sampled armor textures, the mean roughness is **0.6–0.87** for most sets (only a few, such as BD_M_2560/9220, sit around 0.45). With 8-mip 256² probes, that formula picks **mip ≈ 4–4.7** (faces of about 10–16 px). Reflections become a soft ambient tint, not a mirror. PTDE sampled its cubemap at full resolution with no roughness at all. **This is likely the biggest single cause** (a hypothesis: no in-game A/B was done; `ForceRoughnessValue` in the debug menu would test it).
   - The packed R/G/B content of these maps is also the main evidence that MTDs without a `g_MaterialWorkflow` param default to workflow 0. Read as legacy (workflow 1), these maps would give strongly coloured F0 and roughness = 1 everywhere.
3. **The metal colour comes from the old, dark diffuse textures.** DSR kept essentially the PTDE albedo (mean sRGB about 0.12–0.19 on most metal armor). Under metalness, F0 = albedo^2.2, which is about 0.01–0.05 linear (≈0.15–0.26 in gamma terms). That roughly matches PTDE's average spec × 2.5, but metal also loses its diffuse entirely (×(1−metal)). With blurred reflections, nothing is left to read as "shine".
   - **Correction (2026-11-18):** the 0.01–0.05 figure only holds for the darker sets sampled earlier. The **Knight Set** (model 9550) measures mean metal albedo sRGB 0.25–0.40 → **F0 ≈ 0.08–0.14** linear on body/helm/arms and ≈ 0.04–0.06 on the legs (metal G ≈ 0.66). Real steel is ≈ 0.56, so even this set reflects about 4–6× less than physical steel. Its roughness is 0.46–0.58 (legs 0.83). The `--f0-lift` option in `metal_roughness_patch/` targets this.
4. **The MTD multipliers were flattened.** DSR `P_Metal[DSB]`: SpecularMapColorPower **1.0** (PTDE 2.5), DiffuseMapColorPower 0.5 in `Mtd.mtdbnd.dcx` (an earlier note said 0.7; a re-read on 2026-11-18 gives 0.5). `P_DullLeather[DSB]` sends the shader exactly the same values as `P_Metal`, so the shader can't tell them apart. `P_Leather` differs only in DiffuseMapColorPower (0.7). In workflow 0, SpcMapMulCol only tints the metal base colour, so the 2.5× spec boost is simply gone.
5. **Energy-conserving and occlusion terms PTDE never had:** DFG scaling (well under 1 at roughness ≥ 0.6), horizon occlusion, the spec-map alpha multiply, the **screen-space AO** sample (t8, `gFC_SAOParams`) that multiplies the whole env term, and Fresnel that is near zero for F0 at about 0.02 apart from grazing angles. Spec-map alpha isn't purely AO: `(1 − A) × ForceEmissiveMulValue × 10` also feeds emissive.
6. **Per-material cubemap slots are gone (corrected).** DSR has two sets of specular cubemaps:
   - **Baked GI probes:** all **342** `GI_EnvSpc_*` probes in `map/mXX/GI_EnvM_mXX.tpfbhd` have slot suffix `_0`. They are **256² BC6H HDR with 8 prefiltered mips**.
   - **Legacy per-area env lights:** these still ship, in `map/mXX/mXX_9999.tpf.dcx` plus defaults in `other/envlight.tpf` (`EnvSpc_def_*`). They were also remade as 256² BC6H with 8 mips (`EnvDif` is 64²), but **only the slot-0 cubemap of each env light survives**: 67 of 68 end in 0. PTDE shipped slots 0–3 per env light.
   
   DSR's cubemaps are 8× the resolution of PTDE's, not lower. `g_EnvSpcSlotNo` still exists in the MTDs, but the metal-specific slot-2 cubemap no longer exists anywhere.

## Debug menu knobs (strings still in `DarkSoulsRemastered.exe`)

These map onto the shader constants above:

| Menu string | Shader constant (inferred) | Effect |
|---|---|---|
| `ForceRoughnessValue` / `ForceMetalnessValue` / `ForceDiffuseF0Value` / `ForceEmissiveMulValue` | `gFC_MaterialOverrideParams.xyzw` | Encoded as 0 = off, 1+v = force v (from `sat(o)*(o-1-tex)+tex`). Forcing roughness to about 0.1–0.2 would show how much shine the textures alone are costing. |
| `Gbuffer debug` (LitColor/DiffuseColor/SpecularColor/EmissiveColor/Roughness/Subsurface/AO) | `gFC_DebugDraw.x` → `o1` | View cases in the shader switch |
| `ForceDiffuseMapChangeMode` / `ForceSpecularMapChangeMode` (ALL BLACK/WHITE) | `gFC_DebugDraw.y` bits | Forces diffuse/F0 to 0 or 1 |
| `LightMap multiplier` / `LightMap pow` | `gFC_DebugPointLightParams.y/.z` | Scales both lightmap and shadow terms |
| `Normal Strength` | `gFC_LightProbeParam.z` | Bump strength |
| `Ambient strength` [float] | possibly `gFC_LightProbeParam.x` (multiplies both probe diffuse and probe spec) | candidate |
| `EnableChr_GIEnvLight` [on/off]. JP label: キャラにGI_EnvLight(Application)適用, "apply GI env light to characters" | CPU side | candidate switch |
| `[%d] <EnvMap` [int] | unknown | candidate |
| `LightingModel` (Directional / EnvMap / HDR EnvMap / EnvMap Plus) | unknown | candidate |
| `Use reference mode for IBL`, `Use local blended cubemaps`, `Use SH light probes instead of cubemaps for GI`, `Env map slot`, `GI map slot` | CPU side | candidates |

**The "cubemap intensity" switch you remember is one of the candidate rows; I couldn't confirm which one.** None of them was traced into code. The links from menu entries to cbuffer fields come only from the order of the strings in the exe and matching value ranges. Confirming them means cross-referencing each string's address to the global it writes.

### Update: the debug variables are live in retail

The menu UI code is gone (no code references any of the labels). Its backing store is still there: a table of 28 `m_dbg*` entries in `.data` (name, type at +0x64, pointer at +0x68), and the render code still reads them. Retail defaults:

| Variable | VA | Default |
|---|---|---|
| `m_dbgGIEnvLightMode` | 0x141A2A0F4 (byte) | 1 |
| `m_dbgAmbientStrength` | 0x141A2A130 | 1.5 |
| `m_dbgLightMapMul` / `Pow` | 0x141A2A114 / 118 | 1.5 / 2.0 |
| `m_dbgForceRoughness` / `Metalness` / `DiffuseF0` | 0x141A2A0FC / 0F8 / 100 | −1 (off) |
| `m_dbgForceEmissiveMul` | 0x141A2A104 | 1.0 |
| `m_dbgLightingModel` | 0x141A2A13C | 1 |
| `m_dbgDirDif` / `DirSpcMultiplier` | 0x141A2A144 / 140 | 1.0 |
| `m_dbgBloomStrengthMultiplier` | 0x141A2A134 | 0.16 |

`metal_roughness_patch/dsr_dbgvars.py` reads and writes them in the running game.

**`EnableChr_GIEnvLight` (`m_dbgGIEnvLightMode`)** is read in four places:
- `0x1401EAE41` and `0x1401EB3EE`: the per-object **GI probe lookup**. It resets, then refills, two cached probe ids at object +0x2348/+0x234A.
  - At the first site, the flag only matters when two earlier checks fail (`0x140296180` returns false and `0x14022AD80` ≠ 3). In that case, flag = 0 returns early and the ids aren't updated.
  - A separate function (`0x1401FDCF2`) builds the debug names `GI_EnvSpc_mXX_YY_NNNN: EnvSpc_mXX_NNN` from map data. That shows each baked probe is linked to a legacy env-light id.
- `0x140216354` and `0x14022015E`: draw-record setup. `useGI = (drawable[+0x39] & 0x20) && flag`. When set, the draw gets a per-object float from the object (+0x1F4, most likely the probe blend weight). When clear, it gets **−1.0** instead.

Bit 0x20 is a per-drawable flag. Together with the label ("apply GI_EnvLight to characters"), it most likely marks character models.

Most likely effect of turning it off: characters stop choosing the baked GI probe for their position and stop blending between probes. They probably fall back to the area's **legacy env light** (`EnvSpc_mXX_NN0` / `EnvDif_mXX_NN0`, which still ship), so lighting and reflections would change in bigger steps between areas instead of following the baked probes. This is **inference**. The code that consumes the −1 sentinel wasn't traced, and much of the surrounding render code is encrypted at rest (it decodes as junk and jumps into the second `.text`), so a live test is the reliable way to see.

**`m_dbgAmbientStrength` (1.5)** is read at `0x140563483` and `0x140563B3B`. It multiplies two float4s (+0x60 and +0x70) of a per-probe lighting record built from 0x110-byte probe entries. So it does scale probe lighting. Whether those two vectors end up as `gFC_EnvDif/EnvSpcMapMulCol`, `LightProbeParam.x` or the hemisphere colours wasn't traced. Setting it live shows directly whether it's your "cubemap intensity" knob.

**Force\* encoding:** the setter that receives `ForceRoughness`/`Metalness`/`DiffuseF0` (`0x1401516D0`) is encrypted at rest. "−1 = off, v = force v" is inferred from the default −1 and from the shader-side `sat(o)*(o−1−tex)+tex` form, which suggests the CPU sends `v+1`. Untested.

## Levers for a mod (in order of likely impact)

Prototype for lever 1: `metal_roughness_patch/` (metal-scoped `rough *= lerp(1, k, metal)` in 924 FLVER pixel shaders, validated on a D3D11 device, not yet tested in game).


1. **Shader:** remap roughness before the mip and DFG lookups. Something like `rough = rough * k` or `pow(rough, γ)`, applied only when `metal > 0.5`. Alternatively, change the mip bias (`-2` → `-3`/`-4`).
2. **Shader:** add back a PTDE-style specular gain for metals (e.g. multiply the F0 term by `lum(SpcMapMulCol)`), so the MTD power works again.
3. **MTD:** set `g_SpecularMapColorPower` on `P_Metal[DSB]*.mtd` back to 2.5. In workflow 0 this brightens the metal base colour (F0 ×≈7.5 linear), since `base = (albedo * SpcMapMulCol)^2.2`. Assumes the engine sets `gFC_SpcMapMulCol = color × power`, as PTDE's c101 did.
4. **Textures:** lower the R channel of metal `_s` maps (most invasive).
5. **Runtime:** raise `gFC_LightProbeParam.x` / `gFC_EnvSpcMapMulCol` (global; brightens world ambient too).

## Not verified

- No in-game visual comparison was made. The ranking of causes is reasoning from the shader math, not measured.
- The default `gFC_MaterialWorkflow` when an MTD omits the param (e.g. `P_Metal[DSB].mtd`) is assumed to be 0. Evidence: the DSR `_s` maps hold packed rough/metal data, `P_Metal[DSB]_Alp` sets 0 explicitly, and every `_Spec` variant sets 1.
- The MTD `g_LightingType` → `HemEnv` shader-variant selection wasn't traced. The HemEnv variant was chosen because it's the one with both env cubemaps bound.
- PTDE's runtime `c87` (env-spec colour) and DSR's `gFC_EnvSpcMapMulCol` / `LightProbeParam` values weren't captured. They come from DrawParam / light banks at runtime.
- `LightProbeParam.w` is assumed to be the probe mip count (8). The DX9 deferred shader uses `sqrt(rough) * w`, consistent with that.
- The PTDE MTD reader is heuristic. The `P_Metal[DSB]` values above were hex-checked; others in the PTDE list may be misread.
