# SSSR G-buffer: make the forward-lit FLVER shaders write SV_Target1 = (world normal xyz, perceptual roughness).
#
# The DLL (dsr_dlaa.dll, sssr.cpp) binds an R16G16B16A16_FLOAT target at RT1 while the main scene colour and depth
# are bound with blending off, and AMD FidelityFX SSSR 1.5 (ported to DX11) reads it as both the normal input
# (unpack mul 1, add 0) and the material input (roughness channel 3, perceptual).
#
# Vanilla lit shaders already declare o1, but only use it for the engine's debug draw:
#     switch cb0[102].x            ; gFC_DebugDraw
#       case 5: mad rD.m, rN.s, l(0.498..), l(0.498..)   ; world normal view  -> normal register rN
#       case 6: mov rX.z, l(0) ; mov rD.m, rX.s           ; roughness view    -> roughness = rX.x
#       default: mov rD.m, l(0,0,0,0)
#     endswitch
#     mov o1.xyz, rD.m ; ... ; mov o1.w, l(0)
# Both registers are live at the switch (the cases read them), so the G-buffer write goes right before the switch
# and the two original o1 writes are dropped. Debug draw modes 1-6 therefore no longer reach o1 (they never reached
# the screen in retail either). Shaders whose case 5 / 6 are constants (no bump / no spec map) get the constant
# normal (0,0,1) and roughness 1, i.e. "not glossy": SSSR falls back to the probe there.
#
# The 4-output variants (Alp / PntSS / PntSSSS) already write o1 = normal*0.5+0.5, o2 = albedo, o3 = spec map
# (x = roughness). With --sssr-mrt4 they are rewritten to the same RT1 layout.
import re
import struct

import dxbc

OP_MOV, OP_SWITCH, OP_RET, OP_MAD = 0x36, 0x4C, 0x3E, 0x32


def out_dst_mask(reg, comps):
    mask = sum(1 << 'xyzw'.index(c) for c in comps)
    return [0x00102002 | (mask << 4), reg]  # type OUTPUT (2), 1D immediate index


def _writes_temp(line):
    m = re.match(r'[a-z_0-9]+(?:\([^)]*\))*\s+r(\d+)\.([xyzw]+)', line)
    return (int(m.group(1)), m.group(2)) if m else None


def _plan_switch(lines):
    s = None
    for i, l in enumerate(lines):
        if l == 'switch cb0[102].x':
            s = i
    if s is None:
        return None
    end = next(i for i in range(s, len(lines)) if lines[i].startswith('endswitch'))
    cases, cur = {}, None
    for i in range(s + 1, end):
        l = lines[i]
        m = re.match(r'case l\((\d+)\)', l)
        if m:
            cur = int(m.group(1)); cases[cur] = []; continue
        if l.startswith('default'):
            cur = 'd'; cases[cur] = []; continue
        if cur is not None and not l.startswith('break'):
            cases[cur].append(l)
    c5, c6 = cases.get(5), cases.get(6)
    if not c5 or not c6:
        raise LookupError('debug switch without case 5/6')
    normal = None
    m = re.match(r'mad r\d+\.([xyzw]+), r(\d+)\.([xyzw]{4}), l\(([^)]*)\), l\(([^)]*)\)$', c5[0])
    if m and '0.498040' in m.group(4):
        mask, reg, swz = m.group(1), int(m.group(2)), m.group(3)
        comps = ''.join(swz['xyzw'.index(c)] for c in mask)
        if len(comps) != 3:
            raise LookupError('case 5 mask %s' % mask)
        normal = (reg, comps)
    elif not c5[0].startswith('mov r') or '0.498040' not in c5[0]:
        raise LookupError('case 5: ' + c5[0])
    rough = None
    if len(c6) == 2 and re.match(r'mov r(\d+)\.z, l\(0\)$', c6[0]):
        rx = int(re.match(r'mov r(\d+)\.z', c6[0]).group(1))
        m = re.match(r'mov r\d+\.([xyzw]+), r%d\.([xyzw]{4})$' % rx, c6[1])
        if not m:
            raise LookupError('case 6: ' + c6[1])
        rough = (rx, m.group(2)['xyzw'.index(m.group(1)[0])])
    elif not (len(c6) == 1 and c6[0].startswith('mov r') and 'l(1.000000,0,0,0)' in c6[0]):
        raise LookupError('case 6: ' + ' ; '.join(c6))
    o1 = [i for i in range(end, len(lines)) if re.match(r'mov o1\.(xyz|w), ', lines[i])]
    if len(o1) != 2 or not re.match(r'mov o1\.w, l\(0\)$', lines[o1[1]]):
        raise LookupError('final o1 writes: ' + ' ; '.join(lines[i] for i in o1))
    if any(' o1.' in lines[i] for i in range(0, s)):
        raise LookupError('o1 written before the debug switch')
    return dict(insert=s, drop=o1, normal=normal, rough=rough)


def _plan_mrt4(lines):
    """o1 = normal*0.5+0.5 (encoded, or a constant when unbumped), o3.x = roughness (or constant).

    The encoded normal is decoded in place (o1.xyz = enc*2-1) rather than chasing its source register, which the
    compiler often reuses after the encode. Roughness is taken from whatever writes o3.x, at that instruction."""
    w1 = [i for i, l in enumerate(lines) if re.search(r'\bo1\.', l)]
    w3 = [i for i, l in enumerate(lines) if re.search(r'\bo3\.', l)]
    if not w1 or not w3 or any(not re.match(r'(mov|mul|mad) o', lines[i]) for i in w1 + w3):
        raise LookupError('mrt4 output pattern')
    normal = None  # (o1 instr index, reg, 3-char swizzle, encoded?) or None = constant
    for i in w1:
        l = lines[i]
        m = re.match(r'mad o1\.xyz, r(\d+)\.([xyzw]{4}), l\(0\.500000, 0\.500000, 0\.500000, 0\.000000\), '
                     r'l\(0\.500000, 0\.500000, 0\.500000, 0\.000000\)$', l)
        if m:  # encodes straight into o1: the source register is the normal, live right here
            if normal:
                raise LookupError('mrt4 two o1.xyz writes')
            normal = (i, int(m.group(1)), m.group(2)[:3], False)
            continue
        m = re.match(r'mov o1\.xyzw?, r(\d+)\.([xyzw]{4})$', l)
        if m:
            E, eswz = int(m.group(1)), m.group(2)
            d = None
            for j in range(i - 1, -1, -1):
                wt = _writes_temp(lines[j])
                if wt and wt[0] == E and set(wt[1]) & set(eswz[:3]):
                    d = j
                    break
            if d is None or not re.match(r'mad r%d\.[xyzw]+, r\d+\.[xyzw]{4}, l\(0\.500000, 0\.500000, 0\.500000, '
                                         r'0\.500000\), l\(0\.500000, 0\.500000, 0\.500000, 0\.500000\)$' % E, lines[d]):
                raise LookupError('mrt4 o1 is not an encoded normal: %s' % (lines[d] if d is not None else None))
            if normal:
                raise LookupError('mrt4 two o1.xyz writes')
            normal = (i, E, eswz[:3], True)
        elif re.match(r'mov o1\.(xyzw|xyz|w), l\(', l) or re.match(r'mov o1\.w, r\d+\.[xyzw]$', l):
            pass
        else:
            raise LookupError('mrt4 o1 write: ' + l)
    rough = None  # (o3 instr index, reg, comp) or None = constant 1
    for i in w3:
        m = re.match(r'(mov|mul) o3\.([xyzw]+), (.*)$', lines[i])
        if not m:
            raise LookupError('mrt4 o3 write: ' + lines[i])
        op, mask, src = m.groups()
        if 'x' not in mask:
            continue
        if op == 'mul':  # mul o3.m, rM.s, l(1.0, ...) : a pass-through on .x
            mm = re.match(r'(r\d+\.[xyzw]+), l\(1\.000000,', src)
            if not mm:
                raise LookupError('mrt4 o3.x mul: ' + src)
            src = mm.group(1)
        mr = re.match(r'r(\d+)\.([xyzw]+)$', src)
        if mr:
            sw = mr.group(2)
            # source swizzle component that feeds .x: first component listed (masked moves keep order)
            rough = (i, int(mr.group(1)), sw[0] if len(sw) > 1 else sw)
        elif not src.startswith('l(1.000000'):
            raise LookupError('mrt4 o3.x source: ' + src)
    return dict(o1=w1, normal=normal, rough=rough)


GBUF = 4  # SV_Target4: a slot the game never binds (it uses at most o0..o3); the DLL binds its RT there


def _add_output_signature(body, reg):
    """OSGN: append an SV_Target<reg> float4 element, reusing the existing 'SV_Target' string."""
    cnt, unk = struct.unpack('<II', body[:8])
    elems = [list(struct.unpack('<IIIIIBBH', body[8 + 24 * i:32 + 24 * i])) for i in range(cnt)]
    strings_at = 8 + 24 * cnt
    if any(e[4] == reg for e in elems):
        raise LookupError('o%d already in the output signature' % reg)
    tmpl = next(e for e in elems if body[e[0]:e[0] + 10] == b'SV_Target\0')
    new = list(tmpl)
    new[1], new[4], new[5], new[6] = reg, reg, 0xF, 0
    elems.append(new)
    for e in elems:
        e[0] += 24
    out = struct.pack('<II', cnt + 1, unk) + b''.join(struct.pack('<IIIIIBBH', *e) for e in elems)
    return out + body[strings_at:]


def apply(blob, lines, mrt4=True):
    """Adds SV_Target4 = (world normal xyz, perceptual roughness), leaving the game's own outputs untouched.
    Returns (new_blob, info) or (None, None) when the shader is not a lit FLVER shader we understand."""
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX') if b'SHEX' in names else names.index(b'SHDR')
    osgn_i = names.index(b'OSGN')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    outs = sum(1 for op, _ in I if op == 0x65)  # dcl_output
    G = GBUF
    const_n = lambda: dxbc.instr(OP_MOV, out_dst_mask(G, 'xyz'), dxbc.imm4(0.0, 0.0, 1.0, 0.0))
    const_r = lambda: dxbc.instr(OP_MOV, out_dst_mask(G, 'w'), dxbc.imm1(1.0))
    edits = {}  # code line index -> instructions inserted right AFTER it (key -1-i: BEFORE line i)
    if outs == 2 and 'switch cb0[102].x' in lines:
        p = _plan_switch(lines)
        nx = (dxbc.instr(OP_MOV, out_dst_mask(G, 'xyz'), dxbc.temp_src_swizzle(p['normal'][0], p['normal'][1] + p['normal'][1][0]))
              if p['normal'] else const_n())
        rw = (dxbc.instr(OP_MOV, out_dst_mask(G, 'w'), dxbc.temp_src_replicate(p['rough'][0], 'xyzw'.index(p['rough'][1])))
              if p['rough'] else const_r())
        edits[-1 - p['insert']] = [nx, rw]
        info = dict(kind='switch', normal='r%d.%s' % p['normal'] if p['normal'] else 'const',
                    rough='r%d.%s' % p['rough'] if p['rough'] else 'const')
    elif outs == 4 and mrt4:
        p = _plan_mrt4(lines)
        first = p['o1'][0]
        if p['normal']:
            i, E, sw, enc = p['normal']
            if enc:
                nx = dxbc.instr(OP_MAD, out_dst_mask(G, 'xyz'), dxbc.temp_src_swizzle(E, sw + sw[0]),
                                dxbc.imm4(2.0, 2.0, 2.0, 0.0), dxbc.imm4(-1.0, -1.0, -1.0, 0.0))
            else:  # 'mad o1.xyz, rS, 0.5, 0.5': rS is the normal (o1 is written after, so rS is still live before)
                nx = dxbc.instr(OP_MOV, out_dst_mask(G, 'xyz'), dxbc.temp_src_swizzle(E, sw + sw[0]))
            edits.setdefault(-1 - i if not enc else i, []).append(nx)
        else:
            edits.setdefault(first, []).append(const_n())
        if p['rough']:
            i, M, c = p['rough']
            edits.setdefault(-1 - i, []).append(
                dxbc.instr(OP_MOV, out_dst_mask(G, 'w'), dxbc.temp_src_replicate(M, 'xyzw'.index(c))))
        else:
            edits.setdefault(first, []).append(const_r())
        info = dict(kind='mrt4', normal=('enc ' if p['normal'][3] else '') + 'r%d.%s' % p['normal'][1:3] if p['normal'] else 'const',
                    rough='r%d.%s' % p['rough'][1:] if p['rough'] else 'const')
    else:
        return None, None
    # apply from the end so earlier indices stay valid
    def pos(k):
        return (code_idx[-1 - k], 0) if k < 0 else (code_idx[k] + 1, 1)
    for k in sorted(edits, key=pos, reverse=True):
        at = pos(k)[0]
        I[at:at] = edits[k]
    last_dcl = max(n for n, (op, _) in enumerate(I) if op == 0x65)
    I.insert(last_dcl + 1, (0x65, [0x65 | (3 << 24)] + out_dst_mask(G, 'xyzw')))
    ch[shex_i] = (names[shex_i], dxbc.join_instructions(ver, I))
    ch[osgn_i] = (b'OSGN', _add_output_signature(ch[osgn_i][1], G))
    return dxbc.build(ch), info
