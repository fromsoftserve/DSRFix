# DSR debug variables vs. cubemap / reflection strength

Read-only investigation, 2026-11-23. No game file, DLL, param, shader bundle or game memory was touched.
Scratch scripts (PE parser, xref scanner, capstone disassembly helpers) are in the session scratchpad
(`...\scratchpad\dbgrefl\`) and may be cleared.

## Short answer

**There is no debug variable that boosts cubemap / probe reflections.** The retail exe's m_dbg table has 28
entries (listed below). None of them reaches the env-spec gain (`gFC_EnvSpcMapMulCol`) or the probe intensity
(`gFC_LightProbeParam.x`).

The probe intensity is a **hard-coded CPU constant**:

| Env path | `gFC_LightProbeParam` (cb0[79]) |
|---|---|
| Baked GI probe path (`GI_EnvSpc_*` / `GI_EnvDif_*`) | `(1.0, 0, m_dbgNormalStrength, mipCount)` |
| Legacy env-light path (`EnvSpc_mXX_NNN_0` / `EnvDif_*`) | `(3.0, 0, m_dbgNormalStrength, mipCount)` |

So the legacy cubes are fed into the shader **3× brighter** than the GI probes, both diffuse and specular. The only
debug switch that changes which path a drawable takes is `m_dbgGIEnvLightMode` (menu label `EnableChr_GIEnvLight`,
JP "apply GI_EnvLight to characters"). That is the most plausible origin of a remembered "reflection boost"
setting, but it swaps *which* cube is used (and the 1×/3× gain with it); it is not a gain slider, and its
effect at 0 is not fully determined statically (see §3).

To make everything (armor especially) more reflective, the reliable levers are shader-side or a DLL cbuffer
override, not a debug variable (§4).

## 1. The m_dbg table (all 28 entries)

Table at RVA `0x1A2A160`, stride 0x70 (UTF-16 name, +0x64 type, +0x68 pointer). Dumped from the exe file;
defaults are the file's initialised `.data`. "Readers" = RIP-relative references found by a byte scan of both
`.text` sections plus capstone disassembly of the containing function. **The second `.text` and some functions in
the first are encrypted at rest**, so "no reader" means "none in plaintext code", not "unused".

| # | Variable | RVA | Default | Readers / what it does (this pass) |
|---|---|---|---|---|
| 0 | m_dbgForceDiffuseMapChangeMode | 0x1A2A0E4 | -1 | draw-record setup, `gFC_DebugDraw` bits |
| 1 | m_dbgForceLightMapChangeMode | 0x1A2A0EC | -1 | 0x14022BB40 |
| 2 | m_dbgLightMapMul | 0x1A2A114 | 1.5 | → `gFC_DebugPointLightParams.y` (A cb0[101] / B cb0[186]) |
| 3 | m_dbgLightMapPow | 0x1A2A118 | 2.0 | → `gFC_DebugPointLightParams.z` |
| 4 | m_dbgForceMetalnessChangeMode | 0x1A2A0F8 | -1 | → `gFC_MaterialOverrideParams` (A cb0[100] / B cb0[185]) |
| 5 | m_dbgForceRoughnessChangeMode | 0x1A2A0FC | -1 | same |
| 6–9 | m_dbgPointLightIntensity[0..3] | 0x1A2A120..12C | 1.6, 3, 3, 3 | per-category point-light colour scale (table index = light category byte; 0x1401C0D22 and two more sites). Menu: LocalPlayerLantern / Sfx / DynamicMap / FixedMap |
| 10 | m_dbgLightingModel | 0x1A2A13C | 1 | see §2.4: written by the engine, read only by a `GIMapMaker::GetLightingModel` log |
| 11 | m_dbgAmbientStrength | 0x1A2A130 | 1.5 | **hemisphere ambient only** (§2.2) |
| 12 | m_dbgDirDifMultiplier | 0x1A2A144 | 1.0 | no plaintext reader |
| 13 | m_dbgDirSpcMultiplier | 0x1A2A140 | 1.0 | no plaintext reader (the earlier hits were aliases of the LightingModel stores) |
| 14 | m_dbgForceDiffuseF0ChangeMode | 0x1A2A100 | -1 | → `MaterialOverrideParams.z` |
| 15 | m_dbgForceEmissiveMulChangeMode | 0x1A2A104 | 1.0 | → `MaterialOverrideParams.w` |
| 16 | m_dbgShowGBuffer | 0x1C71D08 (.bss) | 0 | `gFC_DebugDraw.x` |
| 17 | m_dbgGIEnvLightMode | 0x1A2A0F4 (byte) | 1 | **GI-probe vs legacy env path** (§3) |
| 18 | m_dbgEnvMap | 0x1A2A108 | -1 | ≥0 replaces the legacy env-light row index (0x1401EAF0F). It picks a cube, it is not a gain |
| 19 | m_dbgNormalStrength | 0x1A2A11C | 1.0 | → `gFC_LightProbeParam.z` (bump strength) |
| 20 | m_dbgUseDetailBump | 0x1A2A0F5 (byte) | 1 | → `gFC_DetailBumpParam` (cb0[78]) at 0x1401C1D66 |
| 21 | m_dbgBloomStrengthMultiplier | 0x1A2A134 | 0.16 | bloom |
| 22 | m_dbgPointLightFalloffMode | 0x1A2A10C | 3 | → `DebugPointLightParams.x` |
| 23 | m_dbgPointLightFalloffDecay | 0x1A2A110 | 2.0 | point lights |
| 24 | m_dbgDirLightCount | 0x1A2A138 | 2 | no plaintext reader |
| 25 | m_dbgRefSamples | 0x1C71D14 (.bss) | 0 | no plaintext reader ("Use reference mode for IBL") |
| 26 | m_dbgEnvSlot | 0x1C71D18 (.bss) | 0 | no plaintext reader ("Env map slot") |
| 27 | m_dbgGISlot | 0x1C71D1C (.bss) | 0 | no plaintext reader ("GI map slot") |

The block also has unnamed slots with menu labels but no table entry:

| RVA | Default | Probable menu item |
|---|---|---|
| 0x1A2A0E0 | -1 | `ForceShaderChangeMode` (DEFAULT/Normal/Ghost/HemEnv/HemEnvLerp/…); read at 0x140296180 as "value ∈ {3,4}" (HemEnv / HemEnvLerp) |
| 0x1A2A0E8 | -1 | `ForceSpecularMapChangeMode` (ALL BLACK/WHITE), read beside ForceDiffuseMap |
| 0x1A2A0F0 | -1 | read at 0x14022BB43, next to ForceLightMap (probably `ForcePointLightTypeChangeMode`) |
| 0x1A2A148 | 1.0 | "SFX light scattering multiplier", passed to the `gFC_SfxLightScatteringParams` setter (0x1401C0F40) |
| 0x1A2A14C / 150 | 0.04 / 0.3 | probably "PBR water F0" / "PBR water roughness" |
| 0x1A2A154 | 30 | probably "Temporal velocity weight" |
| 0x1A2A0F6 / 0F7 | 0 / 0 | possible bools for "Use SH light probes instead of cubemaps for GI", "Use local blended cubemaps", "Use PBR light reflections": **no plaintext reader found** |

### Debug-menu strings near reflections (no gain among them)

All UTF-16 in `.rdata` 0x1305800–0x1306900, in menu order: `ForceShaderChangeMode`, `ForceLightMapChangeMode`,
`ForceDiffuseMapChangeMode`, `ForceSpecularMapChangeMode`, `ForcePointLightTypeChangeMode`, `EnableChr_GIEnvLight`,
`ForceMetalness/Roughness/DiffuseF0/EmissiveMulValue`, `EnvMap`, `Gbuffer debug`, point-light falloff/intensity
items, `LightMap multiplier/pow`, `Normal Strength`, **`Use SH light probes instead of cubemaps for GI`**,
**`Use local blended cubemaps`**, `Use Detail Bump`, **`Use reference mode for IBL`**, `Unused`,
`Ambient strength`, `Bloom strength multiplier`, `Directional light count`, **`GI map slot`**, **`Env map slot`**,
`LightingModel` (Directional / EnvMap / HDR EnvMap / EnvMap Plus), `Directional light diffuse/specular multiplier`,
`SFX light scattering multiplier`, `Water light debug mode`, **`Use PBR light reflections`**, `PBR water F0`,
`PBR water roughness`, `Temporal velocity weight`.

Elsewhere: `Reflection probe weights: (%.2f, …)`, `Create reflection probes [press …`, `Max lights in reflection
cluster: %d`. There is no "env/cubemap/reflection intensity", "IBL scale" or "specular boost" string. The bold items
are switches or slot pickers, and none has a plaintext reader.

## 2. Where the env constants come from (traced)

### 2.1 The per-draw register file

The CPU fills a float4 register file inside the draw context (`rdx`/`rbp` in the setters). Family A register *n* is at
`ctx + 0x1230 + 16·n`, confirmed by eight independent setters:

| Store | Register | Setter / source |
|---|---|---|
| +0x12A0 / +0x12B0 | cb0[7] / [8] `gFC_HemAmbCol_u/_d` | LightBank, ×AmbientStrength |
| +0x1260 / +0x1270 | cb0[3] / [4] `gFC_EnvDifMapMulCol` / `gFC_EnvSpcMapMulCol` | LightBank env colours |
| +0x1240 / +0x1250 | cb0[1] / [2] `…MulCol2` | second bank, for blends |
| +0x12C0 / +0x12D0 | cb0[9] / [10] `DifMapMulCol` / `SpcMapMulCol` | 0x1401C1240 (material) |
| +0x1710 | cb0[78] `gFC_DetailBumpParam` | 0x1401C1D10 (`UseDetailBump`) |
| +0x1720 | **cb0[79] `gFC_LightProbeParam`** | **0x1401C0E40** |
| +0x1740 / +0x1770 / +0x1780 | cb0[81] / [84] / [85] PntLightCount, SfxLightScattering, MaterialWorkflow | |
| +0x1870 | cb0[100] `gFC_MaterialOverrideParams` | 0x1401C0E60 |

How family B's `DL_FREG_*` layout is filled from this store (cb0[86]/[87]/[184]/[194]) was **not found**. There is
no direct store to the matching offsets and no remap table turned up.

### 2.2 `m_dbgAmbientStrength`: hemisphere only (confirmed)

`0x140563460` copies a 0xB0-byte LightBank record out of 0x110-byte bank rows and multiplies record +0x60/+0x70 by
`m_dbgAmbientStrength`. The env setter `0x1401C6900` stores record +0x60/+0x70 to ctx+0x12A0/+0x12B0, i.e.
**cb0[7]/[8] `HemAmbCol_u/_d`**. That matches the earlier capture result `HemAmbCol = 1.5·lin(c·a)`. The hemisphere
term is diffuse only, so this does nothing for metal armour. The "possibly LightProbeParam.x" guess in
armor-specular-findings.md is wrong.

### 2.3 `gFC_EnvDif/EnvSpcMapMulCol`: bank colour × per-drawable float

`0x140563B80` builds the four env vectors from the LightBank row (`+0x40` envDif, `+0x48` envSpc, linearised by
`0x140564510`). `0x140563C30` lerps two banks with a weight. `0x1401C6900` / `0x1401C6C40` then multiply EnvDif,
EnvSpc, the `…2` copies and SpcLightCol by `drawable[+0x14C]` when it is ≠ 1.0. That float comes from the draw caller
(0x1402167A5 / 0x14022061B); its meaning is unknown (likely a per-object light scale). **No debug variable is
involved.** Raising `envSpc_colA` in the LightBank param rows is the data-side way to raise EnvSpcMapMulCol.

### 2.4 `gFC_LightProbeParam`: constants, not debug vars (confirmed)

Both callers of the cb0[79] setter `0x1401C0E40` build the vector inline:

- **Legacy env-light path, `0x1401EADE0`** (texture names `EnvDif_%s_%03d_%1d` / `EnvSpc_%s_%03d_%1d` via
  0x140563E70/0x140563F00; binds t11, t12, t13, t14):
  `LP = (3.0 [rdata 0x1412C80AC], 0, m_dbgNormalStrength, mipCount(t12))` at 0x1401EB2C3.
- **GI probe path, `0x1401EB320`** (names `GI_EnvDif_%s_%02d_%04d_%1d` / `GI_EnvSpc_%s_%02d_%04d_%d` via
  0x140563F90/0x140564000; binds t11, t12):
  `LP = (1.0, 0, m_dbgNormalStrength, mipCount)` if the texture is a cube, else `(1.0, 0, NS, 1.0)` (0x1401EB7C6).

The 3.0 at 0x1412C80AC is a shared `.rdata` literal (its neighbour is 15.0), so it must not be patched in place.
`LP.y` is always 0. Family A never reads `.y`. Family B reads `cb0[184].y` as its env-spec gain, so **B's cb0[184]
can't be a plain copy of LightProbeParam**, or family-B spec would be zero. It is a separate, untraced vector.

`m_dbgLightingModel`: the engine writes it itself (=2 at 0x140257184, =1 at 0x14025720B, =f() at 0x140291E80, each
followed by a listener call through vtable +0x48). The only plaintext read is a `GIMapMaker::GetLightingModel` log
call (0x1401FFFDE). A poke would be overwritten and wouldn't notify the listener. It looks like a GI-bake-tool
setting, not a runtime IBL gain. **Unverified.** Don't assign enum indices from the string order.

## 3. `m_dbgGIEnvLightMode`: the only reflection-path switch

The decision chain (all plaintext):

1. Draw-record setup (0x140216354 / 0x14022015E):
   `useGI = (drawable[+0x39] & 0x20) && m_dbgGIEnvLightMode`.
   The record field +0xE0 is set to `drawable[+0x1F4]` (probe blend weight) if useGI, else **−1.0**
   (`.rdata 0x141615C88`).
2. Selector (0x14020E2FE): if `rec[+0xE0] ≥ 0` or `rec[+0xF0] != 0`, take the **GI path** (`0x1401EB320`, LP.x = 1).
   Otherwise take the **legacy path** (`0x1401EADE0`, LP.x = 3).
3. The GI path returns without binding anything when `m_dbgGIEnvLightMode == 0`.
   The legacy path runs only if one of these holds:
   - `ForceShaderChangeMode` (0x1A2A0E0) ∈ {3,4} (HemEnv / HemEnvLerp forced);
   - the material's type field (`+0x1F4` of the material entry, via 0x14022AD80) == 3;
   - `m_dbgGIEnvLightMode != 0`.

   Otherwise it also returns without binding.

What this means (inference, **not tested in game**):

- **Default (1):** drawables with bit 0x20 (most likely characters, per the menu label) and a valid weight use the
  baked GI probe at ×1. Everything else uses the legacy area env-light cube at **×3**.
- **Setting 0:** bit-0x20 drawables get −1 and fall to the legacy path at ×3, *if* their material type is 3
  (likely the HemEnv lighting type that armor MTDs use, but the `+0x1F4` field wasn't mapped to an MTD param).
  If not, nothing is bound for that draw, and the cube/LP from the previous draw stays bound (stale state:
  flicker or wrong probe).
- The legacy cubes are `EnvSpc_mXX_NN0` (256² BC6H, 8 mips, slot 0 only), a coarser per-area light than the
  position-blended GI probes. So armor could get **up to ~3× brighter env reflections and env diffuse**, but with
  less accurate, per-area lighting.

**Live test (safe, reversible):** `py -3 dsr_dbgvars.py set GIEnvLightMode 0`, look at metal armor in a few areas,
then `set GIEnvLightMode 1`. Look for: brighter or more uniform reflections (legacy ×3 path), or flicker/wrong colours
(stale-state case). Combining it with `set ForceRoughness 0.15` makes the cube content easy to read. The tool already
supports this variable, so no change is needed.

## 4. What can actually make things more reflective

| Lever | Scope | Effect | How | Status |
|---|---|---|---|---|
| `GIEnvLightMode 0` | bit-0x20 drawables (characters?) | legacy cube at LP.x 3 vs 1 (env spec **and** diffuse) | dsr_dbgvars.py, live | inferred; test first |
| `ForceRoughness v` (0..1) | **global** (every lit FLVER) | sharper, brighter-looking reflections everywhere; destroys material variety | dsr_dbgvars.py | encoding confirmed: CPU sends 0 if v<0, else v+1 (0x1401C0E60) |
| `ForceMetalness v` | global | v=1 makes everything chrome; diffuse cut | dsr_dbgvars.py | confirmed path; diagnostic only |
| `PointLightIntensity[0..3]` | global, per light category | GGX point-light highlights (metal sees only the GGX lobe) | **not in dsr_dbgvars.py**; would be 4 floats at 0x1A2A120/124/128/12C, table names `m_dbgPointLightIntensity[0..3]`, defaults 1.6/3/3/3 | confirmed path; suggested addition, not made |
| LightBank `envSpc_col*` | per area row, everything using that bank | EnvSpcMapMulCol, env spec only (diffuse untouched) | DrawParam edit | data path confirmed |
| DLL cbuffer override, family A `cb0[4].xyz` (EnvSpcMapMulCol) × k | everything family A (600 programs) | env spec only | patch $Globals in the DLL's existing Map/Unmap tracking (`reflect_recon.cpp`) for family-A lit PS | feasible, not built |
| DLL override, family A `cb0[79].x` | family A | env spec **and** env diffuse | same | lifts ambient too; prefer cb0[4] |
| DLL override, family B `cb0[87].xyz` or `cb0[184].y` | family B (348 programs, e.g. HemEnvAlp/PntSS) | env spec only | same | 184/194 semantics untraced; capture values first |
| Shader patch (patch_shaders.py) | per program family, can be gated by metal (G) | e.g. `spec *= lerp(1,k,metal)` after the t12 sample, or a mip-bias change | existing patch pipeline | most controllable; armor-only possible via metal mask |

DLL override cautions:

- **Key on shader family, never on byte offset alone.**
  - Byte 1392 is family B's env-spec colour (`DL_FREG_087`) but family A's `gFC_ClusterParam`.
  - Byte 1376 is B's `DL_FREG_086` but A's `gFC_ClipInfo`.
  - `vol_probe.cpp` already classifies programs as A/B from their RDEF. Reuse that.
- An override on `$Globals` is global for that family, so map geometry gets brighter too. For "armor especially",
  the shader-side metal-gated gain is the better tool. Neither the cbuffer nor the debug vars can target
  characters, apart from the `GIEnvLightMode` path switch.

## 5. Not verified / open

- In-game effect of `GIEnvLightMode = 0`: legacy ×3 vs stale state. Also not mapped: what bit 0x20 marks exactly,
  and what material `+0x1F4 == 3` means.
- Family B: which CPU vector lands in `cb0[184]` (.x env-diffuse gain, .y env-spec gain, .w mip count) and in
  `cb0[194]` (.x diffuse multiplier, .y t14 blend weight). Capture them with the DLL's cbuffer tracking for one
  HemEnvPntSS draw before overriding.
- The bool slots 0x1A2A0F6/0F7 and `RefSamples` / `EnvSlot` / `GISlot` / `DirSpcMultiplier` / `DirDifMultiplier`
  / `DirLightCount` have no plaintext readers. They may be read from encrypted code, or be dead.
- The meaning of `drawable[+0x14C]` (the env/spec-light colour scale) is unknown.
