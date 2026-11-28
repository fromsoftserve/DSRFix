import sys,logging,os,re
logging.disable(logging.WARNING)
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
from soulstruct.darksouls1r.params import GameParamBND
from soulstruct.base.text.fmg import FMG
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
X="C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/"
names=FMG.from_path(X.replace("ext/","")+"Armor_name_.fmg").entries
rows=GameParamBND.from_path(G+"param/GameParam/GameParam.parambnd.dcx").Armor.rows
C0={b.name for b in FLVER.from_path(X+"c0000.flver").bones}
want=["Elite Knight","Havel","Black Iron","Gold-Hemmed","Robe","Cape","Skirt","Coat","Cloak","Crown","Gold Hemmed","Silver Knight","Chain","Dragon","Witch","Brigand","Cleric","Black Knight","Sunlight","Sage","Giant","Mirror","Ornstein","Smough","Tattered","Dark Wood","Painting","Catarina","Pharis","Royal","Ringed","Hollow","Gough","Lucatiel","Mask"]
sel={}
for k,nm in names.items():
    if not nm: continue
    if k not in rows: continue
    for w in want:
        if w.lower() in nm.lower() and len(sel)<60:
            sel.setdefault(rows[k].EquipmentModel,[]).append(nm)
print("models", len(sel))
out=[]
for mid,nms in sorted(sel.items())[:40]:
    for pre in ["BD","LG","AM","HD"]:
        for g in ["M","F","A"]:
            fn=f"{pre}_{g}_{mid:04d}.partsbnd.dcx"
            if not os.path.exists(G+"parts/"+fn): continue
            try:
                b=Binder.from_path(G+"parts/"+fn)
                e=[x for x in b.entries if str(x.name).endswith(".flver")][0]
                p=X+"_s.flver"; open(p,"wb").write(e.get_uncompressed_data()); f=FLVER.from_path(p)
                ex=sorted({x.name for x in f.bones}-C0)
                ex_s=[x for x in ex if not x.endswith('Nub') and not x.startswith(('bag','R_Weapon','L_Weapon','Model','dmy','SFX','dymmy'))]
                out.append(f"{fn} [{'; '.join(nms[:2])}] bones={len(f.bones)} extras={ex}")
            except Exception as ex_:
                out.append(f"{fn} ERR {str(ex_)[:60]}")
print("\n".join(out))
