"""PTDE spec mode tag 2 for chr MTDs (2026-11-24). ptde_specmode_patch.py recognises a material as PTDE-spec capable when
frac(lum(DifMapMulCol) * 100) = 0.5 (+-0.1). This nudges g_DiffuseMapColorPower of every chr (C_*) MTD that can render
metal (spec gate > 0: lum(SpcMapMulCol) > 0.75), is not a ghost / _Spec (workflow-1 grey) MTD, by < 0.002 so that
lum(DifCol * DifPow) = floor(x * 100) / 100 + 0.005 (diffuse change < 1 %). P_Metal keeps tag 1 (0.51).
Also reports any untouched MTD that would hit the tag by accident.
Reads the LIVE mtd/Mtd.mtdbnd.dcx + MtdPatch.mtdbnd.dcx, writes build/ptdetag/<same names> (same size, floats in place).
    py -3 ptde_chr_tag.py
"""
import os, re, struct, sys, hashlib, math
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from patch_shaders import GAME, read_dcx, write_dcx
from patch_mtd import bnd3_entries, DIF
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'armor_spec_audit'))
import mtd_params as MP

LUM = (0.212673, 0.715152, 0.072175)
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'build', 'ptdetag')
lum = lambda c: sum(a * b for a, b in zip(LUM, c))


def wants_tag2(base, p, gate):
    """chr-style MTDs (C*, used by chr and some parts) that can render metal; never map (M_/A..) MTDs, ghosts,
    _Spec grey maps, workflow-1 or additive effects. P_Metal[DSB] keeps tag 1."""
    return (base.startswith('C') and gate and not p['ghost'] and not p['spec_named'] and p.get('wf') != 1
            and '_Add' not in base)


def tag_hit(x):
    return abs((x * 100) % 1.0 - 0.5) < 0.1


def main():
    os.makedirs(OUT, exist_ok=True)
    tagged, accidental, skipped = [], [], []
    for bnd in MP.BNDS:
        src = os.path.join(GAME, 'mtd', bnd)
        h, d = read_dcx(src)
        out = bytearray(d)
        for name, off, sz in bnd3_entries(d):
            base = name.replace('\\', '/').split('/')[-1]
            p = MP.params(base)
            if not p or not p.get('found') or p['dif_pow'] is None or p['spc_pow'] is None:
                continue
            dl = lum(p['dif_col']) * p['dif_pow']
            gate = lum(p['spc_col']) * p['spc_pow'] > 0.75
            want = wants_tag2(base, p, gate)
            if not want and not tag_hit(dl):
                continue
            m = list(DIF.finditer(d[off:off + sz]))
            if len(m) != 1:
                skipped.append((base, 'dif matches %d' % len(m))); continue
            q = off + m[0].end()
            old = struct.unpack_from('<f', d, q)[0]
            if abs(old - p['dif_pow']) > 1e-4:
                skipped.append((base, 'dif_pow mismatch %.4f vs %.4f' % (old, p['dif_pow']))); continue
            lc = lum(p['dif_col'])
            if lc <= 0:
                skipped.append((base, 'black dif col')); continue
            if not want:      # untagged MTD that sits on the marker by accident: move it just outside the window
                fl, fr = math.floor(dl * 100 + 1e-6), (dl * 100) % 1.0
                new = ((fl + (0.3 if fr < 0.5 else 0.7)) / 100) / lc          # just outside the window
                struct.pack_into('<f', out, q, new)
                assert not tag_hit(lc * struct.unpack_from('<f', out, q)[0]), base
                accidental.append((base, round(old, 4), round(new, 4)))
                continue
            target = math.floor(dl * 100 + 1e-6) / 100 + 0.005
            new = target / lc
            struct.pack_into('<f', out, q, new)
            assert tag_hit(lc * struct.unpack_from('<f', out, q)[0]), base
            tagged.append((bnd, base, old, new))
        dst = os.path.join(OUT, bnd)
        open(dst, 'wb').write(write_dcx(h, bytes(out)))
        print(bnd, hashlib.md5(open(src, 'rb').read()).hexdigest()[:8], '->', hashlib.md5(open(dst, 'rb').read()).hexdigest())
    for t in tagged: print('  tag  %-16s %-40s %.4f -> %.4f' % t)
    print('tagged', len(tagged), ' skipped', skipped, ' moved off the marker (untagged):', accidental)


if __name__ == '__main__':
    main()
