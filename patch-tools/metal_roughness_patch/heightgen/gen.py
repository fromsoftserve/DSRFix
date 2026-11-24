"""Height (depth) maps for DSR map surfaces, generated straight from the shipped normal maps.

  py -3 heightgen/gen.py batch [--only name,...] [--jobs 8] [--force]   census worklist -> heights/*.dds + manifest.json
  py -3 heightgen/gen.py one <normal name> [--out file.dds]             single texture (any map _n)
  py -3 heightgen/gen.py previews <normal names...>                     side-by-side PNGs -> work/mapheight/previews/
  knobs on all three: --strength --hp --tilt --lp --top-pct --deep-value --gamma --flat-skip --flat-full

Output matches the shipped map `_h` files: DXT1/BC1 gray, full mip chain, same size as the `_n`,
DDS header bytes from a real `_h` (m16_wall_01_w_h, incl. the NVT3 tag), TPF format byte 1, flags 0.
Depth: 0 = top (white = deep), shader reads t10.x. Defaults are tuned in heightgen-findings.md."""
import argparse, hashlib, io, json, os, sys, time
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import archives as A  # noqa: E402
import bc1  # noqa: E402
import decode as D  # noqa: E402
import integrate as I  # noqa: E402

WORK = os.path.join(A.MRP, 'work', 'mapheight')
OUT = os.path.join(WORK, 'heights')
PREV = os.path.join(WORK, 'previews')
CENSUS = os.path.join(WORK, 'census.json')
MANIFEST = os.path.join(OUT, 'manifest.json')

VERSION = 2  # 2: flat_full 0.6, per-archive variants for differing normal copies
# tuned on 138 shipped _n/_h pairs (validate.py; heightgen-findings.md)
DEFAULTS = dict(sx=1, sy=1, zmin=0.25, hp=0.25, tilt=0.25, lp=0.0,
                top_pct=99.0, deep_pct=1.0, deep_value=0.62, gamma=1.0, strength=1.0,
                flat_skip=0.15, flat_full=0.60)
# header of the shipped m16_wall_01_w_h (1024^2, 11 mips); size / pitch / mip count are patched per file
TEMPLATE_HDR = bytes.fromhex(
    '444453207c00000007100a00000400000004000000000800010000000b000000'
    '0000000000000000000000000000000000000000000000000000000000000000'
    '000000004e565433010000002000000004000000445854310000000000000000'
    '0000000000000000000000000810400000000000000000000000000000000000')
assert len(TEMPLATE_HDR) == 128
TPF_FORMAT = 1   # TPF entry format byte used by 119 of 140 shipped map _h (DXT1)
TPF_FLAGS = 0
VERIFIED_FMT = {'BC5': 'verified on 137 shipped pairs (110 prefer +,+; the rest are weak or inverted real _h)',
                'BC1': 'verified on 1 pair only (m19_B_floor_06, +,+ corr 0.47)'}


def md5(b):
    return hashlib.md5(b).hexdigest()


def params_key(P):
    return md5(json.dumps(dict(P, v=VERSION), sort_keys=True).encode())[:12]


# ------------------------------------------------------------------ core
def depth_from_normal(dds, P=DEFAULTS):
    """-> (depth float32 0..1, stats dict). Full resolution of the normal."""
    x, y, z, fmt = D.decode_normal(dds)
    p, q = I.gradients(x, y, z, P['sx'], P['sy'], P['zmin'])
    hgt = I.frankot_chellappa(p, q, hp=P['hp'], lowfreq_gamma=P['tilt'])
    if P['lp'] > 0:
        hgt = I.lowpass(hgt, P['lp'])
    fl = I.flatness(p, q, hgt)
    atten = float(np.clip(fl['score'] / P['flat_full'], 0, 1))
    dep = I.to_depth(hgt, P['top_pct'], P['deep_pct'], P['deep_value'] * atten, P['strength'], P['gamma'])
    st = dict(fmt=fmt, width=int(x.shape[1]), height=int(x.shape[0]), flat=round(fl['score'], 4),
              rms_slope=round(fl['rms_slope'], 4), atten=round(atten, 3), tiles=_tiles(x + y),
              dmin=round(float(dep.min()), 4), dmax=round(float(dep.max()), 4), dmean=round(float(dep.mean()), 4),
              dp50=round(float(np.percentile(dep, 50)), 4))
    return dep, st, (x, y, z)


def _tiles(g):
    inner = (np.abs(np.diff(g, axis=0)).mean() + np.abs(np.diff(g, axis=1)).mean()) / 2 + 1e-6
    seam = (np.abs(g[0] - g[-1]).mean() + np.abs(g[:, 0] - g[:, -1]).mean()) / 2
    return bool(seam / inner < 2.5)


def encode(dep):
    h, w = dep.shape
    return bc1.write_dds(dep, bc1.full_mips(w, h), TEMPLATE_HDR)


def skip_reason(st, P=DEFAULTS):
    if st['flat'] < P['flat_skip']:
        return 'flat (score %.3f < %.2f): near-constant depth only slides UVs' % (st['flat'], P['flat_skip'])
    return None


# ------------------------------------------------------------------ sources
def read_normal(archive_rel, name):
    """DDS bytes + TPF texture name of `name` in a given game-relative archive."""
    hp = os.path.join(A.GAME, archive_rel.replace('/', os.sep))
    h = open(hp, 'rb').read()
    if h[:4] != b'BHF3':  # loose multi-texture TPF (map/mXX/mXX_9999.tpf.dcx)
        for t in A.so.tpf_read(A.so.maybe_dcx(h)):
            if t['name'].lower() == name.lower():
                return t['dds'], t['name']
        raise KeyError('%s not in %s' % (name, archive_rel))
    for e in A.bhf3_entries(h):
        if A.tex_base(e['name']).lower() == name.lower():
            _, texs = A.read_tpf(hp, e['off'], e['size'])
            return texs[0]['dds'], texs[0]['name']
    raise KeyError('%s not in %s' % (name, archive_rel))


def pick_copy(t):
    """Source copy for a census texture: the archive most consumer blocks load it from; md5 conflicts recorded."""
    copies = t['normal_copies']
    if len(copies) == 1:
        return copies[0]
    score = {}
    for blk, v in t.get('blocks', {}).items():
        for a in v.get('normal_in', []):
            score[a] = score.get(a, 0) + 1
    return max(copies, key=lambda c: (score.get(c['archive'], 0), c['archive'].split('/')[-1][:3] == t['normal'][:3],
                                      c['w'] * c['h']))


def worklist(only=None):
    c = json.load(open(CENSUS, encoding='utf-8'))
    out = []
    for k, t in sorted(c['textures'].items()):
        if only and k not in only and t['wanted_h'].lower() not in only:
            continue
        if not only:
            if t['action'] != 'generate':
                continue
            if not any(s == 'ok' and b[0] in 'ABC' for _, _, b, s in t['consumers']):
                continue
        out.append(t)
    # several census keys can want the same _h (e.g. a material whose g_Bumpmap points at the albedo
    # `m13_N_wall_05` next to the real `m13_N_wall_05_n`): keep the real `_n`, record the merged consumers
    by = {}
    for t in out:
        k = t['wanted_h'].lower()
        if k in by:
            a, b = by[k], t
            keep, drop = (a, b) if a['normal'].lower().endswith('_n') or not b['normal'].lower().endswith('_n') else (b, a)
            keep = dict(keep, merged_from=keep.get('merged_from', []) + [drop['normal']],
                        consumers=keep['consumers'] + drop['consumers'])
            by[k] = keep
        else:
            by[k] = t
    return [by[k] for k in sorted(by)]


# ------------------------------------------------------------------ batch
def job(args):
    t, P, force = args
    cp = pick_copy(t)
    dds, tname = read_normal(cp['archive'], t['normal'])
    src_md5 = md5(dds)
    if tname.lower().endswith('_n'):
        hname = tname[:-2] + '_h'
    elif (tname + '_h').lower() == t['wanted_h'].lower():
        hname = tname + '_h'
    else:
        hname = t['wanted_h']
    fn = os.path.join(OUT, hname + '.dds')
    key = params_key(P)
    rec = dict(normal=tname, h=hname, file='heights/%s.dds' % hname, src_archive=cp['archive'], src_md5=src_md5,
               src_fmt=cp['fmt'], census_copy_md5=cp.get('md5'), copies=len(t['normal_copies']),
               normal_md5_conflict=bool(t.get('normal_md5_conflict')), params_key=key)
    t0 = time.time()
    dep, st, _ = depth_from_normal(dds, P)
    rec.update(st)
    rec['sign'] = VERIFIED_FMT.get(st['fmt'], 'UNVERIFIED: no shipped %s pair; convention assumed X=R Y=G (+,+)' % st['fmt'])
    rec['sign_verified'] = st['fmt'] in VERIFIED_FMT and st['fmt'] != 'BC1'
    sk = skip_reason(st, P)
    if not tname.lower().endswith('_n') and st['fmt'] != 'BC5':
        sk = 'source %s is not a _n texture and not BC5 (g_Bumpmap points at a non-normal)' % tname
    rec['merged_from'] = t.get('merged_from', [])
    rec['skip'] = bool(sk)
    rec['reason'] = sk
    blob = encode(dep)
    open(fn, 'wb').write(blob)
    rec.update(out_md5=md5(blob), out_size=len(blob), out_fmt='BC1', mips=bc1.full_mips(st['width'], st['height']),
               tpf_format=TPF_FORMAT, tpf_flags=TPF_FLAGS)
    # normal copies whose bytes differ from the source: one depth map per distinct copy, so the packer can put
    # the matching _h next to each copy (25 of 43 md5 conflicts differ in content, some are inverted)
    rec['variants'] = {}
    seen = {src_md5: rec['file']}
    for c2 in t['normal_copies']:
        if c2['archive'] == cp['archive']:
            continue
        d2, _ = read_normal(c2['archive'], t['normal'])
        m2 = md5(d2)
        if m2 in seen:
            rec['variants'][c2['archive']] = dict(same_as=seen[m2], src_md5=m2)
            continue
        dep2, st2, _ = depth_from_normal(d2, P)
        tag = c2['archive'].split('/')[-1].split('.')[0]
        f2 = 'heights/variants/%s/%s.dds' % (tag, hname)
        os.makedirs(os.path.dirname(os.path.join(WORK, f2)), exist_ok=True)
        b2 = encode(dep2)
        open(os.path.join(WORK, f2), 'wb').write(b2)
        seen[m2] = f2
        sk2 = skip_reason(st2, P)
        rec['variants'][c2['archive']] = dict(file=f2, src_md5=m2, out_md5=md5(b2), width=st2['width'], height=st2['height'],
                                              mips=bc1.full_mips(st2['width'], st2['height']), flat=st2['flat'],
                                              dmean=st2['dmean'], skip=bool(sk2), reason=sk2,
                                              corr_to_primary=_corr_small(dep, dep2))
    rec['secs'] = round(time.time() - t0, 1)
    return rec


def _corr_small(a, b, n=128):
    def sm(d):
        im = Image.fromarray(d.astype(np.float32), 'F').resize((n, n), Image.BOX)
        v = np.asarray(im, np.float64).ravel()
        return v - v.mean()
    x, y = sm(a), sm(b)
    return round(float((x * y).sum() / (np.sqrt((x * x).sum() * (y * y).sum()) + 1e-12)), 3)


def load_manifest():
    if os.path.exists(MANIFEST):
        return json.load(open(MANIFEST, encoding='utf-8'))
    return dict(meta={}, textures={})


def save_manifest(m):
    tmp = MANIFEST + '.tmp'
    json.dump(m, open(tmp, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    os.replace(tmp, MANIFEST)


KNOBS = ('strength', 'hp', 'tilt', 'lp', 'top_pct', 'deep_value', 'gamma', 'flat_skip', 'flat_full')


def params_from(a):
    P = dict(DEFAULTS)
    for k in KNOBS:
        v = getattr(a, k, None)
        if v is not None:
            P[k] = v
    return P


def stage_batch(a):
    os.makedirs(OUT, exist_ok=True)
    P = params_from(a)
    wl = worklist(set(s.lower() for s in a.only.split(',')) if a.only else None)
    m = load_manifest()
    key = params_key(P)
    todo = []
    for t in wl:
        r = m['textures'].get(t['wanted_h'].lower())
        cp = pick_copy(t)
        if (not a.force and r and r.get('params_key') == key and r.get('census_copy_md5') == cp.get('md5')
                and os.path.exists(os.path.join(WORK, r['file'])) and md5(open(os.path.join(WORK, r['file']), 'rb').read()) == r['out_md5']):
            continue
        todo.append(t)
    print('worklist %d, cached %d, to do %d' % (len(wl), len(wl) - len(todo), len(todo)), flush=True)
    m['meta'] = dict(version=VERSION, params=P, params_key=key, census_md5=md5(open(CENSUS, 'rb').read()),
                     out_format='BC1 gray (R = depth, 0 = top), full mips, size = _n size',
                     tpf_format=TPF_FORMAT, tpf_flags=TPF_FLAGS, header_template='m16_wall_01_w_h')
    done = 0
    if a.jobs > 1 and len(todo) > 1:
        from multiprocessing import Pool
        with Pool(a.jobs) as pool:
            for rec in pool.imap_unordered(job, [(t, P, a.force) for t in todo]):
                m['textures'][rec['h'].lower()] = rec
                done += 1
                if done % 10 == 0 or done == len(todo):
                    save_manifest(m)
                    print('%d/%d %s flat %.3f%s' % (done, len(todo), rec['h'], rec['flat'], ' SKIP' if rec['skip'] else ''), flush=True)
    else:
        for t in todo:
            rec = job((t, P, a.force))
            m['textures'][rec['h'].lower()] = rec
            done += 1
            save_manifest(m)
            print('%d/%d %s flat %.3f%s %.1fs' % (done, len(todo), rec['h'], rec['flat'], ' SKIP' if rec['skip'] else '', rec['secs']), flush=True)
    save_manifest(m)
    T = m['textures']
    print('manifest: %d textures, %d skip' % (len(T), sum(r['skip'] for r in T.values())))


# ------------------------------------------------------------------ single + previews
def find_any(name):
    for hp, i, sz, off in A.index().get(name.lower(), []):
        _, texs = A.read_tpf(hp, off, sz)
        return texs[0]['dds'], texs[0]['name'], A.rel(hp)
    raise KeyError(name)


def stage_one(a):
    dds, tname, arch = find_any(a.name)
    P = params_from(a)
    dep, st, _ = depth_from_normal(dds, P)
    print(tname, arch, st, 'skip:', skip_reason(st, P))
    if a.out:
        open(a.out, 'wb').write(encode(dep))
        print('wrote', a.out)


def _img(a2, mode='L'):
    return Image.fromarray(np.clip(a2 * 255, 0, 255).astype(np.uint8), mode)


def preview(name, size=384, P=DEFAULTS):
    dds, tname, arch = find_any(name)
    dep, st, (x, y, z) = depth_from_normal(dds, P)
    tiles = [Image.fromarray(np.clip(np.stack([x * .5 + .5, y * .5 + .5, z], -1) * 255, 0, 255).astype(np.uint8), 'RGB'),
             _img(dep).convert('RGB')]
    # lit relief from the generated depth (light from upper-left) to show the relief direction
    hgt = -dep
    gx, gy = np.gradient(hgt * max(dep.shape) * 0.02, axis=1), np.gradient(hgt * max(dep.shape) * 0.02, axis=0)
    shade = np.clip(0.5 + (-gx * -0.7 + -gy * -0.7) / np.sqrt(1 + gx * gx + gy * gy), 0, 1)
    tiles.append(_img(shade).convert('RGB'))
    real = None
    hbase = name.lower()[:-2] + '_h'
    try:
        hdds, _, _ = find_any(hbase)
        real = D.decode_height(hdds)
        tiles.append(_img(real).convert('RGB'))
    except KeyError:
        pass
    tiles = [t.resize((size, size), Image.BOX) for t in tiles]
    sheet = Image.new('RGB', (size * len(tiles), size + 18), (24, 24, 24))
    for i, t in enumerate(tiles):
        sheet.paste(t, (i * size, 18))
    from PIL import ImageDraw
    lbl = ['normal (%s)' % st['fmt'], 'generated depth (white=deep)', 'generated relief, lit', 'real _h'][:len(tiles)]
    dr = ImageDraw.Draw(sheet)
    for i, s in enumerate(lbl):
        dr.text((i * size + 4, 3), '%s  %s' % (tname if i == 0 else '', s) if i == 0 else s, fill=(230, 230, 230))
    os.makedirs(PREV, exist_ok=True)
    fn = os.path.join(PREV, tname + '.png')
    sheet.save(fn)
    return fn, st, real is not None


def stage_previews(a):
    for n in a.names:
        fn, st, has_real = preview(n, P=params_from(a))
        print(fn, 'flat', st['flat'], 'real' if has_real else '')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='stage', required=True)
    b = sub.add_parser('batch'); b.add_argument('--only'); b.add_argument('--jobs', type=int, default=8); b.add_argument('--force', action='store_true')
    o = sub.add_parser('one'); o.add_argument('name'); o.add_argument('--out')
    pv = sub.add_parser('previews'); pv.add_argument('names', nargs='+')
    for sp in (b, o, pv):
        for k in KNOBS:
            sp.add_argument('--' + k.replace('_', '-'), type=float, dest=k, help='default %s' % DEFAULTS[k])
    a = ap.parse_args()
    dict(batch=stage_batch, one=stage_one, previews=stage_previews)[a.stage](a)
