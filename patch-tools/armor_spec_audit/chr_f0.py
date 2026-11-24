"""Measure dielectric F0 per MTD from the ENCODED packed chr spec maps (B * 0.2 * SpcPow on G < 0.5 texels of each
binder's UV raster), pooled over the fleet. Compares two container sets (default: live = installed batch vs
staged_chr). Also reports median roughness on dielectric texels.

    py -3 chr_f0.py [--a live|orig|staged] [--b live|orig|staged]  -> work/chr/f0_<a>_vs_<b>.json + table
"""
import sys, os, json, argparse, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *
from chr_common import _tpf_replace  # noqa
from islands import mat_mask
import mtd_params as MP

ROOTS = {'live': CHR, 'orig': ORIG_CHR, 'staged': os.path.join(HERE, 'staged_chr', 'chr')}


def load_from(root, stem):
    bp, dp = (os.path.join(root, stem + e) for e in ('.chrbnd.dcx', '.chrtpfbdt'))
    lb, ld = paths(stem)
    bp = bp if os.path.exists(bp) else lb
    dp = dp if os.path.exists(dp) else ld
    ents = S.bnd3_read(O.dcx_read(open(bp, 'rb').read())[1])
    texs, flvers = {}, []
    for e in ents:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d): texs[t['name']] = t['dds']
        elif d[:6] == b'FLVER\0':
            flvers.append(d)
        elif d[:4] == b'BHF3' and os.path.exists(dp):
            with open(dp, 'rb') as f:
                for be in bhf3_entries(d):
                    f.seek(be['off'])
                    for t in S.tpf_read(S.maybe_dcx(f.read(be['size']))): texs[t['name']] = t['dds']
    return texs, flvers


def base(m):
    return m.split('[')[0]


def one(args):
    stem, specs, root = args
    texs, flvers = load_from(ROOTS[root], stem)
    low = {n.lower(): n for n in texs}
    f0s, rs = collections.defaultdict(list), collections.defaultdict(list)
    for d in flvers:
        fl = F.Flver(d)
        for mi, m in enumerate(mat_textures(fl)):
            sn = low.get((m.get('g_Specular') or '').lower())
            if sn not in specs: continue
            mtd = fl.materials[mi]['mtd'].replace(S.SEP, '/').split('/')[-1]
            x = decode(texs[sn]).astype(np.float32) / 255
            h, w = x.shape[:2]
            mm = mat_mask(fl, mi, w, h) & (x[..., 1] < 0.5)
            if mm.sum() < 50: continue
            sp = MP.params(mtd)['spc_pow'] or 1.0
            v = x[..., 2][mm] * 0.2 * sp
            step = max(1, v.size // 4000)
            f0s[base(mtd)] += v[::step].tolist(); rs[base(mtd)] += x[..., 0][mm][::step].tolist()
    return f0s, rs


def measure(root, todo):
    from multiprocessing import Pool
    F0, R = collections.defaultdict(list), collections.defaultdict(list)
    with Pool(6) as p:
        for f, r in p.imap_unordered(one, [(s, sp, root) for s, sp in todo]):
            for k, v in f.items(): F0[k] += v
            for k, v in r.items(): R[k] += v
    return F0, R


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--a', default='live'); ap.add_argument('--b', default='staged')
    a = ap.parse_args()
    rep = json.load(open(os.path.join(CWORK, 'report.json')))
    todo = [(st, {sn for sn, s in x['spec'].items() if s.get('route') == 'packed' and 'why' not in s}) for st, x in rep.items() if 'spec' in x]
    todo = [t for t in todo if t[1]]
    res = {}
    (fa, ra), (fb, rb) = measure(a.a, todo), measure(a.b, todo)
    print('%-26s %7s | %-8s %-8s | %-8s %-8s | %s' % ('MTD (dielectric texels)', 'n', 'F0 ' + a.a, 'F0 ' + a.b, 'R ' + a.a, 'R ' + a.b, 'target'))
    for k in sorted(fb, key=lambda k: -len(fb[k])):
        if len(fb[k]) < 2000: continue
        med = lambda L: round(float(np.median(L)), 4) if L else None
        res[k] = dict(n=len(fb[k]), f0_a=med(fa.get(k)), f0_b=med(fb[k]), r_a=med(ra.get(k)), r_b=med(rb[k]))
        print('%-26s %7d | %-8s %-8s | %-8s %-8s |' % (k, len(fb[k]), res[k]['f0_a'], res[k]['f0_b'], res[k]['r_a'], res[k]['r_b']))
    json.dump(res, open(os.path.join(CWORK, 'f0_%s_vs_%s.json' % (a.a, a.b)), 'w'), indent=1)
