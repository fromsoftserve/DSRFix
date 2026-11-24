"""PTDE albedo for everything (2026-11-24, user: "PTDE albedo always matched ... for everything").
Method (proven on Ornstein, chr_albedo_fix.scale_to): per-channel gain on the live albedo so its masked sRGB mean equals
the PTDE texture of the same name. Live detail / resolution / format / mips kept. Only when the PTDE texture is the
same picture (luma corr >= CORR_MIN at a common small size).
    py -3 ptde_albedo_all.py audit     -> work/albedo_all.json + summary (read-only)
    py -3 ptde_albedo_all.py build     re-encodes the textures that need a gain -> work/albedo_all/<key>.dds
    py -3 ptde_albedo_all.py stage     -> staged_albedo/ (generic manifest; install_lanes.py install albedo)
"""
import sys, os, re, json, glob, hashlib, tempfile
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ.setdefault('AS_RUN', 'fleet')
from common import *
import build_spec as BS
import chr_common as CC
MOD = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(MOD, 'albedo_audit'))
import firelink_stage as F   # noqa: E402
import albedo_audit as X     # noqa: E402

REP = os.path.join(WORK, 'albedo_all.json')
OUTD = os.path.join(WORK, 'albedo_all'); os.makedirs(OUTD, exist_ok=True)
NOT_ALB = re.compile(r'_(n|s|t|h|e)$')
CORR_MIN = 0.6
TOL = 0.04          # every channel gain within 4 % -> already matched
G_MIN, G_MAX = 0.3, 3.0
md5 = lambda b: hashlib.md5(b).hexdigest()


def corr(a, b):
    la, lb = a[..., :3] @ X.LUM, b[..., :3] @ X.LUM
    return float(np.corrcoef(la.ravel(), lb.ravel())[0, 1])


def measure(dds, ref):
    w, h = F.common(dds, ref)
    w, h = max(4, w), max(4, h)
    D, P = F.small(dds, w, h), F.small(ref, w, h)
    m = X.alpha_mask(D) & X.alpha_mask(P)
    g = P[..., :3][m].mean(0) / np.maximum(D[..., :3][m].mean(0), 1e-3)
    clip = float(((D[..., :3][m] * np.clip(g, G_MIN, G_MAX)) >= 254.5 / 255).mean())
    return dict(corr=round(corr(D, P), 3), gain=[round(float(x), 3) for x in g], clip=round(clip, 4),
                live_mean=round(float((D[..., :3][m] @ X.LUM).mean()), 3), ptde_mean=round(float((P[..., :3][m] @ X.LUM).mean()), 3),
                fmt=F.dds_layout(dds)[0], dims=list(X.dds_dims(dds)))


def audit_parts(f):
    out = []
    try:
        texs, _ = load_archive(os.path.join(PARTS, f))
        pt = BS.ptde_tex(f)
    except Exception as e:
        return [dict(kind='parts', file=f, error=repr(e))]
    for n, t in texs.items():
        if NOT_ALB.search(n):
            continue
        r = dict(kind='parts', file=f, tex=n, md5=md5(t['dds']))
        if n not in pt:
            r['skip'] = 'no PTDE'
        else:
            try:
                r.update(measure(t['dds'], pt[n]))
            except Exception as e:
                r['error'] = repr(e)
        out.append(r)
    return out


def audit_chr(stem):
    out = []
    try:
        texs, _ = CC.load_chr(stem)
        pt = CC.ptde_chr(stem)
    except Exception as e:
        return [dict(kind='chr', file=stem, error=repr(e))]
    for n, t in texs.items():
        if NOT_ALB.search(n):
            continue
        r = dict(kind='chr', file=stem, tex=n, md5=md5(t['dds']))
        if n not in pt:
            r['skip'] = 'no PTDE'
        else:
            try:
                r.update(measure(t['dds'], pt[n]))
            except Exception as e:
                r['error'] = repr(e)
        out.append(r)
    return out


def _job(a):
    return audit_parts(a[1]) if a[0] == 'parts' else audit_chr(a[1])


def decide(r):
    if 'gain' not in r: return r.get('skip') or 'error'
    if r['corr'] < CORR_MIN: return 'different picture'
    if r['fmt'] not in ('BC7', 'DXT1'): return 'format ' + r['fmt']
    if all(abs(g - 1) <= TOL for g in r['gain']): return 'matched'
    return 'gain'


def audit():
    jobs = [('parts', f) for f in sorted(os.listdir(PARTS)) if f.endswith('.partsbnd.dcx')] + [('chr', s) for s in CC.chr_stems()]
    rows = []
    with Pool(6) as p:
        for i, rs in enumerate(p.imap_unordered(_job, jobs, chunksize=4)):
            rows += rs
            if i % 200 == 0: print(i, '/', len(jobs), flush=True)
    for r in rows: r['decision'] = decide(r)
    json.dump(rows, open(REP, 'w'), indent=0)
    import collections
    for k in ('parts', 'chr'):
        rr = [r for r in rows if r['kind'] == k]
        print(k, collections.Counter(r['decision'] for r in rr))
        gl = [np.mean(r['gain']) for r in rr if r['decision'] == 'gain']
        if gl: print('   gain mean p10/50/90', np.percentile(gl, [10, 50, 90]).round(2), ' unique textures', len({r['md5'] for r in rr if r['decision'] == 'gain'}),
                     ' clip>1%:', sum(r['clip'] > 0.01 for r in rr if r['decision'] == 'gain'))


if __name__ == '__main__':
    {'audit': audit}[sys.argv[1]]()
