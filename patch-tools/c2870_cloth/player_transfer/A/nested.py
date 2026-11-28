import sys, json, logging, glob, os, collections
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
from soulstruct.utilities.binary import BinaryReader
PARTS = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
OUT = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/"
ext = collections.Counter(); nested_files = []; hkx_rows = []; flat = []
for p in sorted(glob.glob(PARTS + "*.partsbnd.dcx")):
    fn = os.path.basename(p)
    b = Binder.from_path(p)
    for e in b.entries:
        if e.name.endswith(".anibnd"):
            inner = Binder.from_reader(BinaryReader(e.data))
            nested_files.append(fn)
            for x in inner.entries:
                x_ext = x.name.rsplit('.',1)[-1].lower()
                ext["anibnd>" + x_ext] += 1
                if x_ext == 'hkx':
                    hkx_rows.append((fn, e.name, x.entry_id, x.name))
                flat.append((fn, e.name, x.entry_id, x.name))
print("partsbnds with nested anibnd:", len(set(nested_files)), "entries total", len(flat))
print("nested ext histogram", ext.most_common())
# look for anything odd: id 700 / cloth-ish names
odd = [r for r in flat if r[2] == 700 or 'cloth' in r[3].lower() or r[3].lower().endswith('_c.hkx')]
print("odd names/ids", odd[:20])
json.dump({"flat": flat}, open(OUT + "nested_anibnd.json", "w"))
