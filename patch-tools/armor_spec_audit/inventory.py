"""READ-ONLY: inventory of armor (HD/BD/AM/LG) parts archives: per material MTD, albedo/spec/normal
texture names, sizes, formats. Output work/inventory.json."""
import os, sys, glob, json, struct, collections
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PARTS = os.path.join(GAME, 'parts')
WORK = os.path.join(HERE, 'work'); os.makedirs(WORK, exist_ok=True)
DXGI = {98: 'BC7', 71: 'BC1', 77: 'BC3', 83: 'BC5', 80: 'BC4', 95: 'BC6H', 28: 'RGBA8'}

def dds_info(d):
    h, w, mips = struct.unpack_from('<III', d, 12)[0], struct.unpack_from('<I', d, 16)[0], struct.unpack_from('<I', d, 28)[0]
    fourcc = d[84:88]
    fmt = fourcc.decode('latin1')
    if fourcc == b'DX10':
        fmt = DXGI.get(struct.unpack_from('<I', d, 128)[0], 'dxgi%d' % struct.unpack_from('<I', d, 128)[0])
    elif fourcc == b'\0\0\0\0':
        fmt = 'raw%d' % struct.unpack_from('<I', d, 88)[0]
    return w, h, max(mips, 1), fmt

rows = []
files = sorted(f for f in glob.glob(os.path.join(PARTS, '*.partsbnd.dcx'))
               if os.path.basename(f)[:3] in ('HD_', 'BD_', 'AM_', 'LG_'))
for f in files:
    bnd = S.bnd3_read(S.maybe_dcx(open(f, 'rb').read()))
    texs = {}
    flvers = []
    for e in bnd:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d):
                texs[t['name']] = dds_info(t['dds'])
        elif d[:6] == b'FLVER\0':
            flvers.append((e['name'], d))
    for fname, fl in flvers:
        try:
            mats = S.flver_materials(fl)
        except LookupError:
            continue
        for mi, (mn, mtd, ents) in enumerate(mats):
            slots = collections.defaultdict(list)
            for typ, tex in ents:
                slots[typ].append(tex)
            def info(t):
                return texs.get(t)
            rows.append(dict(archive=os.path.basename(f), flver=fname.split(S.SEP)[-1], mat=mi, name=mn, mtd=mtd,
                             slots={k: [(t, info(t)) for t in v] for k, v in slots.items()}))
json.dump(rows, open(os.path.join(WORK, 'inventory.json'), 'w'), indent=0)
print(len(files), 'archives', len(rows), 'materials')
mt = collections.Counter(r['mtd'] for r in rows)
for k, v in mt.most_common(40): print(v, k)
