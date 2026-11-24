"""Read-only census of every map FLVER material for the generated-height-map project
(contract: ../heightmap-contract.md, interface section 1).

    py -3 map_height_census.py            -> work/mapheight/census.json (+ console summary)

Reads only: map/mXX_YY_ZZ_WW/*.flver.dcx (the files DSR loads), map/mXX/*.tpfbhd/.tpfbdt,
loose map/mXX_YY_ZZ_WW/*.tpf.dcx, mtd/*.mtdbnd.dcx, MSBs, work/mapspec/build.json,
../map-spec-audit.json. Writes only work/mapheight/census.json.

Buckets
  A_noheight  non-height Phn ColDifSpcBmp* spx with a normal: convert candidate. status 'ok' (target
              set) or 'flag' (reasons; target None). Never downgraded.
  B_h_empty   height spx, g_Height missing / empty path / path not reachable from the block
  C_h_dummy   height spx, g_Height resolves to a flat (near-constant) map
  D_has_h     height spx, real height map (untouched; generator validation)
  X_out       not a surface we touch (foliage/ivy/water/snow/sky/fx spx or names, no normal...)
"""
import sys, os, re, json, glob, struct, collections, hashlib
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S
import obj_spec_swap as O
import map_spec_swap as M

ROOT, MAP, MOD = O.ROOT, M.MAP, O.MOD
WORK = os.path.join(MOD, 'metal_roughness_patch', 'work', 'mapheight')
OUT = os.path.join(WORK, 'census.json')
SPEC_BUILD = os.path.join(MOD, 'metal_roughness_patch', 'work', 'mapspec', 'build.json')
SPEC_AUDIT = os.path.join(MOD, 'map-spec-audit.json')
rel, basename, FAMILY = M.rel, O.basename, M.FAMILY

PHN = 'FRPG_Phn_ColDifSpcBmp'
# param differences every canonical non-H -> H pair shows; handled by dedicated checks below
EXPECTED_DIFF = {'g_IsHeight', 'g_HeightScale', 'g_IsDepthWriteTrans', 'g_MaxPntLitNum',
                 'g_DetailBump_BumpPower', 'g_DetailBump_UVScale', 'g_MaterialWorkflow'}
FX_NAME = re.compile(r'sky|cloud|mist|fog|shaft|water|river|lake|_add\b|_add_|\[dn\]|\[we\]|\[w\]|'
                     r'blood|barrier|ghost|_ls\b', re.I)
SEM = {0: 'pos', 1: 'bw', 2: 'bi', 3: 'nrm', 5: 'uv', 6: 'tan', 7: 'bitan', 10: 'col'}
FLAT_RANGE = 0.03      # endpoint max-min below this: constant map
NEAR_FLAT = 0.06       # p98-p2 of endpoints below this: near-constant


def tex_name(path):
    return basename(path).rsplit('.', 1)[0] if path else ''


# ------------------------------------------------------------------ DDS statistics
def dds_info(dds):
    """format, size, mips and an endpoint-bound depth statistic of the top mip (0..1)."""
    if dds[:4] != b'DDS ':
        return dict(fmt='?')
    h, w = struct.unpack_from('<II', dds, 0x0C)
    mips = max(1, struct.unpack_from('<I', dds, 0x1C)[0])
    fcc = dds[0x54:0x58]
    off = 128
    if fcc == b'DX10':
        n = struct.unpack_from('<I', dds, 0x80)[0]
        fmt = O.DXGI_NAMES.get(n, 'dxgi%d' % n); off = 148
    elif fcc == b'\0\0\0\0':
        fmt = 'RGBA%d' % struct.unpack_from('<I', dds, 0x58)[0]
    else:
        fmt = fcc.decode('ascii', 'replace')
    nb = max(1, (w + 3) // 4) * max(1, (h + 3) // 4)
    v = None
    try:
        if fmt in ('DXT1', 'BC1', 'BC1_SRGB'):
            b = np.frombuffer(dds, np.uint16, nb * 4, off).reshape(-1, 4)[:, :2]
            v = ((b >> 5) & 63).astype(np.float32) / 63.0
        elif fmt in ('DXT5', 'DXT3', 'BC2', 'BC3', 'BC3_SRGB'):
            b = np.frombuffer(dds, np.uint16, nb * 8, off).reshape(-1, 8)[:, 4:6]
            v = ((b >> 5) & 63).astype(np.float32) / 63.0
        elif fmt in ('ATI1', 'BC4U', 'BC4'):
            v = np.frombuffer(dds, np.uint8, nb * 8, off).reshape(-1, 8)[:, :2].astype(np.float32) / 255.0
        elif fmt in ('ATI2', 'BC5U', 'BC5'):
            v = np.frombuffer(dds, np.uint8, nb * 16, off).reshape(-1, 16)[:, :2].astype(np.float32) / 255.0
        elif fmt.startswith('RGBA'):
            v = np.frombuffer(dds, np.uint8, w * h * 4, off).reshape(-1, 4)[:, 1:2].astype(np.float32) / 255.0
    except ValueError:
        v = None
    r = dict(fmt=fmt, w=w, h=h, mips=mips)
    if v is not None and v.size:
        f = v.ravel()
        r.update(dmin=round(float(f.min()), 3), dmax=round(float(f.max()), 3),
                 dmean=round(float(f.mean()), 3),
                 p2p98=round(float(np.percentile(f, 98) - np.percentile(f, 2)), 3))
        r['flat'] = 'constant' if r['dmax'] - r['dmin'] < FLAT_RANGE else \
            ('near' if r['p2p98'] < NEAR_FLAT else 'no')
    return r


# ------------------------------------------------------------------ texture archives
class Tex:
    """name(lower) -> {archive rel path: loader}; archive = map/mXX/*.tpfbhd or a loose area tpf."""

    def __init__(self):
        self.idx = collections.defaultdict(dict)
        self.block_arch = collections.defaultdict(list)
        self.area_loose = collections.defaultdict(list)
        self.cache = {}
        self.names = {}
        for hp in sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]', '*.tpfbhd'))):
            h = open(hp, 'rb').read()
            if h[:4] != b'BHF3':
                continue
            ar = rel(hp)
            self.block_arch[os.path.basename(os.path.dirname(hp)).lower()].append(ar)
            for e in O.bhf3_entries(h):
                nm = basename(e['name'])
                base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
                self.idx[base.lower()][ar] = ('bdt', hp[:-3] + 'bdt', e['off'], e['size'])
                self.names[base.lower()] = base
        loose = [(tp, 'area') for tp in sorted(glob.glob(os.path.join(MAP, 'm*_*_*_*', '*.tpf.dcx')))]
        loose += [(tp, 'block') for tp in sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]', 'm*_9999.tpf.dcx')))]
        for tp, kind in loose:
            ar = rel(tp)
            if kind == 'area':
                self.area_loose[os.path.basename(os.path.dirname(tp)).lower()].append(ar)
            else:
                self.block_arch[os.path.basename(os.path.dirname(tp)).lower()].append(ar)
            try:
                for t in S.tpf_read(S.maybe_dcx(open(tp, 'rb').read())):
                    self.idx[t['name'].lower()][ar] = ('tpf', tp, t['name'])
                    self.names[t['name'].lower()] = t['name']
            except Exception as ex:
                print('tpf read failed', tp, ex)

    def loads(self, area):
        """archives an area's FLVERs can see. Rule from the exe's path strings
        (maptpf:/%s/%s_%04d.tpfbhd, maptpf_dlc:/%s/%sdlc_%04d.tpfbhd, maptpf:/%s/%s_9999.tpf and the
        hard-coded maptpf:/m10/m10_%04d.tpfbhd): own block mXX_000N + mXXdlc_000N + mXX_9999, plus
        m10_000N for every map, plus loose tpfs in the area folder (inferred, not traced in code)."""
        b = area[:3].lower()
        out = list(self.block_arch.get(b, []))
        if b != 'm10':
            out += [a for a in self.block_arch.get('m10', []) if re.search(r'/m10_000\d\.tpfbhd$', a)]
        return out + self.area_loose.get(area.lower(), [])

    def where(self, name):
        return sorted(self.idx.get(name.lower(), {}))

    def info(self, name, archive):
        k = (name.lower(), archive)
        if k in self.cache:
            return self.cache[k]
        src = self.idx[name.lower()][archive]
        try:
            if src[0] == 'bdt':
                with open(src[1], 'rb') as f:
                    f.seek(src[2]); raw = f.read(src[3])
                ts = S.tpf_read(S.maybe_dcx(raw))
                t = ([x for x in ts if x['name'].lower() == name.lower()] or ts)[0]
            else:
                t = [x for x in S.tpf_read(S.maybe_dcx(open(src[1], 'rb').read()))
                     if x['name'] == src[2]][0]
            r = dds_info(t['dds'])
            r.update(tpf_fmt=t['format'], md5=hashlib.md5(t['dds']).hexdigest(), bytes=len(t['dds']))
        except Exception as ex:
            r = dict(fmt='unreadable: %s' % ex)
        self.cache[k] = r
        return r


# ------------------------------------------------------------------ FLVER meshes / layouts
def flver_meshes(fl):
    """-> list of dict(mat, faces, layouts=[[(sem, idx, type), ...] per vertex buffer], vsize)"""
    nd, nm, nb, nmesh, nvb = struct.unpack_from('<5i', fl, 0x14)
    nfs, nlay, ntex = struct.unpack_from('<3i', fl, 0x50)
    mo = 0x80 + nd * 0x40
    meo = mo + nm * 0x20 + nb * 0x80
    fso = meo + nmesh * 0x30
    vbo = fso + nfs * 0x20
    lo = vbo + nvb * 0x20
    lays = []
    for k in range(nlay):
        cnt, _, _, off = struct.unpack_from('<4i', fl, lo + k * 0x10)
        mem = []
        for j in range(cnt):
            _, so, typ, sem, idx = struct.unpack_from('<5i', fl, off + j * 0x14)
            mem.append((sem, idx, typ))
        lays.append(tuple(mem))
    vbs = [struct.unpack_from('<8i', fl, vbo + k * 0x20) for k in range(nvb)]
    fss = [struct.unpack_from('<IBBhi', fl, fso + k * 0x20) for k in range(nfs)]
    out = []
    for k in range(nmesh):
        v = struct.unpack_from('<B3x11i', fl, meo + k * 0x30)
        mat, fsc, fsoff, vbc, vboff = v[1], v[8], v[9], v[10], v[11]
        fsi = struct.unpack_from('<%di' % fsc, fl, fsoff) if fsc else ()
        vbi = struct.unpack_from('<%di' % vbc, fl, vboff) if vbc else ()
        faces = 0
        if fsi:
            fl0, strip, cull, _, ic = fss[fsi[0]]
            faces = max(0, ic - 2) if strip else ic // 3
        out.append(dict(mat=mat, faces=faces, layouts=tuple(lays[vbs[i][1]] for i in vbi),
                        vsize=tuple(vbs[i][2] for i in vbi)))
    return out


def layout_str(sig):
    return '|'.join(','.join('%s%d:%x' % (SEM.get(s, 's%d' % s), i, t) for s, i, t in buf) for buf in sig)


# ------------------------------------------------------------------ census
def census():
    mtds = O.load_mtds()

    def mtd(base):
        v = mtds.get(base.lower())
        return v[0][1] if v else None

    def mtd_name(base):
        v = mtds.get(base.lower())
        return v[0][0] if v else None

    tex = Tex()
    print('textures indexed:', len(tex.idx))
    refs = M.msb_refs()
    spec_build = json.load(open(SPEC_BUILD)) if os.path.exists(SPEC_BUILD) else {}
    spec_swaps = {}
    if os.path.exists(SPEC_AUDIT):
        for s in json.load(open(SPEC_AUDIT, encoding='utf-8'))['swaps']:
            spec_swaps[(s['file'], s['mat'])] = s['new']

    files, recs, mesh_sigs = [], [], []
    h_refs = collections.defaultdict(list)
    for p in M.map_flvers():
        rp = rel(p)
        area = rp.split('/')[1]
        raw = open(p, 'rb').read()
        fl = O.dcx_read(raw)[1]
        f = O.flver_parse(fl)
        meshes = flver_meshes(fl)
        loads = tex.loads(area)
        files.append(dict(file=rp, area=area, block=area[:3], md5=O.md5(raw), unicode=f['unicode'],
                          materials=len(f['materials']), loads=loads,
                          msb=sorted(refs.get(rp.lower(), [])), mapspec_built=rp in spec_build))
        bymat = collections.defaultdict(list)
        for ms in meshes:
            bymat[ms['mat']].append(ms)
        for m in f['materials']:
            b = basename(m['mtd'])
            om = mtd(b)
            spx = (om or {}).get('spx') or ''
            slots = [[t, x] for t, x in m['textures']]
            F = {t: x for t, x in m['textures'] if t and x}
            ms = bymat.get(m['i'], [])
            r = dict(file=rp, area=area[:6], mat=m['i'], name=m['name'], mtd=b, mtd_path=m['mtd'],
                     spx=spx, bucket=None, status=None, target=None, flag=[], caution=[],
                     slots=slots, normal=tex_name(F.get('g_Bumpmap', '')), meshes=len(ms),
                     faces=sum(x['faces'] for x in ms), layouts=sorted({layout_str(x['layouts']) for x in ms}),
                     mapspec=spec_swaps.get((rp, m['i'])) if rp in spec_build else None)
            for x in ms:
                mesh_sigs.append((len(recs), x['layouts']))
            for t, x in m['textures']:
                if t == 'g_Height' and x:
                    h_refs[tex_name(x).lower()].append((rp, m['i']))
            core = spx[len(PHN):-4] if spx.startswith(PHN) else None
            # ---- out of scope
            if om is None:
                r.update(bucket='X_out', status='out', flag=['MTD not in mtd/'])
            elif core is None:
                r.update(bucket='X_out', status='out', flag=['spx %s is not a Phn ColDifSpcBmp family' % spx])
            elif 'Subsurf' in core:
                r.update(bucket='X_out', status='out', flag=['subsurface spx'])
            elif FX_NAME.search(b):
                r.update(bucket='X_out', status='out', flag=['sky/water/fx MTD name'])
            elif not r['normal']:
                r.update(bucket='X_out', status='out', flag=['no g_Bumpmap normal'])
            recs.append(r)
            if r['bucket']:
                continue
            mul, lit, hgt = int('Mul' in core), int(core.endswith('Lit')), int('Height' in core)
            r['family'] = ('mul' if mul else 'single') + ('_lit' if lit else '')
            sfx = M.pass_suffix(b.rsplit('.', 1)[0])
            r['suffix'] = sfx
            # normal reachability
            nwhere = tex.where(r['normal'])
            r['normal_in_block'] = [a for a in nwhere if a in loads]
            r['normal_elsewhere'] = [a for a in nwhere if a not in loads]
            dfn = tex_name(F.get('g_Diffuse', ''))
            r['diffuse_reachable'] = bool(dfn and any(a in loads for a in tex.where(dfn)))
            if not r['normal_in_block']:
                r['flag'].append('normal %s not in the block archives (%s)' % (
                    r['normal'], 'found in ' + ','.join(r['normal_elsewhere']) if nwhere else 'not found anywhere'))
            nb_ = r['normal']
            r['wanted_h'] = (nb_[:-2] + '_h') if nb_.lower().endswith('_n') else nb_ + '_h'
            if not nb_.lower().endswith('_n'):
                r['caution'].append('normal name does not end in _n')
            if hgt:
                r['target'] = b  # stays on its MTD
                hp = F.get('g_Height')
                if 'g_Height' not in [t for t, _ in m['textures']]:
                    r['h_state'] = 'no-slot'
                elif not hp:
                    r['h_state'] = 'empty-path'
                else:
                    hn = tex_name(hp)
                    r['h_name'] = hn
                    inb = [a for a in tex.where(hn) if a in loads]
                    if not inb:
                        r['h_state'] = 'path-unresolved'
                        r['h_elsewhere'] = tex.where(hn)
                    else:
                        r['h_state'] = 'path-ok'
                        hi = tex.info(hn, inb[0])
                        r['h_info'] = {k: hi.get(k) for k in ('fmt', 'w', 'h', 'mips', 'dmin', 'dmax', 'dmean', 'p2p98', 'flat')}
                if r['h_state'] in ('no-slot', 'empty-path', 'path-unresolved'):
                    r['bucket'] = 'B_h_empty'
                elif r['h_info'].get('flat') in ('constant', 'near'):
                    r['bucket'] = 'C_h_dummy'
                else:
                    r['bucket'] = 'D_has_h'
                r['status'] = 'flag' if r['flag'] else ('keep' if r['bucket'] == 'D_has_h' else 'ok')
                continue
            # ---- A: convert candidate
            r['bucket'] = 'A_noheight'
            if 'g_Height' in F:
                r['caution'].append('non-H MTD already carries a g_Height path %s' % F['g_Height'])
            want = FAMILY[(1, mul, lit)] + sfx + '.mtd'
            r['want'] = want
            nb = mtd_name(want)
            if nb is None:
                r['flag'].append('no %s in mtd/ (%s variant has no height MTD)' % (want, sfx or 'base'))
            else:
                nm_ = mtd(nb)
                Ns = [t for t, _, _ in nm_['textures']]
                Os = [t for t, _, _ in om['textures']]
                for t in sorted(set(F) & set(Os) - set(Ns)):
                    r['flag'].append('target %s drops %s that has a texture (%s)' % (nb, t, tex_name(F[t])))
                for t in sorted((set(Ns) - set(Os) - {'g_Height'}) & set(F)):
                    r['caution'].append('target starts sampling %s' % t)
                pd = {}
                for k in sorted(set(om['params']) | set(nm_['params'])):
                    ov, nv = om['params'].get(k), nm_['params'].get(k)
                    if ov != nv:
                        pd[k] = [ov[1] if ov else 'absent', nv[1] if nv else 'absent']
                r['param_diff'] = pd
                other = sorted(set(pd) - EXPECTED_DIFF)
                if other:
                    r['flag'].append('category params change: ' + '; '.join('%s %s->%s' % (k, pd[k][0], pd[k][1]) for k in other))
                ob = om['params'].get('g_DetailBump_BumpPower')
                if 'g_DetailBumpmap' in F and 'g_DetailBumpmap' in Ns:
                    if ob and ob[1] and ob[1][0]:
                        r['flag'].append('detail bump power %s -> 0 in %s' % (ob[1][0], nb))
                    else:
                        r['caution'].append('detail bump texture present; target sets BumpPower 0 / UVScale 0,0 (old: engine default)')
                # workflow: target non-Lit H MTDs pin g_MaterialWorkflow 0 (packed)
                if 'g_MaterialWorkflow' in pd:
                    owf = pd['g_MaterialWorkflow'][0]
                    sp = tex_name(F.get('g_Specular', ''))
                    sin = [a for a in tex.where(sp) if a in loads] if sp else []
                    sfmt = tex.info(sp, sin[0]).get('fmt') if sin else None
                    r['spec_fmt'] = sfmt
                    if owf == 'absent':
                        if sfmt not in ('DXT1', 'BC1', 'BC1_SRGB', None):
                            r['flag'].append('workflow change: spec %s (engine PTDE rule) -> pinned 0 by %s' % (sfmt, nb))
                    else:
                        r['flag'].append('g_MaterialWorkflow %s -> %s' % tuple(pd['g_MaterialWorkflow']))
                if not r['flag']:
                    r['target'] = nb
                    r['target_path'] = m['mtd'][:max(m['mtd'].rfind(S.SEP), m['mtd'].rfind('/')) + 1] + nb
            r['status'] = 'flag' if r['flag'] else 'ok'

    # ---- layouts: candidate vs meshes already on the target MTD
    ref = collections.defaultdict(collections.Counter)
    for ri, sig in mesh_sigs:
        r = recs[ri]
        if r['bucket'] in ('B_h_empty', 'C_h_dummy', 'D_has_h'):
            ref[r['mtd'].lower()][sig] += 1
    refsem = {k: {tuple(sorted((s_, i_) for buf in sg for s_, i_, _ in buf)) for sg in v} for k, v in ref.items()}
    for ri, sig in mesh_sigs:
        r = recs[ri]
        if r['bucket'] != 'A_noheight':
            continue
        sems = tuple(sorted((s_, i_) for buf in sig for s_, i_, _ in buf))
        if (6, 0) not in sems:
            r.setdefault('layout_note', set()).add('mesh without tangent')
        tgt = r['want'].lower()
        if tgt not in ref:
            continue  # target MTD does not exist / never used: no reference
        r.setdefault('layout_match', True)
        if sig not in ref[tgt]:
            r['layout_match'] = False
            r.setdefault('layout_note', set()).add(
                ('types differ from every %s mesh' if sems in refsem[tgt] else 'semantics not seen on %s') % tgt)
    for r in recs:
        if 'layout_note' in r:
            r['layout_note'] = sorted(r['layout_note'])
            if r['bucket'] == 'A_noheight':
                r['flag'].append('vertex layout: ' + '; '.join(r['layout_note']))
                r['status'], r['target'] = 'flag', None
                r.pop('target_path', None)
    ref_layouts = {k: {layout_str(s): n for s, n in v.most_common()} for k, v in ref.items()}

    # ---- texture table
    textures = {}
    for r in recs:
        if r['bucket'] not in ('A_noheight', 'B_h_empty', 'C_h_dummy', 'D_has_h'):
            continue
        k = r['normal'].lower()
        t = textures.get(k)
        if t is None:
            copies = []
            for a in tex.where(r['normal']):
                i = tex.info(r['normal'], a)
                copies.append(dict(archive=a, **{x: i.get(x) for x in ('fmt', 'tpf_fmt', 'w', 'h', 'mips', 'md5')}))
            hw = tex.where(r['wanted_h'])
            hcopies = []
            for a in hw:
                i = tex.info(r['wanted_h'], a)
                hcopies.append(dict(archive=a, **{x: i.get(x) for x in ('fmt', 'tpf_fmt', 'w', 'h', 'mips', 'md5', 'dmin', 'dmax', 'dmean', 'p2p98', 'flat')}))
            t = textures[k] = dict(normal=tex.names.get(k, r['normal']), wanted_h=r['wanted_h'],
                                   normal_copies=copies,
                                   normal_md5_conflict=len({c['md5'] for c in copies}) > 1,
                                   h_exists=hcopies, h_md5_conflict=len({c['md5'] for c in hcopies}) > 1,
                                   blocks={}, consumers=[], buckets=collections.Counter())
        loads = tex.loads(r['file'].split('/')[1])
        blk = r['file'].split('/')[1][:3]
        bl = t['blocks'].setdefault(blk, dict(normal_in=sorted({a for a in tex.where(r['normal']) if a in loads}),
                                              h_in=sorted({a for a in tex.where(r['wanted_h']) if a in loads})))
        t['consumers'].append([r['file'], r['mat'], r['bucket'], r['status']])
        t['buckets'][r['bucket']] += 1
    # real height maps already used with this normal under another name (D materials)
    d_h = collections.defaultdict(collections.Counter)
    for r in recs:
        if r['bucket'] == 'D_has_h':
            d_h[r['normal'].lower()][r['h_name']] += 1
    for k, t in textures.items():
        t['buckets'] = dict(t['buckets'])
        hc = t['h_exists']
        if hc and all(c.get('flat') == 'no' for c in hc):
            t['action'], t['reuse_h'] = 'reuse', t['wanted_h']
        elif hc:
            t['action'] = 'reuse?flat'
        else:
            t['action'] = 'generate'
        if d_h.get(k) and t['action'] != 'reuse':
            # D materials pair this normal with a differently named _h: often another texture's
            # height (wall normal + floor height), so not reused automatically; gate decision
            t['alt_h'] = dict(d_h[k])

    # ---- D pairs and unreferenced _h
    dpairs = collections.OrderedDict()
    for r in recs:
        if r['bucket'] == 'D_has_h':
            k = (r['normal'].lower(), r['h_name'].lower())
            if k not in dpairs:
                loads = tex.loads(r['file'].split('/')[1])
                na = [a for a in tex.where(r['normal']) if a in loads]
                ni = tex.info(r['normal'], na[0]) if na else {}
                ha = [a for a in tex.where(r['h_name']) if a in loads]
                hi = tex.info(r['h_name'], ha[0])
                dpairs[k] = dict(normal=r['normal'], normal_archive=na[0] if na else None,
                                 normal_fmt=ni.get('fmt'), normal_size=[ni.get('w'), ni.get('h')], normal_mips=ni.get('mips'),
                                 h=r['h_name'], h_archive=ha[0], h_fmt=hi.get('fmt'), h_tpf_fmt=hi.get('tpf_fmt'),
                                 h_size=[hi.get('w'), hi.get('h')], h_mips=hi.get('mips'),
                                 h_stats={x: hi.get(x) for x in ('dmin', 'dmax', 'dmean', 'p2p98')},
                                 name_match=r['h_name'].lower() == r['wanted_h'].lower(), uses=0)
            dpairs[k]['uses'] += 1
    unref = []
    for k in sorted(tex.idx):
        if k.endswith('_h') and k not in h_refs:
            n = k[:-2] + '_n'
            a = tex.where(k)
            i = tex.info(k, a[0])
            unref.append(dict(h=tex.names[k], archives=a, fmt=i.get('fmt'), size=[i.get('w'), i.get('h')],
                              mips=i.get('mips'), flat=i.get('flat'), dmean=i.get('dmean'), p2p98=i.get('p2p98'),
                              normal_exists=bool(tex.where(n)),
                              normal_consumers=len(textures.get(n, {}).get('consumers', []))))

    # ---- stats
    st = collections.Counter()
    per_area = collections.defaultdict(collections.Counter)
    for r in recs:
        key = r['bucket'] + ('' if r['bucket'] in ('X_out', 'D_has_h') else '/' + r['status'])
        st[key] += 1; per_area[r['area']][key] += 1
        st['faces:' + key] += r['faces']
    st['materials'] = len(recs); st['flvers'] = len(files)
    res = dict(schema=SCHEMA, stats=dict(sorted(st.items())),
               areas={k: dict(sorted(v.items())) for k, v in sorted(per_area.items())},
               ref_layouts=ref_layouts, files=files, materials=recs, textures=textures,
               d_pairs=list(dpairs.values()), unreferenced_h=unref)
    os.makedirs(WORK, exist_ok=True)
    with open(OUT, 'w', encoding='utf-8') as fo:
        json.dump(res, fo, ensure_ascii=False, separators=(',', ':'), default=list)
    print(json.dumps(res['stats'], indent=1))
    print('wrote', OUT, os.path.getsize(OUT))
    return res


SCHEMA = {
    'materials[]': 'file, area (mXX_YY), mat (index), name, mtd (basename), mtd_path, spx, bucket, status '
                   '(ok|flag|keep|out), target (MTD basename or null when flagged), target_path, flag[] '
                   '(reasons), caution[], slots[[type,path]], normal (layer-1 g_Bumpmap name), '
                   'normal_in_block[], normal_elsewhere[], wanted_h, family, suffix, meshes, faces, layouts[], '
                   'layout_match / layout_note (A only), h_state (no-slot|empty-path|path-unresolved|path-ok; '
                   'height buckets), h_name, h_info, param_diff, spec_fmt, diffuse_reachable, want (would-be target MTD, A), '
                   'mapspec (map_spec_swap target; that sweep is INSTALLED, so mtd already equals it)',
    'files[]': 'file, area, block, md5, unicode, materials, loads[] (archives the area can see), msb[], mapspec_built',
    'textures{normal lower}': 'normal, wanted_h, normal_copies[], normal_md5_conflict, h_exists[], h_md5_conflict, '
                              'blocks{mXX: {normal_in[], h_in[]}}, consumers[[file,mat,bucket,status]], buckets, '
                              'action (generate|reuse|reuse?flat), reuse_h (name to reference when reuse), alt_h {name: uses} (differently named real _h that D materials pair with this normal; not auto-reused)',
    'd_pairs[]': 'real _n/_h pairs (ground truth for the generator)',
    'unreferenced_h[]': '_h textures in archives that no map FLVER g_Height references',
}

if __name__ == '__main__':
    census()
