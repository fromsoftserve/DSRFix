import sys, logging, traceback
sys.stdout.reconfigure(encoding='utf-8')
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
import numpy as np
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
def load(fn):
    b = Binder.from_path(G + fn)
    e = [x for x in b.entries if x.name.endswith('.flver')][0]
    return FLVER.from_reader(BinaryReader(e.data))
for fn in ["BD_A_2870.partsbnd.dcx", "BD_A_2870_M.partsbnd.dcx", "LG_M_2870.partsbnd.dcx", "LG_M_2870_M.partsbnd.dcx", "LG_F_2870.partsbnd.dcx", "LG_F_2870_M.partsbnd.dcx", "AM_A_2870.partsbnd.dcx", "AM_A_2870_M.partsbnd.dcx", "HD_A_2870.partsbnd.dcx", "HD_A_2870_M.partsbnd.dcx"]:
    f = load(fn)
    bn = [x.name for x in f.bones]
    print("==", fn, "bones", len(bn), "meshes", len(f.meshes))
    for i, m in enumerate(f.meshes):
        try:
            v = np.array(m.vertices)
            pos = v['position'] if v.dtype.names and 'position' in v.dtype.names else None
            if pos is None:
                pos = np.array([list(x)[:3] for x in v])
            pos = np.array(pos.tolist(), dtype=float)
            mn, mx = pos.min(0), pos.max(0)
            ext = f"nv={len(pos)} x[{mn[0]:.2f},{mx[0]:.2f}] y[{mn[1]:.2f},{mx[1]:.2f}] z[{mn[2]:.2f},{mx[2]:.2f}]"
        except Exception as ex:
            ext = "ERR " + repr(ex)[:100]
        print(f"  mesh{i} mat='{m.material.name}' {ext} nbones={len(m.bone_indices)}")
