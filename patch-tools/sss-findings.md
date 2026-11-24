# Subsurface scattering in DSR: what exists, and what it would take

Investigation, 2026-11-23. Nothing was built or installed.

## TL;DR

- DSR has **two dormant SSS pieces**:
  1. a per-material **transmittance** term in 96 forward pixel shaders (`FRPG_Phn_*HemEnv[Lerp]Subsurf.fpo`);
  2. a **screen-space separable SSS blur** (`FRPG_Filter_DX11`: `FRPG_Fil_SubsurfX/Y.fpo`, exe class `ImageProcessSubsurfaceScattering`).
- Both are Jimenez's SSSS (2012/2015) code. The transmittance profile matches `SSSSTransmittance` coefficient for coefficient. The blur is the 11-tap separable kernel.
- **The vanilla `_t` maps switch the transmittance off.** The player body, face, FaceGen and Andre maps have G ≈ 1. G is thickness, so `exp(-s²)` underflows to 0. Only c5280 (human skin part) and c2260 actually transmit.
- Even when it is active, the term is **ambient only**. It is `albedo × EnvDif cube(-N) × profile(thickness)`, added to the ambient diffuse. There's no sun or point-light transmission and no diffusion of direct light. Retagging materials and painting maps alone **won't give a skin look**.
- **Recommendation: hybrid.** Use the MTD/FLVER route as the *mask*: the shader has no other way to tell skin from leather or stone. Put the quality work in a shader patch to the 96 Subsurf programs.

## 1. The forward Subsurf programs

96 programs, all `Phn` (no `Gst`/`Sfx`): `FRPG_Phn_{DifSpc,Dif___}{Bmp,___}{Mul,___}{Lit,___}{Csd,Sdw,___}_HemEnv{,Lerp}Subsurf.fpo`.

Compared with the plain `HemEnv` twin, the Subsurf variant adds:

| Resource | Binding | Source |
|---|---|---|
| subsurf map | `t10` / `s10` (`gSMP_10`) | FLVER texture slot `g_Subsurf` (MTD `g_Subsurf5`, sampler 10), sampled with the **diffuse UV** (`v8.xy`) |
| params | `cb0[80]` = `gFC_SubsurfaceParam` | (inferred) `.x` = `g_SubsurfaceStrength`, `.y` = `g_SubsurfaceTranslucency` |
| env cube | `t11` (`gSMP_11_CUBE`) | the env-diffuse cube, scaled by `gFC_EnvDifMapMulCol` (`cb0[3]`) × `gFC_LightProbeParam.x` (`cb0[79].x`) |

Math, as the instructions stand (DXBC `exp` is base 2, and the constants are pre-scaled by 1/ln2):

```
R, G   = tex(t10).rg
w      = R * Strength                          // "SSS width"
g      = G * sqrt(1 - Translucency)
active = g < 1 && w > 0
s      = 8.25 / (0.012 * w) * g²               // = 687.5 (1-T) G² / w
T(s)   = Jimenez SSSSTransmittance profile(s)  // 6 gaussians, exp(-s²/v), v = .0064 .0484 .187 .567 1.99 7.41
ambSSS = EnvDifCube(-N) * EnvDifMul * ProbeParam.x * diffuseAlbedo * T(s)
diffuseAmbient += ambSSS
```

**Channel meanings:** R = width/strength (0 disables it; larger is softer and further), G = **thickness** (0 = paper-thin, transmits fully).

With the vanilla params (Strength 1.0, Translucency 0.83, and 0.85 for `C_Wet`) at R = 1:

| G | s | T (rgb) |
|---|---|---|
| 0.00 | 0 | 1, 1, 1 |
| 0.02 | 0.05 | .93 .85 .80 |
| 0.05 | 0.29 | .61 .19 .07 |
| 0.08 | 0.75 | .39 .02 .00 |
| 0.10 | 1.17 | .26 .00 .00 |
| 0.15 | 2.63 | .04 0 0 |
| ≥ 0.3 | ≥ 10 | 0 |

The useful range is **G ≈ 0 to 0.15**. Everything above about 0.2 is off.

**Only the 48 `DifSpc*` Subsurf programs contain the block.** The 48 `Dif___*` (no spec map) Subsurf variants compile it out, even in vanilla. A material needs a `g_Specular` map for SSS to run. All the skin materials found have one.

Point lights (clustered loop) and the probe spec don't touch the subsurf term. `o1.w` is written as a constant 0 in both the Subsurf and plain programs.

## 2. Who uses it (live game folder, which includes the user's edits)

15 Subsurf MTDs: `C_DullLeather[DSBT]`, `C_Leather[DSBT]_Edge`, `C_RoughCloth[DSBT]_Edge`, `C_Wet[DSBT](_Edge)`, `M_2Foliage[DSBT]*` ×4, `M_3Ivy[DSBT]*` ×4, `Ps_Body[DSBT]`, `Ps_FaceGen[DST][M]`. All of them use Strength 1.0 and Translucency 0.83 (0.85 for `C_Wet`).

FLVER materials that bind one, and how much their `_t` map actually transmits:

| Model | Material → MTD | `_t` map | Texels with T > 0.05 |
|---|---|---|---|
| Player/NPC body `BD/AM/LG_{M,F}_0000` | `Ps_Body[DSBT]` | `BD_M_body_t` / `BD_F_body_t` (R = 1, G = 1) | 0% / 0.4% |
| Player face `FC_{M,F}_{0000,9000}` | `Ps_Body[DSBT]` | `FC_*_face_t` (G min 0.33) | 0% |
| FaceGen head `FG_A_0000` (all human NPCs) | `Ps_FaceGen[DST][M]` | `FG_face_gen_t` (G min 0.37) | 0% |
| **c2640 (Andre: Parish, NPC entity 6190)** | `C_DullLeather[DSBT]` | `c2640_t` (R mean .45, **G = 1.0 everywhere**) | **0%** |
| c5280 "human skin" part (Quelaag-like model, file dated 2026-01-16) | `C_DullLeather[DSBT]` | `c5280_human_body_t` 2048² (G mean .25) | **75%** |
| c2260 | `C_Wet[DSBT](_Edge)` | `c2260_t` | 28% |
| c3430 | `C_Leather[DSB]_Edge_Spec` (**not** a Subsurf MTD) | `c3430_t` is bound but never sampled | n/a |

**Andre's setup is the template, but it's switched off.** It uses the right MTD and has a `g_Subsurf` texture, but G = 1 gives T = 0. The same is true of the player body, faces and every FaceGen NPC.

**Gwynevere = c5310** (the only Anor Londo placement with lace/cloth/hair materials). In the live files her skin material is still `Ps_Body[DSB]`, with no `_t` texture in her chrtpf. **The edit the user described isn't in the installed c5310** (file dated 2026-11-18). The setup that does work is on c5280. That's worth checking: was the edit made on c5280, or did it get overwritten?

**Hollow player:** `Common_Body_M.tpf` has no `BD_M_body_M_t`. Whatever t10 receives in hollow form isn't traced.

**Enemy skin:** hollows and most enemies use generic `C_DullLeather[DSB]`, `C_Leather[DSB]`, `C_Wet[DSB]` and `Ps_Body[DSB]`. Leather armour uses the same MTDs, and material names are mostly `Material #N`. Tagging skin needs a hand-made per-model list.

**Screenshot (orange hollow in the Parish):** no Parish hollow model binds a Subsurf MTD, so that look isn't this path. It comes from direct and ambient lighting on the albedo.

## 3. The screen-space blur (`FRPG_Fil_SubsurfX/Y`)

- `t0` = lit colour, `t1` = depth (linearised by `DL_FREG_008`), `t2.x` = SSS strength mask. The pass **discards where the mask is 0**.
- 11 taps along X (then Y). Jimenez skin kernel weights: (.560 .669 .785) centre; offsets ±0.08…±2.0. Width = `0.06 × mask × DL_FREG_012.y·z / depth`. Depth-aware follow-surface lerp (×36).
- `FRPG_Deferred_PointLight.fpo` decodes `IsSubsurf = gBuf.w > 0`, `SubsurfStrength = gBuf3.w × 10` and `SubsurfOpacity`, all from a deferred G-buffer. DSR renders characters forward, so this is probably leftover code.
- **Unknown:** whether the filter is dispatched at all, and what target `t2` is. No capture log mentions it. The forward programs write `o1.w = 0` everywhere, so if the mask comes from `o1.w` it's always 0 and the pass does nothing.

## 4. Options

| | MTD + map route (vanilla path) | Shader-only "all surfaces" | **Hybrid (recommended)** |
|---|---|---|---|
| Mask | MTD swap per skin material | none. The shader can't tell skin from leather or stone; t10 only exists on Subsurf spx | MTD swap per skin material |
| Look | ambient back-glow only, subtle | waxy everything | real skin: SSS on sun and point lights + transmission + optional blur |
| Work | FLVER edit + `_t` per model; new DSBT MTDs for classes without one (`C_Leather[DSB]`, `_Spec`/`_Alp` variants) | 1 shader patch | both, but the shader part is one-time |

Plan for the hybrid:

1. **Confirm the mapping in game first.** Install a test `BD_M_body_t` with G = 0.05 (or use the Gbuffer debug "Subsurface" view). Back-lit ears and fingers should glow red. This confirms that `cb0[80]` = (Strength, Translucency).
2. **Fix the maps.** Regenerate G as real thickness from a mesh bake (ray-cast along −N inside the FLVER; `flver2.py` already reads the meshes), not from albedo. Thin parts (ears, nose, fingers, hollow ribs) land at about 0–0.1. R is an artist mask (1 on skin, 0 on nails and teeth).
3. **Patch the 96 Subsurf programs.** Add the same Jimenez profile to the **point-light** loop (2026-11-23: the 48 DifSpc Subsurf programs have no direct sun term to extend; the sun reaches them only through the ambient/EnvDif path). Add a light wrap/red-shift on the direct diffuse for the soft skin falloff. One patch covers every tagged material.
4. **Tag skin materials.** Swap MTD `[DSB]` → `[DSBT]`, add the `g_Subsurf` texture slot (`flver_write.py`), and pack the `_t` (`tpf_pack.py`). Start with Andre (c2640, map only), the player body/face/FaceGen (maps only), Gwynevere c5310 (MTD + slot + map), then a per-model hollow/enemy list.
5. **Optional:** capture a frame to see whether `ImageProcessSubsurfaceScattering` is dispatched. If it is, find out what feeds its `t2` mask. If it isn't, a DLL-side SSSS blur on the tagged pixels is the follow-up.

## Repro

Scratch scripts: disassembly of the Subsurf and plain twins, the MTD param dump, the FLVER scan over `chr/` and `parts/`, and the transmittance table evaluated with the exact instruction sequence over each `_t` map. Tools: `souls_io`, `patch_shaders.disassemble`, `chr_albedo_fix.chr_textures`, `heightgen/decode.decode_rgba`.


## Built 2026-11-23 (skin SSS, full)

- **Maps:** `skin_sss/bake.py` ray-casts thickness per gender over the merged FG face, FC head, BD body, AM arms and LG legs. It writes BC1 `_t` maps with R = vanilla width, G = sqrt(d / 0.06 m) and B = 16/31 as the skin tag. Maps covered: BD_M/F_body_t, FC_M/F_face_t, FG_face_gen_t and FG_face_t (FaceGen.fgbnd → facegen.tpf). Size and header are the same as vanilla.
- **Shaders:** `metal_roughness_patch/skin_patch.py IN OUT` patches the 48 `FRPG_Phn_DifSpc*Subsurf` programs, and only skin-tagged texels change. Per tagged texel it adds:
  - thickness scale;
  - intensity;
  - soft ambient cap;
  - AO;
  - point-light transmission `T × sat(wrap − N·L) × light × atten × shadow`.

  Controls come from PS b5. Unbound, b5 reads 0, the vanilla result. Output `build/skin/fpo_skin.dcx` b9d89567 from live a5046971. **This post-pass must be re-run whenever the fpo bundle is rebuilt.**
- **DLL:** branch skin-sss (`dlaa-native/.wt_skin`, src/skin.cpp), on 42ab831, DLL 841e0750. Settings are `dsr_lights.ini [Skin]`: Enabled, Intensity, Thickness, PointLights, Wrap, Limit, AO, all live. Menu: Lights → Skin. The log counts binds of `FRPG_Fil_SubsurfX/Y` (vanilla screen-space blur) to show whether that pass ever runs.
- **Install / undo:** `py -3 skin_sss/install.py --install` / `--restore`. Backups are in `skin_sss/backup`.
