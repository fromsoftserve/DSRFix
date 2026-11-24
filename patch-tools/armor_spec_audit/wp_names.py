"""Weapons lane: equipModelId -> weapon/shield names (EquipParamWeapon +0xB8, Weapon_name_ FMGs 11/115).
Upgrade/infusion variants share the model; names are de-duplicated. -> work/wp/names.json"""
import sys, os, struct, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from names import fmg, S, GAME

def names(off=0xB8):
    ms = S.bnd3_read(S.maybe_dcx(open(os.path.join(GAME, 'msg/ENGLISH/item.msgbnd.dcx'), 'rb').read()))
    nm = {}
    for e in ms:
        if e['id'] in (11, 115): nm.update(fmg(e['data']))
    gp = S.bnd3_read(S.maybe_dcx(open(os.path.join(GAME, 'param/GameParam/GameParam.parambnd.dcx'), 'rb').read()))
    p = next(e['data'] for e in gp if e['name'].endswith('EquipParamWeapon.param'))
    rows = struct.unpack_from('<H', p, 0xA)[0]
    out = {}
    for r in range(rows):
        rid, doff, _ = struct.unpack_from('<III', p, 0x30 + 12 * r)
        mid = struct.unpack_from('<H', p, doff + off)[0]
        base = rid - rid % 1000 if rid >= 1000 else rid
        n = nm.get(rid) or nm.get(base)
        if n and mid:
            out.setdefault(mid, set()).add(n.split('+')[0].strip())
    return {k: sorted(v) for k, v in out.items()}

if __name__ == '__main__':
    n = names()
    for k in (100, 202, 210, 700, 908, 1509, 452): print(k, n.get(k))
    json.dump(n, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'work', 'wp', 'names.json'), 'w'), indent=0)
    print(len(n))
