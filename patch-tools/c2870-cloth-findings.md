# c2870 (Anor Londo giant sentinel): how its "cloth" works

2026-11-24. Read-only investigation. Nothing under `chr/` was changed.

## Summary

The tabard on c2870 is not Havok Cloth (`hcl*`) and not a vertex simulation. It is a small
**Havok Physics 2012 (`hkp`) rigid-body chain rig**. FromSoft calls this a "cloth rigid"
(クロスリジッド; NpcParam field `disableClothRigidHit`).

- There are **20 capsule rigid bodies**. Each one is named after a skeleton bone and sits
  exactly on that bone's bind pose (3 mm / 0.1° offset, the same on every body).
- **`Spine1` is keyframed**: it follows the animated skeleton.
- The **19 strap bodies are dynamic**. They hang off `Spine1` in 4 chains (front ×6,
  back-left ×4, back-mid ×5, back-right ×4).
- The joints are a ball-socket chain solver plus a ragdoll cone/twist limit per joint. Four
  rigid stiff-spring cross-ties turn the three back strands into one panel.
- The skinned tabard meshes are weighted to those bones. Whatever pose the physics writes to
  the bones is what deforms the cloth.

The metal waist plates (`L_waist*`/`R_waist*`) are **not** part of the physics. They are
plain keyframed bones.

## Files involved (`chr/c2870.chrbnd.dcx`)

| id | file | what it is |
|---|---|---|
| 200 | `c2870.flver` | the mesh. The tabard is meshes 5 and 6 (see below) |
| 300 | `c2870.hkx` | **death ragdoll**: 17 `Ragdoll_*` bodies + `hkaRagdollInstance` + 2 skeleton mappers. It has no cloth bodies |
| 500 | `c2870.hkxpwv` | small FromSoft per-bone table (see the last section). It does not tag cloth bones |
| **700** | **`c2870_c.hkx`** | **the cloth rig**: `hkpPhysicsData` → 1 `hkpPhysicsSystem` → 20 bodies, 27 constraints |
| 800 | `c2870.chrtpfbhd` | textures |

All HKX files are Havok 2015.1 tagfiles (`TAG0`, SDK `20150100`). The exe is
`Physics_2012` 2015_1_0_LTS (QLOC build string).

Across the game, **32 of 193 chrbnds** carry an id-700 `_c.hkx`: c2290, c2360, c2370, c2390,
c2410, c2510, c2550, c2560, c2570, c2590, c2650, c2780, c2810, c2811, c2860, c2870, c2920,
c3230, c3320, c4090, c4100, c4150, c4160, c4180, c5220, c5270, c5271, c5280, c5300, c5330,
c5360, c5390.

## The rig (`c2870_c.hkx`)

Full dump: [c2870_cloth/c2870_c_dump.txt](c2870_cloth/c2870_c_dump.txt). Tables:
[c2870_cloth/c2870_c_summary.txt](c2870_cloth/c2870_c_summary.txt).

### Bodies

| body | motion | mass | capsule r / length | notes |
|---|---|---|---|---|
| `Spine1` | **KEYFRAMED** (`hkpMaxSizeMotion` with `type = 4`; 4 = KEYFRAMED in the Havok enum, consistent with its zero inverse mass) | ∞ | 0.479 / 0.118 | the anchor; animation drives it. The capsule sits 0.43 m along the bone (vertexA/B x = 0.426), so it is a chest-sized ball, probably the torso collision proxy for the straps (unverified, filter info is 0) |
| `Back_L_00..03` | dynamic, box inertia | 1.0 each | ~0.09–0.10 / ~0.40 | 4 segments, origin y 2.96 → 1.55 |
| `Back_M_00..04` | dynamic | 1.0 each | ~0.09–0.10 / ~0.40 | 5 segments (the middle strand is longest) |
| `Back_R_00..03` | dynamic | 1.0 each | ~0.08–0.10 / ~0.40–0.43 | 4 segments |
| `Front_00..05` | dynamic | 1.0 each | 0.076 → 0.119 / ~0.24–0.30 | 6 segments; thickens towards the hem |

The dynamic bodies all share these settings:

- linear damping 0, angular damping 0.05, gravity factor 1.0
- friction 0.3, restitution 0.8
- max linear/angular velocity byte 127 (the keyframed body has 255)
- deactivation class 2

Each capsule runs along the bone's local +X, from the joint towards the child. The `*_Nub`
end bones have no body, so they just follow their parent.

`collisionFilterInfo` is **0 on every body** in the file, so the engine must assign layers
when it adds them to the world. NpcParam 287000/287001/287010/287011 all have
`disableClothRigidHit = 0`. The Paramdex description says "set ○ if you don't want the cloth
rigid to hit yourself", so with 0 the strap capsules are presumably allowed to collide with
the giant's own body capsules.

### Constraints (27)

1. **4 × `hkpBallSocketChainData`** in `hkpConstraintChainInstance`s, each with an
   `hkpConstraintChainInstanceAction`. There is one per strand, each starting at `Spine1`:
   - `Spine1 → Back_L_00 → … → Back_L_03`
   - `Spine1 → Back_M_00 → … → Back_M_04`
   - `Spine1 → Back_R_00 → … → Back_R_03`
   - `Spine1 → Front_00 → … → Front_05`

   Settings: tau 0.6, damping 1.0, cfm 1.2e-8, maxErrorDistance 0.1, inertiaPerMeter 20,
   useStabilizedCode false. The pivots are the bone-to-bone offsets (~0.495 m along X on the
   back, ~0.41 m on the front).
2. **19 × `hkpRagdollConstraintData`**, one per dynamic body (child = A, parent = B). These
   add the angular limits:
   - **Root joints** (onto `Spine1`): cone 30°, plane limits ±30°, twist ±5°. `Front_00` has
     twist ±2°.
   - **Inner joints:** cone 20°, planes ±20°, twist ±5°.
   - The limits use tau 0.8 and damp 1.0.
   - Ragdoll motors are disabled, and `angFriction.maxFrictionTorque = 0`, so there is no
     joint friction and nothing pulls the straps back towards the animated pose.
   - Each of these also has its own ball-socket atom. Every joint is therefore
     position-locked twice, once by the chain solver and once by the ragdoll constraint.
3. **4 × `hkpStiffSpringConstraintData`**: horizontal cross-ties between the bone origins.
   `length == maxLength`, so they behave as rigid rods:
   - `Back_L_02 ↔ Back_M_02` (0.478 m) and `Back_R_02 ↔ Back_M_02` (0.478 m)
   - `Back_L_03 ↔ Back_M_03` (0.443 m) and `Back_R_03 ↔ Back_M_03` (0.443 m)

   The lower half of the back is one linked panel, while the top two rows of each side
   strand can splay apart freely. The front strap has no cross-ties.

```
              Spine1 (keyframed)
   ┌───────────┼─────────────┬──────────────┐
 Back_L_00  Back_M_00    Back_R_00       Front_00
 Back_L_01  Back_M_01    Back_R_01       Front_01
 Back_L_02══Back_M_02════Back_R_02       Front_02      ══ stiff spring (rigid rod)
 Back_L_03══Back_M_03════Back_R_03       Front_03
            Back_M_04                    Front_04
                                         Front_05
```

## Body-to-bone binding

- The cloth file has no skeleton mapper. Each body's name equals a bone name in `Skeleton.hkx`
  (anibnd id 1000000, 104 bones) and in the FLVER (111 bones).
- Every body's rest transform equals that bone's bind-pose world transform: 3.0 mm and
  0.06–0.12°, identical across all 20 bodies, so this is export rounding.
- So the binding is **by name, 1:1**, and the skeleton has the same hierarchy: all four strand
  roots are children of `Spine1`.

## Mesh side (`c2870.flver`)

| mesh | material | MTD | verts | weighted to |
|---|---|---|---|---|
| 5 | `#00# 布` ("cloth") | `C_DullLeather[DSB]_Spec` | 187 | `Front_00..05`, `Back_M_00/01`, `Back_L_00/01`, `Back_R_00/01` |
| 6 | `#00# 布a` | `C_DullLeather[DSB]_Edge_Spec` | 171 | all four strands, down to `Back_*_03`, `Back_M_04`, `Front_05` |
| 7 | `c2870_1` | `C_Metal[DSB]_Spec` | 547 | `L_waist00..02`, `R_waist00..02` (metal tassets; **not physics**) |

The tabard is just two small skinned leather meshes. It has no special vertex format: the
deformation is ordinary bone skinning.

## Animation side

- Every anim checked (`a00_0000` idle, `a00_0500`, `a00_3000` attack) binds all 104 bones,
  cloth bones included (`hkaSplineCompressedAnimation`).
- The cloth bones are **keyed** with real motion (authored or baked; the file can't tell).
  In `a00_0500`, `Back_L_03` swings 48° and `Front_04` 48°. In `a00_3000`, the back segments
  move ~21–28° and the front ~24–31°. In idle `a00_0000` they move 5° or less.
- The waist plates:
  - In `a00_0500`/`a00_3000`, `L_waist00`/`R_waist00` swing 32–73°.
  - In idle they are 0.00°.
  - `*_waist01/02` are static (0.00°) in all three anims.

  So the metal plates hinge at one joint, purely by animation.
- Script: [c2870_cloth/anim_motion.py](c2870_cloth/anim_motion.py).

So the animation files carry secondary motion for the tabard bones as well. **Inferred:**
- At runtime the keyframed `Spine1` body follows the animated Spine1.
- The 19 strap bodies are simulated, and their transforms are written back over the animated
  cloth-bone pose.
- The keyed cloth tracks would then be the fallback when physics is off or out of range
  (e.g. LOD or distance), or the initial pose when the rig spawns.

I have not checked in the exe whether the engine blends the two or overwrites outright.

## `c2870.hkxpwv` (partially decoded; not cloth)

- 1068 bytes. The tiling sums exactly:
  - a 0x20-byte header `01, (0,0x11), (0x68,0x11), 02`
  - 17 × 4 bytes of `0xFFFF` at 0x20
  - 104 × 8 bytes `(u16 group, u16 joint, u32 0)` at 0x64
  - 17 × 8 bytes `(u32 -1, u32 flag)` at 0x3A4
- 0x68 = 104 = skeleton bones and 0x11 = 17 = ragdoll bodies.
- In the 17-entry table, entries 4 and 5 have flag 1 and entry 16 has flag 2. In
  ragdoll-skeleton order those are R Calf, L Calf and Shield.
- Decoder: [c2870_cloth/hkxpwv_dump.py](c2870_cloth/hkxpwv_dump.py).
- The per-bone table tags exactly `L Thigh / L Calf / L Foot` as group **1000**, joints 1–3,
  and `R Thigh / R Calf / R Foot` as group **1001**, joints 1–3. Every other bone is `0xFFFF`.
- So it describes two **leg chains**. My best guess is foot IK or partial-ragdoll leg groups;
  the exe has the debug string `Draw RagdollParamId of Pwv [%s]`.
- RagdollParam row 1000 is "テスト飛竜の本体" with all zeros, and 1001 is not in DSR's param.
  The ids are therefore probably not RagdollParam rows here. Unconfirmed.
- It does not reference `Back_*`/`Front_*`/`*_waist*`.

## Fact vs inference

- **From the files:**
  - every number in the tables above
  - the chain topology
  - the keyframed anchor
  - name binding and pose match
  - mesh weights
  - animation tracks
  - the NpcParam flag
  - the 32-character survey
- **Inferred (engine behaviour):**
  - per-frame stepping
  - the keyframed `Spine1` being driven from the animated pose
  - write-back overriding the keyed cloth tracks
  - runtime collision filter assignment
  - the cloth hitting its own ragdoll capsules

  The strings back the subsystem, not the code path: `disableClothRigidHit` and Physics 2012.
  Havok Cloth (`hcl*`, `TtCloth`) is linked into the exe, but this rig doesn't use it.
- **Cheap in-game check:** in idle the keys move the straps 5° or less. If the straps visibly
  lag or swing when the giant turns in place, the physics is live. A deeper check would
  trace the id-700 load in the exe.

## Reproducing

Scripts are in [c2870_cloth/](c2870_cloth/). They need `soulstruct-havok` 1.5.0, which is in
a venv in the session scratchpad. Version 1.5.0 lacks `hkpStiffSpringConstraint*` for hk2015:
`gen.py` turns its TypeNotDefined error into its type-generator path, and the three generated
modules are saved in `c2870_cloth/` (they go in `soulstruct/havok/types/hk2015/_hkp/` plus
three import lines in its `__init__.py`).

- `summ.py c2870_c.hkx`: the body and constraint tables.
- `pp.py c2870_c.hkx`: the full object tree.
- `flv.py c2870.flver <metal_roughness_patch dir>`: FLVER bones and per-mesh bone weights.
