# Point-light cube shadows in the clustered light loop (HemEnv list A / HemEnvPntS list B).
#
# The DLL (dsr_dlaa.dll: rc_voxel.cpp tags, point_shadow.cpp cubes) writes into each light of lightParamBuffer
# (t18, stride 48):
#   byte 40: channel / cube index 0..3 (uint), byte 44: MAGIC 'RCLV'  -- bytes 40..47 are read by no vanilla shader.
# and binds a depth TextureCubeArray (4 cubes) at t19. No sampler slot is free in every lit shader (s0-s15 are all used
# somewhere), so the cube is read with the shader's own IBL cube sampler (s12, or another declared
# default-mode sampler) and compared in linear distance. Inside the loop, for a tagged light:
#   d   = P - L                    (light -> pixel, camera-relative world space)
#   z   = max(|d.x|,|d.y|,|d.z|) - BIAS          (face-axis distance)
#   D   = t19.SampleLevel(s, float4(d, channel), 0)  (stored depth, GS projection near N, far = radius R)
#   zs  = N / (1 - D/A),  A = R/(R-N)             (stored face-axis distance)
#   s   = sat((zs - z) / SOFT + 1);  s = D > 0 ? s : 1   (unbound t19 reads 0: lit)
#   contribution *= s
# With blur K > 0 (--point-shadow-blur, 2026-11-22): 8 taps at d + PCF_OFFSETS[i] * r, r = K * z (world-space radius
# growing with the distance from the light, so the angular filter width stays constant), z biased by an extra
# PCF_BIAS * r against self-shadowing of the wider kernel, s = mean of the 8 tap results.
import re
import struct

import dxbc

MAGIC = 0x564C4352  # 'RCLV' (rc_voxel.cpp kLightTagMagic)
OP_UTOF, OP_LT, OP_MOVC = 0x56, 0x31, 0x37
NEAR = 0.05
OP_MOV, OP_MAX, OP_DIV, OP_IEQ, OP_IF, OP_ENDIF = 0x36, 0x34, 0x0E, 0x20, 0x1F, 0x15
OP_SAMPLE_L = 0x48
SOFT = 0.05
OP_LD_STRUCTURED = 0xA7
OP_DCL_RESOURCE, OP_DCL_SAMPLER = 0x58, 0x5A
TEST_NONZERO = 1 << 18
T_SLOT = 19
# 8 points in the unit ball whose projections onto the xy, yz and xz planes (the cube faces) all stay spread out
# (random search, min pairwise projected distance 0.195, centroid penalty).
PCF_OFFSETS = [(-0.365, -0.206, 0.671), (0.244, 0.147, -0.495), (0.699, 0.474, -0.425), (-0.009, 0.696, 0.345),
               (-0.338, -0.84, -0.187), (0.065, -0.535, -0.214), (-0.845, 0.21, 0.213), (0.494, -0.013, 0.143)]
PCF_BIAS = 0.5


def _f(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def temp_src_mod(reg, swz, mod):
    """4-comp temp source with an operand modifier (1 neg, 2 abs, 3 -|x|)."""
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x80000000 | 0x00100002 | (1 << 2) | (sw << 4), 1 | (mod << 6), reg]


def resource_src(slot, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [2 | (1 << 2) | (sw << 4) | (7 << 12) | (1 << 20), slot]


def sampler_src(slot):
    return [(6 << 12) | (1 << 20), slot]


def imm1i(v):
    return [0x00004001, v]


def _plan(lines):
    """Find (if_line, end_mad_line, idx(reg,comp), pos_reg, radius(reg,comp), contrib_reg) for each light loop."""
    plans = []
    for i, s in enumerate(lines):
        m = re.match(r'ld_structured_indexable\(structured_buffer, stride=48\)\S* r(\d+)\.xyzw, r(\d+)\.([xyzw]), '
                     r'l\(0\), t18\.xyzw$', s)
        if not m:
            continue
        P, I, ic = int(m.group(1)), int(m.group(2)), m.group(3)
        rad = None
        add_i = if_i = None
        V, vc = None, ''
        for j in range(i + 1, min(i + 12, len(lines))):
            t = lines[j]
            mm = re.match(r'ld_structured_indexable\(structured_buffer, stride=48\)\S* r(\d+)\.xyzw, r%d\.%s, l\(16\), '
                          r't18\.xyzw$' % (I, ic), t)
            if mm:
                rad = int(mm.group(1))
                continue
            mv = re.match(r'add r(\d+)\.([xyzw]{3}), r%d\.[xyzw]{4}, -v\d+\.[xyzw]{4}$' % P, t)
            if mv and add_i is None:
                add_i, V, vc = j, int(mv.group(1)), mv.group(2)
                continue
            if t.startswith('if_nz') and add_i is not None:
                if_i = j
                break
            # P.xyz, the index and the radius register must survive to the if
            w = re.match(r'\S+ r(\d+)\.([xyzw]+)', t)
            if w and add_i is not None:
                r, comps = int(w.group(1)), w.group(2)
                if (r == V and set(comps) & set(vc)) or (r == rad and 'w' in comps):
                    break
        if rad is None or add_i is None or if_i is None:
            continue
        # the contribution accumulate at depth 0 of this if block
        depth, mad_i, end_i = 0, None, None
        for j in range(if_i + 1, len(lines)):
            t = lines[j]
            if t.startswith(('if_', 'loop', 'switch')):
                depth += 1
            elif t.startswith(('endif', 'endloop', 'endswitch')):
                if depth == 0:
                    end_i = j
                    break
                depth -= 1
            elif t.startswith('else') and depth == 0:
                break
            elif depth == 0:
                mm = re.match(r'mad (r\d+)\.xyz, r(\d+)\.([xyzw]{3})[xyzw]?, l\(3\.141593, 3\.141593, 3\.141593, '
                              r'0\.000000\), \1\.xyzx$', t)
                if mm:
                    mad_i = (j, int(mm.group(2)), mm.group(3))
        if end_i is None or mad_i is None:
            continue
        # P, I, rad must not be rewritten inside the block before our insert (we insert first, so only the
        # contribution register needs to be live at the mad -- it is by construction)
        plans.append(dict(ld_i=i, V=V, vc=vc, if_i=if_i, mad_i=mad_i[0], contrib=mad_i[1], cswz=mad_i[2], P=P, I=(I, 'xyzw'.index(ic)), R=rad))
    return plans


def _ld_template(I, code_idx, line_i):
    op, toks = I[code_idx[line_i]]
    assert op == OP_LD_STRUCTURED, hex(op)
    n_ext = 0
    while toks[n_ext] & 0x80000000:
        n_ext += 1
    head = toks[:n_ext + 1]
    rest = toks[n_ext + 1:]
    # dst temp (2), src0 temp select1 (2), src1 imm32 (2), src2 resource (2)
    assert len(rest) == 8 and rest[4] == 0x00004001 and (rest[6] >> 12) & 0xFF == 7, [hex(x) for x in rest]
    return head, rest


def _pcf_pre(T, U, W, X, Y, Pr, vc, Rr, bias, blur, S_SLOT):
    """The tagged-light block with an 8-tap filter (see the header). Result in T.z."""
    I_, r_, s_ = dxbc.instr, dxbc.temp_src_replicate, dxbc.temp_src_swizzle
    pre = [
        I_(OP_IEQ, dxbc.temp_dst(T, 1), r_(T, 1), imm1i(MAGIC)),
        (OP_IF, [OP_IF | TEST_NONZERO | (3 << 24)] + r_(T, 1)),
        I_(OP_MAX, dxbc.temp_dst(U, 0), temp_src_mod(Pr, vc[0] * 4, 2), temp_src_mod(Pr, vc[1] * 4, 2)),
        I_(OP_MAX, dxbc.temp_dst(U, 0), r_(U, 0), temp_src_mod(Pr, vc[2] * 4, 2)),
        I_(dxbc.OP_MUL, dxbc.temp_dst(U, 3), r_(U, 0), dxbc.imm1(blur)),             # r = K z
        I_(dxbc.OP_ADD, dxbc.temp_dst(U, 0), r_(U, 0), dxbc.imm1(-bias)),
        I_(dxbc.OP_MAD, dxbc.temp_dst(U, 0), r_(U, 3), dxbc.imm1(-PCF_BIAS), r_(U, 0)),
        I_(OP_MAX, dxbc.temp_dst(U, 0), r_(U, 0), dxbc.imm1(NEAR)),
        # d = P - L = -(L - P); X.w = cube index
        I_(OP_MOV, dxbc.temp_dst_mask(W, 'xyz'), temp_src_mod(Pr, vc + vc[0], 1)),
        I_(OP_UTOF, dxbc.temp_dst(X, 3), r_(T, 0)),
        # (R-N)/R
        I_(dxbc.OP_ADD, dxbc.temp_dst(U, 1), r_(Rr, 3), dxbc.imm1(-NEAR)),
        I_(OP_DIV, dxbc.temp_dst(U, 1), r_(U, 1), r_(Rr, 3)),
        I_(OP_MOV, dxbc.temp_dst(T, 1), dxbc.imm1(0.0)),
    ]
    for i, o in enumerate(PCF_OFFSETS):
        pre += [
            I_(dxbc.OP_MAD, dxbc.temp_dst_mask(X, 'xyz'), dxbc.imm4(o[0], o[1], o[2], 0.0), r_(U, 3), s_(W, 'xyzx')),
            I_(OP_SAMPLE_L, dxbc.temp_dst(U, 2), s_(X, 'xyzw'), resource_src(T_SLOT, 'xxxx'), sampler_src(S_SLOT),
               dxbc.imm1(0.0)),
        ]
        if i == 0:
            pre.append(I_(OP_LT, dxbc.temp_dst(Y, 0), dxbc.imm1(0.0), r_(U, 2)))  # unbound t19 reads 0
        pre += [
            I_(dxbc.OP_MAD, dxbc.temp_dst(U, 2), temp_src_mod(U, 'zzzz', 1), r_(U, 1), dxbc.imm1(1.0)),
            I_(OP_MAX, dxbc.temp_dst(U, 2), r_(U, 2), dxbc.imm1(1e-6)),
            I_(OP_DIV, dxbc.temp_dst(U, 2), dxbc.imm1(NEAR), r_(U, 2)),
            I_(dxbc.OP_ADD, dxbc.temp_dst(U, 2), r_(U, 2), temp_src_mod(U, 'xxxx', 1)),
            I_(dxbc.OP_MAD, dxbc.temp_dst(U, 2), r_(U, 2), dxbc.imm1(1.0 / SOFT), dxbc.imm1(1.0), sat=True),
            I_(dxbc.OP_ADD, dxbc.temp_dst(T, 1), r_(T, 1), r_(U, 2)),
        ]
    pre += [
        I_(dxbc.OP_MUL, dxbc.temp_dst(T, 2), r_(T, 1), dxbc.imm1(1.0 / len(PCF_OFFSETS))),
        I_(OP_MOVC, dxbc.temp_dst(T, 2), r_(Y, 0), r_(T, 2), dxbc.imm1(1.0)),
        (OP_ENDIF, [OP_ENDIF | (1 << 24)]),
    ]
    return pre


def apply(blob, lines, bias=0.04, blur=0.0):
    plans = _plan(lines)
    if not plans:
        return None, None
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    smp = {}
    for n, (op, toks) in enumerate(I):
        if op == OP_DCL_RESOURCE and toks[2] == T_SLOT:
            raise LookupError('t%d already declared' % T_SLOT)
        if op == OP_DCL_SAMPLER and ((toks[0] >> 11) & 0xF) == 0:
            smp[toks[2]] = n
    if not smp:
        raise LookupError('no default-mode sampler declared')
    S_SLOT = 12 if 12 in smp else sorted(smp)[0]
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    T = I[ti][1][1]
    U = T + 1
    W = T + 2
    X, Y = T + 3, T + 4
    extra = 5 if blur > 0 else 3
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], T + extra])
    added = 0
    # later insertions first so earlier indices stay valid
    for p in sorted(plans, key=lambda p: -p['if_i']):
        head, rest = _ld_template(I, code_idx, p['ld_i'])
        ld = list(head) + dxbc.temp_dst_mask(T, 'xy') + rest[2:4] + [0x00004001, 40] + \
            [(rest[6] & ~(0xFF << 4)) | (0x04 << 4), rest[7]]
        ld[0] = (ld[0] & ~(0x7F << 24)) | (len(ld) << 24)
        Pr, vc = p['V'], p['vc']
        Rr = p['R']
        # the tag load goes right after the position load: some variants reuse the index register before the if
        tag = [dxbc.instr(OP_MOV, dxbc.temp_dst(T, 2), dxbc.imm1(1.0)), (OP_LD_STRUCTURED, ld)]
        pre = [
            dxbc.instr(OP_IEQ, dxbc.temp_dst(T, 1), dxbc.temp_src_replicate(T, 1), imm1i(MAGIC)),
            (OP_IF, [OP_IF | TEST_NONZERO | (3 << 24)] + dxbc.temp_src_replicate(T, 1)),
            dxbc.instr(OP_MAX, dxbc.temp_dst(U, 0), temp_src_mod(Pr, vc[0] * 4, 2), temp_src_mod(Pr, vc[1] * 4, 2)),
            dxbc.instr(OP_MAX, dxbc.temp_dst(U, 0), dxbc.temp_src_replicate(U, 0), temp_src_mod(Pr, vc[2] * 4, 2)),
            dxbc.instr(dxbc.OP_ADD, dxbc.temp_dst(U, 0), dxbc.temp_src_replicate(U, 0), dxbc.imm1(-bias)),
            dxbc.instr(OP_MAX, dxbc.temp_dst(U, 0), dxbc.temp_src_replicate(U, 0), dxbc.imm1(NEAR)),
            # d = P - L = -(L - P): the loop register holds L - P; w = cube index
            dxbc.instr(OP_MOV, dxbc.temp_dst_mask(W, 'xyz'), temp_src_mod(Pr, vc + vc[0], 1)),
            dxbc.instr(OP_UTOF, dxbc.temp_dst(W, 3), dxbc.temp_src_replicate(T, 0)),
            dxbc.instr(OP_SAMPLE_L, dxbc.temp_dst(U, 2), dxbc.temp_src_swizzle(W, 'xyzw'), resource_src(T_SLOT, 'xxxx'),
                       sampler_src(S_SLOT), dxbc.imm1(0.0)),
            dxbc.instr(OP_LT, dxbc.temp_dst(U, 3), dxbc.imm1(0.0), dxbc.temp_src_replicate(U, 2)),
            # D/A = D * (R-N)/R ;  zs = N / max(1 - D/A, 1e-6)
            dxbc.instr(dxbc.OP_ADD, dxbc.temp_dst(U, 1), dxbc.temp_src_replicate(Rr, 3), dxbc.imm1(-NEAR)),
            dxbc.instr(OP_DIV, dxbc.temp_dst(U, 1), dxbc.temp_src_replicate(U, 1), dxbc.temp_src_replicate(Rr, 3)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(U, 2), temp_src_mod(U, 'zzzz', 1), dxbc.temp_src_replicate(U, 1),
                       dxbc.imm1(1.0)),
            dxbc.instr(OP_MAX, dxbc.temp_dst(U, 2), dxbc.temp_src_replicate(U, 2), dxbc.imm1(1e-6)),
            dxbc.instr(OP_DIV, dxbc.temp_dst(U, 2), dxbc.imm1(NEAR), dxbc.temp_src_replicate(U, 2)),
            # s = sat((zs - z) / SOFT + 1)
            dxbc.instr(dxbc.OP_ADD, dxbc.temp_dst(U, 2), dxbc.temp_src_replicate(U, 2), temp_src_mod(U, 'xxxx', 1)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(T, 2), dxbc.temp_src_replicate(U, 2), dxbc.imm1(1.0 / SOFT),
                       dxbc.imm1(1.0), sat=True),
            dxbc.instr(OP_MOVC, dxbc.temp_dst(T, 2), dxbc.temp_src_replicate(U, 3), dxbc.temp_src_replicate(T, 2),
                       dxbc.imm1(1.0)),
            (OP_ENDIF, [OP_ENDIF | (1 << 24)]),
        ]
        if blur > 0:
            pre = _pcf_pre(T, U, W, X, Y, Pr, vc, Rr, bias, blur, S_SLOT)
        C = p['contrib']
        mask = ''.join(c for c in 'xyzw' if c in p['cswz'])
        if len(mask) != 3:
            raise LookupError('contribution swizzle %s' % p['cswz'])
        post = [dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst_mask(C, mask), dxbc.temp_src_swizzle(C, 'xyzw'),
                           dxbc.temp_src_replicate(T, 2))]
        at = code_idx[p['mad_i']]
        I[at:at] = post
        at = code_idx[p['if_i']] + 1
        I[at:at] = pre
        at = code_idx[p['ld_i']] + 1
        I[at:at] = tag
        added += len(tag) + len(pre) + len(post)
    # dcl_resource_texturecubearray (float x4) t19, after the last resource declaration
    dres = [OP_DCL_RESOURCE | (10 << 11) | (4 << 24), 0x00107000, T_SLOT, 0x5555]
    last_res = max(n for n, (op, _) in enumerate(I) if op in (OP_DCL_RESOURCE, 0xA2))  # incl. structured
    I[last_res + 1:last_res + 1] = [(OP_DCL_RESOURCE, dres)]
    ch[shex_i] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + extra)
        ch[si] = (b'STAT', bytes(st))
    return dxbc.build(ch), dict(loops=len(plans), temps='r%d-r%d' % (T, T + extra - 1), sampler='s%d' % S_SLOT,
                                blur=blur)
