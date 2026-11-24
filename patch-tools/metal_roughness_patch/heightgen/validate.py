"""Validation of generated depth against the real map `_h` files (surfaces that ship `_n` + `_h`).

  py -3 validate.py cache            decode every pair to <=512 px (box), cache npz in work/mapheight/val/
  py -3 validate.py sweep            sign check (4 combos) + hp / tilt grid -> val/sweep.json
  py -3 validate.py report [--hp H --tilt T]   per-pair corr, contrast/anchor fit, flatness -> val/report.json
"""
import argparse, collections, json, os, sys
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import archives as A  # noqa: E402
import decode as D  # noqa: E402
import integrate as I  # noqa: E402

WORK = os.path.join(A.MRP, 'work', 'mapheight')
VAL = os.path.join(WORK, 'heights', 'val')
SCAN = os.path.join(WORK, 'heights', 'scan.json')
CAP = 512


def box(a, w, h):
    if a.shape == (h, w):
        return a.astype(np.float32)
    return np.asarray(Image.fromarray(a.astype(np.float32), 'F').resize((w, h), Image.BOX)).astype(np.float32)


def load_dds(base):
    r = json.load(open(SCAN))['recs'][base]
    idx = A.index()[base]
    hp, i, sz, off = idx[0]
    _, texs = A.read_tpf(hp, off, sz)
    return texs[0]['dds'], r


def tiles(g):
    inner = (np.abs(np.diff(g, axis=0)).mean() + np.abs(np.diff(g, axis=1)).mean()) / 2 + 1e-6
    seam = (np.abs(g[0] - g[-1]).mean() + np.abs(g[:, 0] - g[:, -1]).mean()) / 2
    return bool(seam / inner < 2.5)


def stage_cache(a):
    os.makedirs(VAL, exist_ok=True)
    scan = json.load(open(SCAN))
    R, out = scan['recs'], []
    idx = A.index()
    for p in scan['pairs']:
        rn, rh = R[p + '_n'], R[p + '_h']
        fn = os.path.join(VAL, p + '.npz')
        info = dict(base=p, n_fmt=rn['fmt'], h_fmt=rh['fmt'], n_size=[rn['w'], rn['h']], h_size=[rh['w'], rh['h']],
                    h_mips=rh['mips'], same_archive=bool(set(rn['arch']) & set(rh['arch'])))
        if rh['fmt'] == 'RGB32' or rh['mips'] == 1:
            info['drop'] = 'real _h is %s single-mip' % rh['fmt']
            out.append(info); continue
        if not os.path.exists(fn):
            try:
                hpn, _, szn, offn = idx[p + '_n'][0]
                hph, _, szh, offh = idx[p + '_h'][0]
                ndds = A.read_tpf(hpn, offn, szn)[1][0]['dds']
                hdds = A.read_tpf(hph, offh, szh)[1][0]['dds']
                x, y, z, fmt = D.decode_normal(ndds)
                dep = D.decode_height(hdds)
                w = min(CAP, rn['w'], rh['w']); h = int(round(w * min(rn['h'] / rn['w'], rh['h'] / rh['w'])))
                hbx = box(x, w, h); hby = box(y, w, h)
                l = np.sqrt(hbx ** 2 + hby ** 2)
                s = np.minimum(1, 0.999 / np.maximum(l, 1e-6))
                hbx, hby = hbx * s, hby * s
                np.savez_compressed(fn, x=hbx, y=hby, d=box(dep, w, h), zstd=float(z.std()), fmt=fmt,
                                    bc1_blue_err=bc1_blue_check(ndds) if fmt == 'BC1' else -1.0)
            except Exception as e:
                info['drop'] = 'read error %r' % e
                out.append(info); continue
        dd = np.load(fn)['d']
        info['real_std'] = float(dd.std())
        if dd.std() < 0.01:
            info['drop'] = 'real _h near-constant (std %.4f)' % dd.std()
        out.append(info)
        print(p, info.get('drop', ''), flush=True)
    json.dump(out, open(os.path.join(VAL, 'pairs.json'), 'w'), indent=1)
    print(len(out), 'pairs,', sum('drop' not in o for o in out), 'usable')


def bc1_blue_check(dds):
    px = D.decode_rgba(dds)
    x, y = px[..., 0] * 2 - 1, px[..., 1] * 2 - 1
    zr = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))
    return float(np.abs(px[..., 2] * 2 - 1 - zr).mean())


def usable():
    P = json.load(open(os.path.join(VAL, 'pairs.json')))
    for info in P:
        if 'drop' in info:
            continue
        z = np.load(os.path.join(VAL, info['base'] + '.npz'))
        yield info, z


def gen_height(x, y, sx=1, sy=1, hp=0.5, tilt=0.0, zmin=0.25, lp=0.0):
    z = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))
    p, q = I.gradients(x, y, z, sx, sy, zmin)
    hgt = I.frankot_chellappa(p, q, hp=hp, lowfreq_gamma=tilt)
    if lp > 0:
        hgt = I.lowpass(hgt, lp)
    return hgt, p, q


def corr(a, b):
    a = a.ravel() - a.mean(); b = b.ravel() - b.mean()
    return float((a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-12))


def stage_sweep(a):
    data = list(usable())
    res = dict(signs={}, grid={})
    per_tex_best = collections.Counter()
    for info, z in data:
        x, y, real = z['x'], z['y'], 1 - z['d']  # real height = 1 - depth
        cs = {}
        for sx in (1, -1):
            for sy in (1, -1):
                cs['%+d%+d' % (sx, sy)] = corr(gen_height(x, y, sx, sy)[0], real)
        res['signs'][info['base']] = dict(fmt=str(z['fmt']), **cs)
        per_tex_best[max(cs, key=cs.get)] += 1
    res['sign_best_count'] = dict(per_tex_best)
    for hp in (0, 1.0, 0.5, 0.25, 0.125, 0.0625):
        for tilt in (0.0, 0.25, 0.5):
            cc = [corr(gen_height(z['x'], z['y'], hp=hp, tilt=tilt)[0], 1 - z['d']) for _, z in data]
            res['grid']['hp%g_tilt%g' % (hp, tilt)] = dict(mean=float(np.mean(cc)), median=float(np.median(cc)))
            print('hp %-6g tilt %-4g mean corr %.3f median %.3f' % (hp, tilt, np.mean(cc), np.median(cc)), flush=True)
    print('sign best per texture', dict(per_tex_best))
    json.dump(res, open(os.path.join(VAL, 'sweep.json'), 'w'), indent=1)


def stage_report(a):
    rows = []
    for info, z in usable():
        x, y, d = z['x'], z['y'], z['d']
        hgt, p, q = gen_height(x, y, hp=a.hp, tilt=a.tilt, lp=a.lp)
        W = max(hgt.shape)
        top = np.percentile(hgt, 99)
        rel = (top - hgt) / W                                   # depth in texture-widths, unscaled
        fl = I.flatness(p, q, hgt)
        c = corr(hgt, 1 - d)
        lpc = {str(sg): corr(I.lowpass(hgt, sg), 1 - d) for sg in (0.5, 1, 2, 4)}
        rows.append(dict(info, fmt=str(z['fmt']), corr=c, abs_corr=abs(c), inverted_real=c < -0.3, lp_corr=lpc, tiles=tiles(x + y),
                         real=dict(p1=float(np.percentile(d, 1)), p50=float(np.percentile(d, 50)), p99=float(np.percentile(d, 99)),
                                   mean=float(d.mean()), grad_rms=grad_rms(d)),
                         gen_rel=dict(p50=float(np.percentile(rel, 50)), p99=float(np.percentile(rel, 99)), mean=float(rel.mean())),
                         flat=fl, gen_grad=grad_rms(rel * (np.percentile(d, 99) - np.percentile(d, 1)) / max(np.percentile(rel, 99) - np.percentile(rel, 1), 1e-9)), bc1_blue_err=float(z['bc1_blue_err'])))
    # contrast model A: depth = gain * relief/size (one global gain); model B: per-texture stretch to a fixed range
    rr = np.array([r['real']['p99'] - r['real']['p1'] for r in rows])
    gg = np.array([r['gen_rel']['p99'] for r in rows])
    gain = float(np.median(rr / np.maximum(gg, 1e-6)))
    errA = np.abs(np.log(np.maximum(gain * gg, 1e-4) / np.maximum(rr, 1e-4)))
    fixed = float(np.median(rr))
    errB = np.abs(np.log(fixed / np.maximum(rr, 1e-4)))
    summ = dict(hp=a.hp, tilt=a.tilt, lp=a.lp, n=len(rows), gain=gain, fixed_range=fixed,
                logerr_gain_model=float(np.median(errA)), logerr_fixed_model=float(np.median(errB)),
                range_corr_gen_vs_real=corr(np.log(gg + 1e-6), np.log(rr + 1e-6)),
                real_p1_median=float(np.median([r['real']['p1'] for r in rows])),
                real_p50_median=float(np.median([r['real']['p50'] for r in rows])),
                real_mean_median=float(np.median([r['real']['mean'] for r in rows])),
                real_p99_median=float(np.median([r['real']['p99'] for r in rows])),
                real_range_pct=[float(np.percentile(rr, q)) for q in (10, 25, 50, 75, 90)])
    summ['inverted_real'] = sorted(r['base'] for r in rows if r['inverted_real'])
    good = [r for r in rows if not r['inverted_real']]
    summ['lp_corr_mean_noninverted'] = {k: float(np.mean([r['lp_corr'][k] for r in good])) for k in good[0]['lp_corr']}
    summ['corr_mean_noninverted'] = float(np.mean([r['corr'] for r in good]))
    summ['abs_corr_mean_all'] = float(np.mean([r['abs_corr'] for r in rows]))
    summ['gen_grad_rms_over_real'] = float(np.median([r['gen_grad'] / max(r['real']['grad_rms'], 1e-6) for r in rows]))
    byfmt = collections.defaultdict(list)
    for r in rows:
        byfmt[r['fmt']].append(r['corr'])
    summ['by_fmt'] = {k: dict(n=len(v), mean=float(np.mean(v)), median=float(np.median(v)), neg=int(sum(c < 0 for c in v)))
                      for k, v in byfmt.items()}
    for t in (True, False):
        v = [r['corr'] for r in rows if r['tiles'] == t]
        summ['tiles_%s' % t] = dict(n=len(v), mean=float(np.mean(v)) if v else None)
    json.dump(dict(summary=summ, rows=rows), open(os.path.join(VAL, 'report%s.json' % a.tag), 'w'), indent=1)
    print(json.dumps(summ, indent=1))
    for r in sorted(rows, key=lambda r: r['corr'])[:12]:
        print('low  %-36s corr %.3f fmt %s tiles %s real std %.3f flat %.3f same_arch %s' % (
            r['base'], r['corr'], r['fmt'], r['tiles'], r['real_std'], r['flat']['score'], r['same_archive']))


def stage_final(a):
    """Chosen defaults (gen.DEFAULTS) end to end on every usable pair, incl. BC1 encode/decode of the output."""
    import gen, bc1
    P = gen.DEFAULTS
    cen = {}
    try:
        for dp in json.load(open(gen.CENSUS, encoding='utf-8'))['d_pairs']:
            cen[dp['normal'].lower()[:-2]] = dp.get('uses', 0)
    except Exception:
        pass
    rows = []
    for info, z in usable():
        x, y, d = z['x'], z['y'], z['d']
        zz = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))
        p, q = I.gradients(x, y, zz, P['sx'], P['sy'], P['zmin'])
        hgt = I.frankot_chellappa(p, q, hp=P['hp'], lowfreq_gamma=P['tilt'])
        fl = I.flatness(p, q, hgt)
        att = float(np.clip(fl['score'] / P['flat_full'], 0, 1))
        dep = I.to_depth(hgt, P['top_pct'], P['deep_pct'], P['deep_value'] * att, P['strength'], P['gamma'])
        h_, w_ = dep.shape
        enc = bc1.decode_red(bc1.write_dds(dep, 1, gen.TEMPLATE_HDR)[128:], w_, h_) / 255
        c = corr(-enc, -d)  # depth vs depth
        rows.append(dict(base=info['base'], fmt=str(z['fmt']), corr=c, uses=cen.get(info['base'], None), flat=fl['score'],
                         skip=fl['score'] < P['flat_skip'], bc1_rmse=float(np.sqrt(((enc - dep) ** 2).mean())),
                         gen=dict(p1=float(np.percentile(enc, 1)), p50=float(np.percentile(enc, 50)), p99=float(np.percentile(enc, 99)), mean=float(enc.mean())),
                         real=dict(p1=float(np.percentile(d, 1)), p50=float(np.percentile(d, 50)), p99=float(np.percentile(d, 99)), mean=float(d.mean())),
                         grad_ratio=grad_rms(enc) / max(grad_rms(d), 1e-6)))
    def S(sel):
        v = [r['corr'] for r in sel]
        return dict(n=len(v), mean=round(float(np.mean(v)), 3), median=round(float(np.median(v)), 3), pos=int(sum(c > 0 for c in v)),
                    gt05=int(sum(c > 0.5 for c in v)), neg_strong=int(sum(c < -0.3 for c in v))) if v else None
    summ = dict(params=P, all=S(rows), used=S([r for r in rows if r['uses']]), unused=S([r for r in rows if r['uses'] == 0]),
                by_fmt={f: S([r for r in rows if r['fmt'] == f]) for f in sorted({r['fmt'] for r in rows})},
                skipped=[r['base'] for r in rows if r['skip']],
                gen_median={k: round(float(np.median([r['gen'][k] for r in rows])), 3) for k in ('p1', 'p50', 'p99', 'mean')},
                real_median={k: round(float(np.median([r['real'][k] for r in rows])), 3) for k in ('p1', 'p50', 'p99', 'mean')},
                grad_ratio_median=round(float(np.median([r['grad_ratio'] for r in rows])), 3),
                bc1_rmse_median=round(float(np.median([r['bc1_rmse'] for r in rows])), 4))
    json.dump(dict(summary=summ, rows=rows), open(os.path.join(VAL, 'final.json'), 'w'), indent=1)
    print(json.dumps(summ, indent=1))


def grad_rms(d):
    gx = np.roll(d, -1, 1) - d; gy = np.roll(d, -1, 0) - d
    return float(np.sqrt((gx * gx + gy * gy).mean()))


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('stage', choices=['cache', 'sweep', 'report', 'final'])
    ap.add_argument('--hp', type=float, default=0.5)
    ap.add_argument('--tilt', type=float, default=0.0)
    ap.add_argument('--lp', type=float, default=0.0)
    ap.add_argument('--tag', default='')
    a = ap.parse_args()
    dict(cache=stage_cache, sweep=stage_sweep, report=stage_report, final=stage_final)[a.stage](a)
