"""Field-level diff of two DrawParam bundle folders: py -3 param_set_diff.py <dirA> <dirB>"""
import os, sys, tempfile, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(MOD, 'drawparam_compare')); sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import paramlib
from souls_io import maybe_dcx, bnd3_read


def rows(data, fn):
    d = os.path.join(tempfile.gettempdir(), 'param_set_diff'); os.makedirs(d, exist_ok=True)
    p = os.path.join(d, fn); open(p, 'wb').write(data)
    try:
        return {r['id']: r for r in paramlib.read_param(p, 'dsr')[1]}
    except FileNotFoundError:
        return None


sys.stdout.reconfigure(encoding='utf-8')
A, B = sys.argv[1], sys.argv[2]
for fn in sorted(os.listdir(A)):
    if not fn.endswith('.dcx'):
        continue
    a, b = open(os.path.join(A, fn), 'rb').read(), open(os.path.join(B, fn), 'rb').read()
    print('%s  %s  %s%s' % (fn, hashlib.md5(a).hexdigest()[:8], hashlib.md5(b).hexdigest()[:8], '  same' if a == b else ''))
    if a == b:
        continue
    ea = {e['name']: e['data'] for e in bnd3_read(maybe_dcx(a))}
    eb = {e['name']: e['data'] for e in bnd3_read(maybe_dcx(b))}
    for n in ea:
        if ea[n] == eb[n]:
            continue
        pf = n.replace(chr(92), '/').split('/')[-1]
        ra, rb = rows(ea[n], pf), rows(eb[n], pf)
        if ra is None:
            print('   ', pf, 'differs (no paramdef)'); continue
        for rid in ra:
            d = {k: (ra[rid]['vals'][k], rb[rid]['vals'][k]) for k in ra[rid]['vals'] if ra[rid]['vals'][k] != rb[rid]['vals'][k]}
            if d:
                print('    %s row %d %s: %s' % (pf, rid, ra[rid]['name'], ', '.join('%s %s->%s' % (k, round(x, 4) if isinstance(x, float) else x, round(y, 4) if isinstance(y, float) else y) for k, (x, y) in d.items())))
