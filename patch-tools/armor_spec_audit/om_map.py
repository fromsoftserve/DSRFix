"""Maps lane: spec maps at albedo resolution (BC1/DXT1 ONLY) + 2x gated BC5 normals for one block's texture
archives (map/<blk>/<blk>_000N.tpfbhd/.tpfbdt). Pilot block: m10 (Depths, Undead Burg/Parish, Firelink).

    py -3 om_map.py inventory m10   -> work/om/map_m10_inventory.json
    py -3 om_map.py build m10       -> work/om/map/m10/{spec,normal}/*.dds, work/om/map_m10_report.json,
                                       sheets/om/map_m10/*.png
    py -3 om_map.py pack m10        -> staged_om/map/m10/<blk>_000N.tpfbhd/.tpfbdt + manifest.json
Nothing is installed.

Base = the LIVE archives (they carry the installed fixes: all-areas PTDE albedo match + spec R/B back to QLOC,
Firelink demetal, wallwhite cross-block entries, heightmap-pilot _h, user repacks). Never original/map (that is the
pre-material-AO snapshot, older than those installs).

Per spec map (map FLVERs are one MTD per material and tile, so there is no mesh class split):
  R/G/B = live, upsampled to the albedo size when smaller: bicubic (toroidal) + albedo-guided filter in the new
          octave only. G is NOT re-decided (the metal pass was user-decided 2026-11-22: 62 demetalled, 23 vetoed).
  B/R   = with a REAL PTDE spec (same name in the PTDE block archive, >= 1/4 albedo size, not flat, albedo aligned):
          dielectric B redistributed per texel by PTDE (P / median, 0.5-1.5) and R pushed toward 0.95 where PTDE is
          far darker than its median. No F0 retarget (map B 0.03-0.13 at SpcPow 1 is the restored QLOC look).
  A     = 255. Encoded DXT1 with a full mip chain; punch-through blocks refused (emissive risk).
Normals: only where the normal is exactly half the albedo; learned albedo->relief gate (|corr| >= 0.15); wrap mode.
Packing: tpf_pack.plan_add(mode='replace') (append-only BDT; untouched entries keep offset and bytes), each new
entry re-uses the replaced entry's own TPF fields and DCX header; tpf_pack.verify_add on every archive.
"""
import sys, os, json, glob, collections, struct, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from om_common import *
import tpf_pack as T
sys.path.insert(0, os.path.join(HERE, '..', 'albedo_audit'))

MAPD = os.path.join(GAME, 'map')
SAT_METAL, ROUGH_MAX = 0.22, 0.95


def paths(blk):
    ow = os.path.join(OMW, 'map', blk)
    for d in ('spec', 'normal'): os.makedirs(os.path.join(ow, d), exist_ok=True)
    sh = os.path.join(SHEETS, 'map_' + blk); os.makedirs(sh, exist_ok=True)
    st = os.path.join(STAGE, 'map', blk); os.makedirs(st, exist_ok=True)
    return dict(ow=ow, sh=sh, st=st, inv=os.path.join(OMW, 'map_%s_inventory.json' % blk),
                rep=os.path.join(OMW, 'map_%s_report.json' % blk), man=os.path.join(st, 'manifest.json'))


def archives(blk):
    return sorted(glob.glob(os.path.join(MAPD, blk, '%s_[0-9][0-9][0-9][0-9].tpfbhd' % blk)))


def block_index(blk):
    """base name (lower) -> list of dict(arc, entry, off, size)."""
    idx = collections.defaultdict(list)
    for hp in archives(blk):
        m = T.bhf3_parse(open(hp, 'rb').read())
        for i, e in enumerate(m['entries']):
            idx[T.entry_base(e['name']).lower()].append(dict(arc=os.path.basename(hp), entry=e['name'], i=i,
                                                             off=e['off'], size=e['size']))
    return idx


def read_entry(blk, src):
    with open(os.path.join(MAPD, blk, src['arc'][:-3] + 'bdt'), 'rb') as f:
        f.seek(src['off']); raw = f.read(src['size'])
    hdr, t = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
    return raw, hdr, t


def entry_dds(blk, src):
    raw, hdr, t = read_entry(blk, src)
    nm, dds, fmt, fl, ht = T.tpf_fields(t)
    return dds, fmt


def dims(dds):
    return struct.unpack_from('<I', dds, 16)[0], struct.unpack_from('<I', dds, 12)[0]


# ------------------------------------------------------------------ inventory
def bindings(blk):
    """spec name (lower) -> sorted MTDs that bind it (map FLVERs of the block + every obj FLVER)."""
    b = collections.defaultdict(set); dif_of = {}
    for dom in ('map', 'obj'):
        p = os.path.join(WORK, 'domains', dom + '.json')
        if not os.path.exists(p): continue
        for r in json.load(open(p)):
            if dom == 'map' and not r['c'].startswith(blk + '_'): continue
            if r.get('spec'):
                b[r['spec'].lower()].add(r['mtd'].split(S.SEP)[-1])
                if r.get('dif'): dif_of.setdefault(r['spec'].lower(), r['dif'].lower())
    return b, dif_of


def inventory(blk):
    P = paths(blk)
    idx = block_index(blk)
    bind, dif_of = bindings(blk)
    out = []
    for n in sorted(idx):
        if not n.endswith('_s'): continue
        srcs = idx[n]
        alb = n[:-2] if n[:-2] in idx else dif_of.get(n) if dif_of.get(n) in idx else None
        r = dict(spec=n, copies=srcs, albedo=alb, mtds=sorted(bind.get(n, [])))
        for s in srcs:
            d, fmt = entry_dds(blk, s); s['md5'] = md5(d); s['fmt'] = O.fmt_label(fmt, d); s['wh'] = dims(d)
        if len({s['md5'] for s in srcs}) > 1:
            r['variants'] = len({s['md5'] for s in srcs})
        s0 = srcs[0]
        if alb:
            ad, _ = entry_dds(blk, idx[alb][0]); r['albedo_wh'] = dims(ad)
        nn = (alb + '_n') if alb and (alb + '_n') in idx else None
        if nn:
            nd, nf = entry_dds(blk, idx[nn][0]); r['normal'] = nn; r['normal_wh'] = dims(nd); r['normal_fmt'] = O.fmt_label(nf, nd)
        d, fmt = entry_dds(blk, s0)
        x = decode(d).astype(np.float32) / 255
        r['grey'] = round(float(np.mean((np.abs(x[..., 0] - x[..., 1]) < .04) & (np.abs(x[..., 1] - x[..., 2]) < .04))), 3)
        r['mean'] = [round(float(v), 3) for v in x.reshape(-1, 4).mean(0)]
        r['metal_frac'] = round(float((x[..., 1] >= .5).mean()), 4)
        infos = [mtd_info(m) for m in r['mtds']]
        st = 'build'
        if not alb: st = 'skip: no albedo in the block archives'
        elif r['mtds'] and not any(i['samples_spec'] for i in infos): st = 'skip: no binding MTD samples g_Specular'
        if 'DXT1' not in s0['fmt']: st = 'report: %s spec (PTDE-style by format, rule 6)' % s0['fmt']
        elif r['grey'] > 0.6 and r['mean'][0] < 0.5: st = 'report: grey PTDE-style content in DXT1'
        if not r['mtds']: r['unbound'] = True
        r['status'] = st
        out.append(r)
    json.dump(out, open(P['inv'], 'w'), indent=1)
    c = collections.Counter(r['status'].split(':')[0] for r in out)
    half = sum(1 for r in out if r['status'] == 'build' and r.get('albedo_wh') and r['copies'][0]['wh'][0] < r['albedo_wh'][0])
    nhalf = sum(1 for r in out if r['status'] == 'build' and r.get('normal_wh') and r['normal_wh'][0] * 2 == r['albedo_wh'][0]
                and r['normal_wh'][1] * 2 == r['albedo_wh'][1])
    print('%s: %d spec maps: %s; spec below albedo size %d; normal half %d; unbound %d; multi-variant %d' % (
        blk, len(out), dict(c), half, nhalf, sum(1 for r in out if r.get('unbound')), sum(1 for r in out if r.get('variants'))))
    for r in out:
        if r['status'] not in ('build',) and not r['status'].startswith('skip: no albedo'):
            print('  %-36s %s' % (r['spec'], r['status']))


# ------------------------------------------------------------------ PTDE (block archives, same names)
_PTI = {}
def ptde_dds(blk, name):
    if blk not in _PTI:
        import albedo_audit as AA
        pt = AA.Ptde()
        _PTI[blk] = (pt, AA.build_index(pt, [blk], []), AA)
    pt, idx, AA = _PTI[blk]
    ss = [s for s in idx.get(name.lower(), []) if s['tree'] == 'ptde']
    if not ss: return None
    try:
        return AA.load_dds(pt, ss[0], name)[1]
    except Exception:
        return None


def ptde_real(blk, alb, sn, A):
    ps, pa = ptde_dds(blk, sn), ptde_dds(blk, alb)
    if ps is None or pa is None:
        return None, 'no PTDE texture'
    h, w = A.shape[:2]
    pw, ph = dims(ps)
    if pw * 4 < w or ph * 4 < h:
        return None, 'PTDE spec %dx%d is a dummy/too small' % (pw, ph)
    g = np.asarray(Image.fromarray(decode(ps)[..., :3].mean(-1).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255
    if g.std() < 0.015:
        return None, 'PTDE spec flat (std %.3f)' % g.std()
    pal = np.asarray(Image.fromarray(decode(pa)[..., :3]).convert('L').resize((w, h), Image.BILINEAR), np.float32)
    da = A[..., :3].astype(np.float32).mean(-1)
    c = float(np.corrcoef(pal[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ctl = float(np.corrcoef(np.roll(pal, w // 8, 1)[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    if not ((c >= 0.55 and c - ctl >= 0.15) or (c >= 0.35 and c - ctl >= 0.25)):
        return None, 'PTDE albedo not aligned (corr %.2f ctl %.2f)' % (c, ctl)
    # PTDE map specs are low-res DXT1: soften block/threshold edges before using them per texel
    g = ND.gaussian_filter(g, max(1.0, 0.75 * w / pw), mode='wrap')
    return g, 'PTDE real, corr %.2f' % c


# ------------------------------------------------------------------ build
def build(blk):
    P = paths(blk)
    inv = json.load(open(P['inv']))
    idx = block_index(blk)
    rep = {}
    t0 = time.time()
    for r in inv:
        if r['status'] != 'build': continue
        n = r['spec']
        A = decode(entry_dds(blk, idx[r['albedo']][0])[0]); h, w = A.shape[:2]
        st = dict(albedo=r['albedo'], albedo_wh=[w, h])
        for vi, md in enumerate(sorted({s['md5'] for s in r['copies']})):
            src = next(s for s in r['copies'] if s['md5'] == md)
            sd, fmt = entry_dds(blk, src)
            V = decode(sd)
            key = n if vi == 0 else '%s__v%d' % (n, vi)
            sw, sh = dims(sd)
            if (w % sw) or (h % sh) or w < sw:
                st[key] = dict(result='skip: spec %dx%d vs albedo %dx%d not an integer upscale' % (sw, sh, w, h)); continue
            guide = lum01(A)
            R0, G0, B0 = up_channels(V, w, h, guide, True)
            Pg, pwhy = ptde_real(blk, r['albedo'], n, A)
            R, G, B = R0.copy(), G0.copy(), B0.copy()
            if Pg is not None:
                diel = G0 < .5
                med = max(0.02, float(np.median(Pg[diel]))) if diel.any() else 0.02
                t = np.clip(Pg / med, 0.5, 1.5)
                B[diel] = np.clip(B0[diel] * t[diel], 0, 1)
                upr = np.clip(1.0 - Pg / (0.3 * med), 0.0, 1.0)
                R[diel] = R[diel] + (ROUGH_MAX - R[diel]) * upr[diel]
            rgba = (np.clip(np.stack([R, G, B, np.ones_like(R)], -1), 0, 1) * 255 + 0.5).astype(np.uint8)
            s = dict(src_md5=md, archives=sorted({c['arc'] for c in r['copies'] if c['md5'] == md}), ptde=pwhy,
                     spec_wh=[sw, sh], metal_frac=round(float((G >= .5).mean()), 4))
            if (sw, sh) == (w, h) and Pg is None:
                s['result'] = 'unchanged (same size, no PTDE)'
            else:
                dds, err = encode_bc1(rgba, os.path.join(P['ow'], 'spec', key + '.dds'))
                # BC1 error on metal edges (G transitions)
                dec = decode(dds)[..., 1].astype(np.int16)
                edge = ND.binary_dilation(np.abs(np.gradient((G >= .5).astype(np.float32))[0]) + np.abs(np.gradient((G >= .5).astype(np.float32))[1]) > 0, iterations=1)
                s.update(result='built', md5=md5(dds), bc1_err=err, bytes_added=len(dds) - len(sd),
                         g_edge_err=round(float(np.abs(dec - rgba[..., 1].astype(np.int16))[edge].mean()), 2) if edge.any() else None)
                spec_preview(key, A, V, rgba, os.path.join(P['sh'], 'spec_%s.png' % key), tiled=True, note=pwhy)
            st[key] = s
        nn = r.get('normal')
        if nn and r['normal_wh'][0] * 2 == w and r['normal_wh'][1] * 2 == h:
            nsrc = idx[nn][0]
            nd, nf = entry_dds(blk, nsrc)
            out, ns = normal_2x(A, nd, wrap=True)
            shd = ns.pop('shade', None)
            if out:
                open(os.path.join(P['ow'], 'normal', nn + '.dds'), 'wb').write(out)
                ns.update(md5=md5(out), src_md5=md5(nd), bytes_added=len(out) - len(nd))
                ux, uy, X, Y = shd
                Hh, Ww = X.shape
                # seam check: 2x2 tile, 512 crop centred on the tile corner
                tile = lambda a: np.tile(a, (2, 2))
                cy, cx = Hh, Ww
                sl = (slice(cy - 256, cy + 256), slice(cx - 256, cx + 256))
                Image.fromarray(np.concatenate([np.tile(A[..., :3], (2, 2, 1))[sl],
                                                np.repeat(shade(tile(ux), tile(uy))[sl][..., None], 3, 2),
                                                np.repeat(shade(tile(X), tile(Y))[sl][..., None], 3, 2)], 1)).save(
                    os.path.join(P['sh'], 'normal_%s.png' % nn))
            st['normal'] = dict(name=nn, **ns)
        rep[n] = st
        built = [k for k, v in st.items() if isinstance(v, dict) and v.get('result') == 'built']
        print('%-34s %s %s %s' % (n, 'built' if built else '-', st.get(n, {}).get('ptde', ''),
                                  ('normal ' + (st['normal'].get('skip') or 'built')) if 'normal' in st else ''), flush=True)
        json.dump(rep, open(P['rep'], 'w'), indent=1)
    print('done %.0fs' % (time.time() - t0))


# ------------------------------------------------------------------ pack
def pack(blk):
    P = paths(blk)
    rep = json.load(open(P['rep']))
    new = {}                                        # (base lower, src md5) -> dds
    idx = block_index(blk)
    alb_need = {}                                   # normal base -> (albedo base, md5 of the albedo it was built on)
    for n, st in rep.items():
        if 'normal' in st and 'md5' in st['normal']:
            a = st['albedo']; alb_need[st['normal']['name'].lower()] = (a, md5(entry_dds(blk, idx[a][0])[0]))
        for k, v in st.items():
            if not isinstance(v, dict): continue
            if k == 'normal':
                if 'md5' in v:
                    b = open(os.path.join(P['ow'], 'normal', v['name'] + '.dds'), 'rb').read()
                    assert md5(b) == v['md5'], ('stale', v['name'])
                    new[(v['name'].lower(), v['src_md5'])] = b
            elif v.get('result') == 'built':
                b = open(os.path.join(P['ow'], 'spec', k + '.dds'), 'rb').read()
                assert md5(b) == v['md5'], ('stale', k)
                new[(n.lower(), v['src_md5'])] = b
    # normals whose generated height (heightmap pilot, integrated FROM the current normal) is installed in this
    # block: a doubled normal would no longer match its _h -> left alone (regenerate _h first if wanted)
    gen = {os.path.basename(p)[:-6].lower() for p in glob.glob(os.path.join(HERE, '..', 'metal_roughness_patch', 'work', 'mapheight', 'heights', '*_h.dds'))}
    gen_live = {n[:-2] for n in idx if n.endswith('_h') and n[:-2] in gen}
    # a normal bound (survey, layer-1 slots) together with any OTHER albedo carries the wrong surface's detail
    nrm_difs = collections.defaultdict(set)
    for dom in ('map', 'obj'):
        pth = os.path.join(WORK, 'domains', dom + '.json')
        if not os.path.exists(pth): continue
        for r in json.load(open(pth)):
            if dom == 'map' and not r['c'].startswith(blk + '_'): continue
            if r.get('nrm') and r.get('dif'): nrm_difs[r['nrm'].lower()].add(r['dif'].lower())
    man, skipped = {}, []
    for hp in archives(blk):
        h0 = open(hp, 'rb').read()
        bdt0 = hp[:-3] + 'bdt'
        size0, md50 = os.path.getsize(bdt0), T.md5_file(bdt0)
        items, names = [], []
        for e in T.bhf3_parse(h0)['entries']:
            raw, hdr, t = read_entry(blk, dict(arc=os.path.basename(hp), off=e['off'], size=e['size']))
            nm, dds, fmt, fl, ht = T.tpf_fields(t)
            k = (T.entry_base(e['name']).lower(), md5(dds))
            if k not in new: continue
            if nm.lower() != k[0]:                  # user repack: entry name != TPF texture name; leave it
                skipped.append([os.path.basename(hp), e['name'], 'TPF texture name %s != entry name' % nm]); continue
            if not k[0].startswith(blk + '_'):      # cross-block copy (home block elsewhere): stays identical to its home
                skipped.append([os.path.basename(hp), e['name'], 'cross-block copy, home block not in this pilot']); continue
            if k[0].endswith('_n') and k[0][:-2] in gen_live:
                skipped.append([os.path.basename(hp), e['name'], 'generated _h installed for this surface (heightmap pilot)']); continue
            if k[0] in alb_need and nrm_difs.get(k[0], set()) - {alb_need[k[0]][0].lower()}:
                skipped.append([os.path.basename(hp), e['name'], 'normal shared with other albedos: %s' % sorted(nrm_difs[k[0]])]); continue
            if k[0] in alb_need:                    # a 2x normal only next to the albedo it was built against
                a, am = alb_need[k[0]]
                here = [x for x in idx.get(a, []) if x['arc'] == os.path.basename(hp)]
                if here and md5(entry_dds(blk, here[0])[0]) != am:
                    skipped.append([os.path.basename(hp), e['name'], 'albedo copy here differs']); continue
            nd = new[k]
            if dds[84:88] == b'DXT1' or nd[84:88] == b'DXT1':
                assert nd[84:88] == b'DXT1', ('spec must stay DXT1', e['name'])
                T.check_bc1(nm, nd)
            tpf = T.tpf_build(nm, nd, fmt, fl, ht)
            blob = S.dcx_write(hdr, tpf) if hdr is not None else tpf
            items.append((e['name'], blob)); names.append(nm)
        if not items: continue
        h1, tail, rr = T.plan_add(h0, size0, items, mode='replace')
        out_h = os.path.join(P['st'], os.path.basename(hp)); out_b = out_h[:-3] + 'bdt'
        open(out_h, 'wb').write(h1)
        T.write_bdt(bdt0, out_b, tail)
        probs = T.verify_add(h0, size0, md50, h1, out_b, items)
        if probs:
            raise SystemExit('%s: %s' % (hp, probs[:5]))
        # decode check of every replaced texture from the staged bytes
        m1 = {e['name']: e for e in T.bhf3_parse(h1)['entries']}
        with open(out_b, 'rb') as f:
            for name, blob in items:
                e = m1[name]; f.seek(e['off']); got = f.read(e['size'])
                _, dds, fmt, _, _ = T.tpf_fields(S.maybe_dcx(got)); decode(dds)
        man[os.path.basename(hp)] = dict(live_bhd=md5(h0), live_bdt_size=size0, live_bdt=md50,
                                        staged_bhd=md5(h1), staged_bdt=T.md5_file(out_b), staged_bdt_size=os.path.getsize(out_b),
                                        appended=len(tail), textures=sorted(names))
        print(os.path.basename(hp), len(items), 'replaced, +%.1f MB' % (len(tail) / 2 ** 20), flush=True)
    json.dump(man, open(P['man'], 'w'), indent=1)
    json.dump(skipped, open(os.path.join(P['st'], 'skipped.json'), 'w'), indent=1)
    for x in skipped: print('  skipped', x)
    placed = {(n.lower()) for m in man.values() for n in m['textures']}
    print('staged %d archives; %d textures; unplaced %s' % (len(man), len(placed), sorted({k[0] for k in new} - placed)[:10]))


if __name__ == '__main__':
    {'inventory': inventory, 'build': build, 'pack': pack}[sys.argv[1]](sys.argv[2])
