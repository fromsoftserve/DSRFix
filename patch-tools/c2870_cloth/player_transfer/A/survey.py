import sys, os, glob, json, collections, logging
sys.stdout.reconfigure(encoding='utf-8')
logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.utilities.binary import BinaryReader
PARTS = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
OUT = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/"
files = sorted(glob.glob(PARTS + "*.partsbnd.dcx"))
print("partsbnd count", len(files))
ext_hist = collections.Counter()
per_file = {}
hkx_files = []
bone_hits = collections.defaultdict(set)   # bone name -> set of files
fails = []
for i, p in enumerate(files):
    name = os.path.basename(p)
    try:
        b = Binder.from_path(p)
    except Exception as ex:
        fails.append((name, repr(ex)[:120])); continue
    ents = []
    for e in b.entries:
        ext = e.name.rsplit('.', 1)[-1].lower() if '.' in e.name else '(none)'
        ext_hist[ext] += 1
        ents.append((e.entry_id, e.name))
        if ext in ('hkx', 'hkxpwv', 'hkt', 'hkb'):
            hkx_files.append((name, e.entry_id, e.name))
        if ext == 'flver':
            try:
                f = FLVER.from_reader(BinaryReader(e.data))
                for bn in f.bones:
                    bone_hits[bn.name].add(name)
            except Exception as ex:
                fails.append((name + ':' + e.name, 'flver ' + repr(ex)[:100]))
    per_file[name] = ents
    if i % 200 == 0: print("progress", i, flush=True)
json.dump({"per_file": per_file, "hkx": hkx_files, "ext": ext_hist, "fails": fails}, open(OUT + "survey_parts.json", "w"), default=list)
with open(OUT + "bone_hits_parts.txt", "w", encoding="utf-8") as fo:
    for bn, fs in sorted(bone_hits.items(), key=lambda kv: (-len(kv[1]), kv[0])):
        fo.write(f"{bn}\t{len(fs)}\t{','.join(sorted(fs)[:6])}\n")
print("ext histogram", ext_hist.most_common())
print("hkx entries", len(hkx_files), hkx_files[:40])
print("fails", len(fails), fails[:10])
