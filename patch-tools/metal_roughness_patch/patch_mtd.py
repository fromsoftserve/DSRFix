"""Set g_SpecularMapColorPower per material class in mtd/Mtd.mtdbnd.dcx.

The PBR shaders only see an MTD through gFC_DifMapMulCol / gFC_SpcMapMulCol
(colour x power). Vanilla P_Metal and P_DullLeather send identical values, so
the shader cannot tell metal from leather. This gives each class its own spec
power. Metal keeps 1.0, so nothing that reads the value raw can blow out:

    Metal 1.0   Leather 0.5   DullLeather 0.25   RoughCloth 0.025

Only parts MTDs (P_*) are touched, including their _Alp/_Edge/_Spec and
P_Damage_* variants. Values are rewritten in place (same size), so the BND3
layout is unchanged. The vanilla file is snapshotted to original/ on first run.

    py -3 patch_mtd.py --dry-run
    py -3 patch_mtd.py              # writes build/Mtd.mtdbnd.dcx
"""
import argparse, hashlib, os, re, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from patch_shaders import GAME, read_dcx, write_dcx

NAME = 'Mtd.mtdbnd.dcx'
CLASSES = [  # (regex on basename, spec power); first match wins
    (r'^P_(Damage_[LS]_)?Metal\[', 1.0),
    (r'^P_(Damage_[LS]_)?DullLeather\[', 0.25),
    (r'^P_(Damage_[LS]_)?Leather\[', 0.5),
    (r'^P_RoughCloth\[', 0.025),
]
# value layout after the param name: ... 14 00 00 00 02 10 00 00 01 00 00 00 ca ?? ?? ?? <count=1> <float>
VAL = re.compile(rb'g_SpecularMapColorPower\xa3.{4}float.{6,40}?\xca...\x01\x00\x00\x00', re.S)
DIF = re.compile(rb'g_DiffuseMapColorPower\xa3.{4,7}?float.{6,40}?\xca...\x01\x00\x00\x00', re.S)
# --ptde-tag: workflow-0 P_Metal MTDs whose spec maps carry PTDE masks (ptde_spec.py). The shader
# recognises them by lum(DifMapMulCol) == 0.51; the 0.01 diffuse change is invisible on metal.
TAGGED = ('P_Metal[DSB].mtd', 'P_Metal[DSB]_Alp.mtd', 'P_Metal[DSB]_Edge.mtd')
TAG_FROM, TAG_TO = 0.5, 0.51


def bnd3_entries(d):
    # mtdbnd uses a different BND3 format byte than the shader archive; read via bit-reversed flags
    fmt = int('{:08b}'.format(d[0xC])[::-1], 2)
    esz = 12 + (4 if fmt & 2 else 0) + (4 if fmt & 0xC else 0) + (4 if fmt & 0x20 else 0)
    out = []
    for i in range(struct.unpack_from('<i', d, 0x10)[0]):
        o = 0x20 + i * esz
        _, sz, off = struct.unpack_from('<III', d, o)
        no = struct.unpack_from('<I', d, o + 12 + (4 if fmt & 2 else 0))[0]
        out.append((d[no:d.index(b'\0', no)].decode('shift_jis'), off, sz))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--ptde-tag', action='store_true', help='tag P_Metal for the PTDE spec mask')
    ap.add_argument('--foliage-sway', action='store_true',
                    help='(superseded by the DLL Foliage mode) slow-wind MTD slot for m7012B2, see foliage_sway.py')
    args = ap.parse_args()
    dry = args.dry_run
    here = os.path.dirname(os.path.abspath(__file__))
    src = os.path.join(here, 'original', NAME)
    game = os.path.join(GAME, 'mtd', NAME)
    if not os.path.exists(src):
        shutil.copy2(game, src)  # first run: snapshot (the game file is vanilla until we install)
    header, d = read_dcx(src)
    out = bytearray(d)
    changes = 0
    for name, off, sz in bnd3_entries(d):
        base = name.replace('\\', '/').split('/')[-1]
        target = next((v for rx, v in CLASSES if re.search(rx, base)), None)
        if target is None:
            continue
        body = d[off:off + sz]
        m = list(VAL.finditer(body))
        if len(m) != 1:
            print('  %-36s  no spec-power value (%d matches), left as is' % (base, len(m)))
            continue
        p = off + m[0].end()
        old = struct.unpack_from('<f', d, p)[0]
        print('  %-36s  %.3f -> %.3f' % (base, old, target))
        struct.pack_into('<f', out, p, target)
        changes += 1
        if args.ptde_tag and base in TAGGED:
            md = list(DIF.finditer(body))
            assert len(md) == 1, base
            q = off + md[0].end()
            old = struct.unpack_from('<f', d, q)[0]
            assert abs(old - TAG_FROM) < 1e-6, (base, old)
            struct.pack_into('<f', out, q, TAG_TO)
            print('  %-36s  DiffuseMapColorPower %.3f -> %.3f (PTDE tag)' % (base, old, TAG_TO))
    print('%d MTDs %s' % (changes, 'would change' if dry else 'changed'))
    if args.foliage_sway:  # last: it re-lays out the BND (slot data changes size)
        import foliage_sway
        out = bytearray(foliage_sway.apply_mtd(bytes(out)))
    if dry:
        return
    os.makedirs(os.path.join(here, 'build'), exist_ok=True)
    dst = os.path.join(here, 'build', NAME)
    open(dst, 'wb').write(write_dcx(header, bytes(out)))
    print('wrote', dst, hashlib.md5(open(dst, 'rb').read()).hexdigest())


if __name__ == '__main__':
    main()
