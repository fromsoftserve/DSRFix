"""Player light boost (post-pass, 2026-11-23): the player's lit colour x Boost and desaturated, only on draws the DLL
flags as the player's.

The player, enemies and objects share one LightBank row (the collision they stand on; light_match/ makes that row
equal the map's), so the player-only part runs per draw. The DLL (playerlit.cpp) binds PS b3 around each draw it
classifies as the player (skinned VS whose bone matrices sit at the player's position) with
    cb3[0] = (on 1, Boost, Saturation, 0)
and leaves b3 unbound otherwise. An unbound constant buffer reads 0, so on = 0 and the program's output is unchanged.

In every Phn_ / Gst_ program (all lit FLVER materials, characters included) the colour output o0 is redirected into
a new temp T; right before the single `ret`:
    L   = dot(T.rgb, (0.2126, 0.7152, 0.0722))
    P   = (L + Saturation * (T.rgb - L)) * Boost
    T.rgb += on * (P - T.rgb)
    o0  = T              (only the components the program wrote)
The whole lit colour is diffuse + specular (+ the fog lerp, which is ~0 at the player's distance), so both are
boosted alike. Other outputs (o1.. G-buffer / SSSR / motion) are untouched.

  py -3 playerlit_patch.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

CB_SLOT = 3
OP_DCL_CB, OP_DCL_TEMPS, OP_RET = 0x59, 0x68, 0x3E
OP_ADD, OP_MAD, OP_MOV, OP_DP3 = 0x00, 0x32, 0x36, 0x10
TYPE_OUTPUT, TYPE_TEMP = 2, 0
PREFIXES = ('FRPG_Phn_', 'FRPG_Gst_')
NOT_COLOUR = ('Vel', 'Dep')  # velocity / depth programs: their o0 is not a colour


class Skip(Exception):
    pass


def _src(reg, swz, neg=False):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    if neg:
        return [0x80000000 | 0x00100002 | (1 << 2) | (sw << 4), 1 | (1 << 6), reg]
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def _out_dst(reg, mask):
    return [0x00102002 | (mask << 4), reg]  # 4-comp mask mode, type OUTPUT (2), 1D immediate index


def _ins(op, *operands):
    body = [t for o in operands for t in o]
    return (op, [op | ((1 + len(body)) << 24)] + body)


def patch(blob):
    ch = dxbc.chunks(blob)
    names = [c[0] for c in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    for op, toks in I:
        if op == OP_DCL_CB and toks[2] == CB_SLOT:
            raise Skip('cb%d already declared' % CB_SLOT)
    ti = [n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS]
    if len(ti) != 1:
        raise Skip('dcl_temps count %d' % len(ti))
    T = I[ti[0]][1][1]
    U = T + 1
    rets = [n for n, (op, _) in enumerate(I) if op == OP_RET]
    if len(rets) != 1 or rets[0] != len(I) - 1:
        raise Skip('ret layout %s of %d' % (rets, len(I)))
    mask, sat_all = 0, True
    for n, (op, toks) in enumerate(I):
        if op in dxbc.DECL_OPS or len(toks) < 3:
            continue
        t0 = toks[1]
        # first operand = the destination of every ALU / sample instruction that can write o0
        if (t0 >> 12) & 0xFF == TYPE_OUTPUT and (t0 >> 20) & 3 == 1 and not (t0 & 0x80000000) and toks[2] == 0 \
                and (t0 >> 2) & 3 == 0:
            m = (t0 >> 4) & 0xF
            mask |= m
            if m & 7 and not toks[0] & dxbc.SATURATE:
                sat_all = False
            toks = list(toks)
            toks[1] = (t0 & ~(0xFF << 12) & ~(3 << 20)) | (TYPE_TEMP << 12) | (1 << 20)
            toks[2] = T
            I[n] = (op, toks)
    if not mask & 7:
        raise Skip('no o0.rgb write')
    tail = [
        _ins(OP_DP3, dxbc.temp_dst_mask(U, 'x'), _src(T, 'xyzx'), dxbc.imm4(0.2126, 0.7152, 0.0722, 0.0)),
        _ins(OP_ADD, dxbc.temp_dst_mask(U, 'yzw'), _src(T, 'xxyz'), _src(U, 'xxxx', neg=True)),
        _ins(OP_MAD, dxbc.temp_dst_mask(U, 'yzw'), _src(U, 'yyzw'), dxbc.cb_src(CB_SLOT, 0, 'zzzz'), _src(U, 'xxxx')),
        _ins(OP_MAD, dxbc.temp_dst_mask(U, 'yzw'), _src(U, 'yyzw'), dxbc.cb_src(CB_SLOT, 0, 'yyyy'),
             _src(T, 'xxyz', neg=True)),
        _ins(OP_MAD, dxbc.temp_dst_mask(T, 'xyz'), _src(U, 'yzwy'), dxbc.cb_src(CB_SLOT, 0, 'xxxx'), _src(T, 'xyzx')),
        _ins(OP_MOV, _out_dst(0, mask), _src(T, 'xyzw')),
    ]
    if sat_all:  # the program clamps its colour: keep the boosted colour in the same range
        op, toks = tail[4]
        tail[4] = (op, [toks[0] | dxbc.SATURATE] + toks[1:])
    I[rets[0]:rets[0]] = tail
    I[ti[0]] = (OP_DCL_TEMPS, [I[ti[0]][1][0], T + 2])
    cbs = [n for n, (op, _) in enumerate(I) if op == OP_DCL_CB]
    tmpl = I[cbs[0]][1]
    I.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, 1]))  # immediateIndexed CB3[1]
    ch[si] = (names[si], dxbc.join_instructions(ver, I))
    return dxbc.build(ch), dict(T=T, mask=mask, sat=sat_all)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    a = ap.parse_args()
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new, skipped, sats = {}, {}, {}
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if not name.startswith(PREFIXES):
            continue
        last = name.replace('.fpo', '').split('_')[-1]
        if last.startswith(NOT_COLOUR):
            skipped[name] = 'not a colour program (%s)' % last
            continue
        try:
            new[j], info = patch(d[e[2]:e[2] + e[1]])
            sats[info['sat']] = sats.get(info['sat'], 0) + 1
        except Skip as x:
            skipped[name] = str(x)
            continue
        txt = ps.disassemble(new[j]).replace('\0', '')
        assert 'dcl_constantbuffer CB3[1], immediateIndexed' in txt and 'cb3[0].xxxx' in txt, name
    print('saturated outputs', sats)
    for n, why in sorted(skipped.items()):
        print('  skipped %s: %s' % (n, why))
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('player lit pass: %d programs patched, %d skipped -> %s (%s)' % (
        len(new), len(skipped), a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
