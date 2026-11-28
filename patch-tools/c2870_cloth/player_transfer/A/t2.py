from soulstruct.containers import Binder
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
b = Binder.from_path(G + "/msg/ENGLISH/item.msgbnd.dcx")
ents = b.entries
print(type(ents), len(ents))
e = ents[0]
print([a for a in dir(e) if not a.startswith('_')])
print(e.name, getattr(e,'entry_id',None), getattr(e,'id',None))
