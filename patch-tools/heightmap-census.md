# Height-map census (census / targets lane)

2026-11-23. Read-only. Script: `metal_roughness_patch/map_height_census.py` (about 30 s). Output: `metal_roughness_patch/work/mapheight/census.json` (32 MB, compact; the `schema` key documents every field). Nothing was installed, nothing was written under the game folder, and nothing was committed.

## Summary

- **25,827 materials** in **3,149** map FLVERs (`map/mXX_YY_ZZ_WW/*.flver.dcx`, the files DSR loads).

  | Bucket | ok | flagged | Faces (k, ok) | What it needs |
  |---|---|---|---|---|
  | `A_noheight` (convert candidate) | **8,510** | 9,556 | 28,116 | MTD switch to the height twin, a new `g_Height` texture entry, and a `_h` |
  | `B_h_empty` (height MTD, no usable height) | **2,590** | 153 | 5,614 | a `_h`, and a texture entry when the slot is missing. **No MTD change.** |
  | `C_h_dummy` (height map is flat) | **2** | 0 | 0.3 | a replacement `_h`, or leave as is |
  | `D_has_h` (real height map) | 2,693 | n/a | 3,317 | nothing; this is the generator's ground truth |
  | `X_out` | 2,323 | n/a | 11,678 | out of scope: foliage, ivy, water, snow, NormalToAlpha, ColDif/Sfx, fx/sky names, no normal |

  Face counts come from the first face set of each mesh, so treat them as relative weights, not exact triangle counts.
- **Normals needed by the ok A/B/C materials: 756 unique.**
  - **639 to generate.**
  - **113 can reuse an existing `<base>_h` from the archives** (it is already used by D materials on the same normal), covering 2,617 A and 842 B materials.
  - 4 have only a flat `_h` (`reuse?flat`).
- **B is mostly a texture-reference job, not a conversion.** 1,847 ok B materials have no `g_Height` slot at all, 643 have an empty path, and 100 point at a `_h` their block can't load.
- **Flag reasons.** A material can carry several reasons. Counting every reason a material has:
  - 4,341 are category MTDs whose params would change (`M_1Wood`, `M_4Stone`, `M_7Metal`, `M_9Glass`, `A12_Ground`, ...)
  - 3,668 have no height variant: non-Lit `_Alp`, `_Edge` and `_DetB`
  - 2,938 have their normal only in another block's archives
  - 603 would change workflow
  - 170 have a vertex layout mismatch
  - 17 have detail-bump problems

  Counting materials flagged for one reason only: 3,198 variant, 2,858 params, 1,510 reach.
- **The reach flag is probably mostly false.** For 2,915 of the 2,938 reach-flagged materials, `g_Diffuse` is also unreachable under the load rule, and 1,128 of those are in MSB-placed pieces. In Burg alone that is 537 materials, about 43 % of placed Burg faces. If the rule were complete, those pieces would render flat white. So the load rule found in the exe is incomplete; most likely neighbouring areas' archives stay resident. See Q5.
- **Pilot proposal (Undead Burg, m10_01):** see section 7.
  - Wall: `m10_wall_building_20_n` on `map/m10_01_00_00/m3210B1A10.flver.dcx` material 6 (`M[DB]` -> `M[DBH]`).
  - Floor: `m10_01_floor_depression_n` (4 `M[DB]` materials).

## Rules the census applied

- **Family** comes from the OLD MTD's spx (`FAMILY` in `map_spec_swap.py`); the pass suffix comes from the name via `pass_suffix`. The target is the height MTD of that family plus that suffix. When that MTD doesn't exist, the material is FLAGGED and never downgraded.
- **Param diff for every old -> target pair.** Every canonical pair (`M[DB]`->`M[DBH]`, `[L]`, `[M]`, `[ML]`, `[L]_Alp`) differs only in `g_IsHeight`, `g_HeightScale`, `g_IsDepthWriteTrans`, `g_MaxPntLitNum` and `g_DetailBump_*` (plus `g_MaterialWorkflow` for non-Lit targets), so those are accepted. Any other param change (SpecularPower, EnvSpcSlotNo, DiffuseMapColorPower, ShadowPowMul, TexScroll) FLAGS the material. That is what flags the category MTDs.
- **Workflow.** Non-Lit `M[DBH]` and `M[DBH][M]` pin `g_MaterialWorkflow=0` (packed). `M[DB]` has no such param, so the engine decides by spec format (BC1 means packed, BC7 means PTDE; see `material-ao-findings.md`). A material with a non-BC1 spec is FLAGGED (72). An explicit `g_MaterialWorkflow 1` that would change is also FLAGGED (531).
- **Detail bump.** Every height MTD sets `g_DetailBump_BumpPower=0` and `g_DetailBump_UVScale=0,0`.
  - A target without a `g_DetailBumpmap` slot (`M[DBH][L]`) when the FLVER has a detail texture: FLAGGED (16).
  - An old MTD with a non-zero power: FLAGGED (1).
  - The old MTD leaves the power to the engine default: caution only (6).
- **Normal source:** layer 1's `g_Bumpmap`; see Q3. When the normal is not in any archive the FLVER's block loads, the material is FLAGGED.
- **Vertex layout:** each candidate mesh's exact layout must appear among the meshes already on the target MTD, and the mesh must have a tangent. Otherwise it is FLAGGED; see Q2.
- **Wanted height name:** `<base>_n` -> `<base>_h`. 25 normals don't end in `_n` and are marked as a caution.
- **Flatness of an existing `_h`** is measured from the BC1/BC3/BC4/BC5 block endpoints of the top mip: the min, max, mean, and p98-p2 of the endpoints.
  - `constant`: max-min < 0.03
  - `near`: p98-p2 < 0.06
  - BC7 is not measured (one map, `m12_dlc_b_wll_03_h`).

## Q1. Why does POM already run on most Burg geometry?

**Because a large share of Burg's map pieces already use height MTDs. `g_ParallaxScale` has nothing to do with it.**

- The engine keeps a table of spx names (strings in `DarkSoulsRemastered.exe`, for example `FRPG_Phn_ColDifSpcBmpHeight`, `...HeightLit`, `...MulHeight`, `...MulHeightLit`). It builds program names from format strings such as `FRPG_Phn_%s_HemEnvParallax` and `FRPG_Phn_%s_HemEnvLerpParallax`.
- The four `...Height` spx are the MTDs `M[DBH]`, `M[DBH][L]` (+`_Alp`), `M[DBH][M]` and `M[DH][ML]`. All of them have `g_IsHeight=1` and `g_HeightScale=1.0`. They render with the 18 `...HemEnvParallax` programs.
- The non-height spx (`M[DB]`, `M[DB][L]`, ...) render with plain `HemEnv`.
  - This is inferred from the tables and the in-game tint, not traced in code.
  - Supporting evidence: `m10_01_barrel_01_n` is used both by `M[DBH]` no-slot pieces and by `M[DB]` pieces, which matches the tint's "barrels magenta, some buckets other programs".
- The 12 Snow MTDs with `g_ParallaxScale` use the separate `FRPG_Snow*` family, which never reads ParallaxParams. That was a red herring.
- What feeds `gFC_ParallaxParams.x` (cb0[82]) is most likely `g_HeightScale` times an engine constant. That is inferred and not traced in code.

MSB-placed Burg pieces (m10_01), share of first-face-set faces:

| spx | Materials | Faces |
|---|---|---|
| `...BmpLit` (non-H) | 649 | 42.3 % |
| `...BmpHeight` | 1,171 | 23.2 % |
| `...Bmp` (non-H) | 680 | 13.7 % |
| Foliage (both) | 175 | 11.5 % |
| `...BmpMulHeight` | 144 | 5.0 % |
| `...BmpHeightLit` | 69 | 1.3 % |
| everything else | 114 | 3 % |

So **29.5 % of placed Burg faces, from 1,384 materials, already run POM.** Of those height materials:

- Only **574 have a real height map** (D, 5.8 % of faces).
- **797 are B**: 544 with no `g_Height` slot, 234 with an empty path, 19 with an unresolvable path (23 % of faces).

The routing tint (all magenta) was taken around the bonfire, where the visible walls and floors are largely these height-MTD pieces. The far and backdrop pieces are mostly the non-H Lit family.

**What a B material samples today.** It has no texture entry, so t10 gets whatever the engine binds for a missing texture. The in-game height view showed stairs and rubble near 1 and barrels at exactly 1, which fits a white or near-white default. That cannot be proven from the files.

**What the conversion actually changes:**

1. **B (2,590 ok)** keeps its MTD and program, and gets a real t10.
   - Visually: relief appears, and the constant-depth UV slide ends.
   - **Perf:** the installed POM perf pass skips flat-deep maps (P3: `min(h0, mip16 mean) >= 0.98`). Today these materials probably cost 1–2 samples, and with a real map they pay the full march.
   - So B is not free. It is the biggest perf lever in Burg (13 % of placed Burg faces are B ok).
2. **A (8,510 ok)** moves from `HemEnv` to `HemEnvParallax`. That adds the march, plus a t10 texture slot and an MTD switch. The detail bump is disabled (power 0) and non-Lit materials are pinned to packed workflow (only BC1-spec materials were let through).
3. **113 normals already have a `_h` in the archives.** For those, B and A only need the existing texture referenced, with no generation. That covers 3,459 materials, among them the Burg staples: `m10_wall_stone`, `m10_wall_building_01..17`, `m10_roof_*`, `m10_floor_block(_03)`, `m10_stair` and `m10_stair_bridge`.
4. Lerp: no material uses a Lerp spx.
   - `...HemEnvLerpParallax` is an engine-side variant from the same format-string table, chosen at runtime, not by the MTD. In `FRPG_Phn_DifSpcBmp______Csd_HemEnvLerpParallax` t10 is sampled once at UV0 (`.xy`) and `gFC_ParallaxParams` is unused.
   - If the engine ever picks that variant for a height material, t10 is read as a non-height map. That risk exists today for every D material and does not get worse with conversion.

## Q2. Vertex layouts: do the `M[DB]` meshes match the `M[DBH]` meshes?

**The interface can't change, so the crash risk is low.**

- **The vertex shader is chosen by vertex format, not by MTD.** The vpo names are `FRPG_Phn_PIN[T][T]_D[D][L]_{Non,Sdw,Dep,Vel}`: P(os), I(ndex), W(eight), N(ormal), T(angent)/TT, plus UV count and lightmap. No vpo has Height or Parallax in its name.
- **The pixel-shader input signatures of `HemEnv` and `HemEnvParallax` are identical** for all four families checked (`DifSpcBmp______Csd`, `___LitCsd`, `Mul___Csd`, `MulLitCsd`, plus the `__________` variant). Same TEXCOORD set, same registers.
- Switching `M[DB]` to `M[DBH]` therefore keeps the same VS and the same VS->PS interface. Only the PS body changes, and it reads the tangent frame (v5/v6) that the non-Parallax Bmp program already uses.
- The foliage route that crashed changed the spx family to `FRPG_Foliage_*`, with a different program set. This conversion stays inside `FRPG_Phn_ColDifSpcBmp*`.

**Exact layout check anyway.**

- **Reference:** every mesh already on each height MTD (B/C/D), with its buffer layout as (semantic, index, type) per member.
  - `M[DBH]`: `pos,bi,nrm,tan,col` plus `uv0` as a single UV (0x15, 1,832 meshes) or a UV pair (0x16, 1,367 meshes).
  - `M[DBH][L]`: `pos,bi,nrm,tan,col,uv0 pair`.
  - `[M]` / `[ML]`: additionally `bitan` plus a second UV member.
- **All 8,000 ok candidates that have meshes match exactly.** 510 more ok materials have no mesh.
- **170 A materials don't match, and they are FLAGGED.** For 90 of them the layout is the only reason. They fall into three groups:
  - meshes with no tangent: `M[D]` / `M[D]_Edge` in m8101B2 (m10/m12/m14) and m8300B0A18
  - layouts with four `uv0:16` members, plus bone weights (the m8000B2 sky domes, `m3410B1A15`, Duke's `m3400/m3410B1A17`)
  - type-only differences: `m4580B1` (normal stored as type 0x10, bone index 0x2f), `m0002b1a10` mat 1, `m2750B0A10`
- The 510 meshless ok A materials (zero faces) have no layout to check. Converting them is harmless and pointless.

| file | layout note | other flags too | materials (index MTD) |
|---|---|---|---|
| m10_01_00_00/m0002b1a10.flver.dcx | types differ from every m[dbh][l]_alp.mtd mesh | no | 1 M[DB][L]_Alp.mtd |
| m10_01_00_00/m2750B0A10.flver.dcx | semantics not seen on m[dh][ml].mtd | no | 6 M[DB][ML].mtd |
| m10_01_00_00/m2750B0A10.flver.dcx | semantics not seen on m[dh][ml].mtd | yes | 1 M[DB][ML].mtd, 2 M[DB][ML].mtd, 10 M[DB][ML].mtd |
| m10_01_00_00/m2750B0A10.flver.dcx | types differ from every m[dbh][l]_alp.mtd mesh | yes | 4 M[DB][L]_Alp.mtd |
| m10_01_00_00/m8101B2A10.flver.dcx | mesh without tangent | no | 0 M[D].mtd, 1 M[D].mtd, 2 M[D].mtd, 4 M[D].mtd, 5 M[D].mtd, 6 M[D].mtd, 7 M[D].mtd, 8 M[D].mtd, 9 M[D].mtd, 10 M[D].mtd |
| m10_01_00_00/m9992B1A10.flver.dcx | semantics not seen on m[dbh].mtd | yes | 0 P_Metal[DSB].mtd, 1 P_Metal[DSB].mtd, 2 P_Metal[DSB].mtd, 3 P_Metal[DSB].mtd, 4 P_Metal[DSB].mtd, 5 P_Metal[DSB].mtd, 6 P_Metal[DSB].mtd |
| m12_00_00_00/m8101B2a12.flver.dcx | mesh without tangent | no | 0 M[D].mtd, 1 M[D].mtd, 2 M[D].mtd, 4 M[D].mtd, 5 M[D].mtd, 6 M[D].mtd, 7 M[D].mtd, 8 M[D].mtd, 9 M[D].mtd, 10 M[D].mtd |
| m12_01_00_00/m4580B1.flver.dcx | types differ from every m[dbh][l].mtd mesh | no | 4 M[DB][L].mtd, 5 M[DB][L].mtd, 8 M[DB][L].mtd, 11 M[DB][L].mtd |
| m12_01_00_00/m4580B1.flver.dcx | types differ from every m[dbh][l]_alp.mtd mesh | no | 1 M[DB][L]_Alp.mtd |
| m13_02_00_00/m4310B2A13.flver.dcx | semantics not seen on m[dh][ml].mtd | yes | 0 M_9Glass[DSB][ML].mtd |
| m14_00_00_00/m8000B2A14.flver.dcx | semantics not seen on m[dbh].mtd | no | 0 M[D].mtd, 1 M[D].mtd, 2 M[D].mtd, 3 M[D].mtd, 4 M[D].mtd, 5 M[D].mtd, 6 M[D].mtd, 7 M[D].mtd, 8 M[D].mtd, 9 M[D].mtd, 10 M[D].mtd, 11 M[D].mtd, 12 M[D].mtd, 13 M[D].mtd, 16 M[DB].mtd, 17 M[DB].mtd |
| m14_00_00_00/m8101B2A14.flver.dcx | mesh without tangent | no | 0 M[D].mtd, 1 M[D].mtd, 2 M[D].mtd, 4 M[D].mtd, 5 M[D].mtd, 6 M[D].mtd, 7 M[D].mtd, 8 M[D].mtd, 9 M[D].mtd, 10 M[D].mtd |
| m15_00_00_00/m8000B2A15.flver.dcx | semantics not seen on m[dbh].mtd | no | 0 M[D].mtd, 1 M[D].mtd, 2 M[D].mtd, 3 M[D].mtd, 4 M[D].mtd, 5 M[D].mtd, 6 M[D].mtd, 7 M[D].mtd, 8 M[D].mtd, 9 M[D].mtd, 10 M[D].mtd, 11 M[D].mtd, 12 M[D].mtd, 13 M[D].mtd, 16 M[DB].mtd, 17 M[DB].mtd |
| m15_00_00_00/m9992B1A15.flver.dcx | semantics not seen on m[dbh].mtd | yes | 0 P_Metal[DSB].mtd, 1 P_Metal[DSB].mtd, 2 P_Metal[DSB].mtd, 3 P_Metal[DSB].mtd, 4 P_Metal[DSB].mtd, 5 P_Metal[DSB].mtd, 6 P_Metal[DSB].mtd |
| m15_01_00_00/m3410B1A15.flver.dcx | semantics not seen on m[dbh].mtd | no | 0 M[DB].mtd, 2 M[DB].mtd, 3 M[DB].mtd, 4 M[DB].mtd, 5 M[DB].mtd, 7 M[DB].mtd, 8 M[DB].mtd, 9 M[DB].mtd, 10 M[DB].mtd, 11 M[DB].mtd, 15 M[DB].mtd, 16 M[DB].mtd, 19 M[DB].mtd, 20 M[DB].mtd |
| m15_01_00_00/m3410B1A15.flver.dcx | semantics not seen on m[dbh].mtd | yes | 1 M_4Stone[DSB].mtd, 6 M[DB].mtd, 12 M_4Stone[DSB].mtd, 13 M_1Wood[DSB].mtd, 14 M_7Metal[DSB].mtd, 17 M[DB].mtd, 18 M[DB].mtd |
| m16_00_00_00/m0201B0A16.flver.dcx | semantics not seen on m[dbh].mtd | no | 0 M[D].mtd |
| m17_00_00_00/m3400B1A17.flver.dcx | semantics not seen on m[dbh][l].mtd | no | 0 M[D][L].mtd |
| m17_00_00_00/m3400B1A17.flver.dcx | semantics not seen on m[dbh][l].mtd | yes | 1 M_4Stone[DS][L].mtd, 2 M_4Stone[DS][L].mtd, 3 M_4Stone[DS][L].mtd, 4 M[D][L].mtd, 5 M_4Stone[DS][L].mtd, 6 M[D][L].mtd, 7 M[DB][L].mtd, 8 M[DB][L].mtd, 9 M[DB][L].mtd, 10 M_4Stone[DS][L].mtd, 11 M_4Stone[DSB][L].mtd, 12 M_4Stone[DSB][L].mtd, 14 M[DB][L].mtd, 15 M[DB][L].mtd, 16 M[DB][L].mtd, 17 M_4Stone[DS][L].mtd, 18 M[DB][L].mtd, 19 M[DB][L].mtd, 20 M[DB][L].mtd, 21 M[D][L].mtd |
| m17_00_00_00/m3410B1A17.flver.dcx | semantics not seen on m[dbh].mtd | yes | 6 C[D].mtd, 17 C[D].mtd, 18 C[D].mtd |
| m17_00_00_00/m3410B1A17.flver.dcx | semantics not seen on m[dbh][l].mtd | no | 0 M[D][L].mtd |
| m17_00_00_00/m3410B1A17.flver.dcx | semantics not seen on m[dbh][l].mtd | yes | 1 M_4Stone[DS][L].mtd, 2 M[D][L].mtd, 3 M[D][L].mtd, 4 M[D][L].mtd, 5 M[D][L].mtd, 7 M[DB][L].mtd, 8 M[DB][L].mtd, 9 M[DB][L].mtd, 10 M[D][L].mtd, 11 M[D][L].mtd, 12 M_4Stone[DS][L].mtd, 13 M_1Wood[DSB][L].mtd, 14 M_7Metal[DS][L].mtd, 15 M[DB][L].mtd, 16 M[D][L].mtd, 19 M[D][L].mtd, 20 M[D][L].mtd |
| m17_00_00_00/m7170B1A17.flver.dcx | mesh without tangent | yes | 4 M[D]_Edge.mtd |
| m18_00_00_00/m8300B0A18.flver.dcx | mesh without tangent | no | 18 M[D].mtd, 19 M[D].mtd, 31 M[D].mtd, 32 M[D].mtd |
| m18_00_00_00/m8300B0A18.flver.dcx | mesh without tangent | yes | 0 M[D]_Edge.mtd, 11 M[D]_Edge.mtd, 12 M[D]_Edge.mtd, 14 M[D]_Edge.mtd, 15 M[D]_Edge.mtd, 16 M[D]_Edge.mtd, 25 M[D]_Edge.mtd, 26 M[D]_Edge.mtd, 27 M[D]_Edge.mtd, 29 M[D]_Edge.mtd, 43 M[D]_Edge.mtd, 44 M[D]_Edge.mtd, 46 M[D]_Edge.mtd |

## Q3. Multi-texture: which UV does t10 use?

From the vanilla `original/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, disassembled with `patch_shaders.disassemble`:

- `FRPG_Phn_DifSpcBmpMul___Csd_HemEnvParallax`: t10 (POM height) is sampled at **`v9.xy`** (TEXCOORD6.xy), which is **layer 1's UV**. The march result `r1.xy` then feeds `t0` (Diffuse) and `t2` (Bumpmap). Layer 2 (`t3` Diffuse_2, `t5` Bumpmap_2, `t4` Specular_2) is sampled at **`v9.zw`** with no parallax offset, and is blended by `v8.w` (vertex colour alpha).
- `FRPG_Phn_DifSpcBmpMulLitCsd_HemEnvParallax`: same, t10 at `v9.xy`. The lightmap t6 is at `v10.xy` (TEXCOORD7) and the detail bump t15 follows the parallaxed UV.
- All six Mul Parallax variants were checked: `Mul___` and `MulLit` × `Csd`, `Sdw`, `____`.
  - t10 and t0 use the `.xy` half of the layer UV register.
  - t3 and t5 use the `.zw` half.
  - The register is `v9`, or `v10` in the Sdw variants.
- The single-layer programs (`DifSpcBmp______Csd`, `DifSpcBmp___LitCsd`) sample t10 at `v7.xy`, the same UV as t0/t2.

**So layer 1's `g_Bumpmap` is the right source.** Relief only moves layer 1. Where layer 2 dominates (vertex alpha toward layer 2), the surface does not shift at all, while the march still runs on layer 1's height. This is a side effect of the vanilla shader that shader-bundle work could address; that is out of scope for this team. The census therefore always derives from layer 1 (`normal` field).

## Q4. Bucket D ground truth and existing unreferenced `_h`

- **160 unique `_n`/`_h` pairs** are in use, all listed below.
- Normals:
  - BC5 (DX10, TPF format byte 36) for 966 unique normals overall, legacy ATI2 for 70, BC5U for 9.
  - Only 2 are BC7 and 2 are DXT1.
- Existing `_h` files:
  - 156 of the 160 are **DXT1** with **TPF format byte 1** (19 use byte 0). The exceptions are one BC5, one BC7 (`m12_dlc_b_wll_03_h`) and one uncompressed RGBA32 dummy.
  - `_h` size relative to `_n`: equal 77, double 52, half 17, quadruple 9, quarter 3. Most are equal to or larger than the normal, so the generator should default to the normal's size.
- **Anchoring.** Many real maps are not anchored at 0. `dmin` is the block-endpoint minimum, so it is a lower bound:
  - `m10_staircase_h` min 0.54, mean 0.98
  - `m13_N_floor_00_h` 0.54 / 0.96
  - `m15_wall_stone_0x_h` 0.64 / 0.8
  - `m15_wall_roomwall_12_h` 0.92 / 0.98, which is bucket C

  These are the "constant depth slide" surfaces from `pom-findings.md`. When such a map is reused, it brings its slide with it.
- Of the 125 distinct real maps, only 2 have a mean depth of 0.95 or more (`m10_staircase_h`, `m13_n_floor_00_h`), and 10 have a block-endpoint min of 0.3 or more. **Bucket C is small even with a looser threshold.** The "solid near 1" surfaces seen in game are B (no texture bound), not dummy maps.
- **Mismatched names, so don't use them blindly as ground truth.** Some D materials pair a normal with a differently named `_h`, for example `m19_B_wall_02_n` with `m19_b_floor_01_h`, or `m10_base_stair_n` with `m10_base_floor_ground_02_h`.
  - These are often another texture's height, so the census does **not** reuse them automatically. They are recorded as `alt_h` in `textures{}`.
  - The generator lane should leave the mismatched pairs (`*` below) out of its correlation stats.
  - 26 needed normals have an `alt_h`: `m19_B_wall_02_n` (m19_b_floor_01_h, m19_b_wall_01_h, m19_wall_11_h), `m19_B_wall_01_anC_n` (m19_b_wall_01_h), `m19_B_wall_05_n` (m19_b_wall_01_h, m19_b_floor_01_h), `m19_B_wall_07_n` (m19_b_wall_08_h, m19_wall_11_h, m19_b_floor_04_h, m19_b_wall_01_h), `m10_base_stair_n` (m10_base_floor_ground_02_h), `m11_wall_stone_n` (m11_wall_stone_snow_h, m11_wall_stone_snow_02_h), `m10_01_cliff_01_n` (m10_cliff_01_h), `m14_egg_n` (m14_n_wall_10_h), `m14_N_wall_14_n` (m14_n_wall_10_h), `m10_base_floor_ground_02_n` (m10_base_floor_ground_02_h, m10_base_floor_ground_01_h), `m10_base_section_n` (m10_base_floor_ground_02_h), `m15_wall_stone_01_n` (m15_wall_stone_00_h), `m15_roof_01_n` (m15_roof_00_h), `m15_floor_bridge_02_n` (m15_floor_bridge_01_h), `m12_dlc_B_root_00_n` (m12_dlc_b_wll_03_h), `m12_dlc_N_wall_01_n` (m12_00_wall_01_h), `m13_B_wall_00_n` (m13_B_wall_02_h), `m14_B_wall_15_n` (m14_B_wall_05_h), `m14_B_wall_07_n` (m14_b_wall_00_h), `m14_B_wall_76_n` (m14_b_wall_01_h), `m14_B_wall_56_n` (m14_n_wall_13_h), `m14_B_wall_57_n` (m14_n_wall_13_h), `m15_room_floor_02_n` (m15_room_floor_03_h), `m16_floor_ground_00_n` (m16_floor_ground_01_h), `m19_ground_10_snow_n` (m19_ground_10_h), `m19_ground_11_n` (m19_ground_10_h).
- `*` after a name means the material's `_h` is not named `<normal base>_h`.

| normal | fmt | size | mips | _h | fmt (tpf byte) | size | mips | depth min/mean/max | uses | archive |
|---|---|---|---|---|---|---|---|---|---|---|
| m10_floor_cobble_n | ATI2 | 1024x1024 | 11 | m10_floor_cobble_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.788/1.0 | 160 | map/m10/m10_0001.tpfbhd |
| m10_stair_n | ATI2 | 2048x2048 | 12 | m10_stair_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.5/1.0 | 10 | map/m10/m10_0003.tpfbhd |
| m10_cliff_01_n | BC5 | 4096x4096 | 13 | m10_cliff_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.503/1.0 | 7 | map/m10/m10_0001.tpfbhd |
| m10_cliff_01_n | BC5 | 4096x4096 | 13 | m10_base_floor_ground_02_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.658/1.0 | 2 | map/m10/m10_9999.tpf.dcx |
| m10_wall_stone_n | BC5 | 1024x1024 | 11 | m10_wall_stone_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.398/1.0 | 334 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_01_n | BC5U | 2048x2048 | 12 | m10_wall_building_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.348/1.0 | 304 | map/m10/m10_0003.tpfbhd |
| m10_roof_01_n | BC5 | 1024x1024 | 11 | m10_roof_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.314/0.587 | 159 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_04_n | BC5 | 1024x1024 | 11 | m10_wall_building_04_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.493/1.0 | 124 | map/m10/m10_0003.tpfbhd |
| m10_01_cliff_01_n | BC5 | 1024x1024 | 11 | m10_cliff_01_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.503/1.0 | 3 | map/m10/m10_0001.tpfbhd |
| m10_roof_05_n | BC5 | 1024x1024 | 11 | m10_roof_05_h | DXT1 (1) | 2048x2048 | 12 | 0.222/0.662/1.0 | 13 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_03_n | ATI2 | 2048x2048 | 12 | m10_wall_building_03_h | DXT1 (1) | 1024x1024 | 11 | 0.063/0.495/1.0 | 32 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_05_n | BC5 | 1024x1024 | 11 | m10_wall_building_05_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.453/1.0 | 115 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_06_n | BC5 | 1024x1024 | 11 | m10_wall_building_06_n * | BC5 (36) | 1024x1024 | 11 | 0.012/0.496/0.98 | 2 | map/m10/m10_0003.tpfbhd |
| m10_01_grass_ground_02_n | BC5 | 1024x1024 | 11 | m10_01_grass_ground_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.849/1.0 | 3 | map/m10/m10_0000.tpfbhd |
| m10_roof_04_n | ATI2 | 1024x512 | 11 | m10_roof_04_h | DXT1 (1) | 1024x512 | 11 | 0.0/0.519/1.0 | 13 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_09_n | BC5 | 1024x1024 | 11 | m10_wall_building_09_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.349/1.0 | 153 | map/m10/m10_0003.tpfbhd |
| m10_floor_block_n | BC5 | 1024x1024 | 11 | m10_floor_block_h | DXT1 (0) | 1024x1024 | 11 | 0.0/0.333/1.0 | 179 | map/m10/m10_0001.tpfbhd |
| m10_wall_building_02_n | BC5U | 2048x2048 | 12 | m10_wall_building_02_h | DXT1 (36) | 2048x2048 | 12 | 0.0/0.791/1.0 | 1 | map/m10/m10_0003.tpfbhd |
| m10_floor_block_03_n | BC5 | 1024x1024 | 11 | m10_floor_block_03_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.078/0.857 | 260 | map/m10/m10_0001.tpfbhd |
| m10_01_wall_20_n | ATI2 | 1024x1024 | 11 | m10_01_wall_20_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.289/0.984 | 6 | map/m10/m10_0001.tpfbhd |
| m10_base_floor_ground_01_n | BC5 | 1024x1024 | 11 | m10_base_floor_ground_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.813/1.0 | 7 | map/m10/m10_0001.tpfbhd |
| m10_base_wall_stone_n | ATI2 | 4096x4096 | 13 | m10_base_wall_stone_h | DXT1 (0) | 1024x1024 | 11 | 0.222/0.605/0.762 | 16 | map/m10/m10_0001.tpfbhd |
| m10_base_wall_03_n | BC5U | 2048x2048 | 12 | m10_base_wall_03_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.322/1.0 | 12 | map/m10/m10_0001.tpfbhd |
| m10_wall_building_06_n | BC5 | 1024x1024 | 11 | m10_wall_building_06_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.326/1.0 | 131 | map/m10/m10_0003.tpfbhd |
| m10_floor_cobble_n | ATI2 | 1024x1024 | 11 | m10_floor_cobble2_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.375/1.0 | 1 | map/m10/m10_0001.tpfbhd |
| m10_wall_building_08_n | BC5 | 1024x1024 | 11 | m10_wall_building_08_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.542/1.0 | 63 | map/m10/m10_0003.tpfbhd |
| m10_01_wall_21_n | BC5 | 1024x1024 | 11 | m10_01_wall_21_h | DXT1 (0) | 1024x1024 | 11 | 0.0/0.472/1.0 | 11 | map/m10/m10_0001.tpfbhd |
| m10_base_wall_01_n | BC5 | 1024x1024 | 11 | m10_base_wall_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.511/1.0 | 6 | map/m10/m10_0001.tpfbhd |
| m10_roof_03_n | ATI2 | 1024x1024 | 11 | m10_roof_03_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.491/1.0 | 6 | map/m10/m10_0003.tpfbhd |
| m10_stair_bridge_n | ATI2 | 1024x1024 | 11 | m10_stair_bridge_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.552/1.0 | 5 | map/m10/m10_0003.tpfbhd |
| m10_floor_block_n | BC5 | 1024x1024 | 11 | m11_floor_bridge_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.269/1.0 | 1 | map/m10/m10_0000.tpfbhd |
| m10_wall_building_02_n | BC5U | 2048x2048 | 12 | m10_wall_building_01_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.348/1.0 | 8 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_16_n | BC5U | 1024x1024 | 11 | m10_wall_building_16_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.477/1.0 | 12 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_02_n | BC5U | 2048x2048 | 12 | m10_wall_building_16_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.477/1.0 | 5 | map/m10/m10_0003.tpfbhd |
| m10_wall_building_17_n | BC5U | 1024x1024 | 11 | m10_wall_building_17_h | DXT1 (1) | 1024x1024 | 11 | 0.286/0.58/0.968 | 3 | map/m10/m10_0003.tpfbhd |
| m10_01_wall_29_n | BC5 | 1024x1024 | 11 | m10_01_wall_29_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.495/1.0 | 2 | map/m10/m10_0001.tpfbhd |
| m10_01_floor_29_n | BC5 | 1024x1024 | 11 | m10_01_floor_29_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.389/1.0 | 2 | map/m10/m10_0000.tpfbhd |
| m10_relief_king_n | BC5 | 512x1024 | 11 | m10_relief_king_h | DXT1 (1) | 512x1024 | 11 | 0.0/0.32/1.0 | 4 | map/m10/m10_0003.tpfbhd |
| m10_floor_dirt_n | BC5 | 512x512 | 10 | m10_floor_dirt_h | DXT1 (0) | 1024x1024 | 11 | 0.0/0.845/1.0 | 4 | map/m10/m10_0001.tpfbhd |
| m10_base_floor_01_n | BC5 | 1024x1024 | 11 | m10_base_floor_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.322/1.0 | 7 | map/m10/m10_0001.tpfbhd |
| m10_base_section_n | BC5 | 512x512 | 10 | m10_base_floor_ground_02_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.658/1.0 | 3 | map/m10/m10_9999.tpf.dcx |
| m10_staircase_n | BC5U | 2048x1024 | 12 | m10_base_floor_ground_02_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.658/1.0 | 1 | map/m10/m10_9999.tpf.dcx |
| m10_base_stair_n | ATI2 | 1024x1024 | 11 | m10_base_floor_ground_02_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.658/1.0 | 1 | map/m10/m10_9999.tpf.dcx |
| m10_base_floor_ground_02_n | BC5 | 1024x1024 | 11 | m10_base_floor_ground_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.658/1.0 | 1 | map/m10/m10_9999.tpf.dcx |
| m10_base_wall_04_n | BC5 | 1024x1024 | 11 | m10_base_wall_04_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.49/1.0 | 3 | map/m10/m10_0001.tpfbhd |
| m10_base_floor_ground_02_n | BC5 | 1024x1024 | 11 | m10_base_floor_ground_01_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.813/1.0 | 1 | map/m10/m10_0001.tpfbhd |
| m10_staircase_n | BC5U | 2048x1024 | 12 | m10_staircase_h | DXT1 (1) | 1024x512 | 11 | 0.54/0.977/1.0 | 2 | map/m10/m10_0003.tpfbhd |
| m10_base_dome_stone_n | ATI2 | 512x512 | 10 | m10_base_dome_stone_h | DXT1 (1) | 256x256 | 9 | 0.0/0.602/1.0 | 1 | map/m10/m10_0001.tpfbhd |
| m10_base_wall_02_n | BC5U | 2048x2048 | 12 | m10_base_wall_02_h | DXT1 (1) | 512x512 | 10 | 0.0/0.511/1.0 | 3 | map/m10/m10_0001.tpfbhd |
| m11_wall_stone_snow_n | BC5 | 2048x2048 | 12 | m11_wall_stone_snow_h | DXT1 (1) | 2048x2048 | 12 | 0.175/0.65/1.0 | 6 | map/m11/m11_0003.tpfbhd |
| m11_wall_stone_n | BC5 | 2048x2048 | 12 | m11_wall_stone_snow_h * | DXT1 (1) | 2048x2048 | 12 | 0.175/0.65/1.0 | 7 | map/m11/m11_0003.tpfbhd |
| m11_wall_stone_snow_02_n | BC5 | 2048x2048 | 12 | m11_wall_stone_snow_02_h | DXT1 (1) | 1024x1024 | 11 | 0.175/0.682/1.0 | 5 | map/m11/m11_0003.tpfbhd |
| m11_wall_stone_snow_n | BC5 | 2048x2048 | 12 | m11_stair_spiral_pillar_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.156/1.0 | 1 | map/m11/m11_0003.tpfbhd |
| m11_wall_inner_n | BC5 | 2048x2048 | 12 | m11_wall_inner_h | DXT1 (1) | 2048x2048 | 12 | 0.016/0.506/1.0 | 5 | map/m11/m11_0003.tpfbhd |
| m11_stair_spiral_pillar_n | BC5 | 1024x1024 | 11 | m11_stair_spiral_pillar_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.156/1.0 | 3 | map/m11/m11_0003.tpfbhd |
| m11_floor_cobble_n | BC5 | 1024x1024 | 11 | m11_floor_cobble_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.373/1.0 | 7 | map/m11/m11_0001.tpfbhd |
| m11_rubble_n | BC5 | 1024x1024 | 11 | m11_rubble_h | DXT1 (1) | 2048x2048 | 1 | 0.206/0.292/0.794 | 2 | map/m11/m11_0002.tpfbhd |
| m11_wall_underground_03_n | ATI2 | 1024x1024 | 11 | m11_wall_underground_03_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.512/1.0 | 1 | map/m11/m11_0003.tpfbhd |
| m11_wall_stone_n | BC5 | 2048x2048 | 12 | m11_wall_stone_snow_02_h * | DXT1 (1) | 1024x1024 | 11 | 0.175/0.682/1.0 | 1 | map/m11/m11_0003.tpfbhd |
| m12_00_ground_01_n | ATI2 | 1024x1024 | 11 | m12_00_ground_01_h | DXT1 (1) | 1024x1024 | 11 | 0.095/0.509/0.905 | 9 | map/m12/m12_0000.tpfbhd |
| m12_00_wall_01_n | ATI2 | 2048x2048 | 12 | m12_00_wall_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.508/1.0 | 2 | map/m12/m12_0001.tpfbhd |
| m12_00_wall_01_n | ATI2 | 2048x2048 | 12 | m12_00_ground_01_h * | DXT1 (1) | 1024x1024 | 11 | 0.095/0.509/0.905 | 4 | map/m12/m12_0000.tpfbhd |
| m12_00_wall_03_n | ATI2 | 2048x2048 | 12 | m12_00_wall_03_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.498/1.0 | 2 | map/m12/m12_0001.tpfbhd |
| m12_dlc_n_wall_01_n | BC5 | 1024x1024 | 11 | m12_00_wall_01_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.508/1.0 | 3 | map/m12/m12_0001.tpfbhd |
| m12_dcl_m12_00_brickfloor_01_n | ATI2 | 2048x1024 | 12 | m12_dcl_m12_00_brickfloor_01_h | DXT1 (1) | 2048x1024 | 12 | 0.0/0.569/1.0 | 1 | map/m12/m12_0000.tpfbhd |
| m12_dlc_b_wll_00_n | BC5 | 1024x1024 | 11 | m12_dlc_b_wll_00_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.491/1.0 | 1 | map/m12/m12_0000.tpfbhd |
| m12_dlc_b_wll_02_n | BC5 | 1024x1024 | 11 | m12_dlc_b_wll_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.502/1.0 | 1 | map/m12/m12_0000.tpfbhd |
| m12_dlc_b_root_00_n | ATI2 | 2048x2048 | 12 | m12_dlc_b_wll_03_h * | BC7 (1) | 2048x2048 | 12 | None/None/None | 1 | map/m12/m12_0000.tpfbhd |
| m12_dlc_n_wall_04_n | BC5 | 1024x1024 | 11 | m12_dlc_n_wall_04_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.537/1.0 | 1 | map/m12/m12_0002.tpfbhd |
| m12_00_wall_01_n | ATI2 | 2048x2048 | 12 | m12_dlc_n_wall_04_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.537/1.0 | 1 | map/m12/m12_0002.tpfbhd |
| m12_00_wall_07_n | ATI2 | 2048x2048 | 12 | m12_00_wall_07_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.162/1.0 | 1 | map/m12/m12_0001.tpfbhd |
| m12_00_brickfloor_01_n | ATI2 | 2048x1024 | 12 | m12_00_brickfloor_01_h | DXT1 (1) | 2048x1024 | 12 | 0.206/0.527/1.0 | 1 | map/m12/m12_0000.tpfbhd |
| m12_dlc_wall_arena_01_n | ATI2 | 2048x2048 | 12 | m12_dlc_wall_arena_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.53/1.0 | 2 | map/m12/m12_0003.tpfbhd |
| m12_dlc_wall_arena_02_n | ATI2 | 2048x2048 | 12 | m12_dlc_wall_arena_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.552/1.0 | 1 | map/m12/m12_0003.tpfbhd |
| m12_dlc_wall_indoor_n | BC5 | 1024x1024 | 11 | m12_dlc_wall_indoor_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.498/0.984 | 3 | map/m12/m12_0003.tpfbhd |
| m13_b_wall_10_n | BC5 | 512x512 | 10 | m13_b_wall_10_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.098/1.0 | 6 | map/m13/m13_0000.tpfbhd |
| m13_n_floor_00_n | BC5 | 512x512 | 10 | m13_n_floor_00_h | DXT1 (1) | 512x512 | 10 | 0.54/0.955/1.0 | 9 | map/m13/m13_9999.tpf.dcx |
| m13_b_floor_06_n | ATI2 | 512x512 | 10 | m13_b_floor_06_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.183/1.0 | 3 | map/m13/m13_0000.tpfbhd |
| m13_N_wall_03_n | BC5 | 1024x1024 | 11 | m13_N_wall_03_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.686/1.0 | 1 | map/m13/m13_0002.tpfbhd |
| m13_b_wall_02_n | BC5 | 512x512 | 10 | m13_b_wall_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.204/1.0 | 5 | map/m13/m13_0000.tpfbhd |
| m13_B_wall_04_n | BC5 | 256x64 | 9 | m13_B_wall_04_h | DXT1 (1) | 256x64 | 9 | 0.698/0.864/1.0 | 2 | map/m13/m13_9999.tpf.dcx |
| m13_B_wall_00_n | BC5 | 1024x1024 | 11 | m13_B_wall_02_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.204/1.0 | 2 | map/m13/m13_0000.tpfbhd |
| m13_b_wall_06_n | BC5 | 512x512 | 10 | m13_b_wall_06_h | DXT1 (1) | 512x512 | 10 | 0.0/0.35/0.968 | 1 | map/m13/m13_9999.tpf.dcx |
| m13_n_floor_12_n | ATI2 | 2048x2048 | 1 | m13_n_floor_12_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.688/1.0 | 1 | map/m13/m13_0001.tpfbhd |
| m13_n_floor_13_n | BC5 | 1024x1024 | 11 | m13_n_floor_13_h | DXT1 (1) | 2048x2048 | 12 | 0.413/0.499/0.635 | 1 | map/m13/m13_0001.tpfbhd |
| m14_b_wall_01_n | BC5 | 1024x1024 | 11 | m14_b_wall_01_h | DXT1 (1) | 2048x2048 | 12 | 0.302/0.791/1.0 | 2 | map/m14/m14_0000.tpfbhd |
| m14_b_wall_76_n | ATI2 | 2048x2048 | 12 | m14_b_wall_01_h * | DXT1 (1) | 2048x2048 | 12 | 0.302/0.791/1.0 | 3 | map/m14/m14_0000.tpfbhd |
| m14_b_wall_03_n | BC5 | 1024x1024 | 11 | m14_b_wall_03_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.398/1.0 | 4 | map/m14/m14_0000.tpfbhd |
| m14_b_wall_07_n | ATI2 | 4096x4096 | 13 | m14_b_wall_00_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.669/0.921 | 1 | map/m14/m14_0000.tpfbhd |
| m14_B_wall_15_n | BC5 | 512x512 | 10 | m14_B_wall_05_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.605/1.0 | 1 | map/m14/m14_0000.tpfbhd |
| m14_n_wall_10_n | ATI2 | 2048x2048 | 12 | m14_n_wall_10_h | DXT1 (1) | 2048x2048 | 12 | 0.032/0.551/1.0 | 5 | map/m14/m14_0003.tpfbhd |
| m14_n_wall_14_n | BC5 | 512x512 | 10 | m14_n_wall_10_h * | DXT1 (1) | 2048x2048 | 12 | 0.032/0.551/1.0 | 1 | map/m14/m14_0003.tpfbhd |
| m14_n_wall_10_n | ATI2 | 2048x2048 | 12 | m14_n_ground_05_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.542/1.0 | 1 | map/m14/m14_0003.tpfbhd |
| m14_egg_n | BC5 | 512x512 | 10 | m14_n_wall_10_h * | DXT1 (1) | 2048x2048 | 12 | 0.032/0.551/1.0 | 1 | map/m14/m14_0003.tpfbhd |
| m14_n_wall_13_n | ATI2 | 1024x1024 | 11 | m14_n_wall_13_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.526/1.0 | 8 | map/m14/m14_0003.tpfbhd |
| m14_b_wall_71_n | BC5 | 512x512 | 10 | m14_b_wall_71_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.534/1.0 | 1 | map/m14/m14_0001.tpfbhd |
| m14_b_wall_52_n | BC5 | 1024x1024 | 11 | m14_b_wall_52_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.483/1.0 | 4 | map/m14/m14_0001.tpfbhd |
| m14_b_wall_12_n | BC5 | 512x512 | 10 | m14_b_wall_12_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.472/1.0 | 2 | map/m14/m14_0000.tpfbhd |
| m14_n_floor_18_n | BC5 | 512x512 | 10 | m14_n_floor_18_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.07/1.0 | 1 | map/m14/m14_0002.tpfbhd |
| m14_b_wall_56_n | BC5 | 512x512 | 10 | m14_n_wall_13_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.526/1.0 | 2 | map/m14/m14_0003.tpfbhd |
| m14_b_wall_57_n | BC5 | 512x512 | 10 | m14_n_wall_13_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.526/1.0 | 2 | map/m14/m14_0003.tpfbhd |
| m15_cliff_02_n | BC5 | 512x512 | 10 | m15_cliff_02_h | DXT1 (1) | 1024x1024 | 11 | 0.206/0.839/1.0 | 2 | map/m15/m15_0000.tpfbhd |
| m15_wall_stone_00_n | ATI2 | 1024x1024 | 11 | m15_wall_stone_00_h | DXT1 (1) | 2048x2048 | 12 | 0.635/0.773/1.0 | 33 | map/m15/m15_0003.tpfbhd |
| m15_entrance_floor_01_n | BC5 | 1024x1024 | 11 | m15_entrance_floor_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.082/0.857 | 3 | map/m15/m15_0001.tpfbhd |
| m15_entrance_floor_02_n | BC5 | 1024x1024 | 11 | m15_entrance_floor_02_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.084/0.905 | 1 | map/m15/m15_0001.tpfbhd |
| m15_wall_stone_02_n | BC5 | 1024x1024 | 11 | m15_wall_stone_02_h | DXT1 (1) | 2048x2048 | 12 | 0.635/0.815/1.0 | 23 | map/m15/m15_0003.tpfbhd |
| m15_floor_room_ground_n | BC5 | 1024x1024 | 11 | m15_floor_room_ground_h | DXT1 (1) | 1024x1024 | 11 | 0.127/0.523/1.0 | 4 | map/m15/m15_0001.tpfbhd |
| m15_floor_bridge_01_n | BC5 | 2048x512 | 12 | m15_floor_bridge_01_h | DXT1 (0) | 2048x512 | 12 | 0.333/0.669/1.0 | 4 | map/m15/m15_0001.tpfbhd |
| m15_wall_room_n | BC5 | 2048x2048 | 12 | m15_wall_room_h | DXT1 (1) | 1024x1024 | 11 | 0.556/0.839/1.0 | 18 | map/m15/m15_0003.tpfbhd |
| m15_floor_stone_03_n | BC5 | 1024x1024 | 11 | m15_floor_stone_03_h | DXT1 (0) | 2048x2048 | 12 | 0.143/0.661/1.0 | 2 | map/m15/m15_0001.tpfbhd |
| m15_floor_top_01_n | BC5 | 1024x1024 | 11 | m15_floor_top_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.771/1.0 | 5 | map/m15/m15_0001.tpfbhd |
| m15_wall_stone_01_n | BC5 | 1024x1024 | 11 | m15_wall_stone_00_h * | DXT1 (1) | 2048x2048 | 12 | 0.635/0.773/1.0 | 5 | map/m15/m15_0003.tpfbhd |
| m15_wall_stone_08_n | BC5 | 1024x1024 | 11 | m15_wall_stone_08_h | DXT1 (1) | 2048x2048 | 12 | 0.635/0.794/1.0 | 2 | map/m15/m15_0003.tpfbhd |
| m15_floor_bridge_02_n | ATI2 | 2048x512 | 12 | m15_floor_bridge_01_h * | DXT1 (0) | 2048x512 | 12 | 0.333/0.669/1.0 | 3 | map/m15/m15_0001.tpfbhd |
| m15_floor_top_00_n | ATI2 | 2048x2048 | 12 | m15_floor_top_00_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.771/1.0 | 5 | map/m15/m15_0001.tpfbhd |
| m15_roof_01_n | BC5 | 256x256 | 9 | m15_roof_00_h * | DXT1 (1) | 1024x1024 | 11 | 0.222/0.506/1.0 | 4 | map/m15/m15_0002.tpfbhd |
| m15_roof_00_n | ATI2 | 2048x2048 | 12 | m15_roof_00_h | DXT1 (1) | 1024x1024 | 11 | 0.222/0.506/1.0 | 2 | map/m15/m15_0002.tpfbhd |
| m15_wall_white_01_n | BC5 | 2048x2048 | 12 | m15_wall_white_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.617/1.0 | 5 | map/m10/m10_0003.tpfbhd |
| m15_floor_stone_04_n | ATI2 | 1024x1024 | 11 | m15_floor_stone_04_h | DXT1 (0) | 1024x1024 | 11 | 0.0/0.411/1.0 | 3 | map/m15/m15_0001.tpfbhd |
| m15_wall_stone_09_n | BC5 | 1024x1024 | 11 | m15_wall_stone_09_h | DXT1 (1) | 2048x2048 | 12 | 0.222/0.668/1.0 | 2 | map/m15/m15_0003.tpfbhd |
| m15_floor_stone_09_n | BC5 | 1024x1024 | 11 | m15_floor_stone_09_h | DXT1 (0) | 2048x2048 | 12 | 0.0/0.026/0.587 | 3 | map/m15/m15_0001.tpfbhd |
| m15_floor_stone_05_n | ATI2 | 2048x2048 | 12 | m15_floor_stone_05_h | DXT1 (0) | 2048x2048 | 12 | 0.0/0.192/1.0 | 2 | map/m15/m15_0001.tpfbhd |
| m15_wall_relief_03_n | BC5 | 1024x1024 | 11 | m15_wall_relief_03_h | DXT1 (0) | 2048x2048 | 12 | 0.286/0.36/0.714 | 1 | map/m15/m15_0003.tpfbhd |
| m15_chapel_buttress_roof2_n | BC5 | 512x256 | 10 | m15_chapel_buttress_roof2_h | DXT1 (1) | 1024x512 | 11 | 0.0/0.376/1.0 | 1 | map/m15/m15_0000.tpfbhd |
| m15_chapel_floor_02_n | BC5 | 512x512 | 10 | m15_chapel_floor_02_h | DXT1 (0) | 512x512 | 10 | 0.0/0.026/0.349 | 1 | map/m15/m15_0000.tpfbhd |
| m15_room_floor_02_n | BC5 | 1024x1024 | 11 | m15_room_floor_03_h * | DXT1 (1) | 2048x2048 | 12 | 0.222/0.502/0.873 | 3 | map/m15/m15_0002.tpfbhd |
| m16_wall_stone_n | BC5 | 2048x2048 | 12 | m16_wall_stone_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.16/1.0 | 31 | map/m16/m16_0003.tpfbhd |
| m16_wall_01_n | BC5 | 1024x1024 | 11 | m16_wall_01_h | DXT1 (1) | 1024x1024 | 11 | 0.159/0.435/0.778 | 28 | map/m16/m16_0003.tpfbhd |
| m16_wall_base_n | BC5 | 1024x1024 | 11 | m16_wall_base_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.097/0.794 | 3 | map/m16/m16_0003.tpfbhd |
| m16_floor_01_n | BC5 | 1024x1024 | 11 | m16_floor_01_h | DXT1 (1) | 512x512 | 10 | 0.111/0.404/0.81 | 1 | map/m16/m16_9999.tpf.dcx |
| m16_floor_ground_01_n | BC5 | 1024x1024 | 11 | m16_floor_ground_01_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.326/1.0 | 5 | map/m16/m16_0001.tpfbhd |
| m16_section_n | BC5 | 512x512 | 10 | m16_section_h | DXT1 (1) | 512x512 | 10 | 0.0/0.055/0.286 | 3 | map/m16/m16_0002.tpfbhd |
| m16_stair_n | BC5 | 512x512 | 10 | m16_stair_h | DXT1 (1) | 512x512 | 10 | 0.27/0.692/0.937 | 2 | map/m16/m16_9999.tpf.dcx |
| m16_wall_01_w_n | BC5 | 1024x1024 | 11 | m16_wall_01_w_h | DXT1 (1) | 1024x1024 | 11 | 0.159/0.435/0.778 | 15 | map/m16/m16_0003.tpfbhd |
| m16_floor_ground_00_n | ATI2 | 2048x2048 | 12 | m16_floor_ground_01_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.326/1.0 | 6 | map/m16/m16_0001.tpfbhd |
| m16_floor_ground_01_w_n | BC5 | 1024x1024 | 11 | m16_floor_ground_01_w_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.136/1.0 | 6 | map/m16/m16_0001.tpfbhd |
| m16_wall_stone_w_n | BC5 | 2048x2048 | 12 | m16_wall_stone_w_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.185/1.0 | 11 | map/m16/m16_0003.tpfbhd |
| m16_wall_base_w_n | BC5 | 1024x1024 | 11 | m16_wall_base_w_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.097/0.794 | 1 | map/m16/m16_0003.tpfbhd |
| m17_00_ground_10_n | BC5 | 1024x1024 | 11 | m17_00_ground_10_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.509/1.0 | 1 | map/m17/m17_0001.tpfbhd |
| m19_b_wall_03_n | ATI2 | 1024x256 | 11 | m19_b_wall_03_h | DXT1 (0) | 2048x512 | 12 | 0.286/0.41/0.714 | 10 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_01_n | ATI2 | 2048x2048 | 12 | m19_b_wall_01_h | DXT1 (0) | 2048x2048 | 12 | 0.0/0.477/1.0 | 10 | map/m18/m18_0002.tpfbhd |
| m19_b_floor_00_n | BC5 | 1024x1024 | 11 | m19_b_floor_00_h | DXT1 (0) | 2048x2048 | 12 | 0.0/0.364/1.0 | 12 | map/m18/m18_0002.tpfbhd |
| m19_b_floor_05_n | BC5 | 1024x1024 | 11 | m19_b_floor_05_h | DXT1 (0) | 1024x1024 | 11 | 0.0/0.514/1.0 | 1 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_02_n | BC5 | 1024x1024 | 11 | m19_b_floor_01_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.514/1.0 | 5 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_05_n | ATI2 | 1024x1024 | 11 | m19_b_wall_01_h * | DXT1 (0) | 2048x2048 | 12 | 0.0/0.477/1.0 | 10 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_05_n | ATI2 | 1024x1024 | 11 | m19_b_floor_01_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.514/1.0 | 6 | map/m18/m18_0002.tpfbhd |
| m19_b_floor_01_n | BC5 | 1024x1024 | 11 | m19_b_floor_01_h | DXT1 (1) | 1024x1024 | 11 | 0.0/0.514/1.0 | 1 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_07_n | BC5 | 1024x1024 | 11 | m19_b_wall_08_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.256/1.0 | 7 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_07_n | BC5 | 1024x1024 | 11 | m19_wall_11_h * | DXT1 (1) | 1024x1024 | 11 | 0.206/0.383/0.778 | 3 | map/m18/m18_0003.tpfbhd |
| m19_b_wall_07_n | BC5 | 1024x1024 | 11 | m19_b_floor_04_h * | DXT1 (1) | 1024x1024 | 11 | 0.0/0.486/1.0 | 10 | map/m18/m18_0002.tpfbhd |
| m19_ground_10_snow_n | BC5 | 1024x1024 | 11 | m19_ground_10_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.749/1.0 | 4 | map/m18/m18_0003.tpfbhd |
| m19_b_wall_02_n | BC5 | 1024x1024 | 11 | m19_b_wall_01_h * | DXT1 (0) | 2048x2048 | 12 | 0.0/0.477/1.0 | 2 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_07_n | BC5 | 1024x1024 | 11 | m19_b_wall_01_h * | DXT1 (0) | 2048x2048 | 12 | 0.0/0.477/1.0 | 5 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_01_anc_n | ATI2 | 2048x2048 | 12 | m19_b_wall_01_h * | DXT1 (0) | 2048x2048 | 12 | 0.0/0.477/1.0 | 5 | map/m18/m18_0002.tpfbhd |
| m19_ground_10_n | BC5 | 1024x1024 | 11 | m19_ground_10_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.749/1.0 | 2 | map/m18/m18_0003.tpfbhd |
| m19_floor_10_n | BC5 | 2048x2048 | 12 | m19_floor_10_h | DXT1 (1) | 2048x2048 | 12 | 0.0/0.311/1.0 | 1 | map/m18/m18_0002.tpfbhd |
| m19_wall_11_n | ATI2 | 2048x2048 | 12 | m19_wall_11_h | DXT1 (1) | 1024x1024 | 11 | 0.206/0.383/0.778 | 1 | map/m18/m18_0003.tpfbhd |
| m19_ground_11_n | BC5 | 1024x1024 | 11 | m19_ground_10_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.749/1.0 | 1 | map/m18/m18_0003.tpfbhd |
| m19_ground_10_n | BC5 | 1024x1024 | 11 | m19_floor_10_h * | DXT1 (1) | 2048x2048 | 12 | 0.0/0.311/1.0 | 1 | map/m18/m18_0002.tpfbhd |
| m19_b_wall_02_n | BC5 | 1024x1024 | 11 | m19_wall_11_h * | DXT1 (1) | 1024x1024 | 11 | 0.206/0.383/0.778 | 2 | map/m18/m18_0003.tpfbhd |

**Unreferenced `_h` in the archives** (no map FLVER `g_Height` points at them). The ones whose `_n` has census consumers are reused automatically through the `textures` table (`action: reuse`).

| _h | archives | fmt | size | mips | flat | mean | `_n` exists | consumers of `_n` in census |
|---|---|---|---|---|---|---|---|---|
| FullskiesOvercast0004_1_H | map/m99/m99_0000.tpfbhd | DXT1 | 2048x512 | 12 | no | 0.678 | False | 0 |
| m10_00_floor_00_h | map/m10/m10_0000.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.203 | True | 1 |
| m10_00_stone_floor_h | map/m10/m10_0000.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.108 | True | 0 |
| m10_01_stair_29_h | map/m10/m10_0000.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.614 | True | 8 |
| m10_floor_block_05_h | map/m10/m10_0001.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.369 | True | 0 |
| m10_floor_bridge_h | map/m10/m10_0001.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.516 | True | 0 |
| m12_dlc_stair_01_h | map/m12/m12_0002.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.575 | True | 23 |
| m13_B_wall_01_h | map/m13/m13_9999.tpf.dcx | DXT1 | 512x512 | 10 | no | 0.856 | True | 9 |
| m14_B_floor_10_h | map/m14/m14_0000.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.132 | True | 10 |
| m14_N_ground_03_h | map/m14/m14_0003.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.733 | True | 0 |
| m15_dead_leaf_h | map/m10/m10_9999.tpf.dcx | DXT1 | 512x512 | 10 | no | 0.848 | True | 22 |
| m15_floor_stone_00_h | map/m15/m15_0001.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.195 | True | 0 |
| m15_mausoleum_floor_03_h | map/m15/m15_0001.tpfbhd | DXT1 | 1024x1024 | 11 | near | 0.998 | True | 6 |
| m15_queen_floor_01_h | map/m15/m15_0002.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.023 | True | 4 |
| m15_wall_roomwall_01_h | map/m15/m15_0003.tpfbhd | DXT1 | 1024x1024 | 11 | no | 0.8 | True | 18 |
| m16_cliff_02_h | map/m16/m16_9999.tpf.dcx | DXT1 | 512x512 | 10 | no | 0.764 | True | 11 |
| m16_section_w_h | map/m16/m16_0002.tpfbhd | DXT1 | 512x512 | 10 | no | 0.055 | True | 11 |
| m17_chapel_floor_02_h | map/m17/m17_0002.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.647 | True | 20 |
| m17_wall_white_01_h | map/m17/m17_0003.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.063 | True | 87 |
| m18_gate_00_h | map/m18/m18_0001.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.097 | True | 1 |
| m19_B_floor_06_h | map/m18/m18_0002.tpfbhd | DXT1 | 2048x2048 | 12 | no | 0.355 | True | 0 |

## Q5. Where the normals live, what each block loads, and cross-block cases

**Load rule.** This is inferred from the exe's path format strings and not traced in code:

- `maptpf:/%s/%s_%04d.tpfbhd`, `maptpf_dlc:/%s/%sdlc_%04d.tpfbhd` and `maptpf:/%s/%s_9999.tpf`: the area's own block mXX.
- A **hard-coded `maptpf:/m10/m10_%04d.tpfbhd`**, so every map also loads m10_0000..0003.
- Loose `map/mXX_YY_ZZ_WW/*.tpf.dcx` in the area folder.
- The `mXX.arealoadlist` files list MSBs only.

This matches the user's practice of packing m12/m15 textures into m10 archives (memory: cross-block-textures). Each `files[]` record in `census.json` has `loads[]`, the exact archive list.

- **`textures{}`** has one entry per normal used by an A/B/C/D material (1,063 normals). Each entry has:
  - every copy (archive, format, TPF byte, size, mips, md5)
  - the wanted `_h` and its existing copies
  - per consuming block: which loaded archives hold the `_n` and the `_h`
  - the consumer list
- **Multi-block normals:** 443 of the 756 needed normals are consumed from 2 or more blocks (216 from 2, 132 from 3, 68 from 4, 27 from 5–6). A generated `_h` has to be packed into an archive each of those blocks loads. Putting it next to the normal's own copy covers most cases, because the normal is usually already in m10 or in the block's own archive.
- **Same-name copies that differ:** 93 normals have copies with different md5 across archives, and 9 existing `_h` do too. The generator must say which copy it used (the contract asks for the source md5), and the patcher must decide whether to make one `_h` per copy.
- **Normals not reachable from the FLVER's block** (1,510 materials flagged for this reason alone):
  - Burg (m10_01) B0 backdrop pieces using m12/m14/m15 textures
  - m17 (Duke's) pieces using m15 floors and walls (`m15_floor_stone_04_n` ...)
  - m13 using m14/m18
  - m12_00 `m5xxxB0a12` using m15

  **For 2,915 of the 2,938, the `g_Diffuse` is unreachable too**, and 1,128 of those are in MSB-placed pieces. In Burg that is 537 placed materials, 43 % of placed Burg faces, mostly big `M[DB][L]` B0 pieces using m12/m14/m15 textures.
  - Those would be flat white if the rule above were complete, and the user plays these areas. So the engine must keep other areas' archives resident; DS1 streams neighbouring maps, as `WorldMsbList.worldloadlistlist` groups them.
  - **Recommendation for gate 1:** release the 1,510 materials flagged for reach alone, under the rule "pack the `_h` into every archive that holds the normal's copy". The `_h` is then reachable exactly when the normal is.
  - A quick in-game look at one of them settles it, for example Burg `m1330B0a10` (Darkroot-textured backdrop).
  - Until then they stay flagged.
- **Missing everywhere:** 24 materials whose normal is in no archive (`m10_00_sludge_01_n`, `m15_obj_statue_01_n`, `o0016_DSFBX_Placeholder_n`, ...), and 100 ok B materials whose existing `g_Height` path names a `_h` that exists only in another block or nowhere (`m15_wall_stone_01_h` is referenced in `m2100B0A10` but exists nowhere).

## Q6. Overlap with `map_spec_swap`

**The contract says "built, not installed". That is stale: the sweep is INSTALLED.**

- All 170 files in `work/mapspec/build.json` have a live md5 equal to their `new_md5`. The memory note obj-spec-swap also says "MAP SWEEP INSTALLED (user OK) 2026-11-22".
- So the census already read the spec-swapped bytes, and there is nothing to rebase onto. The patcher builds from the live files as usual.
- 165 of those 170 files contain census ok A/B work, out of 1,985 files with census work in total.
- The 479 swapped materials (the `mapspec` field) are now:
  - 169 A ok
  - 297 A flagged (mostly `M[DB]_Alp` / `M[DB]_Edge`, which have no height twin)
  - 10 D
  - 3 X
- What matters for gate 4:
  - `map_spec_swap.py restore` restores pre-swap bytes and would wipe a height patch in those 165 files. Equally, the height patch's backup is the spec-swapped state. Never run the two restores out of order.
  - 29 swapped spec maps are BC7. None of them sits on an overlap material with a non-Lit height target, so the workflow pin (`g_MaterialWorkflow=0`) does not touch them.

## Q7. Counts per area and the flagged list

| area | A_noheight/ok | A_noheight/flag | B_h_empty/ok | B_h_empty/flag | C_h_dummy/ok | D_has_h | X_out | total |
|---|---|---|---|---|---|---|---|---|
| m10_00 | 75 | 410 | 205 | 0 | 0 | 7 | 38 | 735 |
| m10_01 | 1011 | 1885 | 674 | 153 | 0 | 641 | 484 | 4848 |
| m10_02 | 1427 | 887 | 129 | 0 | 0 | 498 | 305 | 3246 |
| m11_00 | 342 | 57 | 0 | 0 | 0 | 38 | 146 | 583 |
| m12_00 | 1141 | 1586 | 517 | 0 | 0 | 545 | 545 | 4334 |
| m12_01 | 519 | 909 | 4 | 0 | 0 | 26 | 263 | 1721 |
| m13_00 | 275 | 573 | 1 | 0 | 0 | 29 | 6 | 884 |
| m13_01 | 124 | 290 | 0 | 0 | 0 | 0 | 4 | 418 |
| m13_02 | 44 | 141 | 1 | 0 | 0 | 2 | 3 | 191 |
| m14_00 | 499 | 174 | 262 | 0 | 0 | 11 | 97 | 1043 |
| m14_01 | 547 | 185 | 44 | 0 | 0 | 28 | 2 | 806 |
| m15_00 | 1336 | 359 | 247 | 0 | 0 | 570 | 157 | 2669 |
| m15_01 | 393 | 236 | 274 | 0 | 1 | 25 | 32 | 961 |
| m16_00 | 273 | 112 | 90 | 0 | 1 | 173 | 39 | 688 |
| m17_00 | 240 | 1537 | 2 | 0 | 0 | 1 | 49 | 1829 |
| m18_00 | 177 | 83 | 0 | 0 | 0 | 0 | 19 | 279 |
| m18_01 | 69 | 124 | 140 | 0 | 0 | 99 | 42 | 474 |
| m99_80 | 0 | 0 | 0 | 0 | 0 | 0 | 14 | 14 |
| m99_99 | 18 | 8 | 0 | 0 | 0 | 0 | 78 | 104 |
| **all** | **8510** | **9556** | **2590** | **153** | **2** | **2693** | **2323** | **25827** |

**Burg (m10_01), MSB-placed, flagged A by first reason:**

| Reason | Materials | Share of placed Burg faces |
|---|---|---|
| Reach plus other reasons (category params 291, `_Edge`/`_Alp` variant 185, ...) | 479 | 37.9 % |
| Reach only | 58 | 5.1 % |
| No `M[DBH]_Alp` | 219 | 1.0 % |
| No `M[DBH]_Edge` | 121 | 0.6 % |
| No `M[DBH][L]_Edge` | 53 | 0.5 % |
| Params | 13 | 0.1 % |
| Workflow / layout | 3 | ~0 |

So the reach question decides almost half of Burg; see Q5.

**Flag reasons.** Materials can carry several reasons; the per-material list is `census.json` `materials[]` where `status == "flag"`. Materials flagged for a single reason: 3,198 for the variant, 2,858 for params, 1,510 for reach, 158 for other reasons.

| bucket | reason | materials | top MTDs |
|---|---|---|---|
| A_noheight | category params change (SpecularPower / EnvSpcSlotNo / DiffuseMapColorPower / ShadowPowMul / TexScroll ...) | 4341 | `A12_Ground[DSB][L].mtd` 559, `M_4Stone[DSB][L].mtd` 323, `A12_Ground[DSB][L]_Alp.mtd` 319, `M_1Wood[DSB][ML].mtd` 295 |
| A_noheight | normal only in other blocks' archives | 2761 | `M[DB][L].mtd` 817, `M[D][L].mtd` 240, `M[D][L]_Edge.mtd` 220, `A12_Ground[DSB][L].mtd` 199 |
| A_noheight | no M[DBH][L]_Edge.mtd in mtd/ (_Edge variant has no height MTD) | 1438 | `M[D][L]_Edge.mtd` 1137, `M[DB][L]_Edge.mtd` 246, `M_9Glass[DSB][L]_Edge.mtd` 39, `A12_Grass[D][L]_Edge.mtd` 5 |
| A_noheight | no M[DBH]_Alp.mtd in mtd/ (_Alp variant has no height MTD) | 1435 | `M[DB]_Alp.mtd` 1047, `M_9Glass[DSB]_Alp.mtd` 112, `M[D]_Alp.mtd` 66, `M_4Stone[DSB]_Alp.mtd` 64 |
| A_noheight | no M[DBH]_Edge.mtd in mtd/ (_Edge variant has no height MTD) | 782 | `M[DB]_Edge.mtd` 526, `M[D]_Edge.mtd` 179, `M_9Glass[DSB]_Edge.mtd` 39, `C_DullLeather[DSB]_Edge.mtd` 8 |
| A_noheight | g_MaterialWorkflow [1] -> [0] | 304 | `A_17_M_4Stone[DSB].mtd` 223, `A17_Crystal[DSB].mtd` 72, `A10_sludge[DSB].mtd` 7, `A_17_M_4Stone[DS].mtd` 2 |
| A_noheight | g_MaterialWorkflow [1] -> absent | 227 | `A10_Stone[DSB][L].mtd` 163, `A_17_M_4Stone[DSB][L].mtd` 17, `A_17_M_4Stone[DSB][L]_Alp.mtd` 14, `A17_Crystal[DSB][L].mtd` 13 |
| B_h_empty | normal only in other blocks' archives | 153 | `M[DBH].mtd` 125, `M[DBH][M].mtd` 28 |
| A_noheight | workflow change: spec BC7 (engine PTDE rule) -> pinned 0 by M[DBH].mtd | 72 | `M[DB].mtd` 37, `M[D].mtd` 20, `M_4Stone[DSB].mtd` 9, `M_4Stone[DS].mtd` 3 |
| A_noheight | vertex layout: semantics not seen on m[dbh].mtd | 71 | `M[D].mtd` 29, `M[DB].mtd` 21, `P_Metal[DSB].mtd` 14, `C[D].mtd` 3 |
| A_noheight | vertex layout: mesh without tangent | 48 | `M[D].mtd` 34, `M[D]_Edge.mtd` 14 |
| A_noheight | vertex layout: semantics not seen on m[dbh][l].mtd | 39 | `M[D][L].mtd` 14, `M[DB][L].mtd` 13, `M_4Stone[DS][L].mtd` 8, `M_4Stone[DSB][L].mtd` 2 |
| A_noheight | normal not found in any archive | 24 | `P_Metal[DSB].mtd` 14, `M[DB].mtd` 3, `M[D]_Alp.mtd` 3, `M[D].mtd` 3 |
| A_noheight | target M[DBH][L].mtd drops g_DetailBumpmap that has a texture | 16 | `M[DB][L].mtd` 9, `A10_Stone[DSB][L].mtd` 6, `M[D][L].mtd` 1 |
| A_noheight | no M[DBH][L]_DetB.mtd in mtd/ (_DetB variant has no height MTD) | 8 | `M[DB][L]_DetB.mtd` 3, `M[D][L]_DetB.mtd` 3, `A17_RustyMetal2[DSB][L]_DetB.mtd` 2 |
| A_noheight | vertex layout: semantics not seen on m[dh][ml].mtd | 5 | `M[DB][ML].mtd` 4, `M_9Glass[DSB][ML].mtd` 1 |
| A_noheight | no M[DBH]_DetB.mtd in mtd/ (_DetB variant has no height MTD) | 5 | `M_7Metal[DSB]_DetB.mtd` 5 |
| A_noheight | vertex layout: types differ from every m[dbh][l].mtd mesh | 4 | `M[DB][L].mtd` 4 |
| A_noheight | vertex layout: types differ from every m[dbh][l]_alp.mtd mesh | 3 | `M[DB][L]_Alp.mtd` 3 |
| A_noheight | detail bump power 1.0 -> 0 in M[DBH].mtd | 1 | `C_5230_Unique[DSB].mtd` 1 |

Notes for gate 1:
- **`_Alp` (non-Lit) and `_Edge` have no height MTD** (3,198 single-reason). These are mostly alpha-tested pieces: grates, railings, cloth, hanging pieces. Keep them flagged, since no height variant exists to target. Lit `_Alp` does have `M[DBH][L]_Alp` and is not flagged (904 ok).
- **DetB:** 8 `_DetB` materials have no target. 16 more `[L]` materials with a real detail texture would lose it under `M[DBH][L]`.
- **Category MTDs** (Wood, Stone, Metal, Glass, Crystal, `A12_Ground`/`Wall`, `A10_Stone`): converting them would reset SpecularPower to 4, EnvSpcSlotNo to 0, and so on. That is a look change beyond height, so they are flagged. Height-MTD twins carrying the category params would be new MTD files. Out of scope for now.
- **Bucket C (2 materials)** is negligible. `m15_wall_roomwall_12_h` (near-constant 0.98) and `m10_base_floor_ground_02_w_h` (RGBA32 all 1). Deciding whether to replace them is trivial either way.

## 7. Pilot proposal (one Undead Burg wall plus one floor)

Selection criteria:
- FLVER placed in the m10_01 MSB
- status ok, with no caution
- `action: generate`, so the pilot tests the generator
- normal in m10 archives for every consuming block
- no `map_spec_swap` overlap
- layout identical to meshes already on the target
- canonical param diff, and spec BC1 so the workflow is unchanged

| | Wall | Floor |
|---|---|---|
| Normal | `m10_wall_building_20_n` (BC5 1024², `map/m10/m10_0003.tpfbhd`, md5 0849b3e6…) | `m10_01_floor_depression_n` (BC5 256², `map/m10/m10_0000.tpfbhd`) |
| Wanted `_h` | `m10_wall_building_20_h` (does not exist) | `m10_01_floor_depression_h` (does not exist) |
| Pilot material | `map/m10_01_00_00/m3210B1A10.flver.dcx` mat 6, `M[DB]` -> `M[DBH]`, about 12k faces (its mat 7 also uses this normal, about 3k faces) | `m3010B1A10` / `m3030B1A10` / `m3105B1A10` … (4 `M[DB]` materials, all -> `M[DBH]`) |
| Other consumers | 54 materials in m10/m12/m15 (40 A, 14 B) | 20 |

**The floor won't test fps.** It is about 400 faces with a 256² map. It tests the relief direction and scale on a floor, but not cost. For the fps check at the dragon view, the wall (about 15k faces over 2 materials) is the better signal. A bigger-ticket test would be a B material set on a common normal: `m10_wood_passage_n` (56 no-slot/empty-path M[DBH] materials in Burg), or a reuse normal such as `m10_wall_stone_n`, which needs no generation.

**B alternative:** to test the slot-insert path without an MTD change, `m10_01_grass_ground_01_n` (3 `M[DBH]` no-slot materials in m2105/m2250/m2251B1A10).

The MSB part positions for these pieces are all at the origin, because the geometry is baked into the piece. So the census can't say whether they are in the dragon-view frame. The lead should confirm in game, or pick from the list `py -3` prints when filtering `census.json` (status ok, area m10_01, `faces` large).

## Field reference

See `census.json["schema"]`. The fields are also posted in the shared notes folder for the generator and patcher lanes.
