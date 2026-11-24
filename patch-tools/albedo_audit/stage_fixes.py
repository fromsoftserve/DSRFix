"""Staging for the albedo-audit recommendations. Writes ONLY under albedo_audit/staging/; never the game folder.

    py -3 stage_fixes.py              dry run (default): print the plan, write nothing
    py -3 stage_fixes.py --run        write full-resolution PNGs (+ plan.json) into staging/
    py -3 stage_fixes.py --run --dds  also encode DDS with nvcompress (BC1 for packed spec, BC7 for albedo)

Fixes (see ../albedo-audit.md, "Recommendations"):
  demetal   packed spec maps whose metal texels get F0 < 0.2 from a dark PTDE albedo (rust, gold, torches,
            grilles ...): G -> 0 and B -> 0.2 (f0 0.04) on those texels, so they shade as dielectric with their
            diffuse back instead of near-black metal. R (roughness) and A untouched.
  refclamp  dielectric texels with bright albedo (lin > 0.5) and B > 0.4: B -> 0.2 (lava, stained glass).
  swapgain  (off unless --swapgain; NOT recommended) albedos used ONLY by materials the _Spec -> M[DB]* swap moved
            from QLOC's DiffuseMapColorPower 0.5 to 0.6. PTDE used 0.6 on those materials (PTDE FLVER check: median
            gain vs PTDE 1.0), so the swap restored PTDE's response; this only reproduces QLOC vanilla.
  rescale   albedos that are the same picture as PTDE (corr > 0.8) but > 1.25x brighter in linear at a matched mip
            (mostly RC4 upscales: m10_wall_stone, m10_01_cliff_01, m10_rust ...): RGB x (PTDE lin / DSR lin)^(1/2.2),
            i.e. back to PTDE's mean. Same-name RC4 variants with a different picture are listed, not rescaled.
Repacking into tpfbdt archives is a separate, later step (not done here).
"""
import sys, os, json, struct, subprocess, collections
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import albedo_audit as X          # noqa: E402  (read-only helpers)

STAGING = os.path.join(HERE, 'staging')
NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
RUN = '--run' in sys.argv
DDS = '--dds' in sys.argv
SWAP_SCALE = 0.5 / 0.6


def out_path(*parts):
    p = os.path.abspath(os.path.join(STAGING, *parts))
    assert p.startswith(os.path.abspath(STAGING) + os.sep), p
    return p


def full_decode(dds):
    w, h = X.dds_dims(dds)
    return X.A.decode(dds, max(w, h))


def save(img, rel_png, fmt):
    p = out_path(rel_png)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').save(p)
    if DDS and os.path.exists(NVCOMPRESS):
        subprocess.run([NVCOMPRESS, '-silent', '-' + fmt, p, p[:-4] + '.dds'], check=True)
    return p


def plan():
    E = [r for r in X.jload('energy.json') if r.get('status') == 'ok']
    M = X.jload('mats.json')['mats']
    acts = collections.OrderedDict()
    for r in E:
        if r.get('kind') == 'packed' and r.get('metal_frac', 0) > 0.05 and r.get('dim_metal_frac', 0) > 0.5:
            acts.setdefault(('demetal', r['spec'].lower(), r['spec_arc']), dict(fix='demetal', tex=r['spec'], arc=r['spec_arc'],
                                                                               alb=r['alb'], alb_arc=r['alb_arc'], slots=0))['slots'] += r['slots']
        if r.get('kind') == 'packed' and r.get('hot_diel_frac', 0) > 0.02:
            acts.setdefault(('refclamp', r['spec'].lower(), r['spec_arc']), dict(fix='refclamp', tex=r['spec'], arc=r['spec_arc'],
                                                                                alb=r['alb'], alb_arc=r['alb_arc'], slots=0))['slots'] += r['slots']
    # swapgain: albedos whose every user is a material the _Spec swap moved from DifMul 0.5 to 0.6
    live, van, pt = X.load_mtd_sets(X.Ptde())
    old = {}
    msa = os.path.join(X.MOD, 'map-spec-audit.json')
    for sw in json.load(open(msa, encoding='utf8')).get('swaps', []):
        old[(sw['file'].lower(), sw['mat'])] = sw['old']
    rp = os.path.join(X.MRP, 'work', 'specaudit', 'rows.json')
    if os.path.exists(rp):
        for rw in json.load(open(rp, encoding='utf8'))['rows']:
            if rw['src'] in ('map', 'hand'):
                old.setdefault((rw['file'].lower(), rw['mat']), rw['old'])

    def difp(name):
        c = X.mul_cols(live.get(name.lower()) or van.get(name.lower()))
        return round(float(np.dot(c['dif'], X.LUM)), 3) if c else None
    users = collections.defaultdict(lambda: [0, 0])
    for m in M:
        n = m['tex'].get('g_Diffuse')
        if not n:
            continue
        u = users[n.lower()]
        u[0] += 1
        o = old.get((m['file'].lower(), m['i']))
        if o and difp(o) == 0.5 and difp(m['mtd']) == 0.6:
            u[1] += 1
    P = X.jload('port.json')
    seen = set()
    for k, x in P.items():
        if 'dsr' not in x or 'ptde' not in x or x['ptde']['lin'] < 0.003:
            continue
        r = x['dsr']['lin'] / x['ptde']['lin']
        key = (x['name'].lower(), x['arc'])
        if r > 1.25 and (x.get('corr') or 0) > 0.8 and key not in seen:
            seen.add(key)
            acts[('rescale',) + key] = dict(fix='rescale', tex=x['name'], arc=x['arc'], slots=0, ratio=round(r, 3),
                                            scale=round((1 / r) ** (1 / 2.2), 4), rc4=x.get('rc4'))
    for n, (tot, sw) in sorted(users.items()):
        if '--swapgain' in sys.argv and sw and sw == tot:
            acts[('swapgain', n, '')] = dict(fix='swapgain', tex=n, arc=None, slots=tot)
    return list(acts.values())


def main():
    acts = plan()
    print('%s: %d actions' % ('RUN' if RUN else 'DRY RUN', len(acts)), collections.Counter(a['fix'] for a in acts))
    if not RUN:
        for a in acts:
            print('  ', a['fix'], a['tex'], a.get('arc'), 'slots', a['slots'], 'x%.3f' % a['scale'] if 'scale' in a else '')
        return
    ptde = X.Ptde()
    MM = X.jload('mats.json')
    idx = X.build_index(ptde, MM['blocks'], MM['areas'])
    done = []
    for a in acts:
        srcs = [s for s in idx.get(a['tex'].lower(), []) if s['tree'] == 'live' and (a['arc'] is None or s['arc'] == a['arc'])]
        if not srcs:
            print('missing', a['tex']); continue
        fb, dds = X.load_dds(ptde, srcs[0], a['tex'])
        img = full_decode(dds)
        if a['fix'] in ('demetal', 'refclamp'):
            asrc = [s for s in idx.get(a['alb'].lower(), []) if s['tree'] == 'live' and s['arc'] == a['alb_arc']]
            alb = X.decode_to(X.load_dds(ptde, asrc[0], a['alb'])[1], img.shape[1], img.shape[0])
            lin = np.power(np.clip(alb[..., :3], 0, 1), 2.2) @ X.LUM
            if a['fix'] == 'demetal':
                sel = (img[..., 1] > 0.15) & (lin < 0.2)
                img[..., 1] = np.where(sel, 0, img[..., 1]); img[..., 2] = np.where(sel, 0.2, img[..., 2])
            else:
                sel = (img[..., 1] <= 0.5) & (img[..., 2] > 0.4) & (lin > 0.5)
                img[..., 2] = np.where(sel, 0.2, img[..., 2])
            a['texels_changed'] = float(sel.mean())
            p = save(img, os.path.join(a['fix'], a['tex'] + '.png'), 'bc1')
        elif a['fix'] == 'rescale':
            img[..., :3] *= a['scale']
            p = save(img, os.path.join('rescale', a['tex'] + '.png'), 'bc7')
        else:
            img[..., :3] *= SWAP_SCALE
            p = save(img, os.path.join('swapgain', a['tex'] + '.png'), 'bc7')
        a['out'] = os.path.relpath(p, HERE)
        done.append(a)
    json.dump(done, open(out_path('plan.json'), 'w'), indent=1)
    print('staged', len(done), '->', STAGING)


if __name__ == '__main__':
    main()
