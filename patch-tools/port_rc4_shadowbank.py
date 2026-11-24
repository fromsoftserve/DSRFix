"""Copy RC4's ShadowBank tables into the vanilla DrawParams; every other param stays vanilla.

Vanilla source: rc4_backup/param/DrawParam (the pre-RC4 copies). Output: game param/DrawParam.
Each output is checked: *_ShadowBank.param == RC4 bytes, every other entry == vanilla bytes.

    py -3 port_rc4_shadowbank.py [--install]
    py -3 port_rc4_shadowbank.py --uninstall   # vanilla DrawParams back
"""
import argparse, hashlib, os, shutil, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'metal_roughness_patch'))
import souls_io as S

RC4 = r'D:\download\Dark Souls Re-Remastered RC4 02062026\param\DrawParam'
VAN = os.path.join(HERE, 'rc4_backup', 'param', 'DrawParam')
GAME = os.path.normpath(os.path.join(HERE, '..', 'param', 'DrawParam'))


def short(n):
    return n.replace('\\', '/').split('/')[-1]


def is_shadow(n):
    return short(n).endswith('_ShadowBank.param')


def build(van_raw, rc_raw):
    header, d = S.dcx_read(van_raw)
    rc = {short(e['name']): e['data'] for e in S.bnd3_read(S.dcx_read(rc_raw)[1])}
    ents = S.bnd3_read(d)
    repl = {}
    for i, e in enumerate(ents):
        if is_shadow(e['name']):
            if short(e['name']) not in rc:
                raise SystemExit('RC4 has no ' + short(e['name']))
            repl[i] = rc[short(e['name'])]
    new = S.dcx_write(header, S.bnd3_rebuild(d, repl))
    out = S.bnd3_read(S.dcx_read(new)[1])
    assert [e['name'] for e in out] == [e['name'] for e in ents]
    for e0, e1 in zip(ents, out):
        assert e1['data'] == (rc[short(e0['name'])] if is_shadow(e0['name']) else e0['data']), e0['name']
    return new, sorted(short(ents[i]['name']) for i in repl)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--install', action='store_true')
    ap.add_argument('--uninstall', action='store_true')
    a = ap.parse_args()
    for f in sorted(os.listdir(VAN)):
        g = os.path.join(GAME, f)
        if a.uninstall:
            shutil.copy2(os.path.join(VAN, f), g); print('vanilla', f); continue
        new, names = build(open(os.path.join(VAN, f), 'rb').read(), open(os.path.join(RC4, f), 'rb').read())
        if a.install:
            open(g, 'wb').write(new)
            assert hashlib.md5(open(g, 'rb').read()).digest() == hashlib.md5(new).digest()
        print('%s %-34s %s' % ('OK ' if a.install else 'dry', f, ', '.join(names)))


if __name__ == '__main__':
    main()
