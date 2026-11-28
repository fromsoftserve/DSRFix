# Can c2870's tabard rig go on the player's Giant armor?

2026-11-28. Read-only investigation by three investigators: A (parts survey), B (bone and skin comparison) and C (exe static RE).
Nothing in the game folder was changed. It follows [c2870-cloth-findings.md](c2870-cloth-findings.md).
Raw outputs and scripts are in [c2870_cloth/player_transfer/](c2870_cloth/player_transfer/), and B's detailed tables are in `B/findings_B.md`.

## Answer

> **Revised 2026-11-28 by the world-add trace (see [World-add trace](#world-add-trace-2026-11-28)).**
> 1. **The chrbnd id-700 route is enemy-only.** The system that simulates id 700 is created only from the `EnemyIns` vtable slot 8. A c0000 id 700 would build the bone mapping and then never simulate, unless the exe is patched (FACT, static).
> 2. **There is an unused per-armor-part route that the player does reach.** An `.hkx` stored at partsbnd **id 300** (or 301) is loaded, given its own rigid-to-bone mapping on the part's own model, and turned into a physics system that is added to the world by the player's model-assembly code (FACT for the code path, static). No shipped partsbnd uses it.
> 3. **So a parts-only transfer may be possible after all:** put a rescaled c2870 rig at id 300 in `BD_A_2870.partsbnd`, and give the part FLVER the strap bones and weights (INFERENCE, untested in-game). The original verdict below assumed this route did not exist.

*Original verdict (superseded where it conflicts with the box above):* **The rig can't be added through the `parts/` files alone. It would have to go into the player character (c0000) itself.**

Three things are missing:

1. **The armor-part loader ignores file id 700.** The partsbnd loader only reads `.hkx` files with ids 300–303. The chrbnd loader reads id 700 (the cloth rig) for any character, and nothing in that code excludes the player.
2. **The player has no strap bones.** Neither the Giant armor FLVERs nor the c0000 skeleton contains `Front_*` or `Back_[LMR]_*`.
3. **The player's tabard is skinned rigidly.** Its leather meshes are weighted only to torso bones, so they would need re-weighting onto new strap bones.

## Player Giant set (FACT)

| row | name | model | files |
|---|---|---|---|
| 530000 | Giant Helm | 2870 | `HD_A_2870` (+`_M`) |
| 531000 | Giant Armor | 2870 | `BD_A_2870` (+`_M`) |
| 532000 | Giant Gauntlets | 2870 | `AM_A_2870` (+`_M`) |
| 533000 | Giant Leggings | 2870, gender 3 | `LG_M_2870`, `LG_F_2870` |

`BD_A_2870.flver` has 80 bones and 5 meshes:

| mesh | verts | MTD | height (m) | skinned to |
|---|---|---|---|---|
| 0 | 2385 | P_Metal | 1.01–1.54 | arms, Pelvis, Spine, Spine1, clavicles |
| **1** | 243 | P_DullLeather Edge | 0.84–1.51 | Spine1, Spine, Pelvis, clavicles |
| 2 | 681 | P_Metal | 0.62–1.10 | L/R_Thigh, Pelvis, Spine (likely the metal waist plates; on c2870 those are mesh 7) |
| **3** | 69 | P_DullLeather Edge | 1.08–1.51 | Spine1, Spine, Pelvis, clavicles |
| 4 | 136 | P_Metal | 1.34–1.54 | Spine1, Neck, clavicles |

INFERENCE: meshes 1 and 3 are the tabard. Together they have 312 verts, against 358 on c2870's meshes 5 and 6. Mesh 2 is metal and skinned to the thighs, so it is the waist plates, not cloth.

## Precedent survey (FACT)

- All 1245 partsbnds contain flver 1277, tpf 1214 and nested anibnd 20. **None has a top-level `.hkx`.** The 236 `.hkx` files inside the nested anibnds are all `hkaAnimationContainer` (animation or skeleton data).
- No parts FLVER has strap-chain bones. The extra bones that do exist (`bag_*`, `*_Arm_Root`, `Cloth_L/R` in the 2520 family, `*_Back_AS`/`*_Waist_AS` in 9600/9900, `L/R_pad` in 9720) carry no skin weights in the sampled files. No c0000 animation keys them either.
- `c0000.chrbnd` contains ids 100 tpf, 200 flver (80 bones, 0 meshes), 300 `c0000.hkx` (death ragdoll, 16 bodies), 400 dmy, 500 hkxpwv and 600 bsipwv. **It has no id 700.**
- The c0000 `Skeleton.hkx` (anibnd id 4000000) has 61 bones, all body bones. The anchor bone `Spine1` has exactly that name, which matches c2870.

## Exe loader (FACT unless marked; RVAs are offsets from base 0x140000000)

- No `_c.hkx` or `disableClothRigidHit` string exists in the exe. Files are chosen by numeric BND id.
- **chrbnd:** `ChrbndFileCap` vtable 0x1382e78, slot 6 = 0x58f410, loops over the entries.
  - id 300 → 0x58f5a2 and id 700 → 0x58f89b both call the hkx loader 0x2bf960.
  - id 700 is stored to `res+0x78`.
  - There is no player, NpcParam or ChrIns check here. `chr:/c0000.chrbnd` goes through the same path.
- **partsbnd:** `PartsbndFileCap` vtable 0x1383bc0, slot 6 = 0x592b80 → 0x55aa50 → 0x55acf0 → dispatchers 0x559630 and 0x559960.
  - They group entries by `id/100` and load hkx only for ids 300–301 and 300–303.
  - Category 7 has no branch, so **a partsbnd id 700 is skipped.**
- Havok Cloth (`hcl*`, `TtCloth`) appears only as content-tool plugin symbols. No runtime use was found.
- Confidence (C's own estimates): dispatch about 80%; parts skipping 700 about 75%, since a second parts loader isn't ruled out; player not excluded at load about 70%.
- **Consumer of `res+0x78`: traced (2026-11-28 follow-up, static).** Scripts are in `c2870_cloth/player_transfer/T/`; `xr.py` lists the call and RIP refs to an address, and `dz.py` disassembles a function.
  - A global chr-resource manager (pointer at 0x1c76168) holds **64 entry slots at `mgr+0x28`**.
  - **Request:** 0x348ec0 builds an entry with ctor 0x346de0. Inside it, 0x347010 loads `chr:/%s.chrbnd` and the related files, then the entry is stored in the first free slot (store at 0x348fa9).
  - **Per-frame tick 0x348e70** (called from 0x5194d0):
    1. It calls 0x349110. When `mgr+0x228 > 0` and `mgr+0x230` is empty, that function requests **`L"c0000"`** (string 0x12b32b8) through the same 0x348ec0.
    2. It then calls 0x347780 on all 64 slots.
  - 0x347780 waits until every file cap is ready (state byte `+0x38 == 4`; `0x58f3c0` is the chrbnd-ready check), then calls **0x3479a0**.
  - 0x3479a0 reads `[entry+0x40]` (the ChrbndFileCap) `+0x78`, which is the id-700 hkx. If that is non-null and the model is ready, it builds a **`PhysRigidToMdlMtx`** with vtable 0x130e3b8 and ctor 0x2c2a00. The arguments are the hkx and the model's bone matrix set, and the result is stored at `entry+0xe0`.
  - The class name says what it does: it copies rigid-body transforms onto model bone matrices, the write-back step.
  - The parts loader also builds `PhysRigidToMdlMtx` (0x55a390, 0x55acf0), but only from its own id 300–303 hkx.
- **Verdict (FACT for the resource path, about 80%):** if `c0000.chrbnd` has an id-700 hkx, the player's resource entry builds the same rigid-to-bone binding that enemies do. Nothing on this path branches on player vs enemy or reads NpcParam.
- **Still open (INFERENCE):** the per-instance step that adds the bodies to the physics world and keyframes `Spine1` wasn't traced. That means the code that reads `entry+0xe0`, plus the likely `FrpgPhysSysIns` (vtable 0x130bc30, ctor 0x2aa9a0, reached only through an indirect jump from 0x2aede0). A per-instance gate, such as NpcParam `disableClothRigidHit` or an EnemyIns-only call, can't be ruled out. Its likely job is collision filtering, not whether the rig spawns. Some entry points are Arxan-obfuscated (0x348ec0 starts with `jmp 0x2864fb6`), so a static trace further down is costly. A breakpoint on 0x2c2a00, or a write-watch on `entry+0xe0`, with a modded c0000 in-game is the cheaper way to confirm.

## World-add trace (2026-11-28)

Static only. RVAs are offsets from base 0x140000000. Scripts are in `c2870_cloth/player_transfer/T/`: `upc.py` walks callers with RTTI slot names and resolves chained unwind entries; `xa.py` finds rel32/abs64 refs; `cls.py` maps vtables to classes. Disassembly dumps are `dis_20b570.txt`, `dis_parts.txt` and `dis_parts2.txt`.

**Shared pieces (FACT)**
- `FrpgPhysSysIns` factory 0x2aede0 allocates 0x50 bytes and runs ctor 0x2aa9a0. The ctor gets an `hkpPhysicsSystem` through `[src]->vtbl[0x18]`.
- Of the three source thunks, only **0x2aeeb0** is referenced: hkx resource `[+0x58]` = `hkpPhysicsData` → `systems[0]`. Its callers are 0x208e50, 0x20b570, 0x2f9e30 and 0x3e8050.
- World add is **0x2afd50**(world = `[[0x1c74870]+0x28]`, system).
- `PhysRigidToMdlMtx` ctor 0x2c2a00(this, hkx, model) builds the body-to-bone map through 0x2c22a0. 0x2c2ab0 is a second ctor of the same class. 0x2c2150 builds `PhysRigidToDmyPly`, which binds bodies to dummy polys.

**Chrbnd id-700 rig: enemy-only (FACT)**
1. `EnemyIns` vtable slot 8 = 0x349fd0. At 0x34a2b5–0x34a32f it fetches the resource entry (0x31f1c0), the id-700 hkx (0x347be0 = `[entry+0x40]+0x78`, state 4) and `PhysRigidToMdlMtx` (`[entry+0xe0]`). It then calls **0x20b570**.
2. 0x20b570 allocates a 0x40 block at `[obj+0x130]` and creates the system through 0x2aeeb0 (edx = 5). It sets the collision filter through 0x2abba0 (0x4000000d / 0x35).
3. The per-frame 0x20b6c0 world-adds it at 0x20b798. It is called from `ChrIns`/`EnemyIns` slot 23 (0x320dd0) and from 0x320ae0. It does nothing while `[obj+0x130]` is null.
4. **0x20b570 has exactly one caller, `EnemyIns` slot 8.** 0x347be0 also has only that one caller. `PlayerIns` never builds the id-700 system, so the c0000 chrbnd transplant in the next section would load but not simulate. To use it, an exe hook (DSRfix-style) would have to call 0x20b570 for the player, with the same arguments.

**Per-armor-part rig: reached by the player (FACT for the path; INFERENCE where marked)**
1. **Load:** parts dispatcher 0x559630 groups entries as category = id/100, index = id%100. Category 3 with index < 2 loads hkx through 0x2bf960 into `res+0x48+idx*8` (0x5597c7 branch). The 4-slot dispatcher 0x559960 handles ids 300–303 (likely weapons, INFERENCE).
2. **Bind:** 0x55acf0 loops over i = 0..1, with model `[res+0x38+i*8]+0x28` and hkx `[res+0x48+i*8]`. It builds `PhysRigidToMdlMtx`(hkx, part model) → `res+0x68+i*8`, a second mapping → `+0x88`, `PhysRigidToDmyPly` → `+0x78` and `+0x98`, and a 0x2aa520 object → `+0x60`.
3. **Instantiate:** `PlayerIns` slot 8 (0x355890) → 0x206590, the model-assembly loop over slots 0–8. Slots 1–6 get their parts resource from 0x20ad90 and slots 7–8 from 0x2116e0 → 0x208530 → **0x2092c0**.
4. 0x2092c0 requires that the hkx exists, that 0x2c11d0(hkx) (rigid-body count of `systems[0]`) ≠ 0, and that the part model exists. It then allocates `[this+0x158+slot*8]` and calls **0x208e50**.
5. 0x208e50 reads the four mappings, creates the system through 0x2aeeb0(hkx, 5, …), applies the initial transform, and **world-adds it through 0x2afd50 at 0x20902e**.
6. 0x206590 is also used by menu models (`EzMenuAsmMdlIns`, `MenuPlayerMdlIns`, …) and `ReplayGhostIns`.
7. INFERENCE, not yet checked: that slots 1–6 cover the HD/BD/AM/LG armor parts; that 0x55acf0 runs for armor partsbnds as well as weapon ones; and how 0x2c22a0 matches body names to bones in a part FLVER whose bones are not in the c0000 skeleton.

**Other `FrpgPhysSysIns` users (unclassified):** 0x2f9e30 (stores at +0xb8) and 0x3e8050 / 0x3e5fc0 (reached from 0x3cbb50). Likely ragdolls or map objects.

**Cheapest next experiment, parts route (INFERENCE):**
1. Copy `BD_A_2870.partsbnd.dcx` into a mod overlay (not the game folder).
2. Add the 19 strap bones to its FLVER, parented to `Spine1`, and reweight meshes 1 and 3 onto them.
3. Add a rescaled c2870 rig as entry id 300, named for example `BD_A_2870.hkx`.
4. Equip the Giant Armor and turn in place. If the straps swing, the route works, and c0000, the skeleton and the animations need no changes.
5. If the game crashes or nothing moves, set a breakpoint on 0x2092c0 / 0x208e50 to see which check fails.

Part-only bones may not be posed by animation, but that does not matter here: the simulation, not animation, drives them. What matters is that the anchor body follows `Spine1`, and that `PhysRigidToMdlMtx` can write into the part model's bone matrices.

## DS2 / DS3 comparison (2026-11-28)

- **DS2 SotFS** (`Game/model/parts/`, already unpacked): 488 body bnds. Each cloth part ships `BD_xxxx_M_Cloth.hkx` (Havok 2014.1.0-r1 packfile), `BD_xxxx_M_Cloth.clm` (CLMP) and `FB_xxxx.acb` beside the flv and tpf. In the first 400 bnds, 164 have the hkx/clm pair.
  - The hkx holds **Havok Cloth (`hcl*`) data**: `hclClothContainer`, `hclSimClothData`, `hclObjectSpaceSkin*`, stretch, bend and local-range constraints, and capsule or tapered-capsule collidables named after body bones (`Collidable_Spine`, `Collidable_Pelvis`, `Collidable_L_Clavicle`, …).
  - The part FLVER adds its own cloth bones (e.g. `BD_1020_M_cape_cloth`, `BD_1020_M_pad-belt_cloth`).
  - Shared rigs are in `common_cloth.commonbnd.dcx` (6 `BD_*_A_cloth.hkx`).
  - **Not transferable to DSR.** hcl simulates vertices and needs the Havok Cloth runtime, and DSR's exe only carries hcl names as content-tool plugin symbols. What does carry over is the design: **cloth data lives in the armor part, not in the character.** That matches the dormant DSR id-300 route above, and supports it.
- **DS3:** packed in encrypted `Data0–5.bdt` plus the DLC archives. Not unpacked or inspected. It is expected to use hcl as well (unverified), so it is not useful for DSR's rigid system.

## What a transplant would take (c0000 route; needs an exe hook as well, see above)

| # | file | change | status |
|---|---|---|---|
| 1 | `chr/c0000.anibnd.dcx` Skeleton.hkx | append 19 strap bones (`Front_00..05`, `Back_L_00..03`, `Back_M_00..04`, `Back_R_00..03`) under `Spine1`, at the end (indices 61+) | required |
| 2 | `chr/c0000.chrbnd.dcx` c0000.flver | add the same 19 bones to the bone list | required |
| 3 | `chr/c0000.chrbnd.dcx` id 700 `c0000_c.hkx` | c2870 rig scaled down about 3.1× (range 2.6–3.7 by bone) and refitted to the player's bind pose | required |
| 4 | `parts/BD_A_2870(_M).partsbnd.dcx` | add the 19 bones and re-weight meshes 1 and 3 onto them | required |
| 5 | c0000 animations | probably none (see below) | INFERENCE |

**Animations, row 5:** every animation checked carries an explicit `transformTrackToBoneIndices` map: c0000 has 61 tracks mapping to bones 0–60, and c2870 has 104. If the new bones are added at the end, existing animations still bind correctly and the new bones fall back to their reference pose, which the physics then overrides.

The ~162 c0000 animations then would **not** need editing. This holds only if nothing else in the engine checks that the track count matches the bone count. It's unverified, so test it first, before building anything else.

Scaled values (INFERENCE, about 3.1× smaller):

| value | c2870 | player |
|---|---|---|
| pivots, back | 0.495 m | ~0.16 m |
| pivots, front | 0.41 m | ~0.13 m |
| capsule radii | 0.08–0.12 m | ~0.026–0.04 m |
| capsule lengths | 0.24–0.43 m | ~0.08–0.14 m |
| stiff-spring rods | 0.478 / 0.443 m | ~0.15 / 0.14 m |

The anchor `Spine1` capsule (r 0.479) also needs refitting to the player's chest. The masses can stay at 1.0, since the joints have no motors. Rather than scaling c2870's bind pose uniformly, refit the bodies to the new bones' bind transforms: the player's proportions differ by bone, with ratios from 2.6 to 3.7.

**Side effect (INFERENCE):** a c0000 chrbnd rig loads for the player whatever armor is worn. The straps would simulate, invisibly, with every other armor too. Fixing that would mean gating the rig in the exe, for example from the code that reads `res+0x78`, keyed on the equipped body armor id 531000.

## Open risks, in order

1. **Is c2870's physics actually live?** This was never confirmed in-game. c2870's animations key the strap bones (up to 48° in `a00_0500`). If the engine plays those keys instead of simulating, a transplant does nothing; the cheap alternative would be adding keyed strap bones to the player. Check first: in idle the keys move the straps 5° or less. Make the giant turn in place; if the straps lag or swing, the physics is live.
2. ~~Find the code that reads `res+0x78`~~ Done: the c0000 resource entry reaches `PhysRigidToMdlMtx` creation (see above). ~~Still open: the per-instance world-add~~ Done: id 700 is gated to `EnemyIns`; the parts id-300 route is not gated to it (see World-add trace).
3. Test in-game that appending bones to c0000 `Skeleton.hkx` without new animation tracks doesn't crash.
4. Tools: soulstruct-havok 1.5.0 reads these files, but writing a modified hk2015 tagfile (skeleton and rig) hasn't been tested. The FLVER edits can be done in FLVER Editor 2.5 or Blender.

## Fact vs inference

- **FACT:** param rows, file contents, bone sets, mesh weights, animation bindings, string absence, and the loader dispatch RVAs. The dispatch was read from disassembly, not run.
- **INFERENCE:** that meshes 1 and 3 are the tabard; that parts-only bones stay at bind pose; that animations need no edits; the scale factor; the always-on side effect; and the runtime behaviour after load.
