"""Auto default per island + review sheet. Overrides in decisions_override.json:
{"<albedo>": {"m<mat>i<id>": "metal"|"nonmetal"}}. -> work/pilot_decisions.json, sheets/pilot/*.png"""
import sys, os, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from islands import mat_mask
from scipy import ndimage as ND
OV = os.path.join(HERE, 'decisions_override.json')
OUTD = os.path.join(HERE, 'sheets', 'pilot'); os.makedirs(OUTD, exist_ok=True)


def auto(r):
    metal_ptde = [i['ptde'] for m in r['mats'] if m['cls'] == 'metal' for i in m['islands'] if i['ptde'] is not None and i['g_metal'] >= .5]
    ref = float(np.median(metal_ptde)) if metal_ptde else None
    dec = {}
    for m in r['mats']:
        for i in m['islands']:
            k = 'm%di%d' % (m['mat'], i['id'])
            if m['cls'] == 'metal':
                why = 'metal mesh'
                d = 'metal'
                if i['g_metal'] < .3:
                    p = i['ptde']
                    if p is not None and ref and p < 0.4 * ref: d, why = 'nonmetal', 'metal mesh, G 0 + PTDE dark'
                    elif i['sat'] >= 0.3: d, why = 'metal_full', 'metal mesh, G 0, coloured (brass/gold/copper) -> metal'
                    else: d, why = 'metal_sat', 'metal mesh, G 0 (QLOC dielectric) -> metal where grey'
            else:
                d, why = 'nonmetal', 'non-metal mesh'
                # PTDE-bright alone is not metal (lacquer, gloss paint: Eastern); flips need an override
            dec[k] = dict(decision=d, why=why)
    return dec, ref


def sheet(r, dec, path, size=900):
    w, h = r['size']; texs, flvers = load_archive(os.path.join(PARTS, r['archive']))
    fl = F.Flver(next(d for n, d in flvers if n == r['flver']))
    A = decode(texs[r['albedo']]['dds'])[..., :3]
    sc = size / w
    base = Image.fromarray(A).resize((size, int(h * sc)))
    over = Image.new('RGBA', base.size, (0, 0, 0, 0)); dr = ImageDraw.Draw(over)
    labels = []
    for m in r['mats']:
        mm = mat_mask(fl, m['mat'], w, h)
        lab, n = ND.label(mm)
        sizes = ND.sum(np.ones(mm.shape), lab, range(1, n + 1))
        keep = [k + 1 for k in range(n) if sizes[k] >= 0.0005 * h * w]
        for iid, k in enumerate(keep):
            key = 'm%di%d' % (m['mat'], iid)
            d = dec[key]['decision']; d = 'metal' if d in ('metal_sat', 'metal_full') else d
            flip = (d == 'metal') != (m['cls'] == 'metal')
            col = (60, 140, 255, 90) if d == 'metal' else (230, 140, 40, 90)
            z = Image.fromarray(((lab == k) * 255).astype(np.uint8)).resize(base.size, Image.NEAREST)
            over.paste(Image.new('RGBA', base.size, col), (0, 0), z)
            if flip:
                edge = z.filter(__import__('PIL.ImageFilter', fromlist=['x']).FIND_EDGES)
                over.paste(Image.new('RGBA', base.size, (255, 0, 255, 255)), (0, 0), edge)
            ys, xs = np.nonzero(lab == k)
            labels.append((xs.mean() * sc, ys.mean() * sc, key + ('*' if flip else '')))
    im = Image.alpha_composite(base.convert('RGBA'), over)
    side = Image.fromarray(A).resize(base.size)
    out = Image.new('RGB', (base.size[0] * 2, base.size[1] + 16), (0, 0, 0))
    out.paste(side, (0, 16)); out.paste(im.convert('RGB'), (base.size[0], 16))
    dd = ImageDraw.Draw(out)
    dd.text((4, 2), '%s  blue=metal brown=non-metal  magenta edge / * = differs from mesh MTD' % r['albedo'], fill=(255, 255, 255))
    for x, y, t in labels:
        dd.text((base.size[0] + x - 10, y + 16 - 5), t, fill=(255, 255, 0) if '*' in t else (255, 255, 255))
    out.save(path)


if __name__ == '__main__':
    rows = json.load(open(ISL_JSON))
    ov = json.load(open(OV)) if os.path.exists(OV) else {}
    out = {}
    for r in rows:
        if r['albedo'] in out: continue
        dec, ref = auto(r)
        for k, v in ov.get(r['albedo'], {}).items():
            if k == '_g0':
                for kk in dec:
                    if 'G 0' in dec[kk]['why']: dec[kk] = dict(decision=v, why='override (all G0 islands)')
            else:
                dec[k] = dict(decision=v, why='override')
        out[r['albedo']] = dict(archive=r['archive'], decisions=dec, metal_ptde_ref=ref)
        if '--sheets' in sys.argv:
            sheet(r, dec, os.path.join(OUTD, r['albedo'] + '.png'))
        flips = {k: v for k, v in dec.items() if v['why'] != 'metal mesh' and v['why'] != 'non-metal mesh'}
        print(r['albedo'], len(dec), 'islands; non-default:', {k: v['decision'] + ' (' + v['why'] + ')' for k, v in flips.items()})
    json.dump(out, open(DEC_JSON, 'w'), indent=1)
