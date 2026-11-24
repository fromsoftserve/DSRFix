"""Minimal readers/writers for the DS1 / DSR containers this mod touches:
DCX (DFLT), BND3, TPF (PC), FLVER2 material tables, and PTDE's dvdbnd BHD5/BDT."""
import struct, zlib

SEP = chr(92)  # backslash


# ------------------------------------------------------------------ DCX
def dcx_read(raw):
    """-> (header bytes, payload). Only DFLT (zlib) DCX, as used by DSR."""
    assert raw[:4] == b'DCX\0' and raw[0x28:0x2C] == b'DFLT', raw[:4]
    zs = raw.index(b'DCA\0') + 8
    data = zlib.decompress(raw[zs:])
    assert len(data) == struct.unpack('>I', raw[0x1C:0x20])[0]
    return raw[:zs], data


def dcx_write(header, data):
    z = zlib.compress(data, 9)
    h = bytearray(header)
    h[0x1C:0x20] = struct.pack('>I', len(data))
    h[0x20:0x24] = struct.pack('>I', len(z))
    return bytes(h) + z


def maybe_dcx(raw):
    return dcx_read(raw)[1] if raw[:4] == b'DCX\0' else raw


# ------------------------------------------------------------------ BND3
def _bnd3_layout(d):
    assert d[:4] == b'BND3', d[:4]
    fmt = int('{:08b}'.format(d[0xC])[::-1], 2)  # BND3 stores the format bits reversed
    assert not fmt & 1 and not fmt & 0x10, 'big-endian / long-offset BND3 not supported'
    has_id, has_name, has_unc = fmt & 2, fmt & 0xC, fmt & 0x20
    esz = 12 + (4 if has_id else 0) + (4 if has_name else 0) + (4 if has_unc else 0)
    return has_id, has_name, has_unc, esz


def bnd3_read(d):
    """-> list of dicts: id, name, data, and the entry-table position."""
    has_id, has_name, has_unc, esz = _bnd3_layout(d)
    out = []
    for i in range(struct.unpack_from('<i', d, 0x10)[0]):
        o = 0x20 + i * esz
        _, size, off = struct.unpack_from('<III', d, o)
        p = o + 12
        fid = None
        if has_id:
            fid = struct.unpack_from('<i', d, p)[0]; p += 4
        name = None
        if has_name:
            no = struct.unpack_from('<I', d, p)[0]; p += 4
            name = d[no:d.index(b'\0', no)].decode('shift_jis')
        out.append(dict(id=fid, name=name, data=d[off:off + size], _o=o, _off=off))
    return out


def bnd3_rebuild(d, replace):
    """Rewrite entry data. `replace` maps entry index -> new bytes. Header, entry table and
    name block are kept; data is re-laid out after them with the original 16-byte alignment."""
    has_id, has_name, has_unc, esz = _bnd3_layout(d)
    ents = bnd3_read(d)
    first = min(e['_off'] for e in ents)
    out = bytearray(d[:first])
    for i, e in enumerate(ents):
        while len(out) % 16:
            out += b'\0'
        blob = replace.get(i, e['data'])
        struct.pack_into('<II', out, e['_o'] + 4, len(blob), len(out))
        if has_unc:
            struct.pack_into('<I', out, e['_o'] + esz - 4, len(blob))
        out += blob
    return bytes(out)


# ------------------------------------------------------------------ TPF (PC)
def tpf_read(b):
    """-> list of dicts: name, format, dds bytes (in file order)."""
    assert b[:4] == b'TPF\0'
    n = struct.unpack_from('<i', b, 8)[0]
    enc = b[0xE]
    out = []
    for k in range(n):
        off, sz, fmt, cube, mips, fl, no = struct.unpack_from('<IIBBBBI', b, 0x10 + k * 0x14)
        if enc == 1:
            e = no
            while b[e:e + 2] != b'\0\0': e += 2
            name = b[no:e].decode('utf-16le')
        else:
            name = b[no:b.index(b'\0', no)].decode('shift_jis')
        out.append(dict(name=name, format=fmt, dds=b[off:off + sz], _k=k, _off=off))
    return out


def tpf_rebuild(b, replace):
    """`replace` maps texture name -> (format byte, new dds bytes). Texture data is re-laid out
    contiguously after the header/entries/names, as in the vanilla files (no padding)."""
    ents = tpf_read(b)
    if not ents:
        return b
    first = min(e['_off'] for e in ents)
    out = bytearray(b[:first])
    for e in ents:
        fmt, dds = replace.get(e['name'], (e['format'], e['dds']))
        o = 0x10 + e['_k'] * 0x14
        struct.pack_into('<II', out, o, len(out), len(dds))
        out[o + 8] = fmt
        out += dds
    struct.pack_into('<I', out, 4, len(out) - first)  # total texture data size
    return bytes(out)


# ------------------------------------------------------------------ FLVER2 materials
def _u16(fl, o):
    e = o
    while fl[e:e + 2] != b'\0\0': e += 2
    return fl[o:e].decode('utf-16le')


def flver_materials(fl):
    """-> [(material name, mtd basename, [(slot type, texture basename w/o extension)])]."""
    assert fl[:6] == b'FLVER\0' and fl[6:8] == b'L\0'
    nd, nm = struct.unpack_from('<ii', fl, 0x14)
    mo = 0x80 + nd * 0x40
    mats, tot = [], 0
    for i in range(nm):
        no, mt, tc, ti = struct.unpack_from('<4i', fl, mo + i * 0x20)
        mats.append((_u16(fl, no), _u16(fl, mt).replace(SEP, '/').split('/')[-1], tc, ti))
        tot = max(tot, ti + tc)
    for p in range(mo + nm * 0x20, len(fl) - tot * 0x20 + 1, 4):
        try:
            ents = []
            for i in range(tot):
                po, to = struct.unpack_from('<ii', fl, p + i * 0x20)
                if not (0 < po < len(fl) and 0 < to < len(fl)):
                    raise ValueError
                path, typ = _u16(fl, po), _u16(fl, to)
                if (path and not path.lower().endswith(('.tga', '.dds', '.psd', '.tif', '.bmp'))) \
                        or not typ.startswith('g_'):
                    raise ValueError
                ents.append((typ, path.replace(SEP, '/').split('/')[-1].rsplit('.', 1)[0] if path else ''))
            break
        except (ValueError, UnicodeDecodeError, struct.error):
            continue
    else:
        raise LookupError('texture headers not found')
    return [(n, m, ents[ti:ti + tc]) for n, m, tc, ti in mats]


# ------------------------------------------------------------------ PTDE dvdbnd
def from_path_hash(path):
    h = 0
    for c in path.lower().replace(SEP, '/'):
        h = (h * 37 + ord(c)) & 0xFFFFFFFF
    return h


class PtdeArchive:
    def __init__(self, data_dir):
        self.dir = data_dir
        self.idx = {}
        for n in range(4):
            b = open('%s/dvdbnd%d.bhd5' % (data_dir, n), 'rb').read()
            nb, bo = struct.unpack_from('<ii', b, 0x10)
            for i in range(nb):
                cnt, eo = struct.unpack_from('<ii', b, bo + 8 * i)
                for j in range(cnt):
                    h, sz, off = struct.unpack_from('<IIQ', b, eo + 16 * j)
                    self.idx[h] = (n, off, sz)

    def read(self, path):
        for p in (path, path + '.dcx'):
            e = self.idx.get(from_path_hash(p))
            if e:
                n, off, sz = e
                with open('%s/dvdbnd%d.bdt' % (self.dir, n), 'rb') as f:
                    f.seek(off)
                    return f.read(sz)
        return None


def dcx_any(raw):
    """PTDE uses DCX variants other than DFLT; zlib stream is found by its header."""
    if raw[:4] != b'DCX\0':
        return raw
    for sig in (b'\x78\xda', b'\x78\x9c', b'\x78\x01'):
        i = raw.find(sig, 0x20)
        if i >= 0:
            return zlib.decompressobj().decompress(raw[i:])
    raise ValueError('no zlib stream in DCX')
