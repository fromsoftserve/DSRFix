"""Field-level diff of a staged DrawParam set against the bundles in the game folder (read only).

    py -3 verify_staging.py staging_bloom [allowed field,...]

Prints every differing (area, bank, row, field) count by field, plus whole-file md5s, and exits non-zero if a field
outside the allowed list differs or a bundle differs outside param data."""
import os, sys, hashlib, collections
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import paramlib
from souls_io import dcx_read, bnd3_read

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\param\DrawParam'


def rows(data, fn):
    d = os.path.join(HERE, 'out', 'verify_tmp')
    os.makedirs(d, exist_ok=True)
    p = os.path.join(d, fn)
    open(p, 'wb').write(data)
    _, rs, _ = paramlib.read_param(p, 'dsr')
    os.remove(p)
    return {r['id']: r['vals'] for r in rs}


def main():
    stage = os.path.join(HERE, sys.argv[1], 'param', 'DrawParam')
    allowed = set(sys.argv[2].split(',')) if len(sys.argv) > 2 else None
    by_field = collections.Counter()
    bad = []
    for fn in sorted(os.listdir(stage)):
        a = open(os.path.join(GAME, fn), 'rb').read()
        b = open(os.path.join(stage, fn), 'rb').read()
        print('%s  installed %s  staged %s%s' % (fn, hashlib.md5(a).hexdigest(), hashlib.md5(b).hexdigest(),
                                                 '  (identical)' if a == b else ''))
        if a == b:
            continue
        ea = {e['name']: e['data'] for e in bnd3_read(dcx_read(a)[1])}
        eb = {e['name']: e['data'] for e in bnd3_read(dcx_read(b)[1])}
        assert ea.keys() == eb.keys(), fn
        for name in ea:
            if ea[name] == eb[name]:
                continue
            pf = name.replace(chr(92), '/').split('/')[-1]
            ra, rb = rows(ea[name], pf), rows(eb[name], pf)
            assert ra.keys() == rb.keys(), (fn, pf)
            for rid in ra:
                for k in ra[rid]:
                    if ra[rid][k] != rb[rid][k]:
                        by_field[(paramlib.bank_of(pf), k)] += 1
                        if allowed is not None and k not in allowed:
                            bad.append((fn, pf, rid, k, ra[rid][k], rb[rid][k]))
    for (bank, k), n in sorted(by_field.items()):
        print('  %-22s %-16s %4d rows' % (bank, k, n))
    if bad:
        print('UNEXPECTED FIELDS:', bad[:20])
        return 1
    print('OK: only allowed fields differ' if allowed else 'done')
    return 0


if __name__ == '__main__':
    sys.exit(main())
