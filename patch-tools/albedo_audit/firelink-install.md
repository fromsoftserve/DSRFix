# Firelink PTDE-match build: install / restore

Built 2026-11-22 by `albedo_audit/firelink_stage.py --build`. Policy: PTDE look first, packed-PBR rules, RC4 choices overridden.
Staged files mirror game paths under `albedo_audit/staging_firelink/`. Nothing in the game folder was written.

## Install (game closed)

1. Check every live file's md5 against `live_md5` below (manifest.json has the same list). Stop if any differs: the archive changed since the build.
2. Back up those live files (for example to `dsrr shader mod/firelink_backup_<date>/<same path>`).
3. Copy each `staging_firelink/<path>` over `<game>/<path>`. Then check that the md5 equals `staged_md5`.
4. For a `.tpfbhd`, always copy its `.tpfbdt` too. The two files are a pair.

| path | live md5 | staged md5 | size live -> staged |
|---|---|---|---|
| `map/m10/m10_0000.tpfbhd` | `774eb5b2698ffc72034943b0efe079c1` | `870ca50d55db5c81cd84e5513a698df5` | 19382 -> 19382 |
| `map/m10/m10_0000.tpfbdt` | `80f507ea96592489dbfc7b29a8223ed6` | `2d6c92ed39997acbe357f62cc9074773` | 290631062 -> 289560262 |
| `map/m10/m10_0001.tpfbhd` | `9a3e864d50f7d592cb60ef1872d873ce` | `622da9e715b848bde10dd63b321198ae` | 17391 -> 17391 |
| `map/m10/m10_0001.tpfbdt` | `43e6163b0584a061898e0fcfbfe679f3` | `a738c458bef59a995c5e76034aa4dc8e` | 435666422 -> 432773062 |
| `map/m10/m10_0002.tpfbhd` | `ed932aa8d559c5ba7717f2f74130e87d` | `66c00abbb31d890288226e54317a9887` | 15600 -> 15600 |
| `map/m10/m10_0002.tpfbdt` | `551125329fe31ff011d4bde5f6aed44e` | `9672a15674fb9d505ce27fb73b30af27` | 63758648 -> 63570232 |
| `map/m10/m10_0003.tpfbhd` | `0c5499bc7b65ab53e05b7802b3ff2fd3` | `bbfd18d2ae16a97bb161ee143cf2051b` | 17075 -> 17075 |
| `map/m10/m10_0003.tpfbdt` | `6cfc07f0a837d04d3cf17a285c9d045c` | `6cbcfddb7566a72868db8adf7cfe0234` | 380330376 -> 378366824 |

## Restore

Copy the backed-up files back over the same paths. The md5s must equal `live_md5` again.

## What changes in game

- **Shared archives.** The m10 block archives (`map/m10/m10_000N.tpfbhd/.tpfbdt`) also feed the Depths (m10_00) and the Undead Burg/Parish (m10_01). Every texture listed here changes in those areas too, wherever they use it.
- **75 albedo copies** were rescaled per channel to PTDE's mean and contrast (this also matches saturation and tint). RC4's resolution and detail are kept.
- **54 spec copies** changed: RC4 R/B pushed back to QLOC's PTDE-derived values, and/or demetal (G=0, B=0.2 on dark-metal blocks).

## Flagged (check in game)

- `m10_01_body_01` (map/m10/m10_0000.tpfbhd): after lin ratio 0.936, clipped 0.433 -> 0.549
- `m10_01_dirt_01` (map/m10/m10_0000.tpfbhd): after lin ratio 0.942, clipped 0.000 -> 0.000
- `m10_window_set` (map/m10/m10_0003.tpfbhd): after lin ratio 0.997, clipped 0.002 -> 0.104

## Albedo

| texture | archive | lin ratio vs PTDE before -> after | sat diff before -> after | contrast before -> after | corr |
|---|---|---|---|---|---|
| m10_01_reaf_01 | m10_0000.tpfbhd | 3.22 -> 1.00 | -0.027 -> +0.007 | 1.70 -> 0.99 | 0.97 |
| m10_relief_pole | m10_0003.tpfbhd | 3.14 -> 1.01 | -0.007 -> -0.004 | 1.66 -> 1.00 | 0.99 |
| m10_grass_02 | m10_0002.tpfbhd | 2.92 -> 1.00 | -0.005 -> +0.000 | 1.57 -> 0.99 | 0.98 |
| m10_window_grille_a | m10_0003.tpfbhd | 2.84 -> 0.99 | +0.001 -> -0.000 | 1.61 -> 1.00 | 1.00 |
| m15_stair | m10_0003.tpfbhd | 2.70 -> 1.01 | -0.023 -> +0.001 | 1.43 -> 1.05 | 0.88 |
| m10_rust | m10_0003.tpfbhd | 2.65 -> 1.00 | -0.045 -> -0.003 | 1.33 -> 1.01 | 0.00 |
| m10_01_tree_05 | m10_0001.tpfbhd | 2.31 -> 1.00 | -0.008 -> +0.005 | 1.40 -> 1.01 | 0.91 |
| m10_01_body_01 | m10_0000.tpfbhd | 2.23 -> 0.94 | +0.305 -> +0.196 | 1.45 -> 0.94 | 0.99 |
| m10_01_tree_30 | m10_0001.tpfbhd | 2.16 -> 1.00 | -0.004 -> +0.036 | 1.43 -> 1.01 | 0.93 |
| m10_block_02 | m10_0001.tpfbhd | 2.14 -> 1.00 | +0.043 -> -0.001 | 1.62 -> 1.00 | 0.99 |
| m15_dead_leaf | m10_0003.tpfbhd | 2.08 -> 1.00 | -0.003 -> +0.001 | 1.35 -> 1.00 | 0.99 |
| m10_01_tree_03 | m10_0001.tpfbhd | 2.06 -> 1.01 | -0.010 -> -0.005 | 1.44 -> 1.01 | 0.95 |
| m10_01_cliff_01 | m10_0000.tpfbhd | 2.03 -> 1.00 | -0.004 -> -0.001 | 1.32 -> 1.00 | 0.99 |
| m10_01_side_01 | m10_0000.tpfbhd | 1.97 -> 1.02 | -0.211 -> -0.017 | 0.79 -> 0.97 | 0.96 |
| m10_nest_eggs | m10_0002.tpfbhd | 1.92 -> 1.00 | +0.002 -> +0.004 | 1.09 -> 1.00 | 0.96 |
| m10_wall_building_02_eda | m10_0003.tpfbhd | 1.81 -> 1.00 | -0.002 -> -0.003 | 1.26 -> 1.00 | 1.00 |
| m15_wall_stone_08 | m10_0003.tpfbhd | 1.81 -> 1.00 | +0.001 -> +0.000 | 1.18 -> 1.00 | 0.98 |
| m10_wall_neatly | m10_0003.tpfbhd | 1.81 -> 1.00 | -0.004 -> -0.000 | 1.31 -> 1.00 | 1.00 |
| m15_roof_01 | m10_0003.tpfbhd | 1.76 -> 1.01 | -0.157 -> -0.003 | 1.07 -> 0.98 | 0.67 |
| m10_wall_building_16 | m10_0003.tpfbhd | 1.71 -> 1.00 | -0.002 -> +0.000 | 1.24 -> 1.03 | 0.99 |
| m10_wall_stone | m10_0003.tpfbhd | 1.71 -> 1.00 | -0.006 -> +0.002 | 1.25 -> 1.00 | 1.00 |
| m10_ragged_cloth_a | m10_0002.tpfbhd | 1.64 -> 1.00 | -0.005 -> +0.003 | 1.23 -> 1.02 | 0.98 |
| m10_01_tree_07 | m10_0001.tpfbhd | 1.61 -> 0.99 | -0.012 -> +0.002 | 1.24 -> 1.00 | 0.99 |
| m15_wall_stone_02 | m10_0003.tpfbhd | 1.60 -> 1.00 | -0.004 -> -0.002 | 1.17 -> 1.00 | 0.99 |
| m10_01_tree_02 | m10_0001.tpfbhd | 1.59 -> 1.00 | +0.084 -> +0.051 | 1.41 -> 1.01 | 0.96 |
| m10_window_shutter | m10_0003.tpfbhd | 1.58 -> 1.00 | +0.006 -> +0.001 | 1.17 -> 0.98 | 0.89 |
| m10_01_grass_ground_02 | m10_0000.tpfbhd | 0.42 -> 1.00 | -0.009 -> -0.003 | 0.63 -> 1.00 | 0.99 |
| m10_base_wall_04 | m10_0001.tpfbhd | 0.44 -> 1.01 | -0.004 -> +0.000 | 0.67 -> 1.00 | 1.00 |
| m15_wall_stone_01 | m10_0003.tpfbhd | 1.54 -> 1.00 | +0.001 -> +0.000 | 1.18 -> 1.00 | 0.99 |
| m10_decal_floor_rubble | m10_0001.tpfbhd | 1.48 -> 0.99 | -0.077 -> -0.002 | 0.87 -> 1.03 | 0.97 |
| m10_01_grass_ground_01 | m10_0000.tpfbhd | 0.57 -> 1.00 | -0.009 -> -0.008 | 0.68 -> 1.00 | 0.97 |
| m10_wall_building_03 | m10_0003.tpfbhd | 0.59 -> 1.01 | -0.003 -> -0.001 | 0.75 -> 1.00 | 0.99 |
| m10_weed | m10_0003.tpfbhd | 0.67 -> 1.00 | +0.191 -> +0.001 | 0.93 -> 0.97 | 0.94 |
| m15_dead_leaf_base | m10_0003.tpfbhd | 1.29 -> 1.00 | -0.001 -> -0.001 | 1.07 -> 1.00 | 0.99 |
| m10_01_decal_soot_01 | m10_0000.tpfbhd | 0.73 -> 0.99 | +0.009 -> -0.008 | 0.90 -> 1.01 | 0.99 |
| m10_relief_king | m10_0003.tpfbhd | 1.26 -> 1.00 | +0.142 -> -0.004 | 1.29 -> 1.03 | 0.46 |
| m10_rope_binding | m10_0003.tpfbhd | 1.23 -> 1.00 | +0.002 -> +0.001 | 0.95 -> 1.00 | 0.98 |
| m10_01_statue_02 | m10_0001.tpfbhd | 0.78 -> 0.99 | +0.083 -> +0.006 | 0.98 -> 0.98 | 0.95 |
| m10_block | m10_0001.tpfbhd | 1.15 -> 1.00 | +0.003 -> +0.002 | 1.01 -> 1.00 | 0.99 |
| m10_handrail | m10_0002.tpfbhd | 1.13 -> 1.00 | -0.000 -> +0.001 | 1.03 -> 0.98 | 0.96 |
| m10_01_stair_29 | m10_0000.tpfbhd | 0.87 -> 1.00 | +0.035 -> +0.009 | 0.98 -> 1.01 | 0.92 |
| m13_N_wall_00 | m10_0003.tpfbhd | 1.13 -> 1.00 | -0.004 -> -0.002 | 0.94 -> 0.99 | 0.98 |
| m10_window_set | m10_0003.tpfbhd | 0.89 -> 1.00 | -0.007 -> +0.010 | 0.87 -> 1.01 | 0.98 |
| m10_01_ground_30 | m10_0000.tpfbhd | 1.09 -> 0.99 | -0.029 -> -0.024 | 0.93 -> 1.01 | 0.94 |
| m10_cliff_01 | m10_0001.tpfbhd | 0.91 -> 1.00 | +0.106 -> -0.012 | 0.99 -> 1.00 | 0.96 |
| m10_01_relief01 | m10_0000.tpfbhd | 1.09 -> 1.01 | +0.039 -> +0.001 | 1.10 -> 1.01 | 1.00 |
| m10_01_bg_forest | m10_0000.tpfbhd | 0.92 -> 0.99 | -0.039 -> -0.002 | 0.91 -> 0.99 | 0.99 |
| m10_01_froor_30 | m10_0000.tpfbhd | 0.92 -> 1.00 | -0.007 -> -0.012 | 0.63 -> 0.97 | 0.89 |
| m10_01_dirt_01 | m10_0000.tpfbhd | 0.93 -> 0.94 | -0.047 -> -0.038 | 1.17 -> 1.17 | 0.98 |
| m10_base_stair | m10_0001.tpfbhd | 0.94 -> 1.00 | -0.002 -> +0.001 | 0.93 -> 1.00 | 0.96 |
| m10_01_bg_thicket | m10_0000.tpfbhd | 0.94 -> 1.00 | -0.062 -> -0.016 | 0.91 -> 0.99 | 0.97 |
| m10_01_wall_36 | m10_0001.tpfbhd | 1.06 -> 1.00 | -0.009 -> +0.003 | 1.07 -> 1.00 | 0.91 |
| m10_ivy_05 | m10_0002.tpfbhd | 0.94 -> 1.01 | -0.040 -> -0.020 | 0.93 -> 0.99 | 0.98 |
| m10_01_cs_wall_05 | m10_0000.tpfbhd | 0.95 -> 1.00 | -0.016 -> -0.004 | 0.74 -> 0.98 | 0.92 |
| m10_01_tree_01 | m10_0001.tpfbhd | 0.95 -> 1.00 | -0.019 -> -0.017 | 0.87 -> 0.99 | 0.98 |
| m10_01_wall_22 | m10_0001.tpfbhd | 0.96 -> 1.00 | +0.028 -> -0.000 | 1.30 -> 1.02 | 0.98 |
| m10_door_01_L | m10_0001.tpfbhd | 0.96 -> 1.00 | +0.174 -> -0.029 | 1.01 -> 0.89 | 0.18 |
| m10_base_wall_block | m10_0001.tpfbhd | 1.04 -> 1.00 | -0.004 -> +0.001 | 1.14 -> 1.02 | 0.89 |
| m10_01_wall_30 | m10_0001.tpfbhd | 0.97 -> 1.00 | -0.002 -> +0.002 | 0.89 -> 0.99 | 0.98 |
| m10_01_wall_stone_01 | m10_0001.tpfbhd | 0.98 -> 1.00 | -0.014 -> -0.008 | 0.90 -> 1.00 | 0.97 |
| m10_arch_small | m10_0001.tpfbhd | 0.98 -> 1.00 | -0.001 -> -0.001 | 0.89 -> 1.00 | 0.98 |
| m15_floor_ground_03 | m10_0003.tpfbhd | 0.98 -> 1.00 | -0.003 -> -0.002 | 0.89 -> 1.00 | 0.97 |
| m10_wood_passage | m10_0003.tpfbhd | 0.98 -> 1.00 | -0.002 -> -0.003 | 0.88 -> 1.01 | 0.96 |
| m15_floor_top_01 | m10_0003.tpfbhd | 0.99 -> 1.00 | -0.000 -> -0.003 | 0.84 -> 1.00 | 0.96 |
| m10_grass_00 | m10_0001.tpfbhd | 0.99 -> 1.00 | -0.085 -> -0.031 | 0.97 -> 0.99 | 0.94 |
| m10_01_wall_35 | m10_0001.tpfbhd | 1.01 -> 1.00 | -0.015 -> -0.000 | 0.91 -> 0.99 | 0.96 |
| m10_floor_block_03 | m10_0001.tpfbhd | 1.01 -> 1.00 | -0.037 -> +0.002 | 1.03 -> 1.02 | 0.92 |
| m10_stair | m10_0003.tpfbhd | 0.99 -> 1.00 | -0.002 -> +0.001 | 0.89 -> 1.01 | 0.97 |
| m10_floor_block_02 | m10_0001.tpfbhd | 0.99 -> 1.00 | -0.024 -> -0.014 | 0.92 -> 0.99 | 0.97 |
| m10_01_cliff_02 | m10_0000.tpfbhd | 1.01 -> 1.00 | -0.003 -> +0.001 | 0.91 -> 0.97 | 0.96 |
| m10_01_floor_depression | m10_0000.tpfbhd | 1.00 -> 1.00 | -0.010 -> -0.001 | 0.92 -> 1.01 | 0.90 |
| m10_floor_ground_01 | m10_0001.tpfbhd | 1.00 -> 1.00 | -0.004 -> +0.001 | 0.78 -> 1.00 | 0.95 |
| m15_wall_stone_04 | m10_0003.tpfbhd | 1.00 -> 1.00 | -0.003 -> +0.000 | 0.88 -> 1.00 | -0.07 |
| m10_grave_03 | m10_0002.tpfbhd | 1.00 -> 1.00 | +0.040 -> +0.035 | 1.00 -> 1.00 | 1.00 |
| m10_sky | m10_0003.tpfbhd | 1.00 -> 1.00 | +0.129 -> +0.060 | 1.17 -> 0.99 | 0.99 |

## Spec

| texture | archive | fix | metal frac | R mean | B mean |
|---|---|---|---|---|---|
| m10_01_barrel_01_s | m10_0000.tpfbhd | spec-to-qloc+demetal | 0.15 -> 0.03 | 0.69 -> 0.76 | 0.020 -> 0.043 |
| m10_01_cart_01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.86 -> 0.79 | 0.042 -> 0.042 |
| m10_01_chair_01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.86 | 0.040 -> 0.040 |
| m10_01_cliff_01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.83 | 0.025 -> 0.186 |
| m10_01_cliff_02_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.90 | 0.078 -> 0.208 |
| m10_01_cs_handrail_2_s | m10_0000.tpfbhd | demetal | 1.00 -> 0.06 | 0.70 -> 0.70 | 0.031 -> 0.183 |
| m10_01_decal_soot_01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.95 | 0.174 -> 0.108 |
| m10_01_door_10_s | m10_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.84 -> 0.79 | 0.040 -> 0.040 |
| m10_01_floor_29_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.73 | 0.065 -> 0.034 |
| m10_01_floor_depression_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.86 -> 0.84 | 0.137 -> 0.060 |
| m10_01_grass_ground_01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.71 | 0.016 -> 0.016 |
| m10_01_grass_ground_02_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.89 -> 0.91 | 0.029 -> 0.029 |
| m10_01_relief01_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.76 | 0.125 -> 0.039 |
| m10_01_relief02_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.77 | 0.109 -> 0.047 |
| m10_01_stair_29_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.84 | 0.103 -> 0.043 |
| m10_00_torch_01_s | m10_0000.tpfbhd | demetal | 0.79 -> 0.04 | 0.77 -> 0.77 | 0.202 -> 0.158 |
| m10_00_wall_03_metalness_s | m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.72 | 0.031 -> 0.031 |
| m10_01_statue_02_s | m10_0001.tpfbhd | demetal | 0.09 -> 0.00 | 0.89 -> 0.89 | 0.032 -> 0.125 |
| m10_altar_s | m10_0001.tpfbhd | demetal | 0.19 -> 0.08 | 0.71 -> 0.71 | 0.031 -> 0.049 |
| m10_base_dome_stone_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.83 | 0.021 -> 0.021 |
| m10_base_dome_wall_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.80 | 0.022 -> 0.022 |
| m10_base_floor_01_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.82 | 0.020 -> 0.020 |
| m10_base_floor_ground_02_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.84 | 0.028 -> 0.028 |
| m10_base_section_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.81 | 0.014 -> 0.046 |
| m10_base_stair_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.87 | 0.028 -> 0.028 |
| m10_base_wall_01_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.73 | 0.023 -> 0.023 |
| m10_base_wall_02_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.70 | 0.039 -> 0.039 |
| m10_base_wall_03_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.78 | 0.023 -> 0.023 |
| m10_base_wall_04_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.66 | 0.043 -> 0.043 |
| m10_base_wall_arch_02_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.75 | 0.024 -> 0.024 |
| m10_base_wall_arch_03_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.71 | 0.026 -> 0.026 |
| m10_base_wall_arch_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.77 | 0.029 -> 0.029 |
| m10_base_wall_block_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.87 | 0.030 -> 0.030 |
| m10_base_wall_stone_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.80 | 0.024 -> 0.024 |
| m10_cliff_01_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.87 | 0.036 -> 0.036 |
| m10_01_tree_01_s | m10_0001.tpfbhd | demetal | 0.16 -> 0.00 | 0.97 -> 0.97 | 0.031 -> 0.167 |
| m10_door_01_L_s | m10_0001.tpfbhd | demetal | 1.00 -> 0.00 | 0.70 -> 0.70 | 0.031 -> 0.192 |
| m10_floor_block_03_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.90 -> 0.81 | 0.039 -> 0.039 |
| m10_floor_block_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.73 | 0.021 -> 0.021 |
| m10_floor_cobble_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.76 | 0.035 -> 0.035 |
| m10_floor_dirt_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.98 -> 0.80 | 0.036 -> 0.036 |
| m10_01_wall_20_metalness_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.46 -> 0.83 | 0.028 -> 0.157 |
| m10_01_wall_21_s | m10_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.47 -> 0.79 | 0.040 -> 0.138 |
| m10_01_wall_29_s | m10_0001.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.47 -> 0.73 | 0.041 -> 0.041 |
| m10_wall_building_01_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.84 | 0.050 -> 0.021 |
| m10_wall_building_02_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.80 | 0.047 -> 0.047 |
| m10_wall_building_03_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.69 | 0.023 -> 0.023 |
| m10_wall_building_04_eda_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.75 | 0.034 -> 0.034 |
| m10_wall_building_04_s | m10_0003.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.60 -> 0.69 | 0.048 -> 0.021 |
| m10_wall_building_05_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.84 | 0.026 -> 0.057 |
| m10_wall_building_06_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.81 | 0.027 -> 0.027 |
| m10_wall_stone_s | m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.90 | 0.024 -> 0.024 |
| m10_window_grille_a_s | m10_0003.tpfbhd | demetal | 1.00 -> 0.00 | 0.47 -> 0.47 | 0.192 -> 0.192 |
| m10_rust_s | m10_0003.tpfbhd | demetal | 1.00 -> 0.00 | 0.59 -> 0.59 | 0.192 -> 0.192 |

## Not changed

- `m10_00_torch_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_00_wall_03` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_barrel_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cart_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_chair_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_church_00` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cloud_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_floor_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_handrail_2` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_wall_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_wall_02` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_wall_03` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_wall_04` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_cs_wood` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_distant_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_door_10` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_floor_29` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_flower_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_grass_01` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_grass_10` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_grass_20` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_relief02` (map/m10/m10_0000.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_20` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_21` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_23` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_25` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_26` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_27` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_28` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_29` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_31` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_32` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_32_L` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wall_34` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_01_wood_01` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_altar` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_back_ground` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_dome_stone` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_dome_wall` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_floor_01` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_floor_ground_01` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_floor_ground_02` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_section` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_01` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_02` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_03` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_arch` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_arch_02` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_arch_03` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_base_wall_stone` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_door_01` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_door_02` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_door_m3300` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_floor_block` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_floor_cobble` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_floor_dirt` (map/m10/m10_0001.tpfbhd): already within tolerance of PTDE
- `m10_grass_03` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_04` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_05` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_06` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_08` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_10` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grass_11` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grave_01` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_grave_02` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_ivy_01` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_relief_arch` (map/m10/m10_0002.tpfbhd): already within tolerance of PTDE
- `m10_relief_horse` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_relief_venus` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_03` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_04` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_05` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_06` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_roof_edge` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_section_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_stair_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_stair_bridge` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_staircase` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_tree_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_02` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_04` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_04_eda` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_05` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_06` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_08` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_09` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_17` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_19` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_20` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_building_21` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_Pattern_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_Pattern_02` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_Pattern_03` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_wall_Pattern_04` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m15_entrance_wall_01` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m15_entrance_wall_02` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m15_floor_stone_02` (map/m10/m10_0003.tpfbhd): already within tolerance of PTDE
- `m10_01_church_00_s` (map/m10/m10_0000.tpfbhd): live or QLOC copy not packed BC1 (live BC7, QLOC DXT1)
- `m10_01_dirt_01_s` (map/m10/m10_0000.tpfbhd): live or QLOC copy not packed BC1 (live BC7, QLOC DXT1)
- `m10_01_distant_01` (map/m10/m10_0000.tpfbhd): live or QLOC copy not packed BC1 (live BC7, QLOC DXT1)
- `m10_01_distant_01_s` (map/m10/m10_0000.tpfbhd): live or QLOC copy not packed BC1 (live BC7, QLOC DXT1)
- `m10_01_grass_ground_01` (map/m10/m10_0000.tpfbhd): live or QLOC copy not packed BC1 (live BC7, QLOC DXT1)
- `m10_smith_tools_01_s` (map/m10/m10_0003.tpfbhd): real metal (smith tools)
- `m10_smith_tools_04_s` (map/m10/m10_0003.tpfbhd): real metal (smith tools)
- `m10_smith_tools_05_s` (map/m10/m10_0003.tpfbhd): real metal (smith tools)
- `m10_base_floor_ground_02_02` (map/m10/m10_0001.tpfbhd): no PTDE pair
- `m10_sky_02` (map/m10/m10_0003.tpfbhd): no PTDE pair
- `m10_smith_tools_01` (map/m10/m10_0003.tpfbhd): real metal: PTDE-matched albedo would make F0 < 0.2 (dim metal), kept
- `m10_smith_tools_04` (map/m10/m10_0003.tpfbhd): real metal: PTDE-matched albedo would make F0 < 0.2 (dim metal), kept
- `m10_smith_tools_05` (map/m10/m10_0003.tpfbhd): real metal: PTDE-matched albedo would make F0 < 0.2 (dim metal), kept

## Same names outside the m10 block (not patched)

- `m10_01_cliff_01`: map/m12/m12_0000.tpfbhd
- `m10_01_cliff_01_s`: map/m12/m12_0000.tpfbhd
- `m10_01_wall_29_s`: map/m12/m12_0000.tpfbhd
- `m10_base_floor_ground_02_s`: map/m16/m16_0000.tpfbhd, map/m18/m18_0000.tpfbhd
- `m10_base_stair`: map/m18/m18_0000.tpfbhd
- `m10_cliff_01`: map/m16/m16_0000.tpfbhd
- `m10_cliff_01_s`: map/m16/m16_0000.tpfbhd
- `m10_floor_block_03`: map/m12/m12_0000.tpfbhd
- `m10_floor_block_03_s`: map/m12/m12_0000.tpfbhd
- `m10_grass_00`: map/m99/m99_0001.tpfbhd
- `m10_handrail`: map/m12/m12_0000.tpfbhd
- `m10_stair`: map/m12/m12_0000.tpfbhd
- `m10_wall_building_01_s`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m10_wall_building_02_s`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m10_wall_building_03`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m10_wall_building_03_s`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m10_wall_building_05_s`: map/m12/m12_0000.tpfbhd
- `m10_wall_building_16`: map/m15/m15_0000.tpfbhd
- `m10_wall_neatly`: map/m99/m99_0002.tpfbhd
- `m10_wall_stone`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m10_wall_stone_s`: map/m12/m12_0000.tpfbhd, map/m15/m15_0000.tpfbhd
- `m13_n_wall_00`: map/m13/m13_0002.tpfbhd
- `m15_dead_leaf`: map/m15/m15_0000.tpfbhd
- `m15_dead_leaf_base`: map/m15/m15_0000.tpfbhd
- `m15_floor_ground_03`: map/m15/m15_0001.tpfbhd
- `m15_floor_top_01`: map/m15/m15_0001.tpfbhd
- `m15_roof_01`: map/m15/m15_0002.tpfbhd
- `m15_stair`: map/m15/m15_0002.tpfbhd
- `m15_wall_stone_01`: map/m15/m15_0003.tpfbhd
- `m15_wall_stone_02`: map/m15/m15_0003.tpfbhd
- `m15_wall_stone_04`: map/m15/m15_0003.tpfbhd
- `m15_wall_stone_08`: map/m15/m15_0003.tpfbhd

## Choices the lead should know

- **Spec PTDE proxy = QLOC vanilla** (`rc4_backup`). PTDE has no packed spec maps. QLOC converted PTDE's spec to the packed layout, so RC4 spec maps get R (roughness) and B (reflectance) mean/std moved back to QLOC's copy. G (metal) and A are untouched. Many RC4 maps were glossier, so R goes up by as much as ~0.3 (rougher). This also changes the Burg, Parish and Depths.
- **Smith tools left alone** (`m10_smith_tools_01/04/05`, albedo and spec). They are real metal: matching PTDE's darker diffuse would leave 94-100 % of their metal texels with F0 < 0.2. 04/05 therefore stay 5.15x / 3.45x brighter than PTDE (PBR placed ahead of PTDE-first here; the lead decides).
- **Low-correlation pairs** (RC4 redrew the texture, or it is offset): stats matched to PTDE's tone anyway: `m10_door_01_L` (0.18), `m10_relief_king` (0.46), `m10_rust` (0.00), `m15_wall_stone_04` (-0.07).
- **BC7 re-encode**: colour error vs the exact transform is ~0.003 mean (p99 < 0.035). Alpha is re-encoded too: <0.8 % of texels cross the 0.5 alpha-test cut on mips, 0 on mip 0 of the checked textures.

## Not done

- 5 BC7 spec maps (skipped: not packed BC1).
- Loose copies outside the m10_000N archives (no rc4_backup counterpart, not Firelink): `m10_cliff_01`/`m10_cliff_01_s` in `map/m10_01_00_00/m0009b0a10.tpf.dcx` and `m2500b1a10.tpf.dcx`; `m10_ivy_diteal_01`, `m14_b_wall_00(_s)` in `map/m10/m10_9999.tpf.dcx`.
- The same names in other blocks (listed above).
- The QLOC `_L` LOD textures (1.26-1.64x brighter than PTDE).
