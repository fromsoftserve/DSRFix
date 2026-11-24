"""Objects + maps lane: review sheets.
    py -3 om_sheets.py obj        -> sheets/om/obj/flags_<spec>.png (albedo with every flagged island boxed + listed)
    py -3 om_sheets.py map m10    -> sheets/om/map_m10/_index_<k>.png (contact sheet of built specs: RGB | G | B | R, 24/page)
"""
import sys, os, json, glob
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from om_common import *


def obj_flags():
    import om_obj
    rep = json.load(open(om_obj.REP)); inv = {r['spec']: r for r in json.load(open(om_obj.INV))['pairs']}
    n = 0
    for k, v in rep.items():
        if not v['flags']: continue
        r = inv[k]; texs, _ = load_archive(os.path.join(om_obj.OBJ, r['uses'][0]['archive']))
        A = decode(texs[r['uses'][0]['albedo']]['dds'])[..., :3]
        h, w = A.shape[:2]; s = 640 / max(w, h)
        im = Image.fromarray(A).resize((int(w * s), int(h * s))); d = ImageDraw.Draw(im)
        lines = []
        for i, f in enumerate(v['flags']):
            if f.get('bbox'):
                x0, y0, x1, y1 = [c * s for c in f['bbox']]
                d.rectangle([x0, y0, x1, y1], outline=(255, 0, 255)); d.text((x0 + 2, y0 + 2), str(i), fill=(255, 255, 0))
            lines.append('%d %s %s' % (i, f['kind'], f.get('mtd', '')))
        uniq = sorted(set(l.split(' ', 1)[1] for l in lines))
        out = Image.new('RGB', (im.size[0] + 520, max(im.size[1], 14 * (len(uniq) + 2))), (0, 0, 0))
        out.paste(im, (0, 0)); dd = ImageDraw.Draw(out)
        dd.text((im.size[0] + 6, 2), '%s  (%d flags; numbers = islands)' % (k, len(lines)), fill=(255, 255, 0))
        for j, l in enumerate(uniq):
            dd.text((im.size[0] + 6, 18 + 14 * j), l[:84], fill=(255, 255, 255))
        out.save(os.path.join(SHEETS, 'obj', 'flags_%s.png' % k)); n += 1
    print('obj flag sheets:', n)


def map_index(blk):
    import om_map
    P = om_map.paths(blk)
    rep = json.load(open(P['rep']))
    rows = []
    for n, st in rep.items():
        if st.get(n, {}).get('result') != 'built': continue
        dds = open(os.path.join(P['ow'], 'spec', n + '.dds'), 'rb').read()
        x = decode(dds)
        rows.append((n, x))
    T = 128
    for p in range(0, len(rows), 24):
        page = rows[p:p + 24]
        im = Image.new('RGB', (4 * (4 * T + 8), 6 * (T + 14)), (0, 0, 0)); d = ImageDraw.Draw(im)
        for i, (n, x) in enumerate(page):
            cx, cy = (i % 4) * (4 * T + 8), (i // 4) * (T + 14)
            d.text((cx + 2, cy), n[:60], fill=(255, 255, 0))
            for j, c in enumerate((None, 1, 2, 0)):
                t = Image.fromarray(x[..., :3] if c is None else x[..., c]).resize((T, T))
                if c is None:
                    # albedo instead of spec rgb
                    pass
                im.paste(t.convert('RGB'), (cx + j * T, cy + 12))
        im.save(os.path.join(P['sh'], '_index_%02d.png' % (p // 24)))
    print('map index pages:', (len(rows) + 23) // 24)


if __name__ == '__main__':
    obj_flags() if sys.argv[1] == 'obj' else map_index(sys.argv[2])
