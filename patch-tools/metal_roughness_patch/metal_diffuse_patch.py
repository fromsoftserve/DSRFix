"""Metal diffuse (post-pass, 2026-11-23; "dsrr shader mod/metal-diffuse-findings.md").

QLOC's PBR programs set the diffuse colour to base * (1 - metal) (metal = _s map green), so metal armour gets no
hemisphere / SH / probe-irradiance / RC / point-light Lambert light. PTDE had no such cut: diffuse was always
(albedo * DifMapMulCol)^2.2-ish. This pass blends the PTDE-style diffuse back in with a fixed strength P:

    diff = base * f,   f = (1 - m)(1 - P) + P * s,   s = (lum(DifMul) / lum(lerp(DifMul, SpcMul, m)))^2.2

where base = (albedo * lerp(DifMul, SpcMul, m) [* cb0[139]])^2.2 is the program's own value, so base * s is the PTDE
diffuse (albedo * DifMul)^2.2 (DifMul / SpcMul are grey on every MTD, so the scalar luminance ratio is exact there).
F0, specular, roughness and the workflow-1 branch are untouched. Map pieces have m ~ 0, so f ~ 1 - 0 = unchanged
at any P (s = 1 when m = 0).

Sites (per program, from the installed bundle's disassembly):
  lerp: `add rD, -cb0[A], cb0[A+1]; mad rX, rM.cccc, rD, cb0[A]` (A = 9 family A, 100 family B). Right after it
        F.x = f and F.y = 1 - f are computed into a new temp F.
  cut, the first reader of rM.c after the lerp:
        `add rK.k, -rM.c, l(1)`  (scalar, or the vector `add rK.xy, -rM.xyxx, l(1, 1, ..)` with lane k = the metal
        lane): `mov rK.k, F.x` is inserted after it (the 1 - m value must be read exactly once, by the next mul);
        `mad rD, rM.cccc, -rB, rB` (= base - m * base): rM.cccc becomes F.yyyy.
  Programs where the lerp and the cut are not on one straight path (else / endif between), or whose metal register
  is rewritten first (no spec map: Dif___ programs), are skipped.

  py -3 metal_diffuse_patch.py IN.dcx OUT.dcx --strength P
  py -3 metal_diffuse_patch.py IN.dcx OUT.dcx --live     (P = PS cb4[0].y from the DLL; unbound 0 = QLOC cut)
"""
import argparse, hashlib, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import dxbc

OP_ADD, OP_MAD, OP_MOV, OP_MUL, OP_DP3, OP_DIV, OP_LOG, OP_EXP, OP_MAX = 0x00, 0x32, 0x36, 0x38, 0x10, 0x0E, 0x2F, 0x19, 0x34
OP_DCL_TEMPS, OP_DCL_CB = 0x68, 0x59
CB_SLOT = 4
LUM = (0.2126, 0.7152, 0.0722, 0.0)


class Skip(Exception):
    pass


def _src(reg, swz, neg=False):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    if neg:
        return [0x80000000 | 0x00100002 | (1 << 2) | (sw << 4), 1 | (1 << 6), reg]
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def _ins(op, *operands):
    body = [t for o in operands for t in o]
    return (op, [op | ((1 + len(body)) << 24)] + body)


def _imm(v):
    return dxbc.imm4(v, v, v, v)


def find_sites(lines):
    lerp = None
    for i, s in enumerate(lines):
        m = re.match(r'mad r(\d+)\.(\w+), r(\d+)\.([xyzw])\4\4\4, r(\d+)\.\w+, cb0\[(9|100)\]\.\w+$', s)
        if m and re.search(r'add r%s\.\w+, -cb0\[%s\]\.\w+, cb0\[%d\]' % (m.group(5), m.group(6), int(m.group(6)) + 1),
                           '\n'.join(lines[max(0, i - 3):i])):
            lerp = dict(i=i, X=int(m.group(1)), M=int(m.group(3)), c=m.group(4), A=int(m.group(6)))
            break
    if lerp is None:
        raise Skip('no metal lerp')
    M, c = lerp['M'], lerp['c']
    for j in range(lerp['i'] + 1, len(lines)):
        s = lines[j]
        if s.startswith(('else', 'endif', 'endloop', 'loop', 'ret')):
            raise Skip('branch between lerp and cut (%s)' % s.split()[0])
        m = re.match(r'add r(\d+)\.([xyzw]+), -r%d\.([xyzw]+), l\(([^)]*)\)$' % M, s)
        if m:
            mask, swz = m.group(2), m.group(3)
            lanes = [k for n, k in enumerate(mask) if (swz[n] if len(swz) > n else swz[-1]) == c]
            if not lanes:
                pass  # 1 - another lane of the same register: not the cut
            elif len(lanes) != 1 or not all(abs(float(v) - 1.0) < 1e-6 for v in
                                          [x for n, x in enumerate(m.group(4).split(',')) if n < len(mask)]):
                raise Skip('add form lanes %s' % s)
        if m and lanes:
            K, k = int(m.group(1)), lanes[0]
            # 1 - m must be read once (the following mul) before rK.k is written again
            reads = 0
            for t in range(j + 1, len(lines)):
                w = ps.writes(lines[t])
                body = lines[t].split(',', 1)[1] if ',' in lines[t] else ''
                reads += len(re.findall(r'r%d\.([xyzw]+)' % K, body) and
                             [1 for sw in re.findall(r'r%d\.([xyzw]+)' % K, body) if k in sw])
                if w[0] == 'r%d' % K and k in w[1]:
                    break
            if reads != 1:
                raise Skip('1-m read %d times' % reads)
            return lerp, dict(j=j, kind='add', K=K, k=k)
        m = re.match(r'mad r\d+\.\w+, r%d\.%s{4}, -r(\d+)\.(\w+), r\1\.\2$' % (M, c), s)
        if m:
            return lerp, dict(j=j, kind='mad')
        w = ps.writes(s)
        if w[0] == 'r%d' % M and c in w[1]:
            raise Skip('metal rewritten before the cut')
    raise Skip('no cut')


def patch(blob, P):
    lines = ps.code_lines(ps.disassemble(blob))
    lerp, cut = find_sites(lines)
    ch = dxbc.chunks(blob)
    names = [n for n, _ in ch]
    si = next(i for i, n in enumerate(names) if n in (b'SHEX', b'SHDR'))
    ver, I = dxbc.split_instructions(ch[si][1])
    code = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    if len(code) != len(lines):
        raise Skip('instruction count %d vs %d lines' % (len(code), len(lines)))
    ti = [n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS]
    F = I[ti[0]][1][1]
    M, c, X, A = lerp['M'], lerp['c'], lerp['X'], lerp['A']
    pre = [
        _ins(OP_DP3, dxbc.temp_dst_mask(F, 'x'), dxbc.cb_src(0, A, 'xyzx'), dxbc.imm4(*LUM)),
        _ins(OP_DP3, dxbc.temp_dst_mask(F, 'y'), _src(X, 'xyzx'), dxbc.imm4(*LUM)),
        _ins(OP_MAX, dxbc.temp_dst_mask(F, 'y'), _src(F, 'yyyy'), _imm(1e-4)),
        _ins(OP_DIV, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx'), _src(F, 'yyyy')),
        _ins(OP_MAX, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx'), _imm(1e-6)),
        _ins(OP_LOG, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx')),
        _ins(OP_MUL, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx'), _imm(2.2)),
        _ins(OP_EXP, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx')),                      # s
        _ins(OP_ADD, dxbc.temp_dst_mask(F, 'y'), _src(M, c * 4, neg=True), _imm(1.0)),   # 1 - m
    ]
    if P is None:  # live: P = cb4[0].y (DLL gloss.cpp, [Gloss] MetalDiffuse); unbound = 0 = QLOC's cut
        pre += [
            _ins(OP_MAD, dxbc.temp_dst_mask(F, 'z'), _src(F, 'yyyy', neg=True), dxbc.cb_src(CB_SLOT, 0, 'yyyy'),
                 _src(F, 'yyyy')),                                                       # (1 - m)(1 - P)
            _ins(OP_MAD, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx'), dxbc.cb_src(CB_SLOT, 0, 'yyyy'),
                 _src(F, 'zzzz')),                                                       # f
        ]
    else:
        pre += [
            _ins(OP_MUL, dxbc.temp_dst_mask(F, 'y'), _src(F, 'yyyy'), _imm(1.0 - P)),
            _ins(OP_MAD, dxbc.temp_dst_mask(F, 'x'), _src(F, 'xxxx'), _imm(P), _src(F, 'yyyy')),  # f
        ]
    pre += [
        _ins(OP_ADD, dxbc.temp_dst_mask(F, 'y'), _src(F, 'xxxx', neg=True), _imm(1.0)),  # 1 - f
    ]
    jn = code[cut['j']]
    if cut['kind'] == 'add':
        I.insert(jn + 1, _ins(OP_MOV, dxbc.temp_dst_mask(cut['K'], cut['k']), _src(F, 'xxxx')))
    else:
        op, toks = I[jn]
        toks = list(toks)
        # first source operand (after the dst): temp rM with replicate swizzle -> F.yyyy
        p = 1
        n = 2 + (1 if toks[p] & 0x80000000 else 0)
        p += n
        t0 = toks[p]
        assert (t0 >> 12) & 0xFF == 0 and (t0 >> 2) & 3 == 1 and not (t0 & 0x80000000) and toks[p + 1] == M, 'mad operand'
        toks[p] = (t0 & ~(0xFF << 4)) | (0x55 << 4)  # swizzle yyyy
        toks[p + 1] = F
        I[jn] = (op, toks)
    I[code[lerp['i']] + 1:code[lerp['i']] + 1] = pre
    I[ti[0]] = (OP_DCL_TEMPS, [I[ti[0]][1][0], F + 1])
    if P is None and not any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I):
        cbs = [n for n, (op, _) in enumerate(I) if op == OP_DCL_CB]
        tmpl = I[cbs[0]][1]
        I.insert(cbs[-1] + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, 1]))  # immediateIndexed CB4[1]
    ch[si] = (names[si], dxbc.join_instructions(ver, I))
    return dxbc.build(ch), cut['kind'], A


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    ap.add_argument('--strength', type=float, help='fixed P; omit with --live')
    ap.add_argument('--live', action='store_true', help='P = PS cb4[0].y, set by the DLL ([Gloss] MetalDiffuse)')
    a = ap.parse_args()
    if a.live == (a.strength is not None):
        raise SystemExit('give exactly one of --strength / --live')
    P = None if a.live else a.strength
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new, skipped, kinds = {}, {}, {}
    for j, e in enumerate(ents):
        name = e[6].split(chr(92))[-1]
        if not name.endswith('.fpo'):
            continue
        try:
            new[j], kind, A = patch(d[e[2]:e[2] + e[1]], P)
            kinds[(A, kind)] = kinds.get((A, kind), 0) + 1
        except Skip as x:
            skipped[str(x).split(' (')[0].split(':')[0]] = skipped.get(str(x).split(' (')[0].split(':')[0], 0) + 1
    print('patched by (cb0 lerp base, cut form):', kinds)
    print('skipped:', skipped)
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('metal diffuse pass P=%s: %d programs -> %s (%s)' % (
        'live cb4.y' if P is None else '%.2f' % P, len(new), a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
