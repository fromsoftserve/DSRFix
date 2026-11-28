import sys, logging, os, glob, collections
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.darksouls1r.params.gameparambnd import GameParamBND
from soulstruct.containers import Binder
from soulstruct.base.text.fmg import FMG
from soulstruct.utilities.binary import BinaryReader
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
PARTS = G + "parts/"
have = set(os.path.basename(p) for p in glob.glob(PARTS + "*.partsbnd.dcx"))
gp = GameParamBND.from_path(G + "param/GameParam/GameParam.parambnd.dcx")
A = gp.Armor
# names
b = Binder.from_path(G + "msg/ENGLISH/item.msgbnd.dcx")
names = {}
for e in b.entries:
    if e.name.startswith("Armor_name") and e.entry_id == 12:
        names = dict(FMG.from_reader(BinaryReader(e.data)).items())
cat = {1:'AM',2:'BD',5:'HD',6:'LG',3:'?3',4:'?4',0:'?0'}
gen = {0:'A',1:'M',2:'F',3:'MF'}
rows = [(k, A[k]) for k in A.keys()]
# 1. For each row, which prefix/gender combos exist as files
combo = collections.Counter(); samples = collections.defaultdict(list)
for k, r in rows:
    c = (r.EquipmentModelCategory, r.EquipmentModelGender)
    tag = f"cat{c[0]}/gen{c[1]}"
    if r.EquipmentModel is None: continue
    base = f"{cat.get(c[0],'?')}_*_{r.EquipmentModel:04d}"
    matches = [h for h in have if h.split('_')[0] == cat.get(c[0]) and h.endswith(f"_{r.EquipmentModel:04d}.partsbnd.dcx") or (h.split('_')[0] == cat.get(c[0]) and f"_{r.EquipmentModel:04d}_" in h)]
    sub = sorted(set(h.split('_')[1] for h in matches if len(h.split('_'))>1))
    combo[(tag, tuple(sub))] += 1
    if len(samples[(tag,tuple(sub))]) < 2: samples[(tag, tuple(sub))].append((k, r.EquipmentModel))
for (tag, sub), n in sorted(combo.items()):
    print(f"{tag:14} file-subtypes={sub} rows={n} e.g.{samples[(tag,sub)]}")
print()
# 2. Named rows for models of interest
for k, r in rows:
    if r.EquipmentModel in (2520, 9600, 9900, 2870, 2570) and k % 1000 == 0 or (r.EquipmentModel in (2520,) ):
        print("row", k, "model", r.EquipmentModel, "cat", r.EquipmentModelCategory, "gen", r.EquipmentModelGender, "name", names.get(k))
