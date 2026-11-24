"""Scene wetness (post-pass, 2026-11-23): live map-wide wet <-> dry surfaces, driven by the DLL (wet.cpp, PS b6).

Runs AFTER skin_patch.py (skin_patch refuses programs where roughness is read before the t10 sample, and this pass
adds such reads). Order of the fpo post-passes: ... gloss_patch -> water_spec_patch -> skin_patch -> wet_patch.

Anchor (every FLVER PBR program, opaque / Alp / PntSS families alike): gloss_patch.py's MetalGloss lines
    mul rG.w, rG.wwww, rM.cccc                 metal (x MTD gate input)   -> metal = rM.c
    mad rG.x, rG.wwww, cb4[0].xxxx, l(1.0)
    mul_sat rR.x, rR.xxxx, rG.xxxx             final roughness            -> rough = rR.x
then the first "log rL.m, |..| / mul rL.m, .., l(2.2 x3) / exp rL.m, .." (linear albedo rL, 3-component mask m). The
block goes right after that exp, inside the PBR branch (legacy PTDE-workflow materials stay as they are), only if
rough and metal are untouched in between and there is no flow control in between.

Vertex normal (world space, Y up) input vN: the face-flip "movc rX, vF.xxxx, vN, -vN" (opaque), else the input the
normal map's z scales in the TBN (bumped Alp / PntSS), else by name (Csd: v2, Sdw: v3) and it must be normalised.

    if_nz cb6[0].x                                 (DLL: Enabled and Amount != 0, or Debug) -> unbound = vanilla, exactly
      nm   = 1 - metal;  por = sat(1.25 rough - 0.1) * nm
      up   = sat(normalize(vN).y * cb6[1].z + cb6[1].y)          z = 1/(1-thr), y = -thr*z
      brk  = sat(1 + lum(albedo) * cb6[1].w)                      w = -4 * Breakup (dark texels fill first)
      pud  = sat(up * brk * cb6[1].x)                             x = Puddles * ramp(wet past PuddleStart)
      albedo *= (1 + por * cb6[0].w) * (1 + pud * nm * cb6[2].z)  w = -0.6 * wet * Darkening, z = -0.35 (deep water)
      albedo += cb6[2].y * (1.1 lum - albedo)                     y = dry dust (desaturate / lighten)
      rough  += cb6[0].y * (min(rough, cb6[0].z) - rough)         y = wet * Gloss, z = wet roughness floor
      rough  += pud * (min(rough, cb6[2].w) - rough)              w = puddle roughness
      rough  += cb6[2].x * (1 - rough)                            x = dry roughness
      if_nz cb6[3].x:  albedo = (por, pud, up)                    debug (red = wet porous, green = puddle, blue = up)
    endif

  py -3 wet_patch.py IN.dcx OUT.dcx [--dump file]
"""
import argparse, hashlib, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

CB_SLOT = 6
CB_REGS = 4
OP = dict(add=0x00, dp3=0x10, endif=0x15, if_=0x1F, mad=0x32, min=0x33, mov=0x36, mul=0x38, rsq=0x44)
OP_DCL_CB, OP_DCL_TEMPS = 0x59, 0x68
TEST_NZ = 1 << 18
LUM = (0.2126, 0.7152, 0.0722, 0.0)
FLOW = ('if_z', 'if_nz', 'else', 'endif', 'loop', 'endloop', 'switch', 'endswitch', 'case', 'break', 'ret')


class Skip(Exception):
    pass


def d(reg, mask):
    return dxbc.temp_dst_mask(reg, mask)


def s(reg, swz):
    return dxbc.temp_src_swizzle(reg, swz)


def cb(index, comp):
    return dxbc.cb_src(CB_SLOT, index, comp * 4)


def cb1(index, comp):  # select-1 operand (for if_nz)
    return [0x00000002 | (2 << 2) | ('xyzw'.index(comp) << 4) | (8 << 12) | (2 << 20), CB_SLOT, index]


def vin(reg, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00100002 | (1 << 2) | (sw << 4) | (1 << 12), reg]


def f(v):
    return dxbc.imm1(v)


def f4(a, b, c, e):
    return dxbc.imm4(a, b, c, e)


def ins(op, *operands, sat=False):
    return dxbc.instr(OP[op], *operands, sat=sat)


def if_nz(operand):
    op, t = dxbc.instr(OP['if_'], operand)
    t[0] |= TEST_NZ
    return (op, t)


def endif():
    return dxbc.instr(OP['endif'])


def operands(line):
    return line.split(' ', 1)[1].split(', ') if ' ' in line else []


def reads(line, reg, comp):
    return any(re.match(r'-?\|?r%d\.\w*%s' % (reg, comp), o) for o in operands(line)[1:])


def writes(line, reg, comp):
    ops = operands(line)
    m = re.match(r'r(\d+)\.(\w+)$', ops[0]) if ops else None
    return bool(m) and int(m.group(1)) == reg and comp in m.group(2)


def vertex_normal(lines, name):
    for l in lines:
        m = re.match(r'movc r\d+\.xyzw?, v\d+\.xxxx, v(\d+)\.\w+, -v\1\.\w+$', l)
        if m:
            return int(m.group(1))
    t2 = next((i for i, l in enumerate(lines) if re.match(r'sample\S* r\d+\.\w+, \S+, t2\.\w+, s2$', l)), None)
    if t2 is not None:
        z = None
        for i in range(t2, min(t2 + 12, len(lines))):
            m = re.match(r'sqrt r(\d+)\.([xyzw]), ', lines[i])
            if m:
                z = (m.group(1), m.group(2), i)
                break
        if z:
            src = {}
            for i in range(z[2], min(z[2] + 40, len(lines))):
                l = lines[i]
                m = re.match(r'mul r(\d+)\.\w+, r\d+\.(\w)\2\2\2, v(\d+)\.\w+$', l)
                if m:
                    src[m.group(1)] = int(m.group(3))
                m = (re.match(r'mad r\d+\.\w+, r(\d+)\.\w+, r%s\.%s{4}, ' % (z[0], z[1]), l) or
                     re.match(r'mad r\d+\.\w+, r%s\.%s{4}, r(\d+)\.\w+, ' % (z[0], z[1]), l))
                if m and m.group(1) in src:
                    return src[m.group(1)]
        raise Skip('bumped program without a recognisable TBN')
    n = 3 if 'Sdw' in name else 2  # every flip / TBN-identified program follows this (Csd and unshadowed: v2)
    if not any(re.match(r'dp3 r\d+\.\w, v%d\.xyzx, v%d\.xyzx$' % (n, n), l) for l in lines):
        raise Skip('unbumped program without a known vertex normal')
    return n


def anchors(lines, name):
    k = next((k for k in range(1, len(lines))
              if re.match(r'mad r(\d+)\.x, r\1\.wwww, cb4\[0\]\.xxxx, l\(1\.000000\)$', lines[k - 1])), None)
    if k is None:
        raise Skip('no MetalGloss anchor')
    G = int(re.match(r'mad r(\d+)', lines[k - 1]).group(1))
    m = re.match(r'mul_sat r(\d+)\.x, r\1\.xxxx, r%d\.xxxx$' % G, lines[k])
    if not m:
        raise Skip('no roughness mul_sat after MetalGloss')
    R = int(m.group(1))
    M = Mc = None
    for j in range(k - 2, max(k - 12, 0), -1):
        mm = re.match(r'mul r%d\.w, r%d\.wwww, r(\d+)\.([xyzw])\2\2\2$' % (G, G), lines[j])
        if mm:
            M, Mc = int(mm.group(1)), mm.group(2)
            break
    if M is None:
        raise Skip('no metal in the MetalGloss gate')
    e = L = lc = None
    for i in range(k + 1, min(k + 60, len(lines))):
        mm = re.match(r'exp r(\d+)\.([xyzw]{3}), r\1\.\w{4}$', lines[i])
        if mm:
            Lr, m3 = int(mm.group(1)), mm.group(2)
            if lines[i - 1].startswith('mul r%d.%s, r%d.' % (Lr, m3, Lr)) and lines[i - 1].count('2.200000') == 3 \
                    and lines[i - 2].startswith('log r%d.%s, |' % (Lr, m3)):
                e, L, lc = i, Lr, m3
                break
    if e is None:
        raise Skip('no linear albedo exp after the anchor')
    for l in lines[k + 1:e]:
        if l.split(' ')[0] in FLOW:
            raise Skip('flow control between anchor and albedo')
        if reads(l, R, 'x') or writes(l, R, 'x') or writes(l, M, Mc):
            raise Skip('rough / metal touched before albedo')
    return dict(R=R, M=M, Mc=Mc, L=L, lc=lc, at=e, k=k, N=vertex_normal(lines, name), F=final_normal(lines, e))


def final_normal(lines, at):
    """(reg, comps) of the final world normal when it is already final at the wet block: opaque programs write it
    straight to the SSSR G-buffer ("mov o4.xyz, rN.swz", sssr_patch.py) and its last write comes before the block,
    so flattening it inside the block reaches every later use (env / point / sun lighting, SSSR). None otherwise
    (Alp / PntSS write an encoded normal; their puddles stay glossy but keep the bump)."""
    o4 = [(i, m) for i, l in enumerate(lines) for m in [re.match(r'mov o4\.xyz, r(\d+)\.(\w{4})$', l)] if m]
    if not o4:
        return None
    i4, m = o4[0]
    reg, c3 = int(m.group(1)), m.group(2)[:3]
    if list(c3) != sorted(c3) or len(set(c3)) != 3:
        return None
    w = max((i for i in range(i4) if any(writes(lines[i], reg, c) for c in c3)), default=None)
    if w is None or w >= at:
        return None
    return reg, c3


def patch(blob, name=''):
    lines = ps.code_lines(ps.disassemble(blob))
    a = anchors(lines, name)
    ch = dxbc.chunks(blob)
    names = [n for n, _ in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    if any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I):
        raise Skip('already declares cb6')
    code = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    if len(code) != len(lines):
        raise Skip('instruction count %d vs %d lines' % (len(code), len(lines)))
    ti = next(n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS)
    base = I[ti][1][1]
    A, B = base, base + 1
    R, M, Mc, L, lc, N = a['R'], a['M'], a['Mc'], a['L'], a['lc'], a['N']
    L3 = lc + lc[0]
    blk = [
        if_nz(cb1(0, 'x')),
        ins('mad', d(A, 'x'), s(M, Mc * 4), f(-1.0), f(1.0)),                       # nm
        ins('mad', d(A, 'y'), s(R, 'xxxx'), f(1.25), f(-0.1), sat=True),           # porosity
        ins('mul', d(A, 'y'), s(A, 'yyyy'), s(A, 'xxxx')),
        ins('dp3', d(B, 'x'), vin(N, 'xyzx'), vin(N, 'xyzx')),
        ins('rsq', d(B, 'x'), s(B, 'xxxx')),
        ins('mul', d(B, 'x'), s(B, 'xxxx'), vin(N, 'yyyy')),
        ins('mad', d(B, 'x'), s(B, 'xxxx'), cb(1, 'z'), cb(1, 'y'), sat=True),     # up
        ins('dp3', d(B, 'y'), s(L, L3), f4(*LUM)),
        ins('mad', d(B, 'y'), s(B, 'yyyy'), cb(1, 'w'), f(1.0), sat=True),         # breakup
        ins('mul', d(B, 'z'), s(B, 'xxxx'), s(B, 'yyyy')),
        ins('mul', d(B, 'z'), s(B, 'zzzz'), cb(1, 'x'), sat=True),                 # puddle
        ins('mad', d(A, 'z'), s(A, 'yyyy'), cb(0, 'w'), f(1.0)),                   # wet darkening
        ins('mul', d(A, 'w'), s(B, 'zzzz'), s(A, 'xxxx')),
        ins('mad', d(A, 'w'), s(A, 'wwww'), cb(2, 'z'), f(1.0)),                   # puddle darkening
        ins('mul', d(A, 'z'), s(A, 'zzzz'), s(A, 'wwww')),
        ins('mul', d(L, lc), s(L, 'xyzw'), s(A, 'zzzz')),
        ins('dp3', d(A, 'w'), s(L, L3), f4(*LUM)),                                 # dust
        ins('mul', d(B, 'w'), s(A, 'wwww'), f(1.1)),
    ]
    for c in lc:
        blk += [ins('mad', d(A, 'x'), s(L, c * 4), f(-1.0), s(B, 'wwww')),
                ins('mad', d(L, c), cb(2, 'y'), s(A, 'xxxx'), s(L, c * 4))]
    blk += [
        ins('min', d(A, 'w'), s(R, 'xxxx'), cb(0, 'z')),                           # wet gloss
        ins('mad', d(A, 'w'), s(R, 'xxxx'), f(-1.0), s(A, 'wwww')),
        ins('mad', d(R, 'x'), cb(0, 'y'), s(A, 'wwww'), s(R, 'xxxx')),
        ins('min', d(A, 'w'), s(R, 'xxxx'), cb(2, 'w')),                           # standing water
        ins('mad', d(A, 'w'), s(R, 'xxxx'), f(-1.0), s(A, 'wwww')),
        ins('mad', d(R, 'x'), s(B, 'zzzz'), s(A, 'wwww'), s(R, 'xxxx')),
        ins('mad', d(A, 'w'), s(R, 'xxxx'), f(-1.0), f(1.0)),                      # dry roughness
        ins('mad', d(R, 'x'), cb(2, 'x'), s(A, 'wwww'), s(R, 'xxxx'), sat=True),
        if_nz(cb1(3, 'x')),                                                         # debug view
        ins('mov', d(L, lc[0]), s(A, 'yyyy')),
        ins('mov', d(L, lc[1]), s(B, 'zzzz')),
        ins('mov', d(L, lc[2]), s(B, 'xxxx')),
        endif(),
    ]
    if a['F'] is not None:  # puddle water is level: n = normalize(n + pud * cb6[3].y * ((0,1,0) - n))
        Fr, fc = a['F']
        swz = fc + fc[0]                                  # N.(fc) -> A.xyz
        back = ''.join('xyzw'[fc.index(c)] if c in fc else 'x' for c in 'xyzw')  # A.xyz -> N.(fc)
        blk += [
            ins('mul', d(A, 'w'), s(B, 'zzzz'), cb(3, 'y')),
            ins('mad', d(A, 'xyz'), s(Fr, swz), f4(-1.0, -1.0, -1.0, 0.0), f4(0.0, 1.0, 0.0, 0.0)),
            ins('mad', d(A, 'xyz'), s(A, 'xyzx'), s(A, 'wwww'), s(Fr, swz)),
            ins('dp3', d(A, 'w'), s(A, 'xyzx'), s(A, 'xyzx')),
            ins('rsq', d(A, 'w'), s(A, 'wwww')),
            ins('mul', d(A, 'xyz'), s(A, 'xyzx'), s(A, 'wwww')),
            ins('mov', d(Fr, fc), s(A, back)),
        ]
    blk += [endif()]
    at = code[a['at']]
    out = I[:at + 1] + blk + I[at + 1:]
    tt = list(out[ti][1])
    tt[1] = base + 2
    out[ti] = (out[ti][0], tt)
    cbs = [n for n, (op, _) in enumerate(out) if op == OP_DCL_CB]
    tmpl = out[cbs[0]][1]
    out.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, CB_REGS]))  # immediateIndexed CB6[4]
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
    new, skipped, fam, nreg = {}, {}, {}, {}
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if not name.endswith('.fpo'):
            continue
        try:
            new[j], a = patch(dd[e[2]:e[2] + e[1]], name)
        except Skip as x:
            if str(x) != 'no MetalGloss anchor':
                skipped.setdefault(str(x), []).append(name)
            continue
        txt = ps.disassemble(new[j]).replace('\0', '')
        assert 'dcl_constantbuffer CB6[4], immediateIndexed' in txt and 'if_nz cb6[3].x' in txt, name
        k = name[:-4].split('_')[-1]
        fam[k] = fam.get(k, 0) + 1
        kk = ('flatten' if a['F'] else 'no-flatten', 'Sdw' if 'Sdw' in name else 'Csd' if 'Csd' in name else 'other', 'v%d' % a['N'])
        nreg[kk] = nreg.get(kk, 0) + 1
        if args.dump and name == 'FRPG_Phn_DifSpcBmp______Sdw_HemEnv.fpo':
            open(args.dump, 'w').write(txt)
    print('patched %d programs' % len(new))
    print('  by suffix:', dict(sorted(fam.items())))
    print('  vertex normal:', dict(sorted(nreg.items())))
    for k, v in skipped.items():
        print('skipped (%s): %d %s' % (k, len(v), ', '.join(sorted(v)[:4])))
    open(args.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(dd, ents, new)))
    print('wet pass -> %s (%s)' % (args.out, hashlib.md5(open(args.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
