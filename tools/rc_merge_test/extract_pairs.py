# Usage: py -3 extract_pairs.py <base.dcx> <variant.dcx> <variant patch_report.json> <out dir>  (for composite_test.exe)
# Writes <name>.base / <name>.rc for every .fpo that differs between two shader bundles, plus list.txt
import sys, os, json
sys.path.insert(0, r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\dsrr shader mod\metal_roughness_patch')
import patch_shaders as P
base, var, report, out = sys.argv[1:5]
_, bd = P.read_dcx(base); _, vd = P.read_dcx(var)
BE, VE = P.bnd3_entries(bd), P.bnd3_entries(vd)
r = json.load(open(report))
comp = r.get('rc_composite', {}).get('patched', {}); lit = r.get('rc_lit_shadow', {}).get('patched', {})
lst = []
for e, f in zip(BE, VE):
    n = e[6].split(chr(92))[-1]
    a, b = bd[e[2]:e[2]+e[1]], vd[f[2]:f[2]+f[1]]
    if a == b: continue
    open(os.path.join(out, n + '.base'), 'wb').write(a); open(os.path.join(out, n + '.rc'), 'wb').write(b)
    lst.append('%s %d %d' % (n, n in comp, n in lit))
open(os.path.join(out, 'list.txt'), 'w').write('\n'.join(lst) + '\n')
print(len(lst), 'pairs')
