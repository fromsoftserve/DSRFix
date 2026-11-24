# Player light AO (patch_shaders.py --player-ao, 2026-11-22): the player-attached point light (it follows the camera)
# is darkened by the lit shader's own AO in corners and crevices, as the indirect light already is.
#
# The DLL (dsr_dlaa.dll rc_voxel.cpp TagPlayerLight, same IsPlayerLight rule as DisablePlayerLight: slot 0, p32 = 1,
# w != 0.2 (bonfire), < 10 m from the camera) writes into that light of lightParamBuffer (t18, stride 48):
#   byte 44: MAGIC 'PLAO', byte 40: unorm16 diffuse strength sD | unorm16 specular strength sS << 16
# from dsr_rc.ini [AO] PlayerLight / PlayerLightSpec (live). Bytes 40..47 are read by no vanilla shader; the RCLV
# shadow tagger never tags the player light. No tag (old DLL, strengths 0 / 0) = this pass changes nothing.
#
# Family A clustered loop only (gFC_ layout: HemEnv / Lerp / PntS / Parallax / Subsurf / FaceEye / Snow ...). In each
# program:
#   1. AO capture. The game's AO site `ne g, 0, cb0[90].w; if_nz g; uv = v0.xy * cb0[90].xy; S = t8.sample(uv)...`
#      gets `mov A.x, 1` before the gate and `mov A.x, S` right after the first t8 sample, so A.x = t8.R (our AO, or
#      the game's SSAO while ours is off) where the game's AO setting is on, else 1. No extra texture read.
#   2. Tag load right after the light position load (the index register is reused before the if): P.xy = bytes 40/44.
#   3. Inside the light's if block, the line that adds the diffuse and specular BRDF terms (the line right before the
#      multiply by the light colour, `mul M, colour, M`), in one of two shapes:
#        shape S: M = albedo * (1/pi) + S          (S = specular, computed in the block)
#        shape D: M = F * DV + D                   (D = albedo/pi, hoisted before the loop: loop-invariant)
#      after it, for the tagged light only (if_nz, so every other light runs the original instructions unchanged):
#        kD = 1 + sD (A - 1),  kS = 1 + sS (A - 1)
#        shape S: M = M kD + S (kS - kD)       = D kD + S kS
#        shape D: M = M kS + D (kD - kS)       = D kD + S kS
#      Everything after that line (colour, attenuation, N.L, p32, cube shadow) multiplies both terms alike.
#      Shape S with S accumulated in M itself (`mad M, albedo, 1/pi, M`, the *Sdw / non-Lit programs, info 'Sc'):
#      S is copied to a scratch register right before the mad.
# Bundle 2026-11-22 (all flags of the installed 38d03b79 + --player-ao): 594 of the 642 t18 programs (D 147, S 191,
# Sc 256); skipped: 30 Sfx without a matched loop, 18 Sfx without the game AO read. Family B (cbuffer lights
# cb0[112..119] in PntSS / PntSSSS) is not covered: nothing tells which of those lights is the player light.
# Programs without the AO site (the Sfx programs: no t8) or with another shape are skipped (info says why).
import re
import struct

import dxbc
import pointshadow_patch as psp

MAGIC = 0x4F414C50  # 'PLAO' (rc_voxel.h kPlayerAoMagic)
OP_ADD, OP_AND, OP_IEQ, OP_IF, OP_ENDIF = 0x00, 0x01, 0x20, 0x1F, 0x15
OP_MAD, OP_MOV, OP_MUL, OP_USHR, OP_UTOF = 0x32, 0x36, 0x38, 0x55, 0x56
OP_LD_STRUCTURED = 0xA7
TEST_NONZERO = 1 << 18
_t, _ts, _tr = dxbc.temp_dst_mask, dxbc.temp_src_swizzle, dxbc.temp_src_replicate

_OPEN = ('if_', 'loop', 'switch')
_CLOSE = ('endif', 'endloop', 'endswitch')


def _depths(lines):
    out, d = [], 0
    for l in lines:
        if l.startswith(_CLOSE):
            d -= 1
        out.append(d)
        if l.startswith(_OPEN):
            d += 1
    return out  # depth of each line itself (an if / endif line has the depth of the enclosing block)


def _writes(l):
    m = re.match(r'[a-z_0-9]+(?:\([^)]*\))* r(\d+)\.([xyzw]+)', l)
    return (int(m.group(1)), m.group(2)) if m else None


def _clobbers(l, reg, comps):
    w = _writes(l)
    return bool(w) and w[0] == reg and bool(set(w[1]) & set(comps))


def ao_site(lines, dep):
    """(gate_ne_line, sample_line, dst reg, dst comp) of the game's t8 AO read, or (None, reason)."""
    for i in range(len(lines) - 3):
        m = re.match(r'ne r(\d+)\.([xyzw]), l\(0\.000000\), cb0\[90\]\.w$', lines[i])
        if not m or lines[i + 1] != 'if_nz r%s.%s' % m.groups():
            continue
        for j in range(i + 2, min(i + 6, len(lines))):
            # the game's own AO read (its UV may be computed earlier, e.g. Snow); t8.R must land in the dst component
            ms = re.match(r'sample\S* r(\d+)\.([xyzw]), r\d+\.[xyzw]{4}, t8\.([xyzw]{4}), s\d+(, .*)?$', lines[j])
            if ms:
                if ms.group(3)['xyzw'.index(ms.group(2))] != 'x':
                    return None, 't8 sample does not return R'
                return dict(ne=i, sample=j, S=int(ms.group(1)), sc=ms.group(2), depth=dep[i]), None
        return None, 'no t8 sample after the AO gate'
    return None, 'no AO gate (cb0[90].w) / t8 read'


def _loop_start(lines, dep, i):
    for j in range(i, -1, -1):
        if lines[j].startswith('loop') and dep[j] < dep[i]:
            return j
    return None


def combine_site(lines, dep, p):
    """The diffuse + specular add in the light block: dict or (None, reason)."""
    end = None
    for j in range(p['if_i'] + 1, len(lines)):
        if dep[j] == dep[p['if_i']] and lines[j].startswith(('endif', 'else')):
            end = j
            break
    if end is None:
        return None, 'light block end'
    R = p['R']
    hits = []
    for j in range(p['if_i'] + 1, end):
        if dep[j] != dep[p['if_i']] + 1:
            continue
        # the light colour multiply: mul N.mask, R.s, X.s (either order); the combine is the line before, dst X
        m = (re.match(r'mul r\d+\.[xyzw]{3}, r%d\.[xyzw]{4}, r(\d+)\.[xyzw]{4}$' % R, lines[j]) or
             re.match(r'mul r\d+\.[xyzw]{3}, r(\d+)\.[xyzw]{4}, r%d\.[xyzw]{4}$' % R, lines[j]))
        if m and int(m.group(1)) != R and re.match(r'mad r%s\.' % m.group(1), lines[j - 1]):
            hits.append((j, int(m.group(1))))
    if len(hits) != 1:
        return None, '%d light colour multiplies' % len(hits)
    j, M = hits[0]
    c = j - 1
    # operands may be literals with internal ', ': match operand by operand
    mm = re.match(r'mad r%d\.([xyzw]{3}), (r\d+\.[xyzw]{4}|l\([^)]*\)), (r\d+\.[xyzw]{4}|l\([^)]*\)), r(\d+)\.([xyzw]{4})$'
                  % M, lines[c])
    if not mm or dep[c] != dep[j]:
        return None, 'no diffuse+specular mad before the colour multiply'
    mask, a, b, C, csw = mm.group(1), mm.group(2), mm.group(3), int(mm.group(4)), mm.group(5)
    ccomps = set(csw['xyzw'.index(k)] for k in mask)
    lit = [o for o in (a, b) if o.startswith('l(')]
    loop_i = _loop_start(lines, dep, p['if_i'])
    if loop_i is None:
        return None, 'no enclosing loop'
    if lit:
        vals = [float(x) for x in lit[0][2:-1].split(',')]
        if not all(abs(vals['xyzw'.index(k)] - 0.318310) < 1e-6 for k in mask):
            return None, 'literal is not 1/pi'
        # S: written in the block before the mad
        if not any(_clobbers(lines[k], C, ccomps) for k in range(p['if_i'] + 1, c)):
            return None, 'shape S: specular not computed in the block'
        shape = 'S'
    else:
        endl = next((k for k in range(loop_i + 1, len(lines)) if lines[k].startswith('endloop') and dep[k] == dep[loop_i]),
                    None)
        if endl is None or any(_clobbers(lines[k], C, ccomps) for k in range(loop_i + 1, endl)):
            return None, 'shape D: diffuse addend written in the loop'
        if C == M:
            return None, 'shape D: addend is the destination register'
        shape = 'D'
    # shape S with M == C (spec accumulated in place): the spec is copied to a scratch register before the mad
    return dict(line=c, M=M, mask=mask, C=C, csw=csw, shape=shape, loop=loop_i, copy=C == M), None


def apply(blob, lines):
    """Returns (new_blob, info) or (None, reason)."""
    plans = psp._plan(lines)
    if not plans:
        return None, 'no light loop matched'
    dep = _depths(lines)
    ao, why = ao_site(lines, dep)
    if ao is None:
        return None, why
    combos = []
    for p in plans:
        cs, why = combine_site(lines, dep, p)
        if cs is None:
            return None, why
        if cs['loop'] is None or ao['sample'] > cs['loop'] or ao['depth'] > dep[cs['loop']]:
            return None, 'AO site not before the light loop at its level'
        combos.append((p, cs))
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    A = I[ti][1][1]
    P, Q, Xs = A + 1, A + 2, A + 3
    ntemps = 4 if any(cs['copy'] for _, cs in combos) else 3
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], A + ntemps])
    edits = []  # (code line, before?, instructions); applied from the bottom up
    for p, cs in combos:
        head, rest = psp._ld_template(I, code_idx, p['ld_i'])
        ld = list(head) + _t(P, 'xy') + rest[2:4] + [0x00004001, 40] + [(rest[6] & ~(0xFF << 4)) | (0x04 << 4), rest[7]]
        ld[0] = (ld[0] & ~(0x7F << 24)) | (len(ld) << 24)
        edits.append((p['ld_i'], False, [(OP_LD_STRUCTURED, ld)]))
        M, mask, C, csw = cs['M'], cs['mask'], cs['C'], cs['csw']
        if cs['copy']:
            # Xs.mask = C.csw (per component exactly the mad's addend), then Xs with the identity swizzle
            edits.append((cs['line'], True, [dxbc.instr(OP_MOV, _t(Xs, mask), _ts(C, csw))]))
            C, csw = Xs, 'xyzw'
        kx, ky = ('x', 'y') if cs['shape'] == 'S' else ('y', 'x')   # M *= k[kx];  M += C * (k[ky] - k[kx])
        blk = [
            dxbc.instr(OP_IEQ, _t(P, 'y'), _tr(P, 1), psp.imm1i(MAGIC)),
            (OP_IF, [OP_IF | TEST_NONZERO | (3 << 24)] + _tr(P, 1)),
            dxbc.instr(OP_AND, _t(Q, 'x'), _tr(P, 0), psp.imm1i(0xFFFF)),
            dxbc.instr(OP_USHR, _t(Q, 'y'), _tr(P, 0), psp.imm1i(16)),
            dxbc.instr(OP_UTOF, _t(Q, 'xy'), _ts(Q, 'xyxx')),
            dxbc.instr(OP_MUL, _t(Q, 'xy'), _ts(Q, 'xyxx'), dxbc.imm4(1 / 65535.0, 1 / 65535.0, 0.0, 0.0)),
            dxbc.instr(OP_ADD, _t(Q, 'z'), _tr(A, 0), dxbc.imm1(-1.0)),
            dxbc.instr(OP_MAD, _t(Q, 'xy'), _ts(Q, 'xyxx'), _ts(Q, 'zzzz'), dxbc.imm4(1.0, 1.0, 0.0, 0.0)),
            dxbc.instr(OP_ADD, _t(Q, 'z'), _tr(Q, 'xyzw'.index(ky)), psp.temp_src_mod(Q, kx * 4, 1)),
            dxbc.instr(OP_MUL, _t(M, mask), _ts(M, 'xyzw'), _tr(Q, 'xyzw'.index(kx))),
            dxbc.instr(OP_MAD, _t(M, mask), _ts(C, csw), _tr(Q, 2), _ts(M, 'xyzw')),
            (OP_ENDIF, [OP_ENDIF | (1 << 24)]),
        ]
        edits.append((cs['line'], False, blk))
    edits.append((ao['sample'], False, [dxbc.instr(OP_MOV, _t(A, 'x'), _tr(ao['S'], 'xyzw'.index(ao['sc'])))]))
    edits.append((ao['ne'], True, [dxbc.instr(OP_MOV, _t(A, 'x'), dxbc.imm1(1.0))]))
    added = 0
    for line, before, ins in sorted(edits, key=lambda e: (-e[0], e[1])):
        at = code_idx[line] + (0 if before else 1)
        I[at:at] = ins
        added += len(ins)
    ch[shex_i] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + ntemps)
        ch[si] = (b'STAT', bytes(st))
    return dxbc.build(ch), dict(loops=len(combos), shapes=''.join(cs['shape'] + ('c' if cs['copy'] else '') for _, cs in combos),
                                temps='r%d-r%d' % (A, A + ntemps - 1), ao='t8 r%d.%s' % (ao['S'], ao['sc']))
