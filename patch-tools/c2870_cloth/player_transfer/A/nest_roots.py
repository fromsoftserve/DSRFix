import sys, logging, collections, os
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
from soulstruct.havok.core import HKX
from soulstruct.utilities.binary import BinaryReader
PARTS = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
T = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/nest/"
roots = collections.Counter(); errs = 0; ex_by_root = {}
import glob
for p in sorted(glob.glob(PARTS + "*.partsbnd.dcx")):
    fn = os.path.basename(p)
    b = Binder.from_path(p)
    for e in b.entries:
        if not e.name.endswith(".anibnd"): continue
        inner = Binder.from_reader(BinaryReader(e.data))
        for x in inner.entries:
            if not x.name.lower().endswith(".hkx"): continue
            path = T + fn.replace(".partsbnd.dcx", "") + "_" + x.name
            open(path, "wb").write(x.data)
            try:
                h = HKX.from_path(path)
                cls = tuple(sorted(set(nv.className for nv in h.root.namedVariants)))
            except Exception as ex:
                cls = ("ERR " + repr(ex)[:60],); errs += 1
            roots[cls] += 1
            ex_by_root.setdefault(cls, path)
print("nested hkx root-class sets:")
for c, n in roots.most_common(): print(n, c, ex_by_root[c][-60:])
print("errors", errs)
