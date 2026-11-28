import sys
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
from soulstruct.containers import Binder
from soulstruct.darksouls1r.params import GameParamBND
from soulstruct.base.text.fmg import FMG
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
b=Binder.from_path(G+"msg/ENGLISH/item.msgbnd.dcx")
print("entries", len(b.entries), [str(e.name)[-40:] for e in b.entries if "rotector" in str(e.name)])
for e in b.entries:
    if "ProtectorName" in str(e.name):
        f=FMG.from_binary(e.data) if hasattr(FMG,'from_binary') else FMG.from_reader(None)
        for k,v in f.entries.items():
            if v and "iant" in v: print("MSG", k, repr(v))
p=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx")
print([x for x in dir(p) if not x.startswith('_')][:60])
