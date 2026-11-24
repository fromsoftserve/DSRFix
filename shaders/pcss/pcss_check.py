# Static proof that a --pcss bundle only inserts code (docs/pcss.md "Verification"):
#   py -3 pcss_check.py <base bundle (same flags without --pcss)> <pcss bundle> [--extract DIR]
# --extract also writes DIR/list.txt (name family) + <name>.base / <name>.pcss for tools/rc_merge_test/pcss_test.
# For every program: non-target programs and non-.fpo entries must be byte-identical; in each PCSS target the base
# program's instructions must appear unchanged and in order, with exactly two inserted runs (the 1-instruction
# shadow-coordinate copy right after the divide, and the snippet + ge + movc right after the 3x3 accumulate), and the
# declarations may differ only by the added dcl_constantbuffer CB11 and a larger dcl_temps.
import difflib
import os
import sys

def _find_mrp():
    d = os.path.dirname(os.path.abspath(__file__))
    while True:
        c = os.path.join(d, 'dsrr shader mod', 'metal_roughness_patch')
        if os.path.isdir(c) or os.path.dirname(d) == d:
            return c
        d = os.path.dirname(d)


sys.path.insert(0, os.environ.get('METAL_ROUGHNESS_PATCH') or _find_mrp())
import patch_shaders as P  # noqa: E402


def decls(text):
    return [l.split('//')[0].strip() for l in text.replace('\x00', '').splitlines()
            if l.strip().startswith(('dcl_', 'ps_'))]


def main(base_path, pcss_path, extract=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import pcss_patch
    listing = []
    _, bd = P.read_dcx(base_path)
    _, pd = P.read_dcx(pcss_path)
    be, pe = P.bnd3_entries(bd), P.bnd3_entries(pd)
    assert [e[6] for e in be] == [e[6] for e in pe]
    same = targets = bad = 0
    for b, p in zip(be, pe):
        bb, pb = bd[b[2]:b[2] + b[1]], pd[p[2]:p[2] + p[1]]
        if bb == pb:
            same += 1
            continue
        name = b[6].split(chr(92))[-1]
        if not name.endswith('.fpo'):
            print('FAIL non-fpo entry changed:', name)
            bad += 1
            continue
        targets += 1
        bt, pt = P.disassemble(bb), P.disassemble(pb)
        bl, pl = P.code_lines(bt), P.code_lines(pt)
        ops = [o for o in difflib.SequenceMatcher(None, bl, pl, autojunk=False).get_opcodes() if o[0] != 'equal']
        ok = len(ops) == 2 and all(o[0] == 'insert' for o in ops)
        ok = ok and ops[0][4] - ops[0][3] == 1 and pl[ops[0][3]].startswith('mov ') and bl[ops[0][1] - 1].startswith('div ')
        ok = ok and pl[ops[1][4] - 1].startswith('movc ') and pl[ops[1][4] - 2].startswith('ge ')
        ok = ok and 'l(0.111111)' in bl[ops[1][1] - 1]
        bdcl, pdcl = decls(bt), decls(pt)
        extra = [l for l in pdcl if l not in bdcl]
        missing = [l for l in bdcl if l not in pdcl]
        ok = ok and all(l.startswith('dcl_temps') for l in missing) and len(missing) == 1
        ok = ok and sorted(x.split()[0] for x in extra) == ['dcl_constantbuffer', 'dcl_temps'] and \
            any(x.startswith('dcl_constantbuffer CB11[') for x in extra)
        if not ok:
            bad += 1
            print('FAIL', name, ops[:4], extra, missing)
        elif extract:
            os.makedirs(extract, exist_ok=True)
            open(os.path.join(extract, name + '.base'), 'wb').write(bb)
            open(os.path.join(extract, name + '.pcss'), 'wb').write(pb)
            try:
                listing.append('%s %s' % (name, pcss_patch.plan(bl)['family']))
            except LookupError:  # single-cascade (*_Sdw) target: third field 'sdw'
                listing.append('%s %s sdw' % (name, pcss_patch.plan_sdw(bl)['family']))
    if extract:
        open(os.path.join(extract, 'list.txt'), 'w').write(''.join(x + chr(10) for x in listing))
    print('identical %d, PCSS targets %d, failures %d' % (same, targets, bad))
    return bad == 0


if __name__ == '__main__':
    ex = sys.argv[sys.argv.index('--extract') + 1] if '--extract' in sys.argv else None
    sys.exit(0 if main(sys.argv[1], sys.argv[2], ex) else 1)
