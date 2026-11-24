# Heightmap team: patcher / packer lane

2026-11-23. Contract: `heightmap-contract.md`. Nothing is installed and the game folder is untouched; every output is under `metal_roughness_patch/work/mapheight/`.

## Where things stand

- `flver_write.py` (FLVER structural editor) and `tpf_pack.py` (texture archive packer) pass every round-trip proof below.
- `map_height_patch.py` has all six stages. A **dummy pilot** (one material) is built and passes `verify`.
- The **real pilot is waiting on the generator's `heights/manifest.json`**. After that, it is a single command (see "Pilot").

## 1. `flver_write.py`: the FLVER editor

### Method

It **re-serializes** everything before `data_off`: the header, the fixed tables, layout members, bounding boxes, the mesh index lists, the GX lists and all strings. The vertex/index data block is then copied byte for byte.

- Face set `ioff` and vertex buffer `boff` are measured from `data_off`, so the data block itself never changes. Only `data_off` and the absolute pointers in front of it move.
- The pointers it rewrites:
  - header `data_off` (0x0C) and the texture count (0x58)
  - material name, MTD and GX offsets (a shared GX list is written once)
  - bone name offset (+0x0C)
  - mesh bbox, bone-index, face-set-index and vertex-buffer-index offsets
  - layout member offset
  - texture path and type offsets

### File layout it reproduces (measured)

In order:

1. header and the fixed tables: dummies, materials, bones, meshes, face sets, vertex buffers, layout headers, texture headers
2. layout members, padded to 0x10
3. mesh bboxes, padded to 0x10
4. bone-index lists, padded to 0x10
5. face-set lists, padded to 0x10
6. vertex-buffer lists, padded to 0x10
7. GX lists, padded to 0x10
8. strings: for each material its name and MTD, then (path, type) for each texture; padded to 0x10
9. bone names, padded to 0x20
10. the data block

**String "trails".** 72 of the Burg files had zero bytes after some MTD strings. These are leftovers of earlier in-place MTD shrinks (the `_Spec` swaps). Each string's trailing bytes are kept as they are. When an edited string still fits in its old footprint, it reuses that footprint.

### Edits

- `set_mtd(mat, path)`: longer strings are fine.
- `set_texture(mat, 'g_Height', path)`: if the material already has an entry of that type, its path is replaced. Otherwise a new entry is **inserted at the end of the material's run**; `tex_index` of later materials shifts and the texture count is updated.
- The new entry's last 0x18 bytes: scale 1.0, 1.0; `unk10`=1, `unk11`=1; the rest 0. Every filled `g_Height` in a real `M[DBH]` material stores exactly this (the survey found 729 of those in m10_01).
- An empty entry that gets a path also has its `00 00` bytes flipped to `01 01`.
- The `g_Height` path copies the style of the material's own `g_Bumpmap` path (same directory, `<name>_h.tga`).
- It **refuses** a file whose texture runs are not contiguous and in order, that has unowned textures, that is not UTF-16, or whose pooled strings would break.

### Proofs

Files are in `work/mapheight/build/_proofs/`.

- **Gate: unchanged round trip.** All **3149 / 3149** map FLVERs (every `map/mXX_YY_ZZ_WW/*.flver.dcx`) re-serialize byte-identically; 0 are refused. Every build runs this check again: `Doc(strict=True)` on the source, and again on the patched output. Output: `flver_gate.json`.
- **Edit proofs** (`py -3 flver_write.py proof`, output `flver_proof.json`), on Undead Burg `M[DB]` materials:

  | case | file | result |
  |---|---|---|
  | first material | `m0100B2A10` mat 0 | insert, 0 problems |
  | middle material | `m0007B1A10` mat 1 | insert, `tex_index` shift checked, 0 problems |
  | last material | `m0002b1a10` mat 2 | insert, 0 problems |
  | two inserts in one file | `m0100B2A10` mats 0 and 1 | 0 problems |

  - `deep_compare` checks the resolved content of every pointer, not the offsets. That covers:
    - layout members and the mesh bbox, bone, face-set and vertex-buffer lists
    - GX bytes per material, bone names, the masked fixed tables, and material flags/unk
    - the texture runs (expected = old run plus the edit) and each material's `tex_index` (old + shift)
  - Two hard checks: `data[data_off:]` is byte-identical and `data_len` is unchanged.
  - The patched file is also re-parsed with `obj_spec_swap.flver_parse` (unedited materials unchanged) and with `flver2.py`: meshes, face sets, vertex buffers, layouts, **positions of every mesh and triangles of every face set** are equal.
  - **Negative controls:** a flipped data byte, a flipped bbox byte and a wrong edit list are each caught in all four cases.
- **Against a real `M[DBH]`.** The patched `m0007B1A10` mat 1 was compared with the real `m0003B2A10` "Material #709". They have the same type order (Diffuse, Specular, Bumpmap, DetailBumpmap, Height), the same `g_Height` entry bytes and the same MTD directory. The only other difference is the file's own untouched empty `g_DetailBumpmap` (`00 00` here, `01 01` in the reference); both forms occur in the vanilla files.
- **Survey (no blocker).** Material `flags` do not follow the MTD family, and the vertex layouts are the same for H and non-H. For example, both `M[DB]` and `M[DBH]` mostly use `pos, bone idx, normal(13), uv(15/16), tangent(13), color(13)`. A string and texture edit alone is therefore equivalent to how the vanilla `M[DBH]` pieces are stored.

## 2. `tpf_pack.py`: the texture archive packer

### Format (measured on all 53 map `tpfbhd` files)

- **BHF3 header:** `BHF3 07D7R6`, format 0x74 (`GI_EnvM_m12`: 0x54).
- **Entries:** 0x18 bytes each: flags 0x40, size, offset, id, name offset, unpacked size (always equal to size).
- **Names:** packed right after the entry table in entry order, with no padding at the end.
- **BDT:** a 16-byte BDF3 header, then the entries back to back in entry order, each start 16-aligned, with nothing after the last entry.
- **ids:** 13 user-edited archives have duplicate or gapped ids. New ids are `max+1`.
- **`_h` entries:** `<name>.tpf.dcx`; DCX DFLT level 9 (one header template for all 149); a TPF with one texture (platform 0, flag2 3, encoding 2).
  - Texture record: format byte 1 (DXT1), cube 0, mips = the DDS mip count, flags 0.
  - The name follows a 0x14 entry and the DDS starts on a 4-byte boundary.
  - The header "data size" field is the file size minus the end of the names.

### Proofs

- **BHF3 unchanged round trip:** 53 / 53 headers are byte-identical. The BDT is append-only, so an untouched BDT is identical by construction, and verify checks it with an md5 of the old-length prefix.
- **TPF re-synthesis:** each of the 149 live `_h` TPFs was rebuilt from (name, DDS, format byte).
  - **129 / 129 original-style ones are byte-identical.**
  - The other 20 come from a different writer (mips byte 0, a 0x30 entry, 16-aligned data) and are user-tool repacks.
  - New entries are written in the original style.
- **DCX:** all 149 headers match the template. Python's zlib level 9 does not reproduce From's compressed bytes, but the payload is identical. New entries only need to be valid.
- **Add plus replace** into a copy of `m10_0002` (`py -3 tpf_pack.py proof`, output `tpf_proof.json`):
  - The old BDT prefix md5 is unchanged and untouched entries are unchanged.
  - New blobs sit past the old end and are 16-aligned; they read back, decompress and re-synthesize.
  - `mode='add'` refuses an existing name.
  - "Replace" repoints the entry; the old bytes are left orphaned.

### Cross-block textures

`map_height_patch` adds each needed `_h` **once per area load set** (`census.files[].loads`). It skips names already visible from any `.tpfbhd` or loose `.tpf.dcx` the area loads.

- The new texture goes into the archive that holds its normal, or else the first block archive.
- An `_h` that exists only in another block (census `h_exists`) is **copied byte for byte** from that block's archive. This is the contract's REUSE rule; nothing is regenerated.
  - Verbatim copies skip the canonical-TPF check, so the 20 repacked `_h` files are fine. 248 selected materials reuse one of those; without this the build would have aborted.
  - When the only copy is in a loose multi-texture `.tpf.dcx` (e.g. `m10_9999.tpf.dcx`), that texture is re-wrapped as a canonical single-texture entry.
  - Where `h_md5_conflict` applies, the first `.tpfbhd` copy wins.
- Existing `_h` files that the census marks `reuse?flat` (4 textures, 70 selected materials) are **skipped and reported**. `--allow-flat` uses them anyway.
- **Generated DDS check** (`check_bc1`): DXT1 FourCC, not a cube map, a **full** mip chain, and a payload length exactly matching width × height × mips. Anything else is refused. Each rule was tested with a negative case: short payload, wrong mip count, DXT5.

## 3. `map_height_patch.py`: the stages

```
py -3 map_height_patch.py build   [--only FILE:MAT[,FILE:MAT]] [--dummy] [--exclude-mapspec | --stack-mapspec]
                                  [--buckets A,B[,C]] [--manifest PATH] [--build-dir DIR]
py -3 map_height_patch.py verify | backup | install | restore [--force] | status
```

### Inputs

- `work/mapheight/census.json`. Materials are selected with `status=ok` and `bucket` in `--buckets`; the default is A and B, and C waits for gate 1. Flagged materials are refused, including under `--only`.
- `work/mapheight/heights/manifest.json`. The loader accepts any of these forms:
  - `{"textures": {name: rec}}`
  - `{name: rec}`
  - a list of records with a `name`, `h` or `wanted_h` field

  Each record carries `file`, `path` or `dds` (default `<name>.dds`), an optional `md5`/`out_md5`, `skip`, and `reason`. An md5 mismatch aborts the build.
- The height name is always the census `wanted_h`.

### map_spec_swap

**All 170 FLVERs in map_spec_swap's build are already installed** (live == its `new_md5`). The census therefore read the swapped MTDs, and the live file is the right base.

- `--exclude-mapspec` and `--stack-mapspec` only matter for files where map_spec_swap is **pending** (live == its `src_md5`). Without either flag, the build refuses those.
- **Rollback order:** restore heights first, then map_spec_swap. map_spec_swap's own `restore` skips a file that is neither its original nor its patched version, so it never overwrites ours.

### Safety

- Every FLVER passes the strict round-trip gate plus `deep_compare` at build time. `verify` re-derives all of it from `build.json` and also checks:
  - every patched material's `g_Height` resolves to an archive its area loads, with the built archives counted in place of the live ones
  - the DCX header is unchanged apart from the sizes
  - the archives pass the append-only checks
- **install refuses:**
  - while `DarkSoulsRemastered.exe` runs (it was running during this session and the check fired)
  - for a `--dummy` build
  - without a matching backup
  - when any live file is not the md5 it was built from
- **Install order** is BDT, then BHD, then FLVER, because the appended BDT is a superset the old BHD can still read. **Restore** runs in the reverse order.
- The stages were exercised against a fake game root in scratch:
  - install refused without a backup and on a tampered live file
  - the install order was right, and a second install was a no-op
  - restore order was right, and restore skipped a tampered file unless `--force` was given
- **Implemented but never exercised:** the mapspec `pending` branches (the default refusal, `--exclude-mapspec`, `--stack-mapspec`). No file is pending today.
  - Stack mode also needs a census taken while the file was pending, because the build first checks the live md5 against the census.
- **Never run:** the default mass build (no `--only`).
- `--only` takes `FILE.flver.dcx:MAT`, where MAT is an index or a material name. Names may contain `:` (`1:壁1`); this was tested.
- Other paths tested in scratch builds:
  - bucket B (no `g_Height` slot, so an insert)
  - an existing `_h` in the same block (reused, nothing packed)
  - a cross-block `_h` (`m14_B_wall_00_h` copied into `m10_0000`)
  - the manifest path, including a generator `skip`
  - a flagged `_Edge` material (refused)

**Disk cost.** The build holds a full BDT copy for each touched archive (60–440 MB), and the backup holds another.

## Pilot

The dummy pilot is **built and verified** (`work/mapheight/build.json`, `dummy: true`). Install refuses it.

- **Material:** `map/m10_01_00_00/m2510B1A10.flver.dcx` mat 19 `1:壁1`.
  - `M[DB][L]` → `M[DBH][L]`; `g_Height` inserted as `N:\FRPG\data\Model\map\m10\tex\m10_01_cs_wall_01_h.tga`.
  - Normal `m10_01_cs_wall_01_n` (BC5); 32 442 faces.
  - The texture goes into `map/m10/m10_0000.tpfbhd/.tpfbdt`, next to its normal.
- **md5s:**

  | file | orig | patched (dummy) |
  |---|---|---|
  | FLVER | `80f78db9acd6a155f0e2cc52a54d66fd` | `006584def213b6dba042e9c969b2af54` |
  | BHD | `5592da04abcb4aeafb264555f0a42285` | `3032a1e1dcd724ee8aaff059a7f46aad` |
  | BDT | `b87801202c98f76706ad03eb0b56d01b` | `a1892457ebdcb405a4df7cc8ceb3a286` |

- **Patched texture run:** Diffuse, Specular, Bumpmap, Lightmap, DetailBumpmap (empty), Height.
  - The vanilla `M[DBH][L]` pieces (survey of m1x areas) mostly use D, S, B, L, H with no DetailBumpmap entry (1358). D, S, B, L, H, DetailB occurs once, and D, S, B, L, DetailB without H occurs 6 times.
  - **The exact order D, S, B, L, DetB(empty), H has no vanilla `[L]` precedent.**
  - The engine should bind by slot type name, and `M[DBH][L]` has no DetailBumpmap slot, so the empty entry should go unused. Still, keep it on the suspect list at gate 3 if the pilot misbehaves. The two fallbacks are inserting before the empty DetailBumpmap, or dropping that empty entry; both are one-line changes in `set_texture`.
- **Why this one:** it is in the area (m10_01), it is a wall (`M[DB][L]`), it is not in map_spec_swap's build, its normal is in the block, and no `_h` exists for it. The lead picks the in-game pilot surface.
  - For "a wall plus its floor", the same FLVER has mat 29 `97:タイル` (`M[D][L]` → `M[DBH][L]`, `m10_01_cs_floor_01_n`), so: `--only map/m10_01_00_00/m2510B1A10.flver.dcx:19,map/m10_01_00_00/m2510B1A10.flver.dcx:29`.

The real pilot, once the generator's manifest exists:

```
py -3 map_height_patch.py build --only map/m10_01_00_00/m2510B1A10.flver.dcx:19
py -3 map_height_patch.py verify
# lead only, game closed, user OK:
py -3 map_height_patch.py backup
py -3 map_height_patch.py install
```

Undo: `py -3 map_height_patch.py restore`.

## Notes and open points

- **Census vs contract.** 77 `M[DB]` materials and some `[L]`/`[M]` ones already carry a `g_Height` entry, and hundreds of `M[DBH]` materials have none. `set_texture` handles all four mixes: MTD only, path only, insert only, or MTD plus insert.
- **Fixed in this pass:** `map_height_patch` no longer reads the census `h_name` (an existing, possibly unresolved path) and always uses `wanted_h`. A B-bucket path pointing at a missing texture is overwritten with the generator's name.
- **Mass-build cost.** Many archives get one BDT copy each, about 4 GB per block set in build and the same again in backup. If that is too much, an in-place append install (write the tail to the live BDT) would avoid the copies, but it is less safe to restore. That is the lead's call.

## Real pilot: built, verified, backed up (2026-11-23 11:34). NOT installed.

### Scope (lead's request)

- **Wall and floor:** `m10_01_00_00/m2510B1A10` mat 19 (cs_wall_01 brick) and mat 29 (tile floor), both `→ M[DBH][L]`.
- **fps test:** the B-bucket consumers of `m10_wood_passage_n` in m10_01.
  - There are 63 materials in 52 FLVERs, so I ranked the pieces by distance from their world bounding box (MSB placement, Y rotation applied) to the Hellkite `c3460` (6.6, 17.8, 23.6) or the spawn point `c0000_0009` (23.1, 9.5, -24.4).
  - I took the **13 pieces that rank in the top 15 under both Y-rotation sign conventions**: `m2000B1` (mats 1, 10, 30), `m2010B1` 4, `m2100B1` 4, `m2105B1` 9, `m2200B1` 3, `m2213B1` 8, `m2225B1` 10, `m2230B1` 10, `m2252B1` 1, `m2330B1` (14, 40), `m3004B1` 5, `m3120B1` 4, `m3121B1` 4.
- **Total:** 14 FLVERs, 18 materials, 3 new textures in 2 archives. Nothing was skipped, and verify flagged nothing.

### Texture-run order

The insert position (and, only where it helps, dropping an **empty** entry that the target MTD has no slot for) is chosen to maximise the vanilla count of the resulting run for the target MTD. The counts are over all live map FLVERs, cached in `_proofs/vanilla_orders.json`. Existing `g_Height` entries are filled in place.

| materials | run | vanilla count |
|---|---|---|
| mats 19 and 29 (`[L]`) | D, S, B, L, H (empty DetailBumpmap dropped; `M[DBH][L]` has no such slot) | **1358** (was 0) |
| 10 wood materials | D, S, B, DetB, H | 1220 |
| `m2200` | D, S, B, DetB, H, L | 37 |
| 4 wood materials (`m2100`, `m2225`, `m2252`, `m3004`) | D, S, B, L, DetB, H | **2** (best insert available; DetB is a real `M[DBH]` slot, so it is kept) |

### Variants

Variants are packed per normal copy: each archive holding a copy the area loads gets that copy's height, or its variant, and a skipped variant is left out. None of the pilot textures has variants.

### Files

The new archive entries are `m10_01_cs_wall_01_h` and `m10_01_cs_floor_01_h` in `m10_0000`, and `m10_wood_passage_h` in `m10_0003`. Their DDS md5s equal the manifest's `out_md5`. Backup: `map_height_backup_2026-11-23/` (677 MB, manifest.json).

### Install and restore (game closed)

```
py -3 map_height_patch.py install
py -3 map_height_patch.py restore
```
