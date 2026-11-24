"""List a (DCX'd) BND3 and optionally extract entries / nested bnds.
usage: py -3 lsbnd.py <file> [outdir]"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S


def walk(d, out, depth=0):
    for e in S.bnd3_read(d):
        print('  ' * depth + '%s\t%d\t%s' % (e['id'], len(e['data']), e['name']))
        data = e['data']
        if data[:4] == b'DCX\0':
            data = S.dcx_any(data)
        if out:
            fn = e['name'].replace('\\', '/').split('/')[-1]
            os.makedirs(out, exist_ok=True)
            open(os.path.join(out, fn), 'wb').write(data)
        if data[:4] == b'BND3':
            walk(data, out and os.path.join(out, e['name'].replace('\\', '/').split('/')[-1] + '_'), depth + 1)


if __name__ == '__main__':
    raw = open(sys.argv[1], 'rb').read()
    walk(S.dcx_any(raw), sys.argv[2] if len(sys.argv) > 2 else None)
