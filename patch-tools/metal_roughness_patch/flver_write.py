"""Structural FLVER2 editor for DSR map pieces (version 0x2000C/D, little endian, UTF-16 strings).

Method: full RE-SERIALIZE of everything before `data_off` (header, fixed tables, layout members,
bounding boxes, mesh index lists, GX lists, strings) from a parsed model, then the vertex/index data
block is copied verbatim. Face set `ioff` and vertex buffer `boff` are relative to `data_off`, so the
data block never changes; only header `data_off` and the absolute pointers before it move.

The emitter reproduces the layout DSR's tools wrote (measured, see `heightmap-patcher.md`):
  0x80 header | dummies | materials | bones | meshes | face sets | vertex buffers | layout headers |
  texture headers | layout members (pad 0x10) | mesh bboxes (pad 0x10) | mesh bone-index lists
  (pad 0x10) | mesh face-set lists (pad 0x10) | mesh vb lists (pad 0x10) | GX lists (pad 0x10) |
  strings: per material name, mtd, then (path, type) per texture; then bone names | pad 0x20 | data
A file whose no-op re-serialization is not byte-identical to the original is REFUSED (`Doc(strict=True)`).

Edits:
  doc.set_mtd(mat, path)                       longer/shorter strings fine
  doc.set_texture(mat, type, path, tail=None)  replace the path of an existing entry of that type, or
                                               INSERT a new entry at the end of the material's run
                                               (tail = 0x18 bytes after the two string offsets; default
                                               copied from real M[DBH] g_Height entries:
                                               scale 1.0,1.0  unk10=1 unk11=1  rest 0)
Later materials' tex_index shifts automatically (runs are kept contiguous and in order).

CLI:  py -3 flver_write.py gate [glob]    no-op round trip over every map FLVER, report + refuse list
      py -3 flver_write.py proof          edit proofs -> work/mapheight/build/_proofs/flver_proof.json
"""
import sys, os, struct, glob, hashlib, collections

HDR = 0x80
DUMMY_SZ, MAT_SZ, BONE_SZ, MESH_SZ, FS_SZ, VB_SZ, LAYOUT_SZ, TEX_SZ, MEMBER_SZ = \
    0x40, 0x20, 0x80, 0x30, 0x20, 0x20, 0x10, 0x20, 0x14
HEIGHT_TAIL = struct.pack('<ffBB2x3f', 1.0, 1.0, 1, 1, 0.0, 0.0, 0.0)
assert len(HEIGHT_TAIL) == 0x18


class Refused(Exception):
    pass


def _u16(b, o):
    e = o
    while b[e:e + 2] != b'\0\0':
        e += 2
    return b[o:e].decode('utf-16le'), e + 2  # (string, end incl. terminator)


def _enc(s):
    return s.encode('utf-16le') + b'\0\0'


def _pad(out, a):
    while len(out) % a:
        out.append(0)


class Doc:
    def __init__(self, data, strict=True):
        b = self.orig = bytes(data)
        if b[:6] != b'FLVER\0' or b[6:8] != b'L\0':
            raise Refused('not a little-endian FLVER')
        self.version, data_off, data_len, nd, nm, nb, nmesh, nvb = struct.unpack_from('<8i', b, 0x08)
        if self.version not in (0x2000C, 0x2000D):
            raise Refused('version %x' % self.version)
        if b[0x49] != 1:
            raise Refused('not UTF-16')
        nfs, nlay, ntex = struct.unpack_from('<3i', b, 0x50)
        if data_off + data_len != len(b):
            raise Refused('data_off+data_len != file size')
        self.header = bytearray(b[:HDR])
        o = HDR
        self.dummies = b[o:o + nd * DUMMY_SZ]; o += nd * DUMMY_SZ
        self.mat_raw = [bytearray(b[o + i * MAT_SZ:o + (i + 1) * MAT_SZ]) for i in range(nm)]; o += nm * MAT_SZ
        self.bone_raw = [bytearray(b[o + i * BONE_SZ:o + (i + 1) * BONE_SZ]) for i in range(nb)]; o += nb * BONE_SZ
        self.mesh_raw = [bytearray(b[o + i * MESH_SZ:o + (i + 1) * MESH_SZ]) for i in range(nmesh)]; o += nmesh * MESH_SZ
        self.facesets = b[o:o + nfs * FS_SZ]; o += nfs * FS_SZ
        self.vbuffers = b[o:o + nvb * VB_SZ]; o += nvb * VB_SZ
        self.lay_raw = [bytearray(b[o + i * LAYOUT_SZ:o + (i + 1) * LAYOUT_SZ]) for i in range(nlay)]; o += nlay * LAYOUT_SZ
        tex_off = o
        texs = []
        for k in range(ntex):
            po, to = struct.unpack_from('<ii', b, o + k * TEX_SZ)
            texs.append(dict(path=_u16(b, po)[0], type=_u16(b, to)[0], tail=b[o + k * TEX_SZ + 8:o + (k + 1) * TEX_SZ]))
        o += ntex * TEX_SZ
        self.tables_end = o
        # layout members
        self.lay_members = []
        for r in self.lay_raw:
            mc, z1, z2, mo = struct.unpack('<4i', r)
            self.lay_members.append(b[mo:mo + mc * MEMBER_SZ])
        # meshes: bbox + bone/fs/vb lists
        self.mesh_parts = []
        for r in self.mesh_raw:
            v = struct.unpack_from('<11i', r, 4)
            mat, defb, bcount, bbo, boneo, fsc, fso, vbc, vbo = v[0], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10]
            self.mesh_parts.append(dict(
                bbox=b[bbo:bbo + 0x18] if bbo else None,
                bones=b[boneo:boneo + 4 * bcount] if bcount else None, bone_off_zero=boneo == 0,
                fs=b[fso:fso + 4 * fsc], vb=b[vbo:vbo + 4 * vbc]))
        # materials, GX, texture runs
        self.gx = collections.OrderedDict()   # original offset -> bytes
        self.mats = []
        nxt = 0
        for i, r in enumerate(self.mat_raw):
            no, mt, tc, ti, flags, gxo = struct.unpack_from('<6i', r)
            if ti != nxt:
                raise Refused('texture runs not contiguous/in order (mat %d ti %d expected %d)' % (i, ti, nxt))
            nxt = ti + tc
            if gxo and gxo not in self.gx:
                self.gx[gxo] = self._gx_bytes(gxo)
            self.mats.append(dict(name=_u16(b, no)[0], mtd=_u16(b, mt)[0], gx=gxo, textures=texs[ti:ti + tc]))
        if nxt != ntex:
            raise Refused('%d textures not owned by a material' % (ntex - nxt))
        self.bones = [dict(name=_u16(b, struct.unpack_from('<i', r, 0x0C)[0])[0]) for r in self.bone_raw]
        # string trails: bytes between a string's terminator and the next string in emission order
        # (zero-filled residue of earlier in-place MTD shrinks, group padding). Kept verbatim; an
        # edited string reuses its old footprint when it fits.
        seq = []
        for i, r in enumerate(self.mat_raw):
            no, mt, tc, ti = struct.unpack_from('<4i', r)
            m = self.mats[i]
            seq += [(no, m, 'name'), (mt, m, 'mtd')]
            for k, t in enumerate(m['textures']):
                po, to = struct.unpack_from('<ii', b, tex_off + (ti + k) * TEX_SZ)
                seq += [(po, t, 'path'), (to, t, 'type')]
        for r, bo in zip(self.bone_raw, self.bones):
            seq.append((struct.unpack_from('<i', r, 0x0C)[0], bo, 'name'))
        for j, (o, obj, fld) in enumerate(seq):
            end = o + len(_enc(obj[fld]))
            nxt_o = seq[j + 1][0] if j + 1 < len(seq) else data_off
            if nxt_o < end:
                raise Refused('strings not in emission order / pooled (0x%x)' % o)
            obj['_' + fld] = (obj[fld], b[end:nxt_o])
        self.data = b[data_off:]
        self.data_off0 = data_off
        if strict:
            out = self.emit()
            if out != b:
                n = min(len(out), len(b))
                first = next((i for i in range(n) if out[i] != b[i]), n)
                raise Refused('no-op re-serialization differs at 0x%x (len %d vs %d)' % (first, len(out), len(b)))

    def _gx_bytes(self, o):
        b, p = self.orig, o
        while True:
            gid, unk, ln = struct.unpack_from('<iii', b, p)
            if ln < 12:
                raise Refused('bad gx item')
            p += ln
            if gid in (0x7FFFFFFF, -1):
                return b[o:p]

    # ------------------------------------------------------------ edits
    def set_mtd(self, mat, path):
        self.mats[mat]['mtd'] = path

    def remove_texture(self, mat, typ):
        """drop an EMPTY entry of that type (used to match vanilla run orders); -> True if removed."""
        run = self.mats[mat]['textures']
        hits = [k for k, t in enumerate(run) if t['type'] == typ]
        if len(hits) != 1 or run[hits[0]]['path']:
            raise Refused('material %d: remove_texture(%s) needs exactly one empty entry' % (mat, typ))
        del run[hits[0]]
        return True

    def set_texture(self, mat, typ, path, tail=None, at=None):
        """-> 'replaced' or 'inserted' (at = run position for an insert; default end)."""
        run = self.mats[mat]['textures']
        hits = [t for t in run if t['type'] == typ]
        if len(hits) > 1:
            raise Refused('material %d has %d %s entries' % (mat, len(hits), typ))
        if hits:
            t = hits[0]
            t['path'] = path
            if tail is not None:
                t['tail'] = tail
            elif t['tail'][8:10] == b'\0\0' and path:
                # empty entries store unk10/11 = 0; a filled entry uses 1,1 like every real one
                t['tail'] = t['tail'][:8] + b'\x01\x01' + t['tail'][10:]
            return 'replaced'
        run.insert(len(run) if at is None else at, dict(path=path, type=typ, tail=tail if tail is not None else HEIGHT_TAIL))
        return 'inserted'

    # ------------------------------------------------------------ emit
    def emit(self):
        nm, nb, nmesh, nlay = len(self.mats), len(self.bone_raw), len(self.mesh_raw), len(self.lay_raw)
        ntex = sum(len(m['textures']) for m in self.mats)
        out = bytearray(self.header)
        struct.pack_into('<i', out, 0x58, ntex)
        out += self.dummies
        mat_at = len(out); out += b'\0' * (nm * MAT_SZ)
        bone_at = len(out); out += b'\0' * (nb * BONE_SZ)
        mesh_at = len(out); out += b'\0' * (nmesh * MESH_SZ)
        out += self.facesets + self.vbuffers
        lay_at = len(out); out += b'\0' * (nlay * LAYOUT_SZ)
        tex_at = len(out); out += b'\0' * (ntex * TEX_SZ)
        # layout members
        for i, (r, mem) in enumerate(zip(self.lay_raw, self.lay_members)):
            rr = bytearray(r); struct.pack_into('<i', rr, 12, len(out)); out += mem
            out[lay_at + i * LAYOUT_SZ:lay_at + (i + 1) * LAYOUT_SZ] = rr
        _pad(out, 0x10)
        mesh = [bytearray(r) for r in self.mesh_raw]
        for k in ('bbox', 'bones', 'fs', 'vb'):
            fld = {'bbox': 0x18, 'bones': 0x1C, 'fs': 0x24, 'vb': 0x2C}[k]
            for r, p in zip(mesh, self.mesh_parts):
                if p[k] is None:
                    continue
                struct.pack_into('<i', r, fld, len(out)); out += p[k]
            _pad(out, 0x10)
        for i, r in enumerate(mesh):
            out[mesh_at + i * MESH_SZ:mesh_at + (i + 1) * MESH_SZ] = r
        gx_new = {}
        for o, gb in self.gx.items():
            gx_new[o] = len(out); out += gb
        _pad(out, 0x10)
        # strings
        def put(obj, fld):
            at = len(out)
            e = _enc(obj[fld])
            orig, trail = obj.get('_' + fld, (None, b''))
            if obj[fld] == orig:
                out.extend(e + trail)
            else:
                out.extend(e + bytes(1) * max(0, len(_enc(orig)) + len(trail) - len(e) if orig is not None else 0))
            return at

        ti = 0
        for i, (r, m) in enumerate(zip(self.mat_raw, self.mats)):
            rr = bytearray(r)
            no = put(m, 'name')
            mo = put(m, 'mtd')
            struct.pack_into('<4i', rr, 0, no, mo, len(m['textures']), ti)
            struct.pack_into('<i', rr, 0x14, gx_new[m['gx']] if m['gx'] else 0)
            out[mat_at + i * MAT_SZ:mat_at + (i + 1) * MAT_SZ] = rr
            for t in m['textures']:
                po = put(t, 'path')
                to = put(t, 'type')
                out[tex_at + ti * TEX_SZ:tex_at + (ti + 1) * TEX_SZ] = struct.pack('<ii', po, to) + t['tail']
                ti += 1
        _pad(out, 0x10)
        for i, (r, bo) in enumerate(zip(self.bone_raw, self.bones)):
            rr = bytearray(r); struct.pack_into('<i', rr, 0x0C, put(bo, 'name'))
            out[bone_at + i * BONE_SZ:bone_at + (i + 1) * BONE_SZ] = rr
        _pad(out, 0x20)
        struct.pack_into('<i', out, 0x0C, len(out))
        out += self.data
        return bytes(out)


# ------------------------------------------------------------------ helpers for callers
def map_flver_paths(pattern=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import map_spec_swap as M
    fl = M.map_flvers()
    if pattern:
        import fnmatch
        fl = [p for p in fl if fnmatch.fnmatch(M.rel(p).lower(), pattern.lower())]
    return fl


def gate(pattern=None, out_json=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import obj_spec_swap as O, map_spec_swap as M
    ok, bad = 0, {}
    reasons = collections.Counter()
    for p in map_flver_paths(pattern):
        d = O.dcx_read(open(p, 'rb').read())[1]
        try:
            Doc(d)
            ok += 1
        except Refused as ex:
            bad[M.rel(p)] = str(ex)
            reasons[str(ex).split(' at ')[0].split(' (')[0]] += 1
    print('no-op re-serialize gate: %d identical, %d refused' % (ok, len(bad)))
    for k, v in reasons.most_common():
        print('  %5d  %s' % (v, k))
    if out_json:
        import json
        json.dump(dict(identical=ok, refused=bad), open(out_json, 'w'), indent=1)
    return ok, bad


# ------------------------------------------------------------------ deep compare (verify)
def _mask(raw, fields):
    r = bytearray(raw)
    for o in fields:
        r[o:o + 4] = b'\0\0\0\0'
    return bytes(r)


def deep_compare(old, new, edits):
    """Compare two FLVER payloads by RESOLVED content of every pointer.
    edits: {mat index: dict(mtd=new path or None, textures=[(type, path)] set via set_texture)}
    -> list of problem strings (empty = OK)."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import obj_spec_swap as O, flver2
    P = []
    a = Doc(old)
    try:
        b = Doc(new)            # strict: the patched file must itself re-serialize identically
    except Refused as ex:
        return ['patched file not stable under re-serialize: %s' % ex]
    da, db = struct.unpack_from('<ii', old, 0x0C), struct.unpack_from('<ii', new, 0x0C)
    if da[1] != db[1]: P.append('data_len changed')
    if old[da[0]:] != new[db[0]:]: P.append('vertex/index data block differs')
    if db[0] % 0x20: P.append('data_off not 0x20 aligned')
    if _mask(a.header, [0x0C, 0x58]) != _mask(b.header, [0x0C, 0x58]): P.append('header differs outside data_off/ntex')
    for k in ('dummies', 'facesets', 'vbuffers', 'lay_members'):
        if getattr(a, k) != getattr(b, k): P.append(k + ' differ')
    if [_mask(r, [12]) for r in a.lay_raw] != [_mask(r, [12]) for r in b.lay_raw]: P.append('layout headers differ')
    if [_mask(r, [0x18, 0x1C, 0x24, 0x2C]) for r in a.mesh_raw] != [_mask(r, [0x18, 0x1C, 0x24, 0x2C]) for r in b.mesh_raw]:
        P.append('mesh headers differ')
    strip = lambda mp: [{k: v for k, v in x.items()} for x in mp]
    if strip(a.mesh_parts) != strip(b.mesh_parts): P.append('mesh bbox/bone/fs/vb lists differ')
    if [_mask(r, [12]) for r in a.bone_raw] != [_mask(r, [12]) for r in b.bone_raw]: P.append('bone records differ')
    if [x['name'] for x in a.bones] != [x['name'] for x in b.bones]: P.append('bone names differ')
    if len(a.mats) != len(b.mats): return P + ['material count differs']
    shift = 0
    for i, (ma, mb, ra, rb) in enumerate(zip(a.mats, b.mats, a.mat_raw, b.mat_raw)):
        e = edits.get(i, {})
        if _mask(ra, [0, 4, 8, 0xC, 0x14]) != _mask(rb, [0, 4, 8, 0xC, 0x14]): P.append('mat %d flags/unk differ' % i)
        if ma['name'] != mb['name']: P.append('mat %d name' % i)
        if (a.gx.get(ma['gx']) if ma['gx'] else None) != (b.gx.get(mb['gx']) if mb['gx'] else None): P.append('mat %d gx content' % i)
        if mb['mtd'] != (e.get('mtd') or ma['mtd']): P.append('mat %d mtd %r' % (i, mb['mtd']))
        want = [(t['type'], t['path'], t['tail']) for t in ma['textures']]
        for typ in e.get('remove', []):
            hit = [k for k, w in enumerate(want) if w[0] == typ and not w[1]]
            if len(hit) != 1: P.append('mat %d remove %s not a single empty entry' % (i, typ))
            else: del want[hit[0]]
        for typ, path in e.get('textures', []):
            hit = [k for k, w in enumerate(want) if w[0] == typ]
            if hit:
                w = want[hit[0]]
                tail = w[2] if w[2][8:10] != b'\0\0' or not path else w[2][:8] + b'\x01\x01' + w[2][10:]
                want[hit[0]] = (typ, path, tail)
            else:
                want.insert(len(want) if e.get('at') is None else e['at'], (typ, path, HEIGHT_TAIL))
        got = [(t['type'], t['path'], t['tail']) for t in mb['textures']]
        if got != want: P.append('mat %d textures %r != %r' % (i, got, want))
        ti_a, ti_b = struct.unpack_from('<i', ra, 0xC)[0], struct.unpack_from('<i', rb, 0xC)[0]
        if ti_b != ti_a + shift: P.append('mat %d tex_index %d expected %d' % (i, ti_b, ti_a + shift))
        shift += len(mb['textures']) - len(ma['textures'])
    # independent parsers
    try:
        fa, fb = O.flver_parse(old), O.flver_parse(new)
        for ma, mb in zip(fa['materials'], fb['materials']):
            if ma['i'] not in edits and (ma['mtd'], ma['textures'], ma['name']) != (mb['mtd'], mb['textures'], mb['name']):
                P.append('obj_spec_swap.flver_parse: unedited mat %d differs' % ma['i'])
        Fa, Fb = flver2.Flver(old), flver2.Flver(new)
        if [m for m in Fa.meshes] != [m for m in Fb.meshes]: P.append('flver2 meshes differ')
        if [{k: v for k, v in f.items() if k != 'hdr'} for f in Fa.facesets] != \
                [{k: v for k, v in f.items() if k != 'hdr'} for f in Fb.facesets]: P.append('flver2 facesets differ')
        if Fa.vbuffers != Fb.vbuffers or Fa.layouts != Fb.layouts: P.append('flver2 vbuffers/layouts differ')
        for mi in range(len(Fa.meshes)):
            if Fa.positions(mi) != Fb.positions(mi): P.append('flver2 positions mesh %d' % mi)
        for fi in range(len(Fa.facesets)):
            if Fa.triangles(fi) != Fb.triangles(fi): P.append('flver2 triangles fs %d' % fi)
        for i, m in enumerate(Fb.materials):
            if Fb.textures[m['tex_index']:m['tex_index'] + m['tex_count']] != [(t['type'], t['path']) for t in b.mats[i]['textures']]:
                P.append('flver2 mat %d texture run mismatch' % i)
    except Exception as ex:  # noqa
        P.append('independent parser failed: %r' % ex)
    return P


def height_path_like(bump_path, h_name):
    """g_Height path in the same style as the material's own g_Bumpmap path (dir kept, .tga)."""
    cut = max(bump_path.rfind(chr(92)), bump_path.rfind('/')) + 1
    return bump_path[:cut] + h_name + '.tga'


# ------------------------------------------------------------------ proofs
def proof(out_dir=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import obj_spec_swap as O, map_spec_swap as M, json
    res = {}
    root = os.path.join(O.ROOT, 'map')

    def load(rel):
        return O.dcx_read(open(os.path.join(O.ROOT, rel), 'rb').read())[1]

    def bump(m):
        return next(t['path'] for t in m['textures'] if t['type'] == 'g_Bumpmap')

    def h_of(m):
        p = bump(m).replace('/', chr(92)).split(chr(92))[-1].rsplit('.', 1)[0]
        return (p[:-2] if p.lower().endswith('_n') else p) + '_h'

    def case(rel, mats, label):
        old = load(rel)
        d = Doc(old)
        edits = {}
        for i in mats:
            m = d.mats[i]
            new_mtd = m['mtd'].replace('M[DB].mtd', 'M[DBH].mtd').replace('M[DB][L].mtd', 'M[DBH][L].mtd')
            d.set_mtd(i, new_mtd)
            hp = height_path_like(bump(m), h_of(m))
            how = d.set_texture(i, 'g_Height', hp)
            edits[i] = dict(mtd=new_mtd, textures=[('g_Height', hp)], how=how)
        new = d.emit()
        probs = deep_compare(old, new, edits)
        r = dict(file=rel, mats=mats, nmat=len(d.mats), old_len=len(old), new_len=len(new),
                 data_off=[struct.unpack_from('<i', old, 0xC)[0], struct.unpack_from('<i', new, 0xC)[0]],
                 edits={str(k): dict(mtd=O.basename(v['mtd']), how=v['how'], h=v['textures'][0][1]) for k, v in edits.items()},
                 problems=probs)
        # prove the deep compare catches damage: flip one byte in the data block and one in a bbox
        bad = bytearray(new); bad[struct.unpack_from('<i', new, 0xC)[0] + 7] ^= 1
        r['negative_data'] = bool(deep_compare(old, bytes(bad), edits))
        bad = bytearray(new); bo = struct.unpack_from('<i', new, HDR + len(d.dummies) + len(d.mats) * MAT_SZ + len(d.bone_raw) * BONE_SZ + 0x18)[0]
        bad[bo] ^= 1
        r['negative_bbox'] = bool(deep_compare(old, bytes(bad), edits))
        r['negative_wrong_edit'] = bool(deep_compare(old, new, {}))
        res[label] = r
        print('%-22s %s mats %s -> %s  len %d->%d  problems=%d  negatives caught: data=%s bbox=%s edit=%s' % (
            label, rel, mats, [v['how'] for v in edits.values()], len(old), len(new), len(probs),
            r['negative_data'], r['negative_bbox'], r['negative_wrong_edit']))
        for p in probs:
            print('    ', p)
        return d, new

    # pick Undead Burg files: M[DB] first / middle / last, plus two inserts in one file
    picks = {}
    for p in M.map_flvers():
        rel = M.rel(p)
        if not rel.startswith('map/m10_01_00_00/'):
            continue
        d = Doc(load(rel))
        idx = [i for i, m in enumerate(d.mats) if O.basename(m['mtd']) == 'M[DB].mtd'
               and not any(t['type'] == 'g_Height' for t in m['textures'])
               and any(t['type'] == 'g_Bumpmap' and t['path'] for t in m['textures'])]
        n = len(d.mats)
        for i in idx:
            if i == 0 and n > 2: picks.setdefault('first', (rel, [i]))
            if 0 < i < n - 1: picks.setdefault('middle', (rel, [i]))
            if i == n - 1 and n > 1: picks.setdefault('last', (rel, [i]))
        if len(idx) >= 2 and idx[0] < n - 1:
            picks.setdefault('two_inserts', (rel, idx[:2]))
    for label in ('first', 'middle', 'last', 'two_inserts'):
        rel, mats = picks[label]
        d, new = case(rel, mats, label)
        if label == 'middle':
            pilot_like = (rel, mats[0], new)
    # structure vs a real M[DBH] material with the same 5-entry run
    rel, mi, new = pilot_like
    b = Doc(new)
    pm = b.mats[mi]
    ref = None
    for p in M.map_flvers():
        r2 = M.rel(p)
        if not r2.startswith('map/m10_01_00_00/'):
            continue
        d2 = Doc(load(r2))
        for m in d2.mats:
            if O.basename(m['mtd']) == 'M[DBH].mtd' and [t['type'] for t in m['textures']] == [t['type'] for t in pm['textures']]:
                ref = (r2, m); break
        if ref:
            break
    r2, rm = ref
    cmpres = dict(
        patched=dict(file=rel, mat=mi, mtd=pm['mtd'], run=[(t['type'], t['path'], t['tail'].hex()) for t in pm['textures']]),
        reference=dict(file=r2, mat=rm['name'], mtd=rm['mtd'], run=[(t['type'], t['path'], t['tail'].hex()) for t in rm['textures']]))
    same_types = [t['type'] for t in pm['textures']] == [t['type'] for t in rm['textures']]
    gh = lambda m: [t['tail'] for t in m['textures'] if t['type'] == 'g_Height']
    same_tails = gh(pm) == gh(rm)  # the inserted entry; other entries are the file's own, untouched
    cmpres['other_tail_diffs'] = [t['type'] for t, u in zip(pm['textures'], rm['textures']) if t['tail'] != u['tail']]
    same_mtd_dir = pm['mtd'].rsplit(chr(92), 1)[0] == rm['mtd'].rsplit(chr(92), 1)[0]
    cmpres.update(same_types=same_types, same_tails=same_tails, same_mtd_dir=same_mtd_dir)
    res['vs_real_MDBH'] = cmpres
    print('vs real M[DBH] (%s %s): type order same=%s, g_Height tail same=%s, mtd dir same=%s, untouched entries whose tail differs from the reference: %s' % (r2, rm['name'], same_types, same_tails, same_mtd_dir, cmpres['other_tail_diffs']))
    for (x, y) in zip(cmpres['patched']['run'], cmpres['reference']['run']):
        print('   %-16s %-60s | %s' % (x[0], x[1][-48:], y[1][-48:]))
    ok = all(not v['problems'] and v['negative_data'] and v['negative_bbox'] and v['negative_wrong_edit']
             for k, v in res.items() if k != 'vs_real_MDBH') and same_types and same_tails and same_mtd_dir
    res['ok'] = ok
    print('FLVER PROOF', 'OK' if ok else 'FAILED')
    if out_dir:
        json.dump(res, open(os.path.join(out_dir, 'flver_proof.json'), 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    return ok


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'gate'
    here = os.path.dirname(os.path.abspath(__file__))
    pdir = os.path.join(here, 'work', 'mapheight', 'build', '_proofs')
    os.makedirs(pdir, exist_ok=True)
    if cmd == 'gate':
        gate(sys.argv[2] if len(sys.argv) > 2 else None, os.path.join(pdir, 'flver_gate.json'))
    elif cmd == 'proof':
        sys.exit(0 if proof(pdir) else 1)


