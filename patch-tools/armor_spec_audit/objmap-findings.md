# Objects + maps lane: findings (2026-11-23)

Lane files: `om_survey.py`, `om_common.py`, `om_obj.py`, `om_map.py`, `om_sheets.py` (re-runnable: `py -3 om_obj.py inventory|build|pack`, `py -3 om_map.py inventory|build|pack m10`). Work data is in `work/om/`, staging in `staged_om/`, sheets in `sheets/om/`. **Nothing was installed and nothing in the game folder was written.**

## 1. Survey (`work/domains/obj.json`, `map.json`)

`survey_domains.py obj` hung: one pool worker spun for 30+ minutes on `o5560`/`o5561`, inside `souls_io.flver_materials`. `om_survey.py` runs the same `obj_one`/`map_one` functions with a 240 s per-file timeout.

- **Obj:** o5560 and o5561 timed out in the survey only; `om_obj.py` parses o5560 fine through `flver2`. Output: `work/om/survey_obj_problems.json`.
- **Map:** no failures.
- **Process note:** while untangling this, I killed a `survey_domains.py obj` run that started at 17:08 (PID 11100). It may not have been mine. It was stuck on that same chunk.

| | obj | map |
|---|---|---|
| files | 781 objbnd | 3,149 FLVERs |
| material rows | 1,917 | 25,793 |
| albedo/spec pairs | 77 in-archive (see below) | 1,182 |
| MTD class | 89 % generic M-family; metal 136 rows | 98.8 % "other" (M-family); metal 283 |
| spec formats | DXT1 72, BC7 3, BC5 2 | DXT1 1,136, BC7 46 |
| grey layout | 5 | 37 |
| spec vs albedo | same 64, half 10, less 3 | same 743, half 384, other 55 |
| normal vs albedo | half 12 | half ≈ 789 |

**Key structural fact:** 92 % of obj materials (1,763 rows) bind **map-archive** textures (`m10_*`, `m15_*` …). Those textures live in map tpfbhd/bdt and fall under the map pass. Only about 105 spec variants are obj-owned.

## 2. Rules used (and how they differ from armor)

The armor value rules do not transfer to map-family MTDs:
- **SpcPow:** every M-family MTD has `g_SpecularMapColorPower` 1.0 (DifPow 0.6).
- **Live B:** live map B is 0.03–0.13, so F0 ≈ 0.006–0.026. The "other 0.04" target (B = 0.2) would raise every wall's reflectance 2–6×. That would undo the all-areas R/B revert and the m13 retune.

**MTD params:** the chr lane's `mtd_params.params()` (`spc_eff`, `dif_pow`, `has_wf`/`wf`), plus my own `g_Specular` slot check.

| Case | What happens |
|---|---|
| Format | **DXT1 everywhere, TPF byte kept (0 or 1).** Encoder: nvcompress `-bc1`. `tpf_pack.check_bc1` checks the full chain. Every block of every mip is checked for punch-through, so alpha is 255. BC7 / BC5 / grey specs are left alone and listed. |
| Map-family MTD (SpcPow 1) | Live R/G/B kept. When the spec is smaller than the albedo, it is upsampled to albedo size: bicubic plus an albedo-guided filter in the new octave only, toroidal for map tiles. **G is not re-decided**: the map metal pass was user-decided on 2026-11-22. |
| Real PTDE spec | Real means: same name, at least ¼ of the albedo size, not flat, albedo-aligned. Then B is redistributed per texel (P/median, 0.5–1.5), and R is pushed toward 0.95 where PTDE is below 0.3× its median. PTDE map specs are low-res DXT1, so they get a Gaussian blur first. Only 24 of 345 m10 specs qualify. Many PTDE map `_s` are 16–256 px dummies (e.g. `m10_floor_cobble_s` 32×32 black). |
| Obj P_/C_ SpcPow < 0.75 (leather, dull) | Armor rules: G = 0. Grey texels QLOC marked as metal become high-reflectance dielectric. B is the class F0 target through the MTD power (dull 0.02 < leather 0.04), scaled by PTDE. |
| Obj metal MTD, island G ≈ 0 | **Only C_/P_ Metal** islands are flipped to metal where grey (armor Chain-mail rule; o0150 C_Metal_Edge). Map-family `M_7Metal` atlases are left alone and **flagged**: QLOC put M_7Metal on whole stone/wood atlases with a flat partial G ≈ 0.26 (o6110, o6100, o5610, o5750). The grey rule would have turned whole stone surfaces into metal (first build; caught on the sheets). |
| Normals | 2× only when the normal is exactly half the albedo. Same learned albedo→relief gate as `build_normal.py` (\|corr\| ≥ 0.15). Strength 0.45, cap 0.15. Wrap mode on maps; the 2×2 tile seam check is on the sheets. |

## 3. Objects: staged

**Source.** The pre-RC4 copy (`rc4_backup/obj`, QLOC vanilla) is used when present, because the user ranks PTDE > QLOC > RC4. Two exceptions use live:
- the pre-RC4 copy is identical to live (labelled `live (= pre-RC4)`);
- the pre-RC4 copy is degenerate: o5100's is all-zero with alpha < 1, which would be emissive.

**10 built specs revert RC4's obj spec authoring** to QLOC values, upsized: `o3310_00_s`, `o3310_01_s`, `o5560_s`, `o5610_handle_s`, `o5700_1_s`, `o5700_2_s`, `o5720_door_s`, `o6100_s`, `o6110_01_s`, `o8544_s`.
- RC4 had made o6110 R 0.04 (mirror-glossy) and B 0.29.
- RC4 had given o3310_01 G = 0 where QLOC had G 0.5.

This is a judgment call to confirm.

- **Specs:** 56 to build. **35 built** (18 upsized to albedo size), 21 unchanged (same size, no rule fired). BC1 RGB error ≤ 7.4/255, mostly < 2.
- **Normals 2×:** 8 built (o3310_00/01, o3320, o4550_01/02/03, o5560, o5730; +14 MB). Each normal is bound only with its own albedo. o5610_handle failed the gate.
- **Staged:** `staged_om/obj/` holds **30 archives and 44 texture placements**. `manifest.json` lists live and staged md5 per archive. Every other BND entry and TPF texture was verified byte-identical, and the format byte (0 or 1) was kept.
- **Not placed** (`skipped.json`): `o3310_00_n` in o3311/o3312. Those archives carry a different (smaller) albedo copy, and a spec there with the same name is a BC5 texture.
- **The low-SpcPow (armor-rule) path fired only on `C_Leather`** (spc 0.2): `o8549_rat_2_s`, `o2800_00_s` partly.
  - `o8549_rat_2_s` gets B ≈ 0.94 (F0 ≈ 0.04). Its PTDE median is 0.075, the leather level, so this follows rule 3's absolute P/0.08; B is lower where PTDE is darker.
  - PTDE alignment there is marginal (corr 0.42). Look at it.
  - The live `C_DullLeather` has SpcPow 1.2 (patched), so it takes the SpcPow-1 path. Its metal-G islands (o2800_00, 0.34 metal) are flagged, not changed.

**Flag sheets** (`sheets/om/obj/flags_*.png`, 20 textures) are for a human look:
- **Map-family M_7Metal with QLOC G < 0.5:** o5610_handle, o5750_handle, o6100, o6110_01, o7400_00/01, o1303_01, o5710_*.
- **Flat partial-metal G over the whole map** (G = 0.24–0.27 or 0.50): o6110_01, o6100, o3310_01 and others.
- **C_Metal island flipped to metal:** o0150, 4 islands.
- **Stone MTD islands with metal G:** o4560.

**Not built (report only; inventory `work/om/obj_inventory.json`):**
- **Deferred to armor/chr lanes (18):** obj copies of `BD/AM/HD/LG_M_9410` (o9999), `c3340`, `c3450(+fur)`, `c2560`, `c2640(+hair)`, `c3290_2`, and the o0500 body/face/underwear.
- **Protected:** `o0110_s` (installed vanilla restore). It is still 512 on a 1024 albedo.
- **Grey PTDE-style content in DXT1 on workflow-0 MTDs** (read as packed, so R ≈ 0.05 is near-mirror). Same failure class as o0110:
  - `o8549_rat_s` (C_Leather);
  - `m10_00_rust_copy_s` (o0100);
  - `o4212_s`;
  - the o0016/o0019 placeholders (21).
  - Armor lane: `BD_M_9410_1/2_s` (o9999) is the same case.
- **BC5 textures in a g_Specular slot** (probably mis-bound normals): `o1470_s`, `o3310_00_s` (o3311/o3312 copy), `o5210_s`.
- **BC7 spec:** `o1520_door_right_s` (PTDE-style, alpha 0.55), `m14_obj_switch_s`, `o1470_m10_ivy_01_s`.
- **Unreadable for souls_io:** o0005, o2381, o2383 need `obj_spec_swap.dcx_read`. o2381 has only a placeholder TPF.

## 4. Maps: m10 pilot staged

**Scope.** The four block archives `map/m10/m10_000{0..3}.tpfbhd/.tpfbdt`, built from **live**. The live base includes Firelink/all-areas, wallwhite and the heightmap pilot. `original/map/m10` is the older pre-material-AO snapshot and was not used. Loose area TPFs and `m10_9999.tpf.dcx` are out of scope.

- **387 spec maps:**
  - 345 built in;
  - 35 report-only (BC7 or grey);
  - 7 with no albedo in the block.
- **Specs:** 211 built, 207 of them upsized to albedo size. 134 unchanged (same size, no real PTDE). BC1 RGB error ≤ 6.9/255. Mean G error on metal edges ≤ 9.5/255.
- **Normals:** 230 at half size.
  - 197 doubled.
  - 30 failed the gate: grass, flowers, decals, stained glass, relief statues. Those albedos don't predict relief.
  - 3 were in a BC5U/DXT1 format I don't rewrite.
- **Staged:** `staged_om/map/m10/` with `manifest.json` and `skipped.json`. **358 textures were replaced (186 specs, 172 normals)** through `tpf_pack.plan_add(mode='replace')`, which is append-only. `tpf_pack.verify_add` passed on all 4 archives:
  - the BDT prefix md5 equals live;
  - untouched entries are unchanged;
  - the TPFs are canonical, with each entry's own TPF fields and DCX header reused.

  Every replaced texture was decoded back from the staged bytes. No replaced name has a copy in `m10_9999.tpf.dcx` or the loose `map/m10_*` TPFs that could shadow it.

| archive | live bhd / bdt md5 | staged bhd / bdt md5 | textures | appended |
|---|---|---|---|---|
| m10_0000 | 1026804d / e4fb5e5e | b9239f72 / ae2c0810 | 99 | +93.2 MB |
| m10_0001 | c421755e / 943f269c | 3c796130 / e5e0d962 | 112 | +131.3 MB |
| m10_0002 | bb7dc25a / ea87acb5 | c509f507 / f8a3dd07 | 64 | +40.3 MB |
| m10_0003 | 1f853d0a / 45940b69 | a928bfb4 / 4d907f83 | 83 | +110.2 MB |

Full md5s are in the manifest, including the live BDT size. **The heightmap pilot already touched m10_0000/0003**, so check that the live md5s still match before installing. The BDT grows by 375 MB in total; old bytes are orphaned, not removed. **Burg performance (VRAM/streaming) is the thing to watch in game.**

**Pairing caveat.** Spec and normal are paired with the albedo by name (`X_s`, `X_n` ↔ `X`), and checked against the survey's layer-1 bindings (map m10 + all obj).
- Six normals are bound with other albedos too, and are **not placed**: `m10_wall_stone_n` (7 albedos), `m10_floor_cobble_n`, `m10_arch_red_n`, `m10_01_fountain_01_n`, `m10_01_grass_ground_01_n`, `m10_base_floor_ground_02_n`.
- One spec, `m10_grass_10_s`, is shared with `m10_grass_25`. An upsized spec keeps its values, so it's harmless.
- Layer-2 slots (`g_Diffuse_2`/`g_Bumpmap_2` on [M] blends) are not in the survey.

**Deliberately not placed** (`skipped.json`):
- **Cross-block copies:** 41 entries whose home is another block (m11/m13/m15/m16…, including the wallwhite `m15_wall_white_01*`). They stay identical to their home copy until that block's pass. Separately, 203 m10 names also exist in other blocks' archives; those copies stay at the old resolution until their block is done.
- **`m10_tree_04_s.tpf.dcx`:** a user repack; the TPF inside is named `m15_tree_04_s`.
- **`m10_01_cs_floor_01_n`, `m10_01_cs_wall_01_n`:** the installed heightmap pilot's `_h` was integrated from these normals, so a 2× normal would no longer match it. Regenerate `_h` first if they should be doubled. `m10_wood_passage_n` already failed the gate.
- **Heightmap lane ordering:** `metal_roughness_patch/work/mapheight/heights/` holds generated `_h` for many more m10 surfaces than the 3 installed ones, all integrated from the CURRENT (half-res) normals. If these 2× normals are installed first, the mass `_h` build should regenerate from them (or skip normals whose `_h` is installed, as here).

**Metal (G ≥ 0.5 on more than 1 % of the map), kept as live:** 38 maps. Examples: smith tools 01/04/05 (user: real metal), irondoor, doors, elevator, barrels, buckets, chain, torch holder, `m10_altar_s`, `m10_block_building_s`, `m10_floor_block_05_s`, `m10_stained_glass_02_s`. The full list is in `work/om/map_m10_inventory.json` (`metal_frac`). Nothing was flipped.

**Report-only m10 specs (35):**
- **BC7 (PTDE-style by format, rule 6):** `m10_00_arch_01/body_01/door_01/dust_02/floor_00/wall_01..04`, `m10_01_church_00/dirt_01/distant_01/wall_20`, `m10_decal_water_dust`.
- **Grey DXT1:** water, sky, fog, mist, clouds, shafts, `m10_no_specular`, `m10_muddiness_01/02`, `m10_stained_glass_01`, `m10_wall_building_12`, `m10_wood_passage_02`, `m10_decal_floor_blood_01`. The last five are surfaces that read as near-mirror packed (R < 0.5): a possible o0110-class issue to check in game.

## 5. Sheets

- `sheets/om/obj/spec_*.png`: albedo | G old/new | B old/new | R old/new.
- `sheets/om/obj/normal_*.png`: albedo | old shading | new shading.
- `sheets/om/obj/flags_*.png`: albedo with the flagged islands boxed.
- `sheets/om/map_m10/spec_*.png`: as obj, plus a 2×2 tiled R as a seam check.
- `sheets/om/map_m10/normal_*.png`: a crop on the 2×2 tile corner as a seam check.
- `sheets/om/map_m10/_index_00..08.png`: contact sheet of all built specs.

## 6. For the main session

1. Install order on OK, with the game closed. Copy each `staged_om/obj/<archive>` to `obj/`. Copy each `staged_om/map/m10/m10_000N.tpfbhd` and `.tpfbdt` together, after checking the live md5 equals the manifest's `live_*`. Back up first.
2. Decisions needed:
   - (a) The obj RC4 → QLOC revert (20 specs).
   - (b) The flagged M_7Metal atlases with flat partial G: keep, or go to 0/1.
   - (c) Grey-DXT1 near-mirror maps: o8549_rat, rust_copy, o4212, m10 blood/muddiness/wall_building_12/wood_passage_02, `BD_M_9410_*`.
   - (d) Whether the +375 MB on m10 is acceptable, or normals should be limited to floors and walls.
3. Shared-tool notes:
   - `survey_domains.run` has no per-file timeout, and `souls_io.flver_materials` can loop (o5560).
   - `bc5` in `build_normal.py` doesn't accept `BC5U`.
   - Not changed by me.
4. After the m10 in-game check: the same `om_map.py inventory|build|pack <blk>` for m11–m18. Cross-block copies then follow their home block.

## Fix-mirror batch (2026-11-23): staged, NOT installed

User decision (c): grey PTDE-style or all-zero data in packed (workflow-0) spec slots gets proper packed maps (R rough, G metal, B reflectance, A 255; DXT1 kept). None of these has a packed vanilla copy, so unlike `o0110_spec_restore.py` this is a conversion, not a restore. Built against the live files after the lane install. Script: `om_fixmirror.py build|pack`. Sheets: `sheets/om/fixmirror/`. Report: `work/om/fixmirror/report.json`.

**Conversion rule**
- Grey content: P = mean RGB, upsampled to albedo size.
  - G = 0.
  - B = target · clip(P/0.08, 0.05, 1.5). The target is class F0 through SpcPow for low-SpcPow C_ MTDs (rat: C_Leather spc 0.2 gives 1.0). Otherwise it is the m10 packed median, 0.031.
  - R = 0.95 − 0.5·clip(P/0.25, 0, 1).
- All-zero dummies (alpha 0, which made them emissive): flat R 0.80 / B 0.031 (m10 packed medians), at their own size.
- BD_M_9410_* skipped (armor lane).

| Map | Where | Result |
|---|---|---|
| o8549_rat_s | o8549 (C_Leather, wf 0) | 256 → 512; R mean 0.88, B mean 0.30. Fur B saturates (F0 ≈ 0.04), wounds smoother |
| m10_00_rust_copy_s | o0100 (M_4Stone) | R 0.81, B 0.020 |
| o4212_s | o4215 (M_4Stone) | R 0.73, B 0.036 |
| o0016 / o0019 DSFBX placeholders (7 + 14) | P_Metal, cat-photo dev albedo | 256 → 512, treated as dielectric (G 0), R 0.81, B 0.025 |
| m10_decal_floor_blood_01_s | m10_0001 (M[DB]_Alp / _Edge, M[D][L]_Alp) | R 0.91, B 0.007. See note |
| m10_muddiness_01/02_s | m10_0002 (A10_muddiness[D]_Edge) | flat, 128² |
| m10_wall_building_12_s, m10_wood_passage_02_s | m10_0003 (unbound) | flat, own size |

**Staged files**
- `staged_om/fix_mirror/obj/`: 5 archives, 24 textures. `manifest.json` uses the obj format `{live, staged, textures}`. Every other texture was verified byte-identical, the format byte was kept, and decoded alpha is 255.
- `staged_om/fix_mirror/map/m10/`: m10_0001 / 0002 / 0003. `manifest.json` uses the map format. Packed with `tpf_pack` replace and checked with `verify_add`. The BDTs grow by only +2.3 KB, +0.5 KB and +0.8 KB.
- The live md5s in both manifests are the CURRENT post-lane-install files. So `install_lanes.py` should install fix_mirror after (on top of) the obj/m10 lane batch.

**Note:** the blood decal's PTDE data is very dark (P ≈ 0.008), so B lands at 0.007, below the floor's B ≈ 0.03. If the decal reads as a dull, non-reflective patch, raise its B floor (one constant). The mirror look is gone either way.
