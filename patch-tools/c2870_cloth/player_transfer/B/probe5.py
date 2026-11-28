import sys, logging
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
b=Binder.from_path(G+"parts/BD_A_2870.partsbnd.dcx")
e=[x for x in b.entries if str(x.name).endswith(".flver")][0]
out="C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/BD_A_2870.flver"
open(out,"wb").write(e.get_uncompressed_data())
f=FLVER.from_path(out)
print("bones",len(f.bones),"meshes",len(f.meshes),"mats",len(f.materials) if hasattr(f,'materials') else '-')
m=f.meshes[0]
print("mesh attrs",[x for x in dir(m) if not x.startswith('_')][:40])
va=m.vertex_arrays[0]
print("dtype", va.array.dtype.names, va.array.shape)
print("layout members", [str(x) for x in va.layout][:20])
print("mesh.bone_indices", None if m.bone_indices is None else m.bone_indices[:10])
print("mat", m.material.name, m.material.mat_def_path)
b0=f.bones[0]; print("bone0", b0.name, b0.translate, b0.rotate, b0.parent_bone_index)
