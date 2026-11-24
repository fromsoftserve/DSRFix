"""Max rotation (deg, vs frame 0) of cloth/waist bones per anim. usage: anim_motion.py Skeleton.hkx a00_XXXX.hkx..."""
import sys, numpy as np
from soulstruct.havok.fromsoft.darksouls1r.core import AnimationHKX
from soulstruct.havok.core import HKX
sk = HKX.from_path(sys.argv[1]).root.namedVariants[0].variant.skeletons[0]
for p in sys.argv[2:]:
    c = AnimationHKX.from_path(p).to_interleaved_hkx().animation_container
    fr = c.interleaved_data
    print(p, 'frames', len(fr))
    for ti, bi in enumerate(c.get_track_bone_indices()):
        n = sk.bones[bi].name
        if n.startswith(('Back','Front','L_waist','R_waist','Spine1','L Thigh')) and not n.endswith('Nub'):
            r = np.array([list(f[ti].rotation)[:4] for f in fr], float)
            print(f'   {n:12} {np.degrees(2*np.arccos(np.abs(r @ r[0]).clip(0,1))).max():6.2f}')
