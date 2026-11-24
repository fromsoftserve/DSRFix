# SSSR composite (stage 4): substitute last frame's SSSR radiance for the probe radiance, inside the lit shader.
#
# At the instruction that scales the probe cube sample by its intensity (mul rA.m, rA, rE with
# rE = cb0[a] * cb0[b], right after the last t12/t14 cube sample or their lerp), rA holds the probe radiance
# LD * EnvSpcMapMulCol * intensity. Everything downstream (horizon occlusion, DFG, AO, lightmap/shadow, fog,
# scattering, gamma) stays the game's own. Inserted right after it:
#     o5.xyz = rA                                      probe radiance -> the DLL's FFX environment fallback
#     c      = v1.x*M0 + v1.y*M1 + v1.z*M2 + M3        camera-relative world -> last frame's clip (cb13[1..4])
#     px     = (c.xy / c.w) * cb13[5].xy + cb13[5].zw  -> last frame's pixel
#     h      = t24.Load(px)                            rgb = denoised SSSR, a = last frame's view depth (0 = none)
#     ok     = |h.a - c.w| < cb13[0].x * c.w           depth match (NaN, out of range, unbound -> false)
#     w      = sat((cb13[0].y - rough^2) * cb13[0].z) * cb13[6].x, and 0 unless ok
#     rA     = w > 0 ? lerp(rA, h.rgb, w) : rA         movc: anything invalid leaves the vanilla value bit-exact
#     o5.w   = w                                       debug view
# Unbound cb13 / t24 read as zero, so with the DLL composite off the shader computes the vanilla result.
# Applied only to shaders that also received the SSSR G-buffer patch (sssr_patch.apply), so every pixel that
# can take SSSR also wrote the normal/roughness the trace used.
import re
import struct

import dxbc
from sssr_patch import _add_output_signature, _writes_temp, out_dst_mask

OP_ADD, OP_AND, OP_DIV, OP_FTOI, OP_LD, OP_LT = 0x00, 0x01, 0x0E, 0x1B, 0x2D, 0x31
OP_MAD, OP_MOV, OP_MOVC, OP_MUL = 0x32, 0x36, 0x37, 0x38
OP_DCL_RESOURCE, OP_DCL_CB, OP_DCL_INPUT_PS, OP_DCL_OUTPUT = 0x58, 0x59, 0x62, 0x65
CB_SLOT, HIST_SLOT, PROBE = 13, 24, 5
CB_SIZE = 7  # float4s


def _cb(index, swz):
    return dxbc.cb_src(CB_SLOT, index, swz)


def _in_src(reg, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00101002 | (1 << 2) | (sw << 4), reg]  # 4-comp swizzle, type INPUT (1), 1D immediate index


def _tmod(reg, swz, mod):
    """Temp source with an operand modifier (1 neg, 2 abs)."""
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x80000000 | 0x00100002 | (1 << 2) | (sw << 4), 1 | (mod << 6), reg]


def _res(slot):
    return [2 | (1 << 2) | (0xE4 << 4) | (7 << 12) | (1 << 20), slot]  # tN.xyzw


def _imm4i(a, b, c, d):
    return [0x00004002, a, b, c, d]


def _depth(lines, i):
    d = 0
    for l in lines[:i]:
        if l.startswith(('if_', 'loop', 'switch')):
            d += 1
        elif l.startswith(('endif', 'endloop', 'endswitch')):
            d -= 1
    return d


def plan(lines):
    cube = [i for i, l in enumerate(lines)
            if re.match(r'sample_l_indexable\(texturecube\)\S* r\d+\.\w+, r\d+\.\w+, t1[24]\.', l)]
    if not cube:
        return None
    if not any(' t12.' in lines[i] for i in cube) or cube[-1] - cube[0] > 2:
        raise LookupError('cube samples at %s' % cube)
    E = None
    for i in range(max(0, cube[0] - 12), cube[0]):
        m = re.match(r'mul r(\d+)\.[xyzw]+, cb0\[\d+\]\.\w+, cb0\[\d+\]\.\w+$', lines[i])
        if m:
            E = int(m.group(1))
    anchor = None
    for j in range(cube[-1] + 1, min(len(lines), cube[-1] + 5)):
        m = re.match(r'mul r(\d+)\.([xyzw]{3}), r(\d+)\.\w+, r(\d+)\.\w+$', lines[j])
        if m and E is not None:
            d, s0, s1 = int(m.group(1)), int(m.group(3)), int(m.group(4))
            if s0 != s1 and d in (s0, s1) and E in (s0, s1) and d != E:
                anchor = (j, d, m.group(2))
                break
        # HemEnvLerp: lerp(t12 * EnvSpcMapMulCol, t14, k) is scaled by the intensity straight from cb0
        m = re.match(r'mul r(\d+)\.([xyzw]{3}), r(\d+)\.\w+, cb0\[\d+\]\.([xyzw])\4\4\4$', lines[j]) if E is None else None
        if m and m.group(1) == m.group(3):
            anchor = (j, int(m.group(1)), m.group(2))
            break
    if anchor is None:
        raise LookupError('probe intensity mul not found after the cube sample')
    j, A, mask = anchor
    if _depth(lines, j) != 0:
        raise LookupError('probe radiance inside a branch')
    dfg = next((k for k in range(j + 1, min(len(lines), j + 16))
                if re.match(r'sample_l_indexable\(texture2d\)\S* r\d+\.\w+, r\d+\.\w+, t9\.', lines[k])), None)
    if dfg is None:
        raise LookupError('no DFG lookup after the probe')
    m = re.match(r'\S+ r\d+\.\w+, r(\d+)\.(\w+), t9\.', lines[dfg])
    R, rc = int(m.group(1)), m.group(2)[0]
    if R == A and rc in mask:
        raise LookupError('roughness shares the probe register')
    for k in range(j, dfg):
        wt = _writes_temp(lines[k])
        if wt and wt[0] == R and rc in wt[1]:
            raise LookupError('roughness r%d.%s written between probe and DFG' % (R, rc))
    return dict(at=j, A=A, mask=mask, R=R, rc=rc)


def apply(blob, lines):
    """Returns (new_blob, info), (None, None) when the shader has no probe cube; raises LookupError otherwise."""
    p = plan(lines)
    if p is None:
        return None, None
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX') if b'SHEX' in names else names.index(b'SHDR')
    osgn_i = names.index(b'OSGN')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    v1 = False
    for op, toks in I:
        if op == OP_DCL_RESOURCE and toks[2] == HIST_SLOT:
            raise LookupError('t%d already declared' % HIST_SLOT)
        if op == OP_DCL_CB and toks[2] == CB_SLOT:
            raise LookupError('cb%d already declared' % CB_SLOT)
        if op == OP_DCL_OUTPUT and toks[2] == PROBE:
            raise LookupError('o%d already declared' % PROBE)
        if op == OP_DCL_INPUT_PS and (toks[1] >> 12) & 0xFF == 1 and toks[2] == 1 and (toks[1] >> 4) & 7 == 7:
            v1 = True
    if not v1:
        raise LookupError('v1.xyz not declared')
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    T = I[ti][1][1]
    U = T + 1
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], T + 2])
    A, mask, R, rc = p['A'], p['mask'], p['R'], p['rc']
    a3 = mask + mask[-1]  # rA's components in order, padded: source for an .xyz destination
    al = ['x'] * 4        # U.xyz aligned to rA's mask: source for an rA.mask destination
    for k, c in enumerate(mask):
        al['xyzw'.index(c)] = 'xyz'[k]
    al = ''.join(al)
    t, ts, tr = dxbc.temp_dst_mask, dxbc.temp_src_swizzle, dxbc.temp_src_replicate
    rr = 'xyzw'.index(rc)
    ins = [
        dxbc.instr(OP_MOV, out_dst_mask(PROBE, 'xyz'), ts(A, a3)),
        dxbc.instr(OP_MUL, t(T, 'xyzw'), _in_src(1, 'xxxx'), _cb(1, 'xyzw')),
        dxbc.instr(OP_MAD, t(T, 'xyzw'), _in_src(1, 'yyyy'), _cb(2, 'xyzw'), ts(T, 'xyzw')),
        dxbc.instr(OP_MAD, t(T, 'xyzw'), _in_src(1, 'zzzz'), _cb(3, 'xyzw'), ts(T, 'xyzw')),
        dxbc.instr(OP_ADD, t(T, 'xyzw'), ts(T, 'xyzw'), _cb(4, 'xyzw')),
        dxbc.instr(OP_DIV, t(T, 'xy'), ts(T, 'xyxx'), tr(T, 3)),
        dxbc.instr(OP_MAD, t(T, 'xy'), ts(T, 'xyxx'), _cb(5, 'xyxx'), _cb(5, 'zwzz')),
        dxbc.instr(OP_FTOI, t(U, 'xy'), ts(T, 'xyxx')),
        dxbc.instr(OP_MOV, t(U, 'zw'), _imm4i(0, 0, 0, 0)),
        dxbc.instr(OP_LD, t(U, 'xyzw'), ts(U, 'xyzw'), _res(HIST_SLOT)),
        dxbc.instr(OP_ADD, t(T, 'x'), tr(U, 3), _tmod(T, 'wwww', 1)),
        dxbc.instr(OP_MUL, t(T, 'y'), tr(T, 3), _cb(0, 'xxxx')),
        dxbc.instr(OP_LT, t(T, 'x'), _tmod(T, 'xxxx', 2), tr(T, 1)),
        dxbc.instr(OP_MUL, t(T, 'y'), tr(R, rr), tr(R, rr)),
        dxbc.instr(OP_ADD, t(T, 'y'), _tmod(T, 'yyyy', 1), _cb(0, 'yyyy')),
        dxbc.instr(OP_MUL, t(T, 'y'), tr(T, 1), _cb(0, 'zzzz'), sat=True),
        dxbc.instr(OP_MUL, t(T, 'y'), tr(T, 1), _cb(6, 'xxxx')),
        dxbc.instr(OP_AND, t(T, 'y'), tr(T, 1), tr(T, 0)),
        dxbc.instr(OP_LT, t(T, 'z'), dxbc.imm1(0.0), tr(T, 1)),
        dxbc.instr(OP_ADD, t(U, 'xyz'), ts(U, 'xyzx'), _tmod(A, a3, 1)),
        dxbc.instr(OP_MAD, t(U, 'xyz'), tr(T, 1), ts(U, 'xyzx'), ts(A, a3)),
        dxbc.instr(OP_MOVC, t(A, mask), tr(T, 2), ts(U, al), ts(A, 'xyzw')),
        dxbc.instr(OP_MOV, out_dst_mask(PROBE, 'w'), tr(T, 1)),
    ]
    at = code_idx[p['at']] + 1
    I[at:at] = ins
    # declarations: cb13 after the last cb declaration, t24 after the last resource, o5 after the last output
    cb_tmpl = next(toks for op, toks in I if op == OP_DCL_CB)
    dcb = [cb_tmpl[0] & ~(1 << 11), cb_tmpl[1], CB_SLOT, CB_SIZE]  # immediateIndexed
    last = max(n for n, (op, _) in enumerate(I) if op == OP_DCL_CB)
    I.insert(last + 1, (OP_DCL_CB, dcb))
    dres = [OP_DCL_RESOURCE | (3 << 11) | (4 << 24), 0x00107000, HIST_SLOT, 0x5555]  # texture2d, float x4
    last = max(n for n, (op, _) in enumerate(I) if op in (OP_DCL_RESOURCE, 0xA1, 0xA2))
    I.insert(last + 1, (OP_DCL_RESOURCE, dres))
    last = max(n for n, (op, _) in enumerate(I) if op == OP_DCL_OUTPUT)
    I.insert(last + 1, (OP_DCL_OUTPUT, [OP_DCL_OUTPUT | (3 << 24)] + out_dst_mask(PROBE, 'xyzw')))
    ch[shex_i] = (names[shex_i], dxbc.join_instructions(ver, I))
    ch[osgn_i] = (b'OSGN', _add_output_signature(ch[osgn_i][1], PROBE))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + len(ins), tc + 2)
        ch[si] = (b'STAT', bytes(st))
    return dxbc.build(ch), dict(probe='r%d.%s' % (A, mask), rough='r%d.%s' % (R, rc), temps='r%d,r%d' % (T, U))
