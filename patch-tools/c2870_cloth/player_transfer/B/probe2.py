import sys, logging
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
from soulstruct.darksouls1r.params import GameParamBND
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
b=Binder.from_path(G+"msg/ENGLISH/item.msgbnd.dcx")
print([ (e.id if hasattr(e,"id") else None, str(e.name)) for e in b.entries][:40])
print([x for x in dir(b.entries[0]) if not x.startswith("_")][:30])
p=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx")
a=p.Armor
print(type(a).__name__, len(a.rows) if hasattr(a,'rows') else '?', [x for x in dir(a) if not x.startswith('_')][:40])
r=list(a.rows.values())[0] if hasattr(a,'rows') else None
print(r.name if r else None, [x for x in dir(r) if not x.startswith('_')][:30] if r else None)
