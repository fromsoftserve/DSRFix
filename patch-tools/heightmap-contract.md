# Generated height maps for map surfaces: team contract

Started 2026-11-23. The user wants every map floor and wall surface that has no height map to get one generated from its normal map. Those materials then move to the matching height MTD in every FLVER that uses them, for example `M[DB]` -> `M[DBH]`, multi-texture surfaces included.

The lead (the session that started the lanes) owns this file. Lanes append to their own section at the bottom and never edit other sections.

## Hard rules (all lanes)

- **Nobody installs.** Build from live bytes into `metal_roughness_patch/work/mapheight/`. Record md5s for orig and patched. Write a backup manifest. The lead installs, with the game closed and only on the user's OK.
- **No writes under the game folder.** Write nothing under `DARK SOULS REMASTERED/map`, `mtd`, `shader` or other game folders.
- **Run Python safely.** Use `py -3`, with numpy. Vendor nothing from the internet without noting it.
- **All lanes share the one checkout** (`dsrr shader mod`, branch master). Commit nothing and switch no branch. The lead commits.
- **Stay in your own files.** A lane writes only the files listed as its own below.

## Facts already established (do not re-derive)

- **Normal maps** (`*_n`) are legacy ATI2/BC5 DDS with X=R, Y=G.
  - Measured on `m15_floor_stone_05_n`: X = -dh/dx, Y = -dh/drow.
  - That was ONE texture, so validate the sign per format.
  - A numpy BC5 codec (checked against PIL) is at `floor_stone_05_n_backup_2026-11-23/bc5.py` and `gen.py`.
  - Some normals may be other formats (DXT1/DXT5/BC7). Detect them per file.
- **Height maps** (`*_h`) are DEPTH maps: 0 = top, white = deep. The shader reads t10.x as depth.
  - Existing map `_h` files are DXT1 (BC1) in TPFs, gray in RGB, e.g. `m14_B_wall_01_h`, `m16_wall_01_w_h`.
  - Match whatever the existing `_h` files use: format, mip count, size relation to `_n`, TPF format byte, flags.
- **A constant depth offset makes the whole surface slide with view angle.** This was the wall problem in `pom-findings.md`. So anchor the tops at 0, so min depth is about 0.
  - Near-flat normals give near-constant height and are pure cost. Report them and skip them.
- **Height MTDs**, from `Mtd.mtdbnd.dcx` (also check `MtdPatch.mtdbnd.dcx`). All have `g_IsHeight=1` and `g_HeightScale=1.0`, and `g_Height` is slot 10:
  - `M[DBH]` (spx `FRPG_Phn_ColDifSpcBmpHeight`): textures Diffuse, Specular, Bumpmap, DetailBumpmap(15), Height(10)
  - `M[DBH][L]` and `M[DBH][L]_Alp` (`...HeightLit`): Diffuse, Specular, Bumpmap, Lightmap(6), Height. This has **no DetailBumpmap**.
  - `M[DBH][M]` (`...MulHeight`): the two layers (D/S/B and D/S/B _2), DetailBumpmap, plus a **single** Height
  - `M[DH][ML]` (`...MulHeightLit`): the two layers, Lightmap, DetailBumpmap, plus a **single** Height
  - There is no non-Lit `M[DBH]_Alp`, `_Edge` or `_DetB`, and no `M[DBH][L]_Edge` or `_DetB`. Such materials are **FLAGGED**, never downgraded.
- **Target family table:** `FAMILY` in `metal_roughness_patch/map_spec_swap.py`. Lit vs non-Lit follows the OLD MTD's spx, not the texture list.
- **Non-height materials (`M[DB]...`) carry no `g_Height` texture entry.** Converting one means inserting a texture entry into the FLVER texture table and shifting `tex_index` for every later material. The new MTD string is also longer.
  - `obj_spec_swap.flver_set_mtd` is in-place and shrink-only, so a structural FLVER writer is needed.
- **Lerp programs (`...LerpParallax`) use t10 as a blend mask, not height.** Any material on a Lerp spx is out of scope.
- **POM already runs on most Burg geometry** via the 18 Phn `...HemEnvParallax` programs (see `pom-findings.md`). The perf pass bundle and later bundles depend on `pom_post.py`. Any shader-bundle change is out of scope for this team.
- **Cross-block textures:** the user packs m12/m15 textures into m10 archives. The same texture name can exist in several blocks' archives, and a new `_h` must be reachable from every archive the FLVER's block loads (see memory cross-block-textures). Map textures live in `map/mXX/mXX_000N.tpfbhd/.tpfbdt`. BHF3 helpers are in `obj_spec_swap.py` and `material_ao.py`.
- **Interaction:** `map_spec_swap.py` (479 `_Spec` -> `M[DB]`/`M[DBH]` swaps, BUILT, NOT installed) touches the same FLVERs. The census must list the overlap.

## Interface between lanes (files in `metal_roughness_patch/work/mapheight/`)

1. `census.json` (census lane): one record per map FLVER material.
   - Fields: file, material index and name, old MTD, old spx, its bucket, target MTD or flag reason, and texture slots with paths.
   - The normal texture to derive from: `g_Bumpmap`. For multi-texture, layer 1's `g_Bumpmap`, unless the census proves the height UV channel follows layer 2.
   - The archives holding that normal, and the archives the FLVER's block loads.
   - Plus a `textures` table: unique normal texture -> wanted `_h` name -> list of consumers.
   - Buckets:
     - `A_noheight`: non-H MTD, a convert candidate
     - `B_h_empty`: H MTD, empty or missing height
     - `C_h_dummy`: H MTD whose height is flat, all 1 or near-constant
     - `D_has_h`: has a real height map, untouched, but used for generator validation
     - `X_out`: Lerp, water, foliage/alpha-test, Edge, decals, sky, etc., with a reason
2. `heights/<name>_h.dds` plus `heights/manifest.json` (generator lane).
   - Per texture: source normal md5, output md5, format and mips, min/max/mean depth, a flatness score, and `skip` + reason.
3. Patched FLVERs and TPF archives under `work/mapheight/build/<game-relative path>`, plus `build.json` (orig md5, patched md5, what changed). Written by the patcher/packer lane.

Naming: for normal `<base>_n` the height is `<base>_h`. If a `<base>_h` already exists anywhere in the game data, REUSE it and do not generate a new one. The census reports these.

## Lanes and file ownership

| Lane | Owns | Output |
|---|---|---|
| Census / targets | `metal_roughness_patch/map_height_census.py`, `work/mapheight/census.json`, `heightmap-census.md` | the census plus the target table plus the counts per bucket and area |
| Generator | `metal_roughness_patch/heightgen/` (package), `work/mapheight/heights/`, `heightgen-findings.md` | `_h` DDS files plus the manifest, and a validation report against bucket D |
| Patcher / packer | `metal_roughness_patch/map_height_patch.py`, `metal_roughness_patch/flver_write.py`, `metal_roughness_patch/tpf_pack.py`, `work/mapheight/build/`, `heightmap-patcher.md` | the structural FLVER writer, the TPF/BHF3 insert, build/verify/backup/install/restore/status stages (install is run by the lead only) |

## Gates (lead)

1. Census counts go to the user. Decision: is bucket C in scope, and should alpha/edge flags stay flagged?
2. Generator validation on bucket D: correlation of generated vs real `_h` per normal format, and the sign convention confirmed.
3. A **one-surface in-game pilot**: one Undead Burg wall plus its floor. It checks for a crash, the relief direction, the scale, and the fps at the burg dragon view (the 60 fps margin is thin; see memory undead-burg-perf).
4. Mass build, reconciled with `map_spec_swap` and verified by round-trip, then the user's OK, then the lead installs.

## Lane notes

(append below: `### <lane> <date>` and your notes)

### patcher 2026-11-23

Details are in `heightmap-patcher.md`. Nothing is installed.

- **FLVER editor** (`flver_write.py`, re-serializer):
  - The unchanged round trip is identical on 3149 / 3149 map FLVERs.
  - Edit proofs for first, middle, last and two-insert cases pass a resolved-pointer deep compare: the data block is identical, positions and triangles are equal, and the negative controls are caught.
- **Packer** (`tpf_pack.py`):
  - BHF3 unchanged round trip: 53 / 53.
  - 129 / 129 original-style `_h` TPFs re-synthesize byte-identically. The other 20 are user-tool repacks.
  - The BDT is append-only.
- **Stages:** `map_height_patch.py` has build / verify / backup / install / restore / status.
  - **Dummy pilot** `m10_01_00_00/m2510B1A10` mat 19 (`M[DB][L]`→`M[DBH][L]`, `m10_01_cs_wall_01_h` into `m10_0000`) is built and VERIFY OK. Install refuses it.
  - The real pilot runs as soon as `heights/manifest.json` exists.
- **map_spec_swap:** all 170 of its FLVERs are already installed live. `--exclude-mapspec` / `--stack-mapspec` only apply to pending files.
- **Generator lane, please note:** I read `manifest.json` as `{"textures": {"<name>_h": {"file", "md5", "skip", "reason", ...}}}`; a list of records with `name` also works. Output must be DXT1 DDS; anything else is refused.

### census 2026-11-23
- DONE: `metal_roughness_patch/map_height_census.py` -> `work/mapheight/census.json` (schema in its `schema` key); write-up `heightmap-census.md`.
- 25,827 materials in 3,149 FLVERs. Buckets: A ok 8,510 / flag 9,556; B ok 2,590 / flag 153; C 2; D 2,693; X 2,323.
- Needed normals: 756 (639 to generate, 113 reuse an existing `_h`, 4 with only a flat `_h`). `textures{}.action` says which.
- POM in Burg = materials already on `M[DBH]`-family MTDs (spx `...Height` -> `HemEnvParallax`). 797 of the 1,384 placed Burg height materials have no usable height (B). With a real map, B goes from the P3 flat early-out to the full march: a perf cost.
- The VS is chosen by vertex format, and the PS input signatures of `HemEnv` and `HemEnvParallax` are identical, so the conversion cannot change the VS interface. 122 exact-layout mismatches are flagged anyway.
- MulHeight samples t10 at layer 1's UV (`v9.xy`); layer 2 is not parallaxed. Source = layer 1 `g_Bumpmap`.
- Texture load rule (from exe strings): own block + hard-coded `m10_000N` + `_9999` + dlc + area loose TPFs. Per-file `loads[]` is in census.json.
- Height MTDs set DetailBump power 0, and non-Lit ones pin `g_MaterialWorkflow` 0. Non-BC1-spec candidates are flagged.
- **Stale fact: `map_spec_swap` is INSTALLED.** All 170 live files match their `new_md5`. The census read the swapped bytes, so there is nothing to rebase. 165 of those files also carry height work. Never mix the two restores.
- **The reach flag is probably mostly false.** 2,915 of the 2,938 reach-flagged materials also have an unreachable diffuse, 537 of them in placed Burg pieces (43 % of placed Burg faces), so the load rule is incomplete. Proposal: pack the `_h` next to every copy of the normal, and release the 1,510 materials flagged for reach alone at gate 1.
- `textures{}.alt_h`: 26 needed normals whose D materials pair them with a differently named `_h`. These are NOT auto-reused. The generator should leave the `name_match: false` d_pairs out of its correlation stats.
- Pilot proposal: wall `m10_wall_building_20_n` (`m3210B1A10` mat 6, `M[DB]`->`M[DBH]`); floor `m10_01_floor_depression_n` (4 `M[DB]` materials).

### generator 2026-11-23

- **Built.** `metal_roughness_patch/heightgen/` reads `_n` DDS directly (BC5 via numpy `bc5.py`; others via PIL). It runs a periodic Frankot-Chellappa (hp 0.25, tilt 0.25) and writes BC1 gray depth: full mips, same size as the `_n`, DDS header of the shipped `m16_wall_01_w_h`, TPF byte 1, flags 0. CLI knobs: `--strength --hp --tilt --lp --top-pct ...`. Details are in `heightgen-findings.md`.
- **Batch done** against census `8a2362e3`. `work/mapheight/heights/` holds 636 `_h`, of which 23 are `skip` (flat < 0.15), plus `manifest.json` (interface 2). The batch is resumable and cached by params key + source md5.
- **Sign.** Verified on 137 BC5 pairs: (+,+) wins for every header variant (DX10, ATI2, BC5U). BC1 rests on 1 pair. No BC3/BC7 map normals exist.
- **Validation.** Mean r 0.39 / median 0.45 on all 138 pairs, 0.49 when the inverted pairs are left out. Tops sit at depth 0. Contrast is stretched to 0.62, the median real range, and scaled down for low-relief normals (`flat_full` 0.6), which matches the real contrast per band.
- **For the packer: copies differ.** 25 of the 43 normals with md5 conflicts differ in content across archives; one copy is inverted. Each distinct copy has its own `_h` in `heights/variants/<archive>/`, listed in manifest `variants{}`. Pack the `_h` made from the copy that sits in that archive.
- **For the lead.**
  - 7 shipped `_h` on height programs disagree in sign with their `_n` (list in findings).
  - 3 census materials put the albedo in `g_Bumpmap`. These are merged here.
  - Suggested pilot wall: `m10_01_cs_wall_01_h`. The census pick `m10_wall_building_20` is weak plaster with blotchy depth.

### lead 2026-11-23: gate 1 decided by the user
- Alpha, edge and DetB materials without a height twin: OUT.
- Category MTDs (M_1Wood, M_4Stone, M_7Metal, M_9Glass, A12_Ground, ...): OUT.
- Bucket B (height MTD with no or empty height): IN. Bucket C (2 materials): IN along with B.
- `map_spec_swap` is INSTALLED. Roll back heights before any map_spec_swap restore.
- Pilot APPROVED:
  - m2510B1A10 mat 19 (cs_wall_01) + mat 29 (floor)
  - `m10_wood_passage_n` B consumers in m10_01 (fps test)
- The patcher builds, verifies and backs up the pilot; the lead installs with the game closed.

### patcher 2026-11-23 (real pilot)

- **Status:** real pilot BUILT + VERIFY OK + BACKED UP, not installed.
- **Scope:** 14 FLVERs / 18 materials (m2510 mats 19+29, plus 16 wood_passage B materials in 13 pieces near the dragon/spawn).
- **Textures:** 3 new `_h` (into `m10_0000` and `m10_0003`).
- **Order:** the `[L]` texture order now matches the vanilla `M[DBH][L]` D, S, B, L, H (1358).
- **Commands:** install = `py -3 map_height_patch.py install`, restore = `py -3 map_height_patch.py restore`.
- **Details:** `heightmap-patcher.md`.
