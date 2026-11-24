"""Second-stage edits for DSR FLVER pixel shaders (HemEnv variants only).

--no-lightmap  (``Lit`` programs): make them behave like their non-Lit twin
    1. the lightmap sample (t6) becomes the constant 1 (lum, pow, ratio all collapse to 1)
    2. the LightMap multiplier (cb.y) after min(lightmap, shadow) is removed
    3. clustered point lights (PntS): the per-light factor lerp(lightmap.a * sunShadow) is
       forced to 1, so point lights are no longer masked by the sun shadow map
       (non-Lit programs never are). Unrolled PntSS/PntSSSS never apply it.
    The program keeps its input signature and bindings, so it still links with the Lit VS.

--sun-spec I   (programs with a shadow-map term): add a specular-only GGX lobe for the
    shadow-casting light using QLOC's own point-light BRDF:
        L    = sign * gFC_ShadowLightDir,  r = max(rough, 0.014),  a = r^2
        D    = (a / (ndh^2 (a^2-1) + 1))^2 / pi         Vis = 0.25 / G1(ndl) G1(ndv), k = a/2
        F    = F0 (1-s) + F90 s,  s = 2^((-5.55473 vdh - 6.98316) vdh)
        out += D Vis F * ndl * pi * vis * color * I,    vis = 1 - shadowAmount * shadowFade
    Inputs come from the probe IBL code every HemEnv program has (F0/F90 from the DFG term,
    roughness from the DFG lookup, N from the diffuse-cube sample, V from the reflect), and
    the result is added to the linear colour right before its gamma encode. Diffuse is not
    added: the probe diffuse already carries the sun and the shadow term already masks it.

Every captured register is checked for writes between where it is captured and where it is
used; anything ambiguous leaves the program alone and is reported.
"""
import re, struct
import dxbc

OP_MOV, OP_RSQ, OP_EXP, OP_DIV, OP_MAX = 0x36, 0x44, 0x19, 0x0E, 0x34
A, M, DP3, ADD = dxbc.OP_MAD, dxbc.OP_MUL, dxbc.OP_DP3, dxbc.OP_ADD
X = 'xyzw'


def _reg(s):
    m = re.match(r'r(\d+)\.(\w+)$', s)
    return int(m.group(1)), m.group(2)


def _writes(line):
    m = re.match(r'(?!if_|breakc|retc|discard|switch|case)\S+ (r\d+)\.([xyzw]+)', line)
    return (m.group(1), set(m.group(2))) if m else (None, set())


def _clobbered(lines, a, b, reg, comps):
    """Any write to reg.comps in lines[a+1 .. b-1] (exclusive both ends, either order)."""
    lo, hi = min(a, b), max(a, b)
    for j in range(lo + 1, hi):
        r, c = _writes(lines[j])
        if r == 'r%d' % reg and c & set(comps):
            return True
    return False


def _depth_at(lines, idx):
    d = 0
    for s in lines[:idx]:
        if s.startswith(('if_', 'loop', 'switch')):
            d += 1
        elif s.startswith(('endif', 'endloop', 'endswitch')):
            d -= 1
    return d


def _comps(sw, n=3):
    return set(sw[:n])


# ------------------------------------------------------------------ lightmap bypass
def plan_no_lightmap(lines):
    """-> list of (line index, action, data), [] if the program has no lightmap. Raises LookupError."""
    samp = [i for i, s in enumerate(lines)
            if re.match(r'sample\w*\(texture2d\)\S* r\d+\.\w+, v\d+\.\w+, t6\.\w+, s6$', s)]
    other = [s for s in lines if 't6.' in s and not re.search(r'\(texture2d\)\S* r\d+\.\w+, (v\d+\.\w+|l\([^)]*\)), t6\.', s)]
    if other:
        raise LookupError('t6 read but not as lightmap sample')
    if not samp:
        return []  # magenta stub: no lightmap code
    if len(samp) != 1:
        raise LookupError('lightmap sample count %d' % len(samp))
    si = samp[0]
    reg, mask = _reg(lines[si].split(' ')[1].rstrip(','))
    rn = 'r%d' % reg
    edits = [(si, 'const1', (reg, mask))]
    # LightMap pow (cb.z) right after the sample names the cb register; its .y is the multiplier
    k = None
    for j in range(si + 1, min(si + 8, len(lines))):
        m = re.match(r'mul r\d+\.\w+, r\d+\.\w+, cb0\[(\d+)\]\.z+$', lines[j])
        if m:
            k = m.group(1); break
    if k is None:
        raise LookupError('no lightmap pow')
    mi = None
    for j in range(si + 1, len(lines)):
        if re.match(r'mul (r\d+)\.xyz, \1\.xyzx, cb0\[%s\]\.yyyy$' % k, lines[j]):
            mi = (j, 'delete', None); break
        m = re.match(r'mov (r\d+)\.(\w), cb0\[%s\]\.y$' % k, lines[j])
        if m:
            mi = (j, 'one', (int(m.group(1)[1:]), m.group(2))); break
    if mi is None:
        raise LookupError('no lightmap multiplier')
    edits.append(mi)
    # clustered point lights:  ld_structured rP.c, rP.c, l(32), t18.xxxx ; mad rP.c, rP.c, a, b
    factors = []
    for j in range(len(lines) - 1):
        m = re.match(r'ld_structured.* (r\d+)\.(\w), \1\.\2, l\(32\), t18\.xxxx$', lines[j])
        if m:
            if not re.match(r'mad %s\.%s, %s\.%s, r\d+\.\w, r\d+\.\w$' % ((m.group(1), m.group(2)) * 2), lines[j + 1]):
                raise LookupError('point-light factor not followed by its lerp')
            factors.append((j + 1, _reg('%s.%s' % (m.group(1), m.group(2)))))
    if any('t18.' in s for s in lines) and not factors:
        raise LookupError('clustered lights without a factor')
    for idx, rc in factors:
        edits.append((idx, 'one', rc))
    return edits


# ------------------------------------------------------------------ sun lobe
def plan_sun(lines, text):
    cap = {}
    # DFG:  sample_l rD.xy, rR.xyxx, t9, s9, l(0) ; mul rD.y, rF90.c, rD.y ; mad rO.xyz, rF0.xyzx, rD.xxxx, rD.yyyy
    pat = r'sample_l\S* (r\d+)\.([xyzw]{2}), (r\d+)\.([xyzw])[xyzw]{3}, t9\.([xyzw]{4}), s9, l\(0\.000000\)$'
    dfg = [i for i, s in enumerate(lines) if re.match(pat, s)]
    if len(dfg) != 1:
        raise LookupError('DFG lookups: %d' % len(dfg))
    i = dfg[0]
    m = re.match(pat, lines[i])
    rd, dmask, rr, rc, rsw = m.group(1), m.group(2), int(m.group(3)[1:]), m.group(4), m.group(5)
    chan = {X[X.index(c)]: rsw[X.index(c)] for c in dmask}   # dest comp -> texture channel
    dx = [c for c in dmask if chan[c] == 'x']
    dy = [c for c in dmask if chan[c] == 'y']
    if len(dx) != 1 or len(dy) != 1:
        raise LookupError('DFG swizzle')
    dx, dy = dx[0], dy[0]
    m1 = re.match(r'mul (r\d+)\.(\w), (r\d+)\.(\w), (r\d+)\.(\w)$', lines[i + 1])
    if not m1:
        raise LookupError('DFG combine shape')
    ops = [(m1.group(3), m1.group(4)), (m1.group(5), m1.group(6))]
    if (rd, dy) not in ops:
        raise LookupError('DFG combine shape')
    f90 = ops[1] if ops[0] == (rd, dy) else ops[0]
    m2 = re.match(r'mad r\d+\.xyz, (r\d+)\.(\w{4}), %s\.%s{4}, %s\.%s{4}$' % (rd, dx, m1.group(1), m1.group(2)), lines[i + 2])
    if not m2:
        raise LookupError('DFG combine shape')
    m1 = re.match(r'(r\d+)\.(\w)', '%s.%s' % f90)
    at = i + 2  # compute the lobe right after this line
    cap['rough'] = (rr, rc)
    cap['F90'] = (int(m1.group(1)[1:]), m1.group(2))
    cap['F0'] = (int(m2.group(1)[1:]), m2.group(2))
    if _depth_at(lines, at) != 0:
        raise LookupError('DFG is conditional')
    for key, comps in (('rough', rc), ('F90', cap['F90'][1]), ('F0', cap['F0'][1][:3])):
        if _clobbered(lines, i, at + 1, cap[key][0], comps):  # lines i+1 .. at (DFG combine itself)
            raise LookupError('%s clobbered by DFG combine' % key)
    # N: the diffuse probe sample  sample_l(texturecube) rX, rN.xyzx, t11, s11, l(0)
    ns = [(j, re.search(r', (r\d+)\.(\w{4}), t11', s)) for j, s in enumerate(lines)
          if re.match(r'sample_l\S*\(texturecube\)\S* r\d+\.\w+, r\d+\.\w{4}, t11\.\w+, s11, l\(0\.000000\)$', s)]
    if not ns:
        raise LookupError('no diffuse cube sample')
    if len({(m.group(1), m.group(2)) for _, m in ns}) != 1:
        raise LookupError('diffuse cube samples disagree on N')
    nreg, nsw = int(ns[0][1].group(1)[1:]), ns[0][1].group(2)
    cap['N'] = (nreg, nsw)
    for nj, _ in ns:
        if _clobbered(lines, nj, at + 1, nreg, _comps(nsw)):
            raise LookupError('N clobbered between use and lobe')
    # V = normalize(TEXCOORD3) (eye - position; the shaders' own reflect uses it this way)
    sig = text[text.index('// Input signature'):text.index('// Output signature')]
    m = re.search(r'^// TEXCOORD\s+3\s+\w+\s+(\d+)\s+NONE\s+float\s+xyz', sig, re.M)
    if not m or not re.search(r'^dcl_input_ps \w+ v%s\.xyz' % m.group(1), text, re.M):
        raise LookupError('no TEXCOORD3 eye vector')
    cap['Vin'] = int(m.group(1))
    vuse = [j for j, s in enumerate(lines) if re.match(r'div r\d+\.\w+, v%d\.\w+, r\d+\.\w{4}$' % cap['Vin'], s)]
    if not vuse:
        raise LookupError('TEXCOORD3 not used as eye vector')
    # shadow:  mul rC.xyz, rF.ffff, cb0[k].xyzx ; mad rC.xyz, -rC.xyzx, rS.ssss, l(1,1,1,0)
    sh = None
    for j in range(len(lines) - 1):
        m = re.match(r'mul (r\d+)\.xyz, (r\d+)\.(\w)\3\3\3, cb0\[\d+\]\.xyzx$', lines[j])
        if m and j + 1 < len(lines):
            mm = re.match(r'mad %s\.xyz, -%s\.xyzx, (r\d+)\.(\w)\2\2\2, l\(1\.000000, 1\.000000, 1\.000000, 0\.000000\)$'
                          % (m.group(1), m.group(1)), lines[j + 1])
            if mm:
                sh = (j + 1, (int(m.group(2)[1:]), m.group(3)), (int(mm.group(1)[1:]), mm.group(2)))
    if sh is None:
        raise LookupError('no shadow term')
    if _depth_at(lines, sh[0]) != 0:
        raise LookupError('shadow term is conditional')
    lobe_at = max(at, sh[0])
    if lobe_at > at:  # IBL inputs must survive until the shadow term
        for key in ('rough', 'F0', 'N'):
            reg, swz = cap[key]
            if _clobbered(lines, at, lobe_at + 1, reg, swz if len(swz) == 1 else _comps(swz)):
                raise LookupError('%s clobbered before shadow term' % key)
    # gFC_ShadowLightDir:  dp3 rA.c, cb0[S].xyzx, rN.xyzx ; add rA.c, rA.c, cb0[B].x
    S = set()
    for j in range(len(lines) - 1):
        m = re.match(r'dp3 (r\d+)\.(\w), cb0\[(\d+)\]\.xyzx, r\d+\.xyzx$', lines[j])
        if m and re.match(r'add %s\.%s, %s\.%s, cb0\[\d+\]\.x$' % ((m.group(1), m.group(2)) * 2), lines[j + 1]):
            S.add(int(m.group(3)))
    if len(S) != 1:
        raise LookupError('shadow light dir candidates %s' % sorted(S))
    S = S.pop()
    named = re.search(r'float4 gFC_ShadowLightDir;\s*// Offset:\s*(\d+)', text)
    if named and int(named.group(1)) // 16 != S:
        raise LookupError('ShadowLightDir index mismatch')
    # final linear colour:  log rD.m, |rS.sw| ; mul rD.m, rD.sw, l(.. 0.454545 ..)  -> add the lobe to rS
    fin = None
    for j in range(lobe_at + 1, len(lines) - 1):
        m = re.match(r'log (r\d+)\.([xyzw]{3}), \|(r\d+)\.([xyzw]{4})\|$', lines[j])
        if m and re.match(r'mul %s\.%s, %s\.\w{4}, l\([0-9., ]*0\.454545' % (m.group(1), m.group(2), m.group(1)), lines[j + 1]):
            used = ''.join(m.group(4)[X.index(c)] for c in m.group(2))   # source comps feeding the encode
            if len(set(used)) == 3:
                fin = (j, int(m.group(3)[1:]), used)
            break
    if fin is None:
        raise LookupError('no gamma encode after IBL')
    if _depth_at(lines, fin[0]) != 0:
        raise LookupError('gamma encode is conditional')
    return dict(cap=cap, at=lobe_at, shadow=sh, S=S, fin=fin)


# ------------------------------------------------------------------ apply
def _src(reg_sw):
    reg, sw = reg_sw
    return dxbc.temp_src_replicate(reg, X.index(sw)) if len(sw) == 1 else dxbc.temp_src_swizzle(reg, sw)


def _lobe(plan, sun, T, U, W, R):
    c = plan['cap']
    r, d1 = dxbc.temp_src_replicate, dxbc.temp_dst
    sw = lambda reg: dxbc.temp_src_swizzle(reg, 'xyzx')
    N, F0 = _src(c['N']), _src(c['F0'])
    F90 = r(W, 2)
    V = sw(R)
    vin = [0x00000002 | (1 << 2) | (0b00100100 << 4) | (1 << 12) | (1 << 20), c['Vin']]  # v#.xyzx
    sg, col, k = float(sun['sign']), sun['color'], float(sun['intensity'])
    return [
        # U.w = alpha = max(rough, 0.014)^2   (kept in W.y: U is scratch)
        dxbc.instr(OP_MOV, dxbc.temp_dst_mask(R, 'xyz'), vin),
        dxbc.instr(DP3, d1(R, 3), sw(R), sw(R)),
        dxbc.instr(OP_RSQ, d1(R, 3), r(R, 3)),
        dxbc.instr(M, dxbc.temp_dst_mask(R, 'xyz'), sw(R), r(R, 3)),                 # V
        dxbc.instr(DP3, d1(W, 2), F0, dxbc.imm4(0.33, 0.33, 0.33, 0.0)),
        dxbc.instr(M, d1(W, 2), r(W, 2), dxbc.imm1(50.0), sat=True),                 # F90
        dxbc.instr(OP_MAX, d1(W, 1), _src(c['rough']), dxbc.imm1(0.014)),
        dxbc.instr(M, d1(W, 1), r(W, 1), r(W, 1)),
        dxbc.instr(M, dxbc.temp_dst_mask(T, 'xyz'), dxbc.cb_src(0, plan['S'], 'xyzx'), dxbc.imm4(sg, sg, sg, 0.0)),
        dxbc.instr(DP3, d1(T, 3), sw(T), sw(T)),
        dxbc.instr(OP_RSQ, d1(T, 3), r(T, 3)),
        dxbc.instr(M, dxbc.temp_dst_mask(T, 'xyz'), sw(T), r(T, 3)),                 # L
        dxbc.instr(ADD, dxbc.temp_dst_mask(U, 'xyz'), V, sw(T)),
        dxbc.instr(DP3, d1(U, 3), sw(U), sw(U)),
        dxbc.instr(OP_RSQ, d1(U, 3), r(U, 3)),
        dxbc.instr(M, dxbc.temp_dst_mask(U, 'xyz'), sw(U), r(U, 3)),                 # H
        dxbc.instr(DP3, d1(T, 3), N, sw(T), sat=True),                               # ndl
        dxbc.instr(DP3, d1(T, 0), N, sw(U), sat=True),                               # ndh
        dxbc.instr(DP3, d1(T, 1), V, sw(U), sat=True),                               # vdh
        dxbc.instr(DP3, d1(T, 2), N, V, sat=True),                                   # ndv
        dxbc.instr(M, d1(U, 0), r(W, 1), r(W, 1)),
        dxbc.instr(ADD, d1(U, 0), r(U, 0), dxbc.imm1(-1.0)),                          # a^2 - 1
        dxbc.instr(M, d1(U, 1), r(T, 0), r(T, 0)),
        dxbc.instr(A, d1(U, 1), r(U, 1), r(U, 0), dxbc.imm1(1.0)),
        dxbc.instr(OP_DIV, d1(U, 1), r(W, 1), r(U, 1)),
        dxbc.instr(M, d1(U, 1), r(U, 1), r(U, 1)),                                    # D * pi
        dxbc.instr(A, d1(U, 2), r(W, 1), dxbc.imm1(-0.5), dxbc.imm1(1.0)),            # 1 - k
        dxbc.instr(M, d1(U, 3), r(W, 1), dxbc.imm1(0.5)),                             # k
        dxbc.instr(A, d1(U, 0), r(T, 3), r(U, 2), r(U, 3)),
        dxbc.instr(A, d1(U, 2), r(T, 2), r(U, 2), r(U, 3)),
        dxbc.instr(M, d1(U, 0), r(U, 0), r(U, 2)),
        dxbc.instr(OP_DIV, d1(U, 0), dxbc.imm1(0.25), r(U, 0)),                       # Vis
        dxbc.instr(M, d1(U, 0), r(U, 0), r(U, 1)),
        dxbc.instr(M, d1(U, 0), r(U, 0), r(T, 3)),                                    # * ndl
        dxbc.instr(M, d1(U, 0), r(U, 0), r(W, 0)),                                    # * shadow vis
        dxbc.instr(A, d1(U, 1), r(T, 1), dxbc.imm1(-5.55473), dxbc.imm1(-6.98316)),
        dxbc.instr(M, d1(U, 1), r(U, 1), r(T, 1)),
        dxbc.instr(OP_EXP, d1(U, 1), r(U, 1)),                                        # s
        dxbc.instr(A, d1(U, 2), r(U, 1), dxbc.imm1(-1.0), dxbc.imm1(1.0)),            # 1 - s
        dxbc.instr(M, d1(U, 1), r(U, 1), F90),                                        # F90 s
        dxbc.instr(A, dxbc.temp_dst_mask(T, 'xyz'), F0, r(U, 2), r(U, 1)),            # F
        dxbc.instr(M, dxbc.temp_dst_mask(T, 'xyz'), sw(T), r(U, 0)),
        dxbc.instr(M, dxbc.temp_dst_mask(T, 'xyz'), sw(T),
                   dxbc.imm4(col[0] * k, col[1] * k, col[2] * k, 0.0)),               # T.xyz = sun spec
    ]


def apply(blob, name, lines, text, no_lightmap=False, sun=None):
    """sun: None or dict(intensity, color=(r,g,b), sign). -> (new blob or None, info)."""
    info = {}
    if '_HemEnv' not in name:
        return None, info
    lm = sun_plan = None
    if no_lightmap and re.search(r'Lit(Csd|Sdw|___)_Hem', name):
        lm = plan_no_lightmap(lines)
        if lm:
            info['no_lightmap'] = len(lm)
    if sun:
        try:
            sun_plan = plan_sun(lines, text)
            info['sun'] = {k: ('r%d.%s' % v if isinstance(v, tuple) else 'v%d' % v) for k, v in sun_plan['cap'].items()}
            info['sun']['S'] = sun_plan['S']
        except LookupError as ex:
            info['sun_skip'] = str(ex)
    if not lm and not sun_plan:
        return None, info
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    si = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[si][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    base = I[ti][1][1]
    n_temps = 4 if sun_plan else 0
    edits = []  # (code line index, 'before'|'after'|'replace'|'delete', [instrs])
    for idx, act, data in lm or []:
        if act == 'const1':
            edits.append((idx, 'replace', [dxbc.instr(OP_MOV, dxbc.temp_dst_mask(data[0], data[1]),
                                                      dxbc.imm4(1.0, 1.0, 1.0, 1.0))]))
        elif act == 'delete':
            edits.append((idx, 'delete', []))
        elif act == 'one':
            edits.append((idx, 'replace', [dxbc.instr(OP_MOV, dxbc.temp_dst(data[0], X.index(data[1])),
                                                      dxbc.imm1(1.0))]))
    if sun_plan:
        T, U, W, R = base, base + 1, base + 2, base + 3
        (fr, fc), (sr, sc) = sun_plan['shadow'][1], sun_plan['shadow'][2]
        vis = [
            dxbc.instr(M, dxbc.temp_dst(W, 0), dxbc.temp_src_replicate(fr, X.index(fc)),
                       dxbc.temp_src_replicate(sr, X.index(sc))),
            dxbc.instr(A, dxbc.temp_dst(W, 0), dxbc.temp_src_replicate(W, 0), dxbc.imm1(-1.0), dxbc.imm1(1.0), sat=True),
        ]
        lobe = _lobe(sun_plan, sun, T, U, W, R)
        if sun_plan['shadow'][0] == sun_plan['at']:
            edits.append((sun_plan['at'], 'after', vis + lobe))
        else:
            edits.append((sun_plan['shadow'][0], 'after', vis))
            edits.append((sun_plan['at'], 'after', lobe))
        fj, freg, used = sun_plan['fin']
        mask = ''.join(c for c in X if c in used)
        tsw = ''.join('xyz'[used.index(c)] if c in used else 'x' for c in X)
        edits.append((fj, 'before', [dxbc.instr(ADD, dxbc.temp_dst_mask(freg, mask),
                                                dxbc.temp_src_swizzle(freg, 'xyzw'), dxbc.temp_src_swizzle(T, tsw))]))
    added = 0
    # apply from the bottom up; at equal index 'after' edits go first so 'before' stays in front
    order = {'after': 0, 'replace': 1, 'delete': 1, 'before': 2}
    for idx, act, ins in sorted(edits, key=lambda e: (e[0], -order[e[1]]), reverse=True):
        at = code_idx[idx]
        if act == 'replace':
            I[at:at + 1] = ins; added += len(ins) - 1
        elif act == 'delete':
            del I[at]; added -= 1
        elif act == 'after':
            I[at + 1:at + 1] = ins; added += len(ins)
        else:
            I[at:at] = ins; added += len(ins)
    if n_temps:
        I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], base + n_temps])
    ch[si] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        k2 = names.index(b'STAT')
        st = bytearray(ch[k2][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + n_temps)
        ch[k2] = (b'STAT', bytes(st))
    info['added'] = added
    return dxbc.build(ch), info
