import sys, numpy as np
sys.stdout.reconfigure(encoding='utf-8')
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
b = Binder.from_path("D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/chr/c2870.chrbnd.dcx")
e = [x for x in b.entries if x.entry_id == 200][0]
f = FLVER.from_reader(BinaryReader(e.data))
bn = [x.name for x in f.bones]
print("c2870 FLVER bones", len(bn), "meshes", len(f.meshes))
for i, m in enumerate(f.meshes):
    v = np.array(m.vertices); pos = np.array(v['position'].tolist(), dtype=float) if 'position' in (v.dtype.names or ()) else None
    ext = ""
    if pos is not None:
        mn, mx = pos.min(0), pos.max(0); ext = f"nv={len(pos)} x[{mn[0]:.2f},{mx[0]:.2f}] y[{mn[1]:.2f},{mx[1]:.2f}] z[{mn[2]:.2f},{mx[2]:.2f}]"
    names = [bn[int(j)] for j in m.bone_indices]
    print(f"  mesh{i} mat='{m.material.name}' {ext} bones={names[:30]}")
