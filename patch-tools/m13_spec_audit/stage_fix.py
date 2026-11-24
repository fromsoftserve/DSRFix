"""Tone down the Tomb of the Giants (m13) spec maps. Writes to m13_spec_audit/staging/ only; never touches the game.

    py -3 stage_fix.py [--set m2000|m13] [--r-floor 0.45] [--b-mode vanilla|keep|<factor>] [--out DIR] [--dry-run]

What it does to each selected packed spec map (DXT1, R roughness / G metal / B reflectance / A AO):
  R' = f + (1 - f) * R     f = max(0, (r_floor - R_p5) / (1 - R_p5))  -> the live 5th percentile lands on r_floor.
                           0.45 = sqrt(dsr_sssr.ini RoughnessThreshold 0.2): no texel is a mirror glint any more
                           and (almost) none gets SSSR rays. Bright, rough texels barely move (1 stays 1).
  B' = s * B               --b-mode vanilla (default): s = min(1, max(vanilla B mean, 1/31) / live B mean) for maps
                           RC4 replaced (vanilla-identical maps keep s = 1); keep: s = 1; a number: that factor.
  G, A untouched.
Both are affine, so they are applied to the two RGB565 endpoints of every BC1 block of every mip: the interpolated
texels follow exactly (up to 565 rounding), and format, size, mip count, TPF format byte (1 = DXT1, so the engine
keeps the packed workflow) and the other textures stay byte-identical. 4-colour / 3-colour block modes are kept
(endpoints swapped and indices remapped when the transform flips their order).

Selection: spec maps (g_Specular, g_Specular_2) of the chosen FLVERs whose every use is a map MTD (M[...] or
M_<n>...), skipping maps the rule leaves unchanged.  --set m2000 = map/m13_01_00_00/m2000B1A13 only (default);
m13 = every FLVER in m13_00_00_00 / m13_01_00_00 / m13_02_00_00.

Output: staging/map/m13/<archive> (only touched archives: .tpfbhd + .tpfbdt pairs, or .tpf.dcx),
staging/manifest.json (live md5 of every archive replaced, new md5, per-texture parameters and before/after stats),
staging/previews/<name>__staged.png.
Install (not done here; game closed): back up the listed live archives, copy staging/map/m13/* over map/m13/.
Restore: copy the backups back, or check live md5 == manifest 'live_md5'.
"""
import argparse, os, sys, json, struct, hashlib, re, collections
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import area_scan as AS
import material_ao as MAO
import souls_io as S

ROOT = AS.ROOT
STAGE = os.path.join(HERE, 'staging')
TARGET = 'map/m13_01_00_00/m2000B1A13.flver.dcx'
MAP_MTD = re.compile(r'^M(\[|_\d)')


def md5b(b):
    return hashlib.md5(b).hexdigest()


# ------------------------------------------------------------------ BC1 endpoint transform
def transform_dxt1(dds, f, s):
    assert dds[84:88] == b'DXT1', dds[84:88]
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    nblk = 0
    for i in range(mips):
        nblk += max(1, (max(1, w >> i) + 3) // 4) * max(1, (max(1, h >> i) + 3) // 4)
    assert 128 + nblk * 8 == len(dds), ('dds size', 128 + nblk * 8, len(dds))
    blk = np.frombuffer(dds, dtype=np.uint8, offset=128).reshape(-1, 8).copy()
    c0 = blk[:, 0].astype(np.uint32) | (blk[:, 1].astype(np.uint32) << 8)
    c1 = blk[:, 2].astype(np.uint32) | (blk[:, 3].astype(np.uint32) << 8)
    idx = blk[:, 4].astype(np.uint32) | (blk[:, 5].astype(np.uint32) << 8) | \
        (blk[:, 6].astype(np.uint32) << 16) | (blk[:, 7].astype(np.uint32) << 24)
    mode4 = c0 > c1

    def xf(c):
        r = (c >> 11) & 31; g = (c >> 5) & 63; b = c & 31
        r2 = np.clip(np.rint((f + (1 - f) * (r / 31.0)) * 31), 0, 31).astype(np.uint32)
        b2 = np.clip(np.rint(s * (b / 31.0) * 31), 0, 31).astype(np.uint32)
        return (r2 << 11) | (g << 5) | b2
    n0, n1 = xf(c0), xf(c1)
    # 2-bit index planes
    sh = np.arange(16, dtype=np.uint32) * 2
    ix = (idx[:, None] >> sh[None, :]) & 3
    # 4-colour blocks must stay c0 > c1
    flip4 = mode4 & (n0 < n1)
    eq4 = mode4 & (n0 == n1)
    # 3-colour blocks must stay c0 <= c1
    flip3 = (~mode4) & (n0 > n1)
    swap = flip4 | flip3
    a0 = np.where(swap, n1, n0); a1 = np.where(swap, n0, n1)
    m4 = np.array([1, 0, 3, 2], dtype=np.uint32)     # 4-colour: c0<->c1, 2/3 <-> 3/2
    m3 = np.array([1, 0, 2, 3], dtype=np.uint32)     # 3-colour: c0<->c1, mid and transparent stay
    ix = np.where(flip4[:, None], m4[ix], ix)
    ix = np.where(flip3[:, None], m3[ix], ix)
    ix = np.where(eq4[:, None], 0, ix)               # endpoints collapsed: one colour, index 0 in either mode
    nidx = (ix << sh[None, :]).sum(axis=1).astype(np.uint32)
    out = np.empty_like(blk)
    out[:, 0] = a0 & 255; out[:, 1] = a0 >> 8; out[:, 2] = a1 & 255; out[:, 3] = a1 >> 8
    for k in range(4):
        out[:, 4 + k] = (nidx >> (8 * k)) & 255
    stats = dict(blocks=int(len(blk)), swapped4=int(flip4.sum()), swapped3=int(flip3.sum()), collapsed=int(eq4.sum()))
    return dds[:128] + out.tobytes(), stats


def chk(old, new, f, s):
    a, b = AS.A.decode(old, 512), AS.A.decode(new, 512)
    ideal = a.copy()
    ideal[..., 0] = f + (1 - f) * a[..., 0]
    ideal[..., 2] = s * a[..., 2]
    err = np.abs(ideal - b)[..., :3].max(axis=(0, 1))
    return [round(float(e), 4) for e in err], b


# ------------------------------------------------------------------ plan
def plan(a):
    d = json.load(open(os.path.join(HERE, 'area_scan.json')))
    mats = [m for m in d['mats'] if a.set == 'm13' or m['file'].lower() == TARGET.lower()]
    use = collections.defaultdict(set)
    for m in mats:
        for sl in ('g_Specular', 'g_Specular_2'):
            n = m['tex'].get(sl)
            if n:
                use[n.lower()].add(m['mtd'])
    sel = []
    idx = AS.index()
    for nl, mtds in sorted(use.items()):
        t = d['tex'].get(nl + '|spec')
        if not t or not t['live']:
            continue
        L, V = t['live'], t['vanilla']
        if not all(MAP_MTD.match(x) for x in mtds):
            continue
        if not L['label'].endswith('DXT1'):
            continue
        rc4 = bool(V) and V['md5'] != L['md5']
        # p5 of R on the TOP mip (what the camera sees up close, where the player light is), not the <=512 mip
        _, _, dds = AS.load(idx, t['name'], 'live')
        rtop = AS.A.decode(dds, 1 << 14)[..., 0]
        p5 = float(np.percentile(rtop, 5))
        f = max(0.0, (a.r_floor - p5) / (1 - p5)) if p5 < 1 else 0.0
        if a.b_mode == 'vanilla':
            s = min(1.0, max(V['mean'][2] if V else 0, 1 / 31.0) / L['mean'][2]) if rc4 and L['mean'][2] > 0 else 1.0
        elif a.b_mode == 'keep':
            s = 1.0
        else:
            s = float(a.b_mode)
        if f < 0.01 and s > 0.95:
            continue
        sel.append(dict(name=t['name'], arc=L['arc'], md5=L['md5'], rc4=rc4, f=round(f, 4), s=round(s, 4),
                        mtds=sorted(mtds), before=dict(R_p5_top=round(p5, 3), R_p5_p50_p95=[L['p5'][0], L['p50'][0], L['p95'][0]],
                                                       B_mean=L['mean'][2], glint=L.get('glint'), sssr=L.get('sssr'),
                                                       sheen=L.get('sheen'))))
    return sel


# ------------------------------------------------------------------ build
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--set', choices=('m2000', 'm13'), default='m2000')
    ap.add_argument('--r-floor', type=float, default=0.45)
    ap.add_argument('--b-mode', default='vanilla')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--out', default=os.path.join(HERE, 'staging'), help='staging folder (default m13_spec_audit/staging)')
    a = ap.parse_args()
    global STAGE
    STAGE = os.path.abspath(a.out)
    sel = plan(a)
    print('%d spec maps selected (set %s, r_floor %.2f, b_mode %s)' % (len(sel), a.set, a.r_floor, a.b_mode))
    for t in sel:
        print('  %-26s %-26s rc4 %-5s f %.3f s %.3f  R %s B %.3f' % (t['name'], t['arc'], t['rc4'], t['f'], t['s'],
                                                                   t['before']['R_p5_p50_p95'], t['before']['B_mean']))
    if a.dry_run:
        return
    by_arc = collections.defaultdict(list)
    for t in sel:
        by_arc[t['arc']].append(t)
    os.makedirs(os.path.join(STAGE, 'previews'), exist_ok=True)
    man = dict(params=vars(a), archives={})
    for arc, ts in sorted(by_arc.items()):
        src = os.path.join(ROOT, arc)
        names = {t['name'].lower(): t for t in ts}
        entry = dict(live_md5=None, textures={})

        def do_tpf(tpf):
            rep = {}
            for x in S.tpf_read(tpf):
                t = names.get(x['name'].lower())
                if not t:
                    continue
                assert md5b(x['dds']) == t['md5'], ('live texture changed since the scan', x['name'])
                new, bs = transform_dxt1(x['dds'], t['f'], t['s'])
                err, img = chk(x['dds'], new, t['f'], t['s'])
                st = AS.chan(img.reshape(-1, 4))
                r, b = img[..., 0].ravel(), img[..., 2].ravel()
                f0 = 0.2 * b
                aa = np.maximum(r, 0.014) ** 2
                after = dict(R_p5_p50_p95=[st['p5'][0], st['p50'][0], st['p95'][0]], B_mean=st['mean'][2],
                             glint=round(float(((r < 0.25) & (f0 >= 0.02)).mean()), 4),
                             sssr=round(float((r * r < 0.2).mean()), 4),
                             sheen=round(float(np.minimum(0.25 * f0 / aa ** 2, 10).mean()), 4))
                for tag, dd in (('top_before', x['dds']), ('top_after', new)):
                    q = AS.A.decode(dd, 1 << 14).reshape(-1, 4)
                    after[tag] = dict(glint=round(float(((q[:, 0] < 0.25) & (0.2 * q[:, 2] >= 0.02)).mean()), 4),
                                      sssr=round(float((q[:, 0] ** 2 < 0.2).mean()), 4),
                                      R_p5=round(float(np.percentile(q[:, 0], 5)), 3))
                u8 = (np.clip(AS.A.decode(new, 256), 0, 1) * 255).astype(np.uint8)
                tiles = [Image.fromarray(u8[:, :, :3], 'RGB')] + [Image.fromarray(u8[:, :, i], 'L').convert('RGB') for i in range(4)]
                tw, th = tiles[0].size
                sheet = Image.new('RGB', (tw * 5, th))
                for i, tl in enumerate(tiles):
                    sheet.paste(tl, (i * tw, 0))
                sheet.save(os.path.join(STAGE, 'previews', x['name'] + '__staged.png'))
                rep[x['name']] = (x['format'], new)
                entry['textures'][x['name']] = dict(f=t['f'], s=t['s'], rc4=t['rc4'], mtds=t['mtds'], before=t['before'],
                                                    after=after, endpoint_err_rgb=err, blocks=bs,
                                                    old_md5=t['md5'], new_md5=md5b(new), fmt=x['format'])
            return S.tpf_rebuild(tpf, rep) if rep else tpf

        out_dir = os.path.join(STAGE, os.path.dirname(arc))
        os.makedirs(out_dir, exist_ok=True)
        if arc.endswith('.tpfbhd'):
            h, d = open(src, 'rb').read(), open(src[:-3] + 'bdt', 'rb').read()
            entry['live_md5'] = {os.path.basename(arc): md5b(h), os.path.basename(arc)[:-3] + 'bdt': md5b(d)}
            rep = {}
            for e in MAO.bhf3_entries(h):
                base = os.path.basename(e['name'].replace(chr(92), '/'))
                key = (base[:-8] if base.lower().endswith('.tpf.dcx') else base.rsplit('.', 1)[0]).lower()
                if key not in names:
                    continue
                raw = d[e['off']:e['off'] + e['size']]
                hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
                nt = do_tpf(tpf)
                rep[e['i']] = S.dcx_write(hdr, nt) if hdr else nt
            nh, nd = MAO.bxf3_rebuild(h, d, rep)
            open(os.path.join(out_dir, os.path.basename(arc)), 'wb').write(nh)
            open(os.path.join(out_dir, os.path.basename(arc)[:-3] + 'bdt'), 'wb').write(nd)
            entry['new_md5'] = {os.path.basename(arc): md5b(nh), os.path.basename(arc)[:-3] + 'bdt': md5b(nd)}
        else:
            raw = open(src, 'rb').read()
            entry['live_md5'] = {os.path.basename(arc): md5b(raw)}
            hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
            nt = do_tpf(tpf)
            nb = S.dcx_write(hdr, nt) if hdr else nt
            open(os.path.join(out_dir, os.path.basename(arc)), 'wb').write(nb)
            entry['new_md5'] = {os.path.basename(arc): md5b(nb)}
        missing = set(names) - {k.lower() for k in entry['textures']}
        assert not missing, ('not found in', arc, missing)
        man['archives'][arc] = entry
        print('%s: %d textures rewritten' % (arc, len(entry['textures'])))
    # re-read the staged archives: every other texture byte-identical, rewritten ones still DXT1 / same size / mips
    for arc, entry in man['archives'].items():
        sp = os.path.join(STAGE, arc)
        if arc.endswith('.tpfbhd'):
            h0, d0 = open(os.path.join(ROOT, arc), 'rb').read(), open(os.path.join(ROOT, arc)[:-3] + 'bdt', 'rb').read()
            h1, d1 = open(sp, 'rb').read(), open(sp[:-3] + 'bdt', 'rb').read()
            E0, E1 = MAO.bhf3_entries(h0), MAO.bhf3_entries(h1)
            assert [e['name'] for e in E0] == [e['name'] for e in E1]
            pairs = [(S.maybe_dcx(d0[x['off']:x['off'] + x['size']]), S.maybe_dcx(d1[y['off']:y['off'] + y['size']])) for x, y in zip(E0, E1)]
        else:
            pairs = [(S.maybe_dcx(open(os.path.join(ROOT, arc), 'rb').read()), S.maybe_dcx(open(sp, 'rb').read()))]
        same = changed = 0
        for t0, t1 in pairs:
            for x, y in zip(S.tpf_read(t0), S.tpf_read(t1)):
                assert x['name'] == y['name'] and x['format'] == y['format'] and len(x['dds']) == len(y['dds'])
                assert x['dds'][:128] == y['dds'][:128]
                if x['dds'] == y['dds']:
                    same += 1
                else:
                    assert x['name'] in entry['textures'], ('unexpected change', x['name'])
                    changed += 1
        entry['verify'] = dict(unchanged=same, rewritten=changed)
        print('verify %s: %d rewritten, %d byte-identical' % (arc, changed, same))
    json.dump(man, open(os.path.join(STAGE, 'manifest.json'), 'w'), indent=1)
    print('manifest ->', os.path.join(STAGE, 'manifest.json'))


if __name__ == '__main__':
    main()
