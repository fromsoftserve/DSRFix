"""Build the Depths (m10_00_00_00) sun-leak fix into build/m10_00_leakfix/ (never touches the game root).

Finding (shadow_leak_audit.py): the Depths map pieces have no roof. The only lid is the black sky box m9000B0
(A10_Sky[Dn]_LS, inward-facing, top at y = -51), and it is not a shadow caster (MSB IsShadowSrc = 0; RC4 left
it off), single-sided (CullBackfaces = 1, its faces point away from the sun) and drawn only from a few
collisions. So the sun reaches about 6 % of the sun-facing floor area in every cascade, whatever the culling.

Fix, all in-place byte patches (no offsets move):
  map/m10_00_00_00/m9000B0A10.flver.dcx  every face set CullBackfaces 1 -> 0 (LOD0/1/2)
  map/MapStudio/m10_00_00_00.msb         part m9000B0: IsShadowSrc 0 -> 1; DrawGroups |= union of all
                                         m10_00 collision display groups (drawn wherever you stand here)

    py -3 m10_leakfix_build.py [--game <root>] [--no-msb-draw]   -> build/m10_00_leakfix/{union_draw,vanilla_draw}
"""
import argparse, hashlib, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import souls_io, flver2, msb1  # noqa: E402

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
OUT = os.path.join(HERE, 'build', 'm10_00_leakfix')
FLVER_REL = os.path.join('map', 'm10_00_00_00', 'm9000B0A10.flver.dcx')
MSB_REL = os.path.join('map', 'MapStudio', 'm10_00_00_00.msb')
PART = 'm9000B0'


def md5(b):
    return hashlib.md5(b).hexdigest()


def diff_offsets(a, b):
    assert len(a) == len(b)
    return [i for i in range(len(a)) if a[i] != b[i]]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--game', default=GAME)
    ap.add_argument('--no-msb-draw', action='store_true', help='keep the sky box draw groups vanilla')
    ap.add_argument('--out', default=None, help='output folder (default build/m10_00_leakfix/<variant>)')
    a = ap.parse_args()
    out = a.out or os.path.join(OUT, 'vanilla_draw' if a.no_msb_draw else 'union_draw')
    man = {}

    # ---------------- FLVER
    raw = open(os.path.join(a.game, FLVER_REL), 'rb').read()
    hdr, fl = souls_io.dcx_read(raw)
    assert souls_io.dcx_write(hdr, fl) == raw, 'DCX writer does not round-trip this file byte-identically'
    f = flver2.Flver(fl)
    ids = [fs['i'] for fs in f.facesets if fs['cull']]
    new_fl = flver2.patch_cull(fl, ids, 0)
    d = diff_offsets(fl, new_fl)
    assert d == sorted(f.facesets[i]['hdr'] + 5 for i in ids), d
    g = flver2.Flver(new_fl)
    assert all(fs['cull'] == 0 for fs in g.facesets)
    assert [g.triangles(i) for i in range(len(g.facesets))] == [f.triangles(i) for i in range(len(f.facesets))]
    new_raw = souls_io.dcx_write(hdr, new_fl)
    h2, back = souls_io.dcx_read(new_raw)
    assert back == new_fl and h2[:0x1C] == hdr[:0x1C] and h2[0x24:] == hdr[0x24:]  # same DCX type/level
    man[FLVER_REL] = dict(src_md5=md5(raw), out_md5=md5(new_raw), facesets_uncull=ids,
                          dcx=hdr[0x28:0x2C].decode() + ' level %d' % hdr[0x30])

    # ---------------- MSB
    mraw = open(os.path.join(a.game, MSB_REL), 'rb').read()
    m = msb1.Msb1(mraw)
    p = [x for x in m.parts if x['name'] == PART and x['type'] == 'MapPiece']
    assert len(p) == 1, p
    p = p[0]
    b = bytearray(mraw)
    exp = []
    if not p['cast_shadow']:
        b[p['_flags'] + 11] = 1; exp.append(p['_flags'] + 11)
    U = [0] * 4
    for c in m.parts:
        if c['type'] == 'Collision':
            U = [x | y for x, y in zip(U, c['disp'])]
    draw = list(p['draw'])
    if not a.no_msb_draw:
        draw = [x | y for x, y in zip(draw, U)]
        struct.pack_into('<4I', b, p['_o'] + 0x38, *draw)
    m2 = msb1.Msb1(bytes(b))
    q = [x for x in m2.parts if x['name'] == PART][0]
    assert q['cast_shadow'] == 1 and list(q['draw']) == draw
    # every other part identical
    for x, y in zip(m.parts, m2.parts):
        if x['name'] != PART:
            assert {k: v for k, v in x.items()} == {k: v for k, v in y.items()}, x['name']
    d = diff_offsets(mraw, bytes(b))
    allowed = set(exp) | set(range(p['_o'] + 0x38, p['_o'] + 0x48))
    assert set(d) <= allowed, d
    man[MSB_REL] = dict(src_md5=md5(mraw), out_md5=md5(bytes(b)), part=PART,
                        cast_shadow='%d -> 1' % p['cast_shadow'],
                        draw_groups='%s -> %s' % ([hex(x) for x in p['draw']], [hex(x) for x in draw]),
                        changed_bytes=len(d))

    for rel, data in ((FLVER_REL, new_raw), (MSB_REL, bytes(b))):
        dst = os.path.join(out, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, 'wb').write(data)
    json.dump(man, open(os.path.join(out, 'manifest.json'), 'w'), indent=1)
    print(json.dumps(man, indent=1))


if __name__ == '__main__':
    main()
