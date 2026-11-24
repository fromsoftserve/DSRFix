"""Skin SSS (post-pass, 2026-11-23): live-controllable subsurface scattering on baked skin, driven by the DLL (skin.cpp).

Targets the 48 FRPG_Phn_DifSpc*_HemEnv[Lerp]Subsurf.fpo programs (the Dif___ Subsurf twins have no SSS code). Their
vanilla code is Jimenez' SSSSTransmittance on ambient light only (see "dsrr shader mod/sss-findings.md"):

    tex   = t10 (g_Subsurf, *_t map)   R = width, G = thickness
    g     = G * sqrt(1 - Translucency);  s = 8.25 g^2 / (0.012 R Strength);  T = profile(s)
    rE    = EnvDif(-N) * EnvDifMul * ProbeParam.x * albedo;  ambient += rE * T

This pass only changes texels whose t10.b is the skin tag 16/31 (skin_sss/bake.py writes it; no vanilla map uses it),
so foliage / ivy / c2260 / c5280 / vanilla maps keep exactly the vanilla result. On tagged texels (m = 1):

    g      *= 1 + m * cb5[0].y                 thickness (DLL: sqrt(0.06) * Thickness - 1; maps store G = sqrt(d / 6 cm))
    T      *= 1 + m * cb5[0].x                 intensity (DLL: Intensity - 1; Off = -1)
    amb    = rE * T;  amb /= 1 + m * cb5[0].z * amb      soft limit (DLL: 1 / Limit, 0 = none)
    amb    *= lerp(1, gameAO, m * cb5[0].w)    the t8 game AO on the transmitted light (DLL: AO strength)
    per point light (clustered loop):  += T * albedo * m * cb5[1].x * lightCol * atten * shadow * sat(cb5[1].y - N.L)
                                        (cb5[1].x: point-light transmission, cb5[1].y: wrap; Jimenez uses 0.3)
    rough  = sat(rough * (1 + m * cb5[1].z))  wetness (DLL: 1 / Gloss - 1; skin _s maps are a flat 0.72 roughness)

PS b5 unbound reads 0: every factor is 1 / every new term is 0, i.e. vanilla (and the baked maps fall back to ~off,
since their G is >= 0.26 for anything thicker than 4 mm).

  py -3 skin_patch.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, re, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

CB_SLOT = 5
TAG = 16.0 / 31.0
OP = dict(add=0x00, and_=0x01, div=0x0E, dp3=0x10, lt=0x31, mad=0x32, mov=0x36, mul=0x38)
OP_DCL_CB, OP_DCL_TEMPS = 0x59, 0x68


class Skip(Exception):
    pass


# ---------------------------------------------------------------- operands
def d(reg, mask):
    return dxbc.temp_dst_mask(reg, mask)


def s(reg, swz):
    return dxbc.temp_src_swizzle(reg, swz)


def cb(index, comp):
    return dxbc.cb_src(CB_SLOT, index, comp * 4)


def f(v):
    return dxbc.imm1(v)


def f4(a, b, c, e):
    return dxbc.imm4(a, b, c, e)


def ins(op, *operands, sat=False):
    return dxbc.instr(OP[op], *operands, sat=sat)


def retarget_dst(instr, reg, mask):
    """Copy of a single-destination instruction (e.g. sample_indexable) with its dst set to temp reg/mask."""
    op, toks = instr
    t = list(toks)
    p = 1
    while t[p - 1] & 0x80000000:   # extended opcode tokens
        p += 1
    assert (t[p] >> 12) & 0xFF == 0 and t[p] & 3 == 2, hex(t[p])  # temp register, 4-component
    m = sum(1 << 'xyzw'.index(c) for c in mask)
    t[p] = (t[p] & ~(0xF << 4)) | (m << 4)
    t[p + 1] = reg
    return (op, t)


# ---------------------------------------------------------------- anchors
def find(lines, pat, start=0, end=None):
    rx = re.compile(pat)
    for i in range(start, len(lines) if end is None else end):
        m = rx.match(lines[i])
        if m:
            return i, m
    return None, None


def anchors(lines):
    a = {}
    i, m = find(lines, r'sample_indexable\(texture2d\)\(float,float,float,float\) r(\d+)\.xy, v\d+\.xyxx, t10\.xyzw, s10$')
    if i is None:
        raise Skip('no t10 subsurf sample')
    a['sample'], S = i, m.group(1)
    a['S'] = int(S)
    # roughness register: the gloss_patch.py MetalGloss line (both spec workflows end in it before t10 is sampled);
    # it must not be read between there and the t10 sample, so scaling it right after the sample is safe
    a['R'] = None
    for k in range(a['sample'] - 1, 0, -1):
        m = re.match(r'mul_sat r(\d+)\.x, r\1\.xxxx, r(\d+)\.xxxx$', lines[k])
        if m and re.match(r'mad r%s\.x, r%s\.wwww, cb4\[0\]\.xxxx, l\(1\.000000\)$' % (m.group(2), m.group(2)), lines[k - 1]):
            R = m.group(1)
            for l in lines[k + 1:a['sample']]:
                ops = l.split(' ', 1)[1].split(', ') if ' ' in l else []
                if any(re.match(r'-?\|?r%s\.\w*x' % R, o) for o in ops[1:]):
                    raise Skip('roughness read before the t10 sample: ' + l)
            a['R'] = int(R)
            break
    i, _ = find(lines, r'sqrt r%s\.z, r%s\.z$' % (S, S), a['sample'])
    if i is None or lines[i + 1] != 'mul r%s.y, r%s.y, r%s.z' % (S, S, S):
        raise Skip('no g = G * sqrt(1 - T)')
    a['g'] = i + 1
    i, _ = find(lines, r'mul r\d+\.w, r%s\.x, l\(0\.012000\)$' % S, a['g'])
    m = (re.match(r'mul r(\d+)\.yzw, r\1\.yyzw, r(\d+)\.xxyz$', lines[i - 1]) or
         re.match(r'mul r(\d+)\.yzw, r(\d+)\.xxyz, r\1\.yyzw$', lines[i - 1])) if i else None
    if m is None:
        raise Skip('no env * albedo before the profile')
    a['E'], a['A'] = int(m.group(1)), int(m.group(2))
    i, m = find(lines, r'mad r%d\.yzw, r%d\.yyzw, r(\d+)\.xxyz, r(\d+)\.(\w{4})$' % (a['E'], a['E']), a['g'])
    if i is None or lines[i + 1] != 'else' or lines[i + 2] != 'mov r%d.yzw, r%s.%s' % (a['E'], m.group(2), m.group(3)) \
            or lines[i + 3] != 'endif':
        raise Skip('no SSS block end')
    a['block_end'], a['P'], a['B'], a['Bswz'], a['else_mov'] = i, int(m.group(1)), int(m.group(2)), m.group(3), i + 2
    i, m = find(lines, r'add r(\d+)\.xyz, r\1\.xyzx, r%d\.yzwy$' % a['E'], a['else_mov'])
    if i is None:
        raise Skip('no ambient add of the SSS term')
    a['add'], a['X'] = i, int(m.group(1))
    # game AO (t8 block): "mov rAO.x, l(1.0)" then "ne r., l(0.0), cb0[90].w"; must not be rewritten before the add
    i, m = find(lines, r'mov r(\d+)\.x, l\(1\.000000\)$', a['else_mov'], a['add'])
    a['AO'] = None
    if i is not None and re.match(r'ne r\d+\.\w, l\(0\.000000\), cb0\[90\]\.w$', lines[i + 1]):
        ao = int(m.group(1))
        writes = [l for l in lines[i + 1:a['add']] if re.match(r'\S+ r%d\.\w*x\w*, ' % ao, l)]
        if all(re.match(r'mov r%d\.x, r\d+\.\w+$' % ao, l) for l in writes):
            a['AO'] = ao
    # clustered point-light loop
    i, _ = find(lines, r'loop$', a['add'])
    if i is None:
        raise Skip('no point-light loop')
    lo = i
    hi, _ = find(lines, r'endloop$', lo)
    i, m = find(lines, r'div r(\d+)\.(?:xyz|yzw), r\1\.\w+, r\d+\.([xyzw])\2\2\2$', lo, hi)   # L = toLight / distance
    if i is None:
        raise Skip('no light vector normalise in the loop')
    Lr = m.group(1)
    i, m = find(lines, r'dp3_sat r(\d+)\.(\w), r(\d+)\.xyzx, r%s\.(\w{4})$' % Lr, i, hi)
    if i is None:
        raise Skip('no N.L in the loop')
    a['nl'], a['L'], a['N'], a['Lswz'] = i, int(Lr), int(m.group(3)), m.group(4)
    nl_dst = (m.group(1), m.group(2))
    _, m = find(lines, r'ld_structured_indexable\(.*\) r(\d+)\.xyzw, r\d+\.\w, l\(16\), t18\.xyzw$', lo, hi)
    if m is None:
        raise Skip('no light colour load')
    a['C'] = C = int(m.group(1))
    i, _ = find(lines, r'mul r\d+\.\w+, (r%d\.\w+, r\d+\.\w+|r\d+\.\w+, r%d\.\w+)$' % (C, C), a['nl'], hi)
    rep = r'r(\d+)\.([xyzw])\2\2\2'
    am = re.match(r'mul r\d+\.\w+, (?:%s, r\d+\.\w+|r\d+\.\w+, %s)$' % (rep, rep.replace('\\2', '\\4')), lines[i + 1]) if i else None
    if am is None:
        raise Skip('no light colour * attenuation')
    a['col'] = i + 1
    a['At'], a['Atc'] = (int(am.group(1)), am.group(2)) if am.group(1) else (int(am.group(3)), am.group(4))
    i, m = find(lines, r'mad r(\d+)\.xyz, r(\d+)\.\w{4}, l\(3\.141593, 3\.141593, 3\.141593, 0\.000000\), r\1\.xyzx$', a['col'], hi)
    if i is None:
        raise Skip('no point-light accumulate')
    a['acc'], a['Acc'] = i, int(m.group(1))
    a['Sh'] = a['Shc'] = None
    if lines[i - 1].startswith('mul '):
        for reg, c in re.findall(rep, lines[i - 1]):
            if (reg, c) != nl_dst:
                a['Sh'], a['Shc'] = int(reg), c
    return a


# ---------------------------------------------------------------- patch
def patch(blob):
    lines = ps.code_lines(ps.disassemble(blob))
    a = anchors(lines)
    ch = dxbc.chunks(blob)
    names = [n for n, _ in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    if any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I):
        raise Skip('already declares cb5')
    code = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    if len(code) != len(lines):
        raise Skip('instruction count %d vs %d lines' % (len(code), len(lines)))
    ti = next(n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS)
    base = I[ti][1][1]
    T, U, V, W = base, base + 1, base + 2, base + 3
    E, P, B, A, X, S = a['E'], a['P'], a['B'], a['A'], a['X'], None
    S = int(re.match(r'sample\S* r(\d+)\.', lines[a['sample']]).group(1))

    ins_after, ins_before, replace = {}, {}, {}
    # tag: m = (t10.b - 16/31)^2 < 0.0016  (BC1 decodes the tag exactly; vanilla maps have B = 0 or 1)
    ins_after[a['sample']] = [
        retarget_dst(I[code[a['sample']]], T, 'z'),
        ins('add', d(T, 'w'), s(T, 'zzzz'), f(-TAG)),
        ins('mul', d(T, 'w'), s(T, 'wwww'), s(T, 'wwww')),
        ins('lt', d(T, 'w'), s(T, 'wwww'), f(0.0016)),
        ins('and_', d(T, 'w'), s(T, 'wwww'), f(1.0)),
    ]
    if a['R'] is not None:  # wetness: rough *= 1 + m * cb5[1].z   (DLL: 1 / SkinGloss - 1)
        ins_after[a['sample']] += [
            ins('mad', d(T, 'y'), s(T, 'wwww'), cb(1, 'z'), f(1.0)),
            ins('mul', d(a['R'], 'x'), s(a['R'], 'xxxx'), s(T, 'yyyy'), sat=True),
        ]
    # thickness
    ins_after[a['g']] = [
        ins('mad', d(T, 'y'), s(T, 'wwww'), cb(0, 'y'), f(1.0)),
        ins('mul', d(S, 'y'), s(S, 'yyyy'), s(T, 'yyyy')),
    ]
    # block end: keep the transmitted ambient in U (added after the AO block), T * albedo * point scale in V
    replace[a['block_end']] = [
        ins('mad', d(T, 'y'), s(T, 'wwww'), cb(0, 'x'), f(1.0)),
        ins('mul', d(P, 'xyz'), s(P, 'xyzx'), s(T, 'yyyy')),
        ins('mul', d(U, 'xyz'), s(E, 'yzwy'), s(P, 'xyzx')),
        ins('mul', d(V, 'xyz'), s(P, 'xyzx'), s(A, 'xyzx')),
        ins('mul', d(T, 'y'), s(T, 'wwww'), cb(1, 'x')),
        ins('mul', d(V, 'xyz'), s(V, 'xyzx'), s(T, 'yyyy')),
        ins('mul', d(T, 'y'), s(T, 'wwww'), cb(0, 'z')),
        ins('mad', d(P, 'xyz'), s(T, 'yyyy'), s(U, 'xyzx'), f4(1, 1, 1, 1)),
        ins('div', d(U, 'xyz'), s(U, 'xyzx'), s(P, 'xyzx')),
        ins('mov', d(E, 'yzw'), s(B, a['Bswz'])),
    ]
    ins_after[a['else_mov']] = [
        ins('mov', d(U, 'xyz'), f4(0, 0, 0, 0)),
        ins('mov', d(V, 'xyz'), f4(0, 0, 0, 0)),
    ]
    ao = [ins('add', d(T, 'x'), s(a['AO'], 'xxxx'), f(-1.0)),
          ins('mul', d(T, 'y'), s(T, 'wwww'), cb(0, 'w')),
          ins('mad', d(T, 'x'), s(T, 'yyyy'), s(T, 'xxxx'), f(1.0))] if a['AO'] is not None else \
         [ins('mov', d(T, 'x'), f(1.0))]
    ins_after[a['add']] = ao + [ins('mad', d(X, 'xyz'), s(U, 'xyzx'), s(T, 'xxxx'), s(X, 'xyzx'))]
    # point lights: W.w = sat(wrap - N.L), W.xyz = lightCol * atten, then * W.w * V (* shadow) into the accumulator
    ins_before[a['nl']] = [
        ins('dp3', d(W, 'w'), s(a['N'], 'xyzx'), s(a['L'], a['Lswz'])),
        ins('mad', d(W, 'w'), s(W, 'wwww'), f(-1.0), cb(1, 'y'), sat=True),
    ]
    ins_after[a['col']] = [ins('mul', d(W, 'xyz'), s(a['C'], 'xyzx'), s(a['At'], a['Atc'] * 4))]
    tail = [ins('mul', d(W, 'xyz'), s(W, 'xyzx'), s(W, 'wwww')),
            ins('mul', d(W, 'xyz'), s(W, 'xyzx'), s(V, 'xyzx'))]
    if a['Sh'] is not None:
        tail.append(ins('mul', d(W, 'xyz'), s(W, 'xyzx'), s(a['Sh'], a['Shc'] * 4)))
    tail.append(ins('add', d(a['Acc'], 'xyz'), s(a['Acc'], 'xyzx'), s(W, 'xyzx')))
    ins_after[a['acc']] = tail

    out = []
    pos = {c: n for n, c in enumerate(code)}
    for k, instr in enumerate(I):
        n = pos.get(k)
        if n is not None and n in ins_before:
            out += ins_before[n]
        if n is not None and n in replace:
            out += replace[n]
        else:
            out.append(instr)
        if n is not None and n in ins_after:
            out += ins_after[n]
    tt = list(out[ti][1])
    tt[1] = base + 4
    out[ti] = (out[ti][0], tt)
    cbs = [n for n, (op, _) in enumerate(out) if op == OP_DCL_CB]
    tmpl = out[cbs[0]][1]
    out.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, 2]))  # immediateIndexed CB5[2]
    ch[si] = (names[si], dxbc.join_instructions(ver, out))
    return dxbc.build(ch), a


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    ap.add_argument('--dump', help='write the disassembly of one patched program here')
    args = ap.parse_args()
    h, dd = ps.read_dcx(args.inp)
    ents = ps.bnd3_entries(dd)
    new, skipped, info = {}, {}, {}
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if 'Subsurf' not in name or not name.endswith('.fpo'):
            continue
        try:
            new[j], a = patch(dd[e[2]:e[2] + e[1]])
        except Skip as x:
            skipped.setdefault(str(x), []).append(name)
            continue
        txt = ps.disassemble(new[j]).replace('\0', '')
        assert 'dcl_constantbuffer CB5[2], immediateIndexed' in txt and 'cb5[1].x' in txt, name
        info[name] = ('AO' if a['AO'] is not None else 'noAO') + ('+shadow' if a['Sh'] is not None else '') + ('+wet' if a['R'] is not None else '+NOWET')
        if args.dump and name == 'FRPG_Phn_DifSpcBmp______Sdw_HemEnvSubsurf.fpo':
            open(args.dump, 'w').write(txt)
    kinds = {}
    for n, k in info.items():
        kinds[k] = kinds.get(k, 0) + 1
    print('patched %d programs %s' % (len(new), kinds))
    for k, v in skipped.items():
        print('skipped (%s): %d %s' % (k, len(v), ', '.join(sorted(v)[:3])))
    open(args.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(dd, ents, new)))
    print('skin SSS pass -> %s (%s)' % (args.out, hashlib.md5(open(args.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
