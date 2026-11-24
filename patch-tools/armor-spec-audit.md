# Armor spec map audit

Read-only audit, 2026-11-23. Nothing in the game folder was changed.
Tools: `armor_spec_audit/` (`inventory.py`, `audit.py`, `report.py`, `sheet.py`, `sheets_top.py`, `names.py`). Data: `armor_spec_audit/work/` (`audit.json`, `sets.csv`). Review sheets for the 30 worst sets: `armor_spec_audit/sheets/*.png`, one row per texture: albedo | MTD class map | R rough | G metal | B PTDE mask | A | disagreement.

**Scope:** 952 HD/BD/AM/LG parts archives, 4,143 materials, 553 unique albedo textures, 84 equip models. Not covered: weapons, shields, enemy chr copies (c2410 etc.).

## Method

Every FLVER submesh carries its own MTD (P_Metal, P_Leather, P_DullLeather, P_RoughCloth, ...). The audit rasterises each submesh's UV triangles into texture space, which gives a per-texel map of which material FromSoft's mesh split assigns to that texel. That map is compared with QLOC's metal channel (spec G) per UV island, after a 2-px erosion to drop edge bleed.

## What the live shader does with each channel

From `patch_shaders.py` (`--spc-gate`, `--ptde-mask 3`), `metal_diffuse_patch.py` (P=1) and `gloss_patch.py` (MetalGloss=1):

- **Raw G still drives the core PBR split.** F0 = lerp(B·0.2·SpcPow, (albedo·lerp(DifPow, SpcPow, G))^2.2, G). The MTD gate (1 for P_Metal, 0 for anything with spec power ≤ 0.75) only scales the roughness remap (k=0.7), the PTDE mask and MetalGloss.
- **G=1 on a leather or cloth submesh** therefore makes F0 = (albedo·SpcPow)^2.2. That is about (0.25·albedo)^2.2 ≈ 0.001–0.004 on DullLeather, and still lower on RoughCloth. Those texels get almost no specular at all, not the ~0.04 a real dielectric has. That's why leather and cloth went "matte" in Nov-18's test, but they also lost their sheen. The diffuse side is fine at MetalDiffuse P=1.
- **G=0 on a P_Metal submesh** makes the texel a dielectric with F0 = B·0.2 (≈0.01–0.06). The PTDE mask, the roughness remap and gloss all skip it.
- **Dielectric F0 is also scaled by the MTD spec power**, so leather and cloth can't reach F0 0.04 with a vanilla B of 0.03–0.06. On RoughCloth (power 0.025), F0 can't pass 0.005 even with B=1.

## Findings

### 1. QLOC's metal channel and FromSoft's mesh split disagree, and neither is ground truth (main finding)

| Submesh MTD | Texels with G ≥ 0.5 (texel-weighted) |
|---|---|
| P_Metal | 76 % |
| P_Leather | 22 % |
| P_DullLeather | 21 % |
| P_Wet | 10 % |
| P_RoughCloth | 0 % |

- **967 UV islands** on leather or cloth submeshes are tagged metal. In 25 sets more than 30 % of the non-metal area is tagged metal.
  - Whole robes and garbs are G ≈ 0.9 (Sage, Shadow, Channelers, Dark, Steel's fur cloak, Knight's belts and straps).
  - This is in the **vanilla** QLOC maps (e.g. `BD_M_9540_1_s` vanilla G mean 0.91), not something this mod introduced.
- **488 islands** on P_Metal submeshes have G ≈ 0.
  - Chain Armor (9300): QLOC authored the whole mail as dielectric (G=0, B≈0.28).
  - Antiquated (9480), Paladin legs (8200), parts of Brass and Eastern are the same.
  - Inside otherwise-metal islands, small G=0 patches are rust or grime. That's legitimate and should stay.
- **The mesh split is not perfect either.** The Knight body's mail patch (`BD_A_9550_1`, bottom-left) sits on a P_DullLeather submesh, so real metal gets no metal response.

**Third signal: PTDE `_s` grey.** It was read for every texture, PTDE source matched per archive. The PTDE grey is only weakly diagnostic. Median island grey is 0.114 for agreed metal and 0.082 for agreed non-metal, with heavy overlap. Comparing each conflict island with the metal islands of the same texture, the 982 "non-metal mesh, G metal" islands (≈53 texture areas) split like this:

| PTDE says | Islands | Texture areas | Examples |
|---|---|---|---|
| Non-metal (dark relative to that texture's metal) | 565 | ≈31 | Steel fur cloak, Sage gloves, Hollow Soldier, Channelers |
| Unclear | 213 | ≈14 | Wanderer legs, Witch, Masks of the Mother/Child |
| Metal-like (as bright as metal) | 204 | ≈9 | Eastern Helm (on P_Leather), Shadow Garb panels, Brigand/Wanderer gauntlets |

So the mesh split wins most conflicts, but about one in six looks like real metal sitting on a non-metal MTD. Setting G = 0 everywhere off the metal mesh would strip that metal. Conflicts need a per-island decision. The automatic label is only the default, and the sheets are where the call gets made.

Only 34 of 84 sets are clean (under 10 % conflict both ways).

### 2. Resolution

| Spec vs albedo | Normal vs albedo | Textures |
|---|---|---|
| ½ res | ½ res | 266 |
| same | same | 271 |
| ½ res | same | 9 |
| same | ½ res | 7 |

- **45 sets** have spec, normal or both at half the albedo resolution. The other 39 have neither spec nor normal below albedo size.
- **Cause:** the RC4/PTDE-port albedos were doubled, e.g. `BD_M_9300_1` vanilla 1024 → live 2048, while the QLOC spec and normal maps stayed at their original size.
- **Effect:** at 2048 albedo, every spec edge (strap against plate) is two albedo texels wide and blurred by BC7.

### 3. Smaller items

- **Grey PTDE-style LOD spec maps on workflow-0 MTDs:** `AM_F_9450_L_s`, `AM_M_9372_L_s`, `BD_M_9440_1_L_s`, `BD_M_9440_2_L_s` in the `_M_S` archives. This is the same failure as o0110, but only on low LODs.
- `HD_A_3460_s` is grey with alpha < 1, but it sits on `_Spec` (workflow 1) MTDs, so it's correct.
- **Alpha is 255 everywhere else**, so there is no emissive risk in the current maps.
- **PTDE mask level:** 59 PTDE-matched P_Metal textures carry B < 0.1 on metal texels, e.g. `BD_A_9630_1_s`, `BD_M_9280_2_s`, Shadow and 9710 pieces. With `--ptde-mask 3` their metal F0 is cut to 12–30 %. That is faithful to PTDE, where those parts barely shone, so it's not a bug. But if a set reads "dead metal" in game, this is why.
- **Live MTD powers confirmed** from the game's `Mtd.mtdbnd.dcx`:

  | MTD | SpcPow | DifPow |
  |---|---|---|
  | Metal | 1.0 | 0.51 (tag) |
  | Leather | 0.5 | 0.7 |
  | DullLeather | 0.25 | 0.7 |
  | RoughCloth | 0.025 | 0.7 |
  | Wet | 1.0 | 0.5 |
- **Missing textures:** all are shared body, underwear and ghost maps that live in other archives. No real gaps.

## Worst 30 sets

| Model | Pieces | Tex | Non-metal mesh marked metal | Metal mesh marked non-metal | Spec at ½ res | Normal at ½ res |
|---|---|---|---|---|---|---|
| 9540 | Big Hat; Sage Robe; Traveling Boots; Traveling Gloves | 10 | 100% | 0% | 0 | 0 |
| 9230 | Witch Cloak; Witch Gloves; Witch Hat; Witch Skirt | 10 | 90% | 36% | 3 | 3 |
| 9350 | Shadow Garb; Shadow Gauntlets; Shadow Leggings; Shadow Mask | 10 | 100% | 0% | 0 | 0 |
| 9300 | Chain Armor; Chain Helm; Chain Leggings; Leather Gauntlets | 10 | 0% | 100% | 10 | 10 |
| 9520 | Blood-Stained Skirt; Dingy Gloves; Dingy Hood; Dingy Robe | 10 | 47% | 0% | 0 | 0 |
| 2520 | Hollow Thief's Hood; Hollow Thief's Leather Armor; Hollow Thief's Tights | 9 | 58% | 5% | 0 | 0 |
| 9210 | Gauntlets of the Channelers; Robe of the Channelers; Six-Eyed Helm of the Channelers; Waistcloth of the Channelers | 6 | 100% | 0% | 6 | 6 |
| 9450 | Black Leather Armor; Black Leather Boots; Black Leather Gloves; Thief Mask | 11 | 42% | 0% | 10 | 5 |
| 9480 | Antiquated Dress; Antiquated Gloves; Antiquated Skirt; Crown of Dusk | 8 | 2% | 95% | 0 | 0 |
| 9550 | Knight Armor; Knight Gauntlets; Knight Helm; Knight Leggings | 6 | 93% | 0% | 6 | 6 |
| 9440 | Eastern Armor; Eastern Gauntlets; Eastern Helm; Eastern Leggings | 12 | 23% | 52% | 10 | 10 |
| 9410 | (no item name) | 5 | 0% | 72% | 0 | 0 |
| 2550 | Hollow Soldier Armor; Hollow Soldier Helm; Hollow Soldier Waistcloth | 7 | 91% | 0% | 0 | 0 |
| 9309 | (no item name) | 4 | 0% | 100% | 0 | 0 |
| 2870 | Giant Armor; Giant Gauntlets; Giant Helm; Giant Leggings | 6 | 70% | 1% | 6 | 6 |
| 2540 | Hollow Warrior Armor; Hollow Warrior Helm; Hollow Warrior Waistcloth | 7 | 53% | 0% | 7 | 7 |
| 9610 | Brass Armor; Brass Gauntlets; Brass Helm; Brass Leggings | 10 | 0% | 23% | 10 | 10 |
| 9530 | Wanderer Boots; Wanderer Coat; Wanderer Hood; Wanderer Manchette | 10 | 19% | 0% | 10 | 10 |
| 9500 | Elite Knight Armor; Elite Knight Gauntlets; Elite Knight Helm; Elite Knight Leggings | 6 | 41% | 14% | 6 | 6 |
| 2570 | Steel Armor; Steel Gauntlets; Steel Helm; Steel Leggings | 6 | 97% | 1% | 0 | 0 |
| 9460 | Holy Robe; Holy Trousers; Priest's Hat; Traveling Gloves | 10 | 16% | 0% | 10 | 10 |
| 9310 | Dark Armor; Dark Gauntlets; Dark Leggings; Dark Mask | 6 | 100% | 0% | 6 | 6 |
| 8200 | Paladin Armor; Paladin Gauntlets; Paladin Helm; Paladin Leggings | 6 | 0% | 32% | 5 | 1 |
| 9130 | Sunlight Maggot | 1 | 100% | 0% | 1 | 1 |
| 9600 | Dragon Arms; Dragon Body; Dragon Head; Dragon Legs | 4 | 29% | 0% | 0 | 0 |
| 9509 | (no item name) | 5 | 27% | 10% | 0 | 0 |
| 9320 | Brigand Armor; Brigand Gauntlets; Brigand Hood; Brigand Trousers | 10 | 8% | 22% | 2 | 2 |
| 3322 | Mask of the Child | 1 | 100% | 0% | 1 | 1 |
| 9590 | (no item name) | 2 | 48% | 0% | 0 | 0 |
| 9510 | Armor of the Glorious; Boots of the Explorer; Gauntlets of the Vanquisher; Helm of the Wise | 10 | 7% | 11% | 0 | 0 |

Full list: `armor_spec_audit/work/sets.csv`.

## Proposed fix (not started)

**Per-texel material label at albedo resolution**
- Start from the UV-rasterised MTD split. Rasterise at the **albedo** size, so mask edges are exact geometry edges, not upscaled blur.
- Inside metal islands, keep QLOC's G where it has structure (rust and grime patches).
- Apply a per-island override table, seeded from the PTDE "metal-like" and "unclear" rows above, for cases where the mesh split is wrong (Knight mail, Eastern Helm, all of Chain Armor). You'd review this table on the sheets before anything is built.
- **Real metal on a non-metal mesh can't be fixed in the texture alone.** With G=1 on a DullLeather submesh, F0 is about (0.25·albedo)^2.2, which is close to zero. There are two real options per island:
  - **(a) Reassign the FLVER material:** change that submesh's MTD to P_Metal. Mesh islands rarely mix metal and leather, so this is usually clean, but it touches FLVERs and every `_M` copy.
  - **(b) Keep it dielectric with a high B, as QLOC did for Chain Armor.** F0 is capped near 0.05 on P_Leather (0.2·0.5·B) and gets no PTDE mask or roughness remap. That's a cheaper, weaker look.

**Re-encode each `_s` at albedo size** (BC7 UNORM, TPF byte 38, alpha exactly 255)

| Channel | Content |
|---|---|
| G | 1 on metal and 0 on everything else, antialiased only at the island edges. |
| R | QLOC roughness, guided-upsampled to the albedo, with per-class sanity clamps (cloth and fur ≥ 0.8). |
| B on metal | The PTDE mask (regenerated from the PTDE source, not from decoded live BC7). |
| B on dielectrics | Solved for a target F0, through the MTD power. Leather ≈ 0.04 → B 0.4 on P_Leather (power 0.5), 0.8 on DullLeather. |

RoughCloth can't reach any real F0 at power 0.025. That needs either an MTD change (RoughCloth power 0.1 → F0 up to 0.02) or acceptance as is.

**Constraints**
- Build from `metal_roughness_patch/original/parts` (vanilla) plus the PTDE source, never from the live re-encodes.
- Keep `_M` and `LG_F`/`LG_M` shared copies byte-identical.
- **Format risk, checked first in the pilot.** Vanilla armor spec maps are DXT1. Today only the P_Metal-bound ones were re-encoded as BC7, and those render as packed workflow 0 in game. The map-side finding (material-ao) was that the engine picks the workflow from the format when the MTD has none. That has never been tested on a non-metal-only armor map moved to BC7. `BD_M_9540_2_s` (Sage Robe, DXT1 today) is exactly that case.
- Run as a new tool with build / install / restore, and back up before install.

**Normal maps (your rule)**
- Only the textures whose normal map is half the albedo size get a 2× rebuild. Sets whose normals already match the albedo are skipped.
- The rebuild is the existing normal upsampled for the shape, plus fine detail from the 2× albedo (the `heightgen` / albedo-to-normal approach that worked on `m15_floor_stone_05_n`), at low strength and limited to metal and leather islands, so paint and rust stains don't become bumps.
- Quality is judged on a pilot first. Any set where the result isn't clearly better keeps its current normals.

**Pilot:** each set covers a different failure type.

| Set | Failure type |
|---|---|
| Knight (9550), your set | Straps tagged metal; mail on a DullLeather mesh |
| Steel (2570) | Fur cloak tagged metal |
| Chain (9300) | Metal mesh authored as dielectric |
| Sage (9540) | Whole robe tagged metal; DXT1 → BC7 format test |
| Eastern (9440) | Metal-like islands on P_Leather meshes; tests option (a) vs (b) |

## Pilot build (2026-11-23), staged, not installed

Tools in `armor_spec_audit/`:

| Tool | What it does |
|---|---|
| `islands.py` | Per-material UV islands with QLOC G, PTDE grey and albedo stats |
| `decide.py` | Auto rules plus `decisions_override.json`; review sheets in `sheets/pilot/` |
| `build_spec.py` | Spec at albedo resolution, BC7 |
| `build_normal.py` | 2× BC5 normals |
| `pack.py build\|install\|restore` | Staging, install with backup, restore |

**Result:** 42 spec maps and 17 normal maps rebuilt, placed into **68 archives** (`staged/parts`). Every other texture and entry was verified byte-identical.

**What the pilot taught (rules now in the tools):**
- **PTDE-bright is not metal.** Eastern's lacquered panels and the Knight's leather straps were bright in PTDE. Flipping a non-metal mesh island to metal now needs an explicit override.
- **QLOC "G=0 on a metal mesh"** becomes metal only where the albedo is grey (saturation < 0.22). That turns Chain Armor's mail metal while its tan leather patches stay leather.
- **Small metal details on leather meshes** (rivet bars, emblems, buckles) are found as PTDE-bright, low-saturation blobs. They become a high-reflectance dielectric: B=1, R ≤ 0.45.
- **Overlapping submeshes:** metal wins on shared texels.
- **Knight legs and gauntlet cuffs are brown leather.** Metal coverage dropping from about 95 % to the actual plates (knee cop, gauntlet plates) is the intended fix.
- **2× normals:** the albedo → relief relation is learned per texture. 17 of 26 half-res normals passed the correlation gate (|r| ≥ 0.15). Eastern and Knight gauntlets/arms were skipped because their albedo doesn't predict their relief. Detail strength is 0.45, capped at 0.15.

**In-game checks**

| Set | What to check |
|---|---|
| Sage Robe (9540) | Spec moves from DXT1 to BC7 on a non-metal-only map. Check it doesn't read as glossy, coloured or "wet". |
| Chain Armor (9300) | Mail now reads as metal. |
| Knight (9550) | Plates still shine; straps and leather have a faint sheen instead of none; leg rivet bars glint. |
| Eastern (9440) | Lacquer stays non-metal. |
| Steel (2570) | Fur cloak is matte. |

## Fleet plan: all armor sets and weapons

**Phase 0: pilot in game** (above). Its results tune the rules before anything else is built.

**Phase 1: all armor**

| Step | What happens |
|---|---|
| 1. Decide | Run `islands.py` and `decide.py` over everything. Conflict islands (≈1,450 from the audit) go into crop sheets, 12 per page, largest first. I review every page and write the override file; you spot-check the sets you care about. |
| 2. Spec maps | Rebuild all 553 albedo-paired spec maps at albedo resolution. 266 of them double in size. |
| 3. Normals | Try 2× normals on the 266 half-res normal maps, behind the same quality gate. Skipped ones keep their current normal. |
| 4. Install | Pack and install in batches of about 10 sets, with backups. `pack.py restore` undoes a batch. |

- 84 models, 553 textures, 952 archives in scope.
- Out of scope: enemy chr copies such as c2410, which only borrow parts textures in places.
- The 4 grey LOD `_L_s` maps get the same rebuild, from their LOD0 decision.

**Phase 2: weapons and shields**
- **Scope:** 227 `WP_` archives, 193 albedos.
  - 81 have half-res spec and normal maps.
  - 112 are already matched; those get the mask rebuild but no normal work.
- **Main difference from armor:** 169 of 193 weapon textures use a single MTD, so the mesh split gives no texel-level mask. The mask has to come from texel signals:
  - QLOC G, cleaned up (UV island coherence, morphology);
  - albedo colour (grey blade or plate vs brown grip, wrap or wood);
  - PTDE spec.
  - Every weapon gets a crop-sheet review.
- **On P_Metal weapons (158 materials), both outcomes work in the texture:** a dielectric texel (G=0) gets a real F0 through B, because the spec power is 1. Grips, wood hafts and wraps become proper leather or wood with no MTD change.
- **Leather/DullLeather weapons** (catalysts, talismans, whips, some shields) get metal parts as the high-reflectance dielectric, as on armor.
- **Skipped:** Ps_Wander_Ghost (28 materials). The 3 M_7Metal (map-style) materials are checked by hand.

**Phase 3:** rebuild the release zip from the installed state.
