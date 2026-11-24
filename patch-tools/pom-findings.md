# Parallax occlusion mapping: findings, self-shadow design, improvements

Investigation only (2026-11-22). Nothing is built or installed, and nothing here has been verified in game.
Sources: vanilla `original/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx`, the installed bundle `shader/…` (PCSS on both Csd and Sdw), the MTD bundle, and `dlaa-native/.wt_pcss/shaders/pcss/`.

## 1. What actually runs POM

- 96 programs have `Parallax` in their name, but only **18** read `gFC_ParallaxParams` (cb0[82]) and march `t10`. All 18 are `FRPG_Phn_…Bmp…HemEnvParallax.fpo`:
  - `DifSpcBmpMul` / `DifSpcBmp___` / `Dif___Bmp___`
  - × `LitCsd`, `LitSdw`, `Lit____`, `___Csd`, `___Sdw`, `_______`
- The others are not POM:
  - All `…LerpParallax` programs use `t10` as the Lerp blend mask (sampled at UV1). They have no march.
  - The 7 KB no-Bmp `Dif___…` programs are debug-colour stubs.
- MTDs: 12 have `g_ParallaxScale`, and all of them name `FRPG_Snow*.spx`. The scales are:

  | Scale | MTDs |
  |---|---|
  | 0.6 | `M_8Snow` |
  | 0.2 | `A11_Snow`, `A11_Snow[L]`, `A18_ash`, `A19_Snow`, `A19_Snow[L]` |
  | 0.1 | `A14_numa`, `A14_numa2`, `A15_Tar` |
  | 0 | `A10_slime`, `A11_Snow_stair`, `A11_Snow_stair[L]` |

- The separate 26-program `FRPG_Snow_*` family never reads ParallaxParams. Its only loop is the point-light loop.

### In-game routing check (2026-11-22, Undead Burg bonfire)

Debug bundles came from `metal_roughness_patch/pom_routing_tint.py` (`build` / `build-relief` / `build-height`, then `install` and `restore`). They're now restored: the installed bundle is back to 38d03b79.

- **POM is not a snow-only feature.** Almost all Burg map geometry renders with the 18 Phn Parallax programs at scale > 0: floor, walls, stairs, rubble, barrels and buckets. The routing tint turned all of them magenta. Only the bonfire, the torch, some buckets and characters use other programs. The parallax scale must come from somewhere other than the 12 Snow MTDs (probably an engine default or FLVER/material data); this hasn't been traced. So every change below reaches most of the world.
- **Height maps, from the grayscale height view (white = deep):**

  | Surface | t10.x | Consequence |
  |---|---|---|
  | Floor bricks | near-binary: tops 0, mortar about 1, hard cliffs between | Real relief. Worst case for 10 fixed layers: slicing and aliasing on the mortar cliffs. |
  | Walls | bricks about 0.3–0.6, mortar about 1 | Real relief plus a large constant depth, so the whole wall slides with view angle and the march spends its first 3–6 steps getting down to the brick face. |
  | Stairs, rubble blocks | about 0.9–1, almost flat | Almost a pure UV slide at the maximum step count. |
  | Barrels, some buckets | exactly 1 (white dummy) | Pure UV slide (`Vts.xy·scale`) at 10 + 1 samples, no relief at all. |

- The height map's convention is confirmed: t10.x is depth, 0 = top.

## 2. Vanilla algorithm (decoded)

```hlsl
V   = v4 / |v4|                       // toward the eye; r0.x = |v4| is also the shadow-fade distance
Vts = normalize(float3(dot(V, normalize(v6)), dot(V, normalize(v5)), dot(V, v3)))   // T, B, N (N not normalized)
off = Vts.xy * ParallaxParams.x       // offset-limited: no divide by Vts.z
g   = ddx/ddy(v8)                     // base-UV gradients, reused by every sample_d
uv = v8; layer = 0; cur = prev = t10.x(v8)        // t10.x is DEPTH (0 = top)
while (layer < cur) { uv -= off*0.1; prev = cur; cur = t10.x(uv); layer += 0.1; }   // fixed 0.1 layers, ≤ 10 steps
w  = (cur-layer) / ((cur-layer) - (prev-layer+0.1))
uv = lerp(uv, uv + off*0.1, w)        // one linear refine; hit depth = layer - 0.1*w (not kept)
```

The parallaxed UV feeds the diffuse (t0), normal (t2), spec (t1) and detail-bump (t15, ×cb0[78].x) samples. The shadow-map lookup and world position stay on the flat surface.

## 3. Self-shadowing inside the relief (the main proposal)

**Where it plugs in.** In every shadowed variant, both vanilla and installed, the sun shadow collapses into one scalar just before

```
add r1.w, r1.w, rS.w        // facing term dot(gFC_ShadowLightDir, N) + PCF/PCSS amount
min r1.w, r1.w, l(1.0)      // 1 = shadowed
```

That one value drives:
- the probe/IBL darkening `pow(1 - fade·ShadowColor·s, cb0[101].z)`
- the sun-spec mask `r17.x`
- RC (`r29.w`)

Vanilla has no direct sun diffuse term; shadow only attenuates the probe lighting. A POM shadow folded in here with `rS.w = max(rS.w, pomShadow)` therefore looks exactly like a shadow-map shadow and carries through to every consumer for free.

**Light direction.** Vanilla's facing term grows as `dot(gFC_ShadowLightDir, N)` grows, so the light vector is `L = -cb0[73].xyz`. This is the same sign the sun-lobe patch uses (`r15 = -cb0[73]`).

**March.** It uses the same T/B/N frame as the view march (T = v6, B = v5, N = v3) and the same offset-limited convention, so shadows line up with the visible relief:

```hlsl
float3 Lt = normalize(float3(dot(L,T), dot(L,B), dot(L,N)));
if (Lt.z > 0 && dHit > 1e-3 && dist < fadeEnd) {
    int   n   = lerp(maxS, minS, Lt.z);              // e.g. 8 → 4
    float sd  = dHit / n;
    float2 su = Lt.xy * scale * sd;                  // optional: / max(Lt.z, zMin) for longer low-sun shadows
    float s = 0;
    for (i = 1..n) {
        float h = t10.SampleGrad(uvHit + i*su, g).x; // depth at the sample
        s = max(s, (dHit - i*sd - h) * soft * (1 - i/(float)n));   // h < ray depth → occluded; soft penumbra
    }
    pomShadow = saturate(s) * strength * distFade;
}
```

**Patch mechanics:**
- Inside the POM block, save `uvHit` (r1.xy at block end) and `dHit = layer - 0.1*w` (one `mad`) to new temps before r1 is reused. The else branch (scale = 0) sets `dHit = 0`.
- The fold site is top-level flow, so the snippet can recompute `ddx/ddy(v8)` itself.
- Reuse the PCSS splice approach: compile an HLSL snippet, remap its inputs to v3/v5/v6/v8/cb0[82]/t10/s10 and the saved temps, and insert it before the `min`.
- **Tunables:** give POM its own magic-gated cbuffer (e.g. b12 `PomParams`, written by the DLL from a `[POM]` ini section) rather than sharing cb11, so it's independent of the PCSS owner and stays ini-driven and live, as the in-game-menu plan needs. Unbound or no magic means the output is identical to vanilla.
- Suggested knobs: Enable, SelfShadow strength, softness, min/max steps, true-length toggle, fade start/end, layer min/max, jitter.

**Scope:**
- 12 of the 18 programs (Csd + Sdw) have the fold site.
- The 6 `____` programs have no shadow term, so there's nothing to fold into. Skip them, or add a new probe attenuation later.
- **Point lights: not recommended.** The cost is steps × lights per pixel, and the main point light (the player's lantern) sits near the camera, so its POM shadows fall mostly behind the occluders and are barely visible. If wanted later, limit it to the nearest light with about 4 steps.

**Cost.** About 4–8 extra `sample_gradient` of t10 plus ~25 ALU, only on lit and unshadowed POM pixels inside the fade distance. Add a dynamic branch that skips the march when the shadow is already 1 or `Lt.z ≤ 0`.

**Second reading: shadow-map shadows following the relief.**
- The cascade lookup uses the flat surface: `v1` in Csd (PCSS input) and the interpolated `v2` in Sdw.
- For Csd, `v1` could be displaced by `(T·Δu + B·Δv − N·dHit·scale)·worldPerUV`, with worldPerUV taken from `|ddx(v1)| / |ddx(v8)|`.
- Sdw would need a derivative-based shift of the shadow coordinate.
- The world-space depth is small (UV scale × texel density), so this moves edges only by centimetres. Low value; do it after the self-shadow.

## 4. POM quality / performance improvements

| # | Issue in vanilla | Change | Effect |
|---|---|---|---|
| P1 | **No distance or LOD cutoff.** All 10 steps run on every POM pixel out to the horizon (wide snow and swamp fields), even where the offset is sub-texel. `r0.x` (view distance) is already computed. | Fade `scale` to 0 between FadeStart and FadeEnd (or by `CalculateLevelOfDetail(t10) > ~3`), and skip the loop when the scale is about 0. | **Biggest perf win.** Removes the march from most of the screen in wide views; no visual change far away. |
| Q1 | **Fixed 10 layers (0.1)** at scales up to 0.6 UV causes visible slicing and stair-steps at grazing angles, which is the normal view of ground. | Adaptive count: `n = lerp(Lmax≈24–32, Lmin≈8, Vts.z)`, step = 1/n. | Grazing quality up; near-normal views cost less than now. |
| Q2 | **Only one linear refine.** | 2–3 secant or binary refine steps after the hit (relief mapping). | Removes the remaining layering more cheaply than adding layers. |
| Q3 | **Layer banding is deterministic.** | Jitter the start layer by IGN noise × step, animated per frame (same idea as `pcssC0.w`), so the native TAA/DLAA averages it. | Banding turns into noise that TAA resolves. Needs TAA on; check for shimmer with TAA off. |
| Q4 | **Offset-limited** (no `/Vts.z`): apparent depth shrinks toward grazing angles. Stable, but flatter than authored. | Optional `/max(Vts.z, zMin)` toggle; needs Q1 layers to avoid artefacts. | Deeper relief at grazing angles; it's a taste call, so keep it ini-controlled. |
| P3 | **Flat-deep surfaces pay the full march** (barrels, stairs, rubble: t10 is 1 or close to it). | Early-out: if the first sample is ≥ 0.99, skip the loop and use the base UV. | Cheapest perf win after P1; it also removes the slide on those props. |
| Q5 | **Constant depth offset slides the texture** (walls about 0.4, props about 1). This is the uncentred parallax "bias". | Anchor tunable: read t10's coarsest mip (the mean depth) and start the march from that depth, or subtract it from the offset. 0 = vanilla, 1 = mean-centred. | Textures stop swimming with view angle and the steps go to real relief. It changes the look (floors rise slightly instead of sinking), so make it ini-controlled. |
| P2 | `sample_d` (4 gradient operands) on every step. | Compute the LOD once and use `SampleLevel`, or keep `sample_d`, which is correct but slightly heavier. | Small. |
| C1 | N (v3) isn't normalized in `Vts.z` while T and B are, so Vts is slightly skewed when \|v3\| < 1. | Use the normalized N that the shader computes later anyway. | Correctness, essentially free. |
| C2 | **No depth output:** depth, SSAO, SSSR and contacts see the flat surface, and characters' feet float over dips in snow or swamp. | Pixel depth offset through `SV_DepthGreaterEqual`. | **Experimental:** needs checks on early-Z, any depth prepass and motion vectors. Last. |

Not issues:
- The early-out when the first depth sample is 0 works.
- The parallaxed UV reaches every texture that needs it.
- The bitangent sign is consistent with the main normal map (both use `v5.xyz` directly).

## 5. Suggested order

1. ~~Run the in-game routing check.~~ Done: POM covers most map geometry (section 1).
2. Add P1 + P3 + C1 (the distance fade, the flat-deep early-out and the normalized N) for performance. Because the coverage is world-wide, these are worth doing first.
3. Add the POM self-shadow on the 12 Csd/Sdw programs, with tunables in their own cbuffer.
4. Add Q1 + Q2 + Q3 + Q5 (the march quality upgrade plus the mean-depth anchor).
5. Optional: Q4, the receive-shadow displacement, and C2.

Every step will need the usual `CreatePixelShader` check plus a semantic diff of each program against the installed baseline.
