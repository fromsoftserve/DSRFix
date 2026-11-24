"""Compare the SFX textures (sNNNNN.tpf) and models (sNNNNN.flver) PTDE's effects use against DSR's.
Pixel payloads are compared after the DDS header (DSR re-wrapped many DXT5 textures in a DX10 header).
usage: py -3 -I texcmp.py <tex ids,> [model ids,]"""
import glob, hashlib, os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
DXGI = {71: 'BC1', 72: 'BC1s', 74: 'BC2', 75: 'BC2s', 77: 'BC3', 78: 'BC3s', 98: 'BC7', 99: 'BC7s', 80: 'BC4', 83: 'BC5'}


def base(n):
    return n.replace(chr(92), '/').split('/')[-1].lower()


def bnd_files(raw):
    return {base(e['name']): e['data'] for e in S.bnd3_read(S.dcx_any(raw))}


def dds_info(d):
    h, w = struct.unpack_from('<II', d, 12)
    mips = struct.unpack_from('<I', d, 28)[0]
    cc = d[84:88]
    if cc == b'DX10':
        fmt = DXGI.get(struct.unpack_from('<I', d, 128)[0], struct.unpack_from('<I', d, 128)[0])
        return '%dx%d m%d DX10:%s' % (w, h, mips, fmt), d[148:]
    return '%dx%d m%d %s' % (w, h, mips, cc.decode()), d[128:]


def load_dsr():
    out = {}
    for f in sorted(glob.glob(os.path.join(GAME, 'sfx', '*.ffxbnd.dcx'))):
        tag = os.path.basename(f)[len('FRPG_SfxBnd_'):-len('.ffxbnd.dcx')]
        for k, v in bnd_files(open(f, 'rb').read()).items():
            out.setdefault(k, []).append((tag, v))
    return out


def load_ptde():
    arc = S.PtdeArchive(PTDE)
    return bnd_files(arc.read('/sfx/FRPG_SfxBnd_CommonEffects.ffxbnd'))


def compare_tex(i, P, D):
    n = 's%05d.tpf' % i
    p = P.get(n)
    rows = []
    pi = [dds_info(t['dds']) for t in S.tpf_read(p)] if p else None
    for tag, v in D.get(n, []):
        di = [dds_info(t['dds']) for t in S.tpf_read(v)]
        same = pi is not None and len(pi) == len(di) and all(a[1] == b[1] for a, b in zip(pi, di))
        rows.append((tag, [x[0] for x in di], same))
    return n, ([x[0] for x in pi] if pi else None), rows


if __name__ == '__main__':
    P, D = load_ptde(), load_dsr()
    for i in [int(x) for x in sys.argv[1].split(',') if x]:
        n, pi, rows = compare_tex(i, P, D)
        print(n, 'PTDE', pi)
        for tag, di, same in rows:
            print('    DSR %-14s %s %s' % (tag, di, 'SAME PIXELS' if same else 'DIFFERENT PIXELS'))
    if len(sys.argv) > 2:
        for m in [int(x) for x in sys.argv[2].split(',') if x]:
            n = 's%05d.flver' % m
            p = P.get(n)
            print(n, 'PTDE', len(p) if p else None, [(t, len(v), v == p) for t, v in D.get(n, [])])
