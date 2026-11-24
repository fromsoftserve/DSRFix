# The game's ambient occlusion (static analysis, 2026-11-21)

Source: `analysis/shaders/*.cpo|fpo` (game DXBC), disassembled with fxc `-dumpbin` into `analysis/ao-asm/`
(gitignored, like the rest of `analysis/`). Lit programs: the 1990 `.fpo` disassemblies used for the RC composite patch.
Everything below is read from the bytecode; nothing here was checked at runtime yet.

## 1. Where the AO is applied

The forward lit shaders read the AO themselves, as a screen texture:

```
ne   r2.w, l(0), cb0[90].w            ; AO enabled
if_nz r2.w
  mul r3.xy, v0.xy, cb0[90].xy        ; SV_Position * (1 / size)  -> AO texture UV
  sample_l r2.w, r3.xy, t8, s8, 0
  mul r2.xyz, r2.w, r2.xyz            ; multiply
endif
add r2.xyz, r2.xyz, r7.yzw            ; sun lobe added after
```

(`FRPG_Gst_DifSpcBmpMulLitCsd_HemEnv`, lines 565-571; clustered point lights follow later.)

In family A, just before that block:

```
r2 = (t9 term + cb0[3]*cb0[79].x * t11 env diffuse * albedo) * r8.x
r3 = lerp(cb0[8], cb0[7], n.y/2 + 1/2) * albedo     ; hemisphere H  (RC composite site)
r2 = r2 * r5 (shadow / lightmap) + r3
r2 *= AO                                            ; t8
r2 += r7.yzw                                        ; sun
```

So the game's AO multiplies **env diffuse (shadowed) + hemisphere**, and leaves the sun lobe, specular from the
sun, and the point lights alone.

| Lit family (hemisphere constants) | Programs in the dump | Read t8 AO |
|---|---|---|
| A, gFC_ layout (`cb0[7]` / `cb0[8]`): Gst, Phn, Sfx, Snow | 603 | 600 (all but 3 `NtoA`) |
| B, DL_FREG layout (`cb0[98]` / `cb0[99]`): `Alp`, `PntSS`, `PntSSSS` | 805 | **0** |

## 2. Consequences for the RC composite

- **Family A: double occlusion.** The composite replaces H with `lerp(H, E + V*H, w)` at the `r3` site, and the
  t8 multiply comes after it. With RC on, the hemisphere is darkened by RC's V *and* by the game's AO, and RC's
  bounce E by the game's AO as well. Both count the same near occluders, because RC's V and E start at distance 0.
- **Family B: no AO at all in vanilla.** Alpha-tested surfaces and the 2 / 4 shadowed-point-light variants (likely
  near torches) never sample t8. Here RC's V is the only occlusion.
- So the same RC settings look different between the two families. Part of the "OcclusionStrength 0.5 looks right"
  tuning may be compensating for the double count in family A. (Inference, not measured.)

## 3. The producers

Three AO implementations ship; which one runs (and at what size; `cb0[90].xy` allows a reduced-size texture) is a
runtime question.

- **SAO** (McGuire et al., Scalable Ambient Obscurance): `FRPG_Compute_SAO_Depth / Main / Blur` and the pixel-shader
  versions `FRPG_Fil_SAO_Depth / Minify / Main / Blur`.
  - `SAO_Main`: camera-space positions from a linear-depth buffer with a mip chain (`cb0[4..9]` level offsets, level
    picked from the sample radius), face normal from neighbouring positions (no G-buffer normal), **11 samples** on a
    spiral (`3.996` rad per sample, about 7 turns), radius `cb0[0].w`, falloff `max(r^2 - d^2, 0)^3`.
  - `SAO_Blur`: separable bilateral blur, 32x32 groups.
- **MiniEngine-style multi-resolution SSAO**: `FRPG_Compute_SSAO_PrepareDepthBuffers1(CB)/2`, `Render1/2`,
  `BlurUpsample(PreMin)(BlendOut)`; the names and the pass structure match Microsoft MiniEngine's SSAO.
- **`FRPG_Fil_SAO_Combine`**: writes `(0, 0, 0, ao)`. It probably blends the AO into the alpha channel of some
  target, but the blend state and the target are not visible in the bytecode.

## 4. Runtime (probe, commit 5b70763, 2026-11-21, 2560x1440)

`[ao]` reports at frames 3000 and 12000 (frame 600 was before the game world: nothing ran). Both identical:

| Pass (per frame) | Dispatch | Output |
|---|---|---|
| `SSAO_PrepareDepthBuffers1` | 160x90x1 | 2560x1440 R32_FLOAT (fmt 41) |
| `SSAO_Render1` x2 | 20x12x16 (16 deinterleaved slices) | 1280x720 and 640x360 RGBA8 (fmt 28) |
| `SSAO_BlurUpsampleBlendOut` | 81x46x1 | 1280x720 RGBA8 |
| `SSAO_BlurUpsample` | 161x91x1 | **2560x1440 RGBA8, bound at lit PS t8** |

- **The MiniEngine-style SSAO is what runs**, with two levels (half and quarter size; `Render2`, `PrepareDepthBuffers2`
  and the `PreMin` blurs never ran). SAO (`SAO_*` compute and pixel shaders) never ran, although its compute shaders
  are created.
- PS t8 always held the one full-size `SSAO_BlurUpsample` output. Lit `cb0[90]` = (1/2560, 1/1440, 0, 1): AO on,
  sampled 1:1 by pixel. `cb0[90].w` was 0 on about 1-6 % of the t8 draws.
- The game's AO setting was not toggled during the probe run, so what the setting changes is still unknown.
- Pass GPU cost: not measured.

## 4a. Still open (answered by the P0 probe: see rc-ao-design.md section 0, "P0 results")

1. What the in-game AO setting changes (`cb0[90].w`, or the producer chain).
2. `SAO_Combine` never ran, so its blend target does not matter for this setup.
3. GPU cost of the SSAO chain (what a replacement saves).

## 4b. Original open list (before the probe)

1. Which producer runs at the user's settings, its texture size, and when it runs relative to the lit pass (it
   has to be before: the lit shaders sample t8).
2. What `SAO_Combine` writes into, and whether anything else reads it.
3. Whether the in-game AO setting just clears `cb0[90].w`.

## 5. Plan for the replacement

- Write our own AO into the game's t8 texture (the full-size `SSAO_BlurUpsample` output, RGBA8, 2560x1440) right
  after (or instead of) that dispatch: every family A program picks it up through the existing multiply, with no
  shader patch. Skipping the game's SSAO chain would also give back its cost.
- Make the split exact: our AO covers only the near interval `[0, t0)` at pixel resolution, and RC's V and E cover
  `[t0, ...)` (V from cascades starting at t0, E traced from t0). Then the existing multiply order is the right one:
  `AO * (E + V*H)` is "light from beyond t0, gated by what blocks it before t0". The double count today exists only
  because RC also covers `[0, t0)`.
- Better than a scalar: a per-direction AO (visibility bitmask) could gate E and V per direction sector, not just by
  the average.
- Family B needs the AO added in its composite site, because it has no t8 multiply.
