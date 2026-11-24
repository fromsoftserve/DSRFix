"""POM routing check (pom-findings.md section 1). Throwaway debug bundle; not part of the mod.

Takes the currently INSTALLED FLVER pixel-shader bundle and, in the 18 programs that really run POM
(read gFC_ParallaxParams, cb0[82]), overwrites the final colour right before `ret`:
    magenta  = POM program, ParallaxParams.x > 0  (POM active)
    cyan     = POM program, ParallaxParams.x == 0 (POM program, but scale 0)
Everything else (o0.w, o1, every other program) is untouched.

  py -3 pom_routing_tint.py build      # -> build/variants/pom_routing_tint.dcx (+ backup of the installed bundle)
  py -3 pom_routing_tint.py install    # backs up the installed bundle, installs the tint bundle
  py -3 pom_routing_tint.py restore    # puts the backed-up bundle back (only if the tint bundle is still installed)
"""
import hashlib, json, os, re, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc
import patch_shaders as ps

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..', 'shader', ps.NAME))
OUT = os.path.join(HERE, 'build', 'variants', 'pom_routing_tint.dcx')
STATE = os.path.join(HERE, 'build', 'variants', 'pom_routing_tint.json')

OP_LT, OP_MOVC, OP_RET = 0x31, 0x37, 0x3E


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def out_dst(reg, comps):
    mask = sum(1 << 'xyzw'.index(c) for c in comps)
    return [0x00100002 | (mask << 4) | (2 << 12), reg]          # type OUTPUT


OP_SAMPLE_L = 0x48


def in_src(reg, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00100002 | (1 << 2) | (sw << 4) | (1 << 12), reg]   # type INPUT


def tint(blob, uv_reg=None, gray=False):
    """uv_reg None: routing mode (magenta scale>0 / cyan scale 0).
    uv_reg = vN (the UV the POM march starts from): relief mode, colour by the height map at the unparallaxed UV:
      magenta 0.001 < t10.x < 0.999 (real relief) / yellow t10.x <= 0.001 (flat top, POM no-op) /
      green t10.x >= 0.999 (flat full depth: uniform UV shift) / cyan scale == 0."""
    ch = dxbc.chunks(blob)
    names = [c[0] for c in ch]
    i = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[i][1])
    rets = [k for k, (op, _) in enumerate(I) if op == OP_RET]
    assert rets == [len(I) - 1], 'expected a single final ret'
    k = next(k for k, (op, _) in enumerate(I) if op == dxbc.OP_DCL_TEMPS)
    t = I[k][1][1]
    I[k] = (dxbc.OP_DCL_TEMPS, [I[k][1][0], t + (1 if uv_reg is None else 2)])
    if uv_reg is None:
        add = [
            dxbc.instr(OP_LT, dxbc.temp_dst(t, 0), dxbc.imm1(0.0), dxbc.cb_src(0, 82, 'xxxx')),
            dxbc.instr(OP_MOVC, out_dst(0, 'xyz'), dxbc.temp_src_replicate(t, 0),
                       dxbc.imm4(1, 0, 1, 0), dxbc.imm4(0, 1, 1, 0)),
        ]
    elif gray:   # height view: o0 = t10.x as grayscale (white = deep), cyan where scale == 0
        res = [0x00100002 | (1 << 2) | (0xE4 << 4) | (7 << 12), 10]
        smp = [0x00100000 | (6 << 12), 10]
        add = [
            dxbc.instr(OP_SAMPLE_L, dxbc.temp_dst(t, 0), in_src(uv_reg, 'xyxx'), res, smp, dxbc.imm1(0.0)),
            dxbc.instr(OP_LT, dxbc.temp_dst(t, 3), dxbc.imm1(0.0), dxbc.cb_src(0, 82, 'xxxx')),
            dxbc.instr(OP_MOVC, out_dst(0, 'xyz'), dxbc.temp_src_replicate(t, 3),
                       dxbc.temp_src_replicate(t, 0), dxbc.imm4(0, 1, 1, 0)),
        ]
    else:
        u = t + 1
        res = [0x00100002 | (1 << 2) | (0xE4 << 4) | (7 << 12), 10]   # t10.xyzw
        smp = [0x00100000 | (6 << 12), 10]                             # s10
        add = [
            dxbc.instr(OP_SAMPLE_L, dxbc.temp_dst(t, 0), in_src(uv_reg, 'xyxx'), res, smp, dxbc.imm1(0.0)),
            dxbc.instr(OP_LT, dxbc.temp_dst(t, 1), dxbc.imm1(0.001), dxbc.temp_src_replicate(t, 0)),
            dxbc.instr(OP_LT, dxbc.temp_dst(t, 2), dxbc.temp_src_replicate(t, 0), dxbc.imm1(0.999)),
            dxbc.instr(OP_LT, dxbc.temp_dst(t, 3), dxbc.imm1(0.0), dxbc.cb_src(0, 82, 'xxxx')),
            dxbc.instr(OP_MOVC, dxbc.temp_dst_mask(u, 'xyz'), dxbc.temp_src_replicate(t, 2),
                       dxbc.imm4(1, 0, 1, 0), dxbc.imm4(0, 1, 0, 0)),
            dxbc.instr(OP_MOVC, dxbc.temp_dst_mask(u, 'xyz'), dxbc.temp_src_replicate(t, 1),
                       dxbc.temp_src_swizzle(u, 'xyzx'), dxbc.imm4(1, 1, 0, 0)),
            dxbc.instr(OP_MOVC, out_dst(0, 'xyz'), dxbc.temp_src_replicate(t, 3),
                       dxbc.temp_src_swizzle(u, 'xyzx'), dxbc.imm4(0, 1, 1, 0)),
        ]
    I[-1:-1] = add
    ch[i] = (b'SHEX', dxbc.join_instructions(ver, I))
    return dxbc.build(ch)


def build(relief=False, gray=False):
    base = GAME
    if os.path.exists(STATE):                       # rebuild: always from the pre-tint bundle
        s = json.load(open(STATE))
        if md5(GAME) in (s['tint_md5'], s['base_md5']):
            base = s['backup']
    base_md5 = md5(base)
    h, d = ps.read_dcx(base)
    ents = ps.bnd3_entries(d)
    new, done = {}, []
    for j, e in enumerate(ents):
        blob = d[e[2]:e[2] + e[1]]
        txt = ps.disassemble(blob).replace('\0', '')
        if not re.search(r'gFC_ParallaxParams;\s*// Offset:\s*\d+ Size:\s*\d+\s*\n', txt):
            continue
        assert 'cb0[82].x' in txt
        uv = None
        if relief or gray:
            m = re.search(r'sample_d_indexable\(texture2d\)\S* r\d+\.\w+, v(\d+)\.xyxx, t10\.', txt)
            uv = int(m.group(1))
        nb = tint(blob, uv, gray)
        nt = ps.disassemble(nb).replace('\0', '')
        assert 'movc o0.xyz' in nt, e[6]
        new[j] = nb
        done.append(e[6].split('\\')[-1])
    assert len(done) == 18, len(done)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    bak = os.path.join(HERE, 'build', 'variants', 'pre_pomtint_%s.dcx' % base_md5[:8])
    if not os.path.exists(bak):
        shutil.copy2(GAME, bak)
    json.dump({'base_md5': base_md5, 'backup': bak, 'tint_md5': md5(OUT), 'programs': done},
              open(STATE, 'w'), indent=1)
    print('tinted %d programs on base %s -> %s (%s)' % (len(done), base_md5[:8], OUT, md5(OUT)[:8]))
    print('backup of installed bundle:', bak)


def install():
    s = json.load(open(STATE))
    cur = md5(GAME)
    if cur != s['base_md5']:
        sys.exit('installed bundle %s is not the build base %s; rebuild first' % (cur[:8], s['base_md5'][:8]))
    assert md5(s['backup']) == s['base_md5']
    shutil.copy2(OUT, GAME)
    assert md5(GAME) == s['tint_md5']
    print('installed tint bundle %s (restore with: py -3 pom_routing_tint.py restore)' % s['tint_md5'][:8])


def restore():
    s = json.load(open(STATE))
    cur = md5(GAME)
    if cur == s['base_md5']:
        print('already restored (%s)' % cur[:8]); return
    if cur != s['tint_md5']:
        sys.exit('installed bundle %s is neither the tint nor its base; something else replaced it, not touching' % cur[:8])
    shutil.copy2(s['backup'], GAME)
    assert md5(GAME) == s['base_md5']
    print('restored %s' % s['base_md5'][:8])


if __name__ == '__main__':
    {'build': build, 'build-relief': lambda: build(True), 'build-height': lambda: build(gray=True), 'install': install, 'restore': restore}[sys.argv[1]]()
