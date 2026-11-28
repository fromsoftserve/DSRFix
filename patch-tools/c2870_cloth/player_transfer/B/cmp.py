import sys
sys.argv=['x']
exec(open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/dump_flver.py").read().split('if __name__')[0])
import numpy as np
from soulstruct.containers import Binder
from soulstruct.havok.core import HKX
c0=load_flver("chr/c0000.chrbnd.dcx","c0000.flver","c0000")
print("c0000 flver bones", len(c0.bones), "meshes", len(c0.meshes))
print("c0000 bones:", " ".join(b.name for b in c0.bones))
c28=load_flver("chr/c2870.chrbnd.dcx","c2870.flver","c2870b")
bd=load_flver("parts/BD_A_2870.partsbnd.dcx","BD_A_2870.flver","BD2")
def loc(f):
    d={}
    for b in f.bones:
        t=b.translate; d[b.name.replace(' ','_')]=np.linalg.norm([t.x,t.y,t.z]) if b.parent_bone_index>=0 else 0
    return d
L28,LBD,L0=loc(c28),loc(bd),loc(c0)
print("STRAND-like in c2870 flver:", [n for n in L28 if n.startswith(('Front','Back'))])
print("STRAND-like in BD_A_2870:", [n for n in LBD if n.startswith(('Front','Back'))])
print("STRAND-like in c0000 flver:", [n for n in L0 if n.startswith(('Front','Back'))])
print("cloth-ish names in c0000:", [n for n in L0 if any(k in n.lower() for k in ('cloth','cape','skirt','tab','back','front','strap','ribbon','hem','cape'))])
print("name-match c2870 vs BD (shared):", len(set(L28)&set(LBD)), " c2870 vs c0000:", len(set(L28)&set(L0)), " BD vs c0000:", len(set(LBD)&set(L0)))
print("c28-only (not in BD):", sorted(set(L28)-set(LBD))[:60])
print("BD-only (not in c28):", sorted(set(LBD)-set(L28))[:60])
print("c0000-only (not in c28):", sorted(set(L0)-set(L28))[:60])
print("local-length ratio c2870/BD for shared chain bones:")
for n in ['Pelvis','Spine','Spine1','Neck','Head','L_UpperArm','L_Forearm','L_Hand','L_Thigh','L_Calf','L_Foot']:
    if n in L28 and n in LBD and L28[n]>0 and LBD[n]>0: print(f"  {n:12} c2870={L28[n]:.3f} BD={LBD[n]:.3f} ratio={L28[n]/LBD[n]:.2f}")
    elif n in L28 and n in LBD: print(f"  {n} zero")
for n in ['Pelvis','Spine','Spine1','Neck','L_UpperArm','L_Thigh']:
    if n in L0: print(f"  c0000 {n} local={L0[n]:.3f}")
