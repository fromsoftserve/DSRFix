"""BND3 writer that can ADD entries (souls_io.bnd3_rebuild only replaces).
Layout reproduced from DSR chrbnd/anibnd/partsbnd: 0x20 header | entry table | names (shift-jis, NUL) |
pad 0x10 | data blobs, each 0x10 aligned. Verified byte-exact on no-op (see selftest)."""
import struct, sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch'))
from souls_io import _bnd3_layout, bnd3_read


def bnd3_write(template, entries):
    """template = original BND3 bytes (header/format/flags reused).
    entries = list of dict(id, name, data, flags=None). Returns new BND3 bytes."""
    has_id, has_name, has_unc, esz = _bnd3_layout(template)
    orig = bnd3_read(template)
    flags0 = template[0x20]
    n = len(entries)
    out = bytearray(template[:0x20])
    struct.pack_into('<i', out, 0x10, n)
    table_at = len(out)
    out += b'\0' * (n * esz)
    name_offs = []
    for e in entries:
        name_offs.append(len(out))
        out += e['name'].encode('shift_jis') + b'\0'
    struct.pack_into('<I', out, 0x14, len(out))
    data_offs = []
    for e in entries:
        while len(out) % 16:
            out += b'\0'
        data_offs.append(len(out))
        out += e['data']
    for i, e in enumerate(entries):
        o = table_at + i * esz
        f = e.get('flags', flags0)
        struct.pack_into('<B3xII', out, o, f, len(e['data']), data_offs[i])
        p = o + 12
        if has_id:
            struct.pack_into('<i', out, p, e['id']); p += 4
        if has_name:
            struct.pack_into('<I', out, p, name_offs[i]); p += 4
        if has_unc:
            struct.pack_into('<I', out, p, len(e['data'])); p += 4
    return bytes(out)


def selftest(path):
    from souls_io import maybe_dcx
    d = maybe_dcx(open(path, 'rb').read())
    ents = [dict(id=e['id'], name=e['name'], data=e['data']) for e in bnd3_read(d)]
    out = bnd3_write(d, ents)
    return out == d


if __name__ == '__main__':
    for p in sys.argv[1:]:
        print(p, 'byte-exact' if selftest(p) else 'DIFFERS')
