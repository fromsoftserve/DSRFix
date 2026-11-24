"""equipModelId -> armor names (EquipParamProtector +0xA0, Armor_name_ FMGs 12/117)."""
import sys, os, struct, json
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch'))
import souls_io as S
GAME = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))

def fmg(b):
    n_groups, n_str, str_off = struct.unpack_from('<iii', b, 0x0C)[0], struct.unpack_from('<i', b, 0x10)[0], struct.unpack_from('<i', b, 0x14)[0]
    out = {}
    for g in range(n_groups):
        oi, first, last = struct.unpack_from('<iii', b, 0x1C + g * 12)
        for k, i in enumerate(range(first, last + 1)):
            so = struct.unpack_from('<i', b, str_off + 4 * (oi + k))[0]
            if so:
                e = so
                while b[e:e + 2] != b'\0\0': e += 2
                out[i] = b[so:e].decode('utf-16le')
    return out

def names():
    ms = S.bnd3_read(S.maybe_dcx(open(os.path.join(GAME, 'msg/ENGLISH/item.msgbnd.dcx'), 'rb').read()))
    nm = {}
    for e in ms:
        if e['id'] in (12, 117): nm.update(fmg(e['data']))
    gp = S.bnd3_read(S.maybe_dcx(open(os.path.join(GAME, 'param/GameParam/GameParam.parambnd.dcx'), 'rb').read()))
    p = next(e['data'] for e in gp if e['name'].endswith('EquipParamProtector.param'))
    rows = struct.unpack_from('<H', p, 0xA)[0]
    out = {}
    for r in range(rows):
        rid, doff, _ = struct.unpack_from('<III', p, 0x30 + 12 * r)
        mid = struct.unpack_from('<H', p, doff + 0xA0)[0]
        if rid in nm and nm[rid] and mid:
            out.setdefault(mid, set()).add(nm[rid])
    return {k: sorted(v) for k, v in out.items()}

if __name__ == '__main__':
    n = names()
    for k in (9550, 9300, 9540, 9440, 8200, 9320, 3320, 9590): print(k, n.get(k))
    json.dump(n, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'work', 'names.json'), 'w'), indent=0)
