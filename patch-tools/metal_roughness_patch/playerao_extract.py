"""Writes composite_test --playerao input: every .fpo that differs between two bundles, as <name>.base / <name>.rc plus
list.txt (name 1 0). Also checks that the differing set equals the patched set in a patch_shaders.py report.

  py -3 playerao_extract.py BASE.dcx PLAYERAO.dcx OUTDIR [patch_report.json]
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from patch_shaders import read_dcx, bnd3_entries


def main(base, new, out, report=None):
    _, da = read_dcx(base)
    _, db = read_dcx(new)
    ea, eb = bnd3_entries(da), bnd3_entries(db)
    os.makedirs(out, exist_ok=True)
    names = []
    for x, y in zip(ea, eb):
        assert x[6] == y[6]
        a, b = da[x[2]:x[2] + x[1]], db[y[2]:y[2] + y[1]]
        if a == b:
            continue
        n = x[6].split(chr(92))[-1]
        assert n.endswith('.fpo'), n
        names.append(n)
        open(os.path.join(out, n + '.base'), 'wb').write(a)
        open(os.path.join(out, n + '.rc'), 'wb').write(b)
    open(os.path.join(out, 'list.txt'), 'w').write(''.join('%s 1 0\n' % n for n in names))
    print('%d programs differ -> %s' % (len(names), out))
    if report:
        patched = set(json.load(open(report))['player_ao']['patched'])
        print('differing set == player_ao patched set:', set(names) == patched, '(%d patched)' % len(patched))
        return set(names) == patched
    return True


if __name__ == '__main__':
    sys.exit(0 if main(*sys.argv[1:]) else 1)
