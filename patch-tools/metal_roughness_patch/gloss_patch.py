"""Metal gloss (post-pass, 2026-11-23): a live roughness multiplier on metal, driven by the DLL (gloss.cpp).

patch_shaders.py already scales roughness on gated metal with a fixed k (installed k = 0.7):
    mad rT.x, rT.wwww, l(k - 1), l(1)      // lerp(1, k, metal * gate)   rT.w = metal * MTD spec gate
    mul rR.c, rR.cccc, rT.xxxx             // rough *= that
Right after those two this pass appends
    mad rT.x, rT.wwww, cb4[0].xxxx, l(1)   // lerp(1, s, metal * gate),  cb4[0].x = s - 1
    mul_sat rR.c, rR.cccc, rT.xxxx
so the rough value then feeds the probe mip, the DFG lookup, the GGX lights and the SSSR G-buffer roughness, as
the fixed remap does. The DLL binds PS b4 = (1/Gloss - 1, 0, 0, 0) whenever a program declaring cb4 is bound
(dsr_lights.ini [Gloss] MetalGloss, live). An unbound b4 reads 0: s = 1, unchanged (apart from the saturate, which
only clamps values above 1). Non-metal and ungated (leather / cloth) texels have rT.w = 0: unchanged at any Gloss.

  py -3 gloss_patch.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

CB_SLOT = 4
OP_DCL_CB, OP_DCL_TEMPS, OP_MAD, OP_MUL = 0x59, 0x68, 0x32, 0x38


class Skip(Exception):
    pass


def _src(reg, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def _ins(op, *operands, sat=False):
    body = [t for o in operands for t in o]
    return (op, [op | ((1 + len(body)) << 24) | (dxbc.SATURATE if sat else 0)] + body)


def find_site(lines):
    for i, s in enumerate(lines[:-1]):
        m = re.match(r'mad r(\d+)\.x, r\1\.wwww, l\((-?[\d.]+)\), l\(1\.000000\)$', s)
        if not m:
            continue
        n = re.match(r'mul r(\d+)\.([xyzw]), r\1\.\2\2\2\2, r%s\.xxxx$' % m.group(1), lines[i + 1])
        if n:
            return i + 1, int(m.group(1)), int(n.group(1)), n.group(2), float(m.group(2)) + 1.0
    raise Skip('no metal roughness remap')


def patch(blob):
    lines = ps.code_lines(ps.disassemble(blob))
    j, T, R, c, k = find_site(lines)
    ch = dxbc.chunks(blob)
    names = [n for n, _ in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    have_cb = any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I)  # metal_diffuse_patch --live
    code = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    if len(code) != len(lines):
        raise Skip('instruction count %d vs %d lines' % (len(code), len(lines)))
    assert I[code[j]][0] == OP_MUL
    at = code[j] + 1
    I[at:at] = [
        _ins(OP_MAD, dxbc.temp_dst_mask(T, 'x'), _src(T, 'wwww'), dxbc.cb_src(CB_SLOT, 0, 'xxxx'), dxbc.imm1(1.0)),
        _ins(OP_MUL, dxbc.temp_dst_mask(R, c), _src(R, c * 4), _src(T, 'xxxx'), sat=True),
    ]
    cbs = [n for n, (op, _) in enumerate(I) if op == OP_DCL_CB]
    tmpl = I[cbs[0]][1]
    if not have_cb:
        I.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, 1]))  # immediateIndexed CB4[1]
    ch[si] = (names[si], dxbc.join_instructions(ver, I))
    return dxbc.build(ch), k


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    a = ap.parse_args()
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new, skipped, ks = {}, {}, {}
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if not name.endswith('.fpo'):
            continue
        try:
            new[j], k = patch(d[e[2]:e[2] + e[1]])
            ks['%.2f' % k] = ks.get('%.2f' % k, 0) + 1
        except Skip as x:
            skipped[str(x)] = skipped.get(str(x), 0) + 1
            continue
        txt = ps.disassemble(new[j]).replace('\0', '')
        assert 'dcl_constantbuffer CB4[1], immediateIndexed' in txt and 'cb4[0].xxxx' in txt, name
    print('fixed k of the patched programs:', ks)
    print('skipped:', skipped)
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('metal gloss pass: %d programs -> %s (%s)' % (
        len(new), a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
