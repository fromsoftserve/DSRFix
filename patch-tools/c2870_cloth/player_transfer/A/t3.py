from soulstruct.containers import Binder
from soulstruct.darksouls1r.text.fmg import FMG
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
for bnd in ["item", "menu"]:
    b = Binder.from_path(G + f"/msg/ENGLISH/{bnd}.msgbnd.dcx")
    for e in b.entries:
        print(bnd, e.entry_id, e.name)
