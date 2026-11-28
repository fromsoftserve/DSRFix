import sys, json, logging
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.containers import Binder
d = json.load(open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/survey_parts.json"))
PARTS = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
for fn, ents in d["per_file"].items():
    for eid, nm in ents:
        if nm.endswith(".anibnd"):
            print(fn, "->", eid, nm)
            b = Binder.from_path(PARTS + fn)
            for e in b.entries:
                if e.name.endswith(".anibnd"):
                    inner = Binder.from_binary(e.data) if hasattr(Binder,'from_binary') else None
                    if inner is None:
                        from soulstruct.utilities.binary import BinaryReader
                        inner = Binder.from_reader(BinaryReader(e.data))
                    print("   inner:", [(x.entry_id, x.name) for x in inner.entries][:12], "total", len(inner.entries))
            break
