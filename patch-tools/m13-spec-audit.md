# Tomb of the Giants spec audit (m13), 2026-11-22

Read-only on the game.
- Work folder: `dsrr shader mod/m13_spec_audit/`.
- Scripts: `area_scan.py` (index, decode, metrics), `glint.py`, `mat_area.py`, `tables.py`, `dump_mats.py`, `dump_mtd.py`, `shader_dis.py`, `stage_fix.py` (staged fix).
- Data: `area_scan.json`, `mat_area.json`.
- Previews: `previews/<map>__live.png` and `__vanilla.png` (RGB | R | G | B | A); staged maps in `staging*/previews/`.

Nothing in the game root was written. "Vanilla" means `dsrr shader mod/rc4_backup` (pre-RC4 Steam files, loose TPFs included); "live" means what the game loads now (RC4 plus our edits).

## Summary

**Cause, most likely.** No single switch explains it. The RC4 spec maps give the main cave wall more small glossy spots and about 3x the reflectance, on half the albedo. The mod's lighting then pushes those spots past white. The highlight gains from the player light and `ExposureEV` multiply about 6x. SSSR adds a mirror term on every glossy texel at gain 2. The `--sun-spec` lobe may add to it.

**The MTD swap is not a factor.**
- It touched one material, and it is a shading no-op: `M_9Glass[DSB]` and `M[DB]` run the same pixel programs, and the two params that differ are unused.
- The texture format/workflow pairing is correct for all 17 spec maps of the model.

Per surface of `m2000B1A13` (LOD0 area 60,858 m2):

- **Cave wall `m13_N_wall_70_s`, materials 17 and 18, 82% of the area.** Material 17 alone is 72%; it is the one whose MTD was changed. RC4 replaced the map with a 2048 px one. At full resolution (the mip seen close to the camera, where the player light is), against vanilla:
  - roughness p5 0.32 vs 0.46;
  - glint texels (R < 0.25 and f0 >= 0.02) 1.46% vs 0.11%, 13x;
  - texels that get SSSR rays (R^2 < 0.2) 24.7% vs 4.1%;
  - mean f0 0.0074 vs 0.0023, 3x;
  - linear albedo of `m13_N_wall_70` 0.014 vs 0.027, halved.

  The average peak is only about 1.5x vanilla, so the change sits in the tail: more and brighter specks, not a broad sheen. That matches "white speckle".
- **Built tomb walls and floors `m13_B_*` (materials 7-12, 14-16, 3%) and the blend floor `m13_N_floor_00_add_s` (material 5, 4.5%).**
  - RC4 raised reflectance B about 5x: vanilla is a flat 1/31 (f0 0.006), RC4 is a mean of 0.12-0.19 (f0 0.025-0.037).
  - It lowered roughness on several maps, e.g. `B_wall_56` R p50 0.97 -> 0.35, `B_wall_50` 1.0 -> 0.48, `B_floor_07` 0.73 -> 0.43, `N_floor_00_add` 1.0 -> 0.55.
  - Not every map got glossier: vanilla `B_wall_53/54/55` were glossier than RC4. Their vanilla sheen is 0.99/0.93/0.51 against 0.19/0.11/0.21 now.
- **`m13_N_wall_01_s` (materials 1, 4 and blended 13, 2.5%).**
  - Vanilla map, byte-identical, in loose `map/m13/m13_9999.tpf.dcx`.
  - 19.5% of its texels are mirror pits (R 0.09, B about 0.26), each peaking about 200x the light colour. Those pits already clipped in vanilla.
  - What is new for them is SSSR (31% of the texels qualify) and the 6x gain. The map is used in 247 material slots across m13.
- **Tomb-wide (m13_01, all FLVERs, slot-weighted at <=512 px).**
  - Mean B is 0.103 vs 0.052.
  - Sheen 0.308 vs 0.281 and glint 0.020 vs 0.019 are nearly unchanged on average.
  - So the mod's lighting carries a large share of the problem outside the RC4-glossy maps.

**Recommended fix.**
1. **Run the 2-minute A/B first.** F1 toggles SSSR; also try `ExposureEV=0` and moving the player light away. It shows which path dominates.
2. **Then install the staged texture retune: `m13_spec_audit/staging/`.** It holds 16 spec maps (15 RC4 + `m13_N_wall_01_s`) in 4 archives, DXT1, same size and mips. It acts on every path at once (player light, sun lobe, SSSR, probe), because they all read the same f0 and roughness:
   - roughness is lifted so the full-resolution 5th percentile is 0.45;
   - B is scaled back to the vanilla mean on RC4 maps;
   - result on the main wall: glint 1.46% -> 0.11%, SSSR share 24.7% -> 4.6% (vanilla 0.11% / 4.1%);
   - result on `N_wall_01_s`: glint 19.5% -> 0;
   - the area-wide variant is `staging_m13/` (100 maps, 5 archives).
3. **If F1 alone removes most of the speckle,** the ini route is enough on its own: `dsr_sssr.ini CompositeGain=1`, `CompositeGlintClamp=1.5`, optionally `RoughnessThreshold=0.1`.
4. **If highlights stay with SSSR off and the player light away,** it is the sun lobe; see C.

## Correction to the premise

- `map_spec_swap.py` did not touch m13. `map-spec-audit.json` records 0 swaps in all three m13 areas, and `map_spec_backup_2026-11-22/` has no m13 file.
- The live `map/m13_01_00_00/m2000B1A13.flver.dcx` (md5 e4b08ca9, written 2026-11-22 14:04) differs from the in-folder `m2000b1a13.flver.bak.dcx` (md5 8c789b0d, the copy the sweep audit recorded) **only in material 17** (`Material #367`, `m13_N_wall_70`): `M_9Glass[DSB].mtd` -> `M[DB].mtd`. Some other edit made that change after the sweep; no script in the repo names this file.
- Eight materials are still `M_9Glass[DSB]`, `[DSB]_Alp` or `[DSB][M]`. These are not `_Spec` MTDs, and QLOC uses them across the Tomb.
- Vanilla had the same MTDs, except material 5: RC4 changed `M[DB][M]` to `M_9Glass[DSB][M]` and its diffuse from `m13_N_floor_00` to `m13_N_floor_00_add`.
- The only other m13 `.bak` FLVER is `m13_02_00_00/m0105b2a13.flver.bak.dcx`: a 2026-01-30 edit, `M[D]` to `M[DB]` on 3 materials.

### Old glass MTD vs M[DB] (the params that matter)

| param | `M_9Glass[DSB].mtd` (and `_Alp`, `[M]`) | `M[DB].mtd` (and `_Alp`, `[M]`) | used by the shader? |
|---|---|---|---|
| spx | `FRPG_Phn_ColDifSpcBmp.spx` (`[M]`: `...Mul.spx`) | same | same programs, `FRPG_Phn_DifSpcBmp______{Csd,Sdw,___}_HemEnv*` |
| g_MaterialWorkflow | absent | absent | absent, so the spec format decides: DXT1 -> packed (wf 0) |
| g_SpecularPower | 1.0 | 4.0 | **no**: goes to `gFC_SpcParam`, `[unused]`; `cb0[11]` is read nowhere in the 6 vanilla or 6 installed programs |
| g_EnvSpcSlotNo | 3 (wet) | 0 | **no effect**: m13 ships only slot-0 env cubes (`EnvSpc_m13_000/100/110` in `m13_9999.tpf.dcx`) |
| g_SpecularMapColor x Power | 1,1,1 x 1.0 | 1,1,1 x 1.0 | same; f0_diel = 0.2 B lum(SpcMapMulCol) = 0.2 B |
| g_DiffuseMapColor x Power | 1,1,1 x 0.6 | 1,1,1 x 0.6 | same |
| g_LightingType, BlendMode, ShadowPowMul | 3, 0 (`_Alp` 2), 0.8 | same | same |
| texture slots | g_Diffuse, g_Specular, g_Bumpmap (+ `_2`) | same + `g_DetailBumpmap` (t15) | inert: the FLVER material has no detail map. Materials 7-16 were already `M[DB]` without one in vanilla. |

## Ranked causes

| rank | candidate | verdict | evidence |
|---|---|---|---|
| 1 | RC4 spec maps: more glossy texels and higher reflectance, amplified by the mod's gains | **most likely for the cave wall and the B_ sections** | Main wall at full resolution: glint 13x and SSSR share 6x vanilla, f0 3x, albedo halved. B_ maps: B x5, R down on several. Player light x1.53 (DLL log: "scaled ... player lights (strength 1.53)") and `ExposureEV=2` (x4) give about 6x, so specks clip to white. |
| 2 | SSSR on glossy texels (`CompositeGain=2`, about 4.6x in display terms per sssr-findings.md; `CompositeGlintClamp=2`) | **likely contributor; speckle-shaped** | 24.7% of the main wall and 31% of `N_wall_01_s` get rays (vanilla wall 4.1%). F1 toggles it live. |
| 3 | `--sun-spec` GGX lobe (white, intensity 1, baked; no geometric facing gate) | **plausible, unverified** | Details below the table. |
| 4 | Player-light specular | gain only | `PlayerLightStrength=1.53` scales diffuse and specular alike. `[AO] PlayerLightSpec=0.5` only darkens: spec x lerp(1, AO, 0.5). |
| 5 | Wrong texture format / workflow | ruled out for m2000B1A13 | Details below the table. |
| 6 | M[DB] as the wrong MTD / glass-era maps | ruled out | Shading no-op (table above). `M_9Glass` maps hold normal packed QLOC content. Reverting material 17 changes nothing on screen. |

Rank 3, the `--sun-spec` lobe:
- It is present only in the shadowed programs. The installed variant json (`k07_..._playerao.json`) lists it for `FRPG_Phn_DifSpcBmp______{Csd,Sdw}_HemEnv`, `HemEnvPntS`, `PntSS` and `PntSSSS`. The unshadowed `__________HemEnv*` programs have none.
- In `map/MapStudio/m13_01_00_00.msb` (`msb1.py`), the m2000B1 part has receive-shadow = 1 and cast-shadow = 0. RC4's MSB (2026-01-19) made 31 of the 57 map pieces casters; vanilla has 0 casters.
- So, if m13 draws with the shadowed programs, the cave shell does not occlude itself from the sun. The lobe would then reach the interior unshadowed wherever no other caster lies along the sun direction: the Depths leak pattern.
- Whether the Tomb uses the Csd/Sdw programs (ShadowBank and the drawn program) cannot be read from the files.
- Light, fog and scatter rows are 14 for this part, not RC4's missing rows 64-69.

Rank 5, format/workflow:
- All 17 spec maps are DXT1 with packed content, read as packed.
- Area-wide there is one real mismatch, vanilla-identical: `m13_N_wall_03_add_s` (2 slots) holds grey PTDE colour spec (R=G=B=0.23) in DXT1, read as packed: R 0.23, metal 0.23, B 0.23.
- Vanilla `m13_N_wall_01_add_s` was the reverse (packed content in BC7, read as PTDE). RC4's DXT1 replaces it, so it is fixed now.

### Peak point-light highlight per texel

QLOC GGX with N = H = L = V: peak = `0.25 * f0 / R^4` light units, with f0 = 0.2 B (G = 0).

| texel | vanilla | live |
|---|---|---|
| B_wall_50 median | R 1.0, B 1/31 -> 0.0016 | R 0.48, B 0.18 -> 0.17 (about 100x) |
| N_wall_70 glint texel (R 0.22, full-res p1) | rare (vanilla p1 R 0.30) | B 0.09 -> 1.9 (clips after the gains) |
| N_wall_01_s pit (vanilla map) | R 0.09, B 0.26 -> about 200 | same, plus SSSR |

## In-game A/B (live keys, nothing installed)

1. **F1** (SSSR ActiveKey) at the screenshot spot. If most speckle vanishes, SSSR dominates: use the ini route in B.
2. **`dsr_tonemap.ini ExposureEV=0`** (re-read every 120 frames). This separates clipping from content.
3. **`dsr_rc_trace.ini PlayerLightStrength=1.0`**. Whether the DLL re-reads it live is not confirmed; restart if nothing changes. Specks that follow the player light are the point-light path, which the textures fix.
4. **With SSSR off, walk away from the spot and watch from distance.** Specks that stay, do not follow the player and are lit from one fixed direction are the sun lobe (C).

## Fixes (none applied)

### A. Retune the spec maps (recommended): `m13_spec_audit/stage_fix.py`

```
py -3 stage_fix.py                                   # target set (m2000B1A13)  -> staging/      (built)
py -3 stage_fix.py --set m13 --out staging_m13       # every m13 FLVER          -> staging_m13/  (built)
options: --r-floor 0.45   --b-mode vanilla|keep|<factor>   --dry-run
```

Per selected map. Selection: every use is on an `M[...]` / `M_<n>...` MTD, the map is DXT1, and the change would be non-trivial.

- **Roughness.** `R' = f + (1-f) R`, where `f` puts the **full-resolution** R p5 at 0.45. 0.45 = sqrt(SSSR `RoughnessThreshold` 0.2), so there are no glint texels and SSSR goes back to about vanilla coverage.
- **Reflectance.** `B' = s B`, where `s = min(1, max(vanilla B mean, 1/31) / live B mean)`. It applies only to maps RC4 replaced.
- G and A are untouched.
- Applied to both RGB565 endpoints of every BC1 block in every mip:
  - format byte 1 (DXT1, so the workflow stays packed), size, mip count, DDS header and every other texture stay byte-identical. The script re-reads the staged archives and asserts this.
  - c0/c1 order is kept: endpoints are swapped and indices remapped where the transform flips them, and collapsed blocks become one colour.
  - Error against the ideal transform is at most 0.019 (565 rounding).
- No selected name exists in more than one live m13 archive.

Target set (`staging/manifest.json`). Glint and SSSR are on the full-resolution top mip; R and sheen are on the <=512 px mip:

| map | f | s | R p5/p50/p95 before -> after | B mean | glint (top mip) | SSSR share (top mip) | sheen |
|---|---|---|---|---|---|---|---|
| m13_N_wall_70_s | 0.189 | 0.874 | 0.39/0.51/0.58 -> 0.52/0.60/0.65 | 0.037 -> 0.035 | 0.0146 -> 0.0011 | 0.247 -> 0.046 | 0.052 -> 0.019 |
| m13_N_wall_71_s | 0.019 | 0.648 | 0.54/0.72/0.91 -> same | 0.050 -> 0.034 | 0.0028 -> 0.0001 | 0.050 -> 0.050 | 0.017 -> 0.011 |
| m13_N_floor_00_add_s | 0.225 | 0.742 | 0.32/0.55/0.65 -> 0.48/0.65/0.72 | 0.043 -> 0.031 | 0.0199 -> 0 | 0.227 -> 0.037 | 0.166 -> 0.024 |
| m13_N_wall_01_s (vanilla map) | 0.393 | 1 | 0.09/1.0/1.0 -> 0.45/1.0/1.0 | 0.076 (kept) | **0.1947 -> 0** | 0.310 -> 0.026 | **1.764 -> 0.061** |
| m13_N_wall_50_s | 0 | 0.221 | unchanged | 0.146 -> 0.033 | 0 | 0.005 | 0.035 -> 0.008 |
| m13_N_wall_02_s | 0 | 0.197 | unchanged | 0.164 -> 0.033 | 0 | 0.001 | 0.034 -> 0.007 |
| m13_B_floor_06_s | 0.165 | 0.191 | 0.39/0.58/0.81 -> 0.48/0.64/0.84 | 0.169 -> 0.032 | 0.0164 -> 0 | 0.158 -> 0.048 | 0.223 -> 0.017 |
| m13_B_floor_07_s | 0.216 | 0.183 | 0.32/0.43/0.55 -> 0.47/0.56/0.65 | 0.176 -> 0.032 | 0.0160 -> 0 | 0.565 -> 0.038 | 0.448 -> 0.021 |
| m13_B_wall_01_s | 0 | 0.214 | unchanged | 0.150 -> 0.032 | 0 | 0.045 | 0.110 -> 0.024 |
| m13_B_wall_09_s | 0 | 0.262 | unchanged | 0.123 -> 0.034 | 0 | 0.001 | 0.025 -> 0.007 |
| m13_B_wall_10_s | 0 | 0.215 | unchanged | 0.150 -> 0.032 | 0 | 0.009 | 0.042 -> 0.009 |
| m13_B_wall_50_s | 0.189 | 0.212 | 0.35/0.48/0.59 -> 0.48/0.58/0.67 | 0.187 -> 0.038 | 0.0056 -> 0 | 0.307 -> 0.031 | 0.280 -> 0.021 |
| m13_B_wall_53_s | 0.150 | 0.184 | 0.39/0.52/0.65 -> 0.48/0.59/0.71 | 0.175 -> 0.032 | 0.0010 -> 0 | 0.196 -> 0.031 | 0.185 -> 0.016 |
| m13_B_wall_54_s | 0.059 | 0.234 | 0.43/0.58/0.71 -> 0.46/0.61/0.74 | 0.138 -> 0.029 | 0.0010 -> 0 | 0.082 -> 0.047 | 0.109 -> 0.018 |
| m13_B_wall_55_s | 0.134 | 0.194 | 0.39/0.50/0.61 -> 0.48/0.57/0.67 | 0.166 -> 0.033 | 0.0023 -> 0 | 0.214 -> 0.034 | 0.207 -> 0.021 |
| m13_B_wall_56_s | 0.258 | 0.188 | 0.26/0.35/0.43 -> 0.45/0.52/0.58 | 0.172 -> 0.035 | 0.0313 -> 0 | 0.963 -> 0.038 | 0.913 -> 0.028 |

The 17th map, `m13_N_wall_01_add_s` (material 5 layer 2), is left as is: R p5 0.52, and B is already below vanilla's.

Archives. Install replaces exactly these live files; restore puts them back.

| archive | live md5 (must match before install and after restore) | staged md5 (`staging/`) |
|---|---|---|
| map/m13/m13_0000.tpfbhd | c050da5f97927123abccaf7d8e413c9b | 2f7117fd235ca6c49067c6dccd90a1fc |
| map/m13/m13_0000.tpfbdt | 6e3b282d0cbf34108ed3b1c1a18d51c7 | e73bfa7658e33643cde070b776a211c6 |
| map/m13/m13_0001.tpfbhd | 559e1d03961dfdbffa45788737dad22e | 5dbc802e4af3911bf1e50905cd89bd0d |
| map/m13/m13_0001.tpfbdt | b3f64d683afb769290ae97f8e6287b2b | e56fda312ca5f75e391b69b5deee8b28 |
| map/m13/m13_0002.tpfbhd | 329ab20b8e9c099f3f34524b84c283e6 | 3f33c3c44093e2dcab668395d2af770c |
| map/m13/m13_0002.tpfbdt | 9be679ce78c3e40dc6a79d9d099fab5d | 656c0a633d58479520a87890118e0a34 |
| map/m13/m13_9999.tpf.dcx | 24c0ea88fc2b11ef0291bea36a08701b | c549fa92796bc95955e5c50ad4f89c67 |

`staging_m13/manifest.json` lists the area-wide set. It also replaces `m13_0003.tpfbhd/.tpfbdt`.

Notes:
- **Scope.** The texture archives are shared by all three m13 areas, so the target set changes these 16 maps wherever else they are used. `m13_N_wall_01_s` alone has 247 slots, including the Catacombs (m13_00).
- **`staging_m13` (100 maps).** It also lifts roughness on vanilla tree, bone and mushroom maps of Ash Lake and the Catacombs. Use it only if all of m13 should calm down. The Catacombs' worst map is RC4 `m13_B_floor_00_s`: R p50 0.17, B 0.35, glint 73%, 49 slots, in the area-wide set only. `m13_N_wall_03_add_s` stays grey/metal; it needs a content rewrite (G -> 0, R = 1 - grey).
- **Install** (lead, game closed):
  1. Back up the live files listed to `dsrr shader mod/m13_spec_backup_<date>/map/m13/`. The existing `map/m13/m13_0000.tpfbhd.bak` / `.tpfbdt.bak` (2026-01-20) are older, unrelated copies; do not use them.
  2. Copy `staging/map/m13/*` over `map/m13/`.
  3. Check the staged md5s.
- **Restore:** copy the backup back and check the live md5 column.
- **Rebuild trigger:** the staged files come from today's live archives. Rerun `stage_fix.py` if `map/m13/` changes first; it asserts every texture md5 against the scan.
- **Tuning:** `--r-floor 0.35` keeps more RC4 gloss; `--b-mode 0.5` keeps more RC4 reflectance.

### B. ini (global, instant; restore = put the old value back)

| file | key | now | proposed | effect |
|---|---|---|---|---|
| `dsr_sssr.ini` | `CompositeGain` | 2 | 1 | SSSR at physical strength, all areas |
| `dsr_sssr.ini` | `CompositeGlintClamp` | 2 | 1.5 | tighter single-pixel sparkle limit |
| `dsr_sssr.ini` | `RoughnessThreshold` | 0.2 | 0.1 | rays only below perceptual R 0.32; most RC4 Tomb texels drop out |
| `dsr_tonemap.ini` | `ExposureEV` | 2 | 1 | half the brightness everywhere; the Tomb gets darker |
| `dsr_rc_trace.ini` | `PlayerLightStrength` | 1.53 | 1.0 | vanilla player light (diffuse and specular) |
| `dsr_rc.ini [AO]` | `PlayerLightSpec` | 0.5 | 1.0 | AO fully darkens the player-light specular in crevices and pits |

These change every area. Use them for what the A/B shows is left after A.

### C. Shader (bundle rebuild, not done)

`--sun-spec` is baked at intensity 1, white, in the installed bundle 4cc02aca (`k07_gate_ptde3_nolightmap_sun1_..._playerao_pom`). Two ways to change it, both needing `patch_shaders.py ... --player-ao` then `pom_post.py`:
- Lower it: `--sun-spec 0.3`.
- Add the vertex-normal facing gate already proposed for the Depths.

Restore = reinstall 4cc02aca. Do this only if A/B step 4 shows sun specks.

### D. MTD (not useful)

- Reverting material 17 to `M_9Glass[DSB]` is a no-op.
- No existing same-spx MTD lowers only `g_SpecularMapColorPower`; the candidates also change diffuse power or tint.
- A new MtdPatch MTD with power 0.25 would cut f0_diel 4x, but it relies on the untraced colour x power upload (README) and needs FLVER path edits. A is cleaner.

## Detail tables

Stats are on the first mip <= 512 px unless marked top mip.
- `glint`: share of texels with R < 0.25 and f0 >= 0.02.
- `sssr`: share with R^2 < 0.2.
- `sheen`: mean of min(0.25 f0 / R^4, 10), the capped peak point-light specular in light units.
- `area`: LOD0 m2.

### m2000B1A13 materials

| # | name | MTD vanilla (rc4_backup) | MTD before (.bak) | MTD now | LOD0 area m2 | g_Diffuse | g_Specular | g_Bumpmap | 2nd layer (g_*_2) |
|---|---|---|---|---|---|---|---|---|---|
| 0 | Material #390 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | 2 | m13_B_wall_01 | m13_B_wall_01_s | m13_B_wall_01_n | - |
| 1 | Material #301 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | 59 | m13_N_wall_01 | m13_N_wall_01_s | m13_N_wall_01_n | - |
| 2 | Material #392 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | 17 | m13_B_wall_10 | m13_B_wall_10_s | m13_B_wall_10_n | - |
| 3 | Material #393 | `M_9Glass[DSB]_Alp.mtd` | `M_9Glass[DSB]_Alp.mtd` | `M_9Glass[DSB]_Alp.mtd` | 112 | m13_N_wall_02 | m13_N_wall_02_s | m13_N_wall_02_n | - |
| 4 | Material #394 | `M[DB]_Alp.mtd` | `M[DB]_Alp.mtd` | `M[DB]_Alp.mtd` | 25 | m13_N_wall_01 | m13_N_wall_01_s | m13_N_wall_01_n | - |
| 5 | Material #337 | `M[DB][M].mtd` | `M_9Glass[DSB][M].mtd` | `M_9Glass[DSB][M].mtd` | 2743 | m13_N_floor_00_add | m13_N_floor_00_add_s | m13_N_floor_00_n | m13_N_wall_01, m13_N_wall_01_add_s, m13_N_wall_01_n |
| 6 | Material #395 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | 205 | m13_B_floor_06 | m13_B_floor_06_s | m13_B_floor_06_n | - |
| 7 | Material #396 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 155 | m13_B_floor_07 | m13_B_floor_07_s | m13_B_floor_07_n | - |
| 8 | Material #397 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 104 | m13_B_wall_50 | m13_B_wall_50_s | m13_B_wall_50_n | - |
| 9 | Material #399 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 130 | m13_B_wall_53 | m13_B_wall_53_s | m13_B_wall_53_n | - |
| 10 | Material #400 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 345 | m13_B_wall_54 | m13_B_wall_54_s | m13_B_wall_54_n | - |
| 11 | Material #401 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 110 | m13_B_wall_55 | m13_B_wall_55_s | m13_B_wall_55_n | - |
| 12 | Material #402 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 21 | m13_B_wall_56 | m13_B_wall_56_s | m13_B_wall_56_n | - |
| 13 | Material #404 | `M[DB][M].mtd` | `M[DB][M].mtd` | `M[DB][M].mtd` | 1411 | m13_N_wall_01 | m13_N_wall_01_s | m13_N_wall_01_n | m13_N_wall_50, m13_N_wall_50_s, m13_N_wall_50_n |
| 14 | Material #405 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 397 | m13_B_wall_09 | m13_B_wall_09_s | m13_B_wall_09_n | - |
| 15 | Material #407 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 284 | m13_B_wall_10 | m13_B_wall_10_s | m13_B_wall_10_n | - |
| 16 | Material #408 | `M[DB].mtd` | `M[DB].mtd` | `M[DB].mtd` | 327 | m13_B_floor_06 | m13_B_floor_06_s | m13_B_floor_06_n | - |
| 17 | Material #367 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M[DB].mtd` **changed today** | 43545 | m13_N_wall_70 | m13_N_wall_70_s | m13_N_wall_70_n | - |
| 18 | Material #365 | `M_9Glass[DSB]_Alp.mtd` | `M_9Glass[DSB]_Alp.mtd` | `M_9Glass[DSB]_Alp.mtd` | 6063 | m13_N_wall_70 | m13_N_wall_70_s | m13_N_wall_70_n | - |
| 19 | Material #369 | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | `M_9Glass[DSB].mtd` | 4804 | m13_N_wall_71 | m13_N_wall_71_s | m13_N_wall_71_n | - |

No material has g_Height, g_DetailBumpmap or any other slot.

### m2000B1A13 spec maps, live (RC4) vs vanilla

Channels for the packed read (workflow 0): R roughness, G metal, B reflectance (f0 = 0.2 B), A AO. Stats on the first mip <= 512 px. `area` = LOD0 m2 of the materials that use the map in this FLVER. `glint` = texels with R < 0.25 and f0 >= 0.02; `sssr` = texels with R^2 < 0.2 (get SSSR rays); `sheen` = mean peak point-light spec in light units, capped at 10 (see area_scan.py).

| map | area | tree | format | size | mips | class | R p5/p50/p95/max | B mean/p50/p95/max | G max | A min | f0 mean | glint | sssr | sheen | preview |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| m13_N_wall_70_s | 49607 | live | tpf1 DXT1 | 2048x2048 | 12 | PACKED-OK | 0.39 / 0.51 / 0.58 / 0.61 | 0.037 / 0.031 / 0.094 / 0.224 | 0.00 | 1.00 | 0.0074 | 0.000 | 0.180 | 0.052 | previews/m13_n_wall_70_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.46 / 0.61 / 0.61 / 0.65 | 0.011 / 0.008 / 0.039 / 0.129 | 0.00 | 1.00 | 0.0023 | 0.000 | 0.040 | 0.036 | previews/m13_n_wall_70_s__vanilla.png |
| m13_N_wall_71_s | 4804 | live | tpf1 DXT1 | 2048x2048 | 12 | PACKED-OK | 0.54 / 0.72 / 0.91 / 1.00 | 0.050 / 0.051 / 0.094 / 0.161 | 0.00 | 1.00 | 0.0100 | 0.000 | 0.005 | 0.017 | previews/m13_N_wall_71_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.94 / 1.00 / 1.00 / 1.00 | 0.032 / 0.031 / 0.043 / 0.043 | 0.00 | 1.00 | 0.0064 | 0.000 | 0.000 | 0.002 | previews/m13_N_wall_71_s__vanilla.png |
| m13_N_floor_00_add_s | 2743 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.32 / 0.55 / 0.65 / 0.78 | 0.043 / 0.000 / 0.192 / 0.388 | 0.00 | 1.00 | 0.0087 | 0.006 | 0.218 | 0.166 | previews/m13_N_floor_00_add_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.52 / 1.00 / 1.00 / 1.00 | 0.002 / 0.000 / 0.008 / 0.322 | 0.00 | 1.00 | 0.0004 | 0.002 | 0.031 | 0.018 | previews/m13_N_floor_00_add_s__vanilla.png |
| m13_N_wall_01_add_s | 2743 | live | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.52 / 0.52 / 0.91 / 1.00 | 0.054 / 0.031 / 0.161 / 0.549 | 0.02 | 1.00 | 0.0108 | 0.000 | 0.000 | 0.028 | previews/m13_N_wall_01_add_s__live.png |
|  | 0 | vanilla | tpf38 DX10 BC7 | 512x512 | 10 | PACKED-OK | 0.82 / 0.82 / 0.97 / 1.00 | 0.098 / 0.078 / 0.227 / 0.580 | 0.01 | 1.00 | 0.0195 | 0.000 | 0.000 | 0.010 | previews/m13_N_wall_01_add_s__vanilla.png |
| m13_N_wall_01_s | 1495 | live | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.09 / 1.00 / 1.00 / 1.00 | 0.076 / 0.000 / 0.290 / 0.482 | 0.00 | 1.00 | 0.0152 | 0.195 | 0.310 | 1.764 | previews/m13_N_wall_01_S__live.png |
|  | 0 | vanilla (identical) | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.09 / 1.00 / 1.00 / 1.00 | 0.076 / 0.000 / 0.290 / 0.482 | 0.00 | 1.00 | 0.0152 | 0.195 | 0.310 | 1.764 | previews/m13_N_wall_01_S__vanilla.png |
| m13_N_wall_50_s | 1411 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.58 / 0.74 / 0.84 / 0.97 | 0.146 / 0.137 / 0.224 / 0.353 | 0.00 | 1.00 | 0.0292 | 0.000 | 0.001 | 0.035 | previews/m13_n_wall_50_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.65 / 0.77 / 0.87 / 0.93 | 0.031 / 0.031 / 0.031 / 0.031 | 0.00 | 1.00 | 0.0063 | 0.000 | 0.002 | 0.007 | previews/m13_n_wall_50_s__vanilla.png |
| m13_B_floor_06_s | 533 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.39 / 0.58 / 0.81 / 1.00 | 0.169 / 0.157 / 0.353 / 0.549 | 0.00 | 1.00 | 0.0338 | 0.004 | 0.115 | 0.223 | previews/m13_b_floor_06_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.29 / 0.58 / 0.77 / 0.91 | 0.031 / 0.031 / 0.031 / 0.031 | 0.00 | 1.00 | 0.0063 | 0.000 | 0.217 | 0.091 | previews/m13_b_floor_06_s__vanilla.png |
| m13_B_wall_09_s | 397 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.61 / 0.80 / 0.97 / 1.00 | 0.123 / 0.125 / 0.224 / 0.353 | 0.27 | 1.00 | 0.0247 | 0.000 | 0.000 | 0.025 | previews/m13_b_wall_09_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.39 / 1.00 / 1.00 / 1.00 | 0.007 / 0.000 / 0.063 / 0.290 | 0.26 | 1.00 | 0.0014 | 0.002 | 0.067 | 0.039 | previews/m13_b_wall_09_s__vanilla.png |
| m13_B_wall_54_s | 345 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.43 / 0.58 / 0.71 / 0.84 | 0.138 / 0.129 / 0.259 / 0.451 | 0.02 | 1.00 | 0.0275 | 0.000 | 0.057 | 0.109 | previews/m13_b_wall_54_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.07 / 0.42 / 0.63 / 0.78 | 0.031 / 0.031 / 0.031 / 0.043 | 0.02 | 1.00 | 0.0063 | 0.000 | 0.540 | 0.927 | previews/m13_b_wall_54_s__vanilla.png |
| m13_B_wall_10_s | 302 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.56 / 0.75 / 0.96 / 1.00 | 0.150 / 0.157 / 0.259 / 0.420 | 0.00 | 1.00 | 0.0300 | 0.000 | 0.004 | 0.042 | previews/m13_b_wall_10_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.32 / 1.00 / 1.00 / 1.00 | 0.007 / 0.000 / 0.063 / 0.192 | 0.00 | 1.00 | 0.0015 | 0.001 | 0.121 | 0.050 | previews/m13_b_wall_10_s__vanilla.png |
| m13_B_floor_07_s | 155 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.32 / 0.43 / 0.55 / 0.78 | 0.176 / 0.161 / 0.322 / 0.678 | 0.14 | 1.00 | 0.0353 | 0.003 | 0.559 | 0.448 | previews/m13_b_floor_07_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.59 / 0.73 / 0.82 / 0.89 | 0.031 / 0.031 / 0.031 / 0.031 | 0.16 | 1.00 | 0.0063 | 0.000 | 0.009 | 0.009 | previews/m13_b_floor_07_s__vanilla.png |
| m13_B_wall_53_s | 130 | live | tpf1 DXT1 | 1024x256 | 11 | PACKED-OK | 0.39 / 0.52 / 0.65 / 0.78 | 0.175 / 0.173 / 0.286 / 0.420 | 0.00 | 1.00 | 0.0351 | 0.000 | 0.151 | 0.185 | previews/m13_b_wall_53_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x128 | 10 | PACKED-OK | 0.03 / 0.52 / 0.71 / 0.81 | 0.031 / 0.031 / 0.031 / 0.031 | 0.00 | 1.00 | 0.0063 | 0.000 | 0.349 | 0.993 | previews/m13_b_wall_53_s__vanilla.png |
| m13_N_wall_02_s | 112 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.61 / 0.73 / 0.81 / 0.97 | 0.164 / 0.161 / 0.224 / 0.388 | 0.00 | 1.00 | 0.0328 | 0.000 | 0.000 | 0.034 | previews/m13_N_wall_02_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.29 / 0.42 / 0.54 / 0.65 | 0.031 / 0.031 / 0.031 / 0.031 | 0.00 | 1.00 | 0.0063 | 0.000 | 0.576 | 0.088 | previews/m13_N_wall_02_s__vanilla.png |
| m13_B_wall_55_s | 110 | live | tpf1 DXT1 | 512x1024 | 11 | PACKED-OK | 0.39 / 0.50 / 0.61 / 0.81 | 0.166 / 0.161 / 0.259 / 0.549 | 0.00 | 1.00 | 0.0332 | 0.001 | 0.183 | 0.207 | previews/m13_b_wall_55_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 256x512 | 10 | PACKED-OK | 0.16 / 0.58 / 0.72 / 1.00 | 0.031 / 0.031 / 0.031 / 0.031 | 0.47 | 1.00 | 0.0063 | 0.000 | 0.210 | 0.509 | previews/m13_b_wall_55_s__vanilla.png |
| m13_B_wall_50_s | 104 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.35 / 0.48 / 0.59 / 0.78 | 0.187 / 0.180 / 0.290 / 0.451 | 0.00 | 1.00 | 0.0374 | 0.001 | 0.269 | 0.280 | previews/m13_b_wall_50_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 1.00 / 1.00 / 1.00 / 1.00 | 0.040 / 0.043 / 0.043 / 0.043 | 0.56 | 1.00 | 0.0079 | 0.000 | 0.027 | 0.149 | previews/m13_b_wall_50_s__vanilla.png |
| m13_B_wall_56_s | 21 | live | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.26 / 0.35 / 0.43 / 0.55 | 0.172 / 0.161 / 0.286 / 0.549 | 0.11 | 1.00 | 0.0344 | 0.031 | 0.963 | 0.913 | previews/m13_b_wall_56_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 256x256 | 9 | PACKED-OK | 0.62 / 0.97 / 1.00 / 1.00 | 0.032 / 0.031 / 0.031 / 0.043 | 0.00 | 1.00 | 0.0063 | 0.000 | 0.016 | 0.024 | previews/m13_b_wall_56_s__vanilla.png |
| m13_B_wall_01_s | 2 | live | tpf1 DXT1 | 1024x1024 | 11 | PACKED-OK | 0.45 / 0.55 / 0.65 / 0.81 | 0.150 / 0.149 / 0.259 / 0.518 | 0.03 | 1.00 | 0.0301 | 0.000 | 0.033 | 0.110 | previews/m13_B_wall_01_s__live.png |
|  | 0 | vanilla | tpf1 DXT1 | 512x512 | 10 | PACKED-OK | 0.29 / 0.81 / 1.00 / 1.00 | 0.010 / 0.000 / 0.063 / 0.094 | 0.00 | 1.00 | 0.0020 | 0.000 | 0.112 | 0.062 | previews/m13_B_wall_01_s__vanilla.png |

### m2000B1A13 diffuse and normal maps (live vs vanilla)

| map | live format / size | vanilla format / size | live linear albedo | vanilla linear albedo | normal slope live / vanilla |
|---|---|---|---|---|---|
| m13_N_wall_70 / m13_N_wall_70_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 1024x1024 | 0.014 | 0.027 | 0.111 / 0.111 |
| m13_N_wall_71 / m13_N_wall_71_n | tpf38 DX10 BC7 2048x2048 | tpf1 DXT1 1024x1024 | 0.016 | 0.016 | 0.058 / 0.058 |
| m13_N_floor_00_add / m13_N_floor_00_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.119 | 0.129 | 0.116 / 0.116 |
| m13_N_wall_01 / m13_N_wall_01_n | tpf1 DXT1 1024x1024 | tpf1 DXT1 512x512 | 0.087 | 0.087 | 0.206 / 0.206 |
| m13_B_wall_09 / m13_B_wall_09_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.068 | 0.081 | 0.028 / 0.028 |
| m13_B_wall_54 / m13_B_wall_54_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.069 | 0.082 | 0.091 / 0.091 |
| m13_B_floor_06 / m13_B_floor_06_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.062 | 0.062 | 0.030 / 0.019 |
| m13_B_wall_10 / m13_B_wall_10_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 1024x1024 | 0.086 | 0.079 | 0.032 / 0.032 |
| m13_B_floor_07 / m13_B_floor_07_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.038 | 0.037 | 0.064 / 0.064 |
| m13_B_wall_53 / m13_B_wall_53_n | tpf38 DX10 BC7 1024x256 | tpf1 DXT1 512x128 | 0.112 | 0.122 | 0.134 / 0.134 |
| m13_N_wall_02 / m13_N_wall_02_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.050 | 0.051 | 0.069 / 0.069 |
| m13_B_wall_55 / m13_B_wall_55_n | tpf38 DX10 BC7 512x1024 | tpf1 DXT1 256x512 | 0.106 | 0.117 | 0.079 / 0.079 |
| m13_B_wall_50 / m13_B_wall_50_n | tpf38 DX10 BC7 1024x1024 | tpf1 DXT1 512x512 | 0.067 | 0.065 | 0.060 / 0.060 |
| m13_B_wall_56 / m13_B_wall_56_n | tpf38 DX10 BC7 512x512 | tpf1 DXT1 256x256 | 0.066 | 0.063 | 0.061 / 0.061 |
| m13_B_wall_01 / m13_B_wall_01_n | tpf38 DX10 BC7 1024x1024 | tpf38 DX10 BC7 512x512 | 0.067 | 0.081 | 0.256 / 0.256 |


### All m13 FLVERs: per-area summary (map MTDs only, weighted by material slots)

Ranked by slots x sheen. Area weighting is not used because the Ash Lake backdrops (trees, mist) are millions of m2.

| area | slots | maps | RC4-replaced maps | slot-weighted B mean live / vanilla | glint live / vanilla | sheen live / vanilla |
|---|---|---|---|---|---|---|
| m13_00_00_00 | 1027 | 77 | 48 | 0.113 / 0.034 | 0.090 / 0.044 | 0.963 / 0.558 |
| m13_01_00_00 | 440 | 79 | 46 | 0.103 / 0.052 | 0.020 / 0.019 | 0.308 / 0.281 |
| m13_02_00_00 | 247 | 30 | 15 | 0.046 / 0.031 | 0.000 / 0.000 | 0.112 / 0.106 |

**m13_00_00_00**, top 8 by slots x sheen:

| map | slots | files | source | live R p5 / p50 | live B mean | live glint | live sssr | live sheen | vanilla R p5 / p50 | vanilla B mean | vanilla glint | vanilla sheen |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| m13_N_wall_01_S | 210 | 81 | vanilla | 0.09 / 1.00 | 0.076 | 0.195 | 0.310 | 1.764 | 0.09 / 1.00 | 0.076 | 0.195 | 1.764 |
| m13_B_floor_00_s | 49 | 41 | RC4 | 0.03 / 0.17 | 0.353 | 0.732 | 0.971 | 7.427 | 0.29 / 0.38 | 0.013 | 0.001 | 0.084 |
| m13_B_floor_01_s | 45 | 30 | RC4 | 0.13 / 0.38 | 0.149 | 0.174 | 0.855 | 1.853 | 0.03 / 0.36 | 0.031 | 0.000 | 1.465 |
| m13_b_floor_05_bone_s | 4 | 2 | RC4 | 0.00 / 0.09 | 0.138 | 0.956 | 0.998 | 8.904 | 0.13 / 0.30 | 0.031 | 0.000 | 1.055 |
| m13_B_wall_00_s | 94 | 35 | RC4 | 0.35 / 0.51 | 0.180 | 0.003 | 0.214 | 0.250 | 0.39 / 0.56 | 0.010 | 0.000 | 0.023 |
| m13_n_floor_00_s | 96 | 62 | vanilla | 0.32 / 0.61 | 0.018 | 0.018 | 0.178 | 0.157 | 0.32 / 0.61 | 0.018 | 0.018 | 0.157 |
| m13_B_wall_02_s | 32 | 16 | RC4 | 0.29 / 0.46 | 0.119 | 0.015 | 0.405 | 0.404 | 0.56 / 0.78 | 0.007 | 0.000 | 0.011 |
| m13_N_insect_00_s | 12 | 12 | vanilla | 0.02 / 0.08 | 0.001 | 0.000 | 0.959 | 1.049 | 0.02 / 0.08 | 0.001 | 0.000 | 1.049 |

**m13_01_00_00**, top 8 by slots x sheen:

| map | slots | files | source | live R p5 / p50 | live B mean | live glint | live sssr | live sheen | vanilla R p5 / p50 | vanilla B mean | vanilla glint | vanilla sheen |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| m13_N_wall_01_S | 37 | 22 | vanilla | 0.09 / 1.00 | 0.076 | 0.195 | 0.310 | 1.764 | 0.09 / 1.00 | 0.076 | 0.195 | 1.764 |
| m13_N_wall_13_s | 43 | 19 | RC4 | 0.27 / 0.39 | 0.073 | 0.017 | 0.715 | 0.313 | 0.60 / 1.00 | 0.022 | 0.013 | 0.139 |
| m13_N_wall_51_s | 33 | 12 | RC4 | 0.35 / 0.47 | 0.257 | 0.000 | 0.371 | 0.364 | 0.29 / 0.59 | 0.031 | 0.000 | 0.141 |
| m14_N_ground_05_s | 4 | 4 | RC4 | 0.22 / 0.33 | 0.241 | 0.090 | 0.955 | 1.595 | 0.06 / 0.87 | 0.032 | 0.000 | 0.714 |
| m13_N_tree_02_s | 11 | 8 | vanilla | 0.17 / 0.31 | 0.031 | 0.000 | 1.000 | 0.398 | 0.17 / 0.31 | 0.031 | 0.000 | 0.398 |
| m13_b_wall_56_s | 4 | 4 | RC4 | 0.26 / 0.35 | 0.172 | 0.031 | 0.963 | 0.913 | 0.62 / 0.97 | 0.032 | 0.000 | 0.024 |
| m99_mim_tree_s | 1 | 1 | vanilla | 0.03 / 0.20 | 0.035 | 0.000 | 0.954 | 2.198 | 0.03 / 0.20 | 0.035 | 0.000 | 2.198 |
| m13_N_tree_54_s | 4 | 2 | vanilla | 0.20 / 0.61 | 0.033 | 0.000 | 0.238 | 0.491 | 0.20 / 0.61 | 0.033 | 0.000 | 0.491 |

**m13_02_00_00**, top 8 by slots x sheen:

| map | slots | files | source | live R p5 / p50 | live B mean | live glint | live sssr | live sheen | vanilla R p5 / p50 | vanilla B mean | vanilla glint | vanilla sheen |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| m13_N_tree_02_s | 15 | 9 | vanilla | 0.17 / 0.31 | 0.031 | 0.000 | 1.000 | 0.398 | 0.17 / 0.31 | 0.031 | 0.000 | 0.398 |
| m13_N_tree_54_s | 12 | 6 | vanilla | 0.20 / 0.61 | 0.033 | 0.000 | 0.238 | 0.491 | 0.20 / 0.61 | 0.033 | 0.000 | 0.491 |
| m99_mim_tree_s | 1 | 1 | vanilla | 0.03 / 0.20 | 0.035 | 0.000 | 0.954 | 2.198 | 0.03 / 0.20 | 0.035 | 0.000 | 2.198 |
| m13_N_tree_05_s | 54 | 22 | vanilla | 0.32 / 0.50 | 0.031 | 0.000 | 0.293 | 0.040 | 0.32 / 0.50 | 0.031 | 0.000 | 0.040 |
| m13_N_floor_12_s | 4 | 3 | RC4 | 0.20 / 0.32 | 0.050 | 0.000 | 0.932 | 0.479 | 0.35 / 0.68 | 0.031 | 0.000 | 0.069 |
| m13_mush_01_s | 4 | 2 | RC4 | 0.32 / 0.42 | 0.205 | 0.001 | 0.657 | 0.478 | 0.19 / 0.28 | 0.032 | 0.000 | 0.442 |
| m13_N_tree_01_s | 30 | 20 | vanilla | 0.32 / 0.52 | 0.031 | 0.000 | 0.273 | 0.040 | 0.32 / 0.52 | 0.031 | 0.000 | 0.040 |
| m13_mush_02_s | 4 | 2 | RC4 | 0.34 / 0.49 | 0.167 | 0.001 | 0.277 | 0.297 | 0.27 / 0.45 | 0.031 | 0.000 | 0.143 |
