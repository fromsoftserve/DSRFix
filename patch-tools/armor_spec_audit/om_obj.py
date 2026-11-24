"""Objects lane: spec maps at albedo resolution + 2x gated normals for the textures obj/*.objbnd.dcx OWN
(textures bound from map archives - 92 % of obj materials - are handled with the map domain).

    py -3 om_obj.py inventory   -> work/om/obj_inventory.json (every in-archive albedo/spec pair + status)
    py -3 om_obj.py build       -> work/om/obj/spec/*.dds, work/om/obj/normal/*.dds, work/om/obj_report.json,
                                   sheets/om/obj/*.png
    py -3 om_obj.py pack        -> staged_om/obj/<archive> + staged_om/obj/manifest.json (byte-verified)
Nothing is installed.

Source per spec: the pre-RC4 copy (dsrr shader mod/rc4_backup/obj) when it holds the texture (QLOC vanilla; the
user ranks PTDE > QLOC > RC4), else live. Albedo = live (PTDE ports). Format stays DXT1 / TPF byte 1 (obj MTDs
are map-family or P_/C_ without a proven BC7 path; rule 6).

Per texel (albedo size; class from the UV raster of every material that binds the albedo, metal first):
  metal MTD (M_7Metal, C_/P_Metal, RustyDoor): QLOC G kept (rust/grime). A whole island at G~0 becomes metal
      where the albedo is grey (sat < 0.22), unless PTDE (real + aligned) is dark there.
  SpcPow < 0.75 MTD (C_/P_ leather, dull, cloth, wet): G = 0 (G=1 there renders F0 ~ (albedo*SpcPow)^2.2 ~ 0);
      grey texels QLOC marked metal become high-reflectance dielectric (B=1, R<=0.45). B = class F0 target
      through the MTD power (dull 0.02 < leather 0.04, rule 2), scaled per texel by PTDE (rule 3) when PTDE is
      real; roughness pushed to 0.95 where PTDE is dark.
  SpcPow 1 non-metal MTD (M[DB], wood, stone, glass ...): live R/G/B kept (no F0 retarget: map-family B
      0.03-0.13 is the QLOC/PTDE look the all-areas install restored). With a real PTDE spec, B is redistributed
      per texel (P / island median, 0.5-1.5) and R pushed rough where PTDE is far darker than its median.
      Wood/stone islands with G >= 0.5 are only FLAGGED.
  Texels no material covers keep the (upsampled) live values.
Upsample = bicubic + albedo-guided filter in the new octave only.
"""
import sys, os, json, re, glob, collections, struct, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from om_common import *
from islands import mat_mask

OBJ = os.path.join(GAME, 'obj')
VAN_OBJ = os.path.join(HERE, '..', 'rc4_backup', 'obj')
OW = os.path.join(OMW, 'obj'); os.makedirs(os.path.join(OW, 'spec'), exist_ok=True); os.makedirs(os.path.join(OW, 'normal'), exist_ok=True)
SH = os.path.join(SHEETS, 'obj'); os.makedirs(SH, exist_ok=True)
INV = os.path.join(OMW, 'obj_inventory.json'); REP = os.path.join(OMW, 'obj_report.json')
ST = os.path.join(STAGE, 'obj'); MAN = os.path.join(ST, 'manifest.json')
COPY_RE = re.compile(r'(^|_)(BD|AM|HD|LG|FC)_[AMF]_|^c\d{4}|_c\d{4}', re.I)   # armor/chr copies -> other lanes
PROTECTED = {'o0110_s': 'o0110_spec_restore.py installed fix (vanilla DXT1 restored 2026-11-23)'}
F0_DIEL = {'leather': 0.04, 'dull': 0.02, 'cloth': 0.03, 'wet': 0.04, 'skin': 0.028, 'other': 0.04, 'metal': 0.04}
SAT_METAL, HI_DIEL_R, ROUGH_MAX = 0.22, 0.45, 0.95
PTDE_REF = 0.08            # armor rule 3: B scaled by P/0.08


def low_pow(info):
    return info['spc'] < 0.75


# ------------------------------------------------------------------ inventory
def scan(path):
    arch = os.path.basename(path)
    try:
        texs, flvers = load_archive(path)
    except Exception as e:
        return dict(archive=arch, error=repr(e))
    uses = []
    for fname, d in flvers:
        try:
            fl = F.Flver(d); mt = mat_textures(fl)
        except Exception as e:
            uses.append(dict(archive=arch, flver=fname, error=repr(e))); continue
        for mi, m in enumerate(mt):
            dn, sn, nn = m.get('g_Diffuse'), m.get('g_Specular'), m.get('g_Bumpmap')
            if not dn or not sn or dn not in texs or sn not in texs:
                continue
            uses.append(dict(archive=arch, flver=fname, mat=mi, mtd=fl.materials[mi]['mtd'].split(S.SEP)[-1],
                             albedo=dn, spec=sn, normal=nn if nn in texs else None,
                             spec_md5=md5(texs[sn]['dds']), alb_md5=md5(texs[dn]['dds']),
                             nrm_md5=md5(texs[nn]['dds']) if nn in texs else None))
    return dict(archive=arch, uses=uses)


def van_spec(arch, sn):
    p = os.path.join(VAN_OBJ, arch)
    if os.path.exists(p):
        t, _ = load_archive(p)
        if sn in t:
            return t[sn]
    return None


def inventory():
    from multiprocessing import Pool
    files = sorted(glob.glob(os.path.join(OBJ, '*.objbnd.dcx')))
    with Pool(12) as p:
        res = p.map(scan, files, chunksize=4)
    uses = [u for r in res for u in r.get('uses', []) if 'error' not in u]
    errs = [r for r in res if 'error' in r] + [u for r in res for u in r.get('uses', []) if 'error' in u]
    groups = collections.OrderedDict()
    for u in uses:
        groups.setdefault((u['spec'].lower(), u['spec_md5']), []).append(u)
    out = []
    for (sl, smd5), us in groups.items():
        u0 = us[0]
        texs, _ = load_archive(os.path.join(OBJ, u0['archive']))
        sd = texs[u0['spec']]['dds']; ad = texs[u0['albedo']]['dds']
        sw, sh_ = struct.unpack_from('<I', sd, 16)[0], struct.unpack_from('<I', sd, 12)[0]
        aw, ah = struct.unpack_from('<I', ad, 16)[0], struct.unpack_from('<I', ad, 12)[0]
        nd = texs[u0['normal']]['dds'] if u0['normal'] else None
        nw = struct.unpack_from('<I', nd, 16)[0] if nd else None
        infos = {u['mtd']: mtd_info(u['mtd']) for u in us}
        V = decode(sd).astype(np.float32) / 255
        grey = float(np.mean((np.abs(V[..., 0] - V[..., 1]) < .04) & (np.abs(V[..., 1] - V[..., 2]) < .04)))
        vs = van_spec(u0['archive'], u0['spec'])
        r = dict(spec=u0['spec'], spec_md5=smd5, albedos=sorted({u['albedo'] for u in us}),
                 archives=sorted({u['archive'] for u in us}), uses=us, spec_size=[sw, sh_], albedo_size=[aw, ah],
                 normal=u0['normal'], normal_w=nw, fmt=O.fmt_label(texs[u0['spec']]['format'], sd), grey=round(grey, 3),
                 mean=[round(float(x), 3) for x in V.reshape(-1, 4).mean(0)],
                 mtds={k: dict(spc=v['spc'], dif=v['dif'], wf=v['wf'], cls=v['cls'], samples_spec=v['samples_spec']) for k, v in infos.items()},
                 vanilla=None if vs is None else ('same' if md5(vs['dds']) == smd5 else 'differs'))
        st = 'build'
        if len(r['albedos']) > 1: st = 'flag: spec shared by several albedos'
        if not any(v['samples_spec'] for v in infos.values()): st = 'skip: no bound MTD samples g_Specular'
        if 'DXT1' not in r['fmt']: st = 'report: %s spec (PTDE-style by format / not a spec map)' % r['fmt']
        elif grey > 0.6: st = 'report: grey PTDE-style content in DXT1 (read as packed workflow 0)'
        if COPY_RE.search(u0['spec']) or COPY_RE.search(u0['albedo']): st = 'defer: armor/chr texture copy (other lane decides)'
        if sl in PROTECTED: st = 'protected: ' + PROTECTED[sl]
        r['status'] = st
        out.append(r)
    json.dump(dict(pairs=out, errors=errs), open(INV, 'w'), indent=1)
    c = collections.Counter(r['status'].split(':')[0] for r in out)
    print('%d archives, %d uses, %d spec variants: %s; errors %d' % (len(files), len(uses), len(out), dict(c), len(errs)))
    for r in out:
        if r['status'] != 'build':
            print('  %-28s %-14s %s' % (r['spec'], ','.join(a[:5] for a in r['archives'])[:14], r['status']))


# ------------------------------------------------------------------ PTDE
_PT = {}
def ptde_obj(arch):
    if arch not in _PT:
        if 'arc' not in _PT: _PT['arc'] = S.PtdeArchive(PTDE_DATA)
        raw = _PT['arc'].read('/obj/' + arch[:-len('.dcx')])
        d = {}
        if raw:
            for e in S.bnd3_read(S.dcx_any(raw)):
                b = S.dcx_any(e['data']) if e['data'][:4] == b'DCX\0' else e['data']
                if b[:4] == b'TPF\0':
                    for t in S.tpf_read(b): d[t['name'].lower()] = t['dds']
        _PT[arch] = d
    return _PT[arch]


def ptde_real(pt, alb, sn, A):
    """PTDE spec grey at albedo size if it is a real map (not a dummy) and the PTDE albedo aligns. -> (P|None, why)."""
    if sn.lower() not in pt or alb.lower() not in pt:
        return None, 'no PTDE texture'
    h, w = A.shape[:2]
    ps = pt[sn.lower()]
    pw, ph = struct.unpack_from('<I', ps, 16)[0], struct.unpack_from('<I', ps, 12)[0]
    if pw * 4 < w or ph * 4 < h:
        return None, 'PTDE spec %dx%d is a dummy/too small' % (pw, ph)
    g = np.asarray(Image.fromarray(decode(ps)[..., :3].mean(-1).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255
    if g.std() < 0.015:
        return None, 'PTDE spec flat (std %.3f)' % g.std()
    pa = np.asarray(Image.fromarray(decode(pt[alb.lower()])[..., :3]).convert('L').resize((w, h), Image.BILINEAR), np.float32)
    da = A[..., :3].astype(np.float32).mean(-1)
    c = float(np.corrcoef(pa[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ctl = float(np.corrcoef(np.roll(pa, w // 8, 1)[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    if not ((c >= 0.55 and c - ctl >= 0.15) or (c >= 0.35 and c - ctl >= 0.25)):
        return None, 'PTDE albedo not aligned (corr %.2f ctl %.2f)' % (c, ctl)
    return g, 'PTDE real, corr %.2f' % c


# ------------------------------------------------------------------ build one
def build_one(r):
    u0 = r['uses'][0]; arch = u0['archive']
    texs, flvers = load_archive(os.path.join(OBJ, arch))
    A = decode(texs[u0['albedo']]['dds']); h, w = A.shape[:2]
    vs = van_spec(arch, u0['spec'])
    src = 'rc4_backup (pre-RC4)' if vs is not None else 'live'
    if vs is not None and degenerate(decode(vs['dds'])):
        vs, src = None, 'live (pre-RC4 copy degenerate: zero/alpha<1 dummy)'
    elif vs is not None and md5(vs['dds']) == md5(texs[u0['spec']]['dds']):
        vs, src = None, 'live (= pre-RC4)'
    V = decode((vs or texs[u0['spec']])['dds'])
    guide = lum01(A)
    R0, G0, B0 = up_channels(V, w, h, guide, False)
    P, pwhy = ptde_real(ptde_obj(arch), u0['albedo'], u0['spec'], A)
    rgbf = A[..., :3].astype(np.float32) / 255
    Sat, _ = sat_val(rgbf); Sat_s = ND.uniform_filter(Sat, 5)
    grey = ND.binary_opening(Sat_s < SAT_METAL, iterations=2)
    R, G, B = R0.copy(), G0.copy(), B0.copy()
    covered = np.zeros((h, w), bool)
    hi = np.zeros((h, w), bool)
    flags, rep = [], collections.Counter()
    fl_by = {n: F.Flver(d) for n, d in flvers}
    mats = []
    for u in r['uses']:
        if u['archive'] != arch or u['albedo'] != u0['albedo']:
            continue
        info = mtd_info(u['mtd'])
        mats.append((u, info))
    mats.sort(key=lambda x: x[1]['cls'] != 'metal')               # metal first on shared texels
    metal_ref = None
    if P is not None:
        mm_all = np.zeros((h, w), bool)
        for u, info in mats:
            if info['cls'] == 'metal': mm_all |= mat_mask(fl_by[u['flver']], u['mat'], w, h)
        sel = mm_all & (G0 >= .5)
        metal_ref = float(np.median(P[sel])) if sel.sum() > 50 else None
    for u, info in mats:
        if not info['samples_spec']:
            continue
        mm = mat_mask(fl_by[u['flver']], u['mat'], w, h)
        new = mm & ~covered; covered |= mm
        if not new.any():
            continue
        lab, n = ND.label(new)
        sizes = ND.sum(np.ones_like(new, np.float32), lab, range(1, n + 1)) if n else []
        cls = info['cls']
        if cls == 'metal':
            for k in range(1, n + 1):
                if sizes[k - 1] < 0.0005 * h * w: continue
                z = lab == k
                gm = float((G0[z] >= .5).mean())
                if gm < 0.3 and not info['name'].upper().startswith(('P_', 'C_')):
                    flags.append(dict(kind='map-family metal MTD, QLOC G < 0.5 (median %.2f) kept, look' % float(np.median(G0[z])),
                                      mtd=u['mtd'], island=k, area=round(float(z.mean()), 4), bbox=bbox(z)))
                    rep['metal_partial_kept'] += 1
                elif gm < 0.3:
                    if P is not None and metal_ref and float(np.median(P[z])) < 0.4 * metal_ref:
                        rep['metal_g0_kept_ptde_dark'] += 1; continue
                    zz = z & grey
                    if zz.sum() > 0.2 * z.sum():
                        G[zz] = 1.0; rep['metal_sat_islands'] += 1
                        flags.append(dict(kind='metal mesh, QLOC G~0 -> metal where grey', mtd=u['mtd'], island=k,
                                          area=round(float(z.mean()), 4), grey=round(float(zz.sum() / z.sum()), 2),
                                          bbox=bbox(z)))
        elif low_pow(info):
            c = cls if cls in F0_DIEL else 'other'
            bt = min(1.0, F0_DIEL[c] / (0.2 * max(info['spc'], 1e-3)))
            qm = new & (G0 >= .5)
            if qm.sum() > 0.0005 * h * w:
                flags.append(dict(kind='SpcPow %.3g mesh, QLOC G metal -> dielectric (grey part high-refl)' % info['spc'],
                                  mtd=u['mtd'], area=round(float(qm.mean()), 4), bbox=bbox(qm)))
            hi |= qm & grey
            G[new] = 0.0
            bd = np.full((h, w), bt, np.float32)
            if P is not None:                      # rule 3: ABSOLUTE PTDE reference (fur/cloth ~0 -> near-zero F0)
                bd = np.minimum(bt * np.clip(P / PTDE_REF, 0.05, 1.5), 1.0)
                up = np.clip(1.0 - P / PTDE_REF, 0.0, 1.0)
                R[new] = R[new] + (ROUGH_MAX - R[new]) * up[new]
            B[new] = bd[new]
            rep['low_pow_mats'] += 1
        else:
            if cls in ('wood', 'stone', 'leather', 'dull', 'cloth'):
                for k in range(1, n + 1):
                    if sizes[k - 1] < 0.0005 * h * w: continue
                    z = lab == k
                    if float((G0[z] >= .5).mean()) >= 0.5:
                        flags.append(dict(kind='%s MTD island with QLOC G metal (kept, look)' % cls, mtd=u['mtd'],
                                          island=k, area=round(float(z.mean()), 4), bbox=bbox(z)))
            if P is not None:
                med = max(0.02, float(np.median(P[new])))
                t = np.clip(P / med, 0.5, 1.5)
                diel = new & (G0 < .5)
                B[diel] = np.clip(B0[diel] * t[diel], 0, 1)
                up = np.clip(1.0 - P / (0.3 * med), 0.0, 1.0)
                R[diel] = R[diel] + (ROUGH_MAX - R[diel]) * up[diel]
                rep['ptde_redistributed'] += 1
    R[hi] = np.minimum(R[hi], HI_DIEL_R); B[hi] = 1.0
    rgba = (np.clip(np.stack([R, G, B, np.ones_like(R)], -1), 0, 1) * 255 + 0.5).astype(np.uint8)
    gflat = float(G0.std()) < 0.02 and 0.15 < float(G0.mean()) < 0.85
    if gflat:
        flags.append(dict(kind='flat partial metal G=%.2f over the whole map (QLOC), kept, look' % float(G0.mean())))
    stats = dict(src=src, ptde=pwhy, size=[w, h], spec_size=list(V.shape[1::-1]), coverage=round(float(covered.mean()), 3),
                 metal_old=round(float((G0 >= .5).mean()), 4), metal_new=round(float((G >= .5).mean()), 4),
                 hi_frac=round(float(hi.mean()), 4), **dict(rep))
    return A, V, rgba, stats, flags


def degenerate(V):
    v = V.astype(np.float32) / 255
    return v[..., 3].min() < 0.99 or (v[..., :3].std() < 0.01 and v[..., 0].mean() < 0.05)


def bbox(z):
    ys, xs = np.nonzero(z)
    return [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())] if len(xs) else None


def build():
    inv = json.load(open(INV))
    rep = {}
    for r in inv['pairs']:
        if r['status'] != 'build':
            continue
        key = r['spec']
        A, V, rgba, st, flags = build_one(r)
        same = V.shape[:2] == rgba.shape[:2] and np.abs(V.astype(np.int16) - rgba.astype(np.int16)).max() <= 2
        st['flags'] = flags
        if same and st['src'].startswith('live'):
            st['result'] = 'unchanged (same size, no rule fired)'
        else:
            dds, err = encode_bc1(rgba, os.path.join(OW, 'spec', key + '.dds'))
            st['result'] = 'built'; st['bc1_err'] = err; st['md5'] = md5(dds)
            spec_preview(key, A, V, rgba, os.path.join(SH, 'spec_%s.png' % key), note=st['src'] + '; ' + st['ptde'])
        # normal 2x
        nn = r['normal']
        if nn and r['normal_w'] and r['normal_w'] * 2 == r['albedo_size'][0]:
            texs, _ = load_archive(os.path.join(OBJ, r['uses'][0]['archive']))
            nd, ns = normal_2x(A, texs[nn]['dds'], wrap=False)
            sh = ns.pop('shade', None)
            if nd:
                open(os.path.join(OW, 'normal', nn + '.dds'), 'wb').write(nd)
                ns['md5'] = md5(nd); ns['bytes_added'] = len(nd) - len(texs[nn]['dds'])
                ux, uy, X, Y = sh
                H, W = X.shape
                cy, cx = H // 2, W // 2
                sl = (slice(max(0, cy - 256), cy + 256), slice(max(0, cx - 256), cx + 256))
                Image.fromarray(np.concatenate([A[sl][..., :3], np.repeat(shade(ux, uy)[sl][..., None], 3, 2),
                                                np.repeat(shade(X, Y)[sl][..., None], 3, 2)], 1)).save(os.path.join(SH, 'normal_%s.png' % nn))
            st['normal'] = dict(name=nn, **ns)
        rep[key] = st
        print(key, st['result'], st['src'], st['ptde'], 'metal %.3f->%.3f' % (st['metal_old'], st['metal_new']),
              'flags %d' % len(flags), ('normal: ' + (st['normal'].get('skip') or 'built')) if 'normal' in st else '')
    json.dump(rep, open(REP, 'w'), indent=1)


# ------------------------------------------------------------------ pack (pack.py, obj paths, BC1 kept)
def pack():
    inv = json.load(open(INV)); rep = json.load(open(REP))
    built_names = [r['spec'] for r in inv['pairs'] if r['status'] == 'build']
    assert len(built_names) == len(set(built_names)), 'two build variants share a spec name'
    new = {}                       # (name, source md5) -> (kind, dds, albedo name, albedo md5 it was built against)
    for r in inv['pairs']:
        st = rep.get(r['spec'])
        if not st or r['status'] != 'build': continue      # report/defer variants of the same name stay untouched
        p = os.path.join(OW, 'spec', r['spec'] + '.dds')
        if st.get('result') == 'built' and os.path.exists(p):
            b = open(p, 'rb').read(); assert md5(b) == st['md5'], ('stale', p)
            new[(r['spec'], r['spec_md5'])] = ('spec', b, None, None)
        nm = st.get('normal', {})
        q = os.path.join(OW, 'normal', (r['normal'] or '') + '.dds')
        if nm and 'skip' not in nm and os.path.exists(q):
            b = open(q, 'rb').read(); assert md5(b) == nm['md5'], ('stale', q)
            for u in r['uses']:
                if u['normal'] == r['normal'] and u['nrm_md5']:
                    new[(r['normal'], u['nrm_md5'])] = ('normal', b, r['uses'][0]['albedo'], r['uses'][0]['alb_md5'])
    os.makedirs(ST, exist_ok=True)
    man, skipped = {}, []
    for f in sorted({u['archive'] for r in inv['pairs'] for u in r['uses']}):
        raw = open(os.path.join(OBJ, f), 'rb').read()
        header, d = S.dcx_read(raw)
        ents = S.bnd3_read(d)
        here = {x['name']: md5(x['dds']) for e in ents if e['data'][:4] == b'TPF\0' for x in S.tpf_read(e['data'])}
        repl, placed = {}, {}
        for i, e in enumerate(ents):
            if e['data'][:4] != b'TPF\0': continue
            tr = {}
            for x in S.tpf_read(e['data']):
                k = (x['name'], md5(x['dds']))
                if k not in new: continue
                kind, dds, an, am = new[k]
                if kind == 'normal' and here.get(an) != am:
                    skipped.append([f, x['name'], 'albedo here is not the one the 2x normal was built on']); continue
                if kind == 'spec' and (x['format'] not in (0, 1) or x['dds'][84:88] != b'DXT1'):
                    skipped.append([f, x['name'], 'source not DXT1 (TPF byte 0/1)']); continue
                tr[x['name']] = (x['format'], dds); placed[x['name']] = k
            if tr:
                t = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(t)):
                    if x['name'] in tr:
                        t[0x10 + x['_k'] * 0x14 + 10] = max(1, struct.unpack_from('<I', tr[x['name']][1], 28)[0])
                repl[i] = bytes(t)
        if not repl: continue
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
                if x['name'] in placed:
                    assert md5(t0[x['name']]['dds']) == placed[x['name']][1]
                    assert x['dds'] == new[placed[x['name']]][1] and x['format'] == t0[x['name']]['format'], (f, x['name'])
                    decode(x['dds'])
                else:
                    assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format'], (f, x['name'])
        open(os.path.join(ST, f), 'wb').write(out)
        man[f] = dict(live=md5(raw), staged=md5(out), textures=sorted(placed))
    for f in os.listdir(ST):                       # staged archives from an earlier pack run that are no longer built
        if f.endswith('.objbnd.dcx') and f not in man:
            os.remove(os.path.join(ST, f)); print('  removed stale staged', f)
    json.dump(man, open(MAN, 'w'), indent=1)
    json.dump(skipped, open(os.path.join(ST, 'skipped.json'), 'w'), indent=1)
    for x in skipped: print('  skipped', x)
    used = {t for m in man.values() for t in m['textures']}
    print('staged %d archives, %d texture names placed; unused: %s' % (len(man), len(used), sorted({k[0] for k in new} - used)))


if __name__ == '__main__':
    {'inventory': inventory, 'build': build, 'pack': pack}[sys.argv[1]]()
