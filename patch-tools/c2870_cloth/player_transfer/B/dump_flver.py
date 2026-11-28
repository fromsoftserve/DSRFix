import sys, logging, numpy as np
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
from soulstruct.flver import FLVER
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/"
OUT="C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/B/ext/"
def load_flver(bnd_rel, entry_suffix, tag):
    b=Binder.from_path(G+bnd_rel)
    e=[x for x in b.entries if str(x.name).endswith(entry_suffix)][0]
    p=OUT+tag+".flver"; open(p,"wb").write(e.get_uncompressed_data())
    return FLVER.from_path(p)
def rot(r):
    x,y,z=r.x if hasattr(r,'x') else r[0], r.y if hasattr(r,'y') else r[1], r.z if hasattr(r,'z') else r[2]
    cx,sx=np.cos(x),np.sin(x); cy,sy=np.cos(y),np.sin(y); cz,sz=np.cos(z),np.sin(z)
    Rx=np.array([[1,0,0],[0,cx,-sx],[0,sx,cx]]); Ry=np.array([[cy,0,sy],[0,1,0],[-sy,0,cy]]); Rz=np.array([[cz,-sz,0],[sz,cz,0],[0,0,1]])
    return Rz@Ry@Rx
def world(f):
    W=[None]*len(f.bones)
    def go(i):
        if W[i] is not None: return W[i]
        bn=f.bones[i]; t=np.array([bn.translate.x,bn.translate.y,bn.translate.z])
        R=rot(bn.rotate)
        p=bn.parent_bone_index
        if p<0: W[i]=(t,R)
        else:
            pt,pR=go(p); W[i]=(pt+pR@t, pR@R)
        return W[i]
    for i in range(len(f.bones)): go(i)
    return W
def dump(f, label, verbose_bones=True):
    print(f"=== {label}: bones={len(f.bones)} meshes={len(f.meshes)}")
    W=world(f)
    if verbose_bones:
        for i,bn in enumerate(f.bones):
            p=bn.parent_bone_index
            pn=f.bones[p].name if p>=0 else "-"
            wt=W[i][0]
            print(f"  b{i:03d} {bn.name:<16} parent={pn:<14} local_t=({bn.translate.x:.3f},{bn.translate.y:.3f},{bn.translate.z:.3f}) world_t=({wt[0]:.3f},{wt[1]:.3f},{wt[2]:.3f})")
    for mi,m in enumerate(f.meshes):
        va=m.vertex_arrays[0].array
        pos=np.array(va['position'].tolist(),dtype=float)[:,:3]
        gl=m.local_to_global_bone_indices() if hasattr(m,'local_to_global_bone_indices') else None
        bi=np.array(va['bone_indices'].tolist()); bw=np.array(va['bone_weights'].tolist(),dtype=float)
        cnt={}
        for k in range(len(bi)):
            for j in range(bi.shape[1]):
                if bw[k,j]>1e-3:
                    li=bi[k,j]; g=gl[li] if gl is not None and li < len(gl) else li
                    nm=f.bones[g].name if 0<=g<len(f.bones) else f"?{g}"
                    cnt[nm]=cnt.get(nm,0)+bw[k,j]
        mn,mx=pos.min(0),pos.max(0)
        mtd=m.material.mat_def_path.split("\\")[-1].split("/")[-1]
        top=sorted(cnt.items(), key=lambda x:-x[1])
        print(f"  mesh{mi} mat='{m.material.name}' mtd={mtd} verts={len(pos)} bbox_min=({mn[0]:.3f},{mn[1]:.3f},{mn[2]:.3f}) max=({mx[0]:.3f},{mx[1]:.3f},{mx[2]:.3f}) dyn={m.is_dynamic} default_bone={f.bones[m.default_bone_index].name if m.default_bone_index>=0 else m.default_bone_index}")
        print(f"     weighted bones({len(cnt)}): " + ", ".join(f"{n}:{w:.0f}" for n,w in top))
if __name__=="__main__":
    mode=sys.argv[1]
    if mode=="chr":
        f=load_flver(sys.argv[2], sys.argv[3], sys.argv[4])
    else:
        f=FLVER.from_path(sys.argv[2])
    dump(f, sys.argv[4] if mode=="chr" else sys.argv[2], verbose_bones=(len(sys.argv)<6))
