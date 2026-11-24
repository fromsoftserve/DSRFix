# Player Giant Armor cloth (engine-native test)

2026-11-24. This puts the Anor Londo giant's cloth-rigid tabard rig (see
[c2870-cloth-findings.md](c2870-cloth-findings.md)) on the player's Giant Armor (`BD_A_2870`). The
route is engine-native: it adds bones plus an id-700 `_c.hkx` to the player chrbnd. Whether DSR
loads the cloth rig for c0000 at all is **untested**. That is what this build is for.

**Status: INSTALLED 2026-11-24, in-game test pending.**

- Live hashes: anibnd 9fef058b, chrbnd 3962e453, BD_A_2870 68f960c1, BD_A_2870_M 21a20964.
- Backups in `player_cloth/backup/` (pre-install): anibnd 4853ac22, chrbnd 6e0c9336,
  BD_A_2870 a731c5a6, BD_A_2870_M 4153bc9c.
- Undo: `py -3 player_cloth/install.py --restore`.
- Installing needs Smithbox closed: it memory-maps `c0000.chrbnd.dcx`.

## What changes

| file | change |
|---|---|
| `chr/c0000.anibnd.dcx` | `Skeleton.hkx`: 61 → 75 bones. 14 `Cloth_*` bones are appended under `Spine1`, and the first 61 are unchanged. Player anims bind 61 tracks explicitly, so the new bones get no keys. |
| `chr/c0000.chrbnd.dcx` | new id 700 `c0000_c.hkx`; `c0000.hkxpwv` per-bone table 61 → 75 entries (`FFFF`), header updated |
| `parts/BD_A_2870(.|_M).partsbnd.dcx` | FLVER: 14 bones added (hierarchy under Spine1, binds match the skeleton to 0.7 mm). Tabard meshes 1 and 3 are reskinned below y = 1.22 (101 + 21 verts). The palettes are 29 and 13, under the cap of 38. |

`chr/c0000.hkx` (ragdoll) is **not** changed: soulstruct cannot write it (a shared motor object).
Its embedded `Master` skeleton stays at 61 bones while the anim skeleton has 75. On the giant all
three counts agree (104), so this mismatch is the first suspect if the game crashes or nothing
moves.

## Rig

| strand | bones | joints (world bind) | giant template |
|---|---|---|---|
| `Cloth_F_00..03` | 4 | x 0, z −0.255, y 1.22 → 0.82 | Front (single strap) |
| `Cloth_BM_00..03` | 4 | x 0, z +0.18, y 1.22 → 0.82 | Back_M |
| `Cloth_BL_00..02` / `BR` | 3 each | x ±0.27 → ±0.13, z +0.17, y 1.22 → 0.84 | Back_L / Back_R |

- **Anchor:** keyframed `Spine1`. Its torso proxy capsule sits 0.15 m up the spine, r 0.17.
- **Joints and constraints**, as on the giant:
  - one ball-socket chain per strand
  - one ragdoll limit per bone: root cone 30° and twist ±5° (front root ±2°); inner joints
    cone 20°, planes ±20°, twist ±5°
  - rigid stiff-spring cross-ties `BL/BR_01,02 ↔ BM_01,02`
- **Mass and damping:** mass 1, angular damping 0.05, gravity 1.
- **Scale adjustments:** inverse inertia is scaled by (L_giant/L_player)², ×9–26, to keep the
  giant's I/(m·L²) and so its swing speed. The chain's `maxErrorDistance` is scaled by segment
  length.

The player tabard is a narrow front strap plus a wide back panel. Both lie on the armor down to
about Spine1 height and hang free below it, so the roots sit at y 1.22 and nothing above that
moves.

## Files

- `player_cloth/build.py`: builds everything into `player_cloth/build/`. It reads
  `player_cloth/backup/` once that exists, else the live files. Run it with the scratch venv
  (soulstruct-havok 1.5.0 plus the generated `hkpStiffSpring*` types; see the c2870 findings).
- `player_cloth/verify.py`: offline read-back checks. All OK on build chrbnd 3962e453, anibnd
  9fef058b, parts 68f960c1 / 21a20964.
- `player_cloth/skin_preview.py`: CPU-skins the tabard with the strands swung, writes a PNG.
- `player_cloth/install.py [--restore]`: backs up the 4 live files once, into
  `player_cloth/backup/`.
- `player_cloth/bnd3w.py`: BND3 writer that can add entries (byte-exact no-op on chrbnd and
  partsbnd).

## Cautions

- **The rig runs for the player character model whatever armor is worn.** It is invisible
  without the Giant Armor. Human NPCs share c0000, so they get it too.
- **`armor_spec_audit` also installs `BD_A_2870(_M).partsbnd.dcx`**, for textures. Its install or
  restore would put back the vanilla tabard FLVER. After either, rerun `build.py` and
  `install.py`.

## In-game test plan

1. **Liveness:** with the Giant Armor on, roll, bow, or turn in place.
   - Live rig: the hem lags and swings, and stays plumb when the torso leans.
   - Dead rig: the hem stays fixed in the chest's frame. The new bones sit at their bind pose
     relative to Spine1, so it looks exactly like vanilla.
2. **Also check:**
   - another armor set (no change)
   - a human NPC
   - dying once
   - resting at a bonfire
   - warping
3. **If it crashes on load:**
   - `install.py --restore`
   - then bisect: anibnd and FLVERs only → plus the `.hkxpwv` → plus id 700
4. **If nothing moves**, suspects in order:
   1. writer artifact (control: a round-tripped giant `_c.hkx` installed into c2870)
   2. the ragdoll `Master` skeleton lacks the bones (make `c0000.hkx` writable)
   3. the engine ignores id 700 for c0000; only this one justifies the DLL route
