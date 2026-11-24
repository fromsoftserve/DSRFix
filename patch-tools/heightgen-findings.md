# Height map generator: findings (generator lane, 2026-11-23)

`metal_roughness_patch/heightgen/` reads the shipped map normal maps directly in their own DDS format (no BC1 or red-flip round trip). It writes depth maps that match the shipped map `_h` files byte-format-wise. Nothing is installed and nothing is written under the game folder.

## How to run

Run from `metal_roughness_patch/heightgen/`.

| Command | What it does |
|---|---|
| `py -3 gen.py batch [--only a_n,b_h] [--jobs 8] [--force]` | Census worklist → `work/mapheight/heights/<name>_h.dds`, `heights/variants/<archive>/<name>_h.dds` and `manifest.json`. Resumable: an entry is skipped when the params key, the census copy md5 and the output md5 all still match. |
| `py -3 gen.py one <normal> [--out f.dds]` | Any single map `_n`. |
| `py -3 gen.py previews <normal> ...` | `work/mapheight/previews/<name>.png`: normal, generated depth, lit relief, and the real `_h` where one exists. |
| `py -3 scan_formats.py` | Header-only inventory of every map `_n`/`_h` → `heights/scan.json`. Takes under 1 s. |
| `py -3 validate.py cache\|sweep\|report\|final` | Validation against the shipped pairs → `heights/val/`. |

`batch`, `one` and `previews` all take the knobs `--strength --hp --tilt --lp --top-pct --deep-value --gamma --flat-skip --flat-full`. Changing a knob changes the params key, so the next `batch` regenerates everything.

The modules:

| Module | Role |
|---|---|
| `decode.py` | BC5 through the numpy `bc5.py`, copied from `floor_stone_05_n_backup_2026-11-23`; everything else through PIL. Z is reconstructed. |
| `integrate.py` | Periodic Frankot-Chellappa, high-pass, spectral tilt, low-pass, depth anchoring and the flatness score. |
| `bc1.py` | Numpy gray BC1 encoder and DDS writer. |
| `archives.py` | Read-only BHF3/TPF access: seek reads, and partial-DCX header reads. |

## Formats found (`map/mXX/mXX_NNNN.tpfbhd`)

**Normals (`_n`)**

- 1571 are BC5. The header variants are DX10:83, ATI2 and BC5U, all with TPF format byte 36.
- 5 are BC1 (byte 1 or 24).
- No map `_n` is BC3 or BC7.
- After merging, all 636 generated textures come from BC5 sources (592 labelled BC5 and 44 ATI2 in the census).
- The census listed 2 BC7 "normals" (`m10_01_distant_01`, `m13_N_wall_05`) and 1 DXT1 one (`m14_B_wall_16`). These are **albedos referenced from `g_Bumpmap`**. Each has a real `<name>_n` sibling that wants the same `_h`.
  - The batch merges them: the real `_n` is the source, and the consumers of both are kept (`merged_from`).
  - A non-BC5 source that is not named `_n` is marked `skip`.
  - `m06_bg_cliff_01_NRM` is a genuine BC5 normal with an `_NRM` name, so it is generated.

**Heights (`_h`)**

- 140 are BC1, 1 is BC7 (`m12_dlc_B_wll_03_h`) and 2 are RGB32 single-mip.
- Of the BC1 files:
  - TPF format byte: 1 in 119 files, 0 in 17, and 36 or 38 in the rest.
  - TPF flags: 0.
  - DDS flags: `0xA1007`. Caps: `0x401008`. There is an `NVT3` tag in the reserved bytes.
  - Mips: a full chain.

**Size relation over 141 shipped pairs:** 70 `_h` are the same size as their `_n`, 34 are 2x, and the rest vary.

## Output format (chosen)

- **Pixels:** BC1 gray, with depth in R (5-bit endpoints, 4-colour blocks); G and B follow R.
- **Mips:** a full chain, box filtered.
- **Size:** the same as the `_n`.
- **DDS header:** a copy of the shipped `m16_wall_01_w_h` header bytes, including `NVT3`. Only height, width, pitch and mip count are patched. A check shows only bytes 13, 17, 22 and 28 differ from the real header.
- **For the packer:** TPF format byte **1**, flags **0**, both recorded per texture.
- **Encoder check:**
  - PIL decodes our BC1 to within ±1.2/255 of our own reference decoder.
  - Median mip-0 RMSE on the generated depth is 0.011, and mip-1 RMSE is 0.018. A 5-bit step is 0.032.

## Sign convention, verified per format

Each shipped `_n` was integrated with all four (sx, sy) sign combinations and correlated with the real `_h`, read as height = 1 − depth.

| `_n` header | Pairs | (+,+) | (−,−) | Mixed |
|---|---|---|---|---|
| BC5 DX10:83 | 93 | 72 | 13 | 8 |
| ATI2 | 36 | 31 | 3 | 2 |
| BC5U | 8 | 6 | 1 | 1 |
| BC1 (DXT1) | 1 | 1 (r 0.47) | – | – |

**The convention X = −dh/dx, Y = −dh/drow (sx = sy = +1) holds for every BC5 header variant.** It also matches `work/mao/calib.json` from the material-AO lane. The mixed-sign winners are all weak: best |r| < 0.6, and mostly below 0.3.

**BC1 rests on n = 1. BC3 and BC7 rest on n = 0, but no map normal uses either.** The manifest carries `sign` and `sign_verified` per texture, and all 636 outputs are verified.

### Shipped `_h` that disagree with their own normal

A (−,−) winner is an exact negation, so in those pairs the shipped `_h` and the `_n` imply opposite relief. One of them was authored inverted. For example, `previews/m12_dlc_stair_01_n.png` has light bricks and dark mortar in the real `_h`. 13 pairs show this strongly (r < −0.3), and the census places them as follows.

**In census `d_pairs`, used on non-Lerp height programs.** Lighting and POM disagree on these:

| Texture | Consumers |
|---|---|
| `m10_01_wall_21` | 11 × `…BmpHeight` |
| `m12_dlc_wall_indoor` | 3 × `…BmpHeight` |
| `m16_section` | 3 × `…BmpHeight` |
| `m17_00_ground_10` | 1 × `…BmpHeight` |
| `m12_00_wall_07` | 1 × `…HeightLit` |
| `m13_n_floor_13` | 1 × `…HeightLit` |
| `m13_n_floor_12` | 1 × `…MulHeightLit` |

**Used only on `…MulHeight` materials, not in `d_pairs`.** The height may follow the other layer, so these are less certain:

- `m12_dlc_b_wll_03`
- `m19_b_floor_04` (10 materials)

**Not used with this normal:**

- `m12_dlc_stair_01`
- `m14_n_wall_14_lav`
- `m15_mausoleum_floor_03`
- `m16_section_w`

## Validation against real `_h` (bucket D)

- **Pairs:** 141 cached. Three are dropped because their real `_h` is single-mip: the two RGB32 `m10_base_floor_ground_02*` files and the BC1 `m11_rubble`. That leaves 138.
- **Matching:** every pair is name-matched (`<base>_n` + `<base>_h`), so the census `name_match: false` pairs are excluded by construction.
- **Resampling:** each pair is box-resampled to at most 512 px, at the smaller of the two sizes.
- **Metric:** Pearson r per texture, depth vs depth, after a BC1 encode and decode of the generated map (`heights/val/final.json`).

### Integration grid (`heights/val/sweep.json`, mean r over all 138)

| hp \ tilt | 0 | 0.25 | 0.5 |
|---|---|---|---|
| off | 0.351 | 0.376 | 0.384 |
| 1.0 | 0.355 | 0.378 | 0.384 |
| 0.5 | 0.360 | 0.379 | 0.382 |
| **0.25** | 0.375 | **0.386** | 0.383 |
| 0.125 | 0.382 | 0.380 | 0.367 |
| 0.0625 | 0.343 | 0.331 | 0.313 |

- **hp** is the high-pass cutoff wavelength as a fraction of texture size.
- **tilt** multiplies the spectrum by f^tilt, which tames the 1/f low-frequency bowls of plain FC.
- The plateau is broad, so the defaults are **hp 0.25 and tilt 0.25**.
- **Low-pass** (on the pairs that are not inverted) does not raise r:

  | lp sigma | 0 | 0.5 | 1 | 2 | 4 |
  |---|---|---|---|---|---|
  | r | 0.491 | 0.492 | 0.490 | 0.475 | 0.433 |

  The default is lp 0. Generated gradient RMS is 1.23× the real one at matched contrast, so `--lp 0.5–1` is the knob if POM shimmers.
- **Tiling:**
  - Tiling textures score r 0.39 (130 pairs) and non-tiling ones 0.27 (8 pairs).
  - Mirror-extend integration on those 8 scores 0.278 against 0.271 for periodic, which is no gain. Periodic is always used.
  - 50 of the 636 outputs are non-tiling (`tiles: false`).

### Final defaults, end to end (`heights/val/final.json`)

| Set | n | Mean r | Median r | r > 0 | r > 0.5 | r < −0.3 |
|---|---|---|---|---|---|---|
| All | 138 | 0.385 | 0.449 | 117 | 58 | 13 |
| Used by FLVERs (census `d_pairs`) | 108 | 0.418 | 0.447 | 95 | 44 | 7 |
| Not inverted | 125 | 0.491 | | | | |
| BC1 | 1 | 0.483 | | | | |

Mean r for the non-inverted pairs, by flatness band:

| Flat band | 0.3–0.5 | 0.5–0.75 | 0.75–1 | 1–1.5 | 1.5–2.5 | > 2.5 |
|---|---|---|---|---|---|---|
| Mean r | 0.52 | 0.38 | 0.58 | 0.39 | 0.52 | 0.54 |

So r does not collapse for low-relief normals.

**Why r is only moderate.** The real `_h` are hand-authored. They are smoother and more "pillowy" inside each stone, with near-binary mortar (see `previews/m10_floor_cobble_n.png`). The generated maps have the same layout and relief direction, with stone tops dark (depth 0) and joints white, plus more micro-detail.

### Contrast and anchor

- **Real contrast does not track the normal's relief overall.** The correlation of log range is 0.12, so the artists normalised each map.
- **Two contrast models were compared** by median log error against the real p1–p99 range:

  | Model | Median log error |
  |---|---|
  | Per-texture stretch to a fixed range | **0.33** |
  | One global gain × relief/size | 0.65 |

- **So depth is a stretch:** the `top_pct` = 99 height goes to depth 0, and the `deep_pct` = 1 height goes to **`deep_value` 0.62**, the median real p1–p99 range. Values are clamped to 0..1.
- **Low-relief normals do get lower real contrast:**

  | Flat | Real range (median) | Generated range, `flat_full` 0.6 |
  |---|---|---|
  | < 0.5 | 0.40 | **0.37** |
  | 0.5–0.75 | 0.60 | **0.61** |
  | ≥ 0.75 | 0.65 | 0.61 |

  Contrast is therefore attenuated by `flat / flat_full` with **`flat_full` = 0.6**. That affects 194 of 636 outputs (`atten` in the manifest).
- **Anchor:**
  - Real medians are p1 0.18, p50 0.49, p99 0.91 and mean 0.50.
  - The real offset is **deliberately not copied**: the contract wants tops at about 0 so surfaces don't slide.
  - Generated medians are p1 **0.00**, p50 0.29, p99 0.61 and mean 0.30. So a typical brick face sits about 0.29 down.
  - **The slide knob for the pilot is `--top-pct`**: raise it toward 99.9 for flatter tops, or lower it to pull more of the face to 0. Next to it are **`--strength`** for overall relief and `--deep-value`.

### Flatness

The score is (p99 − p1 of integrated height) / (0.02 × size).

| | Lowest | 1st pct | 5th pct | 10th pct | 25th pct | 50th pct |
|---|---|---|---|---|---|---|
| Real pairs | 0.09 (`m15_wall_white_01`) | | 0.36 | 0.50 | 0.74 | 1.27 |
| Worklist | | 0.004 | 0.18 | 0.27 | 0.50 | 1.47 |

Worklist counts by band: 73 below 0.3, 89 at 0.3–0.5, 63 at 0.5–0.75, 27 at 0.75–1, 70 at 1–1.5, 123 at 1.5–2.5 and 191 above 2.5.

**Skip below 0.15 marks 23 of 636:**

- sky, `no_normal`, AO and black placeholders at 0.0
- flat ground and gold at about 0.01
- art, statue, grass and box textures at 0.09–0.15

## Copies of one normal that differ (md5 conflicts)

43 worklist normals have copies with different bytes in different archives. Depth was generated at 256 px from each copy and correlated with the chosen source copy (`heights/val/md5_conflicts.json`).

- **25 of the 43 differ in content (r < 0.9), not just in resolution.** Examples:
  - `m15_floor_ground_02`: the m18 copy is **inverted** (r −0.91).
  - `m15_wall_stone_04`, `m10_section_01`, `m10_00_barrel_01`: unrelated content (r ≈ 0).
- **One `_h` cannot serve every copy.** The batch therefore writes a depth map for every distinct copy to `heights/variants/<archive>/<name>_h.dds`. That is 45 files.
- **Manifest layout:** each record's `variants{archive: {file, src_md5, out_md5, size, mips, flat, skip, corr_to_primary}}`. A copy with identical bytes is listed as `{same_as}`.
- **Packer:** put next to each normal copy the `_h` made from that copy. The primary `file` is for the archive in `src_archive`.
- **Choosing the primary source:** the copy in the archive that the most consumer blocks load.

## Batch result (census md5 `8a2362e3…`, 2026-11-23)

- **Worklist:** `action == generate` with at least one consumer that is `ok` and in bucket A/B/C. That is 639 census keys, which merge to **636 `_h`**, **23 `skip`**, plus 45 variant files.
- **Size and time:** 232 MB in total, about 11 CPU-minutes on 8 jobs.
- **Source md5:** equals the census `normal_copies[].md5` (md5 of the DDS bytes).
- **Manifest fields per texture:**
  - Names: `normal`, `h` (original TPF case, `_n` → `_h`), `file`, `merged_from`.
  - Source: `src_archive`, `src_md5`, `src_fmt`, `census_copy_md5`, `copies`, `normal_md5_conflict`.
  - Output: `out_md5`, `out_size`, `out_fmt`, `mips`, `width`, `height`, `tpf_format`, `tpf_flags`.
  - Depth stats: `dmin`, `dmax`, `dmean`, `dp50`.
  - Flatness and tiling: `flat`, `rms_slope`, `atten`, `tiles`.
  - Sign and status: `sign`, `sign_verified`, `skip`, `reason`, `variants`, `params_key`.
- **Previews** are in `work/mapheight/previews/`:
  - pilot candidates: `m10_01_cs_wall_01`, `m10_01_cs_floor_01`, `m10_wall_building_20`, `m10_01_floor_depression`
  - pairs: `m10_floor_cobble`, `m15_floor_stone_05`, `m16_wall_01_w`, `m14_B_wall_01`, `m10_base_wall_stone`
  - inverted case: `m12_dlc_stair_01`

## Defaults (`gen.DEFAULTS`, VERSION 2)

| Group | Settings |
|---|---|
| Sign and slope clamp | `sx = sy = 1`, `zmin = 0.25` |
| Integration | `hp = 0.25`, `tilt = 0.25`, `lp = 0` |
| Depth anchor and contrast | `top_pct = 99`, `deep_pct = 1`, `deep_value = 0.62`, `gamma = 1`, `strength = 1` |
| Flatness | `flat_skip = 0.15`, `flat_full = 0.6` |

## Open points / for the lead

1. **Shipped `_h` files that disagree with their normal.** 7 are on height programs (listed above). They should be checked in game; either the relief or the lighting is inside-out on those surfaces. This is outside this lane's scope.
2. **Census data quirk.** Some materials point `g_Bumpmap` at the albedo (`m10_01_distant_01`, `m13_N_wall_05`, `m14_B_wall_16`). They are merged here, and the census lane may want to flag them.
3. **Pilot choice.**
   - The census proposes `m10_wall_building_20_n` as the pilot wall. It is a weak plaster normal (flat 0.56; atten 0.93 now), and its depth is mostly low-frequency blotches (`previews/m10_wall_building_20_n.png`).
   - The brick wall `m10_01_cs_wall_01_n` (flat 1.82, already the patcher's dummy pilot) shows the relief direction clearly.
   - The census pilot floor `m10_01_floor_depression_n` (256², flat 0.38) is fine.
4. **Packer: per-archive variants** for the 25 content-differing md5 conflicts (see above).
5. **Size choice.** Output is the `_n` size. Shipped pairs are often 2x, but upsampling a height derived from the normal adds no information.
6. **Scan scope.** `scan_formats.py` globs `mXX_NNNN.tpfbhd` and so misses `m12dlc_*.tpfbhd`. That only limits the validation pair set. Batch sources come from the census archive list, which includes them.
