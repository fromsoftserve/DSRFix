# Weapons lane (parts/WP_*) — spec + normal rebuild findings (2026-11-23)

**Status: STAGED, NOT INSTALLED.** 194 archive copies in `staged_wp/parts/`, manifest `staged_wp/manifest.json`
(live md5, staged md5, replaced textures). `py -3 wp_pack.py verify` → 194 entries, 0 mismatches.
Install is the main session's job (pack.py install pattern; this lane's `wp_pack.py` has no install/restore).

## Counts
| item | count |
|---|---|
| WP archives (live) | 227 (+3 strays ignored: `WP_A_0260.partsbnd - Copy.dcx`, `WP_A_1541.partsbnd.dcx.bak`, `WP_A_2024.partsbnd`) |
| archives with no own albedo (arrows 2001–2026, 0290, 0911, 1004, 1005, 1500) | 31 |
| albedos found | 195 → 2 skipped (WP_A_1800, 1800_L: P[D] MTD) → **193 analysed** |
| UV-shell groups decided | 1925 (125 by hand override after visual review of every weapon) |
| specs built at albedo resolution | **193** (186 BC7, 7 BC1), 0 errors |
| normals: half-res vs albedo | 81 |
| normals built 2× | **57** (24 gate-skipped: albedo does not predict relief, |corr| < MIN_CORR) |
| staged archives / textures placed | 194 / 250 (193 spec + 57 normal; WP_A_0652_L_* staged in both `WP_A_0652_L` and `WP_A_0652_L_S`) |

Brief said 195 albedos / 169 single-MTD: 195 is right before the 2 P[D] skips; single-MTD by exact MTD name is 103, not 169.

Decision totals (groups): metal 1056, metal_all 15, split 45 (42 leather / 3 wood), diel:dull 358, diel:leather 254,
diel:wood 88, diel:wet 33, diel:cloth 28, diel:other 8, diel:gem 5, hi 35.
206 groups on metal-MTD meshes were demoted to dielectric (grips/wraps/wood that QLOC had painted metal).

## Method (files: `wp_*.py`, outputs `work/wp/`, `sheets/wp/`)
- `wp_raster.py` — UV shells (index connectivity + shared UVs), shells overlapping >30% merged into groups, per-triangle
  integer UV unwrap (see shared bug below).
- `wp_islands.py` — per group: vanilla QLOC R/G/B (upsampled), albedo sat/val/hue, PTDE spec grey+chroma (aligned, corr-gated), MTD class.
- `wp_decide.py` + `wp_overrides.json` — rules, then visual review of all 193 (sheets `sheets/wp/review_00..31.png`:
  albedo | decision overlay with group ids | QLOC G | QLOC R | PTDE spec).
  Metal-mesh groups demote only on 2 votes (3 for grey albedo sat<0.12): QLOC R≥0.6; PTDE dark (<0.35·pmet, only when
  pmet≥0.06); PTDE≈0 (pmet≥0.1, p<0.12·pmet); sat>0.3 **outside hue 12–62°** (brass/bronze/rust share leather's hue);
  QLOC G<0.3. Logistic regression on mesh labels only reached ~71% leave-one-albedo-out, hence rules + review.
- `wp_build.py` — layout R rough / G metal / B dielectric reflectance, A=255. Dielectric F0 = B·0.2·SpcPow, PTDE-scaled
  per texel (P/0.08, 0.05–1.5), R pushed toward 0.95 where PTDE dark. `split` = texel Otsu on P/pmet − 0.5·R.
  Lane choices: **wood F0 0.04, gem F0 0.06 with R≤0.30 and no PTDE scaling, cloth R≥0.80**.
  Previews `sheets/wp/spec/<spec>.png` (albedo | G van/new | B van/new | R van/new | G live | B live).
- `wp_normal.py` — build_normal method/gate, source = vanilla payload (`metal_roughness_patch/original`; all live weapon
  normals are BC5 re-encodes of vanilla), header = live. Previews `sheets/wp/normal/`.
- `wp_pack.py` — staging + byte verification (non-TPF entries identical, non-replaced textures identical in data+format,
  replaced ones equal the built DDS, decode, and carry a TPF format byte matching the DDS: DXT1→0, BC5→36, BC7→38).

## Format decisions
- BC7 (TPF byte 38) for P_* MTDs. All 193 specs: every mip level decoded, sizes = albedo, alpha 255.
- **BC1 kept** (DXT1, original TPF byte) where the albedo has an M_/C_/C[ MTD (no workflow param): WP_A_0508_s, 0657_s,
  0803_s, 0921_s, 1515_s, 1548_s, 1801_s.
- Note: P_Metal and M_7Metal/C_Metal have **no workflow param** in mtd_params, yet the 132 live BC7 weapon specs already
  render correctly on P_Metal — so BC7 on P_* is proven in game; M_/C_ kept BC1 to be safe.
- Normal WP_A_1536_n: live is a **BC7** re-encode (DX10 fmt 98) under TPF byte 36; built output uses the vanilla BC5
  header instead (consistent with byte 36). Live BC7 vs vanilla BC5 correlate 0.99 (R/G), so it is a re-encode,
  not a different texture.
- WP_A_0652_L_n is DXT1 and same size as its albedo → not rebuilt.

## QLOC (vanilla DSR) masking errors found
- **QLOC G floods metal onto leather/cloth/dull** (non-metal meshes have median QLOC G 0.79): talismans, 0908, 0710,
  0600 wrap, 1526 and most grips/wraps — the 206 demotions.
- **QLOC G≈0 on real metal**: WP_A_0111 Dark Silver Tracer (whole weapon → metal_all), 1404 Sniper Crossbow (split),
  0652_L grey PTDE-style LOD spec (→ metal_all); flagged G~0 also on 0101, 0280, 1524, 1532, 1550, WP_M_0231 (left at auto).
- **UV wireframe baked into QLOC G** of WP_A_1302 Composite Bow.
- PTDE-bright ≠ metal: lacquer/ivory kept dielectric (0452 scabbard, 0914).
- Crystal → gem: 1509, 1531. WP_A_0263 Crystal Greatsword is on P_Wet; on review its groups 2,4,5 are the metal hilt
  parts (set metal), not the crystal.
- Low-PTDE "dead metal" risk: 0104 (pmet 0.02) and Priscilla's Dagger — PTDE votes gated on pmet so these stay metal.
- Uncertain calls left at auto: 0100 g2, 0212 g0, 0230 g0, 1102 g4.

## Flagged groups (603 flags in 127 albedos)
Full table (albedo, weapon, group id, final decision, why, flag, review page): **`work/wp/flags.md`**. Every flagged group
is on its review sheet `sheets/wp/review_00..31.png` (all 193 albedos, group ids drawn on the decision overlay).
| flag type | groups |
|---|---|
| PTDE bimodal (one shell painted blade+grip in PTDE) | 231 |
| kept metal, ≥1 demote vote | 225 |
| demoted on votes | 112 |
| metal-like on a non-metal MTD | 26 |
| QLOC G≈0 on a metal mesh | 9 |

## Dead-metal watch list (metal groups ≥1% of the atlas with PTDE spec < 0.05 → metal F0 near black)
B = G·PTDE on metal, so these render as very dark metal. Mostly intended (blackened/dark steel), check in game:
0104 Priscilla's Dagger (whole weapon, PTDE ≈0) · 0722 (catalyst, whole, PTDE ≈0) · 0508 Golem Axe · 0608 Grant ·
0221 Black Knight Greatsword · 0259 Black Knight Sword · 0507 Black Knight Greataxe · 1514 Black Knight Shield ·
0260 Darksword · 0269/0267 Greatsword of Artorias · 0111 Dark Silver Tracer · 0110 Gold Tracer (g1) · 0103 Ghost Blade ·
0200 Broken Straight Sword · 0652 Smough's Hammer (g3–5) · 0740 Plow · 1513 Tower Kite · 1515/1548 Heater Shield ·
1531 Crystal Ring Shield (g1) · 1535 Crest · 1541 Dragon Crest · WP_M_1533 Silver Knight Shield (g1);
small parts (<5%) on ~25 more. 0104 and 0722 are the real risks (PTDE map is near-black over the whole weapon).

## Needs MTD (or FLVER material) change — reported, not done
Real metal on a non-metal MTD (P_Leather / P_DullLeather), textured as `hi` (B=1, R≤0.45 high-reflectance dielectric)
until the MTD is changed to P_Metal:
0502 Hand Axe head · 0602 Reinforced Club bands · 0605 Pickaxe head · 0721 Tin Banishment Catalyst ·
0913 Tin Darkmoon Catalyst · 1528 Buckler face · 1530 Pierce Shield · 1538 Caduceus Round Shield boss ·
0904 / 0908 gold plates. Candidates: 0811 Gargoyle's Halberd, 1539 Gargoyle's Shield.

## Hand-check list (P_Wet albedos)
WP_A_0240, 0263, 0402, 0450, 0451, 0915, 0920, 1305, 1516.

## Shared-tool bug (for the main session / armor lanes)
`common.class_map` and `islands.mat_mask` skip any triangle spanning >W/2 or >H/2 (meant for wrapped UVs). On weapon
atlases long blade/haft triangles legitimately span that far, so they were **dropped** from masks. `wp_raster.draw_tris`
unwraps per triangle (floor of the min UV) instead. The armor tools share the skip — worth checking long-shell armor
pieces (capes, spears on chr) with it.

## Transient error
One full spec run died with PIL `image file is truncated` inside `build_spec.encode` → `bc7_levels` decode; the identical
rerun built 193/193 with 0 errors and every level of every output decodes. Encode errors are now caught per albedo.

## Staged list
All 194 entries with md5s and texture names: `staged_wp/manifest.json` (268 MB). Specs: every analysed WP albedo
except WP_A_1800/1800_L. Normals (57): 0103 0105 0106_mailbreaker 0107 0110 0111 0202 0204 0206 0208 0210 0212 0213 0220
0221 0230 0240 0251 0259 0504 0507 0603 0657 0731 1501 1502 1503 1504 1509 1510 1511 1514 1516 1518 1519 1521 1522 1523
1526 1527 1529 1530 1531 1532 1534 1535 1536 1538 1539 1540 1541 1542 1546 1547 1549, WP_M_0231, WP_M_1533.
