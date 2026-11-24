"""Swap PTDE-style `_Spec` MTD variants back to their default QLOC counterparts in obj/*.objbnd.dcx.

Stages (py -3 obj_spec_swap.py <stage>):
  audit    read-only inventory of every objbnd: FLVERs, materials, MTDs, counterpart check
           (texture slots, params, spx), spec texture formats. Writes work/objspec/audit.json and
           ../obj-spec-audit.md
  build    patched archives -> work/objspec/build/ (only archives with a swappable material)
  verify   round-trip sample of unchanged archives, re-parse built FLVERs, residual _Spec scan,
           material list diff, byte-level diff restricted to the MTD strings
  backup   byte copies of the live originals -> ../obj_spec_backup_2026-11-22/ + manifest.json
           (refuses to overwrite a backup file that differs)
  install  refuses if DarkSoulsRemastered.exe runs, if the backup is missing, or if a live archive
           no longer matches the md5 the build was made from
  restore  copies the backups back (refuses on archives that are neither the built nor the
           original bytes unless --force)

Counterpart rule: tier 1 = basename with `_Spec` removed; tier 2 (only if tier 1 does not exist)
= also drop the area prefix A_19_/A10_/A11_... (user precedent: o1323 + m10/m15 map swaps,
A_19_M[DB]_Spec -> M[DB]). Swap only if old/new MTD share spx + texture slots, or the FLVER
material's slots equal the new MTD's slots exactly; otherwise flag and leave.

Patch method (same as the m15_01 map swap): the MTD path string of a `_Spec` material is
overwritten in place with the counterpart path (directory kept) and the rest of the old string is zero-filled. The new string is always shorter, so the
FLVER size and every offset stay the same; the BND3 entry is spliced at the same offset and the
DCX is re-deflated with the original header (DFLT, zlib level 9).
"""
import sys, os, re, json, glob, struct, hashlib, shutil, subprocess, zlib, random, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
OBJ = os.path.join(ROOT, 'obj')
MOD = os.path.join(ROOT, 'dsrr shader mod')
WORK = os.path.join(MOD, 'metal_roughness_patch', 'work', 'objspec')
BUILD = os.path.join(WORK, 'build')
BACKUP = os.path.join(MOD, 'obj_spec_backup_2026-11-22')
AUDIT_JSON = os.path.join(MOD, 'obj-spec-audit.json')
AUDIT_MD = os.path.join(MOD, 'obj-spec-audit.md')
BUILD_JSON = os.path.join(WORK, 'build.json')
VANILLA_OBJ = os.path.join(MOD, 'rc4_backup', 'obj')  # pre-RC4 (Steam) objbnds, 172 of them
SPEC_RE = re.compile('_spec', re.I)


def md5(b):
    return hashlib.md5(b).hexdigest()


def md5f(p):
    return md5(open(p, 'rb').read())


# ------------------------------------------------------------------ MTD
PARAM_TYPES = {'int', 'int2', 'float', 'float2', 'float3', 'float4', 'bool'}


def _al4(x):
    return (x + 3) & ~3


def _lstr(d, p):
    """length-prefixed shift-jis string at a marker byte p -> (str, end) or None."""
    q = _al4(p + 1)
    if q + 4 > len(d):
        return None
    n = struct.unpack_from('<I', d, q)[0]
    if not 0 < n < 256 or q + 4 + n > len(d):
        return None
    try:
        return d[q + 4:q + 4 + n].decode('shift_jis'), q + 4 + n
    except UnicodeDecodeError:
        return None


def mtd_parse(d):
    """Structural-ish parse tolerant of junk in marker pad bytes.
    -> dict(spx, params={name: (type, values)}, textures=[(type, uv, shaderDataIndex)])"""
    m = re.search(rb'[ -~]+\.spx', d)
    spx = m.group(0).decode().split(S.SEP)[-1] if m else None
    params, textures, pfirst, tfirst = {}, [], None, None
    p = 0
    while True:
        p = d.find(b'\xa3', p)
        if p < 0:
            break
        if p < 16:
            p += 1; continue
        blen, btype, bver = struct.unpack_from('<III', d, p - 12)
        r = _lstr(d, p)
        if r is None or not r[0].startswith('g_'):
            p += 1; continue
        name, e = r
        if btype == 4 and bver == 4 and d[e] == 0xA3:
            t = _lstr(d, e)
            if t and t[0] in PARAM_TYPES:
                typ, e2 = t
                k = e2
                hit = None
                for k in range(e2, min(e2 + 64, len(d) - 12)):
                    if d[k + 1:k + 4] == b'\x10\x00\x00' and d[k] in (0, 1, 2) and \
                            d[k + 4:k + 8] == b'\x01\x00\x00\x00' and 0xC0 <= d[k + 8] <= 0xCF:
                        hit = k; break
                vals = None
                if hit is not None:
                    c = _al4(hit + 9)
                    cnt = struct.unpack_from('<I', d, c)[0]
                    if d[hit] == 0:
                        vals = list(d[c + 4:c + 4 + cnt])
                    elif d[hit] == 1:
                        vals = list(struct.unpack_from('<%di' % cnt, d, c + 4))
                    else:
                        vals = [round(v, 5) for v in struct.unpack_from('<%df' % cnt, d, c + 4)]
                if pfirst is None:
                    pfirst = p
                params[name] = (typ, vals)
                p = e2; continue
        if btype == 0x2000 and d[e] == 0x35:
            q = _al4(e + 1)
            uv = struct.unpack_from('<I', d, q)[0]
            q2 = _al4(q + 4 + 1)
            sdi = struct.unpack_from('<I', d, q2)[0]
            if tfirst is None:
                tfirst = p
            textures.append((name, uv, sdi))
            p = e; continue
        p += 1
    pc = struct.unpack_from('<I', d, pfirst - 20)[0] if pfirst else 0
    tc = struct.unpack_from('<I', d, tfirst - 20)[0] if tfirst else 0
    ok = pc == len(params) and tc == len(textures)
    return dict(spx=spx, params=params, textures=textures, count_ok=ok, count_hdr=(pc, tc))


def load_mtds():
    out = {}
    for bn in ('Mtd.mtdbnd.dcx', 'MtdPatch.mtdbnd.dcx'):
        for e in S.bnd3_read(S.maybe_dcx(open(os.path.join(ROOT, 'mtd', bn), 'rb').read())):
            base = e['name'].split(S.SEP)[-1]
            info = mtd_parse(e['data'])
            info['source'] = bn
            info['md5'] = md5(e['data'])
            out.setdefault(base.lower(), []).append((base, info))
    return out


# ------------------------------------------------------------------ FLVER2 (header-driven)
def flver_parse(fl):
    """-> dict(unicode, materials=[dict(i, name, mtd, mtd_off, mtd_len, textures=[(type, path)])],
    strings=[(off, bytelen)] for every string the header tables point at)."""
    assert fl[:6] == b'FLVER\0' and fl[6:8] == b'L\0', fl[:8]
    ver = struct.unpack_from('<I', fl, 8)[0]
    nd, nm, nb, nmesh, nvb = struct.unpack_from('<5i', fl, 0x14)
    uni = fl[0x49] == 1
    nfs, nlay, ntex = struct.unpack_from('<3i', fl, 0x50)
    mo = 0x80 + nd * 0x40
    to = mo + nm * 0x20 + nb * 0x80 + nmesh * 0x30 + nfs * 0x20 + nvb * 0x20 + nlay * 0x10

    def rd(o):
        if uni:
            e = o
            while fl[e:e + 2] != b'\0\0':
                e += 2
            return fl[o:e].decode('utf-16le'), e - o
        e = fl.index(b'\0', o)
        return fl[o:e].decode('shift_jis'), e - o

    strings = []
    texs = []
    for k in range(ntex):
        po, tyo = struct.unpack_from('<ii', fl, to + k * 0x20)
        path, pl = rd(po); typ, tl = rd(tyo)
        assert typ.startswith('g_') or typ == '', (k, typ)
        texs.append((typ, path))
        strings += [(po, pl), (tyo, tl)]
    mats = []
    for i in range(nm):
        no, mt, tc, ti, flags, gx = struct.unpack_from('<6i', fl, mo + i * 0x20)
        name, nl = rd(no); mtd, ml = rd(mt)
        strings += [(no, nl), (mt, ml)]
        mats.append(dict(i=i, name=name, mtd=mtd, mtd_off=mt, mtd_len=ml, tex_count=tc, tex_index=ti,
                         flags=flags, gx=gx, textures=texs[ti:ti + tc]))
    assert sum(m['tex_count'] for m in mats) <= ntex
    return dict(version=ver, unicode=uni, materials=mats, strings=strings, tex_table=to, ntex=ntex)


def flver_set_mtd(fl, mat, new_path, unicode, strings):
    """In-place overwrite of a material's MTD string; zero-fill the remainder."""
    enc = new_path.encode('utf-16le' if unicode else 'shift_jis')
    o, ol = mat['mtd_off'], mat['mtd_len']
    assert len(enc) < ol, (new_path, ol)
    # nothing else may point into the overwritten span (string pooling of suffixes)
    for so, sl in strings:
        if so != o and o < so <= o + ol:
            raise AssertionError('string at 0x%x points inside MTD string 0x%x' % (so, o))
    fl[o:o + ol] = enc + b'\0' * (ol - len(enc))
    return fl


def bhf3_entries(h):
    """BHF3 header (map .tpfbhd) -> entries; same layout as material_ao.bhf3_entries."""
    assert h[:4] == b'BHF3', h[:4]
    out = []
    for i in range(struct.unpack_from('<i', h, 0x10)[0]):
        o = 0x20 + i * 0x18
        fl, sz, off, idn, no, usz = struct.unpack_from('<IIIiII', h, o)
        out.append(dict(i=i, size=sz, off=off, name=h[no:h.index(b'\0', no)].decode('shift_jis')))
    return out


def basename(p):
    return p.replace(S.SEP, '/').split('/')[-1]


def counterpart_path(p):
    """strip `_Spec` from the basename only, keep the directory and case."""
    cut = max(p.rfind(S.SEP), p.rfind('/')) + 1
    b = p[cut:]
    nb = SPEC_RE.sub('', b, count=1)
    return p[:cut] + nb


# ------------------------------------------------------------------ DDS / TPF
def dds_format(dds):
    if dds[:4] != b'DDS ':
        return '?'
    fcc = dds[0x54:0x58]
    if fcc == b'DX10':
        return 'DX10/dxgi%d' % struct.unpack_from('<I', dds, 0x80)[0]
    if fcc == b'\0\0\0\0':
        return 'uncompressed%dbpp' % struct.unpack_from('<I', dds, 0x58)[0]
    return fcc.decode('ascii', 'replace')


DXGI_NAMES = {71: 'BC1', 72: 'BC1_SRGB', 74: 'BC2', 77: 'BC3', 78: 'BC3_SRGB', 80: 'BC4', 83: 'BC5',
              95: 'BC6H_UF16', 98: 'BC7', 99: 'BC7_SRGB', 28: 'RGBA8', 87: 'BGRA8'}


def fmt_label(tpf_byte, dds):
    f = dds_format(dds)
    if f.startswith('DX10/dxgi'):
        n = int(f[9:])
        f = 'DX10 ' + DXGI_NAMES.get(n, 'dxgi%d' % n)
    return 'tpf%d %s' % (tpf_byte, f)


def fmt_workflow_guess(label):
    """engine rule from material-ao notes when the MTD lacks g_MaterialWorkflow."""
    if 'DXT1' in label or 'BC1' in label:
        return 'packed (BC1)'
    if 'BC7' in label or 'DXT5' in label or 'BC3' in label:
        return 'PTDE (BC7/BC3)'
    return 'unknown'


# ------------------------------------------------------------------ archives
def dcx_read(raw):
    """S.dcx_read, tolerant of the 3 RC4 objbnds (o0005/o2381/o2383) whose zlib stream has no
    end-of-stream/adler trailer (full payload decompresses; size checked)."""
    try:
        return S.dcx_read(raw)
    except zlib.error:
        assert raw[:4] == b'DCX\0' and raw[0x28:0x2C] == b'DFLT'
        zs = raw.index(b'DCA\0') + 8
        data = zlib.decompressobj().decompress(raw[zs:])
        assert len(data) == struct.unpack('>I', raw[0x1C:0x20])[0]
        return raw[:zs], data




def read_archive(path):
    raw = open(path, 'rb').read()
    hdr, data = dcx_read(raw)
    ents = S.bnd3_read(data)
    return raw, hdr, data, ents


def archives():
    return sorted(glob.glob(os.path.join(OBJ, '*.objbnd.dcx')))


def game_running():
    try:
        out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'],
                             capture_output=True, text=True).stdout
    except OSError:
        return True
    return 'DarkSoulsRemastered.exe' in out


# ------------------------------------------------------------------ audit
def audit():
    mtds = load_mtds()
    dup = {k: [s for _, s in v] for k, v in mtds.items() if len(v) > 1}
    bad_counts = [v[0][0] for v in mtds.values() for _, i in v if not i['count_ok']]

    def mtd(base):
        v = mtds.get(base.lower())
        return v[0][1] if v else None  # Mtd.mtdbnd first (loaded first)

    # global texture index over every obj tpf
    texidx = {}
    arch = []
    for p in archives():
        raw, hdr, data, ents = read_archive(p)
        a = dict(file=os.path.basename(p), md5=md5(raw), dcx_hdr=hdr.hex(), size=len(raw), flvers=[],
                 tpf={}, entries=[(e['id'], e['name'], len(e['data']), e['data'][:4].hex()) for e in ents])
        for k, e in enumerate(ents):
            d = e['data']
            if d[:4] == b'TPF\0':
                for t in S.tpf_read(d):
                    lab = fmt_label(t['format'], t['dds'])
                    a['tpf'][t['name']] = lab
                    texidx.setdefault(t['name'].lower(), []).append((a['file'], lab))
            if d[:4] == b'DCX\0':
                a.setdefault('nested_dcx', []).append(e['name'])
            if d[:6] == b'FLVER\0':
                f = flver_parse(d)
                a['flvers'].append(dict(entry=k, name=e['name'], unicode=f['unicode'], version=f['version'],
                                        materials=[{x: m[x] for x in ('i', 'name', 'mtd', 'textures', 'gx')}
                                                   for m in f['materials']]))
            elif b'FLVER\0' in d[:0x40]:
                a.setdefault('odd', []).append(e['name'])
        arch.append(a)

    # vanilla (pre-RC4) reference: material name -> mtd basename
    vanilla = {}
    for p in glob.glob(os.path.join(VANILLA_OBJ, '*.objbnd.dcx')):
        try:
            raw, hdr, data, ents = read_archive(p)
        except Exception:
            continue
        vm = {}
        for e in ents:
            if e['data'][:6] == b'FLVER\0':
                for m in flver_parse(e['data'])['materials']:
                    vm.setdefault(basename(e['name']), {})[m['i']] = (m['name'], basename(m['mtd']))
        vanilla[os.path.basename(p)] = vm

    # read-only index of map texture archives (map/mXX/*.tpfbhd + .tpfbdt; .bak and unpacked dirs skipped)
    mapidx = {}
    for hp in sorted(glob.glob(os.path.join(ROOT, 'map', 'm[0-9][0-9]', '*.tpfbhd'))):
        h = open(hp, 'rb').read()
        if h[:4] != b'BHF3':
            continue
        for e in bhf3_entries(h):
            nm = basename(e['name'])
            base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
            mapidx.setdefault(base.lower(), (hp, e))
    fmt_cache = {}

    def map_tex(n):
        k = n.lower()
        if k not in mapidx:
            return None
        if k not in fmt_cache:
            hp, e = mapidx[k]
            with open(hp[:-3] + 'bdt', 'rb') as f:
                f.seek(e['off']); raw = f.read(e['size'])
            t = S.tpf_read(dcx_read(raw)[1] if raw[:4] == b'DCX\0' else raw)
            t = [x for x in t if x['name'].lower() == k] or t
            fmt_cache[k] = '%s (map/%s)' % (fmt_label(t[0]['format'], t[0]['dds']),
                                           os.path.relpath(hp, os.path.join(ROOT, 'map')).replace(S.SEP, '/'))
        return fmt_cache[k]

    wf1_other = []
    stats = collections.Counter()
    mapping = collections.Counter()
    variants = collections.Counter()
    all_mtds = collections.Counter()
    flagged, swaps = [], []
    for a in arch:
        stats['archives'] += 1
        a['swaps'] = []
        for fv in a['flvers']:
            stats['flvers'] += 1
            for m in fv['materials']:
                stats['materials'] += 1
                b = basename(m['mtd'])
                all_mtds[b] += 1
                stem = b.rsplit('.', 1)[0]
                for tag in re.findall(r'_(Alp|Edge|Spec|Water|Snow|Glow|Add|Sub|Mul|DSB|Ins|Fur)\b', stem, re.I):
                    variants[tag] += 1
                mi = mtd(b)
                if mi and mi['params'].get('g_MaterialWorkflow', (0, [0]))[1] == [1] and not SPEC_RE.search(b):
                    wf1_other.append((a['file'], basename(fv['name']), m['i'], m['name'], b))
                if not SPEC_RE.search(b):
                    continue
                stats['spec_materials'] += 1
                flver_slots = [t for t, _ in m['textures']]
                fs = sorted(t for t in flver_slots if t)
                rec = dict(archive=a['file'], flver=basename(fv['name']), entry=fv['entry'], mat=m['i'],
                           mat_name=m['name'], old=b, old_path=m['mtd'], reasons=[], notes=[],
                           flver_slots=flver_slots,
                           empty_slots=[t for t, p_ in m['textures'] if not p_])
                om = mtd(b)
                # tier 1: strip _Spec; tier 2 (only if tier 1 name missing): also strip the area
                # prefix A_19_/A10_/... (the user's own o1323 + m15_01 precedent: A_19_M[DB]_Spec -> M[DB])
                p1 = counterpart_path(m['mtd'])
                cut = max(p1.rfind(S.SEP), p1.rfind('/')) + 1
                p2 = p1[:cut] + re.sub(r'^A_?\d+_', '', p1[cut:])
                if mtd(basename(p1)):
                    tier, newp = 1, p1
                elif p2 != p1 and mtd(basename(p2)):
                    tier, newp = 2, p2
                else:
                    tier, newp = 0, p1
                nb = basename(newp)
                rec.update(new=nb, new_path=newp, tier=tier)
                nm_ = mtd(nb) if tier else None
                if om is None:
                    rec['reasons'].append('old MTD %s not in mtd/ set' % b)
                if nm_ is None:
                    rec['reasons'].append('no counterpart: %s%s not in mtd/ set' % (
                        basename(p1), (' nor ' + basename(p2)) if p2 != p1 else ''))
                if om and nm_:
                    os_ = [t for t, _, _ in om['textures']]
                    ns_ = [t for t, _, _ in nm_['textures']]
                    rec['old_mtd_slots'], rec['new_mtd_slots'] = os_, ns_
                    rec['old_spx'], rec['new_spx'] = om['spx'], nm_['spx']
                    same = om['spx'] == nm_['spx'] and sorted(os_) == sorted(ns_)
                    if same:
                        rec['rule'] = 'old/new MTD: same spx + texture slots'
                        if fs != sorted(ns_):
                            rec['notes'].append('pre-existing: FLVER slots %s vs MTD slots %s (unchanged by swap)'
                                                % (fs, ns_))
                    elif fs == sorted(ns_):
                        rec['rule'] = 'FLVER slots == new MTD slots'
                        if om['spx'] != nm_['spx']:
                            rec['notes'].append('spx %s -> %s' % (om['spx'], nm_['spx']))
                    else:
                        rec['reasons'].append('slots: FLVER %s, old MTD %s (%s), new MTD %s (%s)'
                                              % (fs, os_, om['spx'], ns_, nm_['spx']))
                    pd = {}
                    for k in sorted(set(om['params']) | set(nm_['params'])):
                        ov, nv = om['params'].get(k), nm_['params'].get(k)
                        if ov != nv:
                            pd[k] = [ov[1] if ov else 'absent', nv[1] if nv else 'absent']
                    rec['param_diff'] = pd
                    rec['old_wf'] = om['params'].get('g_MaterialWorkflow', (None, 'absent'))[1]
                    rec['new_wf'] = nm_['params'].get('g_MaterialWorkflow', (None, 'absent'))[1]
                    if not (om['count_ok'] and nm_['count_ok']):
                        rec['reasons'].append('MTD parse count mismatch')
                # spec texture format
                spec = [p_ for t, p_ in m['textures'] if t == 'g_Specular']
                fmts = []
                for sp in spec:
                    n = basename(sp).rsplit('.', 1)[0]
                    if n in a['tpf']:
                        fmts.append('%s: %s (own tpf)' % (n, a['tpf'][n]))
                    elif n.lower() in texidx:
                        fa, lab = texidx[n.lower()][0]
                        fmts.append('%s: %s (%s)' % (n, lab, fa))
                    elif n and map_tex(n):
                        fmts.append('%s: %s' % (n, map_tex(n)))
                    else:
                        fmts.append('%s: not found in obj/ or map/' % n if n else '(empty path)')
                rec['spec_tex'] = fmts or ['no g_Specular slot']
                if rec['reasons']:
                    # nearest candidates: same family, same spx as old, slots == FLVER slots
                    fam = re.sub(r'^A_?\d+_', '', SPEC_RE.sub('', b)).split('[')[0].lower()
                    rec['candidates'] = sorted(
                        v[0][0] for k, v in mtds.items() if not SPEC_RE.search(k) and om and
                        re.sub(r'^a_?\d+_', '', k).split('[')[0] == fam and v[0][1]['spx'] == om['spx'] and
                        sorted(t for t, _, _ in v[0][1]['textures']) == fs)
                # vanilla reference
                van = vanilla.get(a['file'], {}).get(rec['flver'], {}).get(m['i'])
                rec['vanilla'] = ('%s / %s' % van) if van else None
                if rec['reasons']:
                    flagged.append(rec); stats['flagged'] += 1
                else:
                    swaps.append(rec); a['swaps'].append(rec); stats['swappable'] += 1
                    mapping[(b, nb, tier)] += 1
    # precedents: earlier user-approved swaps (read-only diff of backups vs live)
    precedents = collections.Counter()

    def flver_mtds(raw):
        if raw[:4] == b'DCX\0':
            raw = dcx_read(raw)[1]
        if raw[:4] == b'BND3':
            return {(basename(e['name']), m['i']): basename(m['mtd']) for e in S.bnd3_read(raw)
                    if e['data'][:6] == b'FLVER\0' for m in flver_parse(e['data'])['materials']}
        return {('', m['i']): basename(m['mtd']) for m in flver_parse(raw)['materials']}

    pairs = [(os.path.join(OBJ, fn + '.bak'), os.path.join(OBJ, fn), 'obj/' + fn)
             for fn in ('o1323.objbnd.dcx', 'o8600.objbnd.dcx')]
    for bdir in glob.glob(os.path.join(MOD, '*_spec_mtd_backup_*')):
        area = re.match(r'(m\d\d_\d\d)_', os.path.basename(bdir))  # m15_01_spec_mtd_backup_* -> m15_01_00_00
        if not area:
            continue
        for f in glob.glob(os.path.join(bdir, '*.flver.dcx')):
            live = os.path.join(ROOT, 'map', area.group(1) + '_00_00', os.path.basename(f))
            pairs.append((f, live, os.path.relpath(live, ROOT).replace(S.SEP, '/')))
    for old_f, new_f, label in pairs:
        if not (os.path.exists(old_f) and os.path.exists(new_f)):
            continue
        a_, b_ = flver_mtds(open(old_f, 'rb').read()), flver_mtds(open(new_f, 'rb').read())
        for k in a_:
            if k in b_ and a_[k] != b_[k]:
                precedents[(a_[k], b_[k], label)] += 1
    # read-only scan of WitchyBND folders / .bak files
    extras = []
    for p in sorted(glob.glob(os.path.join(OBJ, '*'))):
        if p.endswith('.objbnd.dcx'):
            continue
        hits = []
        if os.path.isdir(p):
            for f in glob.glob(os.path.join(p, '**', '*.flver'), recursive=True):
                for m in flver_parse(open(f, 'rb').read())['materials']:
                    hits.append((os.path.relpath(f, p), m['name'], basename(m['mtd'])))
        else:
            try:
                raw, hdr, data, ents = read_archive(p)
                for e in ents:
                    if e['data'][:6] == b'FLVER\0':
                        for m in flver_parse(e['data'])['materials']:
                            hits.append((basename(e['name']), m['name'], basename(m['mtd'])))
            except Exception as ex:
                hits.append(('?', str(ex), ''))
        extras.append(dict(path=os.path.basename(p), spec=[h for h in hits if SPEC_RE.search(h[2])],
                           materials=len(hits)))
    stats['other_obj_files'] = len(extras)
    res = dict(stats=dict(stats), mapping=[[o, n, t, c] for (o, n, t), c in sorted(mapping.items())],
               precedents=[[o, n, l, c] for (o, n, l), c in sorted(precedents.items())],
               workflow1_non_spec=wf1_other,
               variants=dict(variants), mtd_usage=dict(all_mtds.most_common()), swaps=swaps, flagged=flagged,
               mtd_duplicates=dup, mtd_count_mismatch=bad_counts, extras=extras,
               archives=[{k: a[k] for k in ('file', 'md5', 'size', 'dcx_hdr', 'entries')} |
                         dict(flvers=[dict(name=basename(f['name']), unicode=f['unicode'],
                                           materials=[[m['i'], m['name'], basename(m['mtd'])] for m in f['materials']])
                                      for f in a['flvers']],
                              swaps=len(a['swaps']), nested_dcx=a.get('nested_dcx', []), odd=a.get('odd', []))
                         for a in arch])
    json.dump(res, open(AUDIT_JSON, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    write_md(res)
    print(json.dumps(res['stats']))
    for x in res['mapping']:
        print('  map', x)
    for x in res['precedents']:
        print('  precedent', x)
    print('flagged', len(flagged), 'mtd count mismatches', len(bad_counts), 'dup names', sorted(dup))
    return res


def write_md(res):
    st = res['stats']
    L = ['# obj/ `_Spec` MTD audit (2026-11-22)', '',
         'Generated by `metal_roughness_patch/obj_spec_swap.py audit`. Machine-readable: `obj-spec-audit.json`.', '',
         '## Summary', '',
         '| | count |', '|---|---|']
    for k in ('archives', 'flvers', 'materials', 'spec_materials', 'swappable', 'flagged', 'other_obj_files'):
        L.append('| %s | %d |' % (k, st.get(k, 0)))
    L += ['', '`archives` = `obj/*.objbnd.dcx`; `other_obj_files` = the `.bak` copies and WitchyBND folders '
          'of o1323 / o8600 (read-only, see below).', '',
          '## Counterpart rule', '',
          '- tier 1: the MTD name with `_Spec` removed, if it exists in `mtd/Mtd.mtdbnd.dcx`.',
          '- tier 2 (only when tier 1 is missing): also drop the area prefix (`A_19_`, `A10_`, `A11_` ...). '
          'This is the mapping the user already chose by hand (o1323 and the m15_01 map swap: `A_19_M[DB]_Spec` -> `M[DB]`).',
          '- swap only if old and new MTD have the same spx and texture slots, or the FLVER material\'s slots equal '
          'the new MTD\'s slots exactly; otherwise flag and leave.',
          '- only the MTD path string changes (in place, zero-filled); names, textures, gx, flags untouched.',
          '', '## Mapping (old MTD -> new MTD)', '', '| old | new | tier | materials |', '|---|---|---|---|']
    L += ['| `%s` | `%s` | %d | %d |' % tuple(r) for r in res['mapping']]
    L += ['', '## Precedents (earlier swaps, backups vs live)', '', '| old | new | file | materials |', '|---|---|---|---|']
    L += ['| `%s` | `%s` | %s | %d |' % tuple(r) for r in res['precedents']]
    L += ['', '## Workflow-1 MTDs without `_Spec` in the name (report only, not changed)', '']
    L += ['- %s %s mat %d %s: `%s`' % tuple(r) for r in res['workflow1_non_spec']] or ['None.']
    # per pair: param diff + workflow + slots (first record of each pair)
    seen = set()
    L += ['', '## Counterpart comparison', '']
    for r in res['swaps'] + res['flagged']:
        key = (r['old'], r['new'])
        if key in seen:
            continue
        seen.add(key)
        L.append('### `%s` -> `%s`' % key)
        L.append('- spx: %s -> %s' % (r.get('old_spx'), r.get('new_spx')))
        L.append('- texture slots: %s -> %s' % (r.get('old_mtd_slots'), r.get('new_mtd_slots')))
        L.append('- g_MaterialWorkflow: %s -> %s' % (r.get('old_wf'), r.get('new_wf')))
        for k, (a, b) in (r.get('param_diff') or {}).items():
            L.append('- param `%s`: %s -> %s' % (k, a, b))
        if r['reasons']:
            L.append('- FLAGGED: ' + '; '.join(r['reasons']))
        L.append('')
    L += ['## Flagged (left unchanged)', '']
    if not res['flagged']:
        L.append('None.')
    else:
        L += ['| archive | flver | mat | name | MTD | reason | empty slots | candidates (same spx, slots = FLVER) | spec texture | vanilla (pre-RC4) |',
              '|---|---|---|---|---|---|---|---|---|---|']
        for r in res['flagged']:
            L.append('| %s | %s | %d | %s | `%s` | %s | %s | %s | %s | %s |' % (
                r['archive'], r['flver'], r['mat'], r['mat_name'], r['old'], '; '.join(r['reasons']),
                ' '.join(r['empty_slots']) or '-', ', '.join(r.get('candidates', [])) or '-',
                '; '.join(r['spec_tex']), r['vanilla'] or 'n/a'))
    L += ['', '## Swapped materials (per archive)', '',
          '| archive | flver | mat | material name | old | new | tier | rule / notes | FLVER slots | spec texture format | vanilla (pre-RC4) MTD |',
          '|---|---|---|---|---|---|---|---|---|---|---|']
    for r in res['swaps']:
        L.append('| %s | %s | %d | %s | `%s` | `%s` | %d | %s | %s | %s | %s |' % (
            r['archive'], r['flver'], r['mat'], r['mat_name'], r['old'], r['new'], r['tier'],
            '; '.join([r.get('rule', '')] + r['notes']), ' '.join(r['flver_slots']),
            '; '.join(r['spec_tex']), r['vanilla'] or 'n/a'))
    L += ['', '## Other files in obj/ (read-only, not touched)', '']
    for e in res['extras']:
        L.append('- `%s`: %d materials, %d `_Spec`%s' % (e['path'], e['materials'], len(e['spec']),
                                                       (': ' + ', '.join('%s %s' % (x[1], x[2]) for x in e['spec'])) if e['spec'] else ''))
    L += ['', '## Variant tags seen in MTD names (all materials)', '']
    L += ['- `_%s`: %d' % kv for kv in sorted(res['variants'].items())]
    L += ['', '## MTD usage (all obj materials)', '', '| MTD | materials |', '|---|---|']
    L += ['| `%s` | %d |' % kv for kv in res['mtd_usage'].items()]
    L += ['', '## Per-archive table', '', '| archive | FLVERs | materials | `_Spec` swapped | MTDs |', '|---|---|---|---|---|']
    for a in res['archives']:
        mt = collections.Counter(m[2] for f in a['flvers'] for m in f['materials'])
        L.append('| %s | %d | %d | %d | %s |' % (a['file'], len(a['flvers']), sum(len(f['materials']) for f in a['flvers']),
                                                a['swaps'], ', '.join('%s x%d' % kv for kv in mt.items())))
    open(AUDIT_MD, 'w', encoding='utf-8').write('\n'.join(L) + '\n')


# ------------------------------------------------------------------ build
def patch_archive(raw, recs):
    hdr, data = dcx_read(raw)
    ents = S.bnd3_read(data)
    out = bytearray(data)
    by_entry = collections.defaultdict(list)
    for r in recs:
        by_entry[r['entry']].append(r)
    for k, rs in by_entry.items():
        e = ents[k]
        fl = bytearray(e['data'])
        f = flver_parse(bytes(fl))
        done = set()
        for r in rs:
            m = f['materials'][r['mat']]
            assert m['name'] == r['mat_name'] and m['mtd'] == r['old_path'], (m['name'], m['mtd'])
            if m['mtd_off'] in done:
                continue  # shared string already rewritten
            flver_set_mtd(fl, m, r['new_path'], f['unicode'], f['strings'])
            done.add(m['mtd_off'])
        assert len(fl) == len(e['data'])
        out[e['_off']:e['_off'] + len(fl)] = fl
    data2 = bytes(out)
    return S.dcx_write(hdr, data2), data, data2


def build():
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    os.makedirs(BUILD, exist_ok=True)
    by_arch = collections.defaultdict(list)
    for r in res['swaps']:
        by_arch[r['archive']].append(r)
    src_md5 = {a['file']: a['md5'] for a in res['archives']}
    man = {}
    for fn, recs in sorted(by_arch.items()):
        p = os.path.join(OBJ, fn)
        raw = open(p, 'rb').read()
        assert md5(raw) == src_md5[fn], 'archive changed since audit: ' + fn
        new, d0, d1 = patch_archive(raw, recs)
        open(os.path.join(BUILD, fn), 'wb').write(new)
        man[fn] = dict(src_md5=md5(raw), new_md5=md5(new), src_size=len(raw), new_size=len(new),
                       materials=len(recs))
    json.dump(man, open(BUILD_JSON, 'w'), indent=1)
    print('built', len(man), 'archives,', sum(v['materials'] for v in man.values()), 'materials ->', BUILD)


# ------------------------------------------------------------------ verify
def verify(sample=60):
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    man = json.load(open(BUILD_JSON))
    swaps = collections.defaultdict(list)
    for r in res['swaps']:
        swaps[r['archive']].append(r)
    flagged_keys = {(r['archive'], r['entry'], r['mat']) for r in res['flagged']}
    fails = 0
    # 1. round-trip of unchanged archives through reader + writer, no edits
    unchanged = [a['file'] for a in res['archives'] if a['file'] not in man]
    random.seed(1)
    pick = random.sample(unchanged, min(sample, len(unchanged)))
    rt_dec = rt_dcx = rt_bnd = 0
    for fn in pick:
        raw = open(os.path.join(OBJ, fn), 'rb').read()
        hdr, data = dcx_read(raw)
        ents = S.bnd3_read(data)
        # writer path used by build: splice every entry back at its offset (no edit)
        out = bytearray(data)
        for e in ents:
            out[e['_off']:e['_off'] + len(e['data'])] = e['data']
        rt_dec += bytes(out) == data
        rt_dcx += S.dcx_write(hdr, bytes(out)) == raw
        rt_bnd += S.bnd3_rebuild(data, {}) == data  # generic re-layout writer, for reference
    print('round-trip unchanged sample %d: decompressed identical %d, DCX identical %d, bnd3_rebuild identical %d'
          % (len(pick), rt_dec, rt_dcx, rt_bnd))
    fails += (rt_dec != len(pick))
    # 2. built archives: parse, compare with source
    tot_mats = 0
    for fn, v in sorted(man.items()):
        src = open(os.path.join(OBJ, fn), 'rb').read()
        if md5(src) != v['src_md5']:
            src = open(os.path.join(BACKUP, fn), 'rb').read()  # already installed: compare against backup
        new = open(os.path.join(BUILD, fn), 'rb').read()
        assert md5(new) == v['new_md5']
        h0, d0 = dcx_read(src); h1, d1 = dcx_read(new)
        ok = True
        # header identical except the compressed size field
        hh0, hh1 = bytearray(h0), bytearray(h1)
        hh0[0x20:0x24] = hh1[0x20:0x24] = b'\0' * 4
        ok &= hh0 == hh1 and len(d0) == len(d1)
        e0, e1 = S.bnd3_read(d0), S.bnd3_read(d1)
        ok &= d0[:min(e['_off'] for e in e0)] == d1[:min(e['_off'] for e in e1)]  # header + table + names
        ok &= [(e['id'], e['name'], e['_off'], len(e['data'])) for e in e0] == \
              [(e['id'], e['name'], e['_off'], len(e['data'])) for e in e1]
        touched = {r['entry'] for r in swaps[fn]}
        for k, (a, b) in enumerate(zip(e0, e1)):
            if k not in touched:
                ok &= a['data'] == b['data']
                continue
            fa, fb = flver_parse(a['data']), flver_parse(b['data'])
            # allowed byte ranges: the MTD strings of the swapped materials
            allowed = set()
            for r in swaps[fn]:
                if r['entry'] == k:
                    m = fa['materials'][r['mat']]
                    allowed.update(range(m['mtd_off'], m['mtd_off'] + m['mtd_len']))
            diff = [i for i in range(len(a['data'])) if a['data'][i] != b['data'][i]] if a['data'] != b['data'] else []
            ok &= all(i in allowed for i in diff)
            for ma, mb in zip(fa['materials'], fb['materials']):
                want = ma['mtd']
                for r in swaps[fn]:
                    if r['entry'] == k and r['mat'] == ma['i']:
                        want = r['new_path']; tot_mats += 1
                ok &= mb['mtd'] == want and mb['name'] == ma['name'] and mb['textures'] == ma['textures'] \
                    and mb['gx'] == ma['gx'] and mb['flags'] == ma['flags']
                if SPEC_RE.search(basename(mb['mtd'])) and (fn, k, ma['i']) not in flagged_keys:
                    ok = False
        if not ok:
            fails += 1
            print('FAIL', fn)
    print('built archives verified: %d, swapped materials re-parsed: %d, failures: %d' % (len(man), tot_mats, fails))
    # 3. residual _Spec in the would-be obj/ (built where present, else live)
    resid = []
    for p in archives():
        fn = os.path.basename(p)
        q = os.path.join(BUILD, fn) if fn in man else p
        raw, hdr, data, ents = read_archive(q)
        for k, e in enumerate(ents):
            if e['data'][:6] == b'FLVER\0':
                for m in flver_parse(e['data'])['materials']:
                    if SPEC_RE.search(basename(m['mtd'])):
                        resid.append((fn, k, m['i'], basename(m['mtd']), (fn, k, m['i']) in flagged_keys))
    print('residual _Spec references after patch: %d (flagged and left: %d)'
          % (len(resid), sum(1 for x in resid if x[4])))
    for x in resid:
        if not x[4]:
            print('  UNEXPECTED', x); fails += 1
    # 4. material list diff summary
    pairs = collections.Counter((r['old'], r['new']) for r in res['swaps'])
    print('material list diff (old -> new, count):')
    for (o, n), c in sorted(pairs.items()):
        print('  %s -> %s  x%d' % (o, n, c))
    print('VERIFY', 'OK' if not fails else 'FAILED (%d)' % fails)
    return fails == 0


# ------------------------------------------------------------------ backup / install / restore
def backup():
    man = json.load(open(BUILD_JSON))
    os.makedirs(BACKUP, exist_ok=True)
    mp = os.path.join(BACKUP, 'manifest.json')
    bm = json.load(open(mp)) if os.path.exists(mp) else {}
    for fn, v in sorted(man.items()):
        dst = os.path.join(BACKUP, fn)
        if os.path.exists(dst):
            assert md5f(dst) == v['src_md5'], 'existing backup differs from build source: ' + fn
        else:
            src = os.path.join(OBJ, fn)
            assert md5f(src) == v['src_md5'], 'live archive is not the build source: ' + fn
            shutil.copyfile(src, dst)
            assert md5f(dst) == v['src_md5']
        bm[fn] = dict(orig_md5=v['src_md5'], patched_md5=v['new_md5'])
    json.dump(bm, open(mp, 'w'), indent=1)
    print('backed up', len(man), '->', BACKUP)


def install():
    if game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    man = json.load(open(BUILD_JSON))
    bm = json.load(open(os.path.join(BACKUP, 'manifest.json')))
    n = 0
    for fn, v in sorted(man.items()):
        assert fn in bm and md5f(os.path.join(BACKUP, fn)) == v['src_md5'], 'no backup for ' + fn
        live = os.path.join(OBJ, fn)
        h = md5f(live)
        if h == v['new_md5']:
            continue
        assert h == v['src_md5'], 'live archive changed since build: ' + fn
        shutil.copyfile(os.path.join(BUILD, fn), live)
        assert md5f(live) == v['new_md5']
        n += 1
    print('installed', n, 'archives (', len(man), 'in build )')


def restore(force=False):
    if game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    bm = json.load(open(os.path.join(BACKUP, 'manifest.json')))
    n = 0
    for fn, v in sorted(bm.items()):
        live = os.path.join(OBJ, fn)
        h = md5f(live) if os.path.exists(live) else None
        if h == v['orig_md5']:
            continue
        if h != v['patched_md5'] and not force:
            print('SKIP (live is neither original nor patched; --force to overwrite):', fn); continue
        shutil.copyfile(os.path.join(BACKUP, fn), live)
        assert md5f(live) == v['orig_md5']
        n += 1
    print('restored', n, 'archives')


if __name__ == '__main__':
    st = sys.argv[1] if len(sys.argv) > 1 else 'audit'
    {'audit': audit, 'build': build, 'verify': verify, 'backup': backup, 'install': install,
     'restore': lambda: restore('--force' in sys.argv)}[st]()
