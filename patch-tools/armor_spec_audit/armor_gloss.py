"""Armor fleet: PTDE-style tight metal highlights (ptde_gloss.remap_rough) on every installed armor spec.
Source = work/spec/<spec>.png (the exact pre-encode RGBA of the installed fleet maps). Output: work/spec_gloss/<spec>.png/.dds,
previews in sheets/gloss/, report work/armor_gloss.json; `stage` packs into staged_armorgloss/ with a generic list manifest
(install_lanes.py install armorgloss).
    py -3 armor_gloss.py build [--only NAME ...]
    py -3 armor_gloss.py stage
"""
import sys, os, json, glob, hashlib
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ.setdefault('AS_RUN', 'fleet')
from common import *
import build_spec as BS
from ptde_gloss import remap_rough

SRC = os.path.join(WORK, 'spec'); OUT = os.path.join(WORK, 'spec_gloss'); PREV = os.path.join(HERE, 'sheets', 'gloss')
REP = os.path.join(WORK, 'armor_gloss.json')
for d in (OUT, PREV): os.makedirs(d, exist_ok=True)


def one(r):
    sn = r['spec']; png = os.path.join(SRC, sn + '.png')
    if not os.path.exists(png):
        return sn, dict(skipped='no fleet png')
    try:
        rgba = np.asarray(Image.open(png).convert('RGBA'))
        texs, _ = load_archive(os.path.join(PARTS, r['archive']))
        A = decode(texs[r['albedo']]['dds'])
        if A.shape[:2] != rgba.shape[:2]:
            return sn, dict(skipped='size mismatch')
        P, corr = BS.ptde_aligned(r['archive'], r['albedo'], A)
        blur = 0.7
        if P is not None:
            pt = BS.ptde_tex(r['archive'])
            pw = decode(pt[r['albedo'] + '_s']).shape[1]
            if pw * 2 <= A.shape[1]: blur = 1.5
        out, st = remap_rough(rgba, P, A, ptde_blur=blur)
        st['ptde_blur'] = blur
        if 'skipped' in st:
            return sn, st
        op = os.path.join(OUT, sn + '.png'); Image.fromarray(out, 'RGBA').save(op)
        st['bc7_err'] = BS.encode(op, os.path.join(OUT, sn + '.dds'), out.shape[1], out.shape[0], out)
        h, w = A.shape[:2]; s = 384 / w; sz = (384, int(h * s))
        tiles = [Image.fromarray(A[..., :3]).resize(sz), Image.fromarray(rgba[..., 1]).resize(sz).convert('RGB'),
                 Image.fromarray(rgba[..., 0]).resize(sz).convert('RGB'), Image.fromarray(out[..., 0]).resize(sz).convert('RGB')]
        sh = Image.new('RGB', (384 * 4, sz[1])); [sh.paste(t, (384 * i, 0)) for i, t in enumerate(tiles)]
        sh.save(os.path.join(PREV, sn + '.png'))
        return sn, st
    except Exception as e:
        return sn, dict(error=repr(e))


def build(only):
    rows = {}
    for r in json.load(open(ISL_JSON)):
        rows.setdefault(r['spec'], r)
    todo = [r for s, r in sorted(rows.items()) if not only or any(o in s for o in only)]
    rep = json.load(open(REP)) if os.path.exists(REP) else {}
    with Pool(4) as p:
        for sn, st in p.imap_unordered(one, todo):
            rep[sn] = st; print(sn, json.dumps(st))
    json.dump(rep, open(REP, 'w'), indent=1)


def stage():
    import pack
    pack.STAGE = os.path.join(HERE, 'staged_armorgloss', 'parts'); pack.MAN = os.path.join(HERE, 'staged_armorgloss', 'manifest_dict.json')
    pack.new_textures = lambda: {os.path.basename(p)[:-4]: ('spec', open(p, 'rb').read()) for p in glob.glob(os.path.join(OUT, '*.dds'))}
    pack.build()
    man = json.load(open(pack.MAN))
    lst = [dict(staged='parts/' + f, live='parts/' + f, live_md5=m['live'], staged_md5=m['staged'], textures=m['textures']) for f, m in man.items()]
    json.dump(lst, open(os.path.join(HERE, 'staged_armorgloss', 'manifest.json'), 'w'), indent=1)
    print('generic manifest:', len(lst))


if __name__ == '__main__':
    if sys.argv[1] == 'build':
        build(sys.argv[3:] if len(sys.argv) > 2 and sys.argv[2] == '--only' else [])
    else:
        stage()
