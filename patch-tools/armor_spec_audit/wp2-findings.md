# Weapons pass 2 — PTDE-style metal gloss (2026-11-24)

**Status: STAGED, NOT INSTALLED.** `staged_wp2/parts/` = 133 archives, `staged_wp2/manifest.json` = generic LIST
({staged, live, live_md5, staged_md5}, live relative to the game root, plus `textures`). Install with
`install_lanes.py install wp2`. Every staged archive is byte-verified: non-TPF entries and untouched textures are identical;
replaced specs equal the built DDS, decode, and keep the same size, DDS format and TPF byte. Re-read md5s match.

## What changed
- Script `wp2_gloss.py` (build | stage | sheets). Rule = shared `ptde_gloss.remap_rough`, imported unchanged: R on metal texels (G ≥ .5) only.
- Base = the installed weapon specs. Live md5 == staged_wp for all 193 except WP_A_1102 (os lane; skipped as asked).
  R was remapped on their exact pre-encode PNGs (`work/wp/spec`), so G/B/A going in are bit-identical to what was installed.
  After re-encode, G/B drift vs the live DDS is ≤ 2.316 /255 mean abs error per texture (shared BC block endpoints).
- PTDE = `wp_islands.ptde_aligned2` (corr-gated) for all 132; `ptde_blur` 1.5 where PTDE is ≤ half the albedo width
  (72 textures), otherwise 0.7.
- 132 specs remapped (128 BC7, 4 BC1 kept BC1).
  60 have no metal texels (G < .5 everywhere: leather, wet and C_ MTDs) and are left untouched, not restaged.
- Not touched by this rule: the `hi` parts (metal textured on leather MTDs, G=0): 0502 0602 0605 0721 0904 0908 0913 1530
  and part of 1528/1538. They stay as they are until their MTD is changed to P_Metal.
- Gloss-depth guard (final module): remapped R is BLENDED with live R by k (Rn = R + k·(Rn − R), gloss end 0.22).
  k < 1 on 12 textures: WP_A_0104 Priscilla's Dagger (k 0.56), WP_A_0105  (k 0.80), WP_A_0110 Gold Tracer (k 0.38), WP_A_0111 Dark Silver Tracer (k 0.46), WP_A_0200 Broken Straight Sword (k 0.58), WP_A_0221 Black Knight Greatsword (k 0.85), WP_A_0272 Straight Sword Hilt (k 0.63), WP_A_0722  (k 0.41), WP_A_1514 Black Knight Shield (k 0.95), WP_A_1532 Havel's Greatshield (k 0.90), WP_A_1542 Effigy Shield (k 0.92), WP_A_1545 Black Iron Greatshield (k 0.86). k=1 maps are unchanged by this revision.
- Built with the CURRENT `ptde_gloss.py` (2026-11-24 revision: the "never duller than live at the median" clamp
  applies to all textures). Rebuilt + restaged after that change; no texture ends with a higher metal R median than live
  (49 textures sit at the live median, i.e. were clamped or barely moved).
- Rebuilt again for the `ptde_gloss.py` floor change (floor = min(0.12, live metal R p10)): 4 textures have live metal
  R p10 < 0.12 (0230, 0652_L, 1518, 1538); 3 changed (0230 p10 0.12→0.00, 0652_L 0.12→0.12, 1538 0.12→0.10),
  1518 unchanged (its remapped R never reached the floor). Restaged; `install_lanes.py check wp2`: 133 to install, 0 changed.
- Final rebuild (2026-11-24) for the k-blend change: the whole batch re-run; exactly the 12 k<1 maps changed (e.g. 0111
  R p10/50/90 0.47/0.61/0.70 -> 0.36/0.72/0.85, 0105 0.31/0.57/0.70 -> 0.35/0.62/0.76); the p10<0.12 maps (all k=1) are
  identical to the floor-change build. Restaged; `install_lanes.py check wp2`: 133 to install, 0 changed.

## Sheets — `sheets/wp2/`
`topNN_<spec>.png` = the 20 most-changed (mean |ΔR| over metal); `icon_<spec>.png` = Balder Side Sword (0202),
Black Knight Sword (0259), Grass Crest Shield (1517), Crest Shield (1535), Silver Knight Shield (WP_M_1533).
Dragonslayer Spear = WP_A_1102, skipped (os lane). Columns: albedo | G | R before | R after | lit before | lit after,
plus `*_crop.png` = full-res lit before|after at the densest metal.
The largest changes are metal whose rough end sat at R ≈ 0.9–1.0 before (0105, 0111, 1519, 1507, 0260 ...): it now tops out at r_rough ≈ 0.70.

## Per texture (metal texels): k, R p10/p50/p90 before → after, mean |ΔR|
| spec | weapon | fmt | k | blur | R before | R after | mean |ΔR| |
|---|---|---|---|---|---|---|---|
| WP_A_0100_s | Dagger | BC7 | 1.00 | 1.5 | 0.22/0.29/0.79 | 0.12/0.30/0.55 | 0.187 |
| WP_A_0101_s | Bandit's Knife | BC7 | 1.00 | 1.5 | 0.29/0.47/0.68 | 0.20/0.40/0.70 | 0.167 |
| WP_A_0102_s | Jagged Ghost Blade | BC7 | 1.00 | 1.5 | 0.27/0.29/0.32 | 0.22/0.26/0.32 | 0.035 |
| WP_A_0103_s | Ghost Blade | BC7 | 1.00 | 1.5 | 0.26/0.29/0.80 | 0.12/0.29/0.57 | 0.190 |
| WP_A_0104_s | Priscilla's Dagger | BC7 | 0.56 | 0.7 | 0.16/0.54/0.65 | 0.17/0.52/0.69 | 0.073 |
| WP_A_0105_s |  | BC7 | 0.80 | 1.5 | 0.63/0.97/1.00 | 0.35/0.62/0.76 | 0.337 |
| WP_A_0106_mailbreaker_s | Mail Breaker | BC7 | 1.00 | 1.5 | 0.25/0.27/0.29 | 0.22/0.24/0.29 | 0.025 |
| WP_A_0107_s | Parrying Dagger | BC7 | 1.00 | 1.5 | 0.23/0.28/0.31 | 0.22/0.26/0.31 | 0.019 |
| WP_A_0110_s | Gold Tracer | BC7 | 0.38 | 1.5 | 0.29/0.32/0.69 | 0.19/0.32/0.41 | 0.078 |
| WP_A_0111_s | Dark Silver Tracer | BC7 | 0.46 | 1.5 | 0.39/0.96/0.98 | 0.35/0.72/0.84 | 0.179 |
| WP_A_0200_s | Broken Straight Sword | BC7 | 0.58 | 1.5 | 0.47/0.78/0.93 | 0.32/0.62/0.78 | 0.151 |
| WP_A_0201_s | Longsword | BC7 | 1.00 | 1.5 | 0.22/0.36/0.72 | 0.12/0.36/0.59 | 0.200 |
| WP_A_0202_s | Balder Side Sword | BC7 | 1.00 | 1.5 | 0.25/0.26/0.49 | 0.15/0.26/0.43 | 0.069 |
| WP_A_0203_s | Crystal Straight Sword | BC7 | 1.00 | 1.5 | 0.29/0.50/0.57 | 0.22/0.50/0.69 | 0.132 |
| WP_A_0204_s | Broadsword | BC7 | 1.00 | 1.5 | 0.25/0.29/0.75 | 0.12/0.29/0.51 | 0.189 |
| WP_A_0206_s | Bastard Sword | BC7 | 1.00 | 1.5 | 0.23/0.28/0.32 | 0.22/0.27/0.32 | 0.021 |
| WP_A_0207_s | Shortsword | BC7 | 1.00 | 1.5 | 0.25/0.28/0.31 | 0.22/0.25/0.31 | 0.032 |
| WP_A_0208_s | Zweihander | BC7 | 1.00 | 1.5 | 0.22/0.28/0.32 | 0.22/0.27/0.32 | 0.017 |
| WP_A_0210_s | Man-serpent Greatsword | BC7 | 1.00 | 1.5 | 0.32/0.38/0.47 | 0.21/0.37/0.59 | 0.139 |
| WP_A_0211_s | Flamberge | BC7 | 1.00 | 1.5 | 0.39/0.42/0.43 | 0.22/0.40/0.55 | 0.070 |
| WP_A_0212_s | Silv. Knight Str. Sword | BC7 | 1.00 | 1.5 | 0.39/0.40/0.75 | 0.22/0.40/0.69 | 0.139 |
| WP_A_0221_s | Black Knight Greatsword | BC7 | 0.85 | 1.5 | 0.26/0.42/0.49 | 0.21/0.42/0.57 | 0.064 |
| WP_A_0230_s | Velka's Rapier | BC7 | 1.00 | 1.5 | 0.00/0.16/0.71 | 0.00/0.16/0.48 | 0.107 |
| WP_A_0251_s | Greatsword | BC7 | 1.00 | 1.5 | 0.26/0.28/0.29 | 0.22/0.25/0.29 | 0.029 |
| WP_A_0252_s | Butcher Knife | BC7 | 1.00 | 0.7 | 0.26/0.39/0.48 | 0.20/0.39/0.59 | 0.124 |
| WP_A_0258_s | Moonlight Greatsword | BC7 | 1.00 | 0.7 | 0.22/0.27/0.32 | 0.19/0.27/0.31 | 0.026 |
| WP_A_0259_s | Black Knight Sword | BC7 | 1.00 | 1.5 | 0.40/0.67/0.75 | 0.22/0.50/0.70 | 0.181 |
| WP_A_0260_s | Darksword | BC7 | 1.00 | 0.7 | 0.22/0.41/1.00 | 0.12/0.41/0.57 | 0.276 |
| WP_A_0263_s | Crystal Greatsword | BC7 | 1.00 | 0.7 | 0.30/0.61/0.75 | 0.22/0.49/0.70 | 0.151 |
| WP_A_0264_s | Barbed Straight Sword | BC7 | 1.00 | 0.7 | 0.35/0.49/1.00 | 0.19/0.45/0.71 | 0.199 |
| WP_A_0265_s |  | BC7 | 1.00 | 0.7 | 0.28/0.30/0.80 | 0.12/0.30/0.61 | 0.253 |
| WP_A_0266_s | Claymore | BC7 | 1.00 | 0.7 | 0.21/0.28/0.32 | 0.22/0.27/0.32 | 0.015 |
| WP_A_0267_s | Greatsword of Artorias | BC7 | 1.00 | 0.7 | 0.25/0.45/0.49 | 0.20/0.45/0.59 | 0.070 |
| WP_A_0268_s | Great Lord Greatsword | BC7 | 1.00 | 0.7 | 0.35/0.46/0.54 | 0.20/0.41/0.67 | 0.104 |
| WP_A_0269_s | Greatsword of Artorias | BC7 | 1.00 | 0.7 | 0.26/0.48/0.50 | 0.14/0.48/0.54 | 0.059 |
| WP_A_0271_s | Astora's Straight Sword | BC7 | 1.00 | 0.7 | 0.34/0.68/0.77 | 0.21/0.46/0.70 | 0.245 |
| WP_A_0272_s | Straight Sword Hilt | BC7 | 0.63 | 0.7 | 0.45/0.78/0.97 | 0.30/0.62/0.79 | 0.160 |
| WP_A_0274_s | Abyss Greatsword | BC7 | 1.00 | 0.7 | 0.35/0.45/0.84 | 0.22/0.41/0.72 | 0.113 |
| WP_A_0280_s | Server | BC7 | 1.00 | 0.7 | 0.22/0.36/0.52 | 0.16/0.36/0.60 | 0.084 |
| WP_A_0284_s | Murakumo | BC7 | 1.00 | 0.7 | 0.38/0.74/0.85 | 0.21/0.47/0.70 | 0.225 |
| WP_A_0300_s | Rapier | BC7 | 1.00 | 0.7 | 0.26/0.29/0.33 | 0.21/0.27/0.33 | 0.028 |
| WP_A_0301_estoc_s | Estoc | BC7 | 1.00 | 0.7 | 0.26/0.29/0.30 | 0.22/0.25/0.30 | 0.033 |
| WP_A_0302_s | Ricard's Rapier | BC7 | 1.00 | 0.7 | 0.23/0.27/0.31 | 0.22/0.25/0.31 | 0.019 |
| WP_A_0400_s | Scimitar | BC7 | 1.00 | 0.7 | 0.28/0.29/0.81 | 0.12/0.29/0.57 | 0.188 |
| WP_A_0401_s | Falchion | BC7 | 1.00 | 0.7 | 0.28/0.29/0.32 | 0.22/0.27/0.32 | 0.027 |
| WP_A_0402_s | Uchigatana | BC7 | 1.00 | 0.7 | 0.22/0.28/0.31 | 0.21/0.28/0.31 | 0.018 |
| WP_A_0403_s | Shotel | BC7 | 1.00 | 0.7 | 0.25/0.28/0.32 | 0.21/0.25/0.32 | 0.025 |
| WP_A_0406_s | Painting Guardian Sword | BC7 | 1.00 | 0.7 | 0.45/0.50/0.53 | 0.20/0.50/0.63 | 0.131 |
| WP_A_0450_s | Washing Pole | BC7 | 1.00 | 0.7 | 0.23/0.27/0.30 | 0.21/0.25/0.29 | 0.021 |
| WP_A_0452_s | Iaito | BC7 | 1.00 | 0.7 | 0.25/0.28/0.81 | 0.12/0.28/0.58 | 0.138 |
| WP_A_0503_s | Crescent Axe | BC7 | 1.00 | 0.7 | 0.26/0.29/0.55 | 0.12/0.29/0.42 | 0.119 |
| WP_A_0504_s | Greataxe | BC7 | 1.00 | 1.5 | 0.25/0.29/0.31 | 0.22/0.27/0.31 | 0.025 |
| WP_A_0505_s | Battle Axe | BC7 | 1.00 | 0.7 | 0.21/0.29/0.33 | 0.22/0.29/0.33 | 0.041 |
| WP_A_0507_s | Black Knight Greataxe | BC7 | 1.00 | 1.5 | 0.27/0.36/0.47 | 0.19/0.36/0.56 | 0.081 |
| WP_A_0508_s | Golem Axe | BC1 | 1.00 | 0.7 | 0.25/0.68/0.71 | 0.19/0.56/0.70 | 0.098 |
| WP_A_0509_s | Gargoyle Tail Axe | BC7 | 1.00 | 1.5 | 0.32/0.61/0.74 | 0.20/0.53/0.71 | 0.181 |
| WP_A_0603_s | Morning Star | BC7 | 1.00 | 1.5 | 0.28/0.29/0.32 | 0.22/0.27/0.32 | 0.029 |
| WP_A_0604_s | Warpick | BC7 | 1.00 | 0.7 | 0.23/0.28/0.32 | 0.22/0.26/0.32 | 0.027 |
| WP_A_0606_s | Mace | BC7 | 1.00 | 0.7 | 0.27/0.29/0.32 | 0.22/0.26/0.32 | 0.034 |
| WP_A_0608_s | Grant | BC7 | 1.00 | 0.7 | 0.26/0.31/0.33 | 0.21/0.29/0.33 | 0.023 |
| WP_A_0652_L_s | Smough's Hammer | BC7 | 1.00 | 0.7 | 0.02/0.16/0.33 | 0.12/0.16/0.22 | 0.121 |
| WP_A_0652_s | Smough's Hammer | BC7 | 1.00 | 0.7 | 0.45/0.54/0.58 | 0.21/0.40/0.70 | 0.156 |
| WP_A_0656_s | Blacksmith Hammer | BC7 | 1.00 | 0.7 | 0.22/0.45/0.60 | 0.20/0.45/0.69 | 0.071 |
| WP_A_0658_s | Hammer of Vamos | BC7 | 1.00 | 0.7 | 0.30/0.55/0.71 | 0.19/0.44/0.71 | 0.104 |
| WP_A_0700_s | Spear | BC7 | 1.00 | 0.7 | 0.23/0.26/0.29 | 0.21/0.25/0.29 | 0.035 |
| WP_A_0702_longspear_s | Winged Spear | BC7 | 1.00 | 0.7 | 0.21/0.26/0.28 | 0.22/0.23/0.28 | 0.018 |
| WP_A_0703_s | Partizan | BC7 | 1.00 | 0.7 | 0.26/0.29/0.32 | 0.21/0.26/0.32 | 0.035 |
| WP_A_0720_s | Channeler's Trident | BC7 | 1.00 | 0.7 | 0.45/0.45/0.72 | 0.16/0.45/0.65 | 0.155 |
| WP_A_0722_s |  | BC7 | 0.41 | 0.7 | 0.24/0.33/0.33 | 0.25/0.33/0.33 | 0.012 |
| WP_A_0730_s | Titanite Catch Pole | BC7 | 1.00 | 0.7 | 0.37/0.62/0.71 | 0.21/0.49/0.70 | 0.191 |
| WP_A_0731_s | Black Knight Halberd | BC7 | 1.00 | 1.5 | 0.21/0.27/0.34 | 0.20/0.27/0.33 | 0.023 |
| WP_A_0740_s | Four-pronged Plow | BC7 | 1.00 | 0.7 | 0.26/0.30/0.33 | 0.22/0.27/0.33 | 0.032 |
| WP_A_0801_Scythe_s | Great Scythe | BC7 | 1.00 | 0.7 | 0.23/0.29/0.32 | 0.21/0.29/0.32 | 0.042 |
| WP_A_0802_s | Lucerne | BC7 | 1.00 | 0.7 | 0.25/0.28/0.30 | 0.21/0.24/0.29 | 0.031 |
| WP_A_0803_s | Scythe | BC1 | 1.00 | 0.7 | 0.22/0.29/0.33 | 0.21/0.29/0.32 | 0.059 |
| WP_A_0804_s | Halberd | BC7 | 1.00 | 0.7 | 0.35/0.61/0.75 | 0.21/0.46/0.70 | 0.144 |
| WP_A_0805_s | Giant's Halberd | BC7 | 1.00 | 0.7 | 0.29/0.42/0.52 | 0.17/0.42/0.59 | 0.115 |
| WP_A_0810_s | Lifehunt Scythe | BC7 | 1.00 | 0.7 | 0.26/0.29/0.31 | 0.22/0.26/0.31 | 0.030 |
| WP_A_0902_s | Talisman | BC7 | 1.00 | 0.7 | 0.53/0.64/0.77 | 0.28/0.48/0.74 | 0.151 |
| WP_A_0905_s | Ivory Talisman | BC7 | 1.00 | 0.7 | 0.42/0.48/0.65 | 0.20/0.38/0.72 | 0.154 |
| WP_A_0915_s | Tin Crystallization Ctlyst. | BC7 | 1.00 | 0.7 | 0.24/0.28/0.29 | 0.21/0.25/0.29 | 0.028 |
| WP_A_1000_s | Caestus | BC7 | 1.00 | 1.5 | 0.22/0.24/0.35 | 0.20/0.23/0.30 | 0.035 |
| WP_A_1002_s | Claw | BC7 | 1.00 | 0.7 | 0.21/0.26/0.30 | 0.22/0.26/0.30 | 0.012 |
| WP_A_1100_WingedSpear_s | Pike | BC7 | 1.00 | 0.7 | 0.26/0.29/0.31 | 0.22/0.27/0.31 | 0.023 |
| WP_A_1101_s | Silver Knight Spear | BC7 | 1.00 | 0.7 | 0.39/0.39/0.42 | 0.22/0.30/0.54 | 0.133 |
| WP_A_1305_s | Darkmoon Bow | BC7 | 1.00 | 0.7 | 0.38/0.59/0.94 | 0.18/0.56/0.71 | 0.203 |
| WP_A_1360_s | Dragonslayer Greatbow | BC7 | 1.00 | 0.7 | 0.39/0.41/0.52 | 0.21/0.41/0.62 | 0.124 |
| WP_A_1399_s | Large Arrow | BC7 | 1.00 | 0.7 | 0.58/0.68/0.78 | 0.22/0.42/0.68 | 0.243 |
| WP_A_1401_s | Light Crossbow | BC7 | 1.00 | 0.7 | 0.26/0.29/0.32 | 0.21/0.26/0.32 | 0.032 |
| WP_A_1402_s | Heavy Crossbow | BC7 | 1.00 | 1.5 | 0.22/0.29/0.31 | 0.21/0.26/0.31 | 0.026 |
| WP_A_1404_s | Sniper Crossbow | BC7 | 1.00 | 1.5 | 0.19/0.29/0.48 | 0.17/0.29/0.43 | 0.048 |
| WP_A_1405_s | Avelyn | BC7 | 1.00 | 0.7 | 0.26/0.29/0.31 | 0.21/0.25/0.31 | 0.035 |
| WP_A_1501_s | Target Shield | BC7 | 1.00 | 1.5 | 0.47/0.55/0.58 | 0.22/0.54/0.69 | 0.134 |
| WP_A_1502_s | Hollow Soldier Shield | BC7 | 1.00 | 1.5 | 0.41/0.48/0.56 | 0.21/0.40/0.62 | 0.114 |
| WP_A_1503_s | Cracked Round Shield | BC7 | 1.00 | 1.5 | 0.14/0.34/0.59 | 0.21/0.34/0.58 | 0.066 |
| WP_A_1504_s | Balder Shield | BC7 | 1.00 | 1.5 | 0.42/0.45/0.58 | 0.20/0.37/0.69 | 0.133 |
| WP_A_1505_s | Tower Shield | BC7 | 1.00 | 1.5 | 0.25/0.47/0.51 | 0.21/0.44/0.63 | 0.102 |
| WP_A_1507_s | Spiked Shield | BC7 | 1.00 | 1.5 | 0.37/0.63/1.00 | 0.20/0.45/0.70 | 0.284 |
| WP_A_1509_s | Crystal Shield | BC7 | 1.00 | 1.5 | 0.37/0.52/0.58 | 0.20/0.45/0.69 | 0.132 |
| WP_A_1511_s | Sunlight Shield | BC7 | 1.00 | 1.5 | 0.22/0.30/0.38 | 0.22/0.28/0.38 | 0.051 |
| WP_A_1513_s | Tower Kite Shield | BC7 | 1.00 | 1.5 | 0.33/0.38/0.60 | 0.16/0.38/0.64 | 0.102 |
| WP_A_1514_s | Black Knight Shield | BC7 | 0.95 | 1.5 | 0.55/0.73/0.75 | 0.23/0.58/0.70 | 0.184 |
| WP_A_1515_s | Heater Shield | BC1 | 1.00 | 1.5 | 0.35/0.49/0.53 | 0.22/0.45/0.64 | 0.097 |
| WP_A_1516_s | Knight Shield | BC7 | 1.00 | 1.5 | 0.33/0.55/0.72 | 0.20/0.44/0.70 | 0.184 |
| WP_A_1517_s | Grass Crest Shield | BC7 | 1.00 | 1.5 | 0.26/0.36/0.45 | 0.21/0.33/0.55 | 0.058 |
| WP_A_1518_s | Red and White Round Shield | BC7 | 1.00 | 1.5 | 0.09/0.32/0.38 | 0.16/0.32/0.34 | 0.060 |
| WP_A_1519_s | Iron Round Shield | BC7 | 1.00 | 1.5 | 0.57/0.79/0.90 | 0.20/0.51/0.70 | 0.289 |
| WP_A_1520_s | Spider Shield | BC7 | 1.00 | 1.5 | 0.22/0.31/0.39 | 0.22/0.28/0.39 | 0.029 |
| WP_A_1522_s | Wooden Shield | BC7 | 1.00 | 1.5 | 0.20/0.39/0.61 | 0.21/0.37/0.70 | 0.100 |
| WP_A_1525_s | Small Leather Shield | BC7 | 1.00 | 1.5 | 0.31/0.38/0.42 | 0.19/0.38/0.51 | 0.073 |
| WP_A_1527_s | Giant Shield | BC7 | 1.00 | 1.5 | 0.32/0.44/0.61 | 0.22/0.42/0.69 | 0.119 |
| WP_A_1528_s | Buckler | BC7 | 1.00 | 1.5 | 0.51/0.62/0.74 | 0.22/0.46/0.70 | 0.177 |
| WP_A_1529_s | Eagle Shield | BC7 | 1.00 | 1.5 | 0.50/0.55/0.62 | 0.22/0.53/0.70 | 0.136 |
| WP_A_1531_s | Crystal Ring Shield | BC7 | 1.00 | 1.5 | 0.27/0.30/0.33 | 0.22/0.29/0.33 | 0.025 |
| WP_A_1532_s | Havel's Greatshield | BC7 | 0.90 | 1.5 | 0.55/0.71/0.79 | 0.25/0.45/0.71 | 0.225 |
| WP_A_1534_s | Greatshield of Artorias | BC7 | 1.00 | 1.5 | 0.26/0.29/0.31 | 0.22/0.26/0.31 | 0.024 |
| WP_A_1535_s | Crest Shield | BC7 | 1.00 | 1.5 | 0.34/0.39/0.43 | 0.20/0.39/0.54 | 0.083 |
| WP_A_1536_s | Warrior's Round Shield | BC7 | 1.00 | 1.5 | 0.22/0.27/0.32 | 0.17/0.27/0.28 | 0.041 |
| WP_A_1537_s | Caduceus Kite Shield | BC7 | 1.00 | 1.5 | 0.20/0.32/0.44 | 0.21/0.32/0.44 | 0.039 |
| WP_A_1538_s | Caduceus Round Shield | BC7 | 1.00 | 1.5 | 0.09/0.46/0.66 | 0.10/0.46/0.60 | 0.123 |
| WP_A_1540_s | Bonewheel Shield | BC7 | 1.00 | 1.5 | 0.21/0.26/0.29 | 0.22/0.25/0.29 | 0.033 |
| WP_A_1541_s | Dragon Crest Shield | BC7 | 1.00 | 1.5 | 0.31/0.34/0.45 | 0.20/0.34/0.43 | 0.081 |
| WP_A_1542_s | Effigy Shield | BC7 | 0.92 | 1.5 | 0.31/0.69/0.95 | 0.21/0.52/0.72 | 0.196 |
| WP_A_1543_s | Sanctus | BC7 | 1.00 | 1.5 | 0.43/0.48/0.83 | 0.22/0.42/0.70 | 0.155 |
| WP_A_1544_s | Bloodshield | BC7 | 1.00 | 1.5 | 0.26/0.28/0.31 | 0.22/0.25/0.31 | 0.032 |
| WP_A_1545_s | Black Iron Greatshield | BC7 | 0.86 | 1.5 | 0.37/0.42/0.63 | 0.21/0.42/0.63 | 0.110 |
| WP_A_1547_s |  | BC7 | 1.00 | 1.5 | 0.21/0.24/0.28 | 0.22/0.24/0.28 | 0.015 |
| WP_A_1548_s |  | BC1 | 1.00 | 1.5 | 0.15/0.18/0.21 | 0.18/0.18/0.19 | 0.021 |
| WP_A_1549_s |  | BC7 | 1.00 | 1.5 | 0.26/0.29/0.32 | 0.22/0.28/0.32 | 0.022 |
| WP_A_1550_s | Cleansing Greatshield | BC7 | 1.00 | 1.5 | 0.38/0.44/0.48 | 0.22/0.37/0.60 | 0.110 |
| WP_M_0231_s | Sunlight Straight Sword | BC7 | 1.00 | 1.5 | 0.35/0.49/0.61 | 0.21/0.44/0.67 | 0.099 |
| WP_M_1533_s | Silver Knight Shield | BC7 | 1.00 | 1.5 | 0.39/0.42/0.81 | 0.20/0.42/0.68 | 0.167 |

No metal, unchanged: WP_A_0213 WP_A_0220 WP_A_0240 WP_A_0270 WP_A_0273 WP_A_0281 WP_A_0282 WP_A_0291 WP_A_0451 WP_A_0502 WP_A_0506 WP_A_0510 WP_A_0600_club WP_A_0601 WP_A_0602_cadel WP_A_0605 WP_A_0607 WP_A_0651 WP_A_0653 WP_A_0654 WP_A_0655 WP_A_0657 WP_A_0659 WP_A_0710 WP_A_0721 WP_A_0811 WP_A_0901 WP_A_0903 WP_A_0904 WP_A_0906 WP_A_0907 WP_A_0908 WP_A_0909 WP_A_0910 WP_A_0912 WP_A_0913 WP_A_0914 WP_A_0916 WP_A_0920 WP_A_0921 WP_A_1003 WP_A_1103 WP_A_1200 WP_A_1201 WP_A_1210 WP_A_1300 WP_A_1301 WP_A_1302 WP_A_1304 WP_A_1361 WP_A_1510 WP_A_1521 WP_A_1523 WP_A_1524 WP_A_1526 WP_A_1530 WP_A_1539 WP_A_1546 WP_A_1700 WP_A_1801
