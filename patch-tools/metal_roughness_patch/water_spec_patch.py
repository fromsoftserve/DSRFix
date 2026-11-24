"""Water: drop the directional 'map' specular, keep point-light specular.

The FRPG_Water_Reflect_* / FRPG_Water_Env_* pixel shaders add up their specular as

    spec = gFC_SpcLightCol * pow(max(-dot(R, gFC_SpcLightVec), 0), SpcPow)   // one fixed directional light
         + sum_i  lightCol_i * atten_i * pow(max(dot(R, L_i), 0), SpcPow)       // clustered point lights (t16-t18)

compiled to one instruction:  mad rD, cb0[6], rS, rP   (cb0[6] = gFC_SpcLightCol).
That directional term is the same light the map uses for its specular, so it puts white glints on every
ripple, even in interiors like the Depths where no such light exists. This pass rewrites that instruction
to  mov rD, rP : the water keeps its point-light specular (bonfires, torches, the player light) and its
planar reflection / refraction (which carry particles such as the bonfire flames), and loses the
directional glints.

12 programs match (Reflect/Env x ____/Ncs/Csd x base/PntS). PntSS/PntSSSS and WaterWave don't use cb0[6].

  py -3 water_spec_patch.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

OP_MOV = 0x36
CB_TYPE = 8


def operand_len(toks, p):
    """Token count of the operand starting at toks[p] (no relative addressing expected here)."""
    t = toks[p]
    n = 1
    if t & 0x80000000:  # extended operand token
        n += 1
    typ = (t >> 12) & 0xFF
    if typ == 4:  # immediate32
        return n + (4 if (t & 3) == 2 else 1)
    dim = (t >> 20) & 3
    for k in range(dim):
        rep = (t >> (22 + 3 * k)) & 7
        if rep != 0:
            return None  # relative index: never the cb0[6] read we want
        n += 1
    return n


def patch(blob):
    ch = dxbc.chunks(blob)
    names = [c[0] for c in ch]
    si = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[si][1])
    hits = 0
    for j, (op, toks) in enumerate(I):
        if op != dxbc.OP_MAD or toks[0] & dxbc.SATURATE:
            continue
        p = 1
        ops = []
        while p < len(toks):
            n = operand_len(toks, p)
            if n is None:
                break
            ops.append(toks[p:p + n])
            p += n
        if len(ops) != 4:
            continue
        s0 = ops[1]
        if ((s0[0] >> 12) & 0xFF) == CB_TYPE and not (s0[0] & 0x80000000) and s0[1:3] == [0, 6]:
            body = ops[0] + ops[3]
            I[j] = (OP_MOV, [OP_MOV | ((1 + len(body)) << 24)] + body)
            hits += 1
    if not hits:
        return None
    ch[si] = (b'SHEX', dxbc.join_instructions(ver, I))
    return dxbc.build(ch), hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    a = ap.parse_args()
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new = {}
    for j, e in enumerate(ents):
        name = e[6].split('\\')[-1]
        if not name.startswith('FRPG_Water_'):
            continue
        blob = d[e[2]:e[2] + e[1]]
        r = patch(blob)
        if r is None:
            continue
        assert r[1] == 1, (name, r[1])
        new[j] = r[0]
        txt = ps.disassemble(r[0]).replace('\0', '')
        assert 'cb0[6]' not in txt, name
        print('  %s' % name)
    assert len(new) == 12, len(new)
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('water spec pass: %d programs -> %s (%s)' % (len(new), a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
