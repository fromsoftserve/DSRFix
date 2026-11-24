"""Weapons lane: per-albedo UV-shell groups with QLOC (vanilla) R/G/B, albedo HSV, PTDE spec grey/chroma.
-> work/wp/islands.json      py -3 wp_islands.py [--only NAME ...]"""
import sys, os, json, struct, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import ptde_tex, sat_val
from build_spec import vanilla_spec
from wp_raster import shell_raster, CLS
from scipy import ndimage as ND

OUTD = os.path.join(WORK, 'wp'); os.makedirs(OUTD, exist_ok=True)
SKIP_CLS = {'ghost'}
SKIP_MTD = ('Ps_Wander_Ghost', 'P[D]', 'C[DN]')


def ptde_aligned2(arch, alb, sn, A):
    """build_spec.ptde_aligned with the material's real spec name. -> (grey HxW, rgb HxWx3, corr) or None."""
    pt = ptde_tex(arch)
    if sn not in pt or alb not in pt:
        return None, None, ('missing', alb in pt, sn in pt)
    h, w = A.shape[:2]
    pa = np.asarray(Image.fromarray(decode(pt[alb])[..., :3]).convert('L').resize((w, h), Image.BILINEAR), np.float32)
    da = A[..., :3].astype(np.float32).mean(-1)
    c = float(np.corrcoef(pa[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ctl = float(np.corrcoef(np.roll(pa, w // 8, 1)[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ok = (c >= 0.55 and c - ctl >= 0.15) or (c >= 0.35 and c - ctl >= 0.25)
    if not ok:
        return None, None, (round(c, 3), round(ctl, 3))
    rgb = np.asarray(Image.fromarray(decode(pt[sn])[..., :3]).resize((w, h), Image.BICUBIC), np.float32) / 255
    return rgb.mean(-1), rgb, (round(c, 3), round(ctl, 3))


def hue(rgb):
    r, g, b = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    mx = rgb.max(-1); mn = rgb.min(-1); d = np.maximum(mx - mn, 1e-6)
    h = np.where(mx == r, ((g - b) / d) % 6, np.where(mx == g, (b - r) / d + 2, (r - g) / d + 4))
    return h * 60.0


def albedo_rows(arch):
    texs, flv = load_archive(os.path.join(PARTS, arch))
    fls = [F.Flver(d) for n, d in flv]
    out = {}
    for fl in fls:
        mt = mat_textures(fl)
        for i, m in enumerate(mt):
            dn = m.get('g_Diffuse')
            if dn in texs:
                out.setdefault(dn, dict(spec=m.get('g_Specular'), normal=m.get('g_Bumpmap'), mtds=set()))
                out[dn]['mtds'].add(fl.materials[i]['mtd'].split(S.SEP)[-1])
    return texs, fls, out


def analyse(arch, only=None):
    texs, fls, rows = albedo_rows(arch)
    res = []
    for dn, info in sorted(rows.items()):
        if only and not any(o in dn for o in only): continue
        sn, nn = info['spec'], info['normal']
        r = dict(archive=arch, albedo=dn, spec=sn, normal=nn, mtds=sorted(info['mtds']))
        if any(any(s in m for s in SKIP_MTD) for m in info['mtds']) and not any('P_' in m and 'Ghost' not in m for m in info['mtds']):
            r['skip'] = 'mtd ' + ','.join(sorted(info['mtds'])); res.append(r); continue
        if sn not in texs:
            r['skip'] = 'no spec in archive'; res.append(r); continue
        A = decode(texs[dn]['dds']); H, W = A.shape[:2]
        V, from_orig = vanilla_spec(arch, sn)
        r.update(size=[W, H], spec_size=list(V.shape[1::-1]), spec_from_orig=from_orig,
                 spec_fmt_live=texs[sn]['format'],
                 normal_size=list(struct.unpack_from('<II', texs[nn]['dds'], 12))[::-1] if nn in texs else None)
        up = lambda ch: np.asarray(Image.fromarray(V[..., ch]).resize((W, H), Image.BICUBIC), np.float32) / 255
        Rq, Gq, Bq = up(0), up(1), up(2)
        P, Prgb, corr = ptde_aligned2(arch, dn, sn, A)
        r['ptde_corr'] = corr; r['ptde'] = P is not None
        rgb = A[..., :3].astype(np.float32) / 255
        Sat, Val = sat_val(rgb); Hu = hue(rgb)
        lab, cls, groups = shell_raster(fls, dn, W, H)
        r['coverage'] = float((lab > 0).mean())
        cov = lab > 0
        ref = float(np.percentile(P[cov], 90)) if P is not None and cov.any() else None
        r['ptde_ref90'] = ref
        if P is not None and cov.any():
            r['ptde_p50'] = float(np.percentile(P[cov], 50))
        for g in groups:
            z = lab == g['id'] + 1
            ze = ND.binary_erosion(z, iterations=1)
            if ze.sum() < 0.5 * z.sum() or ze.sum() < 12: ze = z
            n = int(ze.sum())
            sat_m = Sat[ze] > 0.15
            g.update(area=float(z.mean()), cx=float(np.nonzero(z)[1].mean() / W), cy=float(np.nonzero(z)[0].mean() / H),
                     g=float(np.median(Gq[ze])), g_frac=float((Gq[ze] >= .5).mean()), r=float(np.median(Rq[ze])),
                     b=float(np.median(Bq[ze])), sat=float(np.median(Sat[ze])), val=float(np.median(Val[ze])),
                     hue=float(np.median(Hu[ze][sat_m])) if sat_m.sum() > 8 else None,
                     sat_frac=float(sat_m.mean()), n=n)
            if P is not None:
                pz = P[ze]
                g.update(p=float(np.median(pz)), p75=float(np.percentile(pz, 75)), p25=float(np.percentile(pz, 25)),
                         p_rel=float(np.median(pz) / max(ref, 1e-3)),
                         p_chroma=float(np.median(Prgb[ze].max(-1) - Prgb[ze].min(-1))))
                # bimodality of PTDE inside the group (blade+grip painted on one shell)
                hi = pz > 0.6 * ref; lo = pz < 0.25 * ref
                g['p_hi_frac'] = float(hi.mean()); g['p_lo_frac'] = float(lo.mean())
        r['groups'] = groups
        res.append(r)
    return res


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); a = ap.parse_args()
    files = sorted(f for f in os.listdir(PARTS) if f.startswith('WP_') and f.endswith('.partsbnd.dcx'))
    from multiprocessing import Pool
    from functools import partial
    with Pool(12) as p:
        res = p.map(partial(analyse, only=a.only), files, chunksize=2)
    out = [r for rr in res for r in rr]
    # 0652_L lives in two archives: keep both rows, mark the second as dup
    seen = set()
    for r in out:
        r['dup'] = r['albedo'] in seen; seen.add(r['albedo'])
    json.dump(out, open(os.path.join(OUTD, 'islands.json'), 'w'), indent=0)
    ok = [r for r in out if 'groups' in r and not r['dup']]
    print('albedos', len(out), 'analysed', len(ok), 'skipped', sum('skip' in r for r in out),
          'no PTDE', sum(not r['ptde'] for r in ok), 'low coverage', [r['albedo'] for r in ok if r['coverage'] < 0.2])
