"""Offline read-back checks of player_cloth/build against the sources (backup/ or live)."""
import sys, os, struct, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch')); sys.path.insert(0, HERE)
from souls_io import maybe_dcx, bnd3_read
from flver2 import Flver, _u16
import build as B
from soulstruct.havok.core import HKX
ok = True
def check(c, msg):
    global ok
    print(('OK   ' if c else 'FAIL ') + msg); ok &= bool(c)
def ents(p): return {e['id']: e for e in bnd3_read(maybe_dcx(open(p, 'rb').read()))}
for name, sub, changed in [('c0000.chrbnd.dcx', 'chr', {500, 700}), ('c0000.anibnd.dcx', 'chr', {4000000}),
                           ('BD_A_2870.partsbnd.dcx', 'parts', {200}), ('BD_A_2870_M.partsbnd.dcx', 'parts', {200})]:
    a, b = ents(B.src(sub, name)), ents(os.path.join(HERE, 'build', name))
    check(set(b) - set(a) <= {700}, f'{name}: ids {sorted(b)}')
    for i in a:
        if i not in changed:
            check(a[i]['data'] == b[i]['data'] and a[i]['name'] == b[i]['name'], f'{name}: id {i} untouched')
c = ents(os.path.join(HERE, 'build', 'c0000.chrbnd.dcx'))
check(c[700]['name'].endswith(r'\chr\c0000\c0000_c.hkx') and c[700]['name'].startswith(r'N:\FRPG'), 'id 700 name ' + c[700]['name'])
check(len(c[500]['data']) == 0x20 + 16 * 4 + 75 * 8 + 16 * 8 and struct.unpack_from('<HH', c[500]['data'], 8) == (75, 16), f'hkxpwv {len(c[500]["data"])} bytes, header 75/16')
cl = HKX.from_bytes(c[700]['data']).root.namedVariants[0].variant.systems[0]
check(len(cl.rigidBodies) == 15 and len(cl.constraints) == 22, 'cloth hkx reloads: 15 bodies, 22 constraints')
an = ents(os.path.join(HERE, 'build', 'c0000.anibnd.dcx'))
sk = HKX.from_bytes(an[4000000]['data']).root.namedVariants[0].variant.skeletons[0]
names = [x.name for x in sk.bones]
check(len(names) == 75 and names[:61] == [x.name for x in HKX.from_bytes(ents(B.src('chr', 'c0000.anibnd.dcx'))[4000000]['data']).root.namedVariants[0].variant.skeletons[0].bones], 'skeleton 75 bones, first 61 unchanged')
check(all(b.name in names for b in cl.rigidBodies), 'every cloth body names a skeleton bone')
W = B.world_poses(sk)
for body in cl.rigidBodies:
    t = body.motion.motionState.transform
    d = np.linalg.norm(np.array([t[12], t[13], t[14]]) - W[names.index(body.name)][:3, 3])
    if d > 1e-3: check(False, f'body {body.name} off its bone by {d:.4f}')
# FLVER binds recomposed from written euler/translation
for pn in ('BD_A_2870', 'BD_A_2870_M'):
    f = Flver(ents(os.path.join(HERE, 'build', pn + '.partsbnd.dcx'))[200]['data'])
    nd, nm, nb = struct.unpack_from('<3i', f.b, 0x14); bo = 0x80 + nd * 0x40 + nm * 0x20
    rows = []
    for i in range(nb):
        o = bo + i * 0x80
        t = np.array(struct.unpack_from('<3f', f.b, o)); r = struct.unpack_from('<3f', f.b, o + 16)
        par = struct.unpack_from('<h', f.b, o + 28)[0]
        M = np.eye(4); M[:3, :3] = B.Rax('y', r[1]) @ B.Rax('z', r[2]) @ B.Rax('x', r[0]); M[:3, 3] = t
        rows.append((_u16(f.b, struct.unpack_from('<i', f.b, o + 12)[0]), par, M))
    worst = 0
    for i, (n, par, M) in enumerate(rows):
        if not n.startswith('Cloth_'): continue
        G = M; p = par
        while p >= 0: G = rows[p][2] @ G; p = rows[p][1]
        worst = max(worst, np.abs(G - W[names.index(n)]).max())
    check(worst < 0.02, f'{pn}: FLVER cloth bone binds match skeleton (max err {worst:.4f})')
    for m in (1, 3):
        check(f.meshes[m]['bone_count'] <= 38, f'{pn} mesh {m} palette {f.meshes[m]["bone_count"]}')
print('ALL OK' if ok else 'FAILURES')
