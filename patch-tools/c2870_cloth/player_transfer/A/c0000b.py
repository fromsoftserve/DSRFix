import sys, logging, os
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
from soulstruct.havok.core import HKX
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/chr/"
D = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/c0000/"
cb = Binder.from_path(G + "c0000.chrbnd.dcx")
for e in cb.entries:
    open(D + e.name, "wb").write(e.data)
ab = Binder.from_path(G + "c0000.anibnd.dcx")
sk = [e for e in ab.entries if e.entry_id == 4000000][0]
open(D + "Skeleton.hkx", "wb").write(sk.data)
def hkx_summary(path):
    h = HKX.from_path(path)
    out = []
    for nv in h.root.namedVariants:
        v = nv.variant
        out.append(f"root={nv.className}:{nv.name} variant={type(v).__name__}")
    return out
for e in cb.entries:
    if e.name.endswith(".hkx"):
        try: print(e.name, hkx_summary(D + e.name))
        except Exception as ex: print(e.name, "ERR", repr(ex)[:200])
try:
    s = HKX.from_path(D + "Skeleton.hkx")
    bones = s.root.namedVariants[0].variant.skeletons[0].bones
    names = [b.name for b in bones]
    print("c0000 Skeleton.hkx bones", len(names))
    print(names)
except Exception as ex:
    print("skeleton ERR", repr(ex)[:300])
fl = [e for e in cb.entries if e.name.endswith(".flver")][0]
f = FLVER.from_reader(BinaryReader(fl.data))
print("c0000.flver bones", len(f.bones), [b.name for b in f.bones])
for n in ["c0000.hkxpwv", "c0000.bsipwv"]:
    d = open(D + n, "rb").read()
    print(n, len(d), d[:32].hex())
