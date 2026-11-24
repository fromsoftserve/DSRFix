"""CPU-skin the rebuilt BD_A_2870 with the cloth strands swung, render front/side/back PNG.
usage: <venv python> -I skin_preview.py out.png"""
import sys, os, struct, numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch')); sys.path.insert(0, HERE)
from souls_io import maybe_dcx, bnd3_read
from flver2 import Flver
import build as B
from soulstruct.havok.core import HKX
import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
from matplotlib.collections import PolyCollection
sk = HKX.from_path(os.path.join(HERE, 'build', 'Skeleton.hkx')).root.namedVariants[0].variant.skeletons[0]
W = B.world_poses(sk); names = [b.name for b in sk.bones]
f = Flver([e for e in bnd3_read(maybe_dcx(open(os.path.join(HERE, 'build', 'BD_A_2870.partsbnd.dcx'), 'rb').read())) if e['id'] == 200][0]['data'])
fn = []
nd, nm, nb = struct.unpack_from('<3i', f.b, 0x14); bo = 0x80 + nd * 0x40 + nm * 0x20
from flver2 import _u16
for i in range(nb): fn.append(_u16(f.b, struct.unpack_from('<i', f.b, bo + i * 0x80 + 12)[0]))
def posed(angles):
    """angles: strand -> (root deg, per-inner-joint deg) rotation about world X (+ = hem swings toward -z/front)."""
    P = [m.copy() for m in W]
    for i, n in enumerate(names):
        if n.startswith('Cloth_'):
            s = n.split('_')[1]; k = int(n.split('_')[2])
            a0, a1 = angles.get(s, (0, 0))
            ang = np.radians(a0 if k == 0 else a1)
            R = B.Rax('x', -ang)
            pi = sk.parentIndices[i]
            L = np.linalg.inv(W[pi]) @ W[i]
            M = P[pi] @ L
            pivot = M[:3, 3].copy()
            M[:3, :3] = R @ M[:3, :3]
            P[i] = M
            # children recomputed in order (parents precede children)
        else:
            pi = sk.parentIndices[i]
            if pi >= 0 and names[pi].startswith('Cloth_'):
                P[i] = P[pi] @ np.linalg.inv(W[pi]) @ W[i]
    return P
def skin(P, m):
    mesh = f.meshes[m]; vb = f.vbuffers[mesh['vbuffers'][0]]; lay = f.layouts[vb['layout']]
    pal = list(struct.unpack_from('<%di' % mesh['bone_count'], f.b, struct.unpack_from('<i', f.b, f.mesh_off + m * 0x30 + 0x1C)[0]))
    mI = next(x for x in lay if x['sem'] == 2); mW = next(x for x in lay if x['sem'] == 1)
    out = []
    for k in range(vb['vcount']):
        o = f.data_off + vb['boff'] + k * vb['vsize']
        p = np.array(list(struct.unpack_from('<3f', f.b, o)) + [1.0])
        idx = f.b[o + mI['off']:o + mI['off'] + 4]; w = np.array(struct.unpack_from('<4h', f.b, o + mW['off'])) / 32767
        acc = np.zeros(4)
        for j in range(4):
            if w[j] > 0:
                si = names.index(fn[pal[idx[j]]])
                acc += w[j] * (P[si] @ np.linalg.inv(W[si]) @ p)
        out.append(acc[:3])
    return np.array(out)
poses = [('bind', {}), ('swing fwd 30/15', {s: (30, 15) for s in ('F', 'BM', 'BL', 'BR')}), ('swing back 30/15', {s: (-30, -15) for s in ('F', 'BM', 'BL', 'BR')})]
fig, axes = plt.subplots(len(poses), 3, figsize=(15, 5 * len(poses)))
for r, (title, ang) in enumerate(poses):
    P = posed(ang)
    meshes = {0: '#cccccc', 2: '#999999', 4: '#888888', 1: '#d9822b', 3: '#2b8fd9'}
    for c, (ai, aj, nm, flip) in enumerate([(0, 1, 'front (from -z)', False), (2, 1, 'side (z,y)', False), (0, 1, 'back (from +z)', True)]):
        ax = axes[r][c]; polys = []; cols = []; dep = []
        for m, col in meshes.items():
            V = skin(P, m) if m in (1, 3) else np.array(f.positions(m))
            for fs in f.mesh_lod0_facesets(m):
                for t in f.triangles(fs):
                    tri = V[list(t)]
                    polys.append(tri[:, [ai, aj]]); cols.append(col)
                    d = tri[:, 2].mean() if c != 1 else tri[:, 0].mean()
                    dep.append(d if flip else -d)
        o = np.argsort(dep)
        ax.add_collection(PolyCollection([polys[i] for i in o], facecolors=[cols[i] for i in o], edgecolors='k', linewidths=0.1))
        ax.set_xlim(-0.6, 0.6); ax.set_ylim(0.7, 1.6); ax.set_aspect('equal'); ax.set_title(f'{title}: {nm}'); ax.grid(alpha=0.3)
plt.tight_layout(); plt.savefig(sys.argv[1], dpi=55)
