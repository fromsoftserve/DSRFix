import sys
from soulstruct.darksouls1r.params.gameparambnd import GameParamBND
from soulstruct.containers import Binder
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
gp = GameParamBND.from_path(G + "/param/GameParam/GameParam.parambnd.dcx")
arm = gp.Armor
print("type", type(arm), "n", len(arm.rows) if hasattr(arm,'rows') else '?')
rows = arm.rows if hasattr(arm,'rows') else arm
k = list(rows.keys())[:1] if hasattr(rows,'keys') else []
print("first key", k)
r0 = rows[k[0]] if k else None
print("fields", [f for f in dir(r0) if not f.startswith('_')][:80] if r0 is not None else None)
print("row0", r0)
