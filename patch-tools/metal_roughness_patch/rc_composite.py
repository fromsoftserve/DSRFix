# Split RC composites in the lit pixel shaders (dlaa-native docs/rc-merge.md, include/rc_merge.h).
#
# 1. Diffuse composite (patch_shaders.py --rc-composite, needs --sssr-gbuffer): last frame's RC diffuse replaces
#    the game's hemisphere / env-cube ambient. The DLL (src/rc_merge.cpp) binds, during the main scene pass only:
#       t25  RGBA16F  rgb = E (RC mean radiance, converted like the SSSR pack), a = last frame's view depth (0 = none)
#       t26  R16F     V   (sky visibility: fraction of RC rays that escaped every cascade)
#       cb12 c0 = (depth tolerance, blend, lit-shadow bound, 16384), c1..c4 reprojection rows, c5 NDC -> pixel,
#            c6.x = lit-shadow mask scale (0.5)
#    Fetch block at the top of the shader (new temps T, U, S):
#       c  = v1.x*M0 + v1.y*M1 + v1.z*M2 + M3       camera-relative world -> last frame's clip
#       px = (c.xy / c.w) * cb12[5].xy + cb12[5].zw   S = t25.Load(px), V = t26.Load(px).x
#       w  = (|S.a - c.w| < cb12[0].x * c.w) && cb12[0].w == 16384 ? cb12[0].y : 0
#       ok = w > 0,  k = lerp(1, V, w)
#    Only the unshadowed hemisphere ambient is composited (rule since 2026-11-20, "hemisphere only"):
#       Family A (gFC_ layout): H = lerp(cb0[8], cb0[7], n.y*0.5+0.5), later * albedo, added after the shadow multiply
#       Family B (DL_FREG layout): H = lerp(cb0[99], cb0[98], n.y*0.5+0.5), same position
#       hemisphere colour H:   H = ok ? lerp(H, E + V*H, w) : H
#    The env-diffuse cube samples (t11 / t13, family A) and the family-B cb0[187] SH-volume / env-cube term D are
#    inside the group multiplied by the shadow / lightmap factor (they carry the sunlit-zone light), so they stay
#    vanilla: V and E reach nothing but H, and a sunlit pixel's sun, specular, env diffuse and lights are untouched.
#    (The earlier rule C = C*k, D = D*k dimmed sunlit surfaces by V; kept as rc_composite.py.pre_hem_only.)
#    Programs without a hemisphere site are skipped.
#    Shade-gated env diffuse (--rc-shade-env, "rc3", 2026-11-20): the env-diffuse term is darkened by V only where
#    the sun shadow says the pixel is shaded. sigma = the game's own sun-shadow amount (the `min(facing + PCF, 1)`
#    scalar that feeds `1 - fade*cb0[22|122]*sigma`; 0 = sunlit, 1 = full shade), captured into R.w (R = 4th temp,
#    0 until the capture):
#       k' = 1 + w*sigma*(V - 1)        (k' = 1 exactly on a sunlit pixel or where ok is false)
#       Family A: each t11 / t13 env sample after the sigma capture: C = ok ? C*k' : C
#       Family B: D (copied to R.xyz at the cb0[187] endif) seeds the light accumulator ACC (`mov ACC, D`, then only
#                 `ACC += ...`); right before the final `mad out, ACC, shadow, H*albedo`: ACC = ok ? ACC + D*(k'-1) : ACC
#    A program is left at the hemisphere-only rule if sigma is not found once, comes too late, or ACC is not a pure
#    accumulator (info 'shade' says why).
#    Term ablation (DLL debug view 9, "term shares"; cb12[6].y / .z == 1 zero H / the env-diffuse samples and the
#    family-B D term, regardless of the depth match): unbound cb12 reads 0, so nothing is ablated.
#    Every select is a movc on the original register: unbound cb12 / t25 / t26 read 0, so w = 0 and the output is
#    the vanilla result bit for bit.
#    AO split (--rc-ao-split, dlaa-native docs/rc-ao-design.md P2 stage 2; family A only): the DLL's AO writes t8 =
#    (R full-range AO, G near AO within RC's c0 interval t0, B within 2 t0, 1) and RC's pack writes t26 = (V, Vfar or
#    -1, upper-level weight wl, 0) with Vfar = V / V0 (the occlusion beyond the AO's near range). Per pixel:
#       split = t26.y >= 0 && t26.w == 0 && ok && (history match, not the fill) && cb0[90].w != 0
#       (an R16F t26 of an older DLL reads w = 1: no split)
#       V := split ? Vfar : V          before k, so H and the shade-gated env diffuse use Vfar
#    At the game's AO multiply (`if cb0[90].w: S *= t8.x`, S = env*albedo + Q, Q = H*albedo):
#       near = lerp(G, B, wl), aoH = lerp(R, near, w), aoEnv = lerp(R, near, w*sigma) (R without --rc-shade-env)
#       split: S = S*aoEnv + Q*(aoH - aoEnv) and the game's AO factor = 1, else the game's code untouched
#    so the hemisphere gets near x Vfar, the env diffuse keeps R where sunlit and gets near x Vfar in shade.
#    A program is left at rc4 behaviour (V, R) if the AO site is not found exactly once (info 'ao_split' says why).
#    Family B AO (--rc-ao-b, dlaa-native docs/rc-ao-design.md P3): vanilla family B has no AO. The DLL binds its AO
#    output (RGBA8, R = full-range AO, A = 1) at t28 during the main scene pass, only on frames its AO replaced the
#    game's SSAO. Right after the hemisphere composite (so with or without RC, cb12 not needed):
#       a = t28.Load(int2(v0.xy));  H = H * (a.w != 0 ? a.x : 1)
#    Unbound t28 reads 0: the factor is 1 and H is the rc4 value bit for bit. Programs whose input signature lists
#    SV_Position at v0 without reading it get v0.xy declared and the signature's read mask set (no layout change).
#    The family-B D term (env / SH ambient, inside the shadow-multiplied accumulator) stays without AO for now.
#
# 2. Lit-shadow composite (--rc-lit-shadow, mutually exclusive with --point-shadow, which owns the same bytes):
#    the tracer tags up to 4 t18 lights with byte 44 = 'RCLV' and byte 40 = channel; the DLL binds its half-res
#    RGBA8 visibility mask at t20 and sets cb12[0].z = 1 while it is bound. In the clustered light loop:
#       tag = ld t18[light].bytes40..47;  s = 1
#       if (tag.y == 'RCLV' && cb12[0].z == 1)  s = t20.Load(int2(v0.xy * cb12[6].x))[tag.x]
#       contribution = (tag ok) ? contribution * s : contribution
#    Programs without an SV_Position input (v0.xy) are skipped.
import os
import re
import struct

import dxbc
import pointshadow_patch as psp
from sssr_composite import _in_src, _tmod, _res, _imm4i

OP_ADD, OP_AND, OP_DIV, OP_EQ, OP_FTOI, OP_IEQ, OP_LD, OP_LT = 0x00, 0x01, 0x0E, 0x18, 0x1B, 0x20, 0x2D, 0x31
OP_MAD, OP_MOV, OP_MOVC, OP_MUL, OP_IF, OP_ENDIF = 0x32, 0x36, 0x37, 0x38, 0x1F, 0x15
OP_DCL_RESOURCE, OP_DCL_CB, OP_DCL_INPUT_PS, OP_DCL_INPUT_PS_SIV = 0x58, 0x59, 0x62, 0x64
OP_LD_STRUCTURED = 0xA7
OP_GE, OP_MIN, OP_MAX, OP_NE = 0x1D, 0x33, 0x34, 0x39
TEST_NONZERO = 1 << 18
CB_SLOT, E_SLOT, V_SLOT, LS_SLOT, F_SLOT, AOB_SLOT = 12, 25, 26, 20, 27, 28
CB_SIZE = 7
CB_SIZE_FILL = 8
MAGIC = 16384.0
RCLV = 0x564c4352

_t, _ts, _tr = dxbc.temp_dst_mask, dxbc.temp_src_swizzle, dxbc.temp_src_replicate


def _cb(index, swz):
    return dxbc.cb_src(CB_SLOT, index, swz)


def _aligned(mask):
    """Swizzle that feeds xyz (in order) into the components of a 3-component destination mask."""
    al = ['x'] * 4
    for k, c in enumerate(mask):
        al['xyzw'.index(c)] = 'xyz'[k]
    return ''.join(al)


def _depth(lines, i):
    d = 0
    for l in lines[:i]:
        if l.startswith(('if_', 'loop', 'switch')):
            d += 1
        elif l.startswith(('endif', 'endloop', 'endswitch')):
            d -= 1
    return d


def _block_end(lines, i):
    """For the if at line i: (else line or None, endif line)."""
    d, els = 0, None
    for j in range(i + 1, len(lines)):
        l = lines[j]
        if l.startswith(('if_', 'loop', 'switch')):
            d += 1
        elif l.startswith(('endif', 'endloop', 'endswitch')):
            if d == 0:
                return els, j
            d -= 1
        elif l.startswith('else') and d == 0:
            els = j
    raise LookupError('unterminated if')


# ---------------------------------------------------------------- diffuse composite: anchors
def plan(lines):
    """Returns dict(hem=[(line, reg, mask)], env=[(line, reg, mask)], famb=None | (endif, D, mask, A, swz))."""
    hem = []
    for i, l in enumerate(lines):
        m = re.match(r'mad r(\d+)\.([xyzw]{3}), r(\d+)\.([xyzw])\4\4\4, r(\d+)\.[xyzw]{4}, cb(\d+)\[(\d+)\]\.[xyzw]{4}$', l)
        if not m:
            continue
        H, X, c, D, b, k = int(m.group(1)), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7)
        prev = lines[max(0, i - 3):i]
        if not any(re.match(r'add r%s\.[xyzw]+, cb%s\[\d+\]\.[xyzw]+, -cb%s\[%s\]\.[xyzw]+$' % (D, b, b, k), p) for p in prev):
            continue
        if not any(re.match(r'mad r%s\.%s, r\d+\.[xyzw], l\(0\.500000\), l\(0\.500000\)$' % (X, c), p) or
                   (re.match(r'mad r%s\.([xyzw]+), r\d+\.[xyzw]+, l\(0\.500000[^)]*\), l\(0\.500000[^)]*\)$' % X, p) and
                    c in re.match(r'mad r\d+\.([xyzw]+)', p).group(1)) for p in prev):
            continue
        hem.append((i, H, m.group(2)))
    env = []
    for i, l in enumerate(lines):
        m = re.match(r'sample(?:_l|_b|_d)?_indexable\(texturecube\)\S* r(\d+)\.([xyzw]{3}), r\d+\.\w+, t1[13]\.', l)
        if m:
            env.append((i, int(m.group(1)), m.group(2)))
    famb = None
    for i, l in enumerate(lines):
        m = re.match(r'lt r(\d+)\.([xyzw]), cb0\[187\]\.x, l\(0\.500000\)$', l)
        if not m or i + 1 >= len(lines) or lines[i + 1] != 'if_nz r%s.%s' % (m.group(1), m.group(2)):
            continue
        els, end = _block_end(lines, i + 1)
        if els is None:
            raise LookupError('cb0[187] branch without else')
        # both arms end in D = albedo * X (either operand order; X may be D itself): the albedo operand is the
        # one source, other than D, that the two multiplies share
        arms = [re.match(r'mul r(\d+)\.([xyzw]{3}), r(\d+)\.([xyzw]{4}), r(\d+)\.([xyzw]{4})$', lines[j])
                for j in (els - 1, end - 1)]
        if not all(arms) or len({(a.group(1), a.group(2)) for a in arms}) != 1:
            raise LookupError('cb0[187] arms do not end in the same albedo multiply')
        D, mask = arms[0].group(1), arms[0].group(2)
        srcs = [{(a.group(3), a.group(4)), (a.group(5), a.group(6))} for a in arms]
        common = {s for s in srcs[0] & srcs[1] if s[0] != D}
        if len(common) != 1:
            raise LookupError('cb0[187] arms do not end in the same albedo multiply')
        A, aswz = common.pop()
        famb = (end, int(D), mask, int(A), aswz)
        break
    if not famb and not hem:
        return None
    return dict(hem=hem, env=[] if famb else env, famb=famb)


def _writes(l):
    m = re.match(r'(?!if_|breakc|retc|discard|switch|case)\S+ r(\d+)\.([xyzw]+),', l)
    return (int(m.group(1)), set(m.group(2))) if m else (None, set())


def shade_plan(lines, p):
    """sigma capture site and family-B accumulator; returns (dict | None, reason)."""
    sig = []
    for i in range(1, len(lines) - 1):
        m = re.match(r'mad r(\d+)\.xyz, -r\1\.xyzx, r(\d+)\.([xyzw])\3\3\3, l\(1\.000000, 1\.000000, 1\.000000, 0\.000000\)$', lines[i])
        if not m:
            continue
        if not re.match(r'mul r%s\.xyz, r\d+\.([xyzw])\1\1\1, cb0\[1?22\]\.xyzx$' % m.group(1), lines[i - 1]):
            continue
        sig.append((i, int(m.group(2)), m.group(3)))
    if len(sig) != 1:
        return None, '%d sun-shadow sites' % len(sig)
    si = sig[0][0]
    out = dict(sig=sig[0])
    if p['famb']:
        end, D, mask = p['famb'][0], p['famb'][1], p['famb'][2]
        hl, H = p['hem'][0][0], p['hem'][0][1]
        # H * albedo may land in another register (`mul rQ.xyz, rA, rH`); the final mad adds rQ last
        Q, fin = H, None
        for j in range(hl + 1, len(lines)):
            mq = re.match(r'mul r(\d+)\.xyz, r\d+\.xyz[xyzw], r\d+\.xyz[xyzw]$', lines[j])
            if mq and re.search(r'\br%d\.' % Q, lines[j].split(',', 1)[1]):
                Q = int(mq.group(1))
                continue
            if re.match(r'mad r\d+\.xyz, r(\d+)\.xyzx, r\d+\.xyzx, r%d\.xyzx$' % Q, lines[j]):
                fin = j
                break
        if fin is None:
            return None, 'no final ambient mad'
        mf = re.match(r'mad r\d+\.xyz, r(\d+)\.xyzx, r(\d+)\.xyzx', lines[fin])
        swz = mask + mask[-1]

        def seeded(acc):
            # walk back from the final mad: ACC may only be accumulated (`add|mad ACC.xyz, ..., ACC.xyzx`) until its
            # seed, which must add D with weight 1: `mov ACC.xyz, rK` (K == D, or K last written as
            # `mad|add rK, ..., rD`) or `mad|add ACC.xyz, ..., rD`
            accum = re.compile(r'(add|mad) r%d\.xyz, .*, r%d\.xyzx$' % (acc, acc))
            init = None
            for j in range(fin - 1, end, -1):
                r, c = _writes(lines[j])
                if r != acc or not c & set('xyz'):
                    continue
                if accum.match(lines[j]):
                    continue
                init = j
                break
            if init is None:
                return 'accumulator not seeded after D'
            fold = init
            mk = re.match(r'mov r%d\.xyz, r(\d+)\.([xyzw]{3})[xyzw]$' % acc, lines[init])
            if mk:
                K, kc = int(mk.group(1)), set(mk.group(2))
                if K != D:
                    fold = next((j for j in range(init - 1, end, -1)
                                 if _writes(lines[j])[0] == K and _writes(lines[j])[1] & kc), None)
                    if fold is None or not re.match(r'(mad|add) r%d\.[xyzw]{3}, .*, r%d\.[xyzw]{4}$' % (K, D), lines[fold]):
                        return 'accumulator not seeded by D'
            elif not re.match(r'(mad|add) r%d\.xyz, .*, r%d\.[xyzw]{4}$' % (acc, D), lines[init]):
                return 'accumulator not seeded by D'
            if any(_writes(lines[j])[0] == D and _writes(lines[j])[1] & set(mask) for j in range(end + 1, fold)):
                return 'D rewritten before the accumulator seed'
            return None

        acc, err = None, None
        for cand in (int(mf.group(1)), int(mf.group(2))):   # out = ACC * shadow + Q, either operand order
            err = seeded(cand)
            if err is None:
                acc = cand
                break
        if acc is None:
            return None, err
        if not (si < fin):
            return None, 'sun shadow after the final mad'
        out.update(fin=fin, acc=acc, dsw=swz)
    else:
        env = [e for e in p['env'] if e[0] > si]
        if not env:
            return None, 'no env sample after the sun shadow'
        out.update(env=env)
    return out, None


def ao_plan(lines, p, sp):
    """The game's AO multiply (family A); returns (dict | None, reason)."""
    if p['famb'] or len(p['hem']) != 1:
        return None, 'not family A'
    t8 = [i for i, l in enumerate(lines) if re.search(r', t8\.', l)]
    if len(t8) != 1:
        return None, '%d t8 reads' % len(t8)
    i = t8[0]
    m = re.match(r'sample\S* r(\d+)\.([xyzw]), r(\d+)\.[xyzw]+, t8\.[xyzw]{4}, s\d+(, .*)?$', lines[i])
    if not m or i < 5 or i + 2 >= len(lines):
        return None, 't8 read form'
    A, ac, uv = int(m.group(1)), m.group(2), int(m.group(3))

    def ident(mask, sw):
        return all(sw['xyzw'.index(c)] == c for c in mask)

    # S *= ao on a 3-component mask (S.xyz or S.yzw ...), source swizzle the identity on those components
    mm = (re.match(r'mul r(\d+)\.([xyzw]{3}), r%d\.%s, r\1\.([xyzw]{4})$' % (A, ac * 4), lines[i + 1]) or
          re.match(r'mul r(\d+)\.([xyzw]{3}), r\1\.([xyzw]{4}), r%d\.%s$' % (A, ac * 4), lines[i + 1]))
    if not mm or not ident(mm.group(2), mm.group(3)) or lines[i + 2] != 'endif':
        return None, 'AO multiply form'
    S, smask = int(mm.group(1)), mm.group(2)
    if S == A and ac in smask:
        return None, 'AO factor inside the ambient mask'
    g = i - 1   # the UV multiply may sit before the gate
    if re.match(r'mul r%d\.[xyzw]{2}, v0\.[xyzw]{4}, cb0\[90\]\.[xyzw]{4}$' % uv, lines[g]):
        g -= 1
    mi = re.match(r'if_nz r(\d+)\.([xyzw])$', lines[g])
    if not (mi and re.match(r'ne r%s\.%s, l\(0\.000000\), cb0\[90\]\.w$' % mi.groups(), lines[g - 1])):
        return None, 'AO gate form'
    ml = g - 2
    # S = X * Y + Z on the same mask, either (Z = Q = H * albedo; X * Y the env part) or (X or Y = H; Z the env part)
    ms = re.match(r'mad r%d\.%s, (-?)r(\d+)\.([xyzw]{4}), (-?)r(\d+)\.([xyzw]{4}), r(\d+)\.([xyzw]{4})$' % (S, smask),
                  lines[ml])
    if not ms:
        return None, 'no ambient mad before the AO gate'
    # Q = H * albedo: follow `mul rN.xyz, .., rQ` from the hemisphere site (as shade_plan does for family B)
    hl, Q, qm = p['hem'][0][0], p['hem'][0][1], p['hem'][0][2]
    for j in range(hl + 1, ml):
        mq = re.match(r'mul r(\d+)\.([xyzw]{3}), r\d+\.[xyzw]{4}, r\d+\.[xyzw]{4}$', lines[j])
        if mq and re.search(r'\br%d\.' % Q, lines[j].split(',', 1)[1]):
            Q, qm = int(mq.group(1)), mq.group(2)
    al = lambda sw: ''.join(sw['xyzw'.index(c)] for c in smask)
    Z, zc = int(ms.group(7)), al(ms.group(8))
    if Q == S:
        return None, 'ambient mad writes the hemisphere register'
    if Z == Q and zc == qm:
        kind = 'add'      # K = Q (hemisphere part, factor aoH); the rest (env) aoEnv
    elif Z != Q and any(int(ms.group(r)) == Q and not ms.group(r - 1) and al(ms.group(r + 1)) == qm for r in (2, 5)):
        kind = 'env'      # K = Z (env part captured before the mad, factor aoEnv); the rest (H * albedo) aoH
    else:
        return None, 'ambient mad does not add H*albedo'
    if sp and sp['sig'][0] > ml:
        return None, 'sun shadow after the AO site'
    return dict(sample=i, mad=ml, A=A, ac=ac, S=S, smask=smask, kind=kind, K=Q if kind == 'add' else Z,
                kc=qm if kind == 'add' else zc), None


def _operand_len(toks, p):
    t = toks[p]
    n = 1 + (t >> 31)
    typ, ncomp = (t >> 12) & 0xFF, t & 3
    if typ == 4:
        n += 1 if ncomp == 1 else 4
    elif typ == 5:
        n += 2 if ncomp == 1 else 8
    for k in range((t >> 20) & 3):
        rep = (t >> (22 + 3 * k)) & 7
        if rep == 0:
            n += 1
        elif rep == 1:
            n += 2
        elif rep in (2, 3):
            n += (1 if rep == 3 else 0)
            n += _operand_len(toks, p + n)
        else:
            raise LookupError('operand index representation %d' % rep)
    return n


def _sample_xyz(ins, reg):
    """The game's t8 sample instruction, writing dst reg.xyz = t8.xyz (same coordinates, sampler, LOD)."""
    op, toks = ins
    p, ext = 1, toks[0] >> 31
    while ext:
        ext = toks[p] >> 31
        p += 1
    head, ops = toks[:p], []
    while p < len(toks):
        n = _operand_len(toks, p)
        ops.append(toks[p:p + n])
        p += n
    if p != len(toks) or len(ops) < 4 or (ops[2][0] >> 12) & 0xFF != 7 or (ops[2][0] >> 2) & 3 != 1:
        raise LookupError('t8 sample operands')
    res = list(ops[2])
    res[0] = (res[0] & ~(0xFF << 4)) | (0xE4 << 4)
    out = list(head) + _t(reg, 'xyz') + ops[1] + res + [t for o in ops[3:] for t in o]
    out[0] = (out[0] & ~(0x7F << 24)) | (len(out) << 24)
    return (op, out)


# ---------------------------------------------------------------- shared declaration helpers
def _check_free(I, slots, cb_ok, cb_size=CB_SIZE):
    for op, toks in I:
        if op in (OP_DCL_RESOURCE, 0xA1, 0xA2) and toks[2] in slots:
            raise LookupError('t%d already declared' % toks[2])
        if op == OP_DCL_CB and toks[2] == CB_SLOT and not (cb_ok and toks[3] >= cb_size):
            raise LookupError('cb%d already declared' % CB_SLOT)


def _declare(I, textures, cb_size=CB_SIZE):
    """cb12 (if missing) after the last cb declaration; texture2d float4 tN after the last resource."""
    if not any(op == OP_DCL_CB and toks[2] == CB_SLOT for op, toks in I):
        cb_tmpl = next(toks for op, toks in I if op == OP_DCL_CB)
        dcb = [cb_tmpl[0] & ~(1 << 11), cb_tmpl[1], CB_SLOT, cb_size]  # immediateIndexed
        last = max(n for n, (op, _) in enumerate(I) if op == OP_DCL_CB)
        I.insert(last + 1, (OP_DCL_CB, dcb))
    for slot in textures:
        dres = [OP_DCL_RESOURCE | (3 << 11) | (4 << 24), 0x00107000, slot, 0x5555]  # texture2d, float x4
        last = max(n for n, (op, _) in enumerate(I) if op in (OP_DCL_RESOURCE, 0xA1, 0xA2))
        I.insert(last + 1, (OP_DCL_RESOURCE, dres))


def _open(blob, lines):
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX') if b'SHEX' in names else names.index(b'SHDR')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines), (len(code_idx), len(lines))
    return ch, names, shex_i, ver, I, code_idx


def _temps(I, n):
    ti = next(k for k, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    T = I[ti][1][1]
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], T + n])
    return T


def _close(ch, names, shex_i, ver, I, added, temps):
    ch[shex_i] = (names[shex_i], dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + temps)
        ch[si] = (b'STAT', bytes(st))
    return dxbc.build(ch)


def _has_input(I, reg, mask_bits, siv=None):
    for op, toks in I:
        if op == OP_DCL_INPUT_PS and siv is None and (toks[1] >> 12) & 0xFF == 1 and toks[2] == reg and \
                (toks[1] >> 4) & mask_bits == mask_bits:
            return True
        if op == OP_DCL_INPUT_PS_SIV and siv is not None and toks[2] == reg and (toks[1] >> 4) & mask_bits == mask_bits \
                and toks[3] == siv:
            return True
    return False


def _position_input(ch, names, I):
    """Makes v0.xy (SV_Position) readable: already declared -> nothing; listed in the input signature at register 0
    but not read -> sets the signature's read mask to xy and declares it. Returns the reason it cannot, or None."""
    if _has_input(I, 0, 3, siv=1):
        return None
    sig = b'ISGN' if b'ISGN' in names else None
    if sig is None:
        return 'no ISGN chunk'
    si = names.index(sig)
    data = bytearray(ch[si][1])
    n = struct.unpack_from('<I', data, 0)[0]
    for k in range(n):
        o = 8 + 24 * k
        no, _, sv, _, reg, mask, rw = struct.unpack_from('<IIIIIBB', data, o)
        name = bytes(data[no:data.index(b'\0', no)])
        if name.upper() != b'SV_POSITION' or sv != 1:
            continue
        if reg != 0 or mask & 3 != 3:
            return 'SV_Position not at v0.xy'
        if any(op in (OP_DCL_INPUT_PS, OP_DCL_INPUT_PS_SIV) and toks[2] == 0 for op, toks in I):
            return 'v0 declared differently'
        data[o + 21] = rw | 3
        ch[si] = (sig, bytes(data))
        # dcl_input_ps_siv linear noperspective v0.xy, position (before the first input declaration)
        dcl = (OP_DCL_INPUT_PS_SIV, [OP_DCL_INPUT_PS_SIV | (4 << 11) | (4 << 24), 0x00101032, 0, 1])
        first = next(i for i, (op, _) in enumerate(I) if op in (OP_DCL_INPUT_PS, OP_DCL_INPUT_PS_SIV))
        I.insert(first, dcl)
        return None
    return 'no SV_Position in the input signature'


def _ao_b(U, H, mask):
    """H *= (t28.w != 0 ? t28.x : 1) at this pixel; U is scratch."""
    return [
        dxbc.instr(OP_FTOI, _t(U, 'xy'), _in_src(0, 'xyxx')),
        dxbc.instr(OP_MOV, _t(U, 'zw'), _imm4i(0, 0, 0, 0)),
        dxbc.instr(OP_LD, _t(U, 'xyzw'), _ts(U, 'xyzw'), _res(AOB_SLOT)),
        dxbc.instr(OP_MOVC, _t(U, 'x'), _tr(U, 3), _tr(U, 0), dxbc.imm1(1.0)),
        dxbc.instr(OP_MUL, _t(H, mask), _ts(H, 'xyzw'), _tr(U, 0)),
    ]


# ---------------------------------------------------------------- diffuse composite
def _fetch_fill(T, U, S, F):
    """Fetch block with the history fill (--rc-fill). Same result as the plain block where the history matches; where
    the history surface lay in front of this pixel last frame (or there was none: off screen, depth 0), inside the RC
    range (cb12[6].w), the fill texture t27 (cell = clamp(px * cb12[7].y, 0, cb12[7].zw)) supplies E and V at weight
    blend * cb12[7].x, if its a >= 0. A history surface behind this pixel (a character or other moving object in front
    of last frame's background) keeps vanilla, as before. Unbound cb12 -> magic test fails -> w = 0 -> vanilla."""
    return [
        dxbc.instr(OP_MUL, _t(T, 'xyzw'), _in_src(1, 'xxxx'), _cb(1, 'xyzw')),
        dxbc.instr(OP_MAD, _t(T, 'xyzw'), _in_src(1, 'yyyy'), _cb(2, 'xyzw'), _ts(T, 'xyzw')),
        dxbc.instr(OP_MAD, _t(T, 'xyzw'), _in_src(1, 'zzzz'), _cb(3, 'xyzw'), _ts(T, 'xyzw')),
        dxbc.instr(OP_ADD, _t(T, 'xyzw'), _ts(T, 'xyzw'), _cb(4, 'xyzw')),
        dxbc.instr(OP_DIV, _t(T, 'xy'), _ts(T, 'xyxx'), _tr(T, 3)),
        dxbc.instr(OP_MAD, _t(T, 'xy'), _ts(T, 'xyxx'), _cb(5, 'xyxx'), _cb(5, 'zwzz')),     # px
        dxbc.instr(OP_MUL, _t(F, 'xy'), _ts(T, 'xyxx'), _cb(7, 'yyyy')),                       # fill cell
        dxbc.instr(OP_MAX, _t(F, 'xy'), _ts(F, 'xyxx'), dxbc.imm1(0.0)),
        dxbc.instr(OP_MIN, _t(F, 'xy'), _ts(F, 'xyxx'), _cb(7, 'zwzz')),
        dxbc.instr(OP_FTOI, _t(F, 'xy'), _ts(F, 'xyxx')),
        dxbc.instr(OP_MOV, _t(F, 'zw'), _imm4i(0, 0, 0, 0)),
        dxbc.instr(OP_LD, _t(F, 'xyzw'), _ts(F, 'xyzw'), _res(F_SLOT)),                       # F = (E, V) filled
        dxbc.instr(OP_FTOI, _t(U, 'xy'), _ts(T, 'xyxx')),
        dxbc.instr(OP_MOV, _t(U, 'zw'), _imm4i(0, 0, 0, 0)),
        dxbc.instr(OP_LD, _t(S, 'xyzw'), _ts(U, 'xyzw'), _res(E_SLOT)),
        dxbc.instr(OP_LD, _t(U, 'xyzw'), _ts(U, 'xyzw'), _res(V_SLOT)),
        dxbc.instr(OP_ADD, _t(T, 'x'), _tr(S, 3), _tmod(T, 'wwww', 1)),                       # history - current depth
        dxbc.instr(OP_MUL, _t(T, 'y'), _tr(T, 3), _cb(0, 'xxxx')),                            # tolerance
        dxbc.instr(OP_LT, _t(T, 'z'), _tr(T, 0), _tmod(T, 'yyyy', 1)),                        # history in front / none
        dxbc.instr(OP_LT, _t(T, 'x'), _tmod(T, 'xxxx', 2), _tr(T, 1)),                        # match
        dxbc.instr(OP_LT, _t(U, 'y'), _tr(T, 3), _cb(6, 'wwww')),                             # inside the RC range
        dxbc.instr(OP_AND, _t(T, 'z'), _tr(T, 2), _tr(U, 1)),
        dxbc.instr(OP_GE, _t(U, 'y'), _tr(F, 3), dxbc.imm1(0.0)),                             # fill has data
        dxbc.instr(OP_AND, _t(T, 'z'), _tr(T, 2), _tr(U, 1)),                                 # use the fill
        dxbc.instr(OP_MOVC, _t(S, 'xyz'), _tr(T, 2), _ts(F, 'xyzw'), _ts(S, 'xyzw')),
        dxbc.instr(OP_MOVC, _t(U, 'x'), _tr(T, 2), _tr(F, 3), _tr(U, 0)),
        dxbc.instr(OP_AND, _t(T, 'z'), _tr(T, 2), _cb(7, 'xxxx')),                            # fill weight or 0
        dxbc.instr(OP_EQ, _t(T, 'y'), _cb(0, 'wwww'), dxbc.imm1(MAGIC)),
        dxbc.instr(OP_AND, _t(T, 'x'), _tr(T, 0), _tr(T, 1)),
        dxbc.instr(OP_AND, _t(T, 'x'), _tr(T, 0), _cb(0, 'yyyy')),                            # w (history match)
        dxbc.instr(OP_AND, _t(T, 'z'), _tr(T, 2), _tr(T, 1)),
        dxbc.instr(OP_MUL, _t(T, 'z'), _tr(T, 2), _cb(0, 'yyyy')),                            # w (fill)
        dxbc.instr(OP_ADD, _t(T, 'x'), _tr(T, 0), _tr(T, 2)),                                 # w (exclusive cases)
        dxbc.instr(OP_LT, _t(T, 'y'), dxbc.imm1(0.0), _tr(T, 0)),                             # ok
        dxbc.instr(OP_MOV, _t(T, 'w'), _tr(U, 0)),                                            # V
        dxbc.instr(OP_ADD, _t(T, 'z'), _tr(T, 3), dxbc.imm1(-1.0)),
        dxbc.instr(OP_MAD, _t(T, 'z'), _tr(T, 0), _tr(T, 2), dxbc.imm1(1.0)),                 # k = lerp(1, V, w)
    ]


def apply(blob, lines, shade_env=False, fill=False, ao_split=False, ao_b=False):
    """Returns (new_blob, info); (None, None) when the shader has no ambient term we recognise; LookupError if odd."""
    p = plan(lines)
    if p is None or not p['hem']:
        return None, None
    if len(p['hem']) != 1:
        raise LookupError('%d hemisphere sites' % len(p['hem']))
    i0 = p['hem'][0][0]
    hem_src = [l for l in lines[i0 - 3:i0] if l.startswith('add ') and ', -cb' in l] + [lines[i0]]
    hem_cbs = sorted(set(re.findall(r'cb\d+\[\d+\]', ' '.join(hem_src))))
    if hem_cbs not in (['cb0[7]', 'cb0[8]'], ['cb0[98]', 'cb0[99]']):
        raise LookupError('hemisphere constants %s' % hem_cbs)
    ch, names, shex_i, ver, I, code_idx = _open(blob, lines)
    cb_size = CB_SIZE_FILL if fill else CB_SIZE
    _check_free(I, (E_SLOT, V_SLOT, F_SLOT) if fill else (E_SLOT, V_SLOT), cb_ok=True, cb_size=cb_size)
    if not _has_input(I, 1, 7):
        raise LookupError('v1.xyz not declared')
    aob_why = 'off' if not ao_b else ('not family B' if not p['famb'] else None)
    if aob_why is None:
        _check_free(I, (AOB_SLOT,), cb_ok=True)
        aob_why = _position_input(ch, names, I)
        if aob_why is None:
            code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]   # a declaration may have moved it
    sp, why = shade_plan(lines, p) if shade_env else (None, 'off')
    ap, ap_why = ao_plan(lines, p, sp) if ao_split else (None, 'off')
    ntemps = (4 if sp else 3) + (1 if fill else 0)
    F_off = ntemps - 1
    if ap:
        ntemps += 3
    T = _temps(I, ntemps)
    U, S, R = T + 1, T + 2, T + 3
    F = T + F_off
    N, M, K = T + ntemps - 3, T + ntemps - 2, T + ntemps - 1   # AO split: flags, t8 / factors, H*albedo
    fetch = _fetch_fill(T, U, S, F) if fill else [
        dxbc.instr(OP_MUL, _t(T, 'xyzw'), _in_src(1, 'xxxx'), _cb(1, 'xyzw')),
        dxbc.instr(OP_MAD, _t(T, 'xyzw'), _in_src(1, 'yyyy'), _cb(2, 'xyzw'), _ts(T, 'xyzw')),
        dxbc.instr(OP_MAD, _t(T, 'xyzw'), _in_src(1, 'zzzz'), _cb(3, 'xyzw'), _ts(T, 'xyzw')),
        dxbc.instr(OP_ADD, _t(T, 'xyzw'), _ts(T, 'xyzw'), _cb(4, 'xyzw')),
        dxbc.instr(OP_DIV, _t(T, 'xy'), _ts(T, 'xyxx'), _tr(T, 3)),
        dxbc.instr(OP_MAD, _t(T, 'xy'), _ts(T, 'xyxx'), _cb(5, 'xyxx'), _cb(5, 'zwzz')),
        dxbc.instr(OP_FTOI, _t(U, 'xy'), _ts(T, 'xyxx')),
        dxbc.instr(OP_MOV, _t(U, 'zw'), _imm4i(0, 0, 0, 0)),
        dxbc.instr(OP_LD, _t(S, 'xyzw'), _ts(U, 'xyzw'), _res(E_SLOT)),
        dxbc.instr(OP_LD, _t(U, 'xyzw'), _ts(U, 'xyzw'), _res(V_SLOT)),
        dxbc.instr(OP_ADD, _t(T, 'x'), _tr(S, 3), _tmod(T, 'wwww', 1)),
        dxbc.instr(OP_MUL, _t(T, 'y'), _tr(T, 3), _cb(0, 'xxxx')),
        dxbc.instr(OP_LT, _t(T, 'x'), _tmod(T, 'xxxx', 2), _tr(T, 1)),
        dxbc.instr(OP_EQ, _t(T, 'y'), _cb(0, 'wwww'), dxbc.imm1(MAGIC)),
        dxbc.instr(OP_AND, _t(T, 'x'), _tr(T, 0), _tr(T, 1)),
        dxbc.instr(OP_AND, _t(T, 'x'), _tr(T, 0), _cb(0, 'yyyy')),          # w
        dxbc.instr(OP_LT, _t(T, 'y'), dxbc.imm1(0.0), _tr(T, 0)),            # ok
        dxbc.instr(OP_MOV, _t(T, 'w'), _tr(U, 0)),                           # V
        dxbc.instr(OP_ADD, _t(T, 'z'), _tr(T, 3), dxbc.imm1(-1.0)),
        dxbc.instr(OP_MAD, _t(T, 'z'), _tr(T, 0), _tr(T, 2), dxbc.imm1(1.0)),  # k = lerp(1, V, w)
    ]
    if sp:
        fetch.append(dxbc.instr(OP_MOV, _t(R, 'xyzw'), _imm4i(0, 0, 0, 0)))
    if ap:
        # N.xyz = t26.yzw right after its load (the fill block reuses U.y); N.w = split, before V is taken from U.x
        k = next(n for n, (op, toks) in enumerate(fetch) if op == OP_LD and toks[-1] == V_SLOT)
        fetch.insert(k + 1, dxbc.instr(OP_MOV, _t(N, 'xyz'), _ts(U, 'yzwy')))
        vi = fetch.index(dxbc.instr(OP_MOV, _t(T, 'w'), _tr(U, 0)))
        blk = [dxbc.instr(OP_GE, _t(N, 'w'), _tr(N, 0), dxbc.imm1(0.0)),                  # Vfar >= 0
               dxbc.instr(OP_EQ, _t(S, 'w'), _tr(N, 2), dxbc.imm1(0.0)),                  # t26.w == 0 (R16F: 1)
               dxbc.instr(OP_AND, _t(N, 'w'), _tr(N, 3), _tr(S, 3)),
               dxbc.instr(OP_AND, _t(N, 'w'), _tr(N, 3), _tr(T, 1))]                      # ok
        if fill:
            blk += [dxbc.instr(OP_EQ, _t(S, 'w'), _tr(T, 2), dxbc.imm1(0.0)),             # history, not the fill
                    dxbc.instr(OP_AND, _t(N, 'w'), _tr(N, 3), _tr(S, 3))]
        blk += [dxbc.instr(OP_NE, _t(S, 'w'), dxbc.cb_src(0, 90, 'wwww'), dxbc.imm1(0.0)),  # the game's AO on
                dxbc.instr(OP_AND, _t(N, 'w'), _tr(N, 3), _tr(S, 3)),
                dxbc.instr(OP_MOVC, _t(U, 'x'), _tr(N, 3), _tr(N, 0), _tr(U, 0))]         # V := Vfar
        fetch[vi:vi] = blk
    edits = []  # (line, [instructions]) inserted after that line

    def ablate(R, mask, comp):
        # S.w (history depth) is free after the fetch block: term ablation flag cb12[6].<comp> == 1
        return [dxbc.instr(OP_EQ, _t(S, 'w'), _cb(6, comp * 4), dxbc.imm1(1.0)),
                dxbc.instr(OP_MOVC, _t(R, mask), _tr(S, 3), _imm4i(0, 0, 0, 0), _ts(R, 'xyzw'))]

    for line, C, mask in p['env']:
        edits.append((line, ablate(C, mask, 'z')))
    for line, H, mask in p['hem']:
        edits.append((line, [
            dxbc.instr(OP_MAD, _t(U, mask), _tr(T, 3), _ts(H, 'xyzw'), _ts(S, _aligned(mask))),  # E + V*H
            dxbc.instr(OP_ADD, _t(U, mask), _ts(U, 'xyzw'), _tmod(H, 'xyzw', 1)),
            dxbc.instr(OP_MAD, _t(U, mask), _tr(T, 0), _ts(U, 'xyzw'), _ts(H, 'xyzw')),         # lerp(H, ., w)
            dxbc.instr(OP_MOVC, _t(H, mask), _tr(T, 1), _ts(U, 'xyzw'), _ts(H, 'xyzw')),
        ] + ablate(H, mask, 'y') + (_ao_b(U, H, mask) if aob_why is None else [])))
    if p['famb']:
        end, D, mask, A, aswz = p['famb']
        edits.append((end, ablate(D, mask, 'z')))  # D stays vanilla (shadow-multiplied group); ablation only
    before = []  # (line, [instructions]) inserted before that line
    if sp:
        sl, X, xc = sp['sig']
        # test hooks: RC_SHADE_TEST_SIGMA0=1 captures sigma = 0 (every pixel sunlit; offline sun-safety check);
        # RC_SHADE_TEST_SIGMA1=1 captures sigma = 1 (ungated: env darkened everywhere; in-game flicker diagnosis)
        if os.environ.get('RC_SHADE_TEST_SIGMA0') == '1':
            sig_src = dxbc.imm1(0.0)
        elif os.environ.get('RC_SHADE_TEST_SIGMA1') == '1':
            sig_src = dxbc.imm1(1.0)
        else:
            sig_src = _tr(X, 'xyzw'.index(xc))
        edits.append((sl, [dxbc.instr(OP_MOV, _t(R, 'w'), sig_src)]))   # sigma
        # x = k' - 1 = sigma * (k - 1) into U.w
        kx = [dxbc.instr(OP_ADD, _t(U, 'w'), _tr(T, 2), dxbc.imm1(-1.0)),
              dxbc.instr(OP_MUL, _t(U, 'w'), _tr(U, 3), _tr(R, 3))]
        if p['famb']:
            edits.append((end, [dxbc.instr(OP_MOV, _t(R, 'xyz'), _ts(D, sp['dsw']))]))   # after the ablation
            acc = sp['acc']
            before.append((sp['fin'], kx + [
                dxbc.instr(OP_MAD, _t(U, 'xyz'), _ts(R, 'xyzw'), _tr(U, 3), _ts(acc, 'xyzw')),
                dxbc.instr(OP_MOVC, _t(acc, 'xyz'), _tr(T, 1), _ts(U, 'xyzw'), _ts(acc, 'xyzw'))]))
        else:
            for line, C, mask in sp['env']:
                edits.append((line, kx + [
                    dxbc.instr(OP_MAD, _t(U, mask), _ts(C, 'xyzw'), _tr(U, 3), _ts(C, 'xyzw')),   # C*(1+x)
                    dxbc.instr(OP_MOVC, _t(C, mask), _tr(T, 1), _ts(U, 'xyzw'), _ts(C, 'xyzw'))]))
    if ap:
        SS, A, ac, sm = ap['S'], ap['A'], ap['ac'], ap['smask']
        cap = [dxbc.instr(OP_MOV, _t(K, 'xyz'), _ts(ap['K'], ap['kc'] + ap['kc'][-1]))]
        if ap['kind'] == 'add':
            edits.append((ap['mad'], cap))       # K = Q = H * albedo (after the mad; Q is not its destination)
        else:
            before.append((ap['mad'], cap))      # K = the env addend, before the mad overwrites it
        # S = S * a1 + K * (a2 - a1): add: a1 = aoEnv (M.z), a2 = aoH (M.y); env: a1 = aoH, a2 = aoEnv
        a1, a2 = (2, 1) if ap['kind'] == 'add' else (1, 2)
        aoe = ([dxbc.instr(OP_MUL, _t(M, 'z'), _tr(T, 0), _tr(R, 3)),                         # w * sigma
                dxbc.instr(OP_ADD, _t(M, 'w'), _tr(M, 3), _tmod(M, 'xxxx', 1)),
                dxbc.instr(OP_MAD, _t(M, 'z'), _tr(M, 2), _tr(M, 3), _tr(M, 0))] if sp else   # aoEnv
               [dxbc.instr(OP_MOV, _t(M, 'z'), _tr(M, 0))])
        edits.append((ap['sample'], [
            _sample_xyz(I[code_idx[ap['sample']]], M),                                         # M.xyz = R, G, B
            dxbc.instr(OP_ADD, _t(M, 'w'), _tr(M, 2), _tmod(M, 'yyyy', 1)),
            dxbc.instr(OP_MAD, _t(M, 'w'), _tr(N, 1), _tr(M, 3), _tr(M, 1)),                   # near = lerp(G, B, wl)
            dxbc.instr(OP_ADD, _t(M, 'y'), _tr(M, 3), _tmod(M, 'xxxx', 1)),
            dxbc.instr(OP_MAD, _t(M, 'y'), _tr(T, 0), _tr(M, 1), _tr(M, 0)),                   # aoH = lerp(R, near, w)
        ] + aoe + [
            dxbc.instr(OP_ADD, _t(M, 'w'), _tr(M, a2), _tmod(M, 'xyzw'[a1] * 4, 1)),            # a2 - a1
            dxbc.instr(OP_MUL, _t(K, 'xyz'), _ts(K, 'xyzx'), _tr(M, 3)),
            dxbc.instr(OP_MAD, _t(K, 'xyz'), _ts(SS, sm + sm[-1]), _tr(M, a1), _ts(K, 'xyzx')),  # S*a1 + K*(a2-a1)
            dxbc.instr(OP_MOVC, _t(SS, sm), _tr(N, 3), _ts(K, _aligned(sm)), _ts(SS, 'xyzw')),
            dxbc.instr(OP_MOVC, _t(A, ac), _tr(N, 3), dxbc.imm1(1.0), _tr(A, 'xyzw'.index(ac))),  # game's factor 1
        ]))
    added = len(fetch)
    ops = [(code_idx[line] + 1, n, ins) for n, (line, ins) in enumerate(edits)] +           [(code_idx[line], 1 << 30, ins) for line, ins in before]
    for at, _, ins in sorted(ops, key=lambda e: (-e[0], -e[1])):
        I[at:at] = ins
        added += len(ins)
    at = code_idx[0]
    I[at:at] = fetch
    _declare(I, ((E_SLOT, V_SLOT, F_SLOT) if fill else (E_SLOT, V_SLOT)) + ((AOB_SLOT,) if aob_why is None else ()),
             cb_size=cb_size)
    info = dict(family=('B+hem' if p['hem'] else 'B') if p['famb'] else 'A', hem=['r%d.%s' % (h, m) for _, h, m in p['hem']],
                env=['r%d.%s' % (c, m) for _, c, m in p['env']], temps='r%d-r%d' % (T, S), hem_cb=hem_cbs)
    if p['famb']:
        info['ambient'] = 'r%d.%s' % (p['famb'][1], p['famb'][2])
        info['albedo'] = 'r%d.%s' % (p['famb'][3], p['famb'][4])
    info['shade'] = ('A env x%d' % len(sp['env']) if 'env' in sp else 'B acc r%d' % sp['acc']) if sp else why
    info['fill'] = bool(fill)
    info['ao_split'] = ('A t8 r%d.%s' % (ap['A'], ap['ac'])) if ap else ap_why
    info['ao_b'] = 'B t28' if aob_why is None else aob_why
    return _close(ch, names, shex_i, ver, I, added, ntemps), info


# ---------------------------------------------------------------- lit-shadow composite (RCLV)
def apply_lit_shadow(blob, lines):
    """Returns (new_blob, info); (None, None) when no clustered light loop matched; LookupError if odd."""
    plans = psp._plan(lines)
    if not plans:
        return None, None
    ch, names, shex_i, ver, I, code_idx = _open(blob, lines)
    _check_free(I, (LS_SLOT,), cb_ok=True)
    if not _has_input(I, 0, 3, siv=1):
        raise LookupError('no SV_Position v0.xy input')
    T = _temps(I, 2)
    U = T + 1
    added = 0
    for p in sorted(plans, key=lambda p: -p['if_i']):
        head, rest = psp._ld_template(I, code_idx, p['ld_i'])
        ld = list(head) + _t(T, 'xy') + rest[2:4] + [0x00004001, 40] + [(rest[6] & ~(0xFF << 4)) | (0x04 << 4), rest[7]]
        ld[0] = (ld[0] & ~(0x7F << 24)) | (len(ld) << 24)
        tag = [dxbc.instr(OP_MOV, _t(T, 'z'), dxbc.imm1(1.0)), (OP_LD_STRUCTURED, ld)]
        pre = [
            dxbc.instr(OP_IEQ, _t(T, 'y'), _tr(T, 1), psp.imm1i(RCLV)),
            dxbc.instr(OP_EQ, _t(T, 'w'), _cb(0, 'zzzz'), dxbc.imm1(1.0)),
            dxbc.instr(OP_AND, _t(T, 'y'), _tr(T, 1), _tr(T, 3)),
            (OP_IF, [OP_IF | TEST_NONZERO | (3 << 24)] + _tr(T, 1)),
            dxbc.instr(OP_MUL, _t(U, 'xy'), _in_src(0, 'xyxx'), _cb(6, 'xxxx')),
            dxbc.instr(OP_FTOI, _t(U, 'xy'), _ts(U, 'xyxx')),
            dxbc.instr(OP_MOV, _t(U, 'zw'), _imm4i(0, 0, 0, 0)),
            dxbc.instr(OP_LD, _t(U, 'xyzw'), _ts(U, 'xyzw'), _res(LS_SLOT)),
            dxbc.instr(OP_IEQ, _t(T, 'w'), _tr(T, 0), psp.imm1i(1)),
            dxbc.instr(OP_MOVC, _t(T, 'z'), _tr(T, 3), _tr(U, 1), _tr(U, 0)),
            dxbc.instr(OP_IEQ, _t(T, 'w'), _tr(T, 0), psp.imm1i(2)),
            dxbc.instr(OP_MOVC, _t(T, 'z'), _tr(T, 3), _tr(U, 2), _tr(T, 2)),
            dxbc.instr(OP_IEQ, _t(T, 'w'), _tr(T, 0), psp.imm1i(3)),
            dxbc.instr(OP_MOVC, _t(T, 'z'), _tr(T, 3), _tr(U, 3), _tr(T, 2)),
            (OP_ENDIF, [OP_ENDIF | (1 << 24)]),
        ]
        C = p['contrib']
        mask = ''.join(c for c in 'xyzw' if c in p['cswz'])
        if len(mask) != 3:
            raise LookupError('contribution swizzle %s' % p['cswz'])
        post = [
            dxbc.instr(OP_MUL, _t(U, mask), _ts(C, 'xyzw'), _tr(T, 2)),
            dxbc.instr(OP_MOVC, _t(C, mask), _tr(T, 1), _ts(U, 'xyzw'), _ts(C, 'xyzw')),
        ]
        at = code_idx[p['mad_i']]
        I[at:at] = post
        at = code_idx[p['if_i']] + 1
        I[at:at] = pre
        at = code_idx[p['ld_i']] + 1
        I[at:at] = tag
        added += len(tag) + len(pre) + len(post)
    _declare(I, (LS_SLOT,))
    return _close(ch, names, shex_i, ver, I, added, 2), dict(loops=len(plans), temps='r%d,r%d' % (T, U))
