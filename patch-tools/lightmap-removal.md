# Lightmap removal, white m0002B1 backdrop, sun-shadow reach (2026-11-22)

Tools are in `lightmap_removal/`: `lightmap_swap.py` (audit/build/verify/install/restore/status), `a10_param_fix.py`, `fallback_row_audit.py` and `lit_program_scan.py`. Generated tables: `lightmap_removal/audit.md` and `audit.json`. Nothing here was installed.

## 1. White m0002B1 backdrop: cause

**Cause: the DrawParam conversion gave the backdrop a pure-white, 100 % fog.** The three m0002B1 parts in `m10_01_00_00.msb` (`m0002B1_2380/2510/2520`) are the only parts that use a10 **Fog row 45** and **LightScattering row 45**.

- In DSR, row 45 is QLOC's `B1基本_1`, a clone of Burg row 10: fog 0..100 m, max 33 %, colour (32,67,87).
- `drawparam_compare/convert.py` (`source_map`) found no same-named MSB part pairing for row 45, because m0002B1 is an RC4-added piece with no PTDE counterpart. It therefore fell back to **the PTDE row with the same id**. PTDE a10 Fog 45 is `PolyG-`, a default/debug row: begin 50, end 100 m, `degRotW` 100 (max fog 1.0), colour 255,255,255. The fog conversion keeps it white.
- Result: every pixel of the backdrop farther than 100 m is replaced by fog colour 1.0. The backdrop is flat white with sharp silhouettes, independent of tone curve, bloom or textures.
- Scatter 45 became PTDE's default row too (sun 255×100 %, betaRay 0.1, betaMie 0, blend 100, reflectance 255). That removes the haze, but it is not the white.

Evidence:

- **Runtime.** `dsr_dlaa.log` `[vol] colour` captures in the Burg show FogCol `(1,1,1,1)`. All 62 such capture lines carry the *converted* Burg row 10 `(0.1247,0.2632,0.3392,0.33)` in the same line, never the vanilla one, so they date from the converted install. The captures show it with VS FogParam `(50, 0.02, 0, 1)`, which is begin 50 and 1/(end−begin) = 1/50. The same captures show LsSunColor `(1,1,1,1)`. Of the a10 rows MSB parts reference, only row 45 has these values. The normal Burg row 10 shows as `(0.1247,0.2632,0.3392,0.33)` = lin(99,139,156)·, max 0.33.
- **Caveat:** it is not known which param set the user's "still white" report was seen on. If the backdrop is still white on the vanilla params that are live since 20:42, this diagnosis is wrong.
- **Fog is per drawable.** This also shows that DSR map pieces use their own MSB fog/scatter ids, not only the collision's id. `convert.py` treats Fog and Scatter as screen-wide (weighted by Collision parts), which is why map-piece-only rows fell through to id matching.
- **Shader.** In `FRPG_Phn_DifSpcBmp___Lit{Csd,Sdw,____}_HemEnv` (vanilla and installed), the end of the program does `fog = sat(v2.w)·FogCol.w; g = lerp(g, FogCol.rgb, fog)` in gamma space, then light scattering, then `pow 2.2`. With FogCol = (1,1,1,1) and a fully fogged vertex, the output is white whatever the material.

Hypotheses ruled out:

- **ToneMap/exposure applied inside the [L] programs: refuted.** `gFC_ToneMap`, `gFC_AdaptParam`, `gFC_ToneCorrectParams` and `gFC_InverseToneMapEnable` are all marked `[unused]` in the RDEF of every M[DB][L] HemEnv program, in both the vanilla bundle (`7cae8639`) and the installed one (`4cc02aca`). No `cb0[35]` reads either. M[DB][L] has `g_LightingType` 3, which maps to HemEnv. That mapping is inferred from names and counts (ggx-lighting-findings.md); the HemDir3 programs use generic `DL_FREG` names, so a 0 count there proves nothing. No map MTD with a Lit spx uses LightingType 1 (HemDir3), so the legacy in-shader ToneMap path is not involved for map pieces.
- **Lightmap decode: irrelevant.** The installed bundle was built with `--no-lightmap` (lighting_patch.py, since 2026-11-18). 660 of 672 `Lit` HemEnv programs no longer sample t6 at all (`lit_program_scan.py`), including every program M[DB][L] and M[DB][L]_Alp can pick. The lightmap's format and scale cannot affect the cliff.
- **The m15 wall texture: not the cause.** The `壁_09α` material (M[DB], m15_wall_white_01) is about 15 % of the mesh area (115k m² of 791k m²). The user still saw white after the m15 textures were packed. The cliff mesh (670k m²) uses m10 textures that were always present.

The mesh history, for completeness:

- m0002B1 is an RC4 file (`rc4_backup/_new_files.json`); PTDE has no such piece.
- `map/m10_02_00_00/m0002b1a10.flver.dcx` (2025-04-25) is RC4's original. No MSB places it, so it is unused. It has 62k/6.7k/8.5k vertices, a UV pair (lightmap UV), cull on, and mesh 2 is `M[D][L]` with `m10_01_wall_23`.
- The live m10_01 copy (the user's 2026-02-07 edit) is decimated to 14k/73/5.2k vertices, has **one UV set only (type 0x15, no lightmap UV)** and cull off. Mesh 2 is now `M[DB]` with `m15_wall_white_01`.
- The `[L]` meshes therefore had no lightmap UV since February. That is harmless only because the patched programs ignore t6. The swap below moves them to `M[DB]`, which is the correct MTD for that vertex layout.

### Smallest fix to test

At 20:42 the lead put the vanilla DrawParams back (live a10 = `bac8c4c8` = drawparam_backup). The converted set is saved in `drawparam_current_2026-11-22/` (`002f8abf`). With vanilla params live, the backdrop should not be white. That is the A/B for this diagnosis.

If the converted set goes back in, use this a10 bundle instead of `002f8abf`:

- `lightmap_removal/staging_params/fog45/param/DrawParam/a10_DrawParam.parambnd.dcx`, md5 `e07a260c…` (base `002f8abf`, 17 fields).
  - **FogBank 45:** fogBeginZ 50→0, degRotW 100→33, col 255,255,255→99,139,156 (colA 100, fogEndZ 100). These equal the converted row 10.
  - **LightScatteringBank 45:** back to vanilla 45, which equals row 10: sunRot 58/−19, distanceMul 230, sun 245,245,255 ×75, HGg 0.66, betaRay 7, betaMie 0.7, blend 65, reflectance 195,210,255,100.

### The same converter bug elsewhere

`fallback_row_audit.py` → `lightmap_removal/fallback_rows.json` lists every MSB-referenced, unpaired (same-id fallback) row that the conversion changed. There are 12.

- **Name mismatch, probably wrong like row 45:**
  - a10 Fog 22: DSR `B2基本(拠点)_1` ← PTDE `B2中景(拠点)`.
  - a14 Fog 20: DSR `B0影街_1` ← PTDE `B0天球`, the sky row. Fog end 430→100 m.
- **Same name, plausible:** the other 10, including a10 Fog/Scatter 12, 22, 23, a11 Fog 3, a14 Fog/Scatter 9 and 20.

Fix for `convert.py`: in `source_map`, when a row has no pairing, do not fall back to the same id if the PTDE row name differs from the DSR name, or if the PTDE row is unreferenced in PTDE MSBs (`used_rows.json['ptde']`). Keep the DSR row, or source the row that QLOC cloned (same name minus `_1`). Also weight Fog/Scatter by all parts, not only Collision parts, because map pieces carry their own ids. The converter was not re-run.

## 2. Lightmap inventory

**Already true before this work:** with the installed bundle (`--no-lightmap`), lightmaps are already off for nearly every lightmapped map material.

- In HemEnv `Lit` programs, the lightmap sample is the constant 1, its multiplier is removed, and point lights are no longer masked by `lightmap.a × sun shadow`.
- The vanilla lightmap only fed `min(lightmap, realtime shadow)`, so this is exactly the "baked shadows" term.
- The only `Lit` HemEnv programs still sampling it are the 12 `{Phn,Gst}_DifSpc______Lit…HemEnvAlp/LerpAlp`, used by `[L]_Alp` materials **without** a normal map. Only 2 map materials fit that.
- HemDir3 and `_Non` Lit programs (192 + 48) still sample it, but no map MTD selects them.
- **`FRPG_Snow_Lit*` (9 programs) still sample the lightmap.** These are used by A11_Snow[L] (8 materials, swapped to A11_Snow), A19_Snow[L] and A10_slime[D][L]. A10_slime[D][L] is flagged: it has no `A10_slime[D]` counterpart, so its lightmap stays live.
- So the MTD swap mainly gives:
  - independence from the `--no-lightmap` shader hack;
  - the non-Lit MTD parameters;
  - the 2 unpatched Alp cases.

Scan scope: `lightmap_swap.py audit` read 3,149 live map FLVERs. The key is the MTD's spx containing `Lit`, not `[L]` in the name.

- **13,135 Lit materials** in 1,415 FLVERs. 13,086 are swapped and 49 are flagged.
- Swaps per block: m10 4,714 · m11 64 · m12 3,778 · m13 809 · m14 368 · m15 2,102 · m16 268 · m17 818 · m18 161 · m99 4.

Main pairs. All target MTDs exist in `Mtd.mtdbnd.dcx`, the spx is the same family minus `Lit`, and the slots are the same minus `g_Lightmap`. The full table is in audit.md.

| old → new | materials |
|---|---|
| M[DB][L] → M[DB] | 2,817 |
| M[D][L] → M[D] | 2,229 |
| M[DBH][L] → **M[DBH]** (H kept for POM) | 1,365 |
| M[D][L]_Edge → M[D]_Edge | 1,140 |
| A12_Ground[DSB][L] → A12_Ground[DSB] | 559 |
| M[D][L]_Alp → M[D]_Alp | 531 |
| M_2Foliage[DSB][L]_Edge → M_2Foliage[DSB]_Edge (Foliage spx) | 516 |
| M[DB][L]_Alp → M[DB]_Alp | 491 |
| M[DB][ML] → M[DB][M] | 439 |
| M_4Stone / M_1Wood / M_9Glass / A12_Wall / M_7Metal / A10_Stone …[L]/[ML] → same without L | ~2,000 |
| M[DH][ML] → M[DBH][M] (no M[DH][M] exists; same length string) | 44 |
| A11_Snow[L] → A11_Snow (Snow spx) | 8 |

Parameter changes that come with the swap:

- **`g_ShadowPowMul` 1.0 → 0.8** on almost all M[*] pairs. Dynamic sun shadows on those surfaces are expected to get lighter; the MTD-to-constant mapping is untraced, so the magnitude is unverified.
- A10_Stone: DiffuseMapColorPower 0.39 → 0.5.
- M_3Ivy: SpecularPower 2 → 1.
- A11_Snow: SnowRoughness 0.25 → 0.22.
- M[D]: no DetailBump params (they were 0 anyway).
- A12_* and A17_*: identical.

Flagged and left alone (49). Their lightmap is already bypassed in the shader:

- Missing suffix counterparts: `A_17_M_4Stone[DSB]_Alp` (14), `M_1Wood[DS]_Alp` (6), `A_19_M[DB][M]` (4), `M[DBH]_Alp` (3), `M[DB]_DetB`/`M[D]_DetB` (6), `A12_Wet Ground[DSB]`, `A_17_*_Alp_a`, `A17_RustyMetal2[DSB]_DetB`, `A10_slime[D]` / `_Edge`, `M_7Metal[DS]_Alp`, `A_19_M_4Stone[DSB][M]`.
- `A19_insect[DSB]_edge`: Lit spx but no `[L]` in the name.

Safety checks:

- **Slots.** M[DBH][L] → M[DBH] adds an unused `g_DetailBumpmap` slot (BumpPower 0). Precedent: 300 live M[DBH] materials already carry exactly the M[DBH][L] texture list (Dif/Spc/Bmp/Lightmap/Height), and POM is confirmed working on them.
- **Leftover `g_Lightmap` entries.** These stay in the FLVER texture list. Precedent: 1,500+ live M[DBH] materials alone already carry one, and it is ignored.
- **Vertex layout.**
  - 12,262 Lit material×layout uses have a UV pair (0x16); the non-Lit VS simply ignores the second UV, and many live non-Lit materials already do this.
  - 1,161 have one UV (0x15). These are mostly the `[ML]` blend pieces' second buffers, plus m0002B1. They are fine with either MTD.
  - The vertex buffers were not touched.
- **Our shader passes.** Coverage is identical for Lit HemEnv programs and their non-Lit twins (672 pairs): PCSS 240/240, RC composite 504, SSSR gbuffer 672, SSSR composite 432, roughness/spc-gate 432, player AO 288, point shadow 288, POM 9. The only difference is the sun lobe (2 Lit-only, 2 twin-only), all Alp variants. The swap therefore does not drop any of our effects.

**Side finding (not fixed): cross-block textures.**

- In MSB-placed FLVERs there are 8,773 bound slots with 1,585 distinct (block, texture) names that are not in their block's archives. With an exact MSB model match that is 224 files.
- Most of the textures exist in another block, for example m10_00 `m0071b1a10` using m19 textures that live only in m18 archives. 36 names exist nowhere.
- This is common in RC4 pieces. Since the m15 wall did not fix the white, the engine may resolve some of these from resident textures. It is unproven either way.
- The list is in `lightmap_removal/audit.md` (last section) and `audit.json` `missing_textures`.

## 3. Staged FLVER swap

- **Location:** `lightmap_removal/staging/map/<area>/<file>`, 1,415 files, 442 MB, mirroring game paths.
- **Manifest:** `staging/manifest.json` holds the live md5, staged md5, sizes and per-material swaps for each file.
- **Build source:** the current live files, md5-checked against the audit (map _Spec sweep, m10 leak fix, POM, wallwhite and the user's edits are all included).
- **Method:** in-place MTD string overwrite, zero-filled, same size; DCX re-deflated (DFLT zlib 9) with the original header.
- **Verify:** `verify` passed: 1,415/1,415. Decompressed bytes differ only inside the swapped MTD strings, the texture lists are unchanged, and no Lit-spx material is left except the 49 flagged.
- **Quick test file:** `map/m10_01_00_00/m0002b1a10.flver.dcx` `e80c6aba` → `6c00942b`. Material #196: M[DB][L] → M[DB], M[DB][L]_Alp → M[DB]_Alp. It does **not** fix the white; that is the fog row.

**Backups exist now:** `lightmap_removal/backup/map/...` holds 1,415 files (440 MB) with the restore list in `backup/manifest.json`, made by the `backup` stage. Some live DCX files do not re-deflate byte-identically, so restore from these copies, not by rebuilding.

Install, restore and status (lead only, game closed). `install` refuses if a live file changed since the build; rebuild with `audit`, `build`, `verify`.

```
py -3 lightmap_swap.py install [--only m0002b1a10]   # backs live files up to lightmap_removal/backup/map/... first
py -3 lightmap_swap.py restore [--only ...]          # copies backup/ back (refuses on files changed by others)
py -3 lightmap_swap.py status
```

Other agents (albedo_audit) stage m10 *texture* archives, not FLVERs, so there is no overlap. The release zip needs a rebuild after the install.

## 4. Sun-shadow reach

What limits it today:

- **ShadowBank row 10 (Burg).** All Burg collisions and m0002B1 use it. Its values are RC4's, ported back: `endDist 200`, `fadeBeginDist 99999`, `fadeDist -1` (no fade), `gradFactor 1.0`, `shadowVolumeDepth 1000`. The conversion did not touch the cascade distances, as planned, and the vanilla and converted sets agree here.
- **What it means:** 4 LiSPSM-like cascades cover 0–200 m of view depth.
- **Past 200 m** the PS still picks cascade 3, and its coordinates are clamped to that cascade's atlas rectangle (`ShadowMapClamp`), so distant receivers read edge texels. With fade disabled, the result is lit or edge-smeared, never real shadow (inferred from the asm; `ShadowMapParam` was not captured).
- **m0002B1 geometry:** it spans about 0–1,100 m from Burg camera positions, with bbox x 70..1109 and z −467..756.
- **m0002B1 parts have `cast_shadow = 0`** (recv 1). Even with longer cascades the cliff will not self-shadow; it only receives from other casters. Self-shadowing needs the MSB flag on the three parts (`msb1` `_flags` + 11). That flag was not staged: it is an MSB edit, and a two-sided (cull 0) 1 km cliff as a caster may shadow the Burg itself.
- **The DLL does not set distances.** `[Shadow] Scale=2` doubles the atlas (2048² → 4096², 2048² per cascade). PCSS and `SunTwoSidedCascades=3` (back faces, near two cascades only) only change how existing cascades are filtered or filled. `SunTwoSidedMaxDistance` (default 500) is the back-face cut. None of these limits reach.

Staged param variants. Each is one a10 file; pick exactly one. The `sh*` variants change two things: the reach **and** they turn the far fade on (99999/−1 → enabled). The fade convention (begin + fade = end) is inferred from other rows; the CPU mapping was not traced.

| variant (`lightmap_removal/staging_params/…`) | base | change | md5 |
|---|---|---|---|
| `fog45/` | converted 002f8abf | white-backdrop fix only | e07a260c |
| `fog45_sh600/` | converted | + Shadow 10 endDist 600, fade 540..600 | 3c0212ff |
| `fog45_sh1000/` | converted | + Shadow 10 endDist 1000, fade 900..1000 (covers m0002B1) | 5a6b65ba |
| `vanilla_sh600/` | vanilla bac8c4c8 (live now) | Shadow 10 endDist 600, fade 540..600 | 31e5ba0a |
| `vanilla_sh1000/` | vanilla | Shadow 10 endDist 1000, fade 900..1000 | e2ea16d5 |

Install: copy the one file over `param/DrawParam/a10_DrawParam.parambnd.dcx`. Restore: `drawparam_backup_2026-11-22/` (vanilla) or `drawparam_current_2026-11-22/` (converted).

Cost and risks:

- **Near-shadow detail.** The same 4 cascades are stretched 3× or 5×. If the split is logarithmic (gradFactor 1.0, CPU formula unknown), each cascade grows by about (end ratio)^¼: ×1.32 at 600 m and ×1.5 at 1000 m. Near shadows get about 25–35 % coarser.
- **GPU time.** The far cascades take more caster draws (no occlusion culling; frustum + draw groups only). The sun atlas already costs 5.6–6.8 ms of about 15 ms in the heavy Burg view (profiler 2026-11-22), and the RC voxel replay works from these same caster draws (stride 32). Expect about +1–3 ms at 1000 m, which is likely below 60 fps at the 90 % GPU spot on the 4060 Ti. 600 m is the safer first test.
- **DLL ideas** (not built; another agent owns the DLL):
  - (a) Refresh cascade 3 every N frames and cache it, like the pcube static cache.
  - (b) An ini key to make only cascade 3 longer by rewriting its matrix. This needs the LiSPSM Jacobian (see pcss-sun-shadows notes); hard.
  - (c) A distant-shadow fallback in the shader beyond endDist (for example a screen-space or heightfield term).

**Will distant meshes look flat without the lightmap?** Largely the same as now: the lightmap has been off in the shader since 2026-11-18.

- HemEnv lighting has no analytic sun diffuse. Sun and sky come from the env probe diffuse (normal-dependent) × shadow term, plus our GGX sun-spec lobe.
- RC GI covers the voxel clipmap only: 4 levels × 128³ from 0.25 m, so about ±128 m. Beyond that, `BackgroundFill=1` falls back to vanilla ambient.
- Our AO is screen-space with a small radius and gives little at 300 m+.
- So beyond 200 m (or the new endDist), the backdrop gets only probe lighting with normal-map relief. Shadows reach it only from casters inside the cascades, and never from itself while `cast_shadow` is 0.

## 5. In-game test plan

1. **White backdrop.**
   - With vanilla params live (now): in the Burg, look toward Anor Londo. m0002B1 must show cliff texture with bluish distance fog.
   - Then install the converted set with `fog45/`: it should look the same, with the PTDE-converted fog tint.
   - Log check: no FogCol `(1,1,1,1)` / FogParam `(50,0.02,0,1)` in `[vol] colour`.
2. **Snow:** Painted World (m11) snow floors, after the full swap.
3. **FLVER swap, quick test:** `install --only m0002b1a10`. No visible change is expected except slightly lighter dynamic shadows (ShadowPowMul 0.8).
4. **Full swap.** Look for:
   - shadow-density change from ShadowPowMul 0.8;
   - any material turning black, magenta or invisible, which would mean a missing MTD (none is expected; all targets exist);
   - POM still working on former M[DBH][L] walls (m10/m12/m15/m16).
   - Burg toward Anor Londo, Firelink (m10_02: valley pieces, blends `[ML]` → `[M]`), and one interior: Depths (m10_00) or Sen's (m14), where the `_Alp` foliage and glass were Lit.
   - Toggle PCSS Debug=1 once to confirm coverage on swapped pieces.
5. **Shadow reach.**
   - `*_sh600` first: watch near-shadow sharpness at the Burg bonfire, distant roof shadows, and fps at the 44-fps view (`dsr_prof.ini` Enabled=1 for the sun atlas ms).
   - Then `*_sh1000` if the cost is acceptable.
   - Firelink uses Shadow row 20 (endDist 125) and is unchanged.

## 6. Converter fix and rebuilt sets (2026-11-22, later)

**Rule change in `drawparam_compare/convert.py`.** A DSR row that DSR MSB parts reference but no same-named PTDE part pairs with now never takes PTDE's same-id row.

- **Clone case:** if its vanilla values equal those of paired DSR rows that agree on one PTDE source, it is converted from that source. Only a10 Fog 45 and Scatter 45 hit this; both are clones of row 10, which maps to PTDE 10.
- **Otherwise** it keeps its DSR vanilla values. This covers the other 10 of the 12 fallback rows, including a10 Fog 22 and a14 Fog 20.
- **Unreferenced rows are unchanged:** rows no DSR MSB part references keep the same-id mapping, because events select the same id in both games.
- **Old behaviour:** pass `--same-id-fallback`.
- **Decision log:** `out/proposed_values_fixed_fallback.csv`.
- **Pre-fix copy:** `convert.py.pre_fallbackfix`. With the old code, the pipeline reproduces `drawparam_current_2026-11-22` byte for byte.
- **Known gap:** "kept vanilla" fog rows (a10 12/22/23, a11 3, a14 9/20) do not get the fog-gamma compensation, so they stay as dark as vanilla DSR.

**Rebuilt from vanilla `drawparam_backup_2026-11-22`.**

```
convert.py --base ../drawparam_backup_2026-11-22 --groups tonemap,fog,scatter,tonecorrect --out _fixed_step1 --csv proposed_values_fixed.csv
convert.py --base _fixed_step1/param/DrawParam --groups bloom_ptde --out staging_fixed --csv proposed_values_fixed_bloom.csv
convert.py --base staging_fixed/param/DrawParam --groups dof --out staging_fixed_dof --csv proposed_values_fixed_dof.csv
```

**`staging_fixed` vs `drawparam_current`** (`lightmap_removal/param_set_diff.py`): only the 12 fallback rows differ.

- a10 Fog 12/22/23/45 and Scatter 22/23/45;
- a11 Fog 3;
- a14 Fog 9/20 and Scatter 9/20.

**a10 row 45 after the fix:**

- Fog: 0 / 100 / 33, colour 99,139,156, colA 100. These equal the converted row 10.
- Scatter: equals row 10 (vanilla).

**`staging_fixed_dof` vs `staging_fixed`:** the 38 DofBank field changes are identical to `staging_dof` vs `staging_bloom`.

**Shadow-reach variants** (`lightmap_removal/staging_params/fog45_sh*`) are still built on the old 002f8abf set. They need a rebuild on `staging_fixed` before use: only ShadowBank 10 changes, and the fog45 part is then redundant.
