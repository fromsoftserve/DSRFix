# Albedo audit: DSR vs PTDE, and DSR albedo + spec energy conservation (2026-11-22)

Read-only. Nothing in either game folder was written and nothing was installed.

Scope: every live map FLVER in m10–m18. That is 3,064 FLVERs and 25,549 materials with `g_Diffuse`. Of the albedos, 1,237 unique textures pair with PTDE.

Files:
- **Scripts:** `albedo_audit/albedo_audit.py` (stages collect / port / energy / report / sheet), `albedo_audit/shader_dump.py` (disassembly), `albedo_audit/stage_fixes.py` (staged fixes, dry run by default).
- **Machine-readable:** `albedo-audit.json` (summary + worst 60) and `albedo-audit.csv` (all 2,810 albedo/spec pairs).
- **Contact sheets:** `albedo_audit/sheets/worst_offenders.png` (PTDE albedo | DSR albedo | spec RGB | R | G | B | A) and `albedo_audit/sheets/port_check.png`.
- `albedo_audit/cache/`, `asm/` and `sheets/` are not in git.

Terms used below:
- "RC4" = the live DDS differs from the `rc4_backup` copy.
- "QLOC vanilla" = the `rc4_backup` copy, or the live copy where RC4 did not replace the archive.
- Ratios = mean linear luminance (pow 2.2, the shader's own decode), DSR / PTDE, at a matched mip ≤ 256 px.

## Short answer

1. **DSR's albedo textures are not brighter or more saturated than PTDE's overall.**
   - Over 1,237 albedos: median linear ratio 0.99, pooled 1.00.
   - Saturation is slightly *lower*: −0.012 mean HSV S, −0.015 weighted by use.
   - The QLOC-vanilla subset agrees: pooled 0.998, saturation −0.020.
   - Firelink (m10_02): use-weighted 0.965, saturation −0.014.
   - **A global albedo darkening is not justified by the data.**

2. **There is no single global scale; the differences are per texture.**
   - p10–p90 is 0.85–1.61x: 228 textures are over 1.25x and 72 are under 0.8x.
   - The brightest are almost all RC4 upscales that also lifted the tone.
   - The top Firelink ratios were rechecked from mip 0, with both sides downsampled the same way. The brightening is in the image itself, not in RC4's mip chain.
   - Firelink examples (mip-0 ratio):

     | texture | DSR / PTDE | note |
     |---|---|---|
     | `m10_wall_stone` | 1.71x | QLOC vanilla 0.99x; 134 materials |
     | `m10_01_cliff_01` | 2.03x | QLOC 1.22x |
     | `m10_rust` | 2.65x | QLOC 1.69x |
     | `m10_window_shutter` | 1.60x | QLOC 0.85x |
     | `m10_wall_neatly` | 1.81x | QLOC 1.09x |
     | `m10_grass_02` | 2.93x | QLOC 1.00x |
     | `m10_01_side_01` | 1.86x | QLOC, not RC4 |
     | `m10_decal_floor_rubble` | 1.48x | QLOC, not RC4 |

   - The floors are at PTDE level, 0.93–0.99x: `m10_floor_block*`, `m10_floor_cobble`, `m10_wood_passage`, `m10_stair`, `m10_section_01`.
   - **The brighter floor in the user's screenshot is lighting, not texture.**

3. **The same texel gives the same response in both games, so the equivalent albedo scale is 1.0.**
   - DSR linearises in the shader, `(tex·DifMapMulCol)^2.2`, lights in linear, then applies `^(1/2.2)`.
   - PTDE stays in gamma: `tex·DifMapMulCol·light`.
   - For one light term both show `tex·mul·L^(1/2.2)`.
   - No albedo is stored as `_SRGB` (BC7_UNORM 1,015, DXT1 275), and the shader applies its own pow 2.2, so nothing is decoded twice. (The SRV format itself is not visible in the files.)
   - This holds across the map program families. Phn `DifSpcBmp`, `MulLit` (the [L] lightmapped MTDs) and the Alp / Lerp / PntS variants all compute `(alb·DifMapMulCol)^2.2`.
   - The live mod shader bnd gives the same result as vanilla on these checks.
   - With several lights, DSR's linear sum of the same inputs comes out *darker* than PTDE's gamma sum, since (Σxᵢ^2.2)^(1/2.2) ≤ Σxᵢ.
   - **So the brighter, more saturated look comes from light magnitudes, exposure / tonemap, bloom, fog and probes, not from how the albedo is decoded.**

4. **The MTD diffuse multiplier mostly matches PTDE. The mod's `_Spec` swaps restored it rather than raising it.**
   - **Against the PTDE FLVER's own MTD:** 10,337 materials can be checked. They come from the 1,404 of 3,007 files that exist in PTDE under the same name; 1,550 file names exist only in DSR/RC4. Of these, 10,140 are the same, 142 higher and 55 lower.
     - Higher, mostly: Burg m10_00 (`A10_Wet[DSB][L]_Alp` 0.4 → `M[DB]_Alp` 0.6, 2.44x linear, 40 materials), Darkroot `A12_Ground[DSB][L]` 0.5 → 0.6, and the light-shaft MTDs.
     - Lower, mostly: `A17_Light[D]` 2.0 → 1.0.
     - Firelink: 2 higher, 2 lower.
   - **Against QLOC vanilla:** the mod's `_Spec` → `M[DB]*` swaps did move `g_DiffuseMapColorPower` from QLOC's 0.5 to 0.6 on 727 swapped materials (1.2x on screen, 1.49x linear).
   - **Against PTDE:** for the 376 swapped materials with a PTDE match, PTDE's MTD was already 0.6 (median gain vs PTDE 1.00).
   - So QLOC's `_Spec` MTDs were the outlier, and the swap brought back PTDE's response. **Do not undo it.**
   - Aside: many of these were `[L]` (lightmapped) MTDs in PTDE. QLOC's `_Spec` replacements and our swap targets are not `[L]`. That is a lighting difference to check on the lighting side.

5. **Energy conservation: DSR almost never exceeds 1. The real problem is the opposite, dark "metal".**
   - diffuse + F0 > 1 on 11 of 2,810 albedo/spec pairs (49 of 28,011 slots, 0.06% of texels). All are lava, light or glass surfaces:
     - `m14_N_lava_01/03` and `m14_n_lava_01` (RC4 albedo and spec)
     - `m17_00_light_01`
     - `m12_00_waterfall_01`, `m12_dlc_waterfall_01`
     - `m15_window_glass_02`
     - `m14_sirobeta_00`
     - `m17_00_crystaltree_02`
     - `m18_floor_03`
   - Effective linear albedo is low: slot-weighted mean 0.034, and 74% of slots are under 0.04. That is texture sRGB 0.31 × DifMapMulCol 0.6, then ^2.2.
   - Dark metal: 206 of the 222 pairs with real metal coverage (101 unique spec maps, 988 slots) give metal texels F0 < 0.2.
     - Cause: QLOC/RC4's packed G marks metal on PTDE's dark albedo.
     - Examples: `m10_rust` (sRGB 0.18, F0 ≈ 0.02), `m10_00_torch_01`, `m15_gold` (QLOC, sRGB 0.16), `m10_window_grille_a`, `m12_00_swords`, `m19_b_metal_00`.
     - The shader already zeroes metal diffuse (×(1−G)), so these render near-black outside highlights.
   - **This inverts the brief's premise.** The fix is not to zero metal albedo; that would also kill the metal's spec. The fix is to unmark metal (rust is an oxide, i.e. dielectric) or to raise the base colour.

## 1. How the shaders turn albedo into radiance

Sources:
- **DSR vanilla:** `metal_roughness_patch/original/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, program `FRPG_Phn_DifSpcBmp______Csd_HemEnv.fpo`.
- **PTDE:** `/shader/FRPG_Flver_fpo.shaderbnd` from the dvdbnd, same program name, ps_3_0.
- Disassembly is in `albedo_audit/asm/{dsr,ptde}/`.

```
DSR (ps_5_0, map HemEnv family; workflow from cb0[85] gFC_MaterialWorkflow)
 alb   = (t0 + gFC_FgSkinAddColor) * vtxColor                    // t0 sampled UNORM
 wf0:  base    = (alb * lerp(DifMapMulCol, SpcMapMulCol, G))^2.2  // shader-side linearisation
       diffCol = base * (1-G) * AO                                 // no (1-F)
       F0      = sat(AO * lerp(min(0.2*B*lum(SpcMapMulCol),1), base, G))
 wf1:  diffCol = (alb * DifMapMulCol)^2.2 ;  F0 = sat(spec.rgb*SpcMapMulCol)^2.2 ; rough = spec.a
 out   = ((IBLspec + EnvDif*EnvDifMapMulCol*LightProbe.x*diffCol) * AO) * min(lightmap,shadow)^p
         + hemi(HemAmbCol_u/d) * diffCol  [* SSAO t8]  + sum of point lights (Lambert diffCol + GGX)
 out   = out^(1/2.2) -> fog (gamma) -> ^2.2 -> o0 (linear)
PTDE (ps_3_0, same program name)
 out   = (t0 + c156) * c100 * vtx * (EnvDif*c86*shadow + hemi(c98,c99)) + spec ; fog ; *c135.x/c135.y, saturate
DSR HemDir3 (FRPG_Phn_DifSpcBmp__________HemDir3): a direct port of PTDE's SM3 code; gamma-space Phong, albedo*c100, no pow
```

- **Albedo multiplier.** DSR `gFC_DifMapMulCol` (cb0[9]) is PTDE's c100. Both come from the MTD (`g_DiffuseMapColor × g_DiffuseMapColorPower`), usually 0.6 in both games.
  - The PTDE-verified comparison is in the short answer, item 4.
  - The generated table below uses a mixed reference: the PTDE FLVER MTD, else the pre-swap QLOC MTD, else the vanilla FLVER MTD.
  - So its "mod _Spec swap" rows are gains against QLOC, not against PTDE.
- **Diffuse weight** is (1−metal)·AO, with no (1−F). That is UE4-style and fine: at normal incidence it adds at most F0 (0.006–0.05 here) to diffuse.
- **The probe IBL is multiplied by AO twice:** `(spec + probe·diffCol)·AO`. This is moot in practice. All map spec maps have A = 1 (BC1, no alpha); the slot-weighted AO mean is 0.9996.
- **What the files cannot show:**
  - what the engine actually uploads to cb0[9] (assumed: the MTD value, as in PTDE);
  - PTDE's D3D9 `SRGBTEXTURE` sampler state (assumed off; the PTDE shader never linearises anything).
- **Open question, not checked in game.** DSR HemDir3 programs end in gamma (`div_sat o0, …, c135.y`), while HemEnv ends in linear (`^2.2`). A HemDir3 material writing into the same linear target would look brighter and washed out. After the swaps only one live map pair is HemDir3 (LT1), so this is moot for maps now.

## 2. Port check: are the live albedos PTDE's?

Mostly yes: almost every texture is the same picture, but few are bit-exact. Counts are unique textures, live DSR vs PTDE.

| class | n | what it means |
|---|---|---|
| identical / resized-identical | 27 / 1 | decode MAE < 0.004 |
| re-encoded / resized | 17 / 44 | same tone, compression or resize noise only |
| redetailed | 228 | same tone at 64 px, new detail at 256 px (RC4 upscales) |
| adjusted | 760 | same picture (corr > 0.85), tone or colour moved at 64 px. Includes mip-chain differences, so use the 256 px ratios in the tables. |
| different | 160 | corr < 0.85 or a large tone shift. 141 are RC4; for 101 of those, the QLOC vanilla copy was a port. |
| no PTDE texture | 49 | DSR-only names (`m10_base_floor_ground_02_w`, the m14/m15 `_w` / `_0x` variants, skies) |

- 1,030 of the 1,237 paired albedos are RC4 replacements, at 2–4x PTDE's size.
- RC4 also added same-name variants with a *different* picture to other blocks. The main one is `m12_00_wood_01/_02` in `m11_0000`: near-grey and 5x brighter. It could be an intentional Painted World variant or an error, so check it. These are listed in the tables, not rescaled.
- Names repeat across blocks with different content. Pairing therefore uses the live copy's own block, or the texture's PTDE home block, never two different blocks.

## 3. Energy conservation (DSR live), per albedo/spec layer pair

Method:
- Layers pair as Diffuse ↔ Specular and Diffuse_2 ↔ Specular_2, decoded at a common mip ≤ 256 px.
- Workflow is taken from the spec format: BC1 → packed, BC7 → PTDE colour spec. That gives 2,705 packed pairs, 104 PTDE and 1 HemDir3.
- On 28 pairs the MTD's g_MaterialWorkflow disagrees with the format. The alternative result is in the CSV column `alt_sum_gt1`.

Findings:
- **diffuse + F0 > 1:** the 11 pairs above. Lava and lights are emissive-looking by design. The thing worth checking there is lava reflectance B: `m14_n_lava_01_s` has B > 0.4 on 75% of its dielectric texels with bright albedo.
- **Hot dielectric** (bright albedo, lin > 0.5, with B > 0.4): 7 pairs. These are the lava maps, `m15_chapel_glass_01`, `m17_00_light_01` and `m15_window_glass_02`.
- **Dim metal:** 206 pairs (listed above).
  - For metal, base colour = F0. Real metals are 0.5–0.98 linear (sRGB ≈ 0.73–0.99); these sit at sRGB 0.07–0.3.
  - Partial G (rust at G ≈ 0.55) also halves diffuse.
  - The 16 metal pairs that pass are not good metals either (sRGB 0.30–0.40).
- **Albedo range** (raw texture, 30–240 sRGB):
  - Under 30 on more than 25% of texels: 218 pairs, mostly PTDE-authored dark foliage and ground (`m12_00_ground_01`, `m12_00_tree_05`, `m15_tree_04`).
  - Over 240 (or over 0.9 linear): 56 pairs. These are decals, flowers, lava, reliefs, and `m18_AO`, a white AO map in a diffuse slot.
- **Baked lighting in the PTDE albedos.** These are heuristics.
  - The spec AO channel is 1 everywhere, so there is no double AO from the spec map. The albedos' own baked shading does stack with SSAO (t8) and the probes, but that cannot be measured from textures.
  - Roughness tracks albedo luminance: median r = 0.83, 2,265 pairs above 0.5. QLOC/RC4 derived R from the albedo, so bright, possibly baked-highlight areas are also the glossiest. That stacks mildly.
  - A desaturated bright tail is flagged per row in the CSV. Confirm by eye on the contact sheet.

## 4. Recommendations (none applied)

| fix | scope | data | verdict |
|---|---|---|---|
| Global albedo darkening | all | pooled 1.00, saturation −0.01 | **No.** The DSR/PTDE gap is lighting: bloom, linear light sums, probes/hemisphere, fog, exposure. |
| Undo the `_Spec` swap's 0.5 → 0.6 | 727 swapped materials | equal to PTDE on the 376 with a PTDE match | **No:** it matches PTDE. The possible exceptions are the 142 PTDE-verified materials that came out higher, chiefly the 40 Burg `A10_Wet[L]_Alp` → 0.6 (2.44x). If those need fixing, do it with an MtdPatch MTD at PTDE's value, not with texture edits. |
| Per-texture albedo rescale to PTDE's mean | 223 textures over 1.25x with the same picture (corr > 0.8) | e.g. `m10_wall_stone` (×0.73 gamma at the stored-mip ratio, ×0.78 at mip 0), `m10_01_cliff_01`, `m10_rust`, `m10_window_shutter` | **Optional; A/B first.** These are RC4's artistic choice, but they are the most direct texture-side cause of a brighter Firelink. The staged scale is `(PTDE lin / DSR lin)^(1/2.2)` from the stored ≤ 256 px mip. |
| Demetal dark "metal" | 101 packed spec maps (988 slots) | metal F0 < 0.2 from a dark PTDE albedo | **Yes** for rust, wood, cloth, rope and stone: G → 0, B → 0.2 (f0 0.04). For true metals (`m15_gold`, `m12_00_swords`, grilles, smith tools) the alternative is a brighter base colour (sRGB ≈ 0.6–0.8), which is art work. Decide demetal before any rescale of the same albedo. |
| Reflectance clamp | 5 spec maps (lava, stained glass) | B > 0.4 with lin albedo > 0.5 | Optional. B → 0.2 keeps lava from mirroring. |
| `m12_00_wood_01/02` grey m11 variants | m11 block | 5x brighter, near-grey | Check RC4 intent. Not staged. |
| Everything else | — | energy far below 1; dark ground is PTDE authoring | Leave it. |

**Staging:** `albedo_audit/stage_fixes.py`.
- Dry run by default. It currently lists 331 actions: 223 rescale, 103 demetal (101 names; a name present in two archives is counted twice) and 5 refclamp.
- swapgain is produced only with `--swapgain`, and is not recommended.
- `--run` writes full-resolution PNGs plus `plan.json` only under `albedo_audit/staging/`, and asserts every output path is inside it.
- `--dds` also encodes with nvcompress.
- Repacking into tpfbdt is a separate step.
- It has not been run for real.

**Not covered:** obj, chr and parts albedos (this audit is map only). Also not verified: what the engine uploads to cb0[9], and PTDE's sampler sRGB state.

## Generated tables

<!-- generated by albedo_audit/albedo_audit.py report -->
### Port check (unique albedo textures, live DSR vs PTDE at a matched mip <= 256 px)

| class | textures |
|---|---|
| adjusted | 760 |
| redetailed | 228 |
| different | 160 |
| no ptde texture | 49 |
| resized | 44 |
| identical | 27 |
| re-encoded | 17 |
| no live texture | 13 |
| resized-identical | 1 |

Albedo DDS formats (live): BC7 1011, DXT1 275,  13

| set | n | lin ratio median (p10-p90) | pooled lin ratio | sRGB mean diff | saturation diff | MAE median |
|---|---|---|---|---|---|---|
| all | 1237 | 0.987 (0.853-1.607) | 1.003 | +0.0110 | -0.0116 | 0.0304 |
| rc4 | 1030 | 0.986 (0.852-1.678) | 1.004 | +0.0116 | -0.0099 | 0.0322 |
| vanilla | 207 | 0.994 (0.854-1.186) | 0.998 | +0.0081 | -0.0196 | 0.0228 |
| block m10 | 431 | 0.989 (0.886-1.631) | 1.025 | +0.0101 | -0.0118 | 0.0266 |
| block m11 | 58 | 0.984 (0.873-1.651) | 1.045 | +0.0218 | -0.0454 | 0.0367 |
| block m12 | 136 | 0.965 (0.891-1.074) | 0.962 | -0.0004 | -0.0087 | 0.0240 |
| block m13 | 143 | 0.996 (0.894-1.570) | 1.103 | +0.0218 | -0.0114 | 0.0331 |
| block m14 | 23 | 0.953 (0.878-1.123) | 0.918 | +0.0006 | -0.0111 | 0.0350 |
| block m15 | 244 | 0.994 (0.817-1.756) | 0.965 | +0.0071 | -0.0031 | 0.0395 |
| block m16 | 28 | 1.001 (0.925-1.618) | 1.073 | +0.0201 | -0.0076 | 0.0246 |
| block m17 | 59 | 0.985 (0.847-1.070) | 0.935 | -0.0036 | -0.0085 | 0.0275 |
| block m18 | 115 | 0.990 (0.730-1.911) | 1.047 | +0.0246 | -0.0177 | 0.0426 |

Not ports (decoded image differs from PTDE beyond re-encode noise):

| texture | area | class | DSR | PTDE | MAE | corr | lin ratio | sat diff | RC4 |
|---|---|---|---|---|---|---|---|---|---|
| m19_insect_11 | m18_01_00_00 | different | tpf38 DX10 BC7 32x2048 | tpf1 DXT1 32x2048 | 0.766 | -0.085 | None | +0.121 |  |
| m13_N_mist | m13_00_00_00 | different | tpf38 DX10 BC7 256x256 | tpf1 DXT1 256x256 | 0.531 | -0.014 | None | +0.000 |  |
| m12_00_wood_01 | m11_00_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 512x512 | 0.418 | 0.898 | 5.125 | -0.902 | RC4 |
| m12_00_wood_02 | m11_00_00_00 | different | tpf1 DXT1 512x2048 | tpf0 DXT1 128x512 | 0.405 | 0.928 | 4.94 | -0.782 | RC4 |
| m14_mist | m14_00_00_00 | different | tpf1 DXT1 256x256 | tpf0 DXT1 256x256 | 0.385 | None | 0.043 | -0.011 |  |
| m15_stair_02 | m10_01_00_00 | different | tpf38 DX10 BC7 2048x2048 | tpf0 DXT1 32x32 | 0.264 | None | 0.23 | +0.251 | RC4 |
| m10_smith_tools_04 | m10_01_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 512x512 | 0.246 | 0.925 | 5.187 | -0.017 | RC4 |
| m15_obj_statue_queen_01 | m15_01_00_00 | different | tpf38 DX10 BC7 256x256 | tpf1 DXT1 128x128 | 0.245 | 0.601 | 0.459 | +0.021 | RC4 |
| m10_bg_cloud | m10_00_00_00 | different | tpf38 DX10 BC7 256x256 | tpf5 DXT5 256x256 | 0.235 | 0.995 | 0.394 | -0.009 |  |
| m10_smith_tools_05 | m10_01_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 512x512 | 0.234 | 0.809 | 3.375 | -0.047 | RC4 |
| m15_obj_statue_queen_02 | m15_01_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 512x512 | 0.223 | 0.955 | 0.497 | +0.026 | RC4 |
| m15_queen_floor_05 | m15_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 256x256 | 0.210 | 0.979 | 3.505 | +0.004 | RC4 |
| m19_snow_11 | m18_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 16x16 | 0.203 | None | 0.518 | +0.003 | RC4 |
| m10_relief_pole | m10_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 256x256 | 0.189 | 0.992 | 3.131 | -0.007 | RC4 |
| m19_chain_10 | m18_01_00_00 | different | tpf38 DX10 BC7 128x1024 | tpf1 DXT1 64x512 | 0.185 | 0.937 | 6.768 | -0.002 | RC4 |
| o4460_c5230_leg | m14_00_00_00 | different | tpf1 DXT1 1024x1024 | tpf0 DXT1 1024x1024 | 0.184 | 0.937 | 4.496 | -0.146 |  |
| m10_pillar_sewer | m10_00_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 256x256 | 0.179 | 0.958 | 3.478 | -0.005 | RC4 |
| m15_obj_statue_queen_03 | m15_01_00_00 | different | tpf38 DX10 BC7 256x256 | tpf1 DXT1 128x128 | 0.167 | 0.898 | 0.605 | +0.047 | RC4 |
| o4460_c5230_body | m14_01_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 2048x2048 | 0.163 | 0.941 | 4.869 | -0.094 |  |
| m14_N_ground_05 | m13_01_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 512x512 | 0.159 | 0.002 | 0.658 | -0.048 | RC4 |
| m10_grass_03 | m18_00_00_00 | different | tpf38 DX10 BC7 512x512 | tpf5 DXT5 512x512 | 0.157 | 0.812 | 3.759 | -0.000 | RC4 |
| m15_engine_01 | m10_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 256x256 | 0.156 | 0.976 | 3.152 | -0.003 | RC4 |
| m10_00_dust_02 | m10_00_00_00 | different | tpf38 DX10 BC7 2048x2048 | tpf5 DXT5 1024x1024 | 0.155 | 0.948 | 0.256 | +0.060 | RC4 |
| m14_B_wall_10 | m13_01_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 512x512 | 0.155 | 0.105 | 0.591 | -0.136 | RC4 |
| m17_chapel_floor_02 | m15_01_00_00 | different | tpf38 DX10 BC7 2048x2048 | tpf0 DXT1 512x512 | 0.153 | 0.941 | 0.546 | -0.009 | RC4 |
| m15_furniture_chandelier | m15_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf0 DXT1 256x256 | 0.151 | 0.829 | 2.466 | +0.302 | RC4 |
| m14_N_wall_14 | m18_00_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 256x256 | 0.149 | 0.904 | 6.452 | -0.117 | RC4 |
| m11_bush_04_top | m11_00_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf5 DXT5 512x512 | 0.148 | 0.946 | 0.606 | +0.062 | RC4 |
| m15_stair | m10_01_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 256x256 | 0.144 | 0.881 | 2.696 | -0.022 | RC4 |
| m15_obj_chain | m15_00_00_00 | different | tpf38 DX10 BC7 128x1024 | tpf1 DXT1 128x1024 | 0.144 | 0.883 | 4.376 | -0.180 |  |
| m14_string | m10_01_00_00 | different | tpf38 DX10 BC7 512x512 | tpf1 DXT1 512x512 | 0.142 | 0.943 | 0.709 | +0.044 |  |
| m12_00_leaf_03 | m12_00_00_00 | different | tpf38 DX10 BC7 512x512 | tpf5 DXT5 512x512 | 0.137 | 0.982 | 0.309 | +0.013 | RC4 |
| m10_obj_bone | m10_00_00_00 | different | tpf38 DX10 BC7 256x256 | tpf0 DXT1 128x128 | 0.135 | 0.951 | 2.151 | +0.000 | RC4 |
| m10_smith_tools_03 | m13_00_00_00 | different | tpf38 DX10 BC7 2048x1024 | tpf0 DXT1 1024x512 | 0.135 | 0.987 | 2.264 | -0.001 | RC4 |
| m10_window_grille_a | m10_00_00_00 | different | tpf38 DX10 BC7 128x256 | tpf5 DXT5 128x256 | 0.131 | 1.0 | 2.838 | +0.001 | RC4 |
| m15_dead_leaf | m10_01_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.131 | 0.955 | 2.022 | -0.027 | RC4 |
| m15_cliff_01 | m18_00_00_00 | different | tpf38 DX10 BC7 2048x2048 | tpf0 DXT1 512x512 | 0.128 | 0.957 | 3.063 | -0.133 | RC4 |
| m14_N_floor_18 | m18_00_00_00 | different | tpf38 DX10 BC7 1024x1024 | tpf0 DXT1 256x256 | 0.127 | 0.959 | 2.473 | -0.070 | RC4 |
| m17_stair_2_01 | m17_00_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 512x512 | 0.124 | 0.978 | 0.653 | -0.013 | RC4 |
| m17_wall_relief_03 | m15_01_00_00 | different | tpf1 DXT1 2048x2048 | tpf0 DXT1 1024x1024 | 0.124 | 0.946 | 0.535 | +0.072 | RC4 |

### MTD diffuse multiplier (g_DiffuseMapColor x Power), live DSR vs the reference MTD

DifMul same 24904, gain down: same MTD name, value changed 41, reference MTD: PTDE and DSR-vanilla values differ 96, DifMul differs 645, gain up: RC4 FLVER 203, gain down: RC4 FLVER 33, gain up: mod _Spec swap 309, gain up: same MTD name, value changed 35, gain down: QLOC (DSR FLVER MTD != PTDE) 5, gain up: QLOC (DSR FLVER MTD != PTDE) 3, linear diffuse gain vs reference: mean 1.033, >1.05 on 550, <0.95 on 79 materials 25549

Materials with |linear gain - 1| > 5%% per area: m10_00_00_00 down 9, m10_00_00_00 up 54, m10_01_00_00 down 7, m10_01_00_00 up 119, m10_02_00_00 down 3, m10_02_00_00 up 47, m11_00_00_00 down 1, m12_00_00_00 down 2, m12_00_00_00 up 224, m12_00_00_01 down 1, m12_00_00_01 up 25, m12_01_00_00 down 6, m12_01_00_00 up 7, m13_00_00_00 down 1, m13_01_00_00 down 2, m13_01_00_00 up 2, m13_02_00_00 down 2, m14_00_00_00 up 5, m14_01_00_00 down 2, m14_01_00_00 up 1, m15_00_00_00 down 6, m15_00_00_00 up 11, m15_01_00_00 down 4, m15_01_00_00 up 24, m16_00_00_00 down 1, m16_00_00_00 up 1, m17_00_00_00 down 26, m17_00_00_00 up 18, m18_00_00_00 down 1, m18_00_00_00 up 3, m18_01_00_00 down 5, m18_01_00_00 up 9

| live MTD | reference MTD | ref from | live DifMul | ref DifMul | linear gain | materials |
|---|---|---|---|---|---|---|
| M[DB]_Alp.mtd | A10_Wet[DSB]_Alp_Spec.mtd | swap old | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 250 |
| M[DBH].mtd | A12_Ground[DSB][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 59 |
| M[DB]_Edge.mtd | P_Wet[DSB]_Edge_Spec.mtd | swap old | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 44 |
| M[DB]_Alp.mtd | A10_Wet[DSB][L]_Alp.mtd | ptde flver | [0.6, 0.6, 0.6] | [0.4, 0.4, 0.4] | 2.44 | 40 |
| A17_Light[D].mtd | A17_Light[D].mtd | ptde flver | [1.0, 1.0, 1.0] | [2.0, 2.0, 2.0] | 0.22 | 22 |
| M[DBH].mtd | A12_Ground[DSB][L].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 20 |
| M[DB]_Alp.mtd | A12_Ground[DSB][L]_Alp.mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 17 |
| P_Metal[DSB].mtd | P_Metal[DSB].mtd | same mtd | [0.51, 0.51, 0.51] | [0.5, 0.5, 0.5] | 1.04 | 14 |
| A10_BG_shaft[Dn]_Add.mtd | A10_BG_shaft[Dn]_Add.mtd | same mtd | [3.0, 2.8823, 2.7059] | [2.0, 1.9216, 1.8039] | 2.44 | 8 |
| C_DullLeather[DSB]_Edge.mtd | C_DullLeather[DSB]_Edge.mtd | same mtd | [0.7, 0.7, 0.7] | [0.5, 0.5, 0.5] | 2.10 | 8 |
| A10_BG_shaft[Dn]_Add.mtd | A10_BG_shaft[Dn]_Add.mtd | ptde flver | [3.0, 2.8823, 2.7059] | [2.0, 1.9216, 1.8039] | 2.44 | 7 |
| M[DBH][M].mtd | A12_Wall+Ground[DSB][M][L].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 7 |
| M_4Stone[DSB].mtd | C_Metal[DSB].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 7 |
| M[DB].mtd | A12_Ground[DSB][L].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 6 |
| A19_BG_shaft[Dn]_Add.mtd | A19_BG_shaft[Dn]_Add.mtd | same mtd | [0.4, 0.3843, 0.3608] | [1.0, 0.9608, 0.902] | 0.13 | 5 |
| M_2Foliage[DSB]_Edge.mtd | A12_Ground[DSB][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 4 |
| A13_fog[D]_Alp.mtd | A13_fog[D]_Alp.mtd | ptde flver | [0.5078, 0.5627, 0.7] | [1.0, 1.0, 1.0] | 0.28 | 4 |
| M[DB].mtd | C_Leather[DSB].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 4 |
| A10_Stone[DSB][L].mtd | M[DB][L].mtd | ptde flver | [0.39, 0.39, 0.39] | [0.6, 0.6, 0.6] | 0.39 | 3 |
| A10_sludge[DSB]_Alp.mtd | A10_Wet[DSB][L]_Alp.mtd | ptde flver | [0.5, 0.5, 0.5] | [0.4, 0.4, 0.4] | 1.63 | 3 |
| P_Metal[DSB].mtd | M_7Metal[DSB][L].mtd | ptde flver | [0.51, 0.51, 0.51] | [0.6, 0.6, 0.6] | 0.70 | 3 |
| M[DBH][M].mtd | A12_Wall+Ground[DSB][M][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 3 |
| M[DB]_Edge.mtd | A12_Ground[DSB][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 3 |
| A12_waterfall[DSB]_Alp.mtd | A12_waterfall[DSB]_Alp.mtd | ptde flver | [1.8235, 1.7647, 2.0588] | [1.5529, 1.8353, 2.4] | 0.98 | 3 |
| M_2Foliage[DSB]_Edge.mtd | A12_Wall+Ground[DSB][M][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 3 |
| A10_lightshaft[Dn]_Add.mtd | A10_lightshaft[Dn]_Add.mtd | ptde flver | [0.2, 0.2, 0.2] | [0.1, 0.1, 0.1] | 4.59 | 3 |
| P_Metal[DSB].mtd | M[DB][L].mtd | ptde flver | [0.51, 0.51, 0.51] | [0.6, 0.6, 0.6] | 0.70 | 3 |
| M[DB].mtd | C_Leather[DSB]_Edge.mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 3 |
| A19_cloud[Dn]_Alp.mtd | A19_cloud[Dn]_Alp.mtd | ptde flver | [0.5, 0.5, 0.5] | [1.8, 1.8, 1.8] | 0.06 | 3 |
| A19_mountains[Dn]_Edge.mtd | A19_mountains[Dn]_Edge.mtd | ptde flver | [1.5, 1.5, 1.5] | [1.0, 1.0, 1.0] | 2.44 | 3 |
| A10_Wet[DSB]_Alp.mtd | A10_Wet[DSB][L]_Alp.mtd | ptde flver | [0.5, 0.5, 0.5] | [0.4, 0.4, 0.4] | 1.63 | 2 |
| M[DBH].mtd | A10_sludge[DSB][L].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 2 |
| A10_Stone[DSB][L].mtd | A10_Stone[DSB][L]_DetB.mtd | ptde flver | [0.39, 0.39, 0.39] | [0.6, 0.6, 0.6] | 0.39 | 2 |
| M_2Foliage[DSB]_Edge.mtd | A12_Ground[DSB][L]_Alp.mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 2 |
| P_Metal[DSB].mtd | M[D][L].mtd | ptde flver | [0.51, 0.51, 0.51] | [0.6, 0.6, 0.6] | 0.70 | 2 |
| M[DBH].mtd | C_Leather[DSB].mtd | ptde flver | [0.6, 0.6, 0.6] | [0.5, 0.5, 0.5] | 1.49 | 2 |
| A15_Stainedglass[DSB]_Alp.mtd | M_9Glass[DSB][L].mtd | vanilla flver | [2.0, 2.0, 2.0] | [0.6, 0.6, 0.6] | 14.14 | 2 |
| A_17_M_4Stone[DSB].mtd | S[NL].mtd | vanilla flver | [0.6, 0.6, 0.6] | [1.0, 1.0, 1.0] | 0.33 | 2 |
| C_Leather[DSB].mtd | C_Leather[DSB].mtd | same mtd | [0.9, 0.9, 0.9] | [0.5, 0.5, 0.5] | 3.64 | 2 |
| M_7Metal[DSB].mtd | A10_Stone[DSB][L].mtd | vanilla flver | [0.6, 0.6, 0.6] | [0.39, 0.39, 0.39] | 2.58 | 1 |

### Energy conservation summary

```
{
 "pairs": 2840,
 "measured": 2810,
 "kinds": {
  "ptde": 104,
  "packed": 2705,
  "HemDir3": 1
 },
 "slots": 28011,
 "viol_pairs": 11,
 "viol_slots": 49,
 "texel_sum_gt1": 0.0006327688329290753,
 "texel_sum_gt09": 0.0007595811520510013,
 "by_kind": {
  "ptde": {
   "pairs": 104,
   "viol_pairs": 5,
   "texel_sum_gt1": 0.006075307247730647,
   "rho": 0.04438952056755257,
   "f0": 0.05484420186909189
  },
  "packed": {
   "pairs": 2705,
   "viol_pairs": 6,
   "texel_sum_gt1": 0.0003381691199434045,
   "rho": 0.03275594146471757,
   "f0": 0.021943436592702936
  },
  "HemDir3": {
   "pairs": 1,
   "viol_pairs": 0,
   "texel_sum_gt1": 1.52587890625e-05,
   "rho": 0.0,
   "f0": 0.0
  }
 },
 "dim_metal_pairs": 206,
 "metal_pairs": 222,
 "hot_diel_pairs": 7,
 "dark_pairs": 218,
 "white_pairs": 56,
 "ao_baked_pairs": 0,
 "gloss_baked_pairs": 2265,
 "wf_disagree": 28,
 "rc4_spec_pairs": 1512,
 "rc4_alb_pairs": 2420
}
```

| block | pairs | slots | diffuse+F0>1 | dim metal | AO baked | any flag |
|---|---|---|---|---|---|---|
| m10 | 589 | 9535 | 1 | 51 | 0 | 106 |
| m11 | 85 | 692 | 0 | 21 | 0 | 38 |
| m12 | 505 | 6331 | 2 | 37 | 0 | 86 |
| m13 | 184 | 1802 | 2 | 12 | 0 | 34 |
| m14 | 249 | 2366 | 2 | 5 | 0 | 15 |
| m15 | 598 | 3698 | 0 | 47 | 0 | 93 |
| m16 | 140 | 867 | 0 | 7 | 0 | 13 |
| m17 | 268 | 1807 | 3 | 21 | 0 | 50 |
| m18 | 192 | 913 | 1 | 5 | 0 | 22 |

### Worst offenders (score = flagged-texel share x log2(1 + slots))

| # | albedo | spec | block | slots | prog/wf | formats (alb / spec) | RC4 alb/spec | eff sRGB | metal % | reasons |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | m17_00_light_01 | m17_00_light_01_s | m17 | 23 | HemEnv/ptde | DXT1 / DX10 BC7 | Y/- | 0.47 | - | diffuse+F0 > 1 on 29% texels; bright albedo + high reflectance on 38% of dielectric texels; albedo < 30 sRGB on 28%; albedo > 240 sRGB on 19% (lin > 0.9 on 28%); desaturated bright tail (p99-p50 0.68): baked highlight? |
| 2 | m14_n_lava_01 | m14_n_lava_01_s | m14 | 8 | HemEnv/packed | DXT1 / DXT1 | Y/Y | 0.83 | 0 | diffuse+F0 > 1 on 55% texels; bright albedo + high reflectance on 75% of dielectric texels; albedo > 240 sRGB on 0% (lin > 0.9 on 17%) |
| 3 | m12_dlc_decal_dark_01 | m12_dlc_decal_dark_01_s | m12 | 30 | HemEnv/packed | DX10 BC7 / DXT1 | Y/Y | 0.07 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.07); albedo < 30 sRGB on 47% |
| 4 | m10_00_torch_01 | m10_00_torch_01_s | m10 | 60 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.10 | 79 | metal 79% of texels, 95% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 57% |
| 5 | m10_rust | m10_rust_s | m10 | 36 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 6 | m18_AO | m18_AO_s | m18 | 4 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.60 | 0 | albedo > 240 sRGB on 100% (lin > 0.9 on 100%) |
| 7 | m10_00_torch_01 | m10_00_torch_01_s | m10 | 29 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.10 | 79 | metal 79% of texels, 95% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 57% |
| 8 | m19_b_metal_00 | m19_b_metal_00_s | m18 | 21 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.11 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.11) |
| 9 | m10_rust | m10_rust_s | m10 | 19 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 10 | m10_rust | m10_rust_s | m15 | 19 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 11 | m10_00_rust | m10_00_rust_s | m10 | 21 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.22 | 100 | metal 100% of texels, 94% of them F0 < 0.2 (albedo sRGB 0.22) |
| 12 | m10_rust | m10_rust_s | m12 | 15 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 13 | m12_00_swords | m12_00_swords_s | m10 | 10 | HemEnv/packed | DXT1 / DXT1 | Y/- | 0.08 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 46% |
| 14 | m12_00_swords | m12_00_swords_s | m12 | 10 | HemEnv/packed | DXT1 / DXT1 | Y/- | 0.08 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 46% |
| 15 | m17_00_rust_01 | m17_00_rust_01_s | m17 | 14 | HemEnv/packed | DXT1 / DXT1 | Y/- | 0.17 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.17) |
| 16 | m15_gold | m15_gold_s | m17 | 13 | HemEnv/packed | DXT1 / DXT1 | -/- | 0.16 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.16) |
| 17 | m10_00_torch_01 | m10_00_torch_01_s | m12 | 16 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.10 | 79 | metal 79% of texels, 95% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 57% |
| 18 | m10_00_torch_01 | m10_00_torch_01_s | m15 | 16 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.10 | 79 | metal 79% of texels, 95% of them F0 < 0.2 (albedo sRGB 0.08); albedo < 30 sRGB on 57% |
| 19 | m14_N_lava_01 | m14_N_lava_01_s | m13 | 3 | HemEnv/packed | DXT1 / DXT1 | Y/Y | 0.83 | 0 | diffuse+F0 > 1 on 51% texels; bright albedo + high reflectance on 13% of dielectric texels; albedo > 240 sRGB on 0% (lin > 0.9 on 17%) |
| 20 | m14_N_lava_03 | m14_N_lava_03_s | m13 | 1 | HemEnv/packed | DXT1 / DXT1 | Y/Y | 1.61 | 0 | diffuse+F0 > 1 on 84% texels; bright albedo + high reflectance on 54% of dielectric texels; albedo > 240 sRGB on 0% (lin > 0.9 on 34%) |
| 21 | m15_gold | m15_gold_s | m15 | 9 | HemEnv/packed | DXT1 / DXT1 | -/- | 0.16 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.16) |
| 22 | m10_window_grille_a | m10_window_grille_a_s | m10 | 15 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.21 | 100 | metal 100% of texels, 82% of them F0 < 0.2 (albedo sRGB 0.21) |
| 23 | m10_rust | m10_rust_s | m12 | 7 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 24 | m19_torch_holder | m19_torch_holder_s | m18 | 13 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.21 | 79 | metal 79% of texels, 96% of them F0 < 0.2 (albedo sRGB 0.21) |
| 25 | m15_gold | m15_gold_s | m15 | 6 | HemEnv/packed | DXT1 / DXT1 | -/- | 0.16 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.16) |
| 26 | m15_fence_01 | m15_fence_01_s | m17 | 6 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 27 | m13_obj_bone_cloth_lg | m13_obj_bone_cloth_lg_s | m13 | 9 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.12 | 74 | metal 74% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.11); albedo < 30 sRGB on 30% |
| 28 | m10_window_grille_a | m10_window_grille_a_s | m12 | 8 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.21 | 100 | metal 100% of texels, 82% of them F0 < 0.2 (albedo sRGB 0.21) |
| 29 | m10_window_grille_a | m10_window_grille_a_s | m15 | 8 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.21 | 100 | metal 100% of texels, 82% of them F0 < 0.2 (albedo sRGB 0.21) |
| 30 | m10_rust | m10_rust_s | m16 | 5 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 31 | m12_sky | m12_sky_s | m12 | 11 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.28 | 100 | metal 100% of texels, 71% of them F0 < 0.2 (albedo sRGB 0.28) |
| 32 | m11_rust | m11_rust_s | m11 | 5 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.22 | 100 | metal 100% of texels, 96% of them F0 < 0.2 (albedo sRGB 0.22) |
| 33 | m12_frower_01 | m12_frower_01_s | m12 | 123 | HemEnv/packed | DX10 BC7 / DXT1 | -/- | 0.35 | 0 | albedo > 240 sRGB on 13% (lin > 0.9 on 23%) |
| 34 | m17_00_light_01 | m17_00_light_01_s | m17 | 17 | HemEnv/ptde | DXT1 / DX10 BC7 | Y/- | 0.28 | - | albedo < 30 sRGB on 28%; albedo > 240 sRGB on 19% (lin > 0.9 on 28%) |
| 35 | m16_door_01 | m16_door_01_s | m16 | 4 | HemEnv/packed | DX10 BC7 / DXT1 | Y/Y | 0.14 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.14) |
| 36 | m12_smith_tools_01 | m12_smith_tools_01_s | m10 | 4 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.11 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.11) |
| 37 | m12_smith_tools_01 | m12_smith_tools_01_s | m12 | 4 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.11 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.11) |
| 38 | m15_obj_rust | m15_obj_rust_s | m15 | 4 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.18 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.18) |
| 39 | m12_dlc_vsmap_lattice | m12_dlc_vsmap_lattice_s | m12 | 4 | HemEnv/packed | DXT1 / DXT1 | -/- | 0.12 | 100 | metal 100% of texels, 100% of them F0 < 0.2 (albedo sRGB 0.12) |
| 40 | m15_queen_curtain_01 | m15_queen_curtain_01_s | m15 | 3 | HemEnv/packed | DX10 BC7 / DXT1 | Y/- | 0.11 | 100 | metal 100% of texels, 96% of them F0 < 0.2 (albedo sRGB 0.11); albedo < 30 sRGB on 56% |
