import sys, logging
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
from soulstruct.darksouls1r.params import GameParamBND
from soulstruct.base.text.fmg import FMG
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
b=Binder.from_path(G+"msg/ENGLISH/item.msgbnd.dcx")
names={}
for e in b.entries:
    if str(e.name).endswith("Armor_name_.fmg"):
        e.set_uncompressed_data if False else None
        raw=e.get_uncompressed_data()
        open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/Armor_name_.fmg","wb").write(raw)
        f=FMG.from_path("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/Armor_name_.fmg")
        names=f.entries
        break
print("fmg entries", len(names), list(names.items())[:3])
p=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx")
a=p.Armor
rows=a.rows
k0=list(rows.keys())[0]; r0=rows[k0]
print("row attrs", [x for x in dir(r0) if not x.startswith('_')][:50])
