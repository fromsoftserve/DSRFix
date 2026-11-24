"""Read-only access to DSR map texture archives (map/mXX/mXX_NNNN.tpfbhd/.tpfbdt).

Each BHF3 entry is one `<name>.tpf.dcx` holding (normally) one DDS. Reads seek into the
.tpfbdt instead of loading the whole file. Nothing here writes to the game folder."""
import glob, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
MRP = os.path.dirname(HERE)
sys.path.insert(0, MRP)
import souls_io as so  # noqa: E402

GAME = os.path.normpath(os.path.join(MRP, '..', '..'))
MAP = os.path.join(GAME, 'map')


def bhf3_entries(h):
    assert h[:4] == b'BHF3', h[:4]
    n = struct.unpack_from('<i', h, 0x10)[0]
    out = []
    for i in range(n):
        o = 0x20 + i * 0x18
        fl, sz, off, idn, no, usz = struct.unpack_from('<IIIiII', h, o)
        out.append(dict(i=i, size=sz, off=off, name=h[no:h.index(b'\0', no)].decode('shift_jis')))
    return out


def tex_base(entry_name):
    nm = entry_name.replace('\\', '/').split('/')[-1]
    return nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]


def map_archives():
    """All block texture archives (mXX_NNNN.tpfbhd), excluding GI env maps."""
    return sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]', 'm[0-9][0-9]_[0-9][0-9][0-9][0-9].tpfbhd')))


def rel(p):
    return os.path.relpath(p, GAME).replace('\\', '/')


def index():
    """-> dict lower(base) -> list of (archive bhd path, entry index, size, off)."""
    idx = {}
    for hp in map_archives():
        h = open(hp, 'rb').read()
        for e in bhf3_entries(h):
            idx.setdefault(tex_base(e['name']).lower(), []).append((hp, e['i'], e['size'], e['off']))
    return idx


def read_entry(hp, off, size):
    with open(hp[:-3] + 'bdt', 'rb') as f:
        f.seek(off)
        return f.read(size)


def read_tpf(hp, off, size):
    """-> (tpf raw bytes (uncompressed), list of textures from souls_io.tpf_read)."""
    raw = so.maybe_dcx(read_entry(hp, off, size))
    return raw, so.tpf_read(raw)


def read_tpf_head(hp, off, size, f=None, want=8192):
    """Header-only read: decompress just the first `want` bytes of the TPF (TPF table + first DDS header).
    -> (partial tpf bytes, [(name, format byte, mips, flags, dds header bytes)])"""
    import zlib
    own = f is None
    f = f or open(hp[:-3] + 'bdt', 'rb')
    f.seek(off)
    raw = f.read(min(size, 65536))
    if own:
        f.close()
    if raw[:4] == b'DCX\0':
        zs = raw.index(b'DCA\0') + 8
        d = zlib.decompressobj()
        tpf = d.decompress(raw[zs:], want)
    else:
        tpf = raw
    n = struct.unpack_from('<i', tpf, 8)[0]
    out = []
    for k in range(n):
        o = 0x10 + k * 0x14
        if o + 0x14 > len(tpf):
            break
        doff, dsz, fmt, cube, mips, fl, no = struct.unpack_from('<IIBBBBI', tpf, o)
        name = tpf[no:tpf.index(b'\0', no)].decode('shift_jis', 'replace') if tpf[0xE] != 1 else '?'
        hdr = tpf[doff:doff + 148] if doff + 148 <= len(tpf) else None
        out.append((name, fmt, mips, fl, hdr))
    return tpf, out


def tpf_tex_flags(tpf, k):
    """TPF entry k: (format byte, cubemap, mips, flags) as stored in the TPF entry table."""
    _, _, fmt, cube, mips, fl, _ = struct.unpack_from('<IIBBBBI', tpf, 0x10 + k * 0x14)
    return fmt, cube, mips, fl


def dds_info(dds):
    """-> dict w, h, mips, fourcc (or 'DX10:<dxgi>' / 'RGB<bits>'), header size."""
    assert dds[:4] == b'DDS ', dds[:4]
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    pf_flags = struct.unpack_from('<I', dds, 80)[0]
    fcc = dds[84:88]
    hdr = 128
    if pf_flags & 4:
        f = fcc.decode('latin1')
        if fcc == b'DX10':
            dxgi = struct.unpack_from('<I', dds, 128)[0]
            f = 'DX10:%d' % dxgi
            hdr = 148
    else:
        f = 'RGB%d' % struct.unpack_from('<I', dds, 88)[0]
    return dict(w=w, h=h, mips=mips, fourcc=f, hdr=hdr)


def fmt_name(info):
    f = info['fourcc']
    return {'ATI2': 'BC5', 'BC5U': 'BC5', 'DX10:83': 'BC5', 'DX10:84': 'BC5', 'DXT1': 'BC1', 'DX10:71': 'BC1',
            'DX10:72': 'BC1', 'DXT5': 'BC3', 'DX10:77': 'BC3', 'DX10:98': 'BC7', 'DX10:99': 'BC7',
            'ATI1': 'BC4', 'BC4U': 'BC4', 'DX10:80': 'BC4'}.get(f, f)
