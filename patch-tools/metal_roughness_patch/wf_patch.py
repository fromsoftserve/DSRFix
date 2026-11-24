"""Workflow override for material-AO spec maps (material-ao-findings.md).

The engine sets gFC_MaterialWorkflow (cb0[85].x) from the spec texture's FORMAT: BC1 -> 0 (packed QLOC:
R rough, G metal, B refl, A AO), BC7/BC3 -> 1 (PTDE-style colour spec, A gloss). The MTD's g_MaterialWorkflow does
not override it (M[DBH] sets 0 and still broke). AO needs an alpha channel, so the AO spec maps must be BC7, and
the shader has to be told they are packed.

Tag: material_ao.py writes the LAST mip of every AO spec map as exact (1, 0, 1, 0) (BC7 mode 5 block, decodes
exactly). Before each program's `if_z cb0[85].x`:

    lv   = resinfo_uint(t1).w ; texel = ld(t1, (0, 0, lv-1, lv-1))
    tag  = dot(texel - (1,0,1,0)) < 1e-4            (same for t4 in Lerp programs, OR-ed)
    wf   = tag ? 0 : cb0[85].x ;  if_z wf

Unbound / vanilla textures never match, so everything else is untouched. Post-pass on the installed bundle.

  py -3 wf_patch.py build | install | restore
"""
import argparse, hashlib, json, os, re, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc
import patch_shaders as ps

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..', 'shader', ps.NAME))
VAR = os.path.join(HERE, 'build', 'variants')
STATE = os.path.join(VAR, 'wf_override.json')

OP = dict(add=0x00, dp4=0x11, iadd=0x1E, IF=0x1F, LD=0x2D, lt=0x31, movc=0x37, mov=0x36, OR=0x3C, resinfo=0x3D)
C = 'xyzw'


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def t_(r, c):
    return dxbc.temp_src_replicate(r, C.index(c))


def tex(slot):          # t<slot>.xyzw
    return [0x00100002 | (1 << 2) | (0xE4 << 4) | (7 << 12), slot]


def iimm1(v):
    return [0x00004001, v & 0xFFFFFFFF]


def iimm4(*v):
    return [0x00004002] + [x & 0xFFFFFFFF for x in v]


def I_(op, *ops, sat=False, extra=0):
    body = [t for o in ops for t in o]
    return (OP[op], [OP[op] | extra | ((1 + len(body)) << 24)] + body)


def tag_code(T, slot, out_c):
    """T: scratch temp. Writes the tag mask (0 / ~0) of texture slot into T.<out_c>... via T2 handled by caller."""
    return [
        I_('resinfo', dxbc.temp_dst(T, 3), iimm1(0), tex(slot), extra=(2 << 11)),     # resinfo_uint T.w = levels
        I_('iadd', dxbc.temp_dst(T, 3), t_(T, 'w'), iimm1(-1)),
        I_('mov', dxbc.temp_dst_mask(T, 'xy'), iimm4(0, 0, 0, 0)),
        I_('mov', dxbc.temp_dst(T, 2), t_(T, 'w')),
        I_('LD', dxbc.temp_dst_mask(T, 'xyzw'), dxbc.temp_src_swizzle(T, 'xyzw'), tex(slot)),
        I_('add', dxbc.temp_dst_mask(T, 'xyzw'), dxbc.temp_src_swizzle(T, 'xyzw'), dxbc.imm4(-1.0, 0.0, -1.0, 0.0)),
        I_('dp4', dxbc.temp_dst(T, 0), dxbc.temp_src_swizzle(T, 'xyzw'), dxbc.temp_src_swizzle(T, 'xyzw')),
        I_('lt', dxbc.temp_dst(T, 0), t_(T, 'x'), dxbc.imm1(1e-4)),
    ]


def patch(blob, name):
    lines = ps.code_lines(ps.disassemble(blob).replace('\0', ''))
    ifs = [i for i, l in enumerate(lines) if l == 'if_z cb0[85].x']
    assert len(ifs) == 1, (name, ifs)
    slots = [1] + ([4] if any(re.search(r', t4\.', l) for l in lines) else [])     # t4 = g_Specular_2 (blended)
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    si = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[si][1])
    ci = [n for n, (op, _) in enumerate(I) if op not in dxbc.DECL_OPS]
    assert len(ci) == len(lines)
    ti = next(n for n, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    T = I[ti][1][1]
    U = T + 1
    I[ti] = (dxbc.OP_DCL_TEMPS, [I[ti][1][0], T + 2])
    code = []
    for k, s in enumerate(slots):
        code += tag_code(T, s, 'x')
        code.append(I_('mov', dxbc.temp_dst(U, k), t_(T, 'x')))
    if len(slots) == 2:
        code.append(I_('OR', dxbc.temp_dst(U, 0), t_(U, 'x'), t_(U, 'y')))
    code.append(I_('movc', dxbc.temp_dst(U, 0), t_(U, 'x'), iimm1(0), dxbc.cb_src(0, 85, 'xxxx')))
    n = ci[ifs[0]]
    assert I[n][0] == OP['IF']
    I[n] = (OP['IF'], [OP['IF'] | (3 << 24), 0x00100002 | (2 << 2) | (0 << 4), U])      # if_z U.x
    I[n:n] = code
    ch[si] = (b'SHEX', dxbc.join_instructions(ver, I))
    if b'STAT' in names:
        k = names.index(b'STAT')
        st = bytearray(ch[k][1])
        ic, tc = struct.unpack('<II', st[:8])
        st[:8] = struct.pack('<II', ic + len(code), tc + 2)
        ch[k] = (b'STAT', bytes(st))
    return dxbc.build(ch), slots


def build(a):
    base = GAME
    if os.path.exists(STATE):
        s = json.load(open(STATE))
        if md5(GAME) == s['out_md5']:
            base = s['backup']
    base_md5 = md5(base)
    h, d = ps.read_dcx(base)
    ents = ps.bnd3_entries(d)
    new, rep = {}, {}
    for j, e in enumerate(ents):
        blob = d[e[2]:e[2] + e[1]]
        name = e[6].split('\\')[-1]
        txt = ps.disassemble(blob).replace('\0', '')
        if 'if_z cb0[85].x' not in txt or not re.search(r', t1\.', txt):
            continue
        new[j], rep[name] = patch(blob, name)
    if a.validate:
        import validate
        dev, hr = validate.make_device(1)
        if dev is None:
            dev, hr = validate.make_device(5)
        assert dev, 'no D3D11 device 0x%x' % hr
        bad = [(ents[j][6], hex(r)) for j in new for r in [validate.create_ps(dev, new[j])] if r != 0]
        assert not bad, bad[:3]
        print('CreatePixelShader ok for %d programs' % len(new))
    out = os.path.join(VAR, '%s_wf.dcx' % base_md5[:8])
    open(out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    bak = os.path.join(VAR, 'pre_wf_%s.dcx' % base_md5[:8])
    if not os.path.exists(bak):
        shutil.copy2(base, bak)
    st = dict(base_md5=base_md5, backup=bak, out=out, out_md5=md5(out), programs=len(new),
              lerp_t4=sum(1 for v in rep.values() if 4 in v))
    json.dump(st, open(STATE, 'w'), indent=1)
    print('patched %d programs (%d also check t4) on base %s -> %s (%s)' % (
        len(new), st['lerp_t4'], base_md5[:8], out, st['out_md5'][:8]))


def install(_):
    s = json.load(open(STATE))
    cur = md5(GAME)
    if cur == s['out_md5']:
        print('already installed'); return
    if cur != s['base_md5']:
        sys.exit('installed bundle %s is not the build base %s; rebuild first' % (cur[:8], s['base_md5'][:8]))
    shutil.copy2(s['out'], GAME)
    assert md5(GAME) == s['out_md5']
    print('installed %s (restore with: py -3 wf_patch.py restore)' % s['out_md5'][:8])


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
    ap.add_argument('--no-validate', dest='validate', action='store_false')
    a = ap.parse_args()
    {'build': build, 'install': install, 'restore': restore}[a.cmd](a)
