"""Minimal DS1 / DSR MSB (MSB1) reader: models and parts with transforms, draw/display groups and
the per-part render flags (cast/receive shadow etc.). Read only. Layout per SoulsFormats MSB1."""
import struct

PART_TYPES = {0: 'MapPiece', 1: 'Object', 2: 'Enemy', 4: 'Player', 5: 'Collision',
              8: 'Navmesh', 9: 'DummyObject', 10: 'DummyEnemy', 11: 'ConnectCollision'}
MODEL_TYPES = {0: 'MapPiece', 1: 'Object', 2: 'Enemy', 4: 'Player', 5: 'Collision', 6: 'Navmesh'}


def _sjis(b, o):
    return b[o:b.index(b'\0', o)].decode('shift_jis', 'replace')


def _sections(b):
    o, out = 0, {}
    while True:
        ver, no, cnt = struct.unpack_from('<3i', b, o)
        offs = struct.unpack_from('<%di' % cnt, b, o + 12)
        out[_sjis(b, no)] = list(offs[:-1])
        o = offs[-1]
        if o == 0:
            return out


class Msb1:
    def __init__(self, data):
        self.b = b = data
        sec = _sections(b)
        self.models = []
        for o in sec['MODEL_PARAM_ST']:
            no, typ, idx, sib, inst = struct.unpack_from('<5i', b, o)
            self.models.append(dict(name=_sjis(b, o + no), type=MODEL_TYPES.get(typ, typ),
                                    type_index=idx, sib=_sjis(b, o + sib), instances=inst))
        self.parts = []
        for o in sec['PARTS_PARAM_ST']:
            no, typ, idx, mi, sib = struct.unpack_from('<5i', b, o)
            pos = struct.unpack_from('<3f', b, o + 0x14)
            rot = struct.unpack_from('<3f', b, o + 0x20)
            scl = struct.unpack_from('<3f', b, o + 0x2C)
            draw = struct.unpack_from('<4I', b, o + 0x38)
            disp = struct.unpack_from('<4I', b, o + 0x48)
            eo, to = struct.unpack_from('<2i', b, o + 0x58)
            e = o + eo
            ent = struct.unpack_from('<i', b, e)[0]
            fb = b[e + 4:e + 4 + 20]
            p = dict(name=_sjis(b, o + no), type=PART_TYPES.get(typ, typ), type_index=idx,
                     model=self.models[mi]['name'] if 0 <= mi < len(self.models) else None,
                     pos=pos, rot=rot, scale=scl, draw=draw, disp=disp, entity=ent,
                     light=fb[0], fog=fb[1], scatter=fb[2], lensflare=fb[3], shadow=fb[4],
                     dof=fb[5], tonemap=fb[6], tonecorrect=fb[7], lantern=fb[8], lod=fb[9],
                     cast_shadow=fb[11], recv_shadow=fb[12], shadow_only=fb[13],
                     draw_by_reflect=fb[14], draw_only_reflect=fb[15], depth_bias_float=fb[16],
                     no_pointlight=fb[17], _o=o, _flags=e + 4)
            self.parts.append(p)
