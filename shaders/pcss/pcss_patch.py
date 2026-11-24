# PCSS for the game's cascaded sun-shadow receivers (docs/pcss.md). Used by
# dsrr shader mod/metal_roughness_patch/patch_shaders.py --pcss (needs its dxbc.py on sys.path).
#
# What a patched program does (insert-only: every original instruction stays, in order):
#   after the shadow-coordinate divide   (`div rS.xyz|yzw, ...` right before the first of the nine sample_c taps)
#       mov  Tsc.xyz, rS.<u v ref ref>            copy, because the 9th tap overwrites sc.x / sc.y
#   after the game's 3x3 average         (`mad rP.c, rT9.c, l(0.111111), rA.c`, the 9th tap's accumulate)
#       <PcssShadow snippet from pcss.hlsl, compiled per family, registers remapped>   -> Tout.x (-1 = inactive)
#       ge   Tout.y, Tout.x, l(0)
#       movc rP.c, Tout.y, Tout.x, rP.c           inactive (cb11 unbound / no magic / outside the cascade rect):
#                                                 rP.c keeps the game's own value bit for bit
# The game then does `add facing, facing, rP.c ; min ..., 1` (some programs compute the facing term after) and the
# ShadowColor / fade / pow chain unchanged.
#
# Targets: programs whose cascade select reads `lt r, cb0[S].xyzw, v1.wwww` (S = 23 family A, 123 family B), rows
# `cb0[r + M]` (M = 40 / 140), clamp `cb0[r + C]` (C = 56 / 157) and the 9 sample_c_aoffimmi taps on t7 / s7.
# Single-cascade receivers (*_Sdw, 2026-11-22): the vertex shader writes the homogeneous shadow coordinate for one
# cascade per object (`div rS.xyz, rS.xyzx, vN.wwww` before the taps, clamp `mul r.xyzw, vN.wwww, cb0[C].xyzw` with
# C = 56 / 157 = ShadowMapClamp[0]); they get the PcssSnippetSdw entry (cascade matrix found by matching v1.xyz, static
# cb0 indices only, since these programs declare cb0 immediateIndexed). Same insert-only splice. Programs without a
# v1.xyz world-position input (the NtoA_Sdw family) are skipped.
import ctypes
import os
import re
import struct

import dxbc

HERE = os.path.dirname(os.path.abspath(__file__))
HLSL = os.path.join(HERE, 'pcss.hlsl')
CB_SLOT = 11
OP_DCL_CB, OP_DCL_RESOURCE, OP_DCL_SAMPLER, OP_DCL_INPUT_PS_SIV, OP_DCL_INPUT_PS = 0x59, 0x58, 0x5A, 0x64, 0x62
OP_MOV, OP_MOVC, OP_GE, OP_RET, OP_RETC, OP_DISCARD = 0x36, 0x37, 0x1D, 0x3E, 0x3F, 0x0D
OP_TYPE_TEMP, OP_TYPE_INPUT, OP_TYPE_OUTPUT = 0, 1, 2

# ------------------------------------------------------------------ compile
_d3dc = ctypes.WinDLL('d3dcompiler_47.dll')


class _Macro(ctypes.Structure):
    _fields_ = [('Name', ctypes.c_char_p), ('Definition', ctypes.c_char_p)]


def _blob_bytes(p):
    vt = ctypes.cast(ctypes.cast(p, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])(p)
    n = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])(p)
    data = ctypes.string_at(ptr, n)
    ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])(p)
    return data


def compile_snippet(defines, hlsl=HLSL, entry='PcssSnippet'):
    src = open(hlsl, 'rb').read()
    ms = [_Macro(k.encode(), str(v).encode()) for k, v in sorted(defines.items())] + [_Macro(None, None)]
    arr = (_Macro * len(ms))(*ms)
    code, err = ctypes.c_void_p(), ctypes.c_void_p()
    # D3DCOMPILE_OPTIMIZATION_LEVEL3 (1 << 15); D3D_COMPILE_STANDARD_FILE_INCLUDE not needed (no includes)
    hr = _d3dc.D3DCompile(src, len(src), hlsl.encode(), arr, None, entry.encode(), b'ps_5_0', 1 << 15, 0,
                          ctypes.byref(code), ctypes.byref(err))
    msg = _blob_bytes(err).decode('latin1') if err.value else ''
    if hr != 0:
        raise RuntimeError('pcss.hlsl: D3DCompile 0x%x %s' % (hr & 0xFFFFFFFF, msg))
    return _blob_bytes(code)


_cache = {}


def snippet(defines, entry='PcssSnippet'):
    """(code instructions without the final ret, temps, cb11 dcl tokens, max cb0 index, input map) for a family."""
    key = (entry,) + tuple(sorted(defines.items()))
    if key in _cache:
        return _cache[key]
    blob = compile_snippet(defines, entry=entry)
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    _, I = dxbc.split_instructions(ch[names.index(b'SHEX')][1])
    temps, cb11, cb0_size, code = 0, None, 0, []
    for op, toks in I:
        if op == dxbc.OP_DCL_TEMPS:
            temps = toks[1]
        elif op == OP_DCL_CB and toks[2] == CB_SLOT:
            cb11 = list(toks)
        elif op == OP_DCL_CB and toks[2] == 0:
            cb0_size = toks[3]
        elif op not in dxbc.DECL_OPS:
            code.append((op, list(toks)))
    assert code and code[-1][0] == OP_RET, 'snippet must end with ret'
    code = code[:-1]
    for op, _ in code:
        if op in (OP_RET, OP_RETC, OP_DISCARD):
            raise AssertionError('snippet has an early ret / discard')
    inputs = _isgn(dict(ch)[b'ISGN'])
    if entry != 'PcssSnippet':
        for op, toks in code:
            if _relative_cb(toks):
                raise AssertionError('%s: relative cb0 index (the target programs are immediateIndexed)' % entry)
    r = (code, temps, cb11, cb0_size, inputs)
    _cache[key] = r
    return r


def _isgn(data):
    """{(semantic, index): register} from an ISGN chunk."""
    n = struct.unpack('<I', data[:4])[0]
    out = {}
    for i in range(n):
        name_off, sem_idx, _sv, _ct, reg = struct.unpack('<5I', data[8 + 24 * i:28 + 24 * i])
        name = data[name_off:data.index(b'\0', name_off)].decode()
        out[(name.upper(), sem_idx)] = reg
    return out


def _relative_cb(toks):
    """True if an instruction reads cb0 with a relative (register) element index (cb11's own arrays may be indexed)."""
    p = 1
    if toks[0] & 0x80000000:
        while toks[p] & 0x80000000:
            p += 1
        p += 1
    while p < len(toks):
        tok = toks[p]
        otype = (tok >> 12) & 0xFF
        if otype == 8 and ((tok >> 20) & 3) == 2:
            q = p + 1
            if tok & 0x80000000:
                while toks[q] & 0x80000000:
                    q += 1
                q += 1
            slot_rep, elem_rep = (tok >> 22) & 7, (tok >> 25) & 7
            if slot_rep == 0 and toks[q] == 0 and elem_rep != 0:
                return True
        _, p = _remap_operand(toks, p, lambda t, i: None)
    return False


# ------------------------------------------------------------------ operand remap
def _remap_operand(t, p, rmap):
    """Re-encodes the operand at t[p]; returns (tokens, next p). rmap(type, index) -> (type, index) or None."""
    tok = t[p]
    out = [tok]
    p += 1
    if tok & 0x80000000:  # extended operand token(s)
        while True:
            out.append(t[p])
            p += 1
            if not (out[-1] & 0x80000000):
                break
    otype = (tok >> 12) & 0xFF
    ncomp = tok & 3
    if otype in (4, 5):  # immediate32 / immediate64
        n = 1 if ncomp == 1 else 4
        if otype == 5:
            n *= 2
        out += t[p:p + n]
        return out, p + n
    dims = (tok >> 20) & 3
    idx_vals = []
    for d in range(dims):
        rep = (tok >> (22 + 3 * d)) & 7
        if rep == 0:
            idx_vals.append(('imm', t[p]))
            p += 1
        elif rep == 2:
            sub, p = _remap_operand(t, p, rmap)
            idx_vals.append(('rel', sub))
        elif rep == 3:
            imm = t[p]
            p += 1
            sub, p = _remap_operand(t, p, rmap)
            idx_vals.append(('imm+rel', imm, sub))
        else:
            raise AssertionError('64-bit operand index not supported')
    if dims == 1 and idx_vals[0][0] == 'imm':
        m = rmap(otype, idx_vals[0][1])
        if m is not None:
            ntype, nidx = m
            out[0] = (tok & ~(0xFF << 12)) | (ntype << 12)
            idx_vals[0] = ('imm', nidx)
    for v in idx_vals:
        if v[0] == 'imm':
            out.append(v[1])
        elif v[0] == 'rel':
            out += v[1]
        else:
            out.append(v[1])
            out += v[2]
    return out, p


def _remap_instruction(op, toks, rmap):
    head = [toks[0]]
    p = 1
    if toks[0] & 0x80000000:  # extended opcode tokens
        while True:
            head.append(toks[p])
            p += 1
            if not (head[-1] & 0x80000000):
                break
    body = []
    while p < len(toks):
        o, p = _remap_operand(toks, p, rmap)
        body += o
    new = head + body
    assert len(new) == len(toks), 'operand re-encode changed the length'
    new[0] = (new[0] & ~(0x7F << 24)) | (len(new) << 24)
    return op, new


# ------------------------------------------------------------------ game program analysis
def plan(lines):
    """Locates the cascaded lookup in a program's code lines (patch_shaders.code_lines). LookupError if not one."""
    taps = [i for i, l in enumerate(lines) if l.startswith('sample_c')]
    if len(taps) != 9:
        raise LookupError('%d sample_c taps' % len(taps))
    first = taps[0]
    if any(b - a > 3 for a, b in zip(taps, taps[1:])):
        raise LookupError('taps not contiguous')
    m = re.match(r'sample_c_aoffimmi_indexable\(-1,-1,0\)\(texture2d\)\S* r\d+\.\w, (r\d+)\.(\w)(\w)\w\w, t7\.xxxx, s7, '
                 r'(r\d+)\.(\w)$', lines[first])
    if not m:
        raise LookupError('first tap shape')
    sreg, cu, cv, rreg, cr = m.groups()
    if rreg != sreg:
        raise LookupError('u v and ref in different registers')
    d = re.match(r'div (r\d+)\.(\w+), ', lines[first - 1])
    if not d or d.group(1) != sreg or not {cu, cv, cr} <= set(d.group(2)):
        raise LookupError('no shadow-coordinate divide before the taps')
    win = lines[max(0, first - 45):first]
    start = [re.match(r'lt r\d+\.xyzw, cb0\[(\d+)\]\.xyzw, v1\.wwww$', l) for l in win]
    start = [int(x.group(1)) for x in start if x]
    mtx = sorted({int(x.group(1)) for x in (re.search(r'^dp4 \S+, \S+, cb0\[r\d+\.\w \+ (\d+)\]', l) for l in win) if x})
    clamp = [re.search(r'^mul \S+, \S+, cb0\[r\d+\.\w \+ (\d+)\]', l) for l in win]
    clamp = {int(x.group(1)) for x in clamp if x}
    if len(start) != 1 or len(mtx) != 4 or mtx != list(range(mtx[0], mtx[0] + 4)):
        raise LookupError('not a cascaded lookup (start %s mtx %s)' % (start, mtx))
    layouts = {(23, 40): ('A', 56), (123, 140): ('B', 157)}
    if (start[0], mtx[0]) not in layouts:
        raise LookupError('unknown cb layout %s' % ((start[0], mtx[0]),))
    fam, cl = layouts[(start[0], mtx[0])]
    if cl not in clamp:
        raise LookupError('no clamp-rect read cb0[r + %d]' % cl)
    # the 9th tap's result goes into the 1/9 accumulate within a few lines; its destination holds the game's PCF
    last = taps[-1]
    t9 = re.match(r'sample_c\S* (r\d+\.\w), ', lines[last]).group(1)
    acc = None
    for k in range(last + 1, min(last + 5, len(lines))):
        e = re.match(r'mad (r\d+)\.(\w), (r\d+\.\w), l\(0\.111111\), r\d+\.\w$', lines[k])
        if e and e.group(3) == t9:
            acc = k
            break
    if acc is None:
        raise LookupError('no 3x3 accumulate after the 9th tap')
    return dict(family=fam, start=start[0], mtx=mtx[0], clamp=cl, div=first - 1, acc=acc,
                sreg=int(sreg[1:]), swz=cu + cv + cr + cr, preg=int(e.group(1)[1:]), pcomp=e.group(2))


def plan_sdw(lines):
    """Locates a single-cascade (*_Sdw) lookup: shadow coordinate from an input, clamp ShadowMapClamp[0]."""
    taps = [i for i, l in enumerate(lines) if l.startswith('sample_c')]
    if len(taps) != 9:
        raise LookupError('%d sample_c taps' % len(taps))
    first = taps[0]
    if any(b - a > 3 for a, b in zip(taps, taps[1:])):
        raise LookupError('taps not contiguous')
    m = re.match(r'sample_c_aoffimmi_indexable\(-1,-1,0\)\(texture2d\)\S* r\d+\.\w, (r\d+)\.(\w)(\w)\w\w, t7\.xxxx, s7, '
                 r'(r\d+)\.(\w)$', lines[first])
    if not m:
        raise LookupError('first tap shape')
    sreg, cu, cv, rreg, cr = m.groups()
    if rreg != sreg:
        raise LookupError('u v and ref in different registers')
    d = re.match(r'div (r\d+)\.(\w+), r\d+\.\w+, (v\d+)\.wwww$', lines[first - 1])
    if not d or d.group(1) != sreg or not {cu, cv, cr} <= set(d.group(2)):
        raise LookupError('no single-cascade shadow-coordinate divide before the taps')
    vin = d.group(3)
    win = lines[max(0, first - 45):first]
    clamp = {int(x.group(1)) for x in (re.match(r'mul r\d+\.xyzw, ' + vin + r'\.wwww, cb0\[(\d+)\]\.xyzw$', l) for l in win) if x}
    layouts = {56: ('A', 23, 40), 157: ('B', 123, 140)}
    if len(clamp) != 1 or next(iter(clamp)) not in layouts:
        raise LookupError('no ShadowMapClamp[0] read (%s)' % sorted(clamp))
    cl = next(iter(clamp))
    fam, st, mx = layouts[cl]
    last = taps[-1]
    t9 = re.match(r'sample_c\S* (r\d+\.\w), ', lines[last]).group(1)
    acc = None
    for k in range(last + 1, min(last + 5, len(lines))):
        e = re.match(r'mad (r\d+)\.(\w), (r\d+\.\w), l\(0\.111111\), r\d+\.\w$', lines[k])
        if e and e.group(3) == t9:
            acc = k
            break
    if acc is None:
        raise LookupError('no 3x3 accumulate after the 9th tap')
    return dict(family=fam, start=st, mtx=mx, clamp=cl, div=first - 1, acc=acc,
                sreg=int(sreg[1:]), swz=cu + cv + cr + cr, preg=int(e.group(1)[1:]), pcomp=e.group(2), sdw=True)


def apply(blob, lines):
    """Returns (patched blob, info). LookupError / AssertionError if the program does not qualify."""
    try:
        p = plan(lines)
    except LookupError as ex:
        if not str(ex).startswith('not a cascaded lookup'):
            raise
        try:
            p = plan_sdw(lines)
        except LookupError as ex2:
            raise LookupError('%s; single-cascade: %s' % (ex, ex2))
    sdw = p.get('sdw', False)
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX') if b'SHEX' in names else names.index(b'SHDR')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    # declarations the snippet relies on
    cb0 = [t for op, t in I if op == OP_DCL_CB and t[2] == 0]
    if not cb0 or (not sdw and not (cb0[0][0] & (1 << 11))):
        raise LookupError('cb0 not dynamicIndexed')
    if sdw and not any(op == OP_DCL_INPUT_PS and t[2] == 1 and ((t[1] >> 4) & 7) == 7 for op, t in I):
        raise LookupError('single-cascade: no v1.xyz world-position input')
    if any(op == OP_DCL_CB and t[2] == CB_SLOT for op, t in I):
        raise LookupError('cb11 already declared')
    if not any(op == OP_DCL_SAMPLER and t[2] == 7 and ((t[0] >> 11) & 0xF) == 1 for op, t in I):
        raise LookupError('s7 is not a comparison sampler')
    if not any(op == OP_DCL_RESOURCE and t[2] == 7 and ((t[0] >> 11) & 0x1F) == 3 for op, t in I):
        raise LookupError('t7 is not a texture2d')
    have_pos = any(op == OP_DCL_INPUT_PS_SIV and t[2] == 0 and t[3] == 1 for op, t in I)
    defines = dict(PCSS_START=p['start'], PCSS_MTX=p['mtx'], PCSS_CLAMP=p['clamp'],
                   PCSS_HAVE_POS=1 if have_pos else 0)
    code, stemps, cb11, cb0_need, inputs = snippet(defines, 'PcssSnippetSdw' if sdw else 'PcssSnippet')
    if cb0[0][3] < cb0_need:
        raise LookupError('cb0[%d] smaller than the snippet needs (%d)' % (cb0[0][3], cb0_need))
    # new temps: snippet r0..r(n-1) -> rT.., then Tsc, Tout
    ti = next(k for k, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    T = I[ti][1][1]
    tsc, tout = T + stemps, T + stemps + 1
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], T + stemps + 2])
    v_pos = inputs.get(('SV_POSITION', 0))
    v_wp = inputs[('TEXCOORD', 0)]
    v_sc = inputs[('TEXCOORD', 1)]

    def rmap(otype, idx):
        if otype == OP_TYPE_TEMP:
            return OP_TYPE_TEMP, T + idx
        if otype == OP_TYPE_INPUT:
            if idx == v_sc:
                return OP_TYPE_TEMP, tsc
            if idx == v_wp:
                return OP_TYPE_INPUT, 1
            if v_pos is not None and idx == v_pos:
                if not have_pos:
                    raise AssertionError('snippet reads SV_Position but the program has none')
                return OP_TYPE_INPUT, 0
            raise AssertionError('snippet input v%d not mapped' % idx)
        if otype == OP_TYPE_OUTPUT:
            assert idx == 0
            return OP_TYPE_TEMP, tout
        return None

    body = [_remap_instruction(op, t, rmap) for op, t in code]
    _t, _ts, _tr = dxbc.temp_dst_mask, dxbc.temp_src_swizzle, dxbc.temp_src_replicate
    pc = 'xyzw'.index(p['pcomp'])
    tail = [dxbc.instr(OP_GE, dxbc.temp_dst(tout, 1), _tr(tout, 0), dxbc.imm1(0.0)),
            dxbc.instr(OP_MOVC, dxbc.temp_dst(p['preg'], pc), _tr(tout, 1), _tr(tout, 0), _tr(p['preg'], pc))]
    copy = [dxbc.instr(OP_MOV, _t(tsc, 'xyz'), _ts(p['sreg'], p['swz']))]
    # insert the tail first (later position), then the copy
    at_acc = code_idx[p['acc']] + 1
    at_div = code_idx[p['div']] + 1
    I[at_acc:at_acc] = body + tail
    I[at_div:at_div] = copy
    # cb11 declaration after the last cb declaration
    last_cb = max(n for n, (op, _) in enumerate(I) if op == OP_DCL_CB)
    I.insert(last_cb + 1, (OP_DCL_CB, list(cb11)))
    added = len(body) + len(tail) + len(copy)
    ch[shex_i] = (names[shex_i], dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + stemps + 2)
        ch[si] = (b'STAT', bytes(st))
    info = dict(family=p['family'], pos=have_pos, inserted=added, temps=stemps + 2)
    if sdw:
        info['sdw'] = True
    return dxbc.build(ch), info
