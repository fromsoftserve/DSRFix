"""DS1 PARAM reader/writer driven by Paramdex XML defs (DS1 for PTDE, DS1R for DSR)."""
import struct, re, os, xml.etree.ElementTree as ET
PDX = r'D:\download\DSMapStudio-1.11.1.hotfix3\Assets\Paramdex'
TY = {'s8':'b','u8':'B','s16':'h','u16':'H','s32':'i','u32':'I','f32':'f','dummy8':'B'}
_cache = {}
def load_def(game, bank):
    key = (game, bank)
    if key in _cache: return _cache[key]
    sub = 'DS1R' if game == 'dsr' else 'DS1'
    root = ET.parse(os.path.join(PDX, sub, 'Defs', bank + '.xml')).getroot()
    fields = []  # (name, type, offset, count, bit, bitwidth)
    off = 0; bitpos = None; bitty = None
    for f in root.iter('Field'):
        d = f.get('Def')
        m = re.match(r'(\w+)\s+(\w+)(?:\[(\d+)\])?(?:\s*:\s*(\d+))?', d)
        ty, name, cnt, bw = m.group(1), m.group(2), int(m.group(3) or 1), m.group(4)
        sz = struct.calcsize(TY[ty])
        if bw is not None:
            bw = int(bw)
            if bitpos is None or bitty != ty or bitpos + bw > sz*8:
                if bitpos is not None: off += struct.calcsize(TY[bitty])
                bitpos, bitty = 0, ty
            fields.append((name, ty, off, 1, bitpos, bw)); bitpos += bw
            continue
        if bitpos is not None:
            off += struct.calcsize(TY[bitty]); bitpos = None
        if ty == 'dummy8':
            off += cnt; continue
        fields.append((name, ty, off, cnt, None, None)); off += sz*cnt
    if bitpos is not None: off += struct.calcsize(TY[bitty])
    _cache[key] = (fields, off)
    return fields, off

def bank_of(fname):
    return re.sub(r'^[^_]+(?:_\d+)?_', '', fname).replace('.param', '')

def read_param(path, game):
    d = open(path, 'rb').read()
    bank = bank_of(os.path.basename(path))
    fields, rsz = load_def(game, bank)
    n = struct.unpack_from('<H', d, 0xA)[0]
    rows = []
    offs = [struct.unpack_from('<III', d, 0x30 + 12*i) for i in range(n)]
    actual = offs[1][1] - offs[0][1] if n > 1 else rsz
    if actual != rsz:
        # older/transitional layout inside DSR (a99/default): keep only fields that fit the row
        fields = [f for f in fields if f[2] + struct.calcsize(TY[f[1]])*f[3] <= actual]
        rsz = actual
    for i, (rid, do, no) in enumerate(offs):
        nxt = offs[i+1][1] if i+1 < n else None
        name = ''
        if no and no < len(d):
            name = d[no:d.index(b'\0', no)].decode('shift_jis', 'replace')
        vals = {}
        for (fn, ty, o, cnt, bit, bw) in fields:
            if bit is not None:
                v = struct.unpack_from('<'+TY[ty], d, do+o)[0]
                vals[fn] = (v >> bit) & ((1 << bw) - 1)
            elif cnt == 1:
                vals[fn] = struct.unpack_from('<'+TY[ty], d, do+o)[0]
            else:
                vals[fn] = list(struct.unpack_from('<%d%s' % (cnt, TY[ty]), d, do+o))
        rows.append(dict(id=rid, name=name, vals=vals, _off=do))
    return bank, rows, rsz

def write_fields(data, row_off, bank, game, newvals):
    """Patch field values in a raw PARAM byte array (bytearray) for one row."""
    fields, _ = load_def(game, bank)
    for (fn, ty, o, cnt, bit, bw) in fields:
        if fn not in newvals: continue
        v = newvals[fn]
        if bit is not None:
            cur = struct.unpack_from('<'+TY[ty], data, row_off+o)[0]
            mask = ((1 << bw) - 1) << bit
            cur = (cur & ~mask) | ((int(v) << bit) & mask)
            struct.pack_into('<'+TY[ty], data, row_off+o, cur)
        else:
            if ty != 'f32': v = int(round(v))
            struct.pack_into('<'+TY[ty], data, row_off+o, v)
