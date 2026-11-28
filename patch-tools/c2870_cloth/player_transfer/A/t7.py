from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
for n in ["BD_A_2870.partsbnd.dcx","LG_M_2870.partsbnd.dcx","LG_F_2870.partsbnd.dcx","AM_A_2870.partsbnd.dcx","HD_A_2870.partsbnd.dcx"]:
    b = Binder.from_path(G + n)
    fl = [e for e in b.entries if e.name.endswith(".flver")][0]
    f = FLVER.from_reader(BinaryReader(fl.data))
    bn = [x.name for x in f.bones]
    print("==", n, "meshes", len(f.meshes))
    for i, m in enumerate(f.meshes):
        mat = m.material
        mtd = getattr(mat, 'mtd_name', None) or getattr(mat, 'mtd', None)
        bidx = [int(j) for j in m.bone_indices]
        names = [bn[j] for j in bidx if 0 <= j < len(bn)]
        fs = m.face_sets
        print(f"  mesh{i} mat={mat.name if hasattr(mat,'name') else ''} mtd={mtd} faceSets={len(fs)} nbones={len(names)} bones={names}")
    print("  material attrs", [a for a in dir(f.meshes[0].material) if not a.startswith('_')][:30])
