import sys, os, logging, io, collections
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
c0=FLVER.from_path(G and "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/c0000.flver")
C0={b.name for b in c0.bones}
D=G+"parts/"
files=sorted(f for f in os.listdir(D) if f.endswith(".partsbnd.dcx") and not f.endswith("_M.partsbnd.dcx"))
print("files", len(files), flush=True)
extra_count=collections.Counter(); per=[]; missing_count=collections.Counter()
for fn in files:
    try:
        b=Binder.from_path(D+fn)
        e=[x for x in b.entries if str(x.name).endswith(".flver")]
        if not e: continue
        f=FLVER.from_bytes(e[0].get_uncompressed_data()) if hasattr(FLVER,'from_bytes') else None
        if f is None:
            p="C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/_scan.flver"; open(p,"wb").write(e[0].get_uncompressed_data()); f=FLVER.from_path(p)
        names={b.name for b in f.bones}
        ex=sorted(names-C0); mi=sorted(C0-names)
        extra_count.update(ex); missing_count.update(mi)
        per.append((fn, len(f.bones), len(f.meshes), ex))
    except Exception as ex_:
        per.append((fn,"ERR",str(ex_)[:80],[]))
    print(fn, per[-1][1], per[-1][2] if len(per[-1])>2 else '', "extra:", per[-1][3][:12], flush=True)
print("== EXTRA bone names (count of files)")
for n,c in extra_count.most_common(): print(n,c)
print("== c0000 bones absent in parts (count)")
for n,c in missing_count.most_common(20): print(n,c)
