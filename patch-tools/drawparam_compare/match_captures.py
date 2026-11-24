"""Match every distinct captured lit-cbuffer value (FogCol, HemAmbCol_u/_d, SpcLightCol, EnvDifMapMulCol) from
dsr_dlaa.log against all DSR bank rows under candidate CPU transforms. Writes out/capture_matches.txt."""
import re, glob, os, sys, paramlib
SP = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
T = {'lin(c*a)': lambda c, a: (c/255*a/100)**2.2, 'c*a': lambda c, a: c/255*a/100}
rows = []
for p in glob.glob(os.path.join(HERE, 'raw', 'dsr', '*', '*.param')):
    fn = os.path.basename(p); bank, rr, _ = paramlib.read_param(p, 'dsr')
    if bank in ('FogBank', 'LightBank'):
        for r in rr: rows.append((fn, bank, r))
def vec(s): return tuple(float(x) for x in s.split(','))
def match(tgt, groups, scales=(1,)):
    hits = set()
    for fn, bank, r in rows:
        v = r['vals']
        for g in groups:
            if g[0] not in v: continue
            for tn, f in T.items():
                for sc in scales:
                    val = [f(v[c], v[g[3]]) * sc for c in g[:3]]
                    if all(abs(x - y) <= 0.004*max(y, 1e-4) + 2e-6 for x, y in zip(val, tgt[:3])):
                        hits.add((tn, sc, g[0][:-1] if g[0].endswith('_') else g[0]))
    return hits
out = []
fog = [g for g in [('colR', 'colG', 'colB', 'colA')]]
res = {}
for line in open(os.path.join(SP, 'fog.txt')):
    m = re.search(r'FogCol \(([^)]*)\)', line); t = vec(m.group(1))
    if max(t[:3]) < 1e-5: continue
    h = match(t, fog); key = 'fog'
    nonamb = len({x[0] for x in h}) == 1
    out.append('FogCol %s -> %s' % (t, sorted(h)))
    for x in h: res.setdefault((key, x[0]), 0); res[(key, x[0])] += 1
    res.setdefault(('fog', 'total'), 0); res[('fog', 'total')] += 1
    # w vs degRotW
    ws = set()
    for fn, bank, r in rows:
        if bank == 'FogBank' and abs(r['vals']['degRotW']/100 - t[3]) < 1e-3: ws.add('degRotW')
    out.append('   .w %.4f equals some degRotW/100: %s' % (t[3], bool(ws)))
hemg = [('colR_u', 'colG_u', 'colB_u', 'colA_u'), ('colR_d', 'colG_d', 'colB_d', 'colA_d')]
for line in open(os.path.join(SP, 'hem.txt')):
    m = re.search(r'HemAmbCol_u \(([^)]*)\) _d \(([^)]*)\)', line)
    for nm, s in (('u', m.group(1)), ('d', m.group(2))):
        t = vec(s)
        if max(t[:3]) < 1e-5: continue
        h = match(t, hemg, (1, 1.5, 2))
        out.append('HemAmb_%s %s -> %s' % (nm, t, sorted(h)))
        for x in h: res.setdefault(('hem', x[0], x[1]), 0); res[('hem', x[0], x[1])] += 1
        res.setdefault(('hem', 'total'), 0); res[('hem', 'total')] += 1
envg = [('envDif_colR', 'envDif_colG', 'envDif_colB', 'envDif_colA')]
sg = [('colR_s', 'colG_s', 'colB_s', 'colA_s')]
for line in open(os.path.join(SP, 'env.txt')):
    m = re.search(r'SpcLightCol \(([^)]*)\).*EnvDifMapMulCol \(([^)]*)\)', line)
    for nm, s, g in (('spc', m.group(1), sg), ('envdif', m.group(2), envg)):
        t = vec(s)
        if max(t[:3]) < 1e-5: continue
        h = match(t, g, (1, 1.5))
        out.append('%s %s -> %s' % (nm, t, sorted(h)))
        for x in h: res.setdefault((nm, x[0], x[1]), 0); res[(nm, x[0], x[1])] += 1
        res.setdefault((nm, 'total'), 0); res[(nm, 'total')] += 1
open(os.path.join(HERE, 'out', 'capture_matches.txt'), 'w', encoding='utf-8').write('\n'.join(out) + '\n\nSUMMARY\n' + '\n'.join('%s %d' % (k, v) for k, v in sorted(res.items(), key=str)))
for k, v in sorted(res.items(), key=str): print(k, v)
