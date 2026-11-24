"""Rebase the PTDE spec-mask parts archives onto Dark Souls Re-Remastered RC4.

For each archive in original/parts_manifest.json whose RC4 copy differs from vanilla:
take the RC4 archive and replace only our edited `_s` textures (taken from the current
build/parts archive). Everything else (RC4 meshes, normal and diffuse maps) is kept
byte-identical. The merged file becomes manifest[...]['built']; the previous build hash
goes to ['prior'] so install.ps1 / uninstall.ps1 keep working. The vanilla-based builds
are moved to build/parts_vanillabase/.

    py -3 merge_rc4_parts.py [--install]
"""
import argparse, hashlib, json, os, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

HERE = os.path.dirname(os.path.abspath(__file__))
RC4 = r'D:\download\Dark Souls Re-Remastered RC4 02062026\parts'
GAME_PARTS = os.path.join(HERE, '..', '..', 'parts')
BUILD = os.path.join(HERE, 'build', 'parts')
KEEP = os.path.join(HERE, 'build', 'parts_vanillabase')
MANIFEST = os.path.join(HERE, 'original', 'parts_manifest.json')


def md5(b):
    return hashlib.md5(b).hexdigest()


def tex_map(d):
    out = {}
    for e in S.bnd3_read(d):
        if e['data'][:4] == b'TPF\0':
            tpf = e['data']
            for k, x in enumerate(S.tpf_read(tpf)):
                o = 0x10 + x['_k'] * 0x14
                out[x['name']] = (x['format'], tpf[o + 10], x['dds'])  # fmt, mips byte, dds
    return out


def merge(rc_raw, built_raw, texs):
    header, d = S.dcx_read(rc_raw)
    mine = tex_map(S.dcx_read(built_raw)[1])
    ents = S.bnd3_read(d)
    repl, done = {}, set()
    for i, e in enumerate(ents):
        if e['data'][:4] != b'TPF\0':
            continue
        names = {x['name'] for x in S.tpf_read(e['data'])}
        tr = {t: mine[t][::2] for t in texs if t in names}
        if not tr:
            continue
        out = bytearray(S.tpf_rebuild(e['data'], tr))
        for x in S.tpf_read(bytes(out)):
            if x['name'] in tr:
                out[0x10 + x['_k'] * 0x14 + 10] = mine[x['name']][1]  # mip count must match our dds
        repl[i] = bytes(out)
        done |= set(tr)
    missing = set(texs) - done
    new = S.dcx_write(header, S.bnd3_rebuild(d, repl))
    # verify: our textures are ours, every other texture and entry is RC4 byte-for-byte
    nd = S.dcx_read(new)[1]
    a, b = S.bnd3_read(d), S.bnd3_read(nd)
    assert [e['name'] for e in a] == [e['name'] for e in b]
    for e0, e1 in zip(a, b):
        if e0['data'][:4] != b'TPF\0':
            assert e0['data'] == e1['data'], e0['name']
            continue
        t1 = {x['name']: x['dds'] for x in S.tpf_read(e1['data'])}
        for x in S.tpf_read(e0['data']):
            want = mine[x['name']][2] if x['name'] in done else x['dds']
            assert t1[x['name']] == want, x['name']
    return new, missing


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--install', action='store_true')
    args = ap.parse_args()
    man = json.load(open(MANIFEST))
    os.makedirs(KEEP, exist_ok=True)
    stats = {'merged': 0, 'rc4_is_vanilla': 0, 'no_rc4': 0, 'already': 0}
    warn = []
    for a, row in sorted(man.items()):
        rp = os.path.join(RC4, a)
        if not os.path.exists(rp):
            stats['no_rc4'] += 1; continue
        rc_raw = open(rp, 'rb').read()
        if md5(rc_raw) == row['vanilla']:
            stats['rc4_is_vanilla'] += 1; continue
        if row.get('rc4') == md5(rc_raw):
            stats['already'] += 1; continue
        bp = os.path.join(BUILD, a)
        built_raw = open(bp, 'rb').read()
        assert md5(built_raw) == row['built'], a + ': build/parts does not match manifest'
        new, missing = merge(rc_raw, built_raw, row['textures'])
        if missing:
            warn.append((a, sorted(missing)))
        shutil.copy2(bp, os.path.join(KEEP, a))
        open(bp, 'wb').write(new)
        prior = row.setdefault('prior', [])
        if row['built'] not in prior:
            prior.append(row['built'])
        row['built'] = md5(new)
        row['rc4'] = md5(rc_raw)
        if args.install:
            g = os.path.join(GAME_PARTS, a)
            cur = md5(open(g, 'rb').read())
            assert cur in [row['vanilla'], row['rc4']] + prior, a + ': game file modified elsewhere'
            open(g, 'wb').write(new)
            assert md5(open(g, 'rb').read()) == row['built']
        json.dump(man, open(MANIFEST, 'w'), indent=1)  # after every archive: crash-safe
        stats['merged'] += 1
    print(stats)
    for a, m in warn:
        print('WARN %s: our texture not present in RC4 archive: %s' % (a, m))


if __name__ == '__main__':
    main()
