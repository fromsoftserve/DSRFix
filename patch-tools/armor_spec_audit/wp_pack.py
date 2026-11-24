"""Weapons lane: stage the rebuilt textures into COPIES of the live WP_* archives. Never touches the game folder.

    py -3 wp_pack.py build     live parts/WP_*.partsbnd.dcx + work/wp/spec/*.dds + work/wp/normal/*.dds
                               -> staged_wp/parts/<archive>, staged_wp/manifest.json
Spec TPF format byte: 38 (BC7) for BC7 DDS, the original byte for BC1 (DXT1) DDS; normals keep their byte.
TPF mip byte follows the new DDS. Verification: every non-TPF entry byte-identical, every TPF keeps the same
texture names, every non-replaced texture byte-identical (data + format), every replaced one equals the built DDS
and decodes. Install/restore are the main session's job (pack.py install pattern); this script has neither.
"""
import sys, os, json, hashlib, struct, glob
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

STAGE = os.path.join(HERE, 'staged_wp', 'parts')
MAN = os.path.join(HERE, 'staged_wp', 'manifest.json')
BC7_TPF = 38
md5 = lambda b: hashlib.md5(b).hexdigest()


def dds_mips(d):
    return max(1, struct.unpack_from('<I', d, 28)[0])


def new_textures():
    out = {}
    for p in glob.glob(os.path.join(WORK, 'wp', 'spec', '*.dds')):
        out[os.path.basename(p)[:-4]] = ('spec', open(p, 'rb').read())
    for p in glob.glob(os.path.join(WORK, 'wp', 'normal', '*.dds')):
        out[os.path.basename(p)[:-4]] = ('normal', open(p, 'rb').read())
    return out


def build():
    new = new_textures()
    os.makedirs(STAGE, exist_ok=True)
    man = {}
    for f in sorted(os.listdir(PARTS)):
        if not (f.startswith('WP_') and f.endswith('.partsbnd.dcx')): continue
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
                    fmt = x['format']
                    if kind == 'spec' and dds[84:88] == b'DX10':
                        fmt = BC7_TPF
                    tr[x['name']] = (fmt, dds)
            if tr:
                t = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(t)):
                    if x['name'] in tr:
                        t[0x10 + x['_k'] * 0x14 + 10] = dds_mips(tr[x['name']][1])
                repl[i] = bytes(t); touched += sorted(tr)
        if not repl: continue
        out = S.dcx_write(header, S.bnd3_rebuild(d, repl))
        e1s = S.bnd3_read(S.dcx_read(out)[1])
        assert len(e1s) == len(ents), f
        for e0, e1 in zip(ents, e1s):
            assert e0['name'] == e1['name'], f
            if e0['data'][:4] != b'TPF\0':
                assert e0['data'] == e1['data'], f; continue
            t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
            t1 = S.tpf_read(e1['data'])
            assert sorted(t0) == sorted(x['name'] for x in t1), f
            for x in t1:
                if x['name'] in new and x['name'] in touched:
                    assert x['dds'] == new[x['name']][1], (f, x['name'])
                    dx = x['dds'][84:88]
                    want = {b'DXT1': {0}, b'ATI2': {36}}.get(dx) if dx != b'DX10' else                         {98: {38}, 83: {36}}[struct.unpack_from('<I', x['dds'], 128)[0]]
                    assert x['format'] in want, (f, x['name'], x['format'], dx)
                    decode(x['dds'])
                else:
                    assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format'], (f, x['name'])
        open(os.path.join(STAGE, f), 'wb').write(out)
        man[f] = dict(live=md5(raw), staged=md5(out), textures=touched)
    json.dump(man, open(MAN, 'w'), indent=1)
    used = {t for m in man.values() for t in m['textures']}
    print('staged %d archives; %d/%d new textures placed; unused: %s' % (len(man), len(used), len(new), sorted(set(new) - used)))


def verify():
    """Re-check staged archives against the live ones still matching the manifest's live md5."""
    man = json.load(open(MAN)); bad = []
    for f, m in man.items():
        cur = md5(open(os.path.join(PARTS, f), 'rb').read())
        st = md5(open(os.path.join(STAGE, f), 'rb').read())
        if cur != m['live'] or st != m['staged']: bad.append((f, cur == m['live'], st == m['staged']))
    print('manifest entries', len(man), 'mismatches', bad)


if __name__ == '__main__':
    {'build': build, 'verify': verify}[sys.argv[1]]()
