"""Stage / install / restore the pilot textures.

    py -3 pack.py build     live parts archives + work/spec/*.dds (TPF byte 38) + work/normal/*.dds (format kept)
                            -> staged/parts/<archive>; verifies every other byte-identical entry/texture
    py -3 pack.py install   (game closed) backs up the live archives to backup/parts once, copies staged ones in
    py -3 pack.py restore   copies backup/parts back
Manifest: staged/manifest.json (live md5, staged md5, replaced textures).
"""
import sys, os, json, hashlib, shutil, struct, glob
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

STAGE = os.path.join(HERE, 'staged', 'parts'); BACK = os.path.join(HERE, 'backup', 'parts')
MAN = os.path.join(HERE, 'staged', 'manifest.json')
BC7_TPF = 38
md5 = lambda b: hashlib.md5(b).hexdigest()


def dds_mips(d):
    return max(1, struct.unpack_from('<I', d, 28)[0])


def new_textures():
    out = {}
    for p in glob.glob(os.path.join(WORK, 'spec', '*.dds')):
        out[os.path.basename(p)[:-4]] = ('spec', open(p, 'rb').read())
    for p in glob.glob(os.path.join(WORK, 'normal', '*.dds')):
        out[os.path.basename(p)[:-4]] = ('normal', open(p, 'rb').read())
    return out


def build():
    new = new_textures()
    os.makedirs(STAGE, exist_ok=True)
    man = {}
    for f in sorted(os.listdir(PARTS)):
        if not f.endswith('.partsbnd.dcx'): continue
        raw = open(os.path.join(PARTS, f), 'rb').read()
        header, d = S.dcx_read(raw)
        ents = S.bnd3_read(d)
        repl, touched = {}, []
        for i, e in enumerate(ents):
            if e['data'][:4] != b'TPF\0': continue
            tr = {}
            for x in S.tpf_read(e['data']):
                if x['name'] in new:
                    kind, dds = new[x['name']]
                    tr[x['name']] = (BC7_TPF if kind == 'spec' else x['format'], dds)
            if tr:
                t = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(t)):           # TPF entry mip byte must match the new DDS
                    if x['name'] in tr:
                        t[0x10 + x['_k'] * 0x14 + 10] = dds_mips(tr[x['name']][1])
                repl[i] = bytes(t); touched += sorted(tr)
        if not repl: continue
        out = S.dcx_write(header, S.bnd3_rebuild(d, repl))
        # verify
        for e0, e1 in zip(ents, S.bnd3_read(S.dcx_read(out)[1])):
            if e0['data'][:4] != b'TPF\0':
                assert e0['data'] == e1['data'], f; continue
            t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
            t1 = S.tpf_read(e1['data'])
            assert sorted(t0) == sorted(x['name'] for x in t1), f
            for x in t1:
                if x['name'] in new:
                    assert x['dds'] == new[x['name']][1], (f, x['name'])
                    decode(x['dds'])                    # decodes
                else:
                    assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format'], (f, x['name'])
        open(os.path.join(STAGE, f), 'wb').write(out)
        man[f] = dict(live=md5(raw), staged=md5(out), textures=touched)
    json.dump(man, open(MAN, 'w'), indent=1)
    used = {t for m in man.values() for t in m['textures']}
    print('staged %d archives; %d/%d new textures placed; unused: %s' % (len(man), len(used), len(new), sorted(set(new) - used)))


def game_running():
    import subprocess
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def install():
    if game_running(): raise SystemExit('game is running; close it first')
    man = json.load(open(MAN)); os.makedirs(BACK, exist_ok=True)
    for f, m in man.items():
        live = os.path.join(PARTS, f)
        cur = md5(open(live, 'rb').read())
        if cur == m['staged']: continue
        if cur != m['live']: raise SystemExit('%s changed since build (%s); rebuild' % (f, cur))
        b = os.path.join(BACK, f)
        if not os.path.exists(b): shutil.copy2(live, b)
    for f, m in man.items():
        shutil.copy2(os.path.join(STAGE, f), os.path.join(PARTS, f))
        assert md5(open(os.path.join(PARTS, f), 'rb').read()) == m['staged'], f
    print('installed %d archives (backup in %s)' % (len(man), BACK))


def restore():
    if game_running(): raise SystemExit('game is running; close it first')
    n = 0
    for f in os.listdir(BACK):
        shutil.copy2(os.path.join(BACK, f), os.path.join(PARTS, f)); n += 1
    print('restored %d archives' % n)


if __name__ == '__main__':
    {'build': build, 'install': install, 'restore': restore}[sys.argv[1]]()
