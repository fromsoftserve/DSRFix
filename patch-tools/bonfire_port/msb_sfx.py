"""List MSB1 SFX / Light / ObjAct events (with the part they attach to) for every DSR map, and the
bonfire (o0200/o0201) parts.  usage: py -3 msb_sfx.py [map dir]"""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S
import msb1 as M
sys.stdout.reconfigure(encoding="utf-8")

MAPDIR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'map', 'MapStudio')
for fn in sorted(os.listdir(MAPDIR)):
    if not fn.endswith(('.msb', '.msb.dcx')):
        continue
    b = S.maybe_dcx(open(os.path.join(MAPDIR, fn), 'rb').read())
    m = M.Msb1(b)
    sec = M._sections(b)
    bon = [p for p in m.parts if p['model'] in ('o0200', 'o0201')]
    for p in bon:
        print('%s part %s model %s entity %d pos %s' % (fn, p['name'], p['model'], p['entity'],
                                                       tuple(round(v, 2) for v in p['pos'])))
    for o in sec['EVENT_PARAM_ST']:
        no, eid, typ, idx, bo, to, _ = struct.unpack_from('<7i', b, o)
        pi, ri, ent = struct.unpack_from('<3i', b, o + bo)
        part = m.parts[pi]['name'] if 0 <= pi < len(m.parts) else None
        model = m.parts[pi]['model'] if 0 <= pi < len(m.parts) else None
        name = M._sjis(b, o + no)
        if typ in (0, 2, 7):
            val = struct.unpack_from('<i', b, o + to)[0]
            kind = {0: 'Light', 2: 'SFX', 7: 'ObjAct'}[typ]
            if typ == 2 or (model in ('o0200', 'o0201')):
                print('%s  %-6s %-24s part=%s(%s) entity=%d  val=%d' % (fn, kind, name, part, model, ent, val))
