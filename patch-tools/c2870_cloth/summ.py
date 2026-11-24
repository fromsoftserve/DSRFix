import sys, struct, math, numpy as np
from soulstruct.havok.core import HKX
def h16(x): return struct.unpack('<f', struct.pack('<I', (x.value & 0xffff) << 16))[0]
def deg(r): return f'{math.degrees(r):.1f}'
h = HKX.from_path(sys.argv[1]); s = h.root.namedVariants[0].variant.systems[0]
MT = {1:'dynamic',2:'sphereInertia',3:'boxInertia',4:'KEYFRAMED',5:'fixed',6:'thinBox',7:'character'}
print('| body | motion | mass | linDamp | angDamp | gravF | capsule r | capsule len | filterInfo | layer | sysGroup | sub/noCollide | fric | rest | world pos |')
for b in s.rigidBodies:
    m = b.motion; ms = m.motionState; sh = b.collidable.shape
    mi = m.inertiaAndMassInv; mass = 1/mi[3] if mi[3] else float('inf')
    L = np.linalg.norm(np.array(sh.vertexA[:3]) - np.array(sh.vertexB[:3]))
    fi = b.collidable.broadPhaseHandle.collisionFilterInfo if hasattr(b.collidable.broadPhaseHandle,'collisionFilterInfo') else None
    if fi is None:
        fi = getattr(b.collidable, 'collisionFilterInfo', 0)
    t = ms.transform
    print(f'| {b.name} | {MT.get(m.type,m.type)} | {mass:.2f} | {h16(ms.linearDamping):.3f} | {h16(ms.angularDamping):.3f} | {h16(m.gravityFactor):.2f} | {sh.radius:.3f} | {L:.3f} | 0x{fi:08x} | {fi&0x1f} | {fi>>16} | {(fi>>5)&0x1f}/{(fi>>10)&0x1f} | {b.material.friction:.2f} | {b.material.restitution:.2f} | ({t[12]:.2f},{t[13]:.2f},{t[14]:.2f}) |')
print()
nm = {id(b): b.name for b in s.rigidBodies}
for c in s.constraints:
    d = c.data; tn = type(d).__name__
    A, B = [nm.get(id(e), '?') for e in c.entities]
    line = f'{c.name:10} {tn:26} A={A:10} B={B:10} prio={c.priority}'
    if tn == 'hkpRagdollConstraintData':
        a = d.atoms
        pivB = a.transforms.transformB[12:15]
        line += f' twist=[{deg(a.twistLimit.minAngle)},{deg(a.twistLimit.maxAngle)}] cone={deg(a.coneLimit.maxAngle)} planes=[{deg(a.planesLimit.minAngle)},{deg(a.planesLimit.maxAngle)}] friction={a.angFriction.maxFrictionTorque} tau={a.coneLimit.angularLimitsTauFactor:.2f} motors={a.ragdollMotors.isEnabled} pivotInB=({pivB[0]:.3f},{pivB[1]:.3f},{pivB[2]:.3f})'
    elif tn == 'hkpStiffSpringConstraintData':
        a = d.atoms
        ss = a.spring
        line += f' pivots A={tuple(round(x,3) for x in a.pivots.translationA[:3])} B={tuple(round(x,3) for x in a.pivots.translationB[:3])} length={getattr(ss,"length",None)} maxLength={getattr(ss,"maxLength",None)}'
    else:
        line += ' ' + str(d)[:400]
    if hasattr(c, 'chainedEntities'):
        line += ' chain=' + str([nm.get(id(e), '?') for e in c.chainedEntities])
    print(line)
