"""Metal-scoped roughness remap for DSR FLVER pixel shaders (prototype).

Inserts, right after the shader computes the metal-tinted base colour
(lerp(DifMapMulCol, SpcMapMulCol, metal)):

    tmp.x   = mad(metal, (k - 1), 1)      // lerp(1, k, metal)
    rough  *= tmp.x

using a brand-new temp register, so no existing value is clobbered. The
remapped roughness then feeds everything downstream: the probe mip select,
the DFG lookup and the GGX point lights. Workflow-1 ("_Spec") materials
take the other branch and are left alone.

Optionally `--mip-bias` adds a constant to the cubemap mip for the patched
shaders (negative = sharper). It applies to every material that uses those
shaders, not only metal.

Usage:
    py -3 patch_shaders.py --k 0.35 [--mip-bias 0] [--src <orig.dcx>] [--out <dir>]
"""
import argparse, ctypes, os, re, struct, sys, zlib, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc
import lighting_patch
import pointshadow_patch
import sssr_patch
import sssr_composite
import rc_composite
import playerao_patch
OP_MOV = 0x36

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
NAME = 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'
VANILLA_MD5 = '7cae8639eac1ad3e78a7f6189ce1570f'

# ------------------------------------------------------------ disassembly
_d3dc = ctypes.WinDLL('d3dcompiler_47.dll')


def disassemble(blob):
    out = ctypes.c_void_p()
    hr = _d3dc.D3DDisassemble(ctypes.c_char_p(blob), ctypes.c_size_t(len(blob)), 0, None, ctypes.byref(out))
    if hr != 0:
        raise RuntimeError('D3DDisassemble 0x%x' % (hr & 0xFFFFFFFF))
    vt = ctypes.cast(ctypes.cast(out, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])(out)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])(out)
    text = ctypes.string_at(ptr, size).decode('latin1')
    ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])(out)
    return text


def code_lines(text):
    out = []
    for l in text.replace('\x00', '').splitlines():
        s = l.split('//')[0].strip()
        if s and not s.startswith(('ps_', 'vs_', 'dcl_', '#')):
            out.append(s)
    return out


REG = r'r(\d+)\.([xyzw])'


def writes(line):
    if line.startswith(('if_', 'breakc', 'retc', 'discard', 'switch', 'case', 'movc_never')):
        return None, set()
    m = re.match(r'\S+ (r\d+)\.([xyzw]+)', line)
    return (m.group(1), set(m.group(2))) if m else (None, set())


def analyze(lines):
    """Find (insert_after_idx, metal(reg,comp), rough(reg,comp), mip_bias_idx) or raise."""
    # metal: add rD, -cb0[A], cb0[A+1] ; mad rX, rM.cccc, rD, cb0[A]   with A in (9, 100)
    metal = None
    for i, s in enumerate(lines):
        m = re.match(r'mad (?:r\d+)\.\w+, r(\d+)\.([xyzw])\2\2\2, r(\d+)\.\w+, cb0\[(9|100)\]\.\w+$', s)
        if not m:
            continue
        a = int(m.group(4))
        prev = '\n'.join(lines[max(0, i - 3):i])
        if re.search(r'add r%s\.\w+, -cb0\[%d\]\.\w+, cb0\[%d\]\.\w+' % (m.group(3), a, a + 1), prev):
            metal = (i, (int(m.group(1)), 'xyzw'.index(m.group(2))))
            break
    if metal is None:
        raise LookupError('no metal lerp')
    # roughness: source of the log feeding  mad x, y, l(1.2), z  (probe mip)
    mip = None
    for i, s in enumerate(lines):
        if re.match(r'mad \S+, \S+, l\(1\.200000\), \S+$', s) and lines[i - 1].startswith('log '):
            m = re.match(r'log \S+, r(\d+)\.([xyzw])$', lines[i - 1])
            if m and re.match(r'add (\S+), \1, l\(-2\.000000\)$', lines[i + 1]):
                mip = (i - 1, i + 1, (int(m.group(1)), 'xyzw'.index(m.group(2))))
                break
    if mip is None:
        raise LookupError('no probe mip')
    ins, mreg = metal
    log_i, bias_i, rreg = mip
    if not ins < log_i:
        raise LookupError('metal lerp after mip')
    # Roughness must already be final at the insertion point: there must be a write
    # to it before `ins`, and none between ins and log_i outside else-blocks
    # that pair with an if containing `ins`.
    rname, rc = 'r%d' % rreg[0], 'xyzw'[rreg[1]]
    if not any(writes(lines[j])[0] == rname and rc in writes(lines[j])[1] for j in range(ins)):
        raise LookupError('rough not written before insert')
    depth, skip = 0, False
    for j in range(ins + 1, log_i):
        s = lines[j]
        if s.startswith(('if_', 'loop', 'switch')):
            depth += 1
        elif s.startswith(('endif', 'endloop', 'endswitch')):
            if depth == 0:
                skip = False
            else:
                depth -= 1
        elif s.startswith('else') and depth == 0:
            skip = True  # else of the if that encloses ins: not on our path
        if skip:
            continue
        r, comps = writes(s)
        if r == rname and rc in comps:
            raise LookupError('rough rewritten after insert (%s)' % s)
    return ins, mreg, rreg, bias_i


def find_f0(lines, ins, mreg):
    """Index of the F0 lerp  mad rA.xyz, metal, rA.xyzx, f0_diel.wwww  that is
    immediately followed by  mul_sat rA.xyz, ao.cccc, rA.xyzx  (the AO multiply)."""
    mname, mc = 'r%d' % mreg[0], 'xyzw'[mreg[1]]
    for j in range(ins + 1, len(lines) - 1):
        s = lines[j]
        if s.startswith(('else', 'endif')):
            break
        r, comps = writes(s)
        if r == mname and mc in comps:
            return None  # metal clobbered before we reach F0
        m = re.match(r'mad (r\d+)\.(xyz|yzw), %s\.%s{4}, r\d+\.[xyzw]{4}, r\d+\.(\w)\3\3\3$' % (mname, mc), s)
        if not m:
            continue
        a, mask, nxt = m.group(1), m.group(2), lines[j + 1]
        rd = r'%s\.%s\w' % (a, mask)  # the F0 value read back as a 3-vector
        # followed by the AO multiply, or (no-AO variants) directly by the sat(50*lum(F0)) term
        if (re.match(r'mul_sat %s\.%s, r\d+\.(\w)\1\1\1, %s$' % (a, mask, rd), nxt) or
                re.match(r'dp3 r\d+\.\w, %s, l\(0\.330000, 0\.330000, 0\.330000, 0\.000000\)$' % rd, nxt)):
            return j, int(a[1:]), mask
    return None


def spc_mul_index(text):
    """cb0 register index of gFC_SpcMapMulCol from the shader's own reflection data."""
    m = re.search(r'float4 gFC_SpcMapMulCol;\s*// Offset:\s*(\d+)', text)
    return int(m.group(1)) // 16 if m else None  # None: generic DL_FREG_nnn names, no name to check


def find_b_read(lines, ins, j):
    """Index of  mul D, rB.c, l(0.2)  (dielectric F0 = spec.b * 0.2) feeding the F0 lerp at j,
    where D is the lerp's last operand. -> (index, (reg, comp)) or None."""
    m = re.search(r', r(\d+)\.(\w)\2\2\2$', lines[j])
    if not m:
        return None
    d = r'r%s\.%s' % (m.group(1), m.group(2))
    for c in range(ins - 1, -1, -1):
        mm = re.match(r'mul %s, r(\d+)\.(\w), l\(0\.200000\)$' % d, lines[c])
        if mm:
            return c, (int(mm.group(1)), 'xyzw'.index(mm.group(2)))
    return None


def patch_blob(blob, k, mip_bias, f0_lift=0.0, spc_gate=False, ptde_gain=0.0, ptde_exp=1):
    text = disassemble(blob)
    lines = code_lines(text)
    ins, mreg, rreg, bias_i = analyze(lines)
    f0 = find_f0(lines, ins, mreg) if (f0_lift or ptde_gain) else None
    bread = find_b_read(lines, ins, f0[0]) if (ptde_gain and f0) else None
    if ptde_gain and not spc_gate:
        raise SystemExit('--ptde-mask needs --spc-gate')
    if spc_gate:
        # the metal lerp is  mad x, metal, (Spc - Dif), Dif  -- its last operand names DifMapMulCol
        a = int(re.search(r'cb0\[(\d+)\]\.\w+$', lines[ins]).group(1))
        # analyze() already required  add r, -cb0[a], cb0[a+1]  feeding this lerp (Dif -> Spc tint);
        # where the shader has named variables, also check the name agrees
        si = spc_mul_index(text)
        if si is not None and si != a + 1:
            raise LookupError('SpcMapMulCol not at cb0[%d]' % (a + 1))
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    shex_i = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[shex_i][1])
    code_idx = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(code_idx) == len(lines)
    assert I[code_idx[ins]][0] == dxbc.OP_MAD
    # new temp register
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    new_t = I[ti][1][1]
    n_new_temps = 2 if bread else 1
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], new_t + n_new_temps])
    u = new_t + 1  # second temp (PTDE mask): .x captured spec.b, .y weight, .z factor
    new = []
    msrc = mreg  # what scales the remap and the lift: raw metal, or metal * MTD gate
    if spc_gate:
        # gate = sat((lum(SpcMapMulCol) - 0.75) * 4): 1 for spec power >= 1 (metal), 0 for <= 0.75
        new += [
            dxbc.instr(dxbc.OP_DP3, dxbc.temp_dst(new_t, 3), dxbc.cb_src(0, a + 1, 'xyzx'),
                       dxbc.imm4(0.212673, 0.715152, 0.072175, 0.0)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(new_t, 3), dxbc.temp_src_replicate(new_t, 3),
                       dxbc.imm1(4.0), dxbc.imm1(-3.0), sat=True),
            dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(new_t, 3), dxbc.temp_src_replicate(new_t, 3),
                       dxbc.temp_src_replicate(*mreg)),
        ]
        msrc = (new_t, 3)
    new += [
        dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(new_t, 0), dxbc.temp_src_replicate(*msrc),
                   dxbc.imm1(k - 1.0), dxbc.imm1(1.0)),
        dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(*rreg), dxbc.temp_src_replicate(*rreg),
                   dxbc.temp_src_replicate(new_t, 0)),
    ]
    if mip_bias:
        bi = code_idx[bias_i]
        op, toks = I[bi]
        assert op == dxbc.OP_ADD and toks[-1] == struct.unpack('<I', struct.pack('<f', -2.0))[0]
        toks = toks[:-1] + [struct.unpack('<I', struct.pack('<f', -2.0 + mip_bias))[0]]
        I[bi] = (op, toks)
    added = len(new)
    if f0:
        j, f0r, mask = f0
        assert I[code_idx[j]][0] == dxbc.OP_MAD
        new2 = []
    if f0 and f0_lift:
        # metal reflectance lift, before the AO multiply:  F0 = F0*(1-t) + t,  t = f0_lift*metal
        new2 += [
            dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(new_t, 2), dxbc.temp_src_replicate(*msrc), dxbc.imm1(f0_lift)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(new_t, 1), dxbc.temp_src_replicate(*msrc),
                       dxbc.imm1(-f0_lift), dxbc.imm1(1.0)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst_mask(f0r, mask), dxbc.temp_src_swizzle(f0r, 'xyzw'),
                       dxbc.temp_src_replicate(new_t, 1), dxbc.temp_src_replicate(new_t, 2)),
        ]
    if bread:
        # PTDE specular mask (spec.b on converted textures), only on P_Metal tagged via
        # DiffuseMapColorPower 0.51:  F0 = sat(F0 * lerp(1, b*gain, metal*gate*tag))
        new2 += [
            dxbc.instr(dxbc.OP_DP3, dxbc.temp_dst(u, 1), dxbc.cb_src(0, a, 'xyzx'),
                       dxbc.imm4(0.212673, 0.715152, 0.072175, 0.0)),
            dxbc.instr(dxbc.OP_ADD, dxbc.temp_dst(u, 1), dxbc.temp_src_replicate(u, 1), dxbc.imm1(-0.51)),
            dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(u, 1), dxbc.temp_src_replicate(u, 1),
                       dxbc.temp_src_replicate(u, 1)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(u, 1), dxbc.temp_src_replicate(u, 1),
                       dxbc.imm1(-1e6), dxbc.imm1(1.0), sat=True),          # tag: 1 iff |lum-0.51| < 0.001
            dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(u, 1), dxbc.temp_src_replicate(u, 1),
                       dxbc.temp_src_replicate(new_t, 3)),                   # * metal * gate
        ]
        # contrast curve: b**ptde_exp (integer exponent, by repeated multiply into u.w)
        if ptde_exp > 1:
            new2.append(dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(u, 3), dxbc.temp_src_replicate(u, 0),
                                   dxbc.temp_src_replicate(u, 0)))
            for _ in range(ptde_exp - 2):
                new2.append(dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst(u, 3), dxbc.temp_src_replicate(u, 3),
                                       dxbc.temp_src_replicate(u, 0)))
        bsrc = (u, 3) if ptde_exp > 1 else (u, 0)
        new2 += [
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(u, 2), dxbc.temp_src_replicate(*bsrc),
                       dxbc.imm1(ptde_gain), dxbc.imm1(-1.0)),
            dxbc.instr(dxbc.OP_MAD, dxbc.temp_dst(u, 2), dxbc.temp_src_replicate(u, 2),
                       dxbc.temp_src_replicate(u, 1), dxbc.imm1(1.0)),
            dxbc.instr(dxbc.OP_MUL, dxbc.temp_dst_mask(f0r, mask), dxbc.temp_src_swizzle(f0r, 'xyzw'),
                       dxbc.temp_src_replicate(u, 2), sat=True),
        ]
    if f0 and new2:
        at = code_idx[j] + 1  # later insertion first, so earlier indices stay valid
        I[at:at] = new2
        added += len(new2)
    at = code_idx[ins] + 1
    I[at:at] = new
    if bread:
        c, breg = bread
        assert c < ins
        cap = dxbc.instr(OP_MOV, dxbc.temp_dst(u, 0), dxbc.temp_src_replicate(*breg))
        I[code_idx[c]:code_idx[c]] = [cap]  # before the read, in case it overwrites its own source
        added += 1
    ch[shex_i] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        si = names.index(b'STAT')
        st = bytearray(ch[si][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + added, tc + n_new_temps)
        ch[si] = (b'STAT', bytes(st))
    return dxbc.build(ch), dict(metal='r%d.%s' % (mreg[0], 'xyzw'[mreg[1]]),
                                rough='r%d.%s' % (rreg[0], 'xyzw'[rreg[1]]), temp='r%d' % new_t,
                                f0=('r%d.%s' % (f0[1], f0[2])) if f0 else None,
                                ptde_b=('r%d.%s' % (bread[1][0], 'xyzw'[bread[1][1]])) if bread else None)


# ------------------------------------------------------------ containers
def read_dcx(path):
    b = open(path, 'rb').read()
    assert b[:4] == b'DCX\0' and b[0x28:0x2C] == b'DFLT'
    zs = b.index(b'DCA\0') + 8
    data = zlib.decompress(b[zs:])
    assert len(data) == struct.unpack('>I', b[0x1C:0x20])[0]
    return b[:zs], data


def write_dcx(header, data):
    z = zlib.compress(data, 9)
    h = bytearray(header)
    h[0x1C:0x20] = struct.pack('>I', len(data))
    h[0x20:0x24] = struct.pack('>I', len(z))
    return bytes(h) + z


def bnd3_entries(d):
    assert d[:4] == b'BND3' and d[0xC] == 0x54
    cnt = struct.unpack('<i', d[0x10:0x14])[0]
    ents = []
    for i in range(cnt):
        fl, sz, off, idn, no, usz = struct.unpack('<6i', d[0x20 + 24 * i:0x38 + 24 * i])
        name = d[no:d.index(b'\0', no)].decode('shift_jis')
        ents.append([fl, sz, off, idn, no, usz, name])
    return ents


def bnd3_rebuild(d, ents, new_data):
    first = min(e[2] for e in ents)
    out = bytearray(d[:first])
    for i, e in enumerate(ents):
        while len(out) % 16:
            out += b'\0'
        blob = new_data.get(i, d[e[2]:e[2] + e[1]])
        struct.pack_into('<6i', out, 0x20 + 24 * i, e[0], len(blob), len(out), e[3], e[4], len(blob))
        out += blob
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--k', type=float, default=0.35, help='roughness multiplier at metal=1 (1 = unchanged)')
    ap.add_argument('--mip-bias', type=float, default=0.0, help='added to probe mip in patched shaders (negative = sharper)')
    ap.add_argument('--f0-lift', type=float, default=0.0,
                    help='metal reflectance lift: F0 = F0*(1-t)+t, t = lift*metal (0 = off)')
    ap.add_argument('--ptde-mask', type=float, default=0.0, metavar='GAIN',
                    help='scale metal F0 by GAIN*spec.b**EXP on P_Metal tagged materials (needs --spc-gate, ptde_spec.py textures)')
    ap.add_argument('--ptde-exp', type=int, default=1, metavar='EXP',
                    help='mask contrast exponent (1 = linear); must match MASK_EXP in ptde_spec.py')
    ap.add_argument('--no-lightmap', action='store_true',
                    help='HemEnv Lit programs behave like their non-Lit twin (lightmap = 1, point lights unmasked)')
    ap.add_argument('--sun-spec', type=float, default=0.0, metavar='I',
                    help='add a specular-only GGX lobe for the shadow light, intensity I (0 = off)')
    ap.add_argument('--sun-color', default='1,1,1', help='sun lobe colour r,g,b (linear)')
    ap.add_argument('--sun-sign', type=float, default=-1.0, help='L = sign * gFC_ShadowLightDir')
    ap.add_argument('--point-shadow', type=float, default=0.0, metavar='BIAS',
                    help='cube shadows for DLL-tagged point lights in the clustered loop; BIAS in metres (0 = off)')
    ap.add_argument('--sssr-gbuffer', action='store_true',
                    help='write SV_Target1 = (world normal, perceptual roughness) for the DLL SSSR pass (sssr_patch.py)')
    ap.add_argument('--sssr-mrt4', action='store_true',
                    help='with --sssr-gbuffer: also rewrite the 4-output Alp/PntSS/PntSSSS variants')
    ap.add_argument('--sssr-composite', action='store_true',
                    help='with --sssr-gbuffer: substitute the DLL SSSR history for the probe radiance (sssr_composite.py)')
    ap.add_argument('--rc-composite', action='store_true',
                    help='with --sssr-gbuffer: replace the hemisphere / env-cube ambient with the DLL Split RC diffuse '
                         '(rc_composite.py; t25/t26/cb12, vanilla when unbound)')
    ap.add_argument('--rc-shade-env', action='store_true',
                    help='with --rc-composite: also darken the env-diffuse / SH term by RC sky visibility, but only '
                         'where the game sun shadow marks the pixel shaded (rc3; sunlit pixels stay vanilla)')
    ap.add_argument('--rc-fill', action='store_true',
                    help='with --rc-composite: where last frame hid the surface (disocclusion, off screen), use the DLL '
                         'history fill (t27, cb12[6].w / cb12[7]) instead of vanilla ambient (needs a DLL with FillFallback)')
    ap.add_argument('--rc-ao-split', action='store_true',
                    help='with --rc-composite: family A, where the DLL AO and RC run with the near split (t8.G/B, '
                         't26.y/z/w): hemisphere / shaded env diffuse use near AO x Vfar instead of R x V (P2 stage 2)')
    ap.add_argument('--rc-ao-b', action='store_true',
                    help='with --rc-composite: family B (no AO in vanilla) multiplies its hemisphere ambient by the DLL '
                         'AO at t28 (bound only while the DLL AO replaces the game SSAO; unbound = rc4 output) (P3)')
    ap.add_argument('--point-shadow-blur', type=float, default=0.0,
                    help='with --point-shadow: 8-tap filter radius as a fraction of the distance from the light '
                         '(0 = single tap, the old output; 0.015 ~ 4 texels of a 512 cube)')
    ap.add_argument('--rc-lit-shadow', action='store_true',
                    help='multiply RCLV-tagged clustered lights by the RC tracer lit-shadow mask (t20); '
                         'excludes --point-shadow (same light bytes)')
    ap.add_argument('--spc-gate', action='store_true',
                    help='scale both edits by sat((lum(SpcMapMulCol)-0.75)*4); pair with patch_mtd.py')
    ap.add_argument('--pcss', action='store_true',
                    help='PCSS soft sun shadows in the cascaded receivers (dlaa-native docs/pcss.md); last pass, '
                         'inactive until the DLL binds cb11 ([Shadows] PCSS=1 in dsr_rc.ini)')
    ap.add_argument('--pcss-src', default=os.path.join(GAME, 'dlaa-native', 'shaders', 'pcss'),
                    help='folder with pcss.hlsl + pcss_patch.py')
    ap.add_argument('--player-ao', action='store_true',
                    help='family A clustered loop: darken the DLL-tagged player light (t18 byte 44 PLAO) by the AO '
                         '(t8.R), diffuse / specular strengths from the tag (playerao_patch.py); last pass, '
                         'untagged = unchanged')
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument('--src', default=os.path.join(here, 'original', NAME))
    ap.add_argument('--out', default=os.path.join(here, 'build'))
    a = ap.parse_args()
    if a.rc_lit_shadow and a.point_shadow:
        sys.exit('--rc-lit-shadow and --point-shadow both use bytes 40..47 of each t18 light; pick one')
    if a.rc_shade_env and not a.rc_composite:
        sys.exit('--rc-shade-env needs --rc-composite')
    if a.rc_fill and not a.rc_composite:
        sys.exit('--rc-fill needs --rc-composite')
    if a.rc_ao_split and not a.rc_composite:
        sys.exit('--rc-ao-split needs --rc-composite')
    if a.rc_ao_b and not a.rc_composite:
        sys.exit('--rc-ao-b needs --rc-composite')
    if a.rc_composite and not a.sssr_gbuffer:
        sys.exit('--rc-composite needs --sssr-gbuffer')
    if not os.path.exists(a.src):
        # first run: snapshot the vanilla file, refusing anything already patched
        import hashlib, shutil
        game = os.path.join(GAME, 'shader', NAME)
        if hashlib.md5(open(game, 'rb').read()).hexdigest() != VANILLA_MD5:
            sys.exit('game shader is not vanilla; put the original in %s' % a.src)
        os.makedirs(os.path.dirname(a.src), exist_ok=True)
        shutil.copy2(game, a.src)
    header, d = read_dcx(a.src)
    ents = bnd3_entries(d)
    sun = dict(intensity=a.sun_spec, color=tuple(float(x) for x in a.sun_color.split(',')), sign=a.sun_sign) if a.sun_spec else None
    lit_report = {}
    new, report = {}, {'no_lightmap': a.no_lightmap, 'sun': sun, 'lighting': lit_report, 'k': a.k, 'mip_bias': a.mip_bias, 'f0_lift': a.f0_lift, 'spc_gate': a.spc_gate, 'ptde_mask': a.ptde_mask, 'ptde_exp': a.ptde_exp, 'patched': {}, 'skipped': {}}
    for i, e in enumerate(ents):
        name = e[6].split('\\')[-1]
        if not name.endswith('.fpo'):
            continue
        blob = d[e[2]:e[2] + e[1]]
        try:
            pb, info = patch_blob(blob, a.k, a.mip_bias, a.f0_lift, a.spc_gate, a.ptde_mask, a.ptde_exp)
        except LookupError as ex:
            report['skipped'][name] = str(ex)
            continue
        new[i] = pb
        report['patched'][name] = info
    for i, e in enumerate(ents):
        name = e[6].split('\\')[-1]
        if not name.endswith('.fpo') or not (a.no_lightmap or sun):
            continue
        blob = new.get(i, d[e[2]:e[2] + e[1]])
        text = disassemble(blob)
        try:
            lb, li = lighting_patch.apply(blob, name, code_lines(text), text, a.no_lightmap, sun)
        except LookupError as ex:
            lit_report[name] = {'error': str(ex)}
            continue
        if li:
            lit_report[name] = li
        if lb:
            new[i] = lb
    ps_report = report['point_shadow'] = {'bias': a.point_shadow, 'patched': {}, 'skipped': {}}
    for i, e in enumerate(ents):
        name = e[6].split('\\')[-1]
        if not a.point_shadow or not name.endswith('.fpo'):
            continue
        blob = new.get(i, d[e[2]:e[2] + e[1]])
        text = disassemble(blob)
        if 'lightParamBuffer' not in text:
            continue
        try:
            pb, pi = pointshadow_patch.apply(blob, code_lines(text), a.point_shadow, a.point_shadow_blur)
        except (LookupError, AssertionError) as ex:
            ps_report['skipped'][name] = str(ex) or type(ex).__name__
            continue
        if pb is None:
            ps_report['skipped'][name] = 'no light loop matched'
            continue
        new[i] = pb
        ps_report['patched'][name] = pi
    if a.point_shadow:
        print('point shadow: patched %d, skipped %d' % (len(ps_report['patched']), len(ps_report['skipped'])))
    gb_report = report['sssr_gbuffer'] = {'mrt4': a.sssr_mrt4, 'patched': {}, 'skipped': {}}
    for i, e in enumerate(ents):
        name = e[6].split('\\')[-1]
        if not a.sssr_gbuffer or not name.endswith('.fpo'):
            continue
        blob = new.get(i, d[e[2]:e[2] + e[1]])
        text = disassemble(blob)
        try:
            gb, gi = sssr_patch.apply(blob, code_lines(text), a.sssr_mrt4)
        except (LookupError, AssertionError, StopIteration) as ex:
            gb_report['skipped'][name] = str(ex) or type(ex).__name__
            continue
        if gb is None:
            continue
        new[i] = gb
        gb_report['patched'][name] = gi
    if a.sssr_gbuffer:
        kinds = {}
        for v in gb_report['patched'].values():
            k = '%s normal=%s rough=%s' % (v['kind'], 'reg' if v['normal'] != 'const' else 'const',
                                           'reg' if v['rough'] != 'const' else 'const')
            kinds[k] = kinds.get(k, 0) + 1
        print('sssr g-buffer: patched %d %s, skipped %d' % (len(gb_report['patched']), kinds, len(gb_report['skipped'])))
    cp_report = report['sssr_composite'] = {'patched': {}, 'skipped': {}}
    if a.sssr_composite:
        for i, e in enumerate(ents):
            name = e[6].split(chr(92))[-1]
            if name not in gb_report['patched']:
                continue
            blob = new[i]
            try:
                cb, ci = sssr_composite.apply(blob, code_lines(disassemble(blob)))
            except (LookupError, AssertionError, StopIteration) as ex:
                cp_report['skipped'][name] = str(ex) or type(ex).__name__
                continue
            if cb is None:
                cp_report['skipped'][name] = 'no probe cube'
                continue
            new[i] = cb
            cp_report['patched'][name] = ci
        reasons = {}
        for r in cp_report['skipped'].values():
            reasons[r] = reasons.get(r, 0) + 1
        print('sssr composite: patched %d, skipped %d %s' % (len(cp_report['patched']), len(cp_report['skipped']), reasons))
    if a.rc_composite:
        rcd_report = report['rc_composite'] = {'patched': {}, 'skipped': {}}
        for i, e in enumerate(ents):
            name = e[6].split(chr(92))[-1]
            if name not in gb_report['patched']:
                continue
            blob = new[i]
            try:
                rb, ri = rc_composite.apply(blob, code_lines(disassemble(blob)), shade_env=a.rc_shade_env, fill=a.rc_fill,
                                              ao_split=a.rc_ao_split, ao_b=a.rc_ao_b)
            except (LookupError, AssertionError, StopIteration) as ex:
                rcd_report['skipped'][name] = str(ex) or type(ex).__name__
                continue
            if rb is None:
                rcd_report['skipped'][name] = 'no hemisphere / cb0[187] ambient'
                continue
            new[i] = rb
            rcd_report['patched'][name] = ri
        fam, reasons = {}, {}
        for v in rcd_report['patched'].values():
            fam[v['family']] = fam.get(v['family'], 0) + 1
        for r in rcd_report['skipped'].values():
            reasons[r] = reasons.get(r, 0) + 1
        print('rc composite: patched %d %s, skipped %d %s' % (len(rcd_report['patched']), fam, len(rcd_report['skipped']), reasons))
        if a.rc_shade_env:
            sh = {}
            for v in rcd_report['patched'].values():
                k = v['shade'] if not v['shade'].startswith(('A env', 'B acc')) else v['shade'][:5]
                sh[k] = sh.get(k, 0) + 1
            print('rc shade-env: %s' % sh)
        if a.rc_ao_split:
            sa = {}
            for v in rcd_report['patched'].values():
                k = v['ao_split'][:4] if v['ao_split'].startswith('A t8') else v['ao_split']
                sa[k] = sa.get(k, 0) + 1
            print('rc ao-split: %s' % sa)
        if a.rc_ao_b:
            sb = {}
            for v in rcd_report['patched'].values():
                sb[v['ao_b']] = sb.get(v['ao_b'], 0) + 1
            print('rc ao-b: %s' % sb)
    if a.rc_lit_shadow:
        rcl_report = report['rc_lit_shadow'] = {'patched': {}, 'skipped': {}}
        for i, e in enumerate(ents):
            name = e[6].split(chr(92))[-1]
            if not name.endswith('.fpo'):
                continue
            blob = new.get(i, d[e[2]:e[2] + e[1]])
            text = disassemble(blob)
            if 'lightParamBuffer' not in text:
                continue
            try:
                lb, li = rc_composite.apply_lit_shadow(blob, code_lines(text))
            except (LookupError, AssertionError) as ex:
                rcl_report['skipped'][name] = str(ex) or type(ex).__name__
                continue
            if lb is None:
                rcl_report['skipped'][name] = 'no light loop matched'
                continue
            new[i] = lb
            rcl_report['patched'][name] = li
        reasons = {}
        for r in rcl_report['skipped'].values():
            reasons[r] = reasons.get(r, 0) + 1
        print('rc lit shadow: patched %d, skipped %d %s' % (len(rcl_report['patched']), len(rcl_report['skipped']), reasons))
    if a.pcss:
        sys.path.insert(0, a.pcss_src)
        import pcss_patch
        pc_report = report['pcss'] = {'src': a.pcss_src, 'patched': {}, 'skipped': {}}
        for i, e in enumerate(ents):
            name = e[6].split(chr(92))[-1]
            if not name.endswith('.fpo'):
                continue
            blob = new.get(i, d[e[2]:e[2] + e[1]])
            text = disassemble(blob)
            if 'sample_c' not in text:
                continue
            try:
                pb, pi = pcss_patch.apply(blob, code_lines(text))
            except (LookupError, AssertionError) as ex:
                pc_report['skipped'][name] = str(ex) or type(ex).__name__
                continue
            new[i] = pb
            pc_report['patched'][name] = pi
        fam, reasons = {}, {}
        for v in pc_report['patched'].values():
            k = v['family'] + ('' if v['pos'] else ' nopos')
            fam[k] = fam.get(k, 0) + 1
        for r in pc_report['skipped'].values():
            r = r.split(' (')[0]
            reasons[r] = reasons.get(r, 0) + 1
        print('pcss: patched %d %s, skipped %d %s' % (len(pc_report['patched']), fam, len(pc_report['skipped']), reasons))
    if a.player_ao:
        pa_report = report['player_ao'] = {'patched': {}, 'skipped': {}}
        for i, e in enumerate(ents):
            name = e[6].split(chr(92))[-1]
            if not name.endswith('.fpo'):
                continue
            blob = new.get(i, d[e[2]:e[2] + e[1]])
            text = disassemble(blob)
            if 'lightParamBuffer' not in text:
                continue
            try:
                pb, pi = playerao_patch.apply(blob, code_lines(text))
            except (LookupError, AssertionError) as ex:
                pa_report['skipped'][name] = str(ex) or type(ex).__name__
                continue
            if pb is None:
                pa_report['skipped'][name] = pi
                continue
            new[i] = pb
            pa_report['patched'][name] = pi
        shp, reasons = {}, {}
        for v in pa_report['patched'].values():
            shp[v['shapes']] = shp.get(v['shapes'], 0) + 1
        for r in pa_report['skipped'].values():
            reasons[r] = reasons.get(r, 0) + 1
        print('player ao: patched %d %s, skipped %d %s' % (len(pa_report['patched']), shp, len(pa_report['skipped']), reasons))
    os.makedirs(a.out, exist_ok=True)
    out_bnd = bnd3_rebuild(d, ents, new)
    open(os.path.join(a.out, NAME), 'wb').write(write_dcx(header, out_bnd))
    json.dump(report, open(os.path.join(a.out, 'patch_report.json'), 'w'), indent=1)
    reasons = {}
    for r in report['skipped'].values():
        reasons[r.split(' (')[0]] = reasons.get(r.split(' (')[0], 0) + 1
    print('patched %d shaders, skipped %d %s' % (len(new), len(report['skipped']), reasons))
    if a.ptde_mask:
        nb = sum(1 for v in report['patched'].values() if v.get('ptde_b'))
        print('PTDE mask applied in %d of %d patched shaders' % (nb, len(new)))
    if a.f0_lift:
        nf = sum(1 for v in report['patched'].values() if v['f0'])
        print('F0 lift applied in %d of %d patched shaders' % (nf, len(new)))
    if a.no_lightmap or sun:
        nl = sum(1 for v in lit_report.values() if 'no_lightmap' in v)
        ns = sum(1 for v in lit_report.values() if 'sun' in v)
        err = {}
        for v in lit_report.values():
            for kk in ('error', 'sun_skip'):
                if kk in v:
                    err[kk + ': ' + v[kk]] = err.get(kk + ': ' + v[kk], 0) + 1
        print('lighting: no-lightmap %d, sun lobe %d, issues %s' % (nl, ns, err))
    print('wrote', os.path.join(a.out, NAME))


if __name__ == '__main__':
    main()
