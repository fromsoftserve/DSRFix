import sys, logging
sys.stdout.reconfigure(encoding='utf-8'); logging.disable(logging.CRITICAL)
from soulstruct.havok.core import HKX
D = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/c0000/"
h = HKX.from_path(D + "c0000.hkx")
for nv in h.root.namedVariants:
    if nv.className == "hkpPhysicsData":
        pd = nv.variant
        ps = pd.systems[0]
        bodies = ps.rigidBodies
        print("hkpPhysicsData systems", len(pd.systems), "rigidBodies", len(bodies), "constraints", len(ps.constraints))
        print("bodies:", [b.name for b in bodies])
        print("constraints:", [(c.name, type(c.data).__name__) for c in ps.constraints][:40])
        print("motion types:", [b.motion.type for b in bodies][:40])
    if nv.className == "hkaRagdollInstance":
        r = nv.variant
        print("ragdoll bones", len(r.bones) if hasattr(r,'bones') else '?', [b.name for b in r.bones][:40] if hasattr(r,'bones') else '')
    if nv.className == "hkaAnimationContainer":
        print("anim container skeletons", [len(s.bones) for s in nv.variant.skeletons])
