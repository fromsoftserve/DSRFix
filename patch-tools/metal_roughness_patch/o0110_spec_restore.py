"""o0110 (chest) spec map fix, 2026-11-23.

The obj _Spec sweep moved o0110 to P_DullLeather[DSB]_Edge.mtd (explicit workflow 0 = packed).
RC4 had replaced o0110_s with a grey PTDE-colour BC7 map, which then reads as roughness/metal
~0.16 -> glossy half-metal glow. This puts the vanilla packed DXT1 o0110_s (from rc4_backup)
back into the installed archive and leaves the MTD swap in place.

  py -3 o0110_spec_restore.py build     -> work/o0110fix/o0110.objbnd.dcx (+ checks)
  py -3 o0110_spec_restore.py install   (game closed; backs up the installed archive first)
  py -3 o0110_spec_restore.py restore   (puts the pre-fix archive back)
"""
import sys, os, shutil, struct, hashlib
import souls_io as S
from obj_spec_swap import dcx_read, game_running

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
GAME = os.path.dirname(MOD)
LIVE = os.path.join(GAME, 'obj', 'o0110.objbnd.dcx')
VANILLA = os.path.join(MOD, 'rc4_backup', 'obj', 'o0110.objbnd.dcx')
OUT = os.path.join(HERE, 'work', 'o0110fix', 'o0110.objbnd.dcx')
BACKUP = os.path.join(MOD, 'o0110_spec_backup_2026-11-23', 'o0110.objbnd.dcx')
TEX = 'o0110_s'
EXPECT_LIVE = 'd555c96333218750fe92ecd25172837d'  # obj spec sweep build


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def tpf_of(path):
    raw = open(path, 'rb').read()
    hdr, data = dcx_read(raw)
    ents = S.bnd3_read(data)
    idx = [i for i, e in enumerate(ents) if e['name'].lower().endswith('.tpf')]
    assert len(idx) == 1, [e['name'] for e in ents]
    return hdr, data, ents, idx[0]


def tex(tpf, name):
    t = [x for x in S.tpf_read(tpf) if x['name'] == name]
    assert len(t) == 1, name
    return t[0]


def build():
    _, _, vents, vi = tpf_of(VANILLA)
    vt = tex(vents[vi]['data'], TEX)
    # rc4_backup stores 0 in the TPF mip byte; the installed archive stores the real count
    vmips = struct.unpack_from('<I', vt['dds'], 28)[0]
    hdr, data, ents, i = tpf_of(LIVE)
    tpf = ents[i]['data']
    lt = tex(tpf, TEX)
    print('live  %s: fmt %d, %d bytes, dds %s' % (TEX, lt['format'], len(lt['dds']), lt['dds'][84:88]))
    print('vanilla %s: fmt %d, %d bytes, dds %s, mips %d' % (TEX, vt['format'], len(vt['dds']), vt['dds'][84:88], vmips))
    ntpf = bytearray(S.tpf_rebuild(tpf, {TEX: (vt['format'], vt['dds'])}))
    ntpf[0x10 + lt['_k'] * 0x14 + 10] = vmips
    ndata = S.bnd3_rebuild(data, {i: bytes(ntpf)})
    out = S.dcx_write(hdr, ndata)
    # checks: round trip, only o0110_s changed, FLVER untouched
    _, d2 = dcx_read(out)
    e2 = S.bnd3_read(d2)
    assert [e['name'] for e in e2] == [e['name'] for e in ents]
    for k, (a, b) in enumerate(zip(ents, e2)):
        if k != i:
            assert a['data'] == b['data'], a['name']
    old = {t['name']: t for t in S.tpf_read(tpf)}
    for t in S.tpf_read(e2[i]['data']):
        if t['name'] == TEX:
            assert t['dds'] == vt['dds'] and t['format'] == vt['format']
        else:
            assert t['dds'] == old[t['name']]['dds'] and t['format'] == old[t['name']]['format'], t['name']
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, 'wb').write(out)
    print('built', OUT, md5(OUT))


def install():
    assert not game_running(), 'close the game first'
    assert os.path.exists(OUT), 'run build first'
    if not os.path.exists(BACKUP):
        assert md5(LIVE) == EXPECT_LIVE, 'installed o0110 is not the expected sweep build'
        os.makedirs(os.path.dirname(BACKUP), exist_ok=True)
        shutil.copy2(LIVE, BACKUP)
    shutil.copy2(OUT, LIVE)
    assert md5(LIVE) == md5(OUT)
    print('installed', md5(LIVE), '; backup', BACKUP)


def restore():
    assert not game_running(), 'close the game first'
    shutil.copy2(BACKUP, LIVE)
    print('restored', md5(LIVE))


if __name__ == '__main__':
    {'build': build, 'install': install, 'restore': restore}[sys.argv[1]]()
