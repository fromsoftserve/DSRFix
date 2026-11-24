"""POM performance pass (pom-findings.md P1, P3, C1) for the 18 Phn …Bmp…HemEnvParallax programs.

Applied on top of an already-built FLVER PS bundle (default: the installed one), so it stacks with whatever the
other passes produced. Edits inside the vanilla POM block, all registers parsed per program:

  P1  pixel-footprint fade. Before `lt rA, 0, cb0[82].x`:
        g      = min(|ddx(uv)|^2, |ddy(uv)|^2)            (base UV, coarse derivs, top-level flow)
        offPx  = scale * rsqrt(g)                          (max possible POM offset in pixels, lateral axis = safe side)
        fade   = sat((offPx - A) / (B - A))
        scaleF = scale * fade
      and both reads of cb0[82].x in the block (the `lt` gate and the offset `mul`) read scaleF instead.
      offPx < A -> the whole march is skipped (else branch: uv = base uv). Continuous: offset -> 0 as fade -> 0.
  P3  flat-deep early-out. After the first height sample h0:
        flat = min(h0, t10 coarsest mip) >= T ;  `breakc_nz flat` right after `loop`
      With zero iterations the vanilla post-loop interpolation gives uv - off*h0, the exact answer for a flat field,
      so barrels/props with a white dummy height map look identical at 2 samples instead of 11.
  C1  Vts.z uses normalize(N): mul by rsqrt(dot(N,N)) after the `dp3 rZ.z, V, vN` line.

  py -3 pom_patch.py build [--fade A B] [--flat T] [--no-fade] [--no-flat] [--no-nfix]
  py -3 pom_patch.py install | restore
"""
import argparse, hashlib, json, os, re, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc
import patch_shaders as ps

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..', 'shader', ps.NAME))
VAR = os.path.join(HERE, 'build', 'variants')
STATE = os.path.join(VAR, 'pom_perf.json')

OP = dict(dp2=0x0F, dp3=0x10, ge=0x1D, lt=0x31, mad=0x32, min=0x33, max=0x34, mul=0x38, rsq=0x44,
          sample_l=0x48, deriv_x=0x7A, deriv_y=0x7C, loop=0x30, breakc=0x03)
C = 'xyzw'


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def t_(r, c):            # temp src, replicate
    return dxbc.temp_src_replicate(r, C.index(c))


def v_(reg, swz):        # input src
    sw = sum(C.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00100002 | (1 << 2) | (sw << 4) | (1 << 12), reg]


def sel1(r, c):          # temp src, select_1 (for breakc)
    return [0x00100002 | (2 << 2) | (C.index(c) << 4), r]


T10 = [0x00100002 | (1 << 2) | (0x00 << 4) | (7 << 12), 10]    # t10.xxxx
S10 = [0x00100000 | (6 << 12), 10]


def I_(op, *ops, sat=False):
    return dxbc.instr(OP[op], *ops, sat=sat)


def plan(lines):
    p = next(i for i, l in enumerate(lines) if re.fullmatch(r'lt r(\d+)\.([xyzw]), l\(0\.000000\), cb0\[82\]\.x', l))
    m_lt = re.fullmatch(r'lt r(\d+)\.([xyzw]), .*', lines[p])
    assert lines[p + 1].startswith('if_nz r%s.%s' % m_lt.groups()), lines[p + 1]
    end = next(i for i in range(p, len(lines)) if lines[i] == 'endif')
    blk = range(p + 1, end)
    smul = [i for i in blk if re.fullmatch(r'mul r(\d+)\.xy, r\1\.xyxx, cb0\[82\]\.xxxx', lines[i])]
    assert len(smul) == 1, smul
    smul = smul[0]
    m_s = re.fullmatch(r'mul r(\d+)\.xy, .*', lines[smul])
    # N line: dp3 rZ.z, rV.yzwy, vN.xyzx  (the only dp3 against a raw input in the block before the scale mul)
    nl = [i for i in range(p + 1, smul) if re.fullmatch(r'dp3 r\d+\.[xyzw], r\d+\.\w+, v\d+\.xyzx', lines[i])]
    assert len(nl) == 1, [lines[i] for i in nl]
    nl = nl[0]
    m_n = re.fullmatch(r'dp3 r(\d+)\.([xyzw]), r\d+\.\w+, v(\d+)\.xyzx', lines[nl])
    hs = [i for i in blk if re.match(r'sample_d_indexable\(texture2d\)\S* r\d+\.[xyzw], v\d+\.xyxx, t10\.', lines[i])]
    assert len(hs) == 1, hs
    hs = hs[0]
    m_h = re.match(r'sample_d_indexable\(texture2d\)\S* r(\d+)\.([xyzw]), v(\d+)\.xyxx, t10\.', lines[hs])
    lp = next(i for i in range(hs, end) if lines[i] == 'loop')
    assert re.fullmatch(r'ge r\d+\.x, r\d+\.\w, r\d+\.\w', lines[lp + 1]) and lines[lp + 2].startswith('breakc_nz')
    return dict(lt=p, lt_dst=(int(m_lt.group(1)), m_lt.group(2)), smul=smul, smul_r=int(m_s.group(1)),
                nline=nl, nz=(int(m_n.group(1)), m_n.group(2)), nv=int(m_n.group(3)),
                hs=hs, h0=(int(m_h.group(1)), m_h.group(2)), uv=int(m_h.group(3)), loop=lp)


def patch(blob, a):
    text = ps.disassemble(blob).replace('\0', '')
    lines = ps.code_lines(text)
    P = plan(lines)
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    si = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[si][1])
    ci = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(ci) == len(lines)
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    t = I[ti][1][1]
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], t + 1])
    uv = P['uv']
    ins = {}            # code-line index -> list of instructions inserted BEFORE / AFTER it
    rep = {}            # code-line index -> replacement instruction

    def before(i, xs): ins.setdefault(('b', i), []).extend(xs)
    def after(i, xs): ins.setdefault(('a', i), []).extend(xs)

    if a.fade:
        A, B = a.fade
        before(P['lt'], [
            I_('deriv_x', dxbc.temp_dst_mask(t, 'xy'), v_(uv, 'xyxx')),
            I_('dp2', dxbc.temp_dst(t, 0), dxbc.temp_src_swizzle(t, 'xyxx'), dxbc.temp_src_swizzle(t, 'xyxx')),
            I_('deriv_y', dxbc.temp_dst_mask(t, 'zw'), v_(uv, 'xxxy')),
            I_('dp2', dxbc.temp_dst(t, 1), dxbc.temp_src_swizzle(t, 'zwzz'), dxbc.temp_src_swizzle(t, 'zwzz')),
            I_('min', dxbc.temp_dst(t, 0), t_(t, 'x'), t_(t, 'y')),
            I_('max', dxbc.temp_dst(t, 0), t_(t, 'x'), dxbc.imm1(1e-20)),
            I_('rsq', dxbc.temp_dst(t, 0), t_(t, 'x')),
            I_('mul', dxbc.temp_dst(t, 0), t_(t, 'x'), dxbc.cb_src(0, 82, 'xxxx')),            # offPx
            I_('mad', dxbc.temp_dst(t, 0), t_(t, 'x'), dxbc.imm1(1.0 / (B - A)), dxbc.imm1(-A / (B - A)), sat=True),
            I_('mul', dxbc.temp_dst(t, 3), t_(t, 'x'), dxbc.cb_src(0, 82, 'xxxx')),            # scale * fade
        ])
        r, c = P['lt_dst']
        rep[P['lt']] = I_('lt', dxbc.temp_dst(r, C.index(c)), dxbc.imm1(0.0), t_(t, 'w'))
        s = P['smul_r']
        rep[P['smul']] = I_('mul', dxbc.temp_dst_mask(s, 'xy'), dxbc.temp_src_swizzle(s, 'xyxx'), t_(t, 'w'))
    if a.nfix:
        zr, zc = P['nz']
        after(P['nline'], [
            I_('dp3', dxbc.temp_dst(t, 0), v_(P['nv'], 'xyzx'), v_(P['nv'], 'xyzx')),
            I_('rsq', dxbc.temp_dst(t, 0), t_(t, 'x')),
            I_('mul', dxbc.temp_dst(zr, C.index(zc)), t_(zr, zc), t_(t, 'x')),
        ])
    if a.flat:
        hr, hc = P['h0']
        after(P['hs'], [
            I_('sample_l', dxbc.temp_dst(t, 2), v_(uv, 'xyxx'), T10, S10, dxbc.imm1(16.0)),   # clamps to last mip
            I_('min', dxbc.temp_dst(t, 2), t_(t, 'z'), t_(hr, hc)),
            I_('ge', dxbc.temp_dst(t, 1), t_(t, 'z'), dxbc.imm1(a.flat)),
        ])
        bc = (OP['breakc'], [OP['breakc'] | (1 << 18) | (3 << 24)] + sel1(t, 'y'))
        after(P['loop'], [bc])
    added = 0
    for i in sorted({k[1] for k in ins} | set(rep), reverse=True):
        n = ci[i]
        if i in rep:
            I[n] = rep[i]
        aft = ins.get(('a', i), [])
        bef = ins.get(('b', i), [])
        I[n + 1:n + 1] = aft
        I[n:n] = bef
        added += len(aft) + len(bef)
    ch[si] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        k = names.index(b'STAT')
        st = bytearray(ch[k][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + 1)
        ch[k] = (b'STAT', bytes(st))
    return dxbc.build(ch), dict(temp='r%d' % t, uv='v%d' % uv, added=added,
                                h0='r%d.%s' % P['h0'], N='v%d' % P['nv'])


def build(a):
    base = GAME
    if os.path.exists(STATE):
        s = json.load(open(STATE))
        if md5(GAME) == s['out_md5']:
            base = s['backup']            # rebuilding while our own build is installed: start from its base
    base_md5 = md5(base)
    h, d = ps.read_dcx(base)
    ents = ps.bnd3_entries(d)
    new, rep = {}, {}
    for j, e in enumerate(ents):
        blob = d[e[2]:e[2] + e[1]]
        txt = ps.disassemble(blob).replace('\0', '')
        if not re.search(r'gFC_ParallaxParams;\s*// Offset:\s*\d+ Size:\s*\d+\s*\n', txt):
            continue
        new[j], rep[e[6].split('\\')[-1]] = patch(blob, a)
    assert len(new) == 18, len(new)
    tag = 'pomperf' + ('' if a.fade == [0.5, 1.5] and a.flat == 0.98 and a.nfix else
                       '_f%s_t%s_n%d' % ('-'.join('%g' % x for x in a.fade) if a.fade else 'off',
                                         a.flat or 'off', a.nfix))
    out = os.path.join(VAR, '%s_%s.dcx' % (base_md5[:8], tag))
    open(out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    bak = os.path.join(VAR, 'pre_pomperf_%s.dcx' % base_md5[:8])
    if not os.path.exists(bak):
        shutil.copy2(base, bak)
    st = dict(base_md5=base_md5, backup=bak, out=out, out_md5=md5(out),
              fade=a.fade, flat=a.flat, nfix=a.nfix, programs=rep)
    json.dump(st, open(STATE, 'w'), indent=1)
    print('patched 18 programs on base %s -> %s (%s)' % (base_md5[:8], out, st['out_md5'][:8]))


def install(_):
    s = json.load(open(STATE))
    cur = md5(GAME)
    if cur == s['out_md5']:
        print('already installed'); return
    if cur != s['base_md5']:
        sys.exit('installed bundle %s is not the build base %s; rebuild first' % (cur[:8], s['base_md5'][:8]))
    shutil.copy2(s['out'], GAME)
    assert md5(GAME) == s['out_md5']
    print('installed %s (restore with: py -3 pom_patch.py restore)' % s['out_md5'][:8])


def restore(_):
    s = json.load(open(STATE))
    cur = md5(GAME)
    if cur == s['base_md5']:
        print('already restored (%s)' % cur[:8]); return
    if cur != s['out_md5']:
        sys.exit('installed bundle %s is neither our build nor its base; not touching' % cur[:8])
    shutil.copy2(s['backup'], GAME)
    assert md5(GAME) == s['base_md5']
    print('restored %s' % s['base_md5'][:8])


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('cmd', choices=['build', 'install', 'restore'])
    ap.add_argument('--fade', type=float, nargs=2, default=[0.5, 1.5], metavar=('A', 'B'),
                    help='fade POM out as its max offset drops from B to A pixels')
    ap.add_argument('--no-fade', dest='fade', action='store_const', const=None)
    ap.add_argument('--flat', type=float, default=0.98, help='skip the march when min(h0, mean depth) >= T')
    ap.add_argument('--no-flat', dest='flat', action='store_const', const=0.0)
    ap.add_argument('--no-nfix', dest='nfix', action='store_false')
    a = ap.parse_args()
    {'build': build, 'install': install, 'restore': restore}[a.cmd](a)
