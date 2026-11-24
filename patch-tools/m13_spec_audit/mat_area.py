"""READ-ONLY: LOD0 triangle area per material of the m13 FLVERs (live) -> mat_area.json.
py -3 mat_area.py"""
import sys, os, json, glob
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import flver2 as F
import obj_spec_swap as O

ROOT = O.ROOT
out = {}
for a in ('m13_00_00_00', 'm13_01_00_00', 'm13_02_00_00'):
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', a, '*.flver.dcx'))):
        if '.bak.' in p.lower():
            continue
        rp = os.path.relpath(p, ROOT).replace(chr(92), '/')
        try:
            fl = F.Flver(O.dcx_read(open(p, 'rb').read())[1])
        except Exception as ex:
            print('skip', rp, ex); continue
        area = [0.0] * len(fl.materials)
        for m in fl.meshes:
            try:
                pos = np.array(fl.positions(m), dtype=np.float64)
            except LookupError:
                continue
            for fs in fl.mesh_lod0_facesets(m):
                t = np.array(fl.triangles(fs), dtype=np.int64)
                if not len(t):
                    continue
                v0, v1, v2 = pos[t[:, 0]], pos[t[:, 1]], pos[t[:, 2]]
                area[m['material']] += float(0.5 * np.linalg.norm(np.cross(v1 - v0, v2 - v0), axis=1).sum())
        out[rp] = [round(x, 2) for x in area]
json.dump(out, open(os.path.join(HERE, 'mat_area.json'), 'w'), indent=1)
k = 'map/m13_01_00_00/m2000B1A13.flver.dcx'
print(k, out.get(k))
