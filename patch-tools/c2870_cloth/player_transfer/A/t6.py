from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
names = ["HD_A_2870.partsbnd.dcx","BD_A_2870.partsbnd.dcx","AM_A_2870.partsbnd.dcx","LG_M_2870.partsbnd.dcx","LG_F_2870.partsbnd.dcx"]
for n in names:
    b = Binder.from_path(G + n)
    print("==", n, "entries:", len(b.entries), [ (e.entry_id, e.name) for e in b.entries])
    for e in b.entries:
        if e.name.lower().endswith(".flver"):
            f = FLVER.from_reader(BinaryReader(e.data))
            bones = [bn.name for bn in f.bones]
            print("   FLVER", e.name, "bones", len(bones), bones)
            print("   meshes", len(f.meshes), "mesh mtd/material:", [getattr(m,'material',None).mtd_path if hasattr(getattr(m,'material',None),'mtd_path') else (m.material.mtd_name if hasattr(m,'material') and hasattr(m.material,'mtd_name') else '?') for m in f.meshes][:0])
            print("   mesh0 attrs", [a for a in dir(f.meshes[0]) if not a.startswith('_')][:40])
