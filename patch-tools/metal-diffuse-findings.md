# Metal diffuse: why metal armour looks under-lit (DSR vs PTDE)

Read-only investigation, 2026-11-23. Nothing in the game install was changed.

- Scratch scripts (may be cleared): `<scratch folder>`
  - `tab2.py`: shader census.
  - `texsrc.py` and `sample.py`: texture sampling. Raw numbers are in `metal_diffuse_samples.json`.
  - `mtd2.py`: MTD values.
- Shader listings: `drawparam_compare/shaders/dsr/FRPG_FlverPBL_fpo_DX11_vanilla/` and `.../ptde/FRPG_Flver_fpo/`. Line numbers below are lines in those `.asm` files.

## Short answer

**Yes. The low diffuse on metal is caused by DSR's material handling.** Every DSR PBR program that reads the packed `_s` map sets the diffuse colour to `base · (1 − metal)`. Here `metal` is the `_s` **green** channel.

- On DSR character metal, G is 0.95–1.00 (Silver Knight c2410, c2400, Knight Set 9550 helm). That leaves the diffuse at about **0–4 % of base**: 0.000–0.002 linear.
- PTDE's equivalent shader has **no metal term at all**. It always applies `albedo × DiffuseMapColorPower (0.5)` diffuse and adds specular on top.
- Measured on the same texels:

  | Armour | DSR diffuse as a share of PTDE's |
  |---|---|
  | c2400, c2410 metal; Knight Set helm | **0–20 %** |
  | Knight Set body, arms, legs (G 0.66–0.87) | 22–92 % |
  | Ornstein c5270 (G ≈ 0.87) | 52–95 % |

- What metal gets instead is F0 = base (0.07–0.24 linear). Through split-sum IBL, that F0 only reflects the **specular** probe and the GGX point-light lobes.
- Several light sources in DSR only reach the diffuse channel:
  - the hemisphere ambient;
  - the SH-volume GI;
  - the probe irradiance × EnvDifMapMulCol, which is often 2–20× EnvSpcMapMulCol in Anor Londo rows;
  - the mod's RC bounce / AO composite.

  Pixels with G ≈ 1 receive **none** of that light.

**Smallest fix:** a shader patch at the single diffuse-colour instruction in each program. Keep a PTDE-style diffuse on metal: `diff = lerp(base·(1−metal), (albedo·DifMapMulCol)^2.2, P)`.
- It is about 8 instructions after the existing metal lerp. It uses no new textures and needs no MTD or param change.
- At P = 1, metal texels get the diffuse PTDE gave them (`(0.5·albedo)^2.2`), and F0 and specular stay as they are.
- This double-counts energy, as PTDE did. Details in §5.

## 1. Which programs cut diffuse (DSR)

The census (`tab2.py`) covers the 1,989 programs in the vanilla FLVER PS bundle.

| Group | Programs | Metal term |
|---|---|---|
| Family A (gFC_ layout, cb0[7]/[8] hemisphere), `HemEnv*` / FaceEye with the `lerp(cb0[9], cb0[10], metal)` | **600** | workflow branch `if_z cb0[85].x`: workflow 0 cuts by (1 − metal); workflow 1 does not |
| Family B (DL_FREG layout, cb0[98]/[99]), `HemEnvAlp/LerpAlp/PntSS/PntSSSS`, FaceEye, Snow, with the `lerp(cb0[100], cb0[101], metal)` | **348** | **always** packed metal/rough: there is no workflow branch and it **always cuts** |
| Family B `HemDir3*` | 384 | none (Phong, PTDE port; spec map used as a colour) |
| `Dif___…` (no spec map), `_Non`, Dbg, Water… | rest | n/a |

- The cut has three compiler forms. Each was checked by hand: `mad rD, rM.xxxx, -rB, rB`; `add r.w, -metal, 1` + `mul`; and `add r7.xy, -r3.xy, 1` + `mul`.
- The regex in `tab2.py` only recognises the first form (B) and the `add`+`mul` pair (A). It therefore flags just 352 of the 600 A programs and 144 of the 348 B programs as `cut`. The rest are the other forms, confirmed by hand on one example of each, so the cut is in every program that has the metal lerp.

### Family B, `FRPG_Phn_DifSpcBmpMulLitCsd_HemEnvPntSS.fpo.asm`

```
238-241  spec = lerp(t1, t4, v8.w).rgb             // _s map: R rough, G metal, B refl (no alpha/AO read)
242-249  rough = max(R,.001); metal = G; f0d = 0.2*B; each overridable by cb0[185].xyz (ForceRoughness/Metalness/DiffuseF0)
250-255  alb  = lerp(t0, t3 + cb0[156], v8.w) * vtxColor
256-262  base = (alb * lerp(cb0[100], cb0[101], metal) * cb0[139]) ^ 2.2   // cb0[100] DifMapMulCol, cb0[101] SpcMapMulCol
342      diff = base - metal*base = base*(1 - metal)                         <-- THE CUT
343-344  F0   = lerp(0.2*B, base, metal);   345-346 F90 = sat(50*avg(F0))
347-353  envD = t11(N) * cb0[86] * cb0[184].x * cb0[194].x * diff          (cb0[187] < .5)
355-401  else SH volume t13 (7 slices) + t11 cube, * diff
403-424  spec = (t12 + cb0[194].y*t14)(domDir, mip) * cb0[87]*cb0[184].y * |dot(Ngeom,R)| * (F0*DFG.x + F90*DFG.y);  r4 = spec + envD
425-543  sh   = min(lightmap t6 ^p, cascade shadow) * cb0[186].y
544-548  out  = (spec + envD)*sh + lerp(cb0[99], cb0[98], n.y/2+.5) * diff     // hemisphere: diffuse only
549-555  * t8 AO (cb0[193])
556-687  2 point lights: (diff/pi + GGX*F) * col * atten * NdotL * pi   (615, 682)
```

Line 419 of `HemEnvAlp` and the `___` variants have the same structure.

### Family A, `FRPG_Phn_DifSpcBmpMulLitCsd_HemEnv.fpo.asm`

```
270-277  alb = lerp(t0, t3 + cb0[60], v8.w) * vtx * cb0[39]
414-417  spec = lerp(t1, t4, v8.w).wxyz  -> r8.x = A (AO), r8.y = R, r8.z = G, r8.w = B
418      if_z cb0[85].x  (gFC_MaterialWorkflow)
419-428    rough/metal/f0d (+ cb0[100] overrides); f0d = sat(0.2*B*lum(cb0[10]))
432-437    base = (alb * lerp(cb0[9], cb0[10], metal)) ^ 2.2
438-440    diff = base * AO * (1 - metal)                                     <-- THE CUT
441-443    F0 = sat(AO * lerp(f0d, base, metal))
444        emissive = base * (1-AO) * cb0[100].w * 10
446-459  else (workflow 1): diff = (alb*cb0[9])^2.2  (no cut), F0 = sat(spec.rgb*cb0[10])^2.2, rough = A
502-512  spec = t12(domDir, mip) * cb0[4]*cb0[79].x * horizon * (F0*DFG.x + F90*DFG.y)
513-517  + t11(N) * cb0[3]*cb0[79].x * diff;  * AO(spec.a)
518-522  * shadow/lightmap r5 + lerp(cb0[8], cb0[7], n.y/2+.5) * diff     // hemisphere: diffuse only
523-528  * t8 SSAO (cb0[90].w)
~607     clustered point lights: diff/pi + GGX
```

### What reaches a metal pixel

| Light | Channel | Reaches G ≈ 1 |
|---|---|---|
| Hemisphere ambient (B 545-547, A 518-521), ×1.5 `m_dbgAmbientStrength` | diffuse only | **no** |
| SH volume GI (B 355-401) | diffuse only | **no** |
| Probe irradiance t11 × EnvDifMapMulCol | diffuse only | **no** |
| RC bounce E / V composite (mod) | added into the hemisphere term | **no** |
| Point lights | Lambert + GGX | GGX lobe only |
| Probe specular t12/t14 × EnvSpcMapMulCol × DFG | specular | yes, × F0 ≈ 0.07–0.24 |
| Mod sun lobe (`--sun-spec`) | specular | yes |

The mod's own patches (`k` roughness remap, `--spc-gate`, `--ptde-mask`, `patch_shaders.py` lines 170–260) change only roughness and F0. **None of them touches the diffuse colour.** The cut is vanilla QLOC code.

## 2. PTDE does not cut diffuse for metals

### PTDE `FRPG_Phn_DifSpcBmpMulLitCsd_HemEnvPntSS.fpo.asm` (ps_3_0)

This is the same DL_FREG registers and the same structure as DSR family B. It is gamma space.

```
303-304  sh = min(lightmap s6, shadow)
305-308  envD = texCUBE(s11, N).rgb / a * c86
309-332  + 2 point lights, Lambert only:  (dot(L,N) * col * atten)
333-337  + hemisphere lerp(c99, c98, n.y/2+.5)
338-354  spec = texCUBE(s12, R)/a * c87 * sh + Phong point-light lobes (c102.x)
355-360  spec *= lerp(s1, s4, vtx.a).rgb * c101 * vtx          // c101 = SpecularMapColor*Power (2.5 on P_Metal)
361-368  out  = lerp(s0, s3 + c156, vtx.a) * c100 * vtx * light + spec   // c100 = DiffuseMapColor*Power (0.5)
```

- PTDE has no metalness: diffuse is always `albedo × 0.5`, plus spec on top. That is not energy conserving.
- DSR's own `HemDir3PntSS` (lines 402–488) is the same PTDE formula ported to DX11. It still has no metal term.

### MTD values (`mtd2.py`)

| MTD | DSR vanilla Dif / Spc power | DSR installed | PTDE |
|---|---|---|---|
| P_Metal[DSB] (and _Edge) | 0.5 / 1.0 | **0.51** (tag) / 1.0 | 0.5 / 2.5 |
| C_Metal[DSB] (Ornstein) | 0.5 / 1.0 | 0.5 / 1.0 | 0.5 / 2.5 |
| P_Leather[DSB] (WF = 0) | 0.7 / 1.0 | 0.7 / **0.5** | 0.5 / 1.5 |
| P_DullLeather[DSB] | 0.7 / 1.2 (and a second 0.5 / 1.0 entry; which one is live was not resolved) | 0.7 / **0.25** | 0.5 / 1.0 |

All of them have `g_LightingType = 3` (the HemEnv variants).

### Note on base

On metal texels, DSR builds base from `lerp(DifMul, SpcMul, metal)`. That means **SpcMapMulCol (1.0)**, not the 0.5 diffuse power. So `base ≈ (albedo·1.0)^2.2`, which is about 4.4× PTDE's `(albedo·0.5)^2.2`, and then × (1 − G). When G is below about 0.8 this partly compensates. At G ≥ 0.95 nothing is left.

## 3. Sampled textures

Method:
- Metal texels are those with `_s` G ≥ 0.5.
- DSR diffuse = `mean_lum((alb·lerp(Dif,Spc,G))^2.2·(1−G))`.
- PTDE diffuse = `mean_lum((alb_ptde·0.5)^2.2)`. This assumes scene parity `c_lin = c_g^2.2`, i.e. the gamma-space PTDE product linearised.
- PTDE textures were resized onto the DSR UV grid.
- "Vanilla" uses `rc4_backup/chr` (c2400, c5270) or `metal_roughness_patch/original/parts`. "Installed" uses the current game files with the installed MTD values.
- Only the P_Metal / C_Metal rows are shown. Leather rows share the same textures and are whole-texture statistics, not per-submesh.

| Set (model id) | Material | Alb sRGB (inst.) | G | DSR diff, vanilla | DSR diff, inst. | PTDE diff | DSR/PTDE, inst. | DSR F0, inst. |
|---|---|---|---|---|---|---|---|---|
| c2400 | HD_M_9430_metal | 0.358 (vanilla 0.488) | 0.999 | 0.000 | 0.000 | 0.029 | **0.002** | 0.156 (vanilla 0.273) |
| c2400 | LG_M_9430_metal | 0.268 | 1.000 | 0.000 | 0.000 | 0.014 | **0.000** | 0.067 |
| c2410 | HD_M_9490 | 0.433 | 0.968 | 0.001 | 0.001 | 0.012 | **0.11** | 0.169 |
| c2410 | BD_M_9490 | 0.395 | 0.982 | 0.001 | 0.001 | 0.006 | **0.12** | 0.136 |
| c2410 | LG_M_9490 | 0.413 | 0.952 | 0.002 | 0.002 | 0.009 | **0.20** | 0.155 |
| c2410 | AM_M_9490 | 0.413 | 0.988 | 0.000 | 0.000 | 0.007 | **0.06** | 0.147 |
| c5270 (Ornstein) | HD / BD / LG / AM | 0.27–0.37 | 0.85–0.89 | 0.008–0.012 | 0.008–0.011 | 0.009–0.016 | **0.68–0.95** | 0.064–0.110 |
| Knight 9550 | HD_A_9550 | 0.337 | 0.965 | 0.002 | 0.001 | 0.024 | **0.06** | 0.113 |
| Knight 9550 | BD_A_9550_1/2 | 0.25–0.26 | 0.84–0.87 | 0.004–0.005 | 0.004 | 0.015–0.016 | **0.22–0.27** | 0.066–0.070 |
| Knight 9550 | AM_A_9550 | 0.332 | 0.775 | 0.015 | 0.009 | 0.022 | **0.41** | 0.086 |
| Knight 9550 | LG_M_9550_metal | 0.233 | 0.659 | 0.011 | 0.009 | 0.010 | **0.92** | 0.029 |

Model ids are given as found; the character names were not confirmed from the msg files. c5270 uses `C_Metal`. Its body, helm and arms are clearly the gold set, so this is the best "gold knight" candidate.

Observations:
- **Metalness in the chr maps is near binary.** The G p10 is 0.78–1.0 on c2410 and c2400 metal, so the cut is close to total. Of the sets sampled, only Ornstein (G ≈ 0.87) and the Knight Set legs and arms keep a noticeable diffuse.
- **chr albedos are not PTDE ports.** c2410's albedo is 0.35–0.47 sRGB against PTDE's 0.11–0.29. c2400 was changed by the RC4 install: its vanilla albedo was 0.49, the installed one is 0.36, which equals PTDE. Because DSR metal colour comes only from albedo, that port lowered c2400 helm F0 from 0.273 to 0.156 (−43 %) on top of the cut.
- **The mod made the installed parts darker.** Parts metal is ~10–40 % darker installed than vanilla: the albedo port, for example Knight AM diffuse went from 0.015 to 0.009 and HD F0 from 0.136 to 0.113.
- **Leather is hit by the mod.** On leather and dull-leather submeshes whose texels carry G ≈ 1 (straps and trims sharing the metal mask), the installed `patch_mtd.py` spec powers (0.5 / 0.25) shrink base on those texels to `(alb·0.5)^2.2` or `(alb·0.25)^2.2`, while the vanilla cut still removes the diffuse. Example: c2410 BD under DullLeather has F0 0.007 and diffuse 0.000. **Those texels lose both lobes; this is mod-induced.**

### Light balance (DSR vanilla LightBank, Anor Londo)

The values are `lin(c·a)` luminances as the CPU sends them.
- m15_1: EnvDif/EnvSpc median ≈ 1, but many rows are 4–21×. Some have EnvSpc 0.03–0.4 against EnvDif 0.5–9.
- m15: median ≈ 2, with rows up to 30–160×.
- The hemisphere (×1.5) is mostly 0.01–0.3, with some rows at 0.8–2.9.

The installed staging params carry PTDE's colours, which are about equal to these for a15. Wherever EnvDif exceeds EnvSpc, a metal pixel loses most of its light, because metal only has the EnvSpc path. Not measured: the absolute t11 vs t12 probe radiance, and `LightProbeParam`.

## 4. Which family draws the armour (inference)

- All armour and chr MTDs use `g_LightingType 3`, which selects the HemEnv variants, not HemDir3.
- Armour therefore runs on either family A `HemEnv/PntS` or family B `PntSS/SSSS/Alp`. **Both have the cut.** In family A, the workflow-0 branch is what the packed maps imply.
- One more piece of evidence points at family B:
  - The ptde_spec pipeline re-encoded the player-armour `_s` maps as BC7. Of 58 `_s` maps in 60 sampled parts archives, 40 are BC7 (format 38); vanilla is DXT1.
  - The material-ao work showed that family A picks workflow 1 for BC7 spec maps when the MTD has no `g_MaterialWorkflow`. P_Metal has none.
  - Yet the user saw the packed-path patches (`k`, ptde-mask) take effect on armour.
  - Family B has no workflow branch, so this fits family B.

  This is not traced at runtime.
- Either way the fix must go into both families.
- `HemDir3` does not cut, but it would show packed `_s` maps as coloured Phong spec. It is not the armour path.

## 5. Recommendation

### Confirmation test (free, no install)

1. With `metal_roughness_patch/dsr_dbgvars.py`, set `m_dbgForceMetalness` (RVA 0x1A2A0F8, default −1) to 0 while looking at the armour.
2. Metal pixels then become dielectric: `diff = (alb·DifMul)^2.2`, and F0 drops to the 0.2·B dielectric value.
3. If the armour regains its "body" light, the cut is confirmed as the cause.

Caveats:
- The encoding (CPU sends v+1, shader `sat(o)·(o−1−tex)+tex` at B 243–248 / A 419–422) is inferred from the shader. It is untested.
- The setting is global: it also changes the world.

### Fix (smallest): shader patch at the cut

**Site:** one instruction per program, directly after the existing metal lerp that `patch_shaders.analyze()` already finds:
- B `PntSS` 342 / `Alp` 419;
- A `HemEnv` 438–440;
- the same lines in all 600 + 348 programs.

**Code:** compute a PTDE-style diffuse from the registers already live there, then blend it into the cut result:

```
t      = lerp(DifMul, SpcMul, metal)        // B: cb0[100],cb0[101]; A: cb0[9],cb0[10]
dPTDE  = base * (DifMul / t) ^ 2.2          // = (alb*DifMul[*cb0[139]])^2.2, 6-8 instr, fresh temps
diff   = lerp(base*(1-metal)[*AO], dPTDE[*AO], P)
```

Leave F0, specular and workflow 1 unchanged. Apply it **ungated**, to all workflow-0 materials:
- Map pieces have G ≈ 0, so for them it is a no-op.
- It also repairs the leather texels with G ≈ 1 that the spc-gate MTD values darkened.
- If scoping is wanted, use the existing `lum(SpcMapMulCol)` gate. Do not use the 0.51 tag: chr `C_Metal` is untagged.

**Expected effect at P = 1** (linear diffuse colour, metal texels):

| Set | Before | After | PTDE |
|---|---|---|---|
| c2400 helm | 0.000 | 0.035 | 0.029 |
| c2410 helm | 0.001 | 0.039 | 0.012 |
| Knight Set helm | 0.001 | 0.026 | 0.024 |
| Ornstein | 0.008–0.011 | 0.017–0.028 | 0.009–0.016 |

- c2410 and Ornstein come out above PTDE because their chr albedos are 1.5–2× PTDE's. Build P = 0.5 and P = 1 variants and A/B them in game. P = 0.5 roughly halves each "after" number.
- That diffuse then picks up the hemisphere, SH and probe irradiance, the RC bounce and the point-light Lambert term. Those are exactly the sources metal currently misses. Specular is unchanged.
- **Caveat:** like PTDE, the result is not energy conserving: a bright metal can now reach diffuse + F0. That is the intended PTDE-first trade.

### Alternatives (worse)

- **MTD / param:** no lever. The cut is unconditional in workflow 0, and family B has no workflow switch. The rejected workflow-1 override (wf_patch) would also lose the packed roughness and metal.
- **Textures:** lowering G in the `_s` maps (for example to 0.75) gives diffuse ≈ 0.86× PTDE, but it also lowers F0 and weakens every metal-gated patch (`k`, ptde-mask). It also means re-encoding hundreds of chr and parts archives.
- **Not proposed again:** an F0 floor or gain. Both were tried and rejected (see the armor-specular notes). This fix leaves F0 alone.

## Not verified

- No in-game test was done, including the ForceMetalness test.
- Which family draws characters at runtime (§4 is inference).
- The PTDE↔DSR comparison assumes `c_lin = c_g^2.2` lighting parity. PTDE adds its lights in gamma space, so its real diffuse share is likely somewhat higher than shown.
- Probe radiance (t11 vs t12) and `LightProbeParam` at runtime.
- Which of the two `P_DullLeather[DSB].mtd` entries is live.
