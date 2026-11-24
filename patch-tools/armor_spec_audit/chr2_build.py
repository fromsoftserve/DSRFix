"""chr fleet: PTDE-style gold/metal highlight rule (ptde_gloss.remap_rough, proven on O&S) on every packed chr spec.
2026-11-24, main-session request. STAGE ONLY -> staged_chr2/. Nothing is installed.

Base = the CURRENT live chr containers (they carry the 11-24 recalibration). Per spec: decode live, R remapped on metal
texels by ptde_gloss (shared module, imported not forked), G/B/A kept, re-encoded in the live format (BC1/BC7, same size,
same mips, same TPF byte). Scope: chr lane report route 'packed' (+ the two c5320 spec-larger-than-albedo maps, worked
at spec size); skip c5270/c5271/c2360 (done by os), grey _Spec maps and the other flagged maps (wf1 MTDs, alpha data,
grey PTDE-style _old maps).

    py -3 chr2_build.py [--jobs 6] [--only c2410 ...]       -> work/chr2/, staged_chr2/, sheets/chr2/
"""
import sys, os, json, argparse, shutil, traceback
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *
import chr_build as CB
import ptde_gloss as PG

W2 = os.path.join(WORK, 'chr2'); STAGE = os.path.join(HERE, 'staged_chr2'); SHEETS = os.path.join(HERE, 'sheets', 'chr2')
SKIP_STEMS = {'c5270', 'c5271', 'c2360'}
EXTRA = {('c5320', 'c5320_WP_A_0913_s'), ('c5320', 'c5320_WP_A_1305_s')}
MIN_DR = 0.5 / 255           # mean |dR| over metal below this -> unchanged, not staged
PREV = 768


def is_boss(stem):
    # DS1 boss block: c52xx-c54xx, DLC c41xx / c45xx, plus Iron Golem / Silver Knight reference (c2320, c2410)
    return stem[1:3] in ('52', '53', '54') or stem[1:3] in ('41', '45') or stem in ('c2320', 'c2410')


def scope():
    rep = json.load(open(os.path.join(CWORK, 'report.json')))
    todo = {}
    for st, x in rep.items():
        if st in SKIP_STEMS: continue
        for sn, v in x.get('spec', {}).items():
            if (v.get('route') == 'packed' and 'why' not in v) or (st, sn) in EXTRA:
                todo.setdefault(st, []).append(sn)
    return todo


def small(a, w):
    h0, w0 = a.shape[:2]; h = max(1, int(h0 * w / w0))
    return np.asarray(Image.fromarray(a).resize((w, h), Image.BILINEAR))


def one(args):
    stem, specs = args
    out = {}
    try:
        live, flvers = load_chr(stem)
        pt = ptde_chr(stem)
        binders = CB.binders_of(flvers, live)
        import collections
        import os_build as OB
        for sn in specs:
            r = out[sn] = {}
            if sn not in live: r['skip'] = 'not in live'; continue
            bs = binders.get(sn, [])
            difs = collections.Counter(b['dif'] for b in bs if b['dif'] and b['dif'] in live)
            if not difs: r['skip'] = 'no albedo'; continue
            alb = difs.most_common(1)[0][0]
            dds0 = live[sn]['dds']; S0 = decode(dds0)
            h, w = S0.shape[:2]
            A = decode(live[alb]['dds'])
            if A.shape[:2] != (h, w): A = np.asarray(Image.fromarray(A).resize((w, h), Image.BICUBIC))
            P, corr = CB.ptde_aligned(pt, alb, sn, A)
            blur = PG.PTDE_BLUR
            if P is not None and sn in pt:
                pw, ph = CB.dds_wh(pt[sn])
                if pw * 2 <= w: blur = 1.5
            S1, st = PG.remap_rough(S0, P, A, ptde_blur=blur)
            r.update(st); r.update(albedo=alb, ptde_corr=corr, ptde_blur=blur, size=[w, h], mtds=sorted({b['mtd'] for b in bs}))
            if 'skipped' in st: continue
            met = S0[..., 1] >= 128
            dR = float(np.abs(S1[..., 0].astype(np.float32) - S0[..., 0])[met].mean() / 255)
            r['dR_metal'] = round(dR, 4)
            if dR < MIN_DR: r['skip'] = 'unchanged'; continue
            kind = CB.fam(dds0)
            alpha = int(S0[..., 3].min()) < 255
            if kind not in ('BC7', 'BC1'): r['skip'] = 'format %s' % kind; continue
            if alpha and kind == 'BC1': r['skip'] = 'BC1 alpha'; continue
            p = os.path.join(W2, 'spec', stem, sn + '.dds'); os.makedirs(os.path.dirname(p), exist_ok=True)
            dds1, err = CB.encode(S1, p, kind, alpha=alpha)
            D1 = decode(dds1)
            assert D1.shape == S0.shape and CB.dds_wh(dds1) == CB.dds_wh(dds0) and dds_mips(dds1) == dds_mips(dds0), sn
            r['enc_err'] = err
            r['GB_mae_vs_live'] = [round(float(np.abs(D1[..., c].astype(int) - S0[..., c]).mean()), 2) for c in (1, 2)]
            r['A_max_diff'] = int(np.abs(D1[..., 3].astype(int) - S0[..., 3]).max())
            r['tpf'] = live[sn]['format']; r['kind'] = kind; r['staged'] = True
            # previews (small): R before/after + lit before/after
            nn = next((b['nrm'] for b in bs if b['nrm'] and b['nrm'] in live), None)
            As, S0s, D1s = small(A, PREV), small(S0, PREV), small(D1, PREV)
            hh, ww = As.shape[:2]
            nx, ny = OB.normal_xy(live[nn]['dds'], ww, hh) if nn else (np.zeros((hh, ww), np.float32),) * 2
            mtd = next((m for m in r['mtds'] if CB.cls_of(m) == 'metal'), r['mtds'][0])
            pd = os.path.join(W2, 'prev', stem); os.makedirs(pd, exist_ok=True)
            row = np.concatenate([np.stack([S0s[..., 0]] * 3, -1), np.stack([D1s[..., 0]] * 3, -1),
                                  OB.render(As, S0s, nx, ny, mtd), OB.render(As, D1s, nx, ny, mtd)], 1)
            Image.fromarray(row.astype(np.uint8)).save(os.path.join(pd, sn + '.png'))
    except Exception:
        out['_error'] = traceback.format_exc()
    return stem, out


def stage(res):
    if os.path.exists(STAGE): shutil.rmtree(STAGE)
    os.makedirs(os.path.join(STAGE, 'chr'))
    man = []
    for stem in sorted(res):
        rep = {sn: (r['tpf'], open(os.path.join(W2, 'spec', stem, sn + '.dds'), 'rb').read())
               for sn, r in res[stem].items() if isinstance(r, dict) and r.get('staged')}
        if not rep: continue
        bp, dp = paths(stem)
        live_md5 = {p: md5(open(p, 'rb').read()) for p in (bp, dp) if os.path.exists(p)}
        files, done = rebuild(stem, rep)
        assert sorted(done) == sorted(rep), (stem, set(rep) - set(done))
        verify(stem, files, rep)
        for p, b in files.items():
            rel = 'chr/' + os.path.basename(p)
            open(os.path.join(STAGE, rel), 'wb').write(b)
            man.append(dict(staged=rel, live=rel, live_md5=live_md5[p], staged_md5=md5(b)))
    tmp = os.path.join(STAGE, 'manifest.json.tmp'); json.dump(man, open(tmp, 'w'), indent=1)
    os.replace(tmp, os.path.join(STAGE, 'manifest.json'))
    return man


def sheets(res):
    if os.path.exists(SHEETS): shutil.rmtree(SHEETS)
    os.makedirs(SHEETS)
    rows = [(st, sn, r) for st, x in res.items() for sn, r in x.items() if isinstance(r, dict) and r.get('staged')]
    top = sorted(rows, key=lambda t: -t[2]['dR_metal'])[:20]
    pick = {(a, b) for a, b, _ in top} | {(a, b) for a, b, _ in rows if is_boss(a)}
    for st, sn, r in rows:
        if (st, sn) not in pick: continue
        im = Image.open(os.path.join(W2, 'prev', st, sn + '.png'))
        o = Image.new('RGB', (im.width, im.height + 14)); d = ImageDraw.Draw(o)
        d.text((2, 1), '%s/%s  k=%.2f  src=%s  R p10/50/90 %s -> %s   | R before | R after | lit before | lit after |%s' % (
            st, sn, r['k'], r['src'], r['R_before'], r['R_after'], ' BOSS' if is_boss(st) else ''), fill=(255, 255, 0))
        o.paste(im, (0, 14))
        tag = 'top%02d_' % ([x[:2] for x in top].index((st, sn)) + 1) if (st, sn) in [x[:2] for x in top] else 'boss_'
        o.save(os.path.join(SHEETS, tag + '%s_%s.png' % (st, sn)))
    return len(pick), top


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--jobs', type=int, default=6); ap.add_argument('--only', nargs='*')
    a = ap.parse_args()
    os.makedirs(W2, exist_ok=True)
    todo = scope()
    if a.only: todo = {k: v for k, v in todo.items() if k in a.only}
    from multiprocessing import Pool
    res = {}
    with Pool(a.jobs, maxtasksperchild=4) as p:
        for stem, out in p.imap_unordered(one, sorted(todo.items(), key=lambda t: -len(t[1]))):
            res[stem] = out
            print(stem, out.get('_error', '').splitlines()[-1:] or
                  ['%d staged / %d' % (sum(1 for r in out.values() if r.get('staged')), len(out))], flush=True)
    json.dump(res, open(os.path.join(W2, 'report.json'), 'w'), indent=1)
    errs = [s for s, o in res.items() if '_error' in o]
    if errs: raise SystemExit('errors in %s - nothing staged' % errs)
    man = stage(res)
    n, top = sheets(res)
    print('staged %d files; %d sheets' % (len(man), n))


if __name__ == '__main__':
    main()
