import sys
import sys, struct
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
sys.path.insert(0, sys.argv[2])
from flver2 import *
from flver2 import _u16
import flver2
f = Flver(open(sys.argv[1],'rb').read())
b = f.b
nd, nm, nb = struct.unpack_from('<3i', b, 0x14)
bo = HDR + nd*DUMMY_SZ + nm*MAT_SZ
bones = []
for i in range(nb):
    o = bo + i*BONE_SZ
    t = struct.unpack_from('<3f', b, o); no, = struct.unpack_from('<i', b, o+12)
    r = struct.unpack_from('<3f', b, o+16); par, child = struct.unpack_from('<hh', b, o+28)
    bones.append((_u16(b,no), par))
print('FLVER bones', nb)
for i,(n,p) in enumerate(bones): print(i, n, 'parent', p)
# per-mesh: which bones weight it
from collections import Counter
for m in f.meshes:
    mo = f.mesh_off + m['i']*MESH_SZ
    bcount, = struct.unpack_from('<i', b, mo+20); boneo, = struct.unpack_from('<i', b, mo+28)
    btab = list(struct.unpack_from('<%di'%bcount, b, boneo)) if bcount else []
    mat = f.materials[m['material']]
    cnt = Counter()
    for vbi in m['vbuffers']:
        vb = f.vbuffers[vbi]
        mi = f._member(vb, 2)  # bone indices
        mw = f._member(vb, 1)  # bone weights
        if mi is None: continue
        for k in range(vb['vcount']):
            o = f.data_off + vb['boff'] + k*vb['vsize']
            idx = b[o+mi['off']:o+mi['off']+4]
            if mw is not None and mw['type'] == 0x1A:
                w = [x/32767 for x in struct.unpack_from('<4h', b, o+mw['off'])]
            elif mw is not None:
                w = [x/255 for x in b[o+mw['off']:o+mw['off']+4]]
            else:
                w = [1,0,0,0]
            for j in range(4):
                if w[j] > 0.001:
                    bi = btab[idx[j]] if btab else idx[j]
                    cnt[bones[bi][0] if bi < len(bones) else bi] += w[j]
        nv = vb['vcount']
    cloth = {k: round(v,1) for k,v in cnt.items() if k.startswith(('Back','Front','L_waist','R_waist'))}
    print(f"mesh {m['i']} mat='{mat['name']}' mtd={mat['mtd'].split(chr(92))[-1]} dyn={m['dynamic']} defbone={m['default_bone']} verts={nv} bones={bcount} cloth/waist weights={cloth}")
