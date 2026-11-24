"""Grey PTDE-style / all-zero data sitting in PACKED (workflow-0) spec slots -> proper packed maps (user decision
2026-11-23, same intent as o0110_spec_restore.py; none of these has a packed vanilla copy to restore).

    py -3 om_fixmirror.py build   -> work/om/fixmirror/*.dds, sheets/om/fixmirror/*.png, work/om/fixmirror/report.json
    py -3 om_fixmirror.py pack    -> staged_om/fix_mirror/{obj,map/m10}/... + manifest.json (obj/m10 manifest formats)
Built against the CURRENT live files (after the lane install). Nothing is installed.

Read as packed, grey spec data gives R ~0.01-0.1 (near-mirror), G ~= B ~= grey; all-zero dummies also carry
alpha 0 (DXT1 transparent black -> emissive term (1-A)*10). Conversion, all DXT1, alpha 255:
  grey content (P = mean RGB, the PTDE-style spec intensity), upsampled to albedo size like the fleet:
      G = 0 (no metal: rat, rust stain, stone, blood decal, placeholder)
      B = target * clip(P / 0.08, 0.05, 1.5)   (rule 3; target = class F0 through SpcPow for C_/P_ low-power
          MTDs, else the median B of the live packed m10 specs, so it sits with its neighbours)
      R = 0.95 - 0.5 * clip(P / 0.25, 0, 1)    (dark PTDE = rough; bright wet bits down to 0.45)
  all-zero dummies: flat R / B = median of the live packed m10 specs, G 0.
"""
import sys, os, json, glob, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from om_common import *
import tpf_pack as T
import om_map

FW = os.path.join(OMW, 'fixmirror'); os.makedirs(FW, exist_ok=True)
SH = os.path.join(SHEETS, 'fixmirror'); os.makedirs(SH, exist_ok=True)
ST = os.path.join(STAGE, 'fix_mirror')
REP = os.path.join(FW, 'report.json')
OBJ = os.path.join(GAME, 'obj')
OBJ_T = {'o8549.objbnd.dcx': ['o8549_rat_s'], 'o0100.objbnd.dcx': ['m10_00_rust_copy_s'], 'o4215.objbnd.dcx': ['o4212_s'],
         'o0016.objbnd.dcx': None, 'o0019.objbnd.dcx': None}          # None = every *_s (DSFBX placeholders)
MAP_T = ['m10_decal_floor_blood_01_s', 'm10_muddiness_01_s', 'm10_muddiness_02_s', 'm10_wall_building_12_s', 'm10_wood_passage_02_s']
F0_LOW = {'leather': 0.04, 'dull': 0.02, 'cloth': 0.03}


def map_median():
    inv = json.load(open(os.path.join(OMW, 'map_m10_inventory.json')))
    m = np.array([r['mean'] for r in inv if r['status'] == 'build'])
    return float(np.median(m[:, 0])), float(np.median(m[:, 2]))


def convert(S_, A, mtd, r_med, b_med):
    """S_: current spec RGBA uint8; A: albedo RGBA -> (rgba uint8 at albedo size, kind)."""
    x = S_.astype(np.float32) / 255
    h, w = A.shape[:2]
    info = mtd_info(mtd)
    if x[..., :3].max() < 0.01:                                   # all-zero dummy: flat, keep its own size
        h, w = x.shape[:2]
        R = np.full((h, w), r_med, np.float32); B = np.full((h, w), b_med, np.float32); kind = 'zero dummy -> flat median'
    else:
        P = x[..., :3].mean(-1)
        P = resize_f(P, w, h) if P.shape != (h, w) else P
        if P.shape != (h, w): raise ValueError
        lo = info['spc'] < 0.75
        tgt = min(1.0, F0_LOW.get(info['cls'], 0.04) / (0.2 * info['spc'])) if lo else b_med
        B = np.minimum(tgt * np.clip(P / 0.08, 0.05, 1.5), 1.0)
        R = 0.95 - 0.5 * np.clip(P / 0.25, 0, 1)
        kind = 'grey -> packed (target B %.3f, %s)' % (tgt, 'class F0 via SpcPow %.2g' % info['spc'] if lo else 'm10 median')
    rgba = (np.clip(np.stack([R, np.zeros_like(R), B, np.ones_like(R)], -1), 0, 1) * 255 + .5).astype(np.uint8)
    return rgba, kind


def build():
    r_med, b_med = map_median()
    rep = dict(median=dict(R=r_med, B=b_med), obj={}, map={})
    inv = {r['spec']: r for r in json.load(open(os.path.join(OMW, 'obj_inventory.json')))['pairs']}
    for arch, names in OBJ_T.items():
        t, _ = load_archive(os.path.join(OBJ, arch))
        for n in names or sorted(k for k in t if k.endswith('_s')):
            u = next(u for u in inv[n]['uses'] if u['archive'] == arch)
            A = decode(t[u['albedo']]['dds'])
            rgba, kind = convert(decode(t[n]['dds']), A, u['mtd'], r_med, b_med)
            dds, err = encode_bc1(rgba, os.path.join(FW, n + '.dds'))
            spec_preview(n, A, decode(t[n]['dds']), rgba, os.path.join(SH, 'spec_%s.png' % n), note=kind)
            rep['obj'][n] = dict(archive=arch, src_md5=md5(t[n]['dds']), md5=md5(dds), kind=kind, mtd=u['mtd'],
                                 size=list(rgba.shape[1::-1]), bc1_err=err,
                                 R=round(float(rgba[..., 0].mean() / 255), 3), B=round(float(rgba[..., 2].mean() / 255), 3))
            print(arch, n, kind, rep['obj'][n]['size'], 'R %.2f B %.3f' % (rep['obj'][n]['R'], rep['obj'][n]['B']))
    idx = om_map.block_index('m10')
    minv = {r['spec']: r for r in json.load(open(os.path.join(OMW, 'map_m10_inventory.json')))}
    for n in MAP_T:
        src = idx[n][0]
        sd, fmt = om_map.entry_dds('m10', src)
        alb = minv[n]['albedo']
        A = decode(om_map.entry_dds('m10', idx[alb][0])[0])
        mtd = (minv[n]['mtds'] or ['M[DB].mtd'])[0]
        rgba, kind = convert(decode(sd), A, mtd, r_med, b_med)
        dds, err = encode_bc1(rgba, os.path.join(FW, n + '.dds'))
        spec_preview(n, A, decode(sd), rgba, os.path.join(SH, 'spec_%s.png' % n), tiled=True, note=kind)
        rep['map'][n] = dict(archives=[s['arc'] for s in idx[n]], src_md5=md5(sd), md5=md5(dds), kind=kind,
                             mtds=minv[n]['mtds'], size=list(rgba.shape[1::-1]), bc1_err=err,
                             R=round(float(rgba[..., 0].mean() / 255), 3), B=round(float(rgba[..., 2].mean() / 255), 3))
        print('m10', n, kind, rep['map'][n]['size'], 'R %.2f B %.3f' % (rep['map'][n]['R'], rep['map'][n]['B']), minv[n]['mtds'])
    json.dump(rep, open(REP, 'w'), indent=1)


def pack():
    rep = json.load(open(REP))
    load = lambda n, v: (lambda b: (b if md5(b) == v['md5'] else (_ for _ in ()).throw(AssertionError('stale ' + n))))(open(os.path.join(FW, n + '.dds'), 'rb').read())
    # ---- obj (same verification + manifest format as om_obj.pack)
    so = os.path.join(ST, 'obj'); os.makedirs(so, exist_ok=True)
    man = {}
    by_arch = collections.defaultdict(dict)
    for n, v in rep['obj'].items():
        by_arch[v['archive']][n] = v
    for f, items in sorted(by_arch.items()):
        raw = open(os.path.join(OBJ, f), 'rb').read()
        header, d = S.dcx_read(raw)
        ents = S.bnd3_read(d)
        repl, placed = {}, []
        for i, e in enumerate(ents):
            if e['data'][:4] != b'TPF\0': continue
            tr = {}
            for x in S.tpf_read(e['data']):
                v = items.get(x['name'])
                if v is None: continue
                assert md5(x['dds']) == v['src_md5'], ('live changed since build', f, x['name'])
                assert x['format'] in (0, 1) and x['dds'][84:88] == b'DXT1', (f, x['name'])
                tr[x['name']] = (x['format'], load(x['name'], v))
            if tr:
                t = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(t)):
                    if x['name'] in tr:
                        t[0x10 + x['_k'] * 0x14 + 10] = max(1, struct.unpack_from('<I', tr[x['name']][1], 28)[0])
                repl[i] = bytes(t); placed += sorted(tr)
        assert sorted(placed) == sorted(items), (f, placed)
        out = S.dcx_write(header, S.bnd3_rebuild(d, repl))
        e1s = S.bnd3_read(S.dcx_read(out)[1])
        assert [e['name'] for e in ents] == [e['name'] for e in e1s], f
        for i, (e0, e1) in enumerate(zip(ents, e1s)):
            if i not in repl:
                assert e0['data'] == e1['data'], f; continue
            t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
            t1 = S.tpf_read(e1['data'])
            assert [x['name'] for x in S.tpf_read(e0['data'])] == [x['name'] for x in t1], f
            for x in t1:
                if x['name'] in items:
                    assert x['dds'] == load(x['name'], items[x['name']]) and x['format'] == t0[x['name']]['format']
                    assert decode(x['dds'])[..., 3].min() == 255
                else:
                    assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format'], (f, x['name'])
        open(os.path.join(so, f), 'wb').write(out)
        man[f] = dict(live=md5(raw), staged=md5(out), textures=sorted(placed))
        print('obj', f, len(placed))
    json.dump(man, open(os.path.join(so, 'manifest.json'), 'w'), indent=1)
    # ---- map m10 (same tpf_pack replace + verify_add + manifest format as om_map.pack)
    sm = os.path.join(ST, 'map', 'm10'); os.makedirs(sm, exist_ok=True)
    mman = {}
    want = {n.lower(): v for n, v in rep['map'].items()}
    for hp in om_map.archives('m10'):
        h0 = open(hp, 'rb').read()
        bdt0 = hp[:-3] + 'bdt'
        size0, md50 = os.path.getsize(bdt0), T.md5_file(bdt0)
        items, names = [], []
        for e in T.bhf3_parse(h0)['entries']:
            b = T.entry_base(e['name']).lower()
            if b not in want: continue
            raw, hdr, t = om_map.read_entry('m10', dict(arc=os.path.basename(hp), off=e['off'], size=e['size']))
            nm, dds, fmt, fl, ht = T.tpf_fields(t)
            assert nm.lower() == b and md5(dds) == want[b]['src_md5'], ('live changed since build', e['name'])
            nd = load(nm, want[b]); T.check_bc1(nm, nd)
            items.append((e['name'], S.dcx_write(hdr, T.tpf_build(nm, nd, fmt, fl, ht)) if hdr is not None else T.tpf_build(nm, nd, fmt, fl, ht)))
            names.append(nm)
        if not items: continue
        h1, tail, rr = T.plan_add(h0, size0, items, mode='replace')
        out_h = os.path.join(sm, os.path.basename(hp)); out_b = out_h[:-3] + 'bdt'
        open(out_h, 'wb').write(h1); T.write_bdt(bdt0, out_b, tail)
        probs = T.verify_add(h0, size0, md50, h1, out_b, items)
        if probs: raise SystemExit('%s: %s' % (hp, probs[:5]))
        m1 = {e['name']: e for e in T.bhf3_parse(h1)['entries']}
        with open(out_b, 'rb') as fh:
            for name, blob in items:
                e = m1[name]; fh.seek(e['off'])
                _, dds, _, _, _ = T.tpf_fields(S.maybe_dcx(fh.read(e['size']))); assert decode(dds)[..., 3].min() == 255
        mman[os.path.basename(hp)] = dict(live_bhd=md5(h0), live_bdt_size=size0, live_bdt=md50, staged_bhd=md5(h1),
                                         staged_bdt=T.md5_file(out_b), staged_bdt_size=os.path.getsize(out_b),
                                         appended=len(tail), textures=sorted(names))
        print('m10', os.path.basename(hp), names, '+%d bytes' % len(tail))
    json.dump(mman, open(os.path.join(sm, 'manifest.json'), 'w'), indent=1)
    placed = {n.lower() for m in mman.values() for n in m['textures']}
    assert placed == set(want), set(want) - placed
    print('staged obj %d archives, m10 %d archives' % (len(man), len(mman)))


if __name__ == '__main__':
    {'build': build, 'pack': pack}[sys.argv[1]]()
