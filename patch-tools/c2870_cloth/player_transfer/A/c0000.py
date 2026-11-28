import sys, logging
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/chr/"
cb = Binder.from_path(G + "c0000.chrbnd.dcx")
print("chrbnd entries", len(cb.entries))
for e in cb.entries:
    print("  ", e.entry_id, e.name)
ab = Binder.from_path(G + "c0000.anibnd.dcx")
print("anibnd entries", len(ab.entries))
for e in ab.entries:
    print("  A", e.entry_id, e.name)
