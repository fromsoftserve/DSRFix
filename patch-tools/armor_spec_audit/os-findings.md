# Ornstein & Smough gold — findings (2026-11-24)

STAGED ONLY: `staged_os/` (17 files) + `staged_os/manifest.json` (list format). **Not installed.**
`py -3 install_lanes.py check os` → 17 to install, 0 changed since build. Build script: `os_build.py`; report
`work/os/report.json`; previews `sheets/os/`.

## ID correction: Smough is c2360, not c5280
`c5280` is **Quelaag**. Its `c5280_body` plates are bone-white (no gold), and G is about 0 on the body. See `sheets/os/c5280_body_is_quelaag.png`.
Smough is **c2360** (parts set 9200): `c2360_s` (body), `c2360_LG_M_9200_s` (legs), `c2360_WP_A_0652_s` (hammer).
**Smough metal mask (user decision 2026-11-24): all plate is metal.** The PTDE comparison no longer decides this. Albedo only draws the boundary of the non-plate parts. Sheets: `sheets/os/c2360_*_metalmask.png` (gold overlay = metal, blue = cloth/leather; G before | after).
- c5281 does not exist. c5280's materials are spider body, fur, human skin, hair and a sword, so the decision applies to **c2360**: all four materials are C_Metal.
- **Body `c2360_s`:** entirely plate (the "face" is a relief on the breastplate). G goes from 0.84 mean (0.63–1.0) to **1.0 everywhere**.
- **Hammer `c2360_WP_A_0652_s`:** G goes from 0.87 mean to **1.0 everywhere**.
- **Legs `c2360_LG_M_9200_s`:** 81% plate at G 1.0 (was 0.75 mean). The black soft leather/cloth wraps are 19% at G 0 (were G 0.3 in QLOC, a partial metal). The dark iron grating strip counts as hardware and stays metal.
  - Boundary rule: desaturated albedo (sat < .22, value < .55), closed and filled; components ≥ 0.3% with median value < .30; long thin strips (aspect > 5) excluded.
  - It agrees with QLOC's own non-metal islands at IoU 0.81. Edge softened with σ 0.7 px.
- No skin, face, fur or hair exists on any Smough map.
- Read back from the staged containers: body and hammer are 100% G ≥ 240; legs are 80.7% G ≥ 240, 18.8% G ≤ 15, and 0.5% edge.
- Roughness remap then runs on all the plate (G ≥ .5), as for Ornstein.
Side note: Quelaag's sword `c5280_WP_A_0213` has its metal on **C_Leather** (SpcPow 0.2), which cannot render metal. Fixing it needs an MTD change, not a texture change.

## 1. Ornstein albedo → vanilla QLOC brightness
This uses `sk_bright.py`'s method: keep the current picture and apply a per-channel gain to the pre-fix QLOC level. The boss level is the target for parts too, so player and enemy match.
Every current picture correlates ≥ 0.9997 with its pre-fix backup (the fix only applied a gain), so that per-channel gain lands on the backup itself. The backup bytes are restored as they are, with no extra lossy encode.
The fix's gain was not uniform on two files, so the restore also reverts its hue change there (the per-channel `scale_to` would do the same):
- LG_F: ×1.25 / 1.28 / 1.38
- parts WP_A_1102: ×1.31 / 1.33 / 1.44

The pre-fix *parts* armour textures were a different, darker picture (e.g. AM 77.7 vs boss 106.0). The fix replaced them with the boss picture, and that stays, at the boss QLOC level, as in sk_bright.

| target | source | mean RGB before → after |
|---|---|---|
| chr c5270 HD/BD_1/BD_2/AM/LG_M _9470 | backup c5270 | e.g. BD_1 74.5,66.7,52.8 → 95.3,85.5,67.7 (×1.28) |
| chr c5270_WP_A_1102 + c5271_WP_A_1102 (boss spears, BC7 512×2048) | per-channel gain (`chr_albedo_fix.scale_to`, sk_bright-style) on the QLOC picture to the player-spear level | c5270 100.6 / c5271 68.9 → **131.5, 123.8, 100.2** (gain 1.91 / 1.94 / 2.10; 0.1% clipped) |
| parts *_9470 + *_9470_M (HD, BD ×2 tex, AM, LG_M) | backup c5270 boss bytes (same picture the fix had copied in) | ×1.28 |
| parts LG_F_9470(_M) `LG_F_9470_LG_M_9470` | own backup | 58.3 → 72.8 |
| parts WP_A_1102 | own backup | 100.4 → 131.2 |

c5271 (Ornstein after Smough dies) was never touched by the fix. Its armour albedos are still QLOC and stay unchanged; only its spear is raised (see the table).
The SK (c2410) set is untouched.

## 2. Gold highlight contrast (R from PTDE spec structure)
Applies to c5270 and c5271 (armour + spear) and c2360 (body, legs, hammer): 15 specs.
Specs are regenerated from the pre-lane originals with `chr_build.build_packed`. G and B are kept as decided: G mean abs diff vs live is 0.6–1.0 of 255, which is BC1 re-encode noise.
The remap applies to **metal texels (G ≥ .5)** only:
- The PTDE spec (aligned; albedo correlation 0.82–0.97 on all 15, so the albedo-proxy fallback was never needed) is ranked within each texture.
- p15 maps to R_rough and p80 maps to R_gloss 0.22, with gamma 0.7.
- R_rough = clip(live p90 + 0.12, 0.45, 0.70).
- For already-glossy metal (live median < .35, i.e. the spears), R_rough = live p90, then a shift keeps the median at the live value. The spear gets more contrast but is never duller.
- Plus 0.5 × the live-R high-pass (σ3) as micro-detail.
- There is a soft 1-px blend at the metal border, and output is clamped to 0.12–0.95.
- Format is unchanged (BC1).

Metal-texel R, median [p10–p90]:

| spec | before | after |
|---|---|---|
| c5270 BD_1 / BD_2 / HD / AM / LG_M | ~0.52–0.54 [0.42–0.59] | 0.44 / 0.39 / 0.40 / 0.48 / 0.47 [0.22–0.70] |
| c5270 WP_A_1102 (spear, P_Metal) | 0.29 [0.22–0.43] | 0.29 [0.17–0.38] |
| c5271 armour ×5 | ~0.42–0.44 [0.28–0.49] | 0.34–0.45 [0.21–0.60] |
| c5271 WP_A_1102 | 0.35 [0.26–0.51] | 0.35 [0.17–0.47] |
| c2360 body / legs / hammer | 0.52 / 0.51 / 0.51 [0.42–0.58] | 0.43 / 0.38 / 0.40 [0.22–0.70] |

The p10–p90 spread goes from ~0.15 to ~0.45. Raised trim and edges (PTDE-bright) now sit at 0.21–0.25, while recesses and grime run to 0.6–0.7.
About 20–26% of metal texels sit at the gloss end (≤ 0.25) and 16–22% at the rough end. The R tiles look somewhat two-level, but the lit render reads as raised = shiny, recess = dull.

**Spear decision (main session, 2026-11-24):** both boss spears were matched to the vanilla player spear level, which is consistent with the armour sitting ×1.28 over PTDE. The parts spear stays at its restored 131. Spear roughness medians are unchanged after the albedo change (0.287 / 0.346).

## 3. Previews (`sheets/os/`)
- `<stem>_<spec>.png`: albedo before | albedo after | G | R before | R after | lit before | lit after.
- `<stem>_<spec>_crop.png`: full-res crop of the lit render, before | after.
- The lit render is texture-space GGX: one key light near the view plus a little ambient, the shader F0 formula (dielectric B·0.2·SpcPow, metal (alb·lerp(DifPow,SpcPow,G))^2.2), the metal-diffuse cut, and the live normal maps.
- The live c5270 BD_1 R had BC1 near-zero specks along a seam (they show as black spots in "lit before"). The regenerated map doesn't have them.

## Install notes (for whoever installs)
- c5270, c5271 and c2360 are also in the **chr lane** (they are live from it). Installing `os` backs the current chr-lane files up into `backup_lanes/os/`.
  - `restore os` returns to the chr-lane state.
  - `restore chr` alone would overwrite the os changes with pre-lane originals.
  - The chr lane's `staged_chr/manifest.json` live md5s for these three stems will no longer match after an os install.
- The parts `_9470` / `WP_A_1102` files are the chr_albedo_fix outputs. Their pre-fix originals stay in `chr_albedo_fix/backup`.
- Game must be closed (install_lanes checks).
