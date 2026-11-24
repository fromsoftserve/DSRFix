"""Weapons lane: per-group default decision + review sheets.

Decisions per UV-shell group:
  metal       G = QLOC G (keeps QLOC rust/grime structure)       [metal mesh only]
  metal_all   G = 1 over the group (QLOC G=0 on real metal)        [metal mesh only]
  diel        dielectric (G=0); subtype leather|cloth|wood|gem|hi by the `sub` field
  split       texel split inside the group: metal where PTDE bright and QLOC smooth (see wp_build.texel_split)
  hi          high-reflectance dielectric (metal detail on a non-metal MTD: B=1, R<=0.45)  -> needs-MTD list
Defaults (advisor rule: keep QLOC unless >=2 independent signals say otherwise):
  metal mesh     -> metal; diel when >=2 of {QLOC R rough, PTDE dark, albedo saturated non-gold, QLOC G<0.3}
                    split flagged when PTDE is bimodal inside the group
  non-metal mesh -> diel (sub by MTD); metal-like candidates flagged only (overrides make them 'hi')
Overrides: wp_overrides.json {"<albedo>": {"<gid>": "metal|metal_all|diel:<sub>|split|hi", "_all": ...}}
-> work/wp/decisions.json, sheets/wp/review_XX.png (6 albedos per page), sheets/wp/flagged_XX.png
"""
import sys, os, json, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from build_spec import vanilla_spec
from wp_islands import ptde_aligned2, albedo_rows
from wp_raster import shell_raster
from PIL import ImageFont, ImageFilter

OUTD = os.path.join(WORK, 'wp')
SHD = os.path.join(HERE, 'sheets', 'wp'); os.makedirs(SHD, exist_ok=True)
OV = os.path.join(HERE, 'wp_overrides.json')
NAMES = json.load(open(os.path.join(OUTD, 'names.json')))
COL = {'metal': (60, 140, 255), 'metal_all': (0, 220, 255), 'diel': (230, 140, 40), 'split': (255, 0, 255), 'hi': (255, 255, 0)}


def wname(alb):
    try:
        k = str(int(alb.split('_')[2][:4]))
    except Exception:
        return ''
    n = NAMES.get(k, [])
    inf = ('Raw ', 'Chaos ', 'Crystal ', 'Crys. ', 'Divine ', 'Div. ', 'Enchanted ', 'Ench. ', 'Fire ', 'Lightning ', 'Ltng. ', 'Magic ', 'Occult ', 'Occ. ')
    m = [x for x in n if not x.startswith(inf)] or n
    return min(m, key=len) if m else ''


def is_goldish(g):
    h = g.get('hue')
    return h is not None and 25 <= h <= 60 and g['sat'] > 0.3 and g['val'] > 0.35


def sub_of(g):
    c = g['cls']
    if c in ('leather', 'dull', 'cloth', 'wet', 'skin', 'other'):
        return {'dull': 'dull', 'cloth': 'cloth', 'wet': 'wet', 'skin': 'skin', 'other': 'other'}.get(c, 'leather')
    # on a metal mesh: cloth if very rough + PTDE ~0, wood if brown hue, else leather
    h = g.get('hue')
    brown = h is not None and 8 <= h <= 50 and g['sat'] > 0.25
    if brown and g['r'] > 0.6 and g['val'] > 0.2:
        return 'wood'
    if g['r'] > 0.85 and g.get('p_rel', 1) < 0.15:
        return 'cloth'
    return 'leather'


def auto(r):
    dec = {}
    gs = r['groups']
    mref = [g['p'] for g in gs if g['cls'] == 'metal' and g.get('p') is not None and g['n'] > 50]
    pmet = float(np.percentile(mref, 75)) if mref else r.get('ptde_ref90')
    for g in gs:
        k = str(g['id'])
        if g['cls'] != 'metal':
            d = dict(decision='diel', sub=sub_of(g), why='non-metal mesh (%s)' % g['cls'])
            if g.get('p') is not None and pmet and g['p'] > 0.8 * pmet and g['sat'] < 0.25 and g['r'] < 0.5 and g['n'] > 30:
                d['flag'] = 'metal-like on %s (PTDE %.2f vs metal %.2f, R %.2f)' % (g['cls'], g['p'], pmet, g['r'])
            dec[k] = d
            continue
        votes = []
        if g['r'] >= 0.6: votes.append('QLOC R %.2f' % g['r'])
        if g.get('p') is not None and pmet and pmet >= 0.06 and g['p'] < 0.35 * pmet:
            votes.append('PTDE dark %.2f/%.2f' % (g['p'], pmet))
            if pmet >= 0.1 and g['p'] < 0.12 * pmet: votes.append('PTDE ~0')   # FromSoft gave it no spec at all
        # saturation only votes outside the brown/orange/gold band: brass, bronze, burnt and rusty metal share it with leather
        if g['sat'] > 0.3 and g['hue'] is not None and not (12 <= g['hue'] <= 62):
            votes.append('albedo sat %.2f hue %d' % (g['sat'], g['hue']))
        if g['g'] < 0.3: votes.append('QLOC G %.2f' % g['g'])
        need = 3 if (g['sat'] < 0.12 and g['val'] > 0.15) else 2     # grey albedo: metal-looking, harder to demote
        if len(votes) >= need:
            d = dict(decision='diel', sub=sub_of(g), why='metal mesh, ' + ' + '.join(votes))
            if len(votes) == need and g['n'] > 200: d['flag'] = 'demoted on 2 votes'
        else:
            d = dict(decision='metal', why='metal mesh' + (' (' + votes[0] + ')' if votes else ''))
            if g['g'] < 0.3 and g['n'] > 100:
                d['flag'] = 'QLOC G~0 on metal mesh, 1 vote'
            if votes and g['n'] > 200 and 'flag' not in d:
                d['flag'] = 'kept metal, 1 vote: ' + votes[0]
        if g.get('p_hi_frac', 0) > 0.2 and g.get('p_lo_frac', 0) > 0.2 and g['n'] > 400:
            d['flag'] = (d.get('flag', '') + '; PTDE bimodal hi %.2f lo %.2f' % (g['p_hi_frac'], g['p_lo_frac'])).strip('; ')
        dec[k] = d
    return dec, pmet


def parse_ov(v):
    d, _, sub = v.partition(':')
    assert d in ('metal', 'metal_all', 'diel', 'split', 'hi'), v
    out = dict(decision=d, why='override')
    if d in ('diel', 'split'):
        out['sub'] = sub or 'leather'
    return out


def fit(img, box):
    w, h = img.size; s = min(box[0] / w, box[1] / h)
    return img.resize((max(1, int(w * s)), max(1, int(h * s))), Image.BILINEAR), s


def row_tile(r, dec, box=(230, 330)):
    arch, dn, sn = r['archive'], r['albedo'], r['spec']
    texs, fls, _ = albedo_rows(arch)
    A = decode(texs[dn]['dds']); H, W = A.shape[:2]
    V, _ = vanilla_spec(arch, sn)
    P, Prgb, _ = ptde_aligned2(arch, dn, sn, A)
    lab, cls, groups = shell_raster(fls, dn, W, H)
    over = np.zeros((H, W, 3), np.uint8); edge = np.zeros((H, W), bool)
    for g in groups:
        d = dec[str(g['id'])]
        z = lab == g['id'] + 1
        over[z] = COL[d['decision']] if not (d['decision'] == 'diel' and d.get('sub') in ('gem', 'hi')) else COL['hi']
        if (d['decision'] in ('metal', 'metal_all', 'split')) != (g['cls'] == 'metal') or 'flag' in d:
            edge |= z & ~(np.asarray(Image.fromarray(z.astype(np.uint8) * 255).filter(ImageFilter.MinFilter(5))) > 0)
    a3 = A[..., :3].astype(np.float32)
    blend = np.where((lab > 0)[..., None], a3 * 0.45 + over * 0.55, a3 * 0.4).astype(np.uint8)
    blend[edge] = (255, 0, 0)
    tl = [A[..., :3], blend, V[..., 1], V[..., 0], (Prgb * 255).astype(np.uint8) if Prgb is not None else np.zeros((4, 4, 3), np.uint8)]
    ims = []
    for i, t in enumerate(tl):
        im, s = fit(Image.fromarray(t).convert('RGB'), box)
        if i == 1:
            dd = ImageDraw.Draw(im)
            for g in groups:
                if g['area_px'] < 0.002 * W * H and 'flag' not in dec[str(g['id'])]: continue
                ys, xs = np.nonzero(lab == g['id'] + 1)
                # label at the medoid-ish point inside the group
                j = np.argmin((xs - xs.mean()) ** 2 + (ys - ys.mean()) ** 2)
                x, y = xs[j] * s, ys[j] * s
                t = str(g['id']) + ('!' if 'flag' in dec[str(g['id'])] else '')
                dd.text((x - 4, y - 5), t, fill=(0, 0, 0)); dd.text((x - 5, y - 6), t, fill=(255, 255, 255))
        ims.append(im)
    wtot = sum(i.size[0] for i in ims) + 4 * len(ims)
    o = Image.new('RGB', (5 * (box[0] + 4), max(i.size[1] for i in ims) + 26), (20, 20, 20)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s  %s  %dx%d  spec %dx%d  mtds %s' % (dn, wname(dn), W, H, V.shape[1], V.shape[0], ','.join(m.split('[')[0] for m in r['mtds'])), fill=(255, 255, 0))
    d.text((2, 12), 'albedo | decision (blue metal, cyan metal-all, orange diel, magenta split, yellow hi/gem, red edge = flip/flag) | QLOC G | QLOC R | PTDE spec', fill=(180, 180, 180))
    x = 0
    for im in ims:
        o.paste(im, (x, 26)); x += im.size[0] + 4
    # legend: non-default / flagged groups
    lines = []
    for g in sorted(groups, key=lambda g: -g['area_px']):
        dd_ = dec[str(g['id'])]
        if 'flag' in dd_ or (dd_['decision'] in ('metal', 'metal_all', 'split')) != (g['cls'] == 'metal') or dd_['why'] == 'override':
            lines.append('%d %s%s %.1f%%: %s%s' % (g['id'], dd_['decision'], ':' + dd_['sub'] if dd_.get('sub') else '', 100 * g['area_px'] / (W * H),
                                                dd_['why'][:60], (' | ' + dd_['flag'][:50]) if 'flag' in dd_ else ''))
    o2 = Image.new('RGB', (o.size[0] + 520, max(o.size[1], 30 + 11 * min(len(lines), 30))), (20, 20, 20)); o2.paste(o, (0, 0)); d2 = ImageDraw.Draw(o2)
    for i, l in enumerate(lines[:30]):
        d2.text((o.size[0] + 4, 28 + 11 * i), l, fill=(255, 200, 200) if 'flag' in l or '|' in l else (200, 200, 255))
    return o2


def pages(rows, decs, prefix, maxh=1900):
    tiles = [row_tile(r, decs[r['albedo']]['decisions']) for r in rows]
    chunks, cur, hh = [], [], 0
    for t in tiles:
        if cur and hh + t.size[1] > maxh:
            chunks.append(cur); cur, hh = [], 0
        cur.append(t); hh += t.size[1] + 4
    if cur: chunks.append(cur)
    idx, k = {}, 0
    for p, ch in enumerate(chunks):
        for _ in ch:
            idx[rows[k]['albedo']] = '%s_%02d.png' % (prefix, p); k += 1
    json.dump(idx, open(os.path.join(OUTD, '%s_index.json' % prefix), 'w'), indent=0)
    out = []
    for p, ch in enumerate(chunks):
        Wp = max(t.size[0] for t in ch); Hp = sum(t.size[1] + 4 for t in ch)
        pg = Image.new('RGB', (Wp, Hp), (0, 0, 0)); y = 0
        for t in ch:
            pg.paste(t, (0, y)); y += t.size[1] + 4
        f = os.path.join(SHD, '%s_%02d.png' % (prefix, p)); pg.save(f); out.append(f)
    return out


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--sheets', action='store_true'); ap.add_argument('--only', nargs='*'); ap.add_argument('--from', dest='frm', default='')
    a = ap.parse_args()
    R = [r for r in json.load(open(os.path.join(OUTD, 'islands.json'))) if 'groups' in r and not r['dup']]
    ov = json.load(open(OV)) if os.path.exists(OV) else {}
    out = {}
    for r in R:
        dec, pmet = auto(r)
        o = ov.get(r['albedo'], {})
        if '_all' in o:
            for k in dec: dec[k] = parse_ov(o['_all'])
        for k, v in o.items():
            if k.startswith('_'): continue
            for kk in k.split(','):
                if kk in dec: dec[kk] = parse_ov(v)
        out[r['albedo']] = dict(archive=r['archive'], decisions=dec, metal_ptde_ref=pmet, reviewed=r['albedo'] in ov)
    json.dump(out, open(os.path.join(OUTD, 'decisions.json'), 'w'), indent=1)
    nfl = sum('flag' in d for v in out.values() for d in v['decisions'].values())
    ndem = sum(d['decision'] == 'diel' for r in R for k, d in out[r['albedo']]['decisions'].items() if r['groups'][[g['id'] for g in r['groups']].index(int(k))]['cls'] == 'metal')
    print('albedos', len(out), 'groups', sum(len(v['decisions']) for v in out.values()), 'flags', nfl, 'metal-mesh groups demoted', ndem)
    if a.sheets:
        rows = [r for r in R if (not a.only or any(x in r['albedo'] for x in a.only)) and r['albedo'] >= a.frm]
        print('\n'.join(pages(rows, out, 'review_sel' if a.only else 'review2' if a.frm else 'review')))
