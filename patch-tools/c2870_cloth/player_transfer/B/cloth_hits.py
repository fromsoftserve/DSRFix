import sys,logging
logging.disable(logging.WARNING)
sys.argv=['x']
exec(open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/dump_flver.py").read().split('if __name__')[0])
from soulstruct.base.text.fmg import FMG
from soulstruct.darksouls1r.params import GameParamBND
import numpy as np
names=FMG.from_path("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/Armor_name_.fmg").entries
rows=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx").Armor.rows
for k in rows:
    if rows[k].EquipmentModel in (2520,9600,9900,9720) and names.get(k):
        print("row",k,names.get(k),"model",rows[k].EquipmentModel,"cat",rows[k].EquipmentModelCategory,"type",rows[k].ArmorType)
for tag,rel,suf in [("BD_M_2520","parts/BD_M_2520.partsbnd.dcx","BD_M_2520.flver"),("LG_M_2520","parts/LG_M_2520.partsbnd.dcx","LG_M_2520.flver"),("AM_A_9600","parts/AM_A_9600.partsbnd.dcx","AM_A_9600.flver"),("LG_A_9600","parts/LG_A_9600.partsbnd.dcx","LG_A_9600.flver"),("BD_M_9720","parts/BD_M_9720.partsbnd.dcx","BD_M_9720.flver")]:
    f=load_flver(rel,suf,tag)
    print("##", tag, "bones", len(f.bones))
    dump(f, tag, verbose_bones=False)
    W=world(f)
    for i,bn in enumerate(f.bones):
        if any(k in bn.name for k in ("Cloth","_AS","pad","waist","Back","Front")):
            p=bn.parent_bone_index
            print("   bone", bn.name, "parent", f.bones[p].name if p>=0 else "-", "local_len", round(float(np.linalg.norm([bn.translate.x,bn.translate.y,bn.translate.z])),3))
