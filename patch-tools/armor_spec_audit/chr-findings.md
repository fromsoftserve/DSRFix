# chr lane (bosses + enemies): spec/normal rebuild, 2026-11-23

**Status:** staged, nothing installed. 119 chr staged (185 files: 119 chrbnd + 66 chrtpfbdt; the rest keep textures inside the chrbnd), 373 textures replaced (284 spec, 89 normal). Rebuilt again after the user decisions below. Every staged pair was re-read through chrbnd → BHF3 → bdt. The replaced textures equal the new DDS and TPF byte, and every other texture, entry and FLVER is byte-identical. The manifest is `staged_chr/manifest.json` (live md5, staged md5 and texture md5 per file). The staged set is 1.6 GB.

**Base:** the live chr files. No vanilla chr snapshot exists, and the SK/Ornstein albedo fix is the intended base. c2410 live (4697db43 / bf0d3b03) equals `chr_albedo_fix/sk_staged`, and c5270 live equals `chr_albedo_fix/staged`. c2410 and c5270 were readable, not locked, so both are staged.

## Tools (chr lane files)

| File | What |
|---|---|
| `mtd_params.py` | **Shared API.** `params(mtd) -> dict` (spc_pow, spc_col, spc_eff, dif_pow, wf, has_wf, wf_all, tagged, ghost, spec_named, dupes, count_ok, found) and `b_for_f0(mtd, f0)`. Reads live `mtd/Mtd.mtdbnd.dcx` + `MtdPatch.mtdbnd.dcx` via `obj_spec_swap.mtd_parse`. The cache is `work/chr/mtd_params.json` (md5-keyed, atomic write). |
| `chr_common.py` | chrbnd/chrtpfbdt read, PTDE chr textures (bnd TPF or bdt), rebuild (`material_ao.bxf3_rebuild`), verify |
| `chr_build.py` | Routing, spec + 2× normal build, previews. Output: `work/chr/report.json`, `work/chr/spec|normal/<stem>/`, `sheets/chr/<stem>/spec_*.png` |
| `chr_stage.py` | Builds `staged_chr/chr/` + manifest (verify included) |
| `chr_sheets.py` | Flagged contact sheets, bosses first: `sheets/chr/flagged_00..13.png`, `work/chr/flagged.json` |

Overrides go in `work/chr/chr_overrides.json`: `{"<stem>/<spec>": {"_skip": true, "m<mat>i<id>": "strip"|"keep"|"metal"}}`. Then re-run `chr_build.py --only <stem>` and `chr_stage.py --only <stem>`.

## MTD facts that change the rules for chr

- **C_ powers are nothing like P_ powers** (live `g_SpecularMapColorPower`):

  | MTD | SpcPow |
  |---|---|
  | C_DullLeather | 1.2 |
  | C_Leather | 0.2 |
  | C_RoughCloth | 0.5 |
  | C_DullLeatherUnShine | 0.7 |
  | C_Fire_DullLeather | 1.6 |
  | C_Metal, C_Wet | 1.0 |

  Uniques range from 0.4 to 10 (eyes). The shader gate is sat((lum−0.75)·4), so **C_DullLeather (gate 1, metal F0 = (albedo·1.2)^2.2) renders QLOC G as real metal.** The armor rule "non-metal mesh → G=0" cannot be ported as-is. C_Leather cannot do metal at all (gate 0).
- **C_Metal, C_Wet and P_Metal have no `g_MaterialWorkflow`.** Their spec maps stay DXT1/BC1 (TEAM rule 6). BC7 is used only where every binding MTD carries the param (C_DullLeather, C_Leather and C_RoughCloth have wf 0).
- **`P_DullLeather[DSB].mtd` exists twice in Mtd.mtdbnd** with different bytes: one entry has `g_MaterialWorkflow` 0, the other has none. Which one the engine picks is unknown, so `has_wf` is False for it. `build_spec.py`'s `SPC_POW` table only fits P_ MTDs. Other lanes should take powers from `mtd_params`.
- **Only P_Metal is PTDE-tagged** (DifPow 0.51). On C_Metal, B is the plain dielectric term, so chr metal never gets the PTDE mask.

## Routing (370 spec textures, per container; the survey's 362 counts unique pairs)

| Route | Count | Meaning |
|---|---|---|
| packed, rebuilt | 276 | BC1→BC1, BC1→BC7 (all binders wf 0) or BC7→BC7. 85 doubled to albedo size, 186 same size, 2 at 4× (c2230 `WP_A_0653`, c2929). Includes c5300's 3 maps, rebuilt from PTDE |
| grey (workflow 1) | 43 | Grey layout + alpha kept. 8 resampled to albedo size (BC7 with alpha), 35 already albedo size and untouched (incl. all of Artorias c4100) |
| skip | 24 | Ghost (C_2680_Ghost*), Ps_Body/Ps_Hair, _Add/_Sub, Eyes, M_ map MTDs |
| flag, untouched | 27 | See below. Includes c5320 `WP_A_0913_s` and `WP_A_1305_s`, whose spec is LARGER than the albedo, so they were kept as is |

### Packed build, as implemented

- **G on metal-named meshes (C_Metal, P_Metal):** QLOC G is kept. Gold and brass are saturated metal; an earlier texel strip punched grime holes into Ornstein's gold helm and was dropped. Suspicious texels only raise `metal_suspect`.
- **G on leather-named but metal-capable meshes (C_DullLeather 1.2, C_Wet, C_Fire_DullLeather …): flood rule, user-approved 2026-11-23.** QLOC metal (G ≥ 0.3) stays only where it looks like metal:
  - grey albedo (saturation < 0.15 and value > 0.12): steel, iron, horn blades;
  - or PTDE > 0.30 on a lit albedo (value > 0.3): gold or brass trim. PTDE-bright alone is not metal (rule 4: wet flesh, glossy hair).
  - Everything else becomes non-metal, and leftover metal specks (blobs under 1 % of the island) are cleared.
  - Results: Ornstein plume 100 % → 0 %, `c5310_hair_s` 100 % → 21 % (the grey hair-ties stay metal), spider shield `c2920_WP_A_1520_s` paint 98 % → 2 %, knit `c2500_WP_A_1800_s` → 0 %, horn spear `c3500_weapon_s` → 22 % (grey blade kept), Channeler robe `c2370_BD_A_9210_2_s` → 43 % (gold thread now dielectric).
  - `_flood: strip` override (no metal at all) on the organic creatures c3480 and c3530 (body): their pale flesh would otherwise pass as grey steel.
  - **Known miss:** the spider shield's blue-grey rim is too saturated for the steel test and went non-metal. Fix with an `m<mat>i<id>: metal` override if it matters.
- **G on gate-0 meshes (SpcPow < 0.9):** G = 0, since metal never rendered there anyway. Grey QLOC-metal texels become a high-reflectance dielectric: F0 0.1 capped by B ≤ 1, R ≤ 0.45. On C_Leather that is only F0 0.04.
- **B (dielectric)** = F0(class) / (0.2 · SpcPow), with class F0 leather 0.04, dull 0.02, cloth 0.03, other/wet/metal-mesh 0.04.
  - Scaled per texel by clip(PTDE/0.08, 0.05, 1.5), and R is pushed toward 0.95 where PTDE is dark.
  - PTDE aligned on 258 of 276 textures. The rest use the QLOC roughness structure instead of a flat B (`no_ptde`).
  - On BC1 outputs, B gets a 0.8 px blur: BC1 shares endpoints across RGB. Worst BC1 level-0 error is about 4/255 on R/B (`c5320_WP_A_1305_s`, since pulled for being larger than its albedo; the rest are at or under ~3/255).
- **PTDE scale on chr (PTDE_REF 0.08 is the armor calibration).** Over 2,213 dielectric islands the area-weighted median of clip(PTDE/0.08) is 0.89 (interquartile 0.39–1.47), so the set is not shifted matte overall.
  - Per-MTD medians: C_DullLeather 0.59, C_Leather 0.79, C_Metal (dielectric part) 0.64, C_Wet 0.97, P_DullLeather 1.12, C_RoughCloth 0.41, C_DullLeatherUnShine 0.34.
  - C_DullLeather enemies therefore land around F0 0.012 rather than 0.02, and cloth/UnShine areas also go rougher (R pushed toward 0.95).
  - **This is the top in-game check.** If chr leather reads too dead, raise the chr PTDE_REF; don't drop the rule.
- **Grey resample check:** the 8 resampled workflow-1 maps kept their alpha (gloss). Worst level-0 alpha error is 1.05/255.
- **Typical change:** QLOC B was a flat 8/255 on most chr (F0 0.002–0.008).
  - Leather-class texels now sit at F0 0.02–0.04 per the user rule, so expect visibly more sheen on C_Leather / C_DullLeather enemies.
  - C_Leather (SpcPow 0.2) hits the B = 1 cap at 0.04, so it can't be scaled up by bright PTDE.

### Flagged, left untouched (need a decision)

- **c5300 (fixed, user-approved): grey PTDE-style maps on packed BC1 MTDs.** `WP_A_0283_s` (C_Metal), `c5300_01_s` and `c5300_02_s` (C_DullLeather) were PTDE's own spec maps copied verbatim, the o0110 pattern: read as packed, that means roughness ~0.1, i.e. near-mirror gloss with a little metal. They are now rebuilt with `_from_ptde` (`synth_from_grey`):
  - metal mesh: metal except PTDE-dark grime;
  - leather-named mesh: no metal (the teeth on the face stay dielectric);
  - R from PTDE gloss;
  - then the normal packed rules. Output: WP BC1, face and body BC7.
- c9990 `*_8010_old_s` (debug/test chr) has the same pattern and is left untouched.
  - The c9990 `*_8010_old_s` set is the same; it looks like a debug/test chr.
  - **Most likely a real bug in game for c5300.** The proposed fix is a packed rebuild from PTDE (decision needed).
- **c3511: `c3510_1_s` and `c3510_2_s`.** Grey BC1 with punch-through alpha (min 0) on C_Metal/C_Wet. Possibly intentional cut-out; needs a look.
- **Alpha carries data on packed MTDs (emissive risk if flattened):** c2231_s, c3230_s (alpha 243), c5400_arm_s. Not touched.
- **14 workflow-1 maps that are colour (not grey):** c2711_s, c2870 (3), c3341_s, c3430_s, c3520_s, c5240_s, c5260_s, c5290_1_s/_2_s, c5350 (3).
  - They have gloss in alpha, which is valid PTDE-style colour spec for workflow 1. They are not bugs; I just did not rebuild them.

## Needs an MTD/FLVER change (texture can't fix it)

- **35 textures have QLOC metal on gate-0 MTDs** (C_Leather / P_Leather / C_RoughCloth / UnShine). They now use the high-reflectance dielectric (`gate0_qloc_metal`, 178 islands). For real metal the submesh MTD must move to C_Metal or C_DullLeather.
  - Main cases: c3320 bronze masks (`HD_A_3320/3321/3322`, whole heads on C_Leather), c5280 `WP_A_0213` blade on C_Leather, c5370 Gwyn's sword grip piece on P_Leather, c2750 / c2711 armour copies, c2590 bow, c5200 centipede.
  - Full list: `flags.gate0_qloc_metal` in `work/chr/report.json`.
- **76 grey G=0 islands on metal meshes** (`g0_grey_on_metal`, the Chain-armour case). Left as QLOC authored them (dielectric). For example, the Ornstein `LG_M_9470` dark cloth panel and SK `AM_A_9560` glove. They are probably correct, but they're on the sheets.

## Normals

- 89 built at 2× and 41 failed the correlation gate.
  - Boss passes: Ornstein `BD_A_9470_2_n` and `AM_A_9470_n`; Artorias `BD_1`, `BD_2`, `HD` and `LG`; SK `BD_1`, `BD_2`, `HD`, `LG` and `WP_A_0212`; Manus `WP_A_0921_n`.
  - Boss gate failures: Ornstein `HD`, `BD_1`, `LG` and `WP`; Artorias `AM` and `WP`.
- 212 normals are the same size as their albedo and were left alone.
- **PTDE normal check** (relief correlation per channel; low or negative suggests a missing or flipped axis):
  - c2230 `WP_A_0653_n`, c3510 `c3510_2_n` and c5300 `AM_M_9410_L_n` disagree on both axes. That could be different art, not just a flipped axis.
  - c4520 `c4520_1_n` (x −0.07), c5210 `c5210_1_n` (x 0.01) and c2750 `LG_F_9520_n` (x 0.17) have only X off, which points to a possible green/red channel convention or flipped X.
  - c5390 `c5390_hair_n` (y −0.11) has only Y off.
  - None of these were changed; they're worth an in-game look.

## Contact sheets (bosses first)

- **Pages:** `sheets/chr/flagged_00.png` … `flagged_13.png` cover 111 textures, 8 per page, with flagged islands outlined in magenta. Columns: albedo | G old | G new | B old | B new | R old | R new.
- **Page 00 order:**
  - Ornstein c5270: plume, LG
  - Gwyn c5370: sword, BD_2 fur patch
  - Silver Knight c2410: AM glove
  - c5310 hair, Ornstein c5271 plume, then the rest by flagged area
- **Per-texture previews:** `sheets/chr/<stem>/spec_<name>.png`.
- **Boss summary:**

  | Boss | Spec | Normals | Notes |
  |---|---|---|---|
  | Ornstein c5270 / c5271 | 7 each; 5 doubled to albedo size (BC1) | 2 | Plume metal removed. Armour G unchanged (gold kept). |
  | Gwyn c5370 | 8, same size; skin/hair/BD_1 → BC7 | — | Sword grip islands become high-reflectance dielectric |
  | Artorias c4100 | All grey wf1 at albedo size, untouched | 4 | |
  | Manus c4500 | Catalyst `WP_A_0921` (C_Leather → G 0, grey bits high-reflectance dielectric, BC7) | 1 | Body/scroll skipped (Eyes/_Sub MTDs) |
  | Silver Knight c2410 | 10 | 5 | Built on the installed SK albedo |

## User decisions (2026-11-23), applied in this build

1. **Dull leather target stays 0.02** on C_DullLeather (the generic chr MTD), per rule 2.
2. **Skin target 0.028** applies to textures named skin/body/head/face (not on RoughCloth or Metal-named MTDs), e.g. `c5370_skin_s` and `c5340_human_body_s`. The c5310 hair/cloth/lace textures aren't skin; `c5310_s` is skipped (Ps_Body).
3. **c5300** is rebuilt packed from PTDE (see above).
4. **Flood rule** (my choice, as the user asked): the colour and PTDE test above replaces the per-island review. 259 islands were stripped, 27 only partly (`strip_partial`, still on the sheets).

## Recalibration 2026-11-24 (main-session request: raise enemy reflectance). STAGED, not installed

- **Base:** the first chr batch is installed (`install_lanes.py`). Build **inputs** now come from the pre-lane originals in `backup_lanes/chr/chr` (`chr_common.src_paths`), so the lane never re-processes its own output. Staging bases on the **live** (installed) containers, and the manifest `live` md5s are the current installed files (all 185 checked).
  - Any texture the installed batch replaced but a rebuild no longer does would get its original back (`restored_original` in the manifest). This time none were needed: all 373 are rebuilt.
  - The installed batch's staging and manifest are kept in `work/chr/staged_chr_installed_2026-11-23/` and `work/chr/manifest_installed_2026-11-23.json`.
- **Changes:**
  - `PTDE_REF` 0.08 → **0.047** (0.08 × 0.59). Clamp 0.05–1.5 and the per-texel PTDE structure are unchanged.
  - Roughness push only where PTDE < **0.3 × its island median** (`ROUGH_PUSH_REL`), instead of everywhere PTDE is below the reference.
- **Measured** by `chr_f0.py` from the encoded maps (dielectric texels G < 0.5, F0 = B·0.2·SpcPow, fleet-pooled median):

| MTD | F0 orig (QLOC) | F0 installed | F0 staged | target | R installed → staged |
|---|---|---|---|---|---|
| C_DullLeather | 0.0075 | 0.0151 | **0.0207** | 0.02 | 0.77 → 0.65 |
| C_Leather | 0.0013 | 0.0391 | **0.0400** | 0.04 (B cap) | 0.74 → 0.69 |
| C_Metal (dielectric part) | 0.0188 | 0.0259 | **0.0447** | 0.04 | 0.80 → 0.70 |
| P_Metal (dielectric part) | 0.0125 | 0.0384 | **0.0447** | 0.04 | 0.78 → 0.73 |
| C_Wet | 0.0063 | 0.0384 | **0.0518** | 0.04 | 0.58 → 0.45 |
| P_DullLeather | 0.0025 | 0.0198 | **0.0259** | 0.02 | 0.81 → 0.78 |
| C_RoughCloth | 0.0031 | 0.0180 | **0.0310** | 0.03 | 0.91 → 0.86 |
| P_Leather | 0.0063 | 0.0580 | **0.0600** | 0.04 | 0.55 → 0.52 |
| C_DullLeatherUnShine | 0.0088 | 0.0132 | **0.0220** | 0.02 | 0.86 → 0.73 |

- **Reading the table:**
  - C_DullLeather, C_RoughCloth and UnShine now sit on target.
  - C_Wet (+30 %), P_Leather (+50 %) and P_DullLeather (+30 %) run above target, because their PTDE is brighter than the C_DullLeather median used for the calibration.
  - Uniques without aligned PTDE (C_3530_Unique_Wet, C_Fire_DullLeather, C_3500_Slime, C_2710_Metal) don't change.
  - Full table: `work/chr/f0_live_vs_staged.json` and `work/chr/f0_orig_live.txt`.

## Shared / duplicated textures

- **Parts-named copies inside chr containers** (`WP_A_*`, `AM/BD/HD/LG_*_9xxx` in c2410, c2711, c2750, c5270/c5271, c5300, c5320, c9990, …) are separate texture entries in the chr archives.
  - The weapons and armor lanes rebuild the `parts/` copies independently, so the two can drift.
  - Main session: decide whether chr copies should take the parts-lane output instead once those are final.
- **Same names in two chr:**
  - Identical outputs: c5270/c5271 `M_9470_hair_L_s`, c3210/c3220 `c3220_s`.
  - Different outputs: c2590/c2591 `c2590_s` and c5230/c5231 `c5230_leg_s` share an identical live spec but have different albedos, so each was built from its own container's albedo. `c5230_body_s` differs in live already.

## Notes for the main session

- **To install:** copy `staged_chr/chr/*` over `chr/` (game closed) after backing up those 185 live files. Each manifest `live` md5 must still match the live file, otherwise rebuild. There is no install script by design (TEAM rule).
- **Shared fixes suggested (not done):** `build_spec.py` `SPC_POW`/`b_diel` is P_-only. Weapons/objmap lanes binding C_ or unique MTDs should use `mtd_params.b_for_f0`.
- **Memory:** the first fleet run at 12 jobs hit `MemoryError` on 6 chr (bc5 encode with 2048² normals while other lanes ran). Re-running those 6 at 2 jobs succeeded. Use `--jobs 6` or fewer if other lanes are busy.
