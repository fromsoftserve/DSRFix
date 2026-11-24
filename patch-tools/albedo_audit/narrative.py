"""Hand-written findings for ../albedo-audit.md; albedo_audit.py report appends the generated tables."""
TEXT = r'''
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
'''
