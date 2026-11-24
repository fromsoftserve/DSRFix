# Spec/normal fleet — team contract (2026-11-23)

Goal: every chr/obj/map/parts texture set gets a spec map at albedo resolution with accurate
metal / leather / cloth / wood / stone masking, and a 2× normal where (and only where) the normal
is half the albedo size and the generated detail is good. PTDE spec + normal maps are the guide;
QLOC's G channel is known to be wrong in places (flood-filled metal on leather/cloth, G=0 on real metal).

Read first: `../armor-spec-audit.md` (method, findings, pilot), `build_spec.py`, `build_normal.py`,
`islands.py`, `decide.py`, `pack.py`, `common.py`, `survey_domains.py` (work/domains/*.json).

## Lanes and file ownership

| Lane | Owner | Writes ONLY |
|---|---|---|
| Armor fleet + integration + all installs | main session | everything already in this folder, `staged/`, `backup/`, `work/` (top level), `decisions_override.json` |
| Weapons (parts/WP_*) | weapons session | `wp_*.py`, `work/wp/`, `staged_wp/`, `sheets/wp/`, `wp-findings.md` |
| Bosses + enemies (chr/) | chr session | `chr_*.py`, `mtd_params.py`, `work/chr/`, `staged_chr/`, `sheets/chr/`, `chr-findings.md` |
| Objects + maps (obj/, map/) | objmap session | `om_*.py`, `work/om/`, `staged_om/`, `sheets/om/`, `objmap-findings.md` |

- Do NOT edit shared scripts (`common.py`, `build_spec.py`, `build_normal.py`, `islands.py`, `decide.py`,
  `pack.py`). Import them; copy into your own prefixed file if you need a variant. If a shared fix is
  needed, write it in your findings file and message the main session.
- `mtd_params.py` (chr lane): reads real SpcPow/DifPow/workflow per MTD from Mtd.mtdbnd. Other lanes
  import it once it exists; until then use the table in `../armor-spec-audit.md`.
- **Nothing is installed by any lane.** Stage, verify byte-identical-except-replaced, write a
  manifest, render preview sheets, report. The main session installs on the user's OK, game closed.
- Never touch the live game folders except to read. Never touch `backup/` or `staged/`.

## Rules (user-set, all lanes)

1. Spec layout (workflow-0 packed): R roughness, G metal, B dielectric reflectance (PTDE mask on
   tagged P_Metal), A = 255 everywhere (emissive = (1−A)·10).
2. Dielectric F0 = B · 0.2 · SpcPow(MTD). Targets: leather 0.04, **dull leather 0.02 (must be weaker
   than leather)**, cloth 0.03 (RoughCloth caps at 0.005 — accept), skin 0.028, other 0.04.
3. Dielectric B is scaled per texel by PTDE spec intensity (P/0.08, clamp 0.05–1.5) and roughness
   is pushed toward 0.95 where PTDE is dark. Fixed-B dielectrics caused the Steel fur haze.
4. PTDE-bright ≠ metal (lacquer, polished leather). Metal comes from mesh MTD + QLOC G + albedo
   saturation, with PTDE as tiebreak, and per-island overrides for anything ambiguous.
5. Spec at albedo resolution. Normals: only 2× where normal is half albedo; skip if correlation
   gate fails (|corr| < 0.15). Same-size normals are left alone. Use PTDE normals to check QLOC
   normals for flipped/missing relief and report mismatches.
6. Format: parts/chr spec BC7 is OK (pilot confirmed). **Map (and any MTD without
   g_MaterialWorkflow) spec must stay DXT1/BC1** — BC7/BC3 makes the engine read it PTDE-style.
   `_Spec` MTDs (grey workflow-1 maps) are a separate case: keep grey layout.
7. Build from vanilla/original sources (`original/` trees), not from already-modded live files,
   except where a prior installed fix is the intended base (map_spec_swap, m13 retune, o0110,
   queen_floor, SK/Ornstein albedo) — check the memory index in `../armor-spec-audit.md` and
   don't undo those.
8. Lessons from the armor fleet review (2026-11-23):
   - "Grey texels only" metal rules demote coloured metals (brass, copper, gold). For metal-MTD
     islands where QLOC G is low and the albedo is saturated (sat ≥ 0.3), treat the whole island as metal
     (`metal_full`), unless PTDE is dark there.
   - Metal MTD ≠ metal. Antiquated Dress (satin/lace) and the Lord's Blade robe hem sit on P_Metal
     meshes. Large smooth/woven fabric on a metal MTD needs a non-metal override; always eyeball
     the contact sheet of anything big that flips.
   - Skip spec rebuild for any albedo used by a `_Spec` MTD (grey workflow-1 maps).
9. Every lane reports: counts, flagged islands needing a human look (contact sheet paths),
   staged archive list + md5 manifest, and anything that would need an MTD/FLVER change.
