"""Weapons lane: spec rebuild at albedo resolution (packed workflow 0: R rough, G metal, B refl / PTDE mask, A=255).

Per texel label = UV-shell group (wp_raster, albedo size) + group decision (work/wp/decisions.json):
  metal      G = QLOC vanilla G (keeps rust/grime structure)            B = PTDE grey (metal mask, as armor)
  metal_all  G = 1                                                       B = PTDE grey
  split      G = 1 where PTDE-bright & QLOC-smooth inside the group (Otsu on a per-group score), else dielectric
  diel:<sub> G = 0, B solved for the sub-class F0 through the MTD spec power, then PTDE-scaled (rule 3)
  hi         high-reflectance dielectric: B = 1, R <= 0.45 (metal detail on a non-metal MTD)
Non-metal meshes also get the armor rule "PTDE-bright grey details -> hi" (rivets, buckles).
B/R formulas and constants are build_spec's (identical look to the armor fleet).

    py -3 wp_build.py [--only NAME ...] [--no-encode] [-j N]
-> work/wp/spec/<spec>.png|.dds, work/wp/spec_report.json, sheets/wp/spec/<spec>.png
"""
import sys, os, json, argparse, collections, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import sat_val
from build_spec import vanilla_spec, encode, SPC_POW, F0_DIEL, HI_DIEL_R, PTDE_REF, ROUGH_MAX
from wp_islands import ptde_aligned2, albedo_rows
from wp_raster import shell_raster, CLS
from scipy import ndimage as ND

OUT = os.path.join(WORK, 'wp', 'spec'); os.makedirs(OUT, exist_ok=True)
PREV = os.path.join(HERE, 'sheets', 'wp', 'spec'); os.makedirs(PREV, exist_ok=True)
# weapon sub-classes (rule 2 targets; wood and gem are this lane's choice, see wp-findings.md)
F0_SUB = dict(F0_DIEL, wood=0.04, gem=0.06)
GEM_R = 0.30
CLOTH_R_MIN = 0.80
# MTDs whose spec keeps its vanilla DXT1 format (rule 6): map-shader M_* and character-shader C_* materials.
# P_* MTDs take BC7 (the live weapon specs are already BC7 on P_Metal and render packed workflow 0).
KEEP_BC1_MTD = ('M_', 'C_', 'C[')


def encode_bc1(png, out, w, h, ref):
    from build_spec import NVCOMPRESS, mip_count
    import subprocess
    subprocess.run([NVCOMPRESS, '-silent', '-bc1', '-no-mip-gamma-correct', '-noalpha', '-max-mip-count',
                    str(mip_count(w, h)), png, out], check=True, capture_output=True)
    dds = open(out, 'rb').read()
    assert dds[84:88] == b'DXT1', dds[84:88]
    assert struct.unpack_from('<II', dds, 12) == (h, w) and struct.unpack_from('<I', dds, 28)[0] == mip_count(w, h)
    dec = decode(dds).astype(np.int16)
    assert dec[..., 3].min() == 255
    return [round(float(x), 2) for x in np.abs(dec - ref.astype(np.int16)).mean(axis=(0, 1))]


def b_for(sub, mesh_cls):
    return float(min(1.0, F0_SUB.get(sub, 0.04) / (0.2 * SPC_POW.get(mesh_cls, 1.0))))


def otsu(x):
    h, e = np.histogram(x, 64)
    c = (e[:-1] + e[1:]) / 2
    w0 = np.cumsum(h); w1 = w0[-1] - w0
    m0 = np.cumsum(h * c) / np.maximum(w0, 1); m1 = ((h * c).sum() - np.cumsum(h * c)) / np.maximum(w1, 1)
    return float(c[np.argmax(w0 * w1 * (m0 - m1) ** 2)])


def texel_split(z, P, Rq, Sat, pmet):
    """metal texels inside group z: PTDE-bright and QLOC-smooth relative to the group."""
    # no saturation term: gold/brass ornaments are saturated (Sniper Crossbow, shield rims)
    if P is not None:
        s = P / max(pmet or 0.1, 0.02) - 0.5 * Rq
    else:
        s = -Rq
    t = otsu(s[z])
    m = z & (s > t)
    m = ND.binary_opening(m, iterations=1)
    m = ND.binary_closing(m, iterations=1) & z
    lab, n = ND.label(m)
    if n:
        sz = ND.sum(np.ones(m.shape), lab, range(1, n + 1))
        m = np.isin(lab, [k + 1 for k in range(n) if sz[k] >= 16])
    return m


def build(alb, row, dec, pmet):
    arch, sn = row['archive'], row['spec']
    texs, fls, _ = albedo_rows(arch)
    A = decode(texs[alb]['dds']); h, w = A.shape[:2]
    V, from_orig = vanilla_spec(arch, sn)
    up = lambda ch: np.asarray(Image.fromarray(V[..., ch]).resize((w, h), Image.BICUBIC), np.float32) / 255
    Rq, Gq = up(0), up(1)
    P, _, corr = ptde_aligned2(arch, alb, sn, A)
    Sat, Val = sat_val(A[..., :3].astype(np.float32) / 255)
    lab, cls, groups = shell_raster(fls, alb, w, h)
    covered = lab > 0
    G = np.zeros((h, w), np.float32)
    bd = np.zeros((h, w), np.float32)           # dielectric B before PTDE scaling
    hi = np.zeros((h, w), bool); gem = np.zeros((h, w), bool); cloth = np.zeros((h, w), bool)
    rep = collections.Counter()
    for g in groups:
        z = lab == g['id'] + 1
        d = dec[str(g['id'])]; mc = g['cls']
        D = d['decision']
        if mc != 'metal' and D in ('metal', 'metal_all', 'split'):
            D = 'hi'                              # metal is impossible on a non-metal MTD (gate) -> hi dielectric
        sub = d.get('sub') or {'dull': 'dull', 'cloth': 'cloth', 'wet': 'wet', 'skin': 'skin'}.get(mc, 'leather')
        bd[z] = b_for(sub, mc)
        if D == 'metal':
            G[z] = Gq[z]
        elif D == 'metal_all':
            G[z] = 1.0
        elif D == 'split':
            m = texel_split(z, P, Rq, Sat, pmet)
            G[m] = 1.0; rep['split_metal_px'] += int(m.sum())
        elif D == 'hi':
            hi[z] = True
        elif D == 'diel':
            if sub == 'gem': gem[z] = True
            if sub == 'cloth': cloth[z] = True
        rep[D] += 1
        # PTDE-bright grey details on non-metal groups (armor rule)
        if mc != 'metal' and D == 'diel' and P is not None and sub != 'gem':
            pm = float(np.median(P[z])) if z.any() else 0
            cand = z & (P > max(0.22, 2.2 * pm)) & (Sat < 0.3)
            cand = ND.binary_opening(cand, iterations=1)
            l2, n2 = ND.label(cand)
            if n2:
                s2 = ND.sum(np.ones(cand.shape), l2, range(1, n2 + 1))
                ok = np.isin(l2, [j + 1 for j in range(n2) if 12 <= s2[j] <= 0.15 * z.sum()])
                hi |= ok; rep['detail_px'] += int(ok.sum())
    R = Rq.copy()
    R[cloth] = np.maximum(R[cloth], CLOTH_R_MIN)
    if P is not None:
        t = np.clip(P / PTDE_REF, 0.05, 1.5)
        diel = G < 0.5
        bd = np.where(diel & ~gem, np.minimum(bd * t, 1.0), bd)
        rough_up = np.clip(1.0 - P / PTDE_REF, 0.0, 1.0)
        R = np.where(diel & ~hi & ~gem, R + (ROUGH_MAX - R) * rough_up, R)
    R[hi] = np.minimum(R[hi], HI_DIEL_R); bd[hi] = 1.0
    R[gem] = np.minimum(R[gem], GEM_R)
    bm = P if P is not None else np.full((h, w), 1 / 3.0, np.float32)
    B = G * bm + (1 - G) * bd
    if covered.any():
        idx = ND.distance_transform_edt(~covered, return_distances=False, return_indices=True)
        R, G, B = (a[idx[0], idx[1]] for a in (R, G, B))
    rgba = (np.clip(np.stack([R, G, B, np.ones_like(R)], -1), 0, 1) * 255 + 0.5).astype(np.uint8)
    st = dict(archive=arch, albedo=alb, size=[w, h], vanilla_size=list(V.shape[1::-1]), from_orig=from_orig, ptde_corr=corr,
              ptde=P is not None, metal_frac=float((G[covered] >= .5).mean()), old_metal_frac=float((Gq[covered] >= .5).mean()),
              hi_frac=float(hi[covered].mean()), **dict(rep))
    return rgba, A, V, st


def preview(name, A, V, rgba, live, path, size=256):
    h, w = A.shape[:2]; s = size / max(w, h); sz = (max(1, int(w * s)), max(1, int(h * s)))
    tl = [A[..., :3], V[..., 1], rgba[..., 1], V[..., 2], rgba[..., 2], V[..., 0], rgba[..., 0]]
    if live is not None: tl += [live[..., 1], live[..., 2]]
    o = Image.new('RGB', (sz[0] * len(tl) + 4 * len(tl), sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s alb | G van | G new | B van | B new | R van | R new | G live | B live' % name, fill=(255, 255, 0))
    for i, t in enumerate(tl): o.paste(Image.fromarray(t).convert('RGB').resize(sz), (i * (sz[0] + 4), 14))
    o.save(path)


def one(args):
    alb, row, dec, pmet, enc = args
    try:
        rgba, A, V, st = build(alb, row, dec, pmet)
    except Exception as e:
        import traceback
        return alb, dict(error=traceback.format_exc())
    png = os.path.join(OUT, row['spec'] + '.png')
    Image.fromarray(rgba, 'RGBA').save(png)
    texs, _, _ = albedo_rows(row['archive'])
    live = decode(texs[row['spec']]['dds']) if row['spec'] in texs else None
    preview(row['spec'], A, V, rgba, live, os.path.join(PREV, row['spec'] + '.png'))
    if enc:
      try:
        if any(m.startswith(KEEP_BC1_MTD) for m in row['mtds']):
            st['format'] = 'BC1'
            st['bc1_err'] = encode_bc1(png, os.path.join(OUT, row['spec'] + '.dds'), rgba.shape[1], rgba.shape[0], rgba)
        else:
            st['format'] = 'BC7'
            st['bc7_err'] = encode(png, os.path.join(OUT, row['spec'] + '.dds'), rgba.shape[1], rgba.shape[0], rgba)
      except Exception:
        import traceback
        st['error'] = 'encode: ' + traceback.format_exc()
        p = os.path.join(OUT, row['spec'] + '.dds')
        if os.path.exists(p): os.remove(p)
    return alb, st


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); ap.add_argument('--no-encode', action='store_true')
    ap.add_argument('-j', type=int, default=10)
    a = ap.parse_args()
    rows = {r['albedo']: r for r in json.load(open(os.path.join(WORK, 'wp', 'islands.json'))) if 'groups' in r and not r['dup']}
    decs = json.load(open(os.path.join(WORK, 'wp', 'decisions.json')))
    jobs, skipped = [], {}
    for alb, r in sorted(rows.items()):
        if a.only and not any(o in alb for o in a.only): continue
        jobs.append((alb, r, decs[alb]['decisions'], decs[alb]['metal_ptde_ref'], not a.no_encode))
    from multiprocessing import Pool
    rep = {}
    with Pool(a.j) as p:
        for alb, st in p.imap_unordered(one, jobs):
            rep[rows[alb]['spec']] = st
            print(alb, 'ERROR' if 'error' in st else '', st.get('error', '')[-300:], flush=True)
    path = os.path.join(WORK, 'wp', 'spec_report.json')
    prev = json.load(open(path)) if os.path.exists(path) and a.only else {}
    prev.update(rep); prev['_skipped'] = skipped
    json.dump(prev, open(path, 'w'), indent=1)
    print('built', sum('error' not in v for v in rep.values()), 'errors', sum('error' in v for v in rep.values()), 'skipped', skipped)
