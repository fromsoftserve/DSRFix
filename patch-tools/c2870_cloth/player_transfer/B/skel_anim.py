import sys,logging,os
logging.disable(logging.WARNING)
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
from soulstruct.containers import Binder
from soulstruct.havok.core import HKX
from soulstruct.havok.fromsoft.darksouls1r.core import AnimationHKX
from soulstruct.flver import FLVER
ext="C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/"
def bones(p):
    sk=HKX.from_path(p).root.namedVariants[0].variant.skeletons[0]; return [b.name for b in sk.bones]
c0sn=bones(ext+"c0000_Skeleton.hkx"); c28sn=[n.replace(' ','_') for n in bones(ext+"c2870_Skeleton.hkx")]
c0fn=[b.name for b in FLVER.from_path(ext+"c0000.flver").bones]
c28fn=[b.name.replace(' ','_') for b in FLVER.from_path(ext+"c2870b.flver").bones]
print("c0000 skel",len(c0sn),"flver",len(c0fn),"| flver-only:",sorted(set(c0fn)-set(c0sn)))
print("c0000 skel-only:",sorted(set(c0sn)-set(c0fn)))
print("c2870 skel",len(c28sn),"flver",len(c28fn),"| flver-only:",sorted(set(c28fn)-set(c28sn)))
print("c2870 skel-only:",sorted(set(c28sn)-set(c28fn)))
B=Binder.from_path("D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/chr/c0000_a00_hi.anibnd.dcx")
print("c0000_a00_hi entries",len(B.entries))
sk=HKX.from_path(ext+"c0000_Skeleton.hkx").root.namedVariants[0].variant.skeletons[0]
for e in [e for e in B.entries if str(e.name).endswith(".hkx")][:4]:
    nm=str(e.name).replace(chr(92),'/').split('/')[-1]
    p=ext+"anim_"+nm; open(p,'wb').write(e.get_uncompressed_data())
    try:
        c=AnimationHKX.from_path(p).to_interleaved_hkx().animation_container
        names=[sk.bones[bi].name for bi in c.get_track_bone_indices()]
        print(nm,"tracks",len(names),"cloth-ish:",[n for n in names if any(k in n for k in ('Front','Back','waist','pad','side','Twist','Wepon','bag','Po','Shoulder','Skirt','cloth'))])
    except Exception as ex: print("anim err",nm,str(ex)[:150])
print("c0000 anim list sample", [str(e.name).replace(chr(92),'/').split('/')[-1] for e in B.entries][:10])
