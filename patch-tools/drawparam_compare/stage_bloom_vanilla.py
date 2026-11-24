"""Stage the installed DrawParam bundles with the six ToneMapBank bloom fields put back to vanilla DSR.

    py -3 stage_bloom_vanilla.py [--base <game DrawParam dir>] [--vanilla <vanilla backup dir>] [--out staging_bloom_vanilla]

For dsr_tonemap.ini [Bloom] Mode=0 ("DSR default") to be the true vanilla bloom, the ToneMapBank bloom fields must be
DSR's own. The DLL (bloom-menu branch) converts them to PTDE's values for Mode=1 from a table built from both sets
(tools/bloom_rows/gen_bloom_rows.py), so nothing else changes: every other field, row and file stays byte-identical to
the bundle it is built on (the game folder, read only). See ../bloom-menu.md.
"""
import os, sys, argparse, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import paramlib
from souls_io import dcx_read, dcx_write, bnd3_read, bnd3_rebuild

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\param\DrawParam'
VANILLA = os.path.join(HERE, '..', 'drawparam_backup_2026-11-22')
FIELDS = ('bloomBegin', 'bloomMul', 'bloomBeginFar', 'bloomMulFar', 'bloomNearDist', 'bloomFarDist')


def parse(data, fn):
    d = os.path.join(HERE, 'out', 'stage_bv_tmp')
    os.makedirs(d, exist_ok=True)
    p = os.path.join(d, fn)
    open(p, 'wb').write(data)
    r = paramlib.read_param(p, 'dsr')
    os.remove(p)
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', default=GAME)
    ap.add_argument('--vanilla', default=VANILLA)
    ap.add_argument('--out', default=os.path.join(HERE, 'staging_bloom_vanilla'))
    o = ap.parse_args()
    out_dir = os.path.abspath(os.path.join(o.out, 'param', 'DrawParam'))
    assert os.path.normcase(out_dir).startswith(os.path.normcase(HERE)), 'staging must live under drawparam_compare'
    os.makedirs(out_dir, exist_ok=True)
    total = 0
    for bundle in sorted(os.listdir(o.base)):
        if not bundle.endswith('.parambnd.dcx'):
            continue
        raw = open(os.path.join(o.base, bundle), 'rb').read()
        hdr, bnd = dcx_read(raw)
        ents = bnd3_read(bnd)
        van = {e['name']: e['data'] for e in bnd3_read(dcx_read(open(os.path.join(o.vanilla, bundle), 'rb').read())[1])}
        repl, n = {}, 0
        for i, e in enumerate(ents):
            fn = e['name'].replace(chr(92), '/').split('/')[-1]
            if paramlib.bank_of(fn) != 'ToneMapBank':
                continue
            data = bytearray(e['data'])
            _, rows, _ = parse(e['data'], fn)
            _, vrows, _ = parse(van[e['name']], fn)
            V = {r['id']: r['vals'] for r in vrows}
            for r in rows:
                assert r['id'] in V, (bundle, fn, r['id'])
                new = {f: V[r['id']][f] for f in FIELDS if V[r['id']][f] != r['vals'][f]}
                if new:
                    paramlib.write_fields(data, r['_off'], 'ToneMapBank', 'dsr', new)
                    n += 1
            if bytes(data) != e['data']:
                repl[i] = bytes(data)
        new_bnd = bnd3_rebuild(bnd, repl)
        if not repl:
            assert new_bnd == bnd, bundle
        out = dcx_write(hdr, new_bnd) if repl else raw
        assert dcx_read(out)[1] == new_bnd
        open(os.path.join(out_dir, bundle), 'wb').write(out)
        total += n
        print('%-30s %3d rows changed  base %s  staged %s' % (bundle, n, hashlib.md5(raw).hexdigest(),
                                                            hashlib.md5(out).hexdigest()))
    print(total, 'ToneMapBank rows changed ->', out_dir)


if __name__ == '__main__':
    main()
