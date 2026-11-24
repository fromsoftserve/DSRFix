# Baked material AO for map textures: findings and plan

Investigation only (2026-11-22). Nothing has been baked or installed.
Sources: all 6,888 textures in `map/m*/m*_*.tpfbhd/.tpfbdt`, the material lists of 3,146 map FLVERs, and the vanilla FLVER PS bundle.

## 1. The normal maps have no free channel

| Normal maps (`_n`) | Count |
|---|---|
| BC5 (DXGI 83, `ATI2`, `BC5U`) | 1,867 |
| DXT1 (old tests or oddballs) | ~7 |

BC5 stores **only R and G**; B decodes to 0 and there is no alpha. The shader reads `t2.xy` and rebuilds z. Putting AO into the normal map would therefore mean re-encoding every normal map as BC7 (RGB, same size). That has two costs:
- It's a quality loss on the normals: BC7 correlates channels, while BC5 compresses each one independently.
- The bump-mapped shaders would need patching to read `.z`.

## 2. The shaders already read material AO from the spec map's alpha

Map materials bind `g_Specular` almost everywhere, including plain `M[DB]`, `M[DBH]`, `[L]`, `[M]/[ML]` and `_Edge`. The map spec maps are DSR's packed workflow-0 maps:

| Channel | Meaning | Mean value in map spec maps |
|---|---|---|
| R | roughness | ~0.7–0.95 |
| G | metal | ~0 |
| B | reflectance | ~0.05 |
| A | **AO** | — |

- 682 are **DXT1** (alpha always 1, so the AO slot is unused).
- 15 are BC7, and some of those already carry AO in alpha. For example, `m10_01_church_00_s` has mean alpha 0.82. FromSoft/QLOC use this convention themselves.

**Shader side.** The workflow-0 branch multiplies three things by spec.a:
- the albedo (`r10 = albedo · a · (1 − metal)`),
- F0 (`sat(F0 · a)`),
- the total probe/IBL result.

Every HemEnv variant reads and uses spec alpha, except half of the `Alp` and `PntSS/SSSS` programs:

| Variants | Reads spec alpha |
|---|---|
| base, `Lerp`, `Parallax`, `LerpParallax`, `PntS`, `LerpPntS`, `Subsurf`, `LerpSubsurf` | **all** |
| `Alp`, `LerpAlp`, `PntSS`, `PntSSSS`, `LerpPntSS`, `LerpPntSSSS` | half of each (12 programs per variant don't fetch it) |

**So AO can go into spec-map alpha with no shader change for walls and floors.**

**Caveat:** because spec.a also scales the albedo, it darkens direct light too (point lights, the sun lobe), not just ambient. That's another reason to stay conservative. A later optional shader patch could restrict AO to the ambient and IBL terms.

## 3. Encoding (spec maps DXT1 → BC3)

- BC3's colour block is the DXT1 block, so the RGB can be **copied bit-exact** and a BC4-style alpha block holding the AO added.
- **Size:** those textures double (0.5 → 1 byte/px). Spec maps are the smaller maps in each set, so the total cost is modest.
- **Gotcha:** BC3 always decodes the colour block in 4-colour mode. Any DXT1 block in 3-colour/punch-through mode (c0 ≤ c1) must be re-encoded, not copied. One map spec map has punch-through alpha.
- **Container:** the TPF format byte and the DDS header change. Copy the byte from an existing DXT5 texture in the game.
- The BC7 spec maps that already carry AO are left alone, or multiplied conservatively.

## 4. Bake

| Source | Used for |
|---|---|
| The real height map | `M[DBH]` (`g_Height`: DXT1 grayscale, R = G = B, 94 textures, the same depth the POM marches) |
| Height integrated from the BC5 normal (FFT Frankot–Chellappa; assumes tiling, which is true of most walls and floors) | Everything else |

- **Pairing:** a spec map is paired with its normal map or height map through the FLVER material lists (the same material's `g_Bumpmap` / `g_Height` / `g_Specular`). For [M] materials the same is done for `_2`.
- **AO:** horizon-based on the heightfield (Substance-style), with N directions and radius R in texels, plus an optional cavity term from the normal.
- **Knobs:** height scale, radius, strength, gamma, and a floor such as AO ≥ 0.75 to keep it conservative.
- **Scope:** walls and floors only: `M[DB]`, `M[DBH]`, `[L]`, `[M]/[ML]`, `_Edge`, `A12_Ground/Wall`, `M_4Stone`, `M_1Wood`, `M_7Metal`. Excluded: Foliage, Ivy, Tree, Glass and `_Alp`.
- **Risks:**
  - Atlas/prop textures don't tile, so integration across UV islands is unreliable. Keep the radius small and maybe skip non-tiling textures (detect them with an edge-wrap test).
  - A spec map shared with different normal maps: use the most common pairing.

## 5. Iteration loop

1. Bake one area (Undead Burg, m10) and write a contact sheet: diffuse, AO, and diffuse × AO.
2. Install that area with a backup; check in game.
3. Tune the knobs, then do the whole game.
4. Before writing anything, check the existing `m10_0001.tpfbdt.bak` / `.tpfbhd.bak` files (written by someone else).
