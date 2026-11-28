from soulstruct.containers import Binder
from soulstruct.base.text.fmg import FMG
from soulstruct.utilities.binary import BinaryReader
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
b = Binder.from_path(G + "/msg/ENGLISH/item.msgbnd.dcx")
for e in b.entries:
    if e.name.startswith(("Armor_name", "Accessory_name")):
        f = FMG.from_reader(BinaryReader(e.data))
        d = dict(f.items())
        hits = sorted((i, t) for i, t in d.items() if t and 'iant' in str(t))
        print(e.entry_id, e.name, "n=", len(d), "giant:", hits)
