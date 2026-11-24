"""PTDE spec mode (post-pass, 2026-11-24; user: "PTDE albedo always matched, spec quantity and material response from
PTDE always", "any shader edits needed to make armor look 100% like PTDE").

Problem: on tagged P_Metal (DifPow 0.51) the live metal F0 is  sat(base * lerp(1, 3b, w))  with
base = (albedo * SpcMul)^2.2, b = spec.b (= PTDE spec grey on aligned armor), w = metal * MTD gate * tag. Reflection
strength therefore scales with albedo brightness: a PTDE-level (dark) albedo kills the reflection, which is why the
SK set was brightened on 11-23 and then read chalky. PTDE itself had  spec = specmap * SpcPow * cube,  independent of
the albedo.

This pass adds, right after that PTDE-mask block (`mul_sat rF.xyz, rF.xyzw, rU.zzzz`):
    hue  = (F + e) / (lum(F) + e)                 e = 0.005: albedo hue only, black texels read neutral grey
    Fp   = (m * b)^p * hue        m = PS cb4[0].z ([Gloss] PtdeSpec, PTDE P_Metal power 2.5), p = cb4[0].w (PtdeGamma 2.2)
    F    = sat(F + (Fp - F) * w * [m > 0])
i.e. PTDE's gamma-space  specmap * SpcPow  taken to linear light, whatever the albedo. m = 0 (or b4 unbound) = exactly
today's result. On SK, m 2.5 / p 2.2 keeps today's face level (grey .10 -> .047 vs .045 now) and lifts highlights
(.42 -> ~1 vs .37 now): PTDE's contrast. The linear c*b form was rejected (it halves highlight/face contrast).
Diffuse is untouched (metal_diffuse_patch: with MetalDiffuse 1 it is already PTDE's (albedo*DifPow)^2.2).

  py -3 ptde_specmode_patch.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

CB_SLOT = 4
OP_ADD, OP_MAD, OP_MUL, OP_DP3, OP_DIV, OP_LOG, OP_EXP, OP_FRC, OP_MAX = 0x00, 0x32, 0x38, 0x10, 0x0E, 0x2F, 0x19, 0x1A, 0x34
OP_DCL_CB, OP_DCL_TEMPS = 0x59, 0x68
LUM = (0.212673, 0.715152, 0.072175, 0.0)
EPS = 0.005


class Skip(Exception):
    pass


def _src(reg, swz, neg=False):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    if neg:
        return [0x80000000 | 0x00100002 | (1 << 2) | (sw << 4), 1 | (1 << 6), reg]
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def _ins(op, *operands, sat=False):
    body = [t for o in operands for t in o]
    return (op, [op | ((1 + len(body)) << 24) | (dxbc.SATURATE if sat else 0)] + body)


def find_site(lines):
    for i, s in enumerate(lines[2:], 2):
        m = re.match(r'mul_sat r(\d+)\.([xyzw]{3}), r\1\.xyzw, r(\d+)\.zzzz$', s)
        if not m:
            continue
        U = m.group(3)
        if re.match(r'mad r%s\.z, r%s\.zzzz, r%s\.yyyy, l\(1\.000000\)$' % (U, U, U), lines[i - 1]) and \
           re.match(r'mad r%s\.z, r%s\.xxxx, l\(3\.000000\), l\(-1\.000000\)$' % (U, U), lines[i - 2]):
            mg = re.match(r'mul r%s\.y, r%s\.yyyy, r(\d+)\.(xxxx|yyyy|zzzz|wwww)$' % (U, U), lines[i - 3])
            dp = re.match(r'dp3 r%s\.y, cb0\[(\d+)\]\.xyzx, ' % U, lines[i - 7])
            if not (mg and dp):
                raise Skip('PTDE-mask block layout')
            return i, int(m.group(1)), int(U), m.group(2), (int(mg.group(1)), mg.group(2)[0]), int(dp.group(1))
    raise Skip('no PTDE-mask block')


def patch(blob):
    lines = ps.code_lines(ps.disassemble(blob))
    j, F, U, M, MG, A = find_site(lines)
    fs = M + M[0]                                  # F's 3 lanes, padded (dp3 source)
    fn = 'x' + M                                   # N.yzw <- F lanes
    nf = ''.join('yzw'[M.index(c)] if c in M else 'y' for c in 'xyzw')   # F lane k <- N lane
    ch = dxbc.chunks(blob)
    names = [n for n, _ in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    code = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    if len(code) != len(lines):
        raise Skip('instruction count')
    have_cb = any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I)
    ti = next(n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS)
    N = I[ti][1][1]
    W = N + 1                                      # W.x = spec-mode weight
    I[ti] = (OP_DCL_TEMPS, [I[ti][1][0], N + 2])
    m = dxbc.cb_src(CB_SLOT, 0, 'zzzz')            # PTDE spec power (gamma space), 0 = off
    g = dxbc.cb_src(CB_SLOT, 0, 'wwww')            # response exponent (PTDE gamma 2.2)
    new = [
        # tag 2 (chr MTDs, ptde_chr_tag.py): frac(lum(DifMapMulCol) * 100) ~= 0.5 +- 0.1 (DifPow nudged so lum gains +0.005, < 1 %)
        _ins(OP_DP3, dxbc.temp_dst_mask(W, 'x'), dxbc.cb_src(0, A, 'xyzx'), dxbc.imm4(*LUM)),
        _ins(OP_MUL, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), dxbc.imm1(100.0)),
        _ins(OP_FRC, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx')),
        _ins(OP_ADD, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), dxbc.imm1(-0.5)),
        _ins(OP_MUL, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), _src(W, 'xxxx')),
        _ins(OP_MAD, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), dxbc.imm1(-100.0), dxbc.imm1(1.0), sat=True),
        _ins(OP_MUL, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), _src(MG[0], MG[1] * 4)),        # * metal * gate
        _ins(OP_MAX, dxbc.temp_dst_mask(W, 'x'), _src(W, 'xxxx'), _src(U, 'yyyy')),                # tag 1 (P_Metal 0.51)
        _ins(OP_MUL, dxbc.temp_dst_mask(N, 'x'), m, _src(U, 'xxxx')),                                 # m * b
        _ins(OP_LOG, dxbc.temp_dst_mask(N, 'x'), _src(N, 'xxxx')),
        _ins(OP_MUL, dxbc.temp_dst_mask(N, 'x'), _src(N, 'xxxx'), g),
        _ins(OP_EXP, dxbc.temp_dst_mask(N, 'x'), _src(N, 'xxxx')),                                    # (m b)^p
        _ins(OP_DP3, dxbc.temp_dst_mask(N, 'y'), _src(F, fs), dxbc.imm4(*LUM)),                       # lum(F)
        _ins(OP_ADD, dxbc.temp_dst_mask(N, 'y'), _src(N, 'yyyy'), dxbc.imm1(EPS)),
        _ins(OP_DIV, dxbc.temp_dst_mask(N, 'x'), _src(N, 'xxxx'), _src(N, 'yyyy')),                   # / (lum+e)
        _ins(OP_ADD, dxbc.temp_dst_mask(N, 'yzw'), _src(F, fn), dxbc.imm1(EPS)),                     # F + e
        _ins(OP_MUL, dxbc.temp_dst_mask(N, 'yzw'), _src(N, 'yyzw'), _src(N, 'xxxx')),                 # Fp
        _ins(OP_ADD, dxbc.temp_dst_mask(N, 'yzw'), _src(N, 'yyzw'), _src(F, fn, neg=True)),           # Fp - F
        _ins(OP_MUL, dxbc.temp_dst_mask(N, 'x'), m, dxbc.imm1(1e6), sat=True),                        # [m > 0]
        _ins(OP_MUL, dxbc.temp_dst_mask(N, 'x'), _src(N, 'xxxx'), _src(W, 'xxxx')),                   # * w
        _ins(OP_MAD, dxbc.temp_dst_mask(F, M), _src(N, nf), _src(N, 'xxxx'), _src(F, 'xyzw'), sat=True),
    ]
    at = code[j] + 1
    I[at:at] = new
    if not have_cb:
        cbs = [n for n, (op, _) in enumerate(I) if op == OP_DCL_CB]
        tmpl = I[cbs[0]][1]
        I.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, 1]))
    ch[si] = (names[si], dxbc.join_instructions(ver, I))
    return dxbc.build(ch), have_cb


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    a = ap.parse_args()
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new, skipped, nocb = {}, {}, 0
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if not name.endswith('.fpo'):
            continue
        try:
            new[j], had = patch(d[e[2]:e[2] + e[1]])
            nocb += not had
        except Skip as x:
            skipped[str(x)] = skipped.get(str(x), 0) + 1
            continue
        txt = ps.disassemble(new[j]).replace('\0', '')
        assert 'cb4[0].zzzz' in txt, name
    print('skipped:', skipped, ' programs that needed a new cb4 declaration:', nocb)
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('PTDE spec mode pass: %d programs -> %s (%s)' % (
        len(new), a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
