# Investigation B: can the c2870 strand rig transfer to the player Giant set?

Read-only. Nothing under the game folder was written. Scripts and extracted copies are in this folder (`dump_flver.py`, `cmp.py`, `skel_anim.py`, `scan_parts.py`, `sample30.py`, `cloth_hits.py`; extracts in `ext/`). Raw outputs: `c2870_dump.txt`, `scan_parts.txt`.
Tooling: soulstruct 2.6.0 (`soulstruct.flver`, `soulstruct.havok`). The module is `soulstruct.havok`, not `soulstruct_havok`.

## 1. Player Giant set (FACT)

Source: `param/GameParam/GameParam.parambnd.dcx`, EQUIP_PARAM_PROTECTOR_ST, names from `msg/ENGLISH/item.msgbnd.dcx` `Armor_name_.fmg`.

| row | name | EquipmentModel | category | parts file used |
|---|---|---|---|---|
| 530000 | Giant Helm | 2870 | 5 | `parts/HD_A_2870.partsbnd.dcx` |
| 531000 | Giant Armor | 2870 | 2 | `parts/BD_A_2870.partsbnd.dcx` |
| 532000 | Giant Gauntlets | 2870 | 1 | `parts/AM_A_2870.partsbnd.dcx` |
| 533000 | Giant Leggings | 2870 (gender 3) | 6 | `parts/LG_M_2870` and `LG_F_2870` |

The `_M` and `_F` variants exist for each. Each FLVER is inside the partsbnd (for example `BD_A_2870.flver`, 80 bones, 5 meshes).

## 2. Giant FLVER bones and meshes (FACT)

| file | bones | meshes | notes |
|---|---|---|---|
| BD_A_2870 | 80 | 5 | root bone `BD_A_2870` (dummy). No `Front`/`Back`/`waist` bones |
| HD_A_2870 | 78 | 2 | Head only, no tabard |
| AM_A_2870 | 78 | 1 | hands |
| LG_M_2870 | 81 | 3 | root `LG_M_2870_A`; `LG_F_2870` 80 bones, 3 meshes |

BD_A_2870 meshes (verts, material, MTD, weights):

| mesh | verts | MTD | bbox y (m) | weighted to |
|---|---|---|---|---|
| 0 | 2385 | P_Metal | 1.005 to 1.536 | arms, Pelvis, Spine, clavicles, Spine1 |
| 1 | 243 | P_DullLeather Edge | 0.837 to 1.511 | Spine1, Pelvis, Spine, clavicles |
| 2 | 681 | P_Metal | 0.618 to 1.095 | L_Thigh, R_Thigh, Pelvis, Spine |
| 3 | 69 | P_DullLeather Edge | 1.083 to 1.510 | Spine1, Spine, Pelvis, clavicles |
| 4 | 136 | P_Metal | 1.342 to 1.537 | Spine1, Neck, clavicles |

Tabard candidates are mesh 1 and mesh 3 (leather). Both are weighted only to real skeleton bones, rigidly to torso bones. No weight goes to any strand bone (FACT).

Comparison with c2870 tabard meshes 5 and 6 (INFERENCE on which Giant mesh is the tabard):

| | c2870 mesh 5 + 6 | BD_A_2870 mesh 1 + 3 |
|---|---|---|
| verts | 187 + 171 = 358 | 243 + 69 = 312 |
| bone-length ratio (c2870 / player) | Spine1 2.61, Neck 3.36, L_UpperArm 2.77, L_Forearm 3.08, L_Thigh 3.71 | median about 3.1 |

The c2870 local bone lengths come from the FLVER translate values. The ratio is computed from bone-to-parent distances, which do not depend on the rotation convention.

## 3. Skeleton and FLVER bone sets (FACT)

| set | bones | notes |
|---|---|---|
| c0000 Skeleton.hkx (`c0000.anibnd.dcx`, Skeleton.hkx) | 61 | standard player bones; no strand bones; no cloth-like bones |
| c0000 chrbnd flver (`c0000.flver`) | 80 | 0 meshes (skeleton-only file) |
| c2870 Skeleton.hkx | 104 | includes Front_00..05, Back_L/M/R, waist, pad, side |
| c2870 flver | 111 | 7 extra: Model_Dmy, WP_A_1527, c2870, c2870_weapon, dmy01, sfx_dummy_1, 固定dmy |

c0000 flver minus c0000 skeleton = 19 extra bones: 9 `*Nub` (HeadNub, L/R_Finger0/1/2Nub, L/R_Toe0Nub), Model_Dmy, c2030_sfx_dummy and 8 Japanese-named dummies. No strand bones (FACT).

Full parts scan (740 non-`_M` partsbnds, all parsed without error, compared against the c0000 flver bone set):

| extra bones | files | what it is |
|---|---|---|
| `bag_00`, `bag_01`, `bag_b_R`, `bag_B_L`, `bag_L`, `bag_R` | 365 to 372 | pouch/dummy bones, present in most sets |
| `R_Weapon_to_left`, `L_Arm_Root`, `R_Arm_Root` | 235 to 374 | weapon/arm helpers |
| `Cloth_L`, `Cloth_R` | 6 | root bones (no parent) in the 2520 family (e.g. BD_M_2520, LG_M_2520). Length about 1.02 m. **No mesh in the sampled files is weighted to them** |
| `L_Back_AS`, `R_Back_AS`, `L_Waist_AS`, `R_Waist_AS` | 10 | roots in AM_A_9600, LG_A_9600, FC_*_9900, HR_*. Parts with `meshes=0` in the two sampled files, i.e. skeleton-only |
| `L_pad`, `R_pad` | 6 | in the 9720 family (BD_M_9720). Not weighted to any mesh in the sampled files |
| `L_Finger3/4` family | 29 | hand bones of the c2870-style fingers |
| `Front_*`, `Back_[LMR]_0x` | **0** | no parts FLVER has the strand bones |

The `Back_` grep hits were only the `_AS` bones. `_AS` and `_pad` bones are also not keyed by any c0000 animation.

## 4. Do parts carry extra bones? (FACT for presence; INFERENCE for engine behaviour)

- Yes. Parts FLVERs carry bones beyond the c0000 skeleton (dummies, nubs, `bag_*`, `_Arm_Root`, `_AS`, `_pad`, `Cloth_*`). 30+ diverse sets were sampled (`sample30.py`: Pharis, Painting Guardian, Thief Mask, Holy Robe, Ornstein, Black Knight, Elite Knight, Dingy Robe, Maiden Robe, Wanderer Coat, Crown of Dusk). None has strand chains.
- Animations: 4 `c0000_a00_hi.anibnd` files (a00_9000, 9001, 9002, 9010) each have 61 tracks, equal to the c0000 skeleton bone count. None keys a strand or cloth bone. No animation tracks reference the parts-only bones (FACT, four files checked).
- INFERENCE: the engine poses only bones of the character skeleton. Parts-only bones stay at bind pose. A parts FLVER cannot introduce a new simulated chain on its own.

## 5. Transplant estimate (numbers only; rough)

- **Anchor mapping (FACT):** the strand roots all parent to `Spine1` in the c2870 rig. c0000 has `Spine1`, so the anchor is by name.
- **Rescale factor (INFERENCE):** about 3.1 (range 2.6 to 3.7 from bone lengths). Applied to c2870 values: pivots 0.495 m to about 0.16 m (back) and 0.41 m to about 0.13 m (front); capsule radii 0.08 to 0.12 m to about 0.026 to 0.04 m; capsule lengths 0.24 to 0.43 m to about 0.08 to 0.14 m; stiff-spring rods 0.478 and 0.443 m to about 0.15 and 0.14 m.
- **Re-rigging (FACT: required):** 19 new bones (or 19 strand bones named after the c2870 rig) must exist in a skeleton the engine poses. Then the BD_A_2870 tabard meshes must be reweighted from torso bones to the strand bones.

## 6. Verdict

- Does the player Giant tabard already have strand bones? **No.** (FACT)
- Does the player skeleton have them? **No.** c0000 Skeleton.hkx has 61 bones with no strand bones, and no c0000 animation keys one. (FACT)
- Minimal file set for a real transplant (INFERENCE from the above):
  1. c0000 Skeleton.hkx (`c0000.anibnd`): add the 19 strand bones (parent Spine1).
  2. Every c0000 animation in that anibnd (at least the 4 checked, likely all 162 entries): add tracks for the new bones, or the track count will not match the skeleton.
  3. c0000 chrbnd: the flver bone list (add the 19 bones) and a new id-700 cloth rig with rescaled bodies.
  4. parts BD_A_2870 (and HD/AM/LG if needed): reweight the tabard meshes (BD mesh 1 and 3) onto the strand bones.
- **A parts-only change cannot work.** Parts FLVERs cannot introduce a simulated chain whose bones the skeleton does not pose.
