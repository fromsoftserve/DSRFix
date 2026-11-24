# Metal roughness remap: prototype

This patch makes metal armor reflections sharper by lowering roughness only where the material is metal. It edits the compiled DX11 pixel shaders inside `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`. There's no shader source and no recompile. The 2.5× spec multiplier idea is deliberately left out.

## What it does

The remap is inserted into every FLVER pixel shader that has both a spec map and the probe-cubemap path. That's **924 of 1989** programs: all `Phn`/`Gst`/`Sfx` `DifSpc…HemEnv*` variants, including `Alp`/`Lerp`/`Parallax`/`PntS*`.

```
tmp   = lerp(1, k, metal)      // mad rT.x, metal, k-1, 1   (rT = a fresh temp register)
rough = rough * tmp            // mul rough, rough, rT.x
```

The line goes in right after the shader computes `lerp(DifMapMulCol, SpcMapMulCol, metal)`. At that point metal and the final (override-applied) roughness are both live. The patcher checks that nothing rewrites roughness between there and the cubemap mip select. Shaders that fail the check are skipped and listed in `build/patch_report.json`.

Everything downstream uses the new roughness:
- the probe mip (`(mips-1) + 1.2*log2(r) - 2`)
- the DFG/split-sum lookup
- GGX for point lights (highlights from your lantern and other lights get tighter as well)

`_Spec` (workflow-1) materials take the other branch and are unchanged. Non-metal pixels are unchanged. 204 of the patched programs are no-spec-map (`Dif___`) variants. Their metal comes only from the debug override (normally 0), so there the patch is a no-op.

**Sharper is not brighter.** Metal F0 still comes from the dark albedo (≈0.01–0.05 linear), so expect tighter, more defined reflections and highlights, not a big jump in overall reflection brightness.

| k | rough 0.85 → | rough 0.6 → | probe mip at metal=1 (256², 8 mips) |
|---|---|---|---|
| 1.0 (vanilla) | 0.85 | 0.60 | 4.7 / 4.1 |
| 0.5 | 0.43 | 0.30 | 3.5 / 2.9 |
| **0.35 (default build)** | 0.30 | 0.21 | 2.9 / 2.3 |
| 0.2 | 0.17 | 0.12 | 1.9 / 1.3 |

Scope: the FLVER shaders are shared by armor, characters **and map geometry**, so metal map pieces get sharper too. Nothing in the shader tells armor apart from the world.

## Optional: metal reflectance lift (`--f0-lift`)

`--f0-lift f` (default 0, off) raises metal F0 toward white:

```
t  = f * metal
F0 = F0 * (1 - t) + t        // inserted after the F0 lerp, before the spec-map AO multiply
```

It is metal-scoped and leaves diffuse alone. AO and the saturate still apply afterwards, so crevices stay dark. Albedo variation is compressed but kept, unlike a hard `max`. It's applied in 696 programs: every `Phn`/`Gst` spec-map variant (600) plus 96 `Dif___` ones (no-op there). The 24 `Sfx_DifSpc*` effect shaders don't match and are left without it.

Measured on the Knight Set (model 9550, `P_Metal[DSB]`, `SpecularMapColorPower` 1.0): metal F0 ≈ 0.08–0.14 linear on body/helm/arms, ≈ 0.04–0.06 on legs. Real steel is ≈ 0.56.

| f | Knight F0 0.09 → | F0 0.04 → |
|---|---|---|
| 0.25 | 0.32 | 0.28 |
| 0.5 | 0.55 | 0.52 |

**In-game result (2026-11-18): rejected at 0.5.** Outdoors, the Knight Set plates turned flat, chalky sky-blue and stood out from everything else. The current install doesn't use the lift.

At these values this is effectively a 3–6× F0 gain, the same order as `SpecularMapColorPower` 2.5. The differences are that it's colour-neutral, metal-only, doesn't touch diffuse, and stacks with the roughness remap. Lift-off builds are byte-identical to the plain `--k` build (regression-checked).

## Optional: per-material gate (`--spc-gate` + `patch_mtd.py`)

Without the gate, both edits scale with the spec map's metal channel. On real armor that channel is noisy: the Knight Set's belt and straps read 0.7–0.8 metal, so leather got sharper and shinier too. The shader can only see an MTD through `gFC_DifMapMulCol` / `gFC_SpcMapMulCol`, and vanilla `P_Metal` and `P_DullLeather` send identical values. So:

1. `patch_mtd.py` sets `g_SpecularMapColorPower` per class in `mtd\Mtd.mtdbnd.dcx`. It touches 26 parts MTDs, including the `_Alp/_Edge/_Spec` and `P_Damage_*` variants. Only those float values change (verified byte-for-byte).

   | class | vanilla | patched |
   |---|---|---|
   | `P_Metal*` | 1.0 | 1.0 |
   | `P_Leather*` | 1.0 | 0.5 |
   | `P_DullLeather*` | 1.0 / 1.2 | 0.25 |
   | `P_RoughCloth*` | 0.1 | 0.025 |

   Metal stays at 1.0, so shaders that read the value raw (e.g. the 48 `_Non` no-env variants) can't blow out. In vanilla shader code the lower values also reduce leather's dielectric spec (`0.2·B·lum(SpcMul)`) and the metal tint (`lerp(Dif, Spc, metal)`). Leather pixels that the spec map tags as metal therefore also get darker diffuse.
2. `--spc-gate` makes both edits use `metal · sat((lum(SpcMapMulCol) − 0.75)·4)` instead of `metal`. That's 1 for spec power ≥ 1 (metal, `P_Wet`, untouched map MTDs at 1.0) and 0 for ≤ 0.75 (leather, cloth, skin `Ps_Body` 0.7). In 588 shaders the gate reads `cb0[10]`, checked by name in the reflection data. The other 336 use generic `DL_FREG_nnn` names, and there the gate reads `cb0[101]`, identified by the Dif→Spc lerp it feeds.
3. This assumes the engine sends `SpecularMapColor × SpecularMapColorPower` as `gFC_SpcMapMulCol`. That isn't traced in the exe. If leather still gets the effect in game, this assumption is the first suspect.

```
py -3 patch_mtd.py
py -3 patch_shaders.py --k 0.5 --spc-gate                 # current install (no F0 lift)
powershell -ExecutionPolicy Bypass -File install.ps1     # installs both; uninstall.ps1 restores both
```

## PTDE specular masks (`ptde_spec.py` + `--ptde-mask` + `patch_mtd.py --ptde-tag`)

PTDE's grayscale `_s` maps decided *where* metal shone: bright rims, ridges and rivets, dark plate faces. DSR's packed maps make a plate reflect evenly. This restores PTDE's pattern:

1. `ptde_spec.py match` reads every parts FLVER's materials. It finds the 464 spec maps used by workflow-0 `P_Metal` materials (none of them is also used by a `_Spec` MTD) and pulls the same-named PTDE spec and diffuse maps from `dvdbnd*.bdt`. It scores UV alignment by diffuse correlation against a shifted control.
   - 448 maps match. The rule is corr ≥ 0.55 with margin ≥ 0.15, or corr ≥ 0.35 with margin ≥ 0.25; DSR repainted some diffuse maps without moving UVs.
   - 16 get a neutral mask: sets 9300/9480/2550 and `BD_M_9440_1_L_s`.
2. `ptde_spec.py encode` writes PTDE gray into blue on metal texels (G ≥ 0.5). Non-metal texels keep vanilla blue, so dielectric F0 on leather is unchanged.
   - Red, green and alpha are copied as-is. Encoding is BC7 UNORM via NVIDIA Texture Tools, with mips matching vanilla and no gamma on mips.
   - Every mip is decoded and checked: alpha exact, mean RGB error ≤ 1/255.
3. `ptde_spec.py pack` swaps those textures (TPF format 38) into 679 parts archives (`_M` twins and weapons included). It verifies that nothing else changed and snapshots vanilla to `original/parts` with `parts_manifest.json`.
4. `patch_mtd.py --ptde-tag` sets DiffuseMapColorPower 0.5 → 0.51 on `P_Metal[DSB]`, `_Alp` and `_Edge`. Vanilla blue varies 0–255 across parts, so the shader can't tell converted textures from blue alone. The tag marks the materials instead, and map/character metal (`M_*`, `C_*`) is untouched.
5. `patch_shaders.py --ptde-mask GAIN` copies spec.b just before the shader's own `b × 0.2` read. After the F0 lerp it then does `F0 = sat(F0 · lerp(1, b·GAIN, metal·gate·tag))`, where tag = 1 iff |lum(DifMapMulCol) − 0.51| < 0.001. It's applied in 696 shaders (all `Phn`/`Gst` spec variants; not the 24 `Sfx`). Neutral mask = 1/3, so unmatched textures are unchanged at GAIN 3.

6. `--ptde-exp 2` (tried 2026-11-18, **rejected in game**; the user preferred linear GAIN 3) uses a contrast curve instead: factor = GAIN·b², which darkens flat faces much more than it dims edges. Neutral is set by `MASK_GAIN`/`MASK_EXP` in `ptde_spec.py` (b = GAIN^(−1/EXP), i.e. 0.408 at 6/2). After changing those, run `encode --neutral`, `pack`, `adopt`, then install. `adopt` records the game's earlier-build archives as `prior` in the manifest, after checking that only our textures differ from vanilla.

   Knight Set body at GAIN 6, EXP 2: p50 b = 0.16 → 0.15× (it was 0.47× at linear 3), p90 b = 0.50 → 1.5× (unchanged), helm p50 0.44×, greaves ≈ 0.01–0.1×.

Linear (EXP 1) prediction, for reference. Predicted factor on Knight Set metal at GAIN 3: body median ≈ 0.5 (faces darker), top 10% ≈ 1.5 (edges brighter), helm median 0.8, greaves 0.14 (PTDE's legs were dark too).

```
py -3 ptde_spec.py match; py -3 ptde_spec.py encode; py -3 ptde_spec.py pack
py -3 patch_mtd.py --ptde-tag
py -3 patch_shaders.py --k 0.7 --spc-gate --ptde-mask 3     # current install (linear)
powershell -ExecutionPolicy Bypass -File install.ps1         # shaders + MTDs + 679 parts archives
```

Changing GAIN or EXP needs the shader rebuild, plus the neutral re-encode (step 6) so unmatched textures stay at 1×.

`--mip-bias X` optionally changes the `-2` in the mip formula for patched shaders. It is global, not metal-only. Negative values are sharper.

## Use

```
py -3 patch_shaders.py --k 0.35          # builds build\FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx
py -3 patch_shaders.py --k 0.5 --f0-lift 0.5   # roughness remap + metal reflectance lift
py -3 validate.py                         # CreatePixelShader on every program (real D3D11 device)
powershell -ExecutionPolicy Bypass -File install.ps1
powershell -ExecutionPolicy Bypass -File uninstall.ps1
```

`patch_shaders.py` always builds from `original\` (a hash-checked vanilla snapshot taken on first run), so rebuilding after install never double-patches.

## Verified / not verified

- Verified:
  - The DXBC checksum implementation reproduces all 1989 vanilla checksums.
  - All 924 patched programs pass `ID3D11Device::CreatePixelShader` on the hardware device, and a deliberately corrupted copy is rejected.
  - For all 924, the disassembly diff against vanilla is exactly the inserted lines: 2 for the roughness remap, plus 3 where the F0 lift applies, each placed directly after the F0 lerp.
  - Rebuilding the archive with no changes is byte-identical, and non-`.fpo` entries are untouched.
- Point lights use the same roughness, so GGX highlights get much tighter. Watch for shimmer or sparkle on bumpy metal and for stronger bloom.
- If nothing changes visibly in game, the first suspect is which shader variant armor actually renders with. The `g_LightingType` → `HemEnv` mapping wasn't traced. `dsr_dbgvars.py set ForceRoughness 0.1` is a quick check that the probe path responds at all.
- **Not verified: in game.** Nobody has launched the game with the patch yet, so how it looks and whether DSR loads the rebuilt DCX are untested. (It already reads loose `shader/*.dcx` files, and the header is copied from vanilla with only the size fields updated.)

## `dsr_dbgvars.py`: live debug variables

The retail exe still holds the `m_dbg*` table behind the stripped renderer debug menu, and the render code still reads it. This tool reads and writes those values in the running game. Defaults were confirmed against the exe image. Play offline.

```
py -3 dsr_dbgvars.py list
py -3 dsr_dbgvars.py set GIEnvLightMode 0
py -3 dsr_dbgvars.py set ForceRoughness 0.15
py -3 dsr_dbgvars.py reset
```

`ForceRoughness` should preview a uniform roughness on everything without installing the patch, which is a quick way to choose `k`. Its "−1 = off" encoding is inferred, because the CPU setter is encrypted at rest. Before writing anything, the tool checks every address against the exe's own `m_dbg` name table and refuses on mismatch. Its read/write paths haven't been run against a live game yet.

## Dynamic lighting: lightmap bypass + GGX sun lobe (`lighting_patch.py`, 2026-11-18)

Built on top of the k 0.7 + gate + PTDE-mask-3 build. With both flags off, the output is byte-identical to `c7026023…`.

```
py -3 patch_shaders.py --k 0.7 --spc-gate --ptde-mask 3 --no-lightmap --sun-spec 1   # installed, a4e2585d…
```

- `--no-lightmap`: `Lit` HemEnv programs behave like their non-Lit twin. This does the same thing as stripping `[L]` from MTDs, without editing any MTD or FLVER.
  - The lightmap sample (t6) becomes 1, and the LightMap multiplier (cb `.y`) is removed.
  - In clustered `PntS` programs, the per-light lerp(lightmap.a × sun shadow) is forced to 1, so point lights are no longer masked by the sun shadow map.
  - Inputs and bindings are unchanged, so programs still link with the Lit VS.
  - 492 programs total, 246 of them `Phn`. 12 `DifSpc______Lit…Alp` programs keep the lightmap (no multiplier match).
- `--sun-spec I [--sun-color r,g,b] [--sun-sign -1]`: adds a specular-only GGX lobe for the shadow-casting light. It uses QLOC's point-light BRDF: GGX D, Schlick-Smith with k = α/2, SG Fresnel, F90 = sat(50·lum F0).
  - The lobe is computed after the probe DFG term, using the shader's own F0, roughness (already remapped by `--k`) and normal, with V = normalize(TEXCOORD3).
  - It's masked by 1 − shadowAmount·shadowFade and added to the linear colour before gamma encode.
  - It only applies to programs with a shadow term: 368 total, 206 `Phn`. Skipped: shadowless `____` variants (by design), Parallax/Subsurf (two different normals), some `Alp` (F0 reused before the shadow term), and the magenta stubs.
- Checks: every program passes `CreatePixelShader` on a hardware device. `semcheck` diffs each program against the baseline: the only removals are the lightmap sample, the multiplier and the factor lerp, and each lobe is 46 instructions that read `ShadowLightDir`.
- Switching: `build/variants/` has `k07_gate_ptde3` (previous build), `…_nolightmap` and `…_nolightmap_sun1`. Copy one over `shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`.
- Not verified in game: the sign of L, the right intensity, and whether the shadow light matches the visible sun. The sun is white, not `gFC_LsSunColor`.

## RC4 base (Dark Souls Re-Remastered RC4)

- `..\rc4_install.py` copied RC4 into the game, except `mtd/` and the 679 parts archives this mod owns. That was 1617 files replaced and 1501 added.
  - Pre-RC4 copies are in `..\rc4_backup\`, and new files are listed in `_new_files.json`. `py -3 ..\rc4_install.py --uninstall` reverts it.
- `merge_rc4_parts.py --install` rebuilt 453 of those archives on RC4 (RC4 meshes, normal and diffuse maps, plus our `_s` maps). The other 226 are vanilla in RC4.
  - The manifest's `built` field is now the merged hash; the vanilla-based build is in `prior` and `build/parts_vanillabase/`. `original/parts_manifest.pre_rc4.json` is the old manifest.
- RC4's `Mtd.mtdbnd.dcx` was skipped, as requested. It changes values in 292 of the same 580 MTDs (spec/diffuse power, `g_ShadowPowMul`, `g_LightingType` on 97, and others) and adds no new MTDs.
- RC4's `param/` (11 DrawParams + GameParam) was later reverted to vanilla from `rc4_backup/param`, and its 24 `param/parambackups` files were removed. `rc4_install.py` now skips `param/` too.
- **RC4 ShadowBank ported back (`..\port_rc4_shadowbank.py --install`).** Every `*_ShadowBank.param` in the 11 DrawParams is RC4's (longer `endDist`/`fadeBeginDist`/`shadowVolumeDepth`, bias, sun angles, plus row 64 in m10). All other DrawParam tables are vanilla, verified byte-for-byte. `--uninstall` puts the vanilla DrawParams back.
  - Left as is on purpose: RC4's MSBs point some parts at Light/Fog/LightScattering rows that only exist in RC4 (64–69 in m10, m12, m13, m14, m16, m18). With vanilla banks those references are missing, so those parts fall back to whatever the game uses for a missing row.
- **RC4 armor FLVERs reverted (`revert_rc4_armor_flvers.py --install --list build/rc4_flver_changed.json`).** RC4 edited the FLVERs in 41 armor archives (AM/BD/HD/LG, including the Knight Set 9550) so they use the PTDE-style material. That path reads our packed `_s` as a spec colour, which showed up as green armor.
  - Those archives now hold the vanilla DSR FLVERs, RC4's albedo and normal maps, and `_s` maps that are ours (29 owned archives) or vanilla (12 others).
  - The log is in `build/rc4_armor_flver_revert.json`.
  - The 3 RC4 weapon archives with edited FLVERs (`WP_A_0231/0603/0657`) were reverted the same way (`--prefixes WP_`).
