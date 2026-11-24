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

### All m13 FLVERs (m13_00_00_00, m13_01_00_00, m13_02_00_00): spec maps ranked by area x sheen

Total spec-mapped LOD0 area 91346784 m2 over 139 maps; 80 maps differ from vanilla (RC4).

| map | area m2 | slots | RC4? | live R p50 | live B mean | live glint | live sssr | live sheen | van R p50 | van B mean | van glint | van sheen | sheen x | top MTDs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| m13_N_tree_02_s | 13310127 | 26 | vanilla | 0.31 | 0.031 | 0.000 | 1.000 | 0.398 | 0.31 | 0.031 | 0.000 | 0.398 | 1.0 | M_9Glass[DSB][L]_Alp.mtd 7, M_9Glass[DSB]_Alp.mtd 5, M_9Glass[DSB].mtd 4 |
| m13_N_floor_12_s | 8765360 | 7 | RC4 | 0.32 | 0.050 | 0.000 | 0.932 | 0.479 | 0.68 | 0.031 | 0.000 | 0.069 | 6.9 | M[DB].mtd 3, M[DB][M].mtd 2, M[DBH][L].mtd 1 |
| m13_n_wall_05_s | 36270003 | 51 | RC4 | 0.73 | 0.179 | 0.000 | 0.002 | 0.047 | 0.59 | 0.008 | 0.006 | 0.320 | 0.1 | M[DB][ML].mtd 15, M_9Glass[DSB][L].mtd 10, M_9Glass[DSB][L]_Alp.mtd 10 |
| m13_N_wall_01_S | 171332 | 247 | vanilla | 1.00 | 0.076 | 0.195 | 0.310 | 1.764 | 1.00 | 0.076 | 0.195 | 1.764 | 1.0 | M[DB][ML].mtd 40, M_9Glass[DSB][L].mtd 37, M_9Glass[DSB].mtd 35 |
| m13_bg_forest_01_s | 6246874 | 2 | RC4 | 0.72 | 0.155 | 0.000 | 0.000 | 0.033 | 0.61 | 0.032 | 0.000 | 0.012 | 2.7 | M[DB].mtd 1, M[DB]_Alp.mtd 1 |
| m13_N_tree_01_s | 4545577 | 53 | vanilla | 0.52 | 0.031 | 0.000 | 0.273 | 0.040 | 0.52 | 0.031 | 0.000 | 0.040 | 1.0 | M_9Glass[DSB][M].mtd 13, M_9Glass[DSB].mtd 11, M_9Glass[DSB][ML].mtd 11 |
| m13_n_wall_14_s | 1960362 | 4 | RC4 | 0.68 | 0.202 | 0.000 | 0.007 | 0.072 | 0.42 | 0.031 | 0.000 | 0.314 | 0.2 | M_9Glass[DSB][M].mtd 2, M_9Glass[DSB].mtd 1, M_9Glass[DSB][ML].mtd 1 |
| m13_B_floor_00_s | 13991 | 49 | RC4 | 0.17 | 0.353 | 0.732 | 0.971 | 7.427 | 0.38 | 0.013 | 0.001 | 0.084 | 88.9 | M_9Glass[DSB][L].mtd 23, M_9Glass[DSB].mtd 17, M_9Glass[DSB][M].mtd 3 |
| m13_mist_s | 10715362 | 3 | vanilla | 0.68 | 0.031 | 0.000 | 0.000 | 0.008 | 0.68 | 0.031 | 0.000 | 0.008 | 1.0 | A13_fog[D]_Alp.mtd 3 |
| m14_N_wall_12_s | 645630 | 12 | RC4 | 0.61 | 0.178 | 0.000 | 0.079 | 0.131 | 0.74 | 0.192 | 0.001 | 0.172 | 0.8 | M[DB][L].mtd 5, M[DB][M].mtd 4, M[DB].mtd 3 |
| m13_N_tree_05_s | 1543799 | 80 | vanilla | 0.50 | 0.031 | 0.000 | 0.293 | 0.040 | 0.50 | 0.031 | 0.000 | 0.040 | 1.0 | M_9Glass[DSB][ML].mtd 17, M_9Glass[DSB][L].mtd 14, M_9Glass[DSB][L]_Alp.mtd 14 |
| m14_N_wall_10_s | 1769653 | 35 | RC4 | 0.74 | 0.134 | 0.000 | 0.000 | 0.031 | 0.84 | 0.192 | 0.000 | 0.027 | 1.2 | M[DB][L].mtd 7, M[DB][L]_Alp.mtd 6, M_1Wood[DSB][ML].mtd 6 |
| m14_N_lava_01_s | 13662 | 4 | RC4 | 0.25 | 0.224 | 0.509 | 1.000 | 3.823 | 0.00 | 0.000 | 0.000 | 0.000 | nan | A14_lava_M_02[DB].mtd 3, A14_lava_M[DB]alp.mtd 1 |
| m14_B_wall_11_s | 381788 | 2 | RC4 | 0.58 | 0.141 | 0.000 | 0.087 | 0.126 | 0.81 | 0.192 | 0.006 | 0.259 | 0.5 | M[DB].mtd 1, M[DB][L].mtd 1 |
| m13_N_tree_00_s | 1287382 | 6 | vanilla | 0.71 | 0.032 | 0.000 | 0.065 | 0.024 | 0.71 | 0.032 | 0.000 | 0.024 | 1.0 | M_9Glass[DSB][M].mtd 2, M_9Glass[DSB][ML].mtd 2, M_9Glass[DSB].mtd 1 |
| m13_n_wall_70_s | 469151 | 13 | RC4 | 0.51 | 0.037 | 0.000 | 0.180 | 0.052 | 0.61 | 0.011 | 0.000 | 0.036 | 1.5 | M_9Glass[DSB]_Alp.mtd 5, M_9Glass[DSB].mtd 3, M_9Glass[DSB][M].mtd 3 |
| m13_N_tree_01hf_s | 814152 | 6 | vanilla | 0.65 | 0.031 | 0.000 | 0.043 | 0.024 | 0.65 | 0.031 | 0.000 | 0.024 | 1.0 | M[D][L]_Alp.mtd 4, M[DB][L]_Alp.mtd 1, M[D]_Alp.mtd 1 |
| m14_N_ground_05_s | 11474 | 4 | RC4 | 0.33 | 0.241 | 0.090 | 0.955 | 1.595 | 0.87 | 0.032 | 0.000 | 0.714 | 2.2 | M[DB][ML].mtd 3, M[DB][M].mtd 1 |
| m13_N_tree_03_s | 324640 | 24 | vanilla | 0.66 | 0.031 | 0.000 | 0.074 | 0.041 | 0.66 | 0.031 | 0.000 | 0.041 | 1.0 | M_9Glass[DSB][ML].mtd 9, M_9Glass[DSB][M].mtd 8, M_9Glass[DSB][L].mtd 7 |
| m13_N_water_00_s | 1052 | 3 | vanilla | 0.02 | 0.031 | 0.000 | 1.000 | 10.000 | 0.02 | 0.031 | 0.000 | 10.000 | 1.0 | A13_waterfall[DSB]_Alp.mtd 1, A13_waterfall[DSB]_Alp_sc2.mtd 1, A13_waterfall[DSB]_Alp_sc1.8.mtd 1 |
| m14_B_wall_12_s | 125585 | 1 | RC4 | 0.62 | 0.125 | 0.000 | 0.038 | 0.082 | 0.81 | 0.192 | 0.006 | 0.287 | 0.3 | M[DB].mtd 1 |
| m13_N_wall_03_add_s | 1958 | 2 | vanilla | 0.21 | 0.233 | 0.299 | 0.873 | 4.579 | 0.21 | 0.233 | 0.299 | 4.579 | 1.0 | M_9Glass[DSB].mtd 1, M_9Glass[DSB][M].mtd 1 |
| m14_B_wall_10_s | 107406 | 1 | RC4 | 0.62 | 0.090 | 0.000 | 0.026 | 0.054 | 0.81 | 0.192 | 0.013 | 0.373 | 0.1 | M[DB].mtd 1 |
| m13_N_wall_13_s | 17023 | 43 | RC4 | 0.39 | 0.073 | 0.017 | 0.715 | 0.313 | 1.00 | 0.022 | 0.013 | 0.139 | 2.3 | M_9Glass[DSB][M].mtd 15, M_9Glass[DSB].mtd 15, M_9Glass[DSB]_Alp.mtd 13 |
| m13_N_wall_12_s | 87692 | 25 | RC4 | 0.60 | 0.096 | 0.000 | 0.004 | 0.048 | 1.00 | 0.022 | 0.013 | 0.139 | 0.3 | M_9Glass[DSB].mtd 12, M_9Glass[DSB][M].mtd 7, M_9Glass[DSB]_Alp.mtd 5 |
| m13_b_floor_05_bone_s | 422 | 4 | RC4 | 0.09 | 0.138 | 0.956 | 0.998 | 8.904 | 0.30 | 0.031 | 0.000 | 1.055 | 8.4 | M[DB][ML].mtd 2, M[DB].mtd 1, M_9Glass[DSB][L].mtd 1 |
| m13_bg_forest_02_s | 614940 | 1 | RC4 | 1.00 | 0.029 | 0.000 | 0.000 | 0.005 | 0.67 | 0.038 | 0.000 | 0.015 | 0.4 | M[DB]_Alp.mtd 1 |
| m13_mush_01_s | 5456 | 7 | RC4 | 0.42 | 0.205 | 0.001 | 0.657 | 0.478 | 0.28 | 0.032 | 0.000 | 0.442 | 1.1 | M_9Glass[DSB][ML].mtd 4, M_9Glass[DSB][M].mtd 2, M_9Glass[DSB].mtd 1 |
| m13_B_wall_00_s | 8783 | 95 | RC4 | 0.51 | 0.180 | 0.003 | 0.214 | 0.250 | 0.56 | 0.010 | 0.000 | 0.023 | 11.1 | M[DB][L]_Alp.mtd 18, M[DB][L].mtd 17, M[DB].mtd 15 |
| m13_N_tree_06_s | 69130 | 22 | vanilla | 0.55 | 0.031 | 0.000 | 0.217 | 0.028 | 0.55 | 0.031 | 0.000 | 0.028 | 1.0 | M_9Glass[DSB][ML].mtd 8, M_9Glass[DSB][M].mtd 5, M_9Glass[DSB][L]_Alp.mtd 4 |

Area-weighted over all m13 spec maps: sheen live 0.139 vs vanilla 0.212 (x0.7); B mean 0.108 vs 0.027 (x4.0); glint 0.001 vs 0.003; sssr share 0.268 vs 0.302.