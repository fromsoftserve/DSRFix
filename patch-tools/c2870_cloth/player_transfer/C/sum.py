import json, collections
d = json.load(open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/xref_raw.json"))
T = d["targets"]
byfunc = collections.defaultdict(set)
for t, refs in d["hits"].items():
    for a, f in refs:
        byfunc[f].add(t)
print("== string-ref'ing functions (func rva : targets) ==")
for f in sorted(byfunc, key=lambda x: int(x, 16) if x else 0):
    print(f, "|", "; ".join(T[t][:40] for t in sorted(byfunc[f], key=lambda x:int(x,16))))
print("== imm 0x2bc/700 sites ==")
for a, f, t in d["imm"]:
    print(a, f, t)
