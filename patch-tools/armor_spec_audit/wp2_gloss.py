"""Weapons lane pass 2: PTDE-style tight, bright metal highlights on every WP_* spec (weapons + shields). STAGE ONLY.

Base = the INSTALLED weapon specs (staged_wp, md5-checked against live). Their exact pre-encode sources are
work/wp/spec/<spec>.png, so R is remapped on those (no second generation of BC loss on top of the live DDS).
Roughness rule = shared ptde_gloss.remap_rough (imported, not forked): metal texels only (G >= .5), G/B/A untouched.
PTDE = wp_islands.ptde_aligned2 (corr-gated, resized to albedo); ptde_blur 1.5 when the PTDE spec is <= half the albedo width.
Format kept: BC1 specs stay BC1 (TPF byte unchanged), BC7 stay BC7 (byte 38). WP_A_1102 skipped (done in the os lane).
Textures without metal (remap leaves them unchanged) are not restaged.

    py -3 wp2_gloss.py build      -> work/wp2/spec/*.dds, work/wp2/report.json
    py -3 wp2_gloss.py stage      -> staged_wp2/parts/*, staged_wp2/manifest.json (generic LIST), byte-verified
    py -3 wp2_gloss.py sheets     -> sheets/wp2/ (top-20 most changed + iconic)
"""
import sys, os, json, struct, hashlib, glob
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from ptde_gloss import remap_rough
from wp_islands import ptde_aligned2
from audit import ptde_tex
from build_spec import encode
from wp_build import encode_bc1, KEEP_BC1_MTD

W2 = os.path.join(WORK, 'wp2'); OUT = os.path.join(W2, 'spec'); os.makedirs(OUT, exist_ok=True)
STAGE = os.path.join(HERE, 'staged_wp2'); SHD = os.path.join(HERE, 'sheets', 'wp2')
SKIP = ('WP_A_1102',)
md5 = lambda b: hashlib.md5(b).hexdigest()


def rows():
    out = [r for r in json.load(open(os.path.join(WORK, 'wp', 'islands.json'))) if 'groups' in r and not r['dup']]
    return [r for r in out if r['albedo'] not in SKIP]


def one(r):
    try:
        arch, alb, sn = r['archive'], r['albedo'], r['spec']
        texs, _ = load_archive(os.path.join(PARTS, arch))
        A = decode(texs[alb]['dds']); H, W = A.shape[:2]
        rgba = np.asarray(Image.open(os.path.join(WORK, 'wp', 'spec', sn + '.png')).convert('RGBA')).copy()
        assert rgba.shape[:2] == (H, W), (sn, rgba.shape)
        P, _, corr = ptde_aligned2(arch, alb, sn, A)
        blur, pw = 0.7, None
        if P is not None:
            pw = decode(ptde_tex(arch)[sn]).shape[1]
            if pw * 2 <= W: blur = 1.5
        new, st = remap_rough(rgba, P, A, ptde_blur=blur)
        st.update(archive=arch, albedo=alb, ptde_corr=corr, ptde_w=pw, albedo_w=W, blur=blur, mtds=r['mtds'])
        if 'skipped' in st:
            return sn, st
        assert (new[..., 1:] == rgba[..., 1:]).all()
        met = rgba[..., 1] >= 128
        st['dR_metal_mean'] = round(float(np.abs(new[..., 0].astype(int) - rgba[..., 0])[met].mean()) / 255, 4)
        png = os.path.join(OUT, sn + '.png'); Image.fromarray(new, 'RGBA').save(png)
        dds = os.path.join(OUT, sn + '.dds')
        if any(m.startswith(KEEP_BC1_MTD) for m in r['mtds']):
            st['format'] = 'BC1'; st['enc_err'] = encode_bc1(png, dds, W, H, new)
        else:
            st['format'] = 'BC7'; st['enc_err'] = encode(png, dds, W, H, new)
        # G/B drift vs the installed DDS (block-shared endpoints; R change can move G/B slightly)
        live = decode(texs[sn]['dds']); d2 = decode(open(dds, 'rb').read())
        st['GB_mae_vs_live'] = [round(float(np.abs(d2[..., c].astype(int) - live[..., c]).mean()), 3) for c in (1, 2)]
        return sn, st
    except Exception:
        import traceback
        return r['spec'], dict(error=traceback.format_exc())


def build():
    from multiprocessing import Pool
    rep = {}
    with Pool(10) as p:
        for sn, st in p.imap_unordered(one, rows()):
            rep[sn] = st
    json.dump(rep, open(os.path.join(W2, 'report.json'), 'w'), indent=1)
    err = {k: v['error'][-300:] for k, v in rep.items() if 'error' in v}
    print('specs', len(rep), 'remapped', sum('format' in v for v in rep.values()),
          'no metal', sum('skipped' in v for v in rep.values()), 'errors', len(err))
    for k, v in err.items(): print(k, v)


def stage():
    rep = json.load(open(os.path.join(W2, 'report.json')))
    new = {sn: open(os.path.join(OUT, sn + '.dds'), 'rb').read() for sn, v in rep.items() if 'format' in v}
    # stale dds from earlier runs must not be staged
    for p in glob.glob(os.path.join(OUT, '*.dds')):
        assert os.path.basename(p)[:-4] in new, p
    os.makedirs(os.path.join(STAGE, 'parts'), exist_ok=True)
    for p in glob.glob(os.path.join(STAGE, 'parts', '*')): os.remove(p)
    man, placed = [], set()
    for f in sorted(os.listdir(PARTS)):
        if not (f.startswith('WP_') and f.endswith('.partsbnd.dcx')) or f.startswith(SKIP): continue
        raw = open(os.path.join(PARTS, f), 'rb').read()
        header, d = S.dcx_read(raw); ents = S.bnd3_read(d)
        repl, touched = {}, []
        for i, e in enumerate(ents):
            if e['data'][:4] != b'TPF\0': continue
            tr = {x['name']: (x['format'], new[x['name']]) for x in S.tpf_read(e['data']) if x['name'] in new}
            if tr:
                t = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(t)):
                    if x['name'] in tr:                       # mips unchanged (same size) but keep it exact
                        t[0x10 + x['_k'] * 0x14 + 10] = max(1, struct.unpack_from('<I', tr[x['name']][1], 28)[0])
                repl[i] = bytes(t); touched += sorted(tr)
        if not repl: continue
        out = S.dcx_write(header, S.bnd3_rebuild(d, repl))
        e1s = S.bnd3_read(S.dcx_read(out)[1]); assert len(e1s) == len(ents), f
        for e0, e1 in zip(ents, e1s):
            assert e0['name'] == e1['name'], f
            if e0['data'][:4] != b'TPF\0':
                assert e0['data'] == e1['data'], f; continue
            t0 = {x['name']: x for x in S.tpf_read(e0['data'])}; t1 = S.tpf_read(e1['data'])
            assert sorted(t0) == sorted(x['name'] for x in t1), f
            for x in t1:
                o = t0[x['name']]
                if x['name'] in touched:
                    assert x['dds'] == new[x['name']] and x['format'] == o['format'], (f, x['name'])
                    assert x['dds'][:128] [12:20] == o['dds'][12:20] and x['dds'][84:88] == o['dds'][84:88], (f, x['name'])
                    decode(x['dds'])
                else:
                    assert x['dds'] == o['dds'] and x['format'] == o['format'], (f, x['name'])
        rel = 'parts/' + f
        open(os.path.join(STAGE, rel), 'wb').write(out)
        man.append(dict(staged=rel, live=rel, live_md5=md5(raw), staged_md5=md5(out), textures=touched))
        placed |= set(touched)
    json.dump(man, open(os.path.join(STAGE, 'manifest.json'), 'w'), indent=1)
    print('staged %d archives; %d/%d textures placed; unused %s' % (len(man), len(placed), len(new), sorted(set(new) - placed)))
    bad = [e['staged'] for e in man if md5(open(os.path.join(STAGE, e['staged']), 'rb').read()) != e['staged_md5']]
    print('re-read mismatches', bad)


def sheets():
    from wp_decide import wname
    from os_build import render, normal_xy
    os.makedirs(SHD, exist_ok=True)
    for p in glob.glob(os.path.join(SHD, '*.png')): os.remove(p)
    rep = json.load(open(os.path.join(W2, 'report.json')))
    ch = {k: v for k, v in rep.items() if 'format' in v}
    top = sorted(ch, key=lambda k: -ch[k]['dR_metal_mean'])[:20]
    iconic = {}
    want = ('Balder Side Sword', 'Black Knight Sword', 'Grass Crest Shield', 'Crest Shield', 'Silver Knight Shield', 'Dragonslayer Spear')
    for k, v in ch.items():
        n = wname(v['albedo'])
        if n in want: iconic[k] = n
    sel = list(dict.fromkeys(top + sorted(iconic)))
    by = {r['spec']: r for r in rows()}
    for sn in sel:
        v = ch[sn]; r = by[sn]
        texs, _ = load_archive(os.path.join(PARTS, v['archive']))
        A = decode(texs[v['albedo']]['dds']); H, Wd = A.shape[:2]
        s0 = decode(texs[sn]['dds']); s1 = decode(open(os.path.join(OUT, sn + '.dds'), 'rb').read())
        nn = r.get('normal')
        nx, ny = normal_xy(texs[nn]['dds'], Wd, H) if nn in texs and texs[nn]['dds'][84:88] != b'DXT1' else (np.zeros((H, Wd), np.float32),) * 2
        mtd = next((m for m in v['mtds'] if 'Metal' in m), v['mtds'][0])
        r0, r1 = render(A, s0, nx, ny, mtd), render(A, s1, nx, ny, mtd)
        size = 384; sz = (size, max(1, int(H * size / Wd)))
        tiles = [A[..., :3], s0[..., 1], s0[..., 0], s1[..., 0], r0, r1]
        o = Image.new('RGB', (size * len(tiles), sz[1] + 28)); dr = ImageDraw.Draw(o)
        dr.text((2, 1), '%s  %s  (%s, k=%s, src=%s, blur=%s, dR=%.3f)' % (sn, wname(v['albedo']), mtd, v['k'], v['src'], v['blur'], v['dR_metal_mean']), fill=(255, 255, 0))
        dr.text((2, 14), 'albedo | G | R before | R after | lit before | lit after   R p10/50/90 %s -> %s' % (v['R_before'], v['R_after']), fill=(200, 200, 255))
        for i, t in enumerate(tiles):
            o.paste(Image.fromarray(t).convert('RGB').resize(sz, Image.BILINEAR), (i * size, 28))
        tag = ('top%02d_' % top.index(sn)) if sn in top else 'icon_'
        o.save(os.path.join(SHD, tag + sn + '.png'))
        # full-res crop of the lit render around the densest metal
        met = (s1[..., 1] >= 128).astype(np.float32)
        from scipy import ndimage as ND
        cy, cx = np.unravel_index(np.argmax(ND.uniform_filter(met, 128)), met.shape); c = 256
        sl = (slice(max(0, cy - c), cy + c), slice(max(0, cx - c), cx + c))
        Image.fromarray(np.concatenate([r0[sl], r1[sl]], 1)).save(os.path.join(SHD, tag + sn + '_crop.png'))
    print('sheets', len(sel), 'iconic', iconic)


if __name__ == '__main__':
    {'build': build, 'stage': stage, 'sheets': sheets}[sys.argv[1]]()
