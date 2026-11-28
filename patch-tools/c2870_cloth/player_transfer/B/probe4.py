import sys, logging
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.darksouls1r.params import GameParamBND
from soulstruct.base.text.fmg import FMG
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
names=FMG.from_path("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/Armor_name_.fmg").entries
p=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx")
rows=p.Armor.rows
hits=[(k,names.get(k,'')) for k in rows if 'iant' in names.get(k,'')]
print("giant hits", hits)
for k,nm in hits:
    r=rows[k]
    print(k, nm, "EquipmentModel", r.EquipmentModel, "Gender", r.EquipmentModelGender, "Category", r.EquipmentModelCategory, "ArmorType", r.ArmorType, "EquippedToBody", r.EquippedToBody, "Legs", r.EquippedToLegs, "Head", r.EquippedToHead,"Hands", r.EquippedToHands)
