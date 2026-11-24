# Silver Knight / Ornstein albedo fix (staged build)

| texture | format | before | after | PTDE | gain RGB | corr vs PTDE | clipped |
|---|---|---|---|---|---|---|---|
| c5270_HD_A_9470 (boss + parts) | BC7 1024x1024 | 0.329 | 0.256 | 0.255 | 0.78 0.78 0.77 | 0.981 | clip 0.000->0.000 |
| c5270_BD_A_9470_1 (boss + parts) | BC7 2048x2048 | 0.339 | 0.265 | 0.265 | 0.78 0.78 0.78 | 0.989 | clip 0.000->0.000 |
| c5270_BD_A_9470_2 (boss + parts) | BC7 1024x2048 | 0.232 | 0.181 | 0.176 | 0.78 0.78 0.78 | 0.901 | clip 0.000->0.000 |
| c5270_AM_A_9470 (boss + parts) | BC7 1024x1024 | 0.372 | 0.290 | 0.289 | 0.78 0.78 0.78 | 0.977 | clip 0.000->0.000 |
| c5270_LG_M_9470 (boss + parts) | BC7 1024x2048 | 0.273 | 0.213 | 0.213 | 0.78 0.78 0.78 | 0.999 | clip 0.000->0.000 |
| c5270_WP_A_1102 | BC7 512x2048 | 0.251 | 0.367 | 0.366 | 1.46 1.46 1.45 | 0.932 | clip 0.000->0.000 |
| LG_F_9470_LG_M_9470 (parts) | DXT1 512x1024 | 0.270 | 0.211 | 0.213 | 0.80 0.79 0.74 | 0.983 | clip 0.000->0.000 |
| WP_A_1102 (parts) | BC7 256x1024 | 0.488 | 0.367 | 0.366 | 0.76 0.75 0.69 | 0.841 | clip 0.003->0.000 |
| c2410_HD_A_9560 (<- parts HD_A_9560) | BC7 1024x1024 | 0.433 | 0.266 | 0.265 | copy | 0.990 | |
| c2410_BD_A_9560_1 (<- parts BD_A_9560) | BC7 2048x2048 | 0.370 | 0.195 | 0.193 | copy | 0.980 | |
| c2410_BD_A_9560_2 (<- parts BD_A_9560) | BC7 1024x2048 | 0.352 | 0.120 | 0.106 | copy | 0.993 | |
| c2410_AM_A_9560 (<- parts AM_A_9560) | BC7 1024x1024 | 0.389 | 0.203 | 0.200 | copy | 0.992 | |
| c2410_LG_M_9560 (<- parts LG_M_9560) | BC7 1024x2048 | 0.365 | 0.204 | 0.203 | copy | 0.977 | |
| c2410_WP_A_0212 (<- parts WP_A_0212) | BC7 512x2048 | 0.322 | 0.199 | 0.198 | copy | 0.990 | |

Parts textures replaced: AM_A_9470.partsbnd.dcx:AM_A_9470, AM_A_9470_M.partsbnd.dcx:AM_A_9470, BD_A_9470.partsbnd.dcx:BD_A_9470_1, BD_A_9470.partsbnd.dcx:BD_A_9470_2, BD_A_9470_M.partsbnd.dcx:BD_A_9470_1, BD_A_9470_M.partsbnd.dcx:BD_A_9470_2, HD_A_9470.partsbnd.dcx:HD_A_9470, HD_A_9470_M.partsbnd.dcx:HD_A_9470, LG_F_9470.partsbnd.dcx:LG_F_9470_LG_M_9470, LG_F_9470_M.partsbnd.dcx:LG_F_9470_LG_M_9470, LG_M_9470.partsbnd.dcx:LG_M_9470, LG_M_9470_M.partsbnd.dcx:LG_M_9470

## Staged files

| file | live md5 | staged md5 |
|---|---|---|
| chr\c2410.chrbnd.dcx | 5e756bd9 | 22a4af88 |
| chr\c2410.chrtpfbdt | 397db538 | 8cb073bd |
| chr\c5270.chrbnd.dcx | 066b045e | eff96e16 |
| chr\c5270.chrtpfbdt | 4e200850 | 5ee2697d |
| parts\AM_A_9470.partsbnd.dcx | d717bb9d | 93277501 |
| parts\AM_A_9470_M.partsbnd.dcx | 79843725 | e4fceba4 |
| parts\BD_A_9470.partsbnd.dcx | 164261d1 | 4aab3ddd |
| parts\BD_A_9470_M.partsbnd.dcx | cb77773a | 6b3dbe6f |
| parts\HD_A_9470.partsbnd.dcx | 1a5ad782 | 5aaba051 |
| parts\HD_A_9470_M.partsbnd.dcx | bbc874cf | da1f19db |
| parts\LG_F_9470.partsbnd.dcx | 2805eebd | d5f7ba23 |
| parts\LG_F_9470_M.partsbnd.dcx | 842255e3 | 36a9fbd8 |
| parts\LG_M_9470.partsbnd.dcx | 3db51eed | 7d764acc |
| parts\LG_M_9470_M.partsbnd.dcx | 2d9afe58 | d0d8cab9 |
| parts\WP_A_1102.partsbnd.dcx | d5e78755 | 90417144 |
