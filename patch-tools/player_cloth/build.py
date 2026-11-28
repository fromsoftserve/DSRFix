"""Player Giant Armor tabard "cloth rigid" rig, cloned from the Anor Londo giant (c2870_c.hkx).

Outputs into player_cloth/build/:
  c0000.anibnd.dcx      Skeleton.hkx + 14 cloth bones (appended, parented to Spine1)
  c0000.chrbnd.dcx      + id 700 c0000_c.hkx (player-scaled giant rig), c0000.hkxpwv extended to 75 bones
  BD_A_2870(.|_M).partsbnd.dcx   tabard meshes 1/3 reskinned to the cloth bones below y=1.22
Run with the scratch venv python (soulstruct-havok 1.5.0 + generated hkpStiffSpring* types):
  <venv>/python -I build.py
See player-cloth.md for the design.
"""
import sys, os, struct, copy, json, hashlib
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
GAME = os.path.dirname(MOD)
if not os.path.exists(os.path.join(GAME, 'chr', 'c0000.chrbnd.dcx')):
    GAME = os.environ.get('DSR_GAME', r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED')
# --parts: dormant per-part route (2026-11-28 world-add trace). The rig goes into the partsbnd as
# hkx id 300; c0000 anibnd/chrbnd are read only (for Spine1's bind pose) and are not written.
PARTS_ROUTE = '--parts' in sys.argv
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
sys.path.insert(0, HERE)
from souls_io import maybe_dcx, dcx_read, dcx_write, bnd3_read, bnd3_rebuild, SEP
import flver_write as fw
from flver2 import Flver
from bnd3w import bnd3_write
from soulstruct.havok.core import HKX
from soulstruct.utilities.maths import Vector4
from soulstruct.havok.utilities.maths import Quaternion

OUT = os.path.join(HERE, 'build_parts' if PARTS_ROUTE else 'build')
SCALE_LOG = []
os.makedirs(OUT, exist_ok=True)

# ---------------------------------------------------------------- rig design (world bind space, metres)
ROOT_Y, TIP_Y = 1.22, 0.84          # root joints at Spine1 height; tabard hem ~0.82-0.84
STRANDS = {
    # name: (giant template strand, list of joint points + tip; first = root)
    'F':  ('Front', [(0.0, y, -0.255) for y in np.linspace(ROOT_Y, TIP_Y - 0.02, 5)]),
    'BM': ('Back_M', [(0.0, y, 0.180) for y in np.linspace(ROOT_Y, TIP_Y - 0.02, 5)]),
    'BL': ('Back_L', [(x, y, 0.170) for x, y in zip(np.linspace(0.27, 0.13, 4), np.linspace(ROOT_Y, TIP_Y, 4))]),
    'BR': ('Back_R', [(-x, y, 0.170) for x, y in zip(np.linspace(0.27, 0.13, 4), np.linspace(ROOT_Y, TIP_Y, 4))]),
}
TIES = [('BL', 1, 'BM', 1), ('BL', 2, 'BM', 2), ('BR', 1, 'BM', 1), ('BR', 2, 'BM', 2)]
SEG_R_FRAC = 0.25                   # capsule radius / segment length (giant: ~0.20-0.25)
TORSO = dict(a=(0.15, 0.06, 0.0), b=(0.15, -0.06, 0.0), r=0.17)   # Spine1-local keyframed proxy
TABARD_MESHES = (1, 3)


def bone_name(s, i):
    return 'Cloth_%s_%02d' % (s, i)


# ---------------------------------------------------------------- math
def qmat(q):
    x, y, z, w = q
    return np.array([[1 - 2*(y*y + z*z), 2*(x*y - z*w), 2*(x*z + y*w)],
                     [2*(x*y + z*w), 1 - 2*(x*x + z*z), 2*(y*z - x*w)],
                     [2*(x*z - y*w), 2*(y*z + x*w), 1 - 2*(x*x + y*y)]])


def matq(m):
    t = np.trace(m)
    if t > 0:
        s = np.sqrt(t + 1) * 2
        return np.array([(m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s, s / 4])
    i = int(np.argmax(np.diag(m)))
    j, k = (i + 1) % 3, (i + 2) % 3
    s = np.sqrt(1 + m[i, i] - m[j, j] - m[k, k]) * 2
    q = np.zeros(4)
    q[i] = s / 4; q[j] = (m[j, i] + m[i, j]) / s; q[k] = (m[k, i] + m[i, k]) / s; q[3] = (m[k, j] - m[j, k]) / s
    return q


def Rax(axis, a):
    c, s = np.cos(a), np.sin(a)
    return {'x': np.array([[1, 0, 0], [0, c, -s], [0, s, c]]),
            'y': np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]]),
            'z': np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])}[axis]


def flver_euler(m):
    """FLVER bone rotation (rx, ry, rz) with R = Ry @ Rz @ Rx (measured on BD_A_2870 bones 0-15)."""
    rz = np.arcsin(np.clip(m[1, 0], -1, 1))
    ry = np.arctan2(-m[2, 0], m[0, 0])
    rx = np.arctan2(-m[1, 2], m[1, 1])
    e = np.array([rx, ry, rz])
    assert np.abs(Rax('y', ry) @ Rax('z', rz) @ Rax('x', rx) - m).max() < 1e-5, 'euler'
    return e


def world_poses(sk):
    W = []
    for i in range(len(sk.bones)):
        t = sk.referencePose[i]
        M = np.eye(4)
        M[:3, :3] = qmat(list(t.rotation)[:4]) * np.array(list(t.scale)[:3])
        M[:3, 3] = list(t.translation)[:3]
        p = sk.parentIndices[i]
        W.append(W[p] @ M if p >= 0 else M)
    return W


def frame(x_dir, side_hint=np.array([1.0, 0, 0])):
    x = x_dir / np.linalg.norm(x_dir)
    y = side_hint - x * (side_hint @ x); y /= np.linalg.norm(y)
    z = np.cross(x, y)
    return np.stack([x, y, z], axis=1)


def htrans(R, t, w=0.0):
    """hkTransform tuple: rotation columns then translation, 4 floats each."""
    return tuple(list(R[:, 0]) + [0.0] + list(R[:, 1]) + [0.0] + list(R[:, 2]) + [0.0] + list(t) + [w])


def V4(*a):
    a = list(a) + [0.0] * (4 - len(a))
    return Vector4(tuple(float(x) for x in a))


# ---------------------------------------------------------------- inputs
def src(sub, name):
    """pre-install originals: player_cloth/backup/ once install.py has run, else the live file."""
    bk = os.path.join(HERE, 'backup', name)
    return bk if os.path.exists(bk) else os.path.join(GAME, sub, name)


def read_bnd(path):
    raw = open(path, 'rb').read()
    hdr, d = dcx_read(raw)
    return hdr, d, bnd3_read(d)


def entry(ents, pred):
    return next(e for e in ents if pred(e))


def sha(b):
    return hashlib.sha1(b).hexdigest()[:8]


def splice_thsh(new, orig):
    """soulstruct re-emits one type hash differently; restore the original THSH section (same size)."""
    def find(b, tag):
        o = b.index(b'TYPE') - 4
        end = o + (struct.unpack_from('>I', b, o)[0] & 0x3FFFFFFF)
        o += 8
        while o < end:
            s = struct.unpack_from('>I', b, o)[0] & 0x3FFFFFFF
            if b[o + 4:o + 8] == tag:
                return o, s
            o += s
        raise KeyError(tag)
    o1, s1 = find(orig, b'THSH'); o2, s2 = find(new, b'THSH')
    if s1 != s2:
        print('  THSH size differs (%d vs %d), kept soulstruct hashes' % (s1, s2))
        return new
    return new[:o2] + orig[o1:o1 + s1] + new[o2 + s2:]


def main():
    log = {}
    ani_hdr, ani, ani_ents = read_bnd(src('chr', 'c0000.anibnd.dcx'))
    chr_hdr, chrb, chr_ents = read_bnd(src('chr', 'c0000.chrbnd.dcx'))
    _, gchr, gents = read_bnd(os.path.join(GAME, 'chr', 'c2870.chrbnd.dcx'))
    sk_e = entry(ani_ents, lambda e: e['id'] == 4000000)
    sk_raw = sk_e['data']
    skh = HKX.from_bytes(sk_raw)
    sk = skh.root.namedVariants[0].variant.skeletons[0]
    assert len(sk.bones) == 61, len(sk.bones)
    names = [b.name for b in sk.bones]
    W = world_poses(sk)
    sp1 = names.index('Spine1')
    S1 = W[sp1]
    assert np.allclose(S1[:3, 0], [0, 1, 0], atol=1e-3), 'Spine1 X should be world up'

    # ---- bone world frames
    bones = []   # dict(name, strand, k, parent(name), Wm 4x4, seglen, child_pos)
    for s, (tmpl, pts) in STRANDS.items():
        pts = [np.array(p) for p in pts]
        for k in range(len(pts) - 1):
            R = frame(pts[k + 1] - pts[k])
            M = np.eye(4); M[:3, :3] = R; M[:3, 3] = pts[k]
            bones.append(dict(name=bone_name(s, k), strand=s, k=k, tmpl='%s_%02d' % (tmpl, k),
                              parent='Spine1' if k == 0 else bone_name(s, k - 1), W=M,
                              seglen=float(np.linalg.norm(pts[k + 1] - pts[k]))))
    bidx = {b['name']: b for b in bones}
    log['bones'] = [(b['name'], b['parent'], [round(float(x), 3) for x in b['W'][:3, 3]], round(b['seglen'], 3)) for b in bones]

    # ---- 1. skeleton
    for b in bones:
        pi = names.index(b['parent'])
        L = np.linalg.inv(W[pi]) @ b['W']
        hb = copy.deepcopy(sk.bones[sp1]); hb.name = b['name']
        rp = copy.deepcopy(sk.referencePose[sp1])
        rp.translation = V4(*L[:3, 3])
        q = matq(L[:3, :3]); rp.rotation = Quaternion(tuple(float(x) for x in q))
        rp.scale = V4(1, 1, 1)
        sk.bones.append(hb); sk.parentIndices.append(pi); sk.referencePose.append(rp)
        names.append(b['name']); W.append(world_poses(sk)[-1])
        assert np.abs(W[-1] - b['W']).max() < 1e-4, b['name']
    sk_new = splice_thsh(bytes(skh.to_bytes()), sk_raw)
    chk = HKX.from_bytes(sk_new).root.namedVariants[0].variant.skeletons[0]
    assert len(chk.bones) == 61 + len(bones) and chk.bones[-1].name == bones[-1]['name']
    nb_total = len(chk.bones)

    # ---- 2. cloth hkx from the giant template
    g_raw = entry(gents, lambda e: e['id'] == 700)['data']
    gh = HKX.from_bytes(g_raw)
    gsys = gh.root.namedVariants[0].variant.systems[0]
    gb = {b.name: b for b in gsys.rigidBodies}
    g_rag = next(c for c in gsys.constraints if type(c.data).__name__ == 'hkpRagdollConstraintData')
    g_chain = next(c for c in gsys.constraints if type(c).__name__ == 'hkpConstraintChainInstance')
    g_spring = next(c for c in gsys.constraints if type(c.data).__name__ == 'hkpStiffSpringConstraintData')
    g_rag_by_child = {}
    for c in gsys.constraints:
        if type(c.data).__name__ == 'hkpRagdollConstraintData':
            g_rag_by_child[c.entities[0].name] = c
    RFIX = np.array(g_rag.data.atoms.transforms.transformA).reshape(4, 4)[:3, :3].T  # columns
    assert np.allclose(RFIX, [[1, 0, 0], [0, 0, -1], [0, 1, 0]], atol=1e-6), RFIX

    def set_body(body, name, Wm, cap_a, cap_b, r, keyframed=False, tmpl_body=None):
        body.name = name
        sh = body.collidable.shape
        sh.radius = float(r)
        sh.vertexA = V4(*cap_a, r); sh.vertexB = V4(*cap_b, r)
        ms = body.motion.motionState
        R, p = Wm[:3, :3], Wm[:3, 3]
        ms.transform = htrans(R, p, 1.0)
        com_l = (np.array(cap_a) + np.array(cap_b)) / 2 if not keyframed else np.zeros(3)
        com_w = R @ com_l + p
        q = matq(R)
        ms.sweptTransform = (V4(*com_w), V4(*com_w), V4(*q), V4(*q), V4(*com_l))
        ms.objectRadius = float((np.linalg.norm(np.array(cap_b) - np.array(cap_a)) / 2 + r) * 1.11)
        if tmpl_body is not None:
            # keep the giant's I/(m L^2): inverse inertia scales with (L_giant / L_player)^2
            tsh = tmpl_body.collidable.shape
            lg = float(np.linalg.norm(np.array(tsh.vertexB[:3]) - np.array(tsh.vertexA[:3])))
            lp = float(np.linalg.norm(np.array(cap_b) - np.array(cap_a)))
            k = (lg / lp) ** 2
            ii = list(tmpl_body.motion.inertiaAndMassInv)
            body.motion.inertiaAndMassInv = V4(ii[0] * k, ii[1] * k, ii[2] * k, ii[3])
            SCALE_LOG.append((name, round(k, 2)))

    bodies = {}
    anchor = copy.deepcopy(gb['Spine1'])
    set_body(anchor, 'Spine1', S1, TORSO['a'], TORSO['b'], TORSO['r'], keyframed=True)
    bodies['Spine1'] = anchor
    for b in bones:
        L = b['seglen']; r = SEG_R_FRAC * L
        tb = gb[b['tmpl']] if b['tmpl'] in gb else gb['Back_M_01']
        body = copy.deepcopy(tb)
        set_body(body, b['name'], b['W'], (0.105 * L, 0, 0), (0.895 * L, 0, 0), r, tmpl_body=tb)
        bodies[b['name']] = body

    constraints = []
    # ragdoll limit constraints (child = A, parent = B), limits copied from the giant counterpart
    for b in bones:
        tmpl = g_rag_by_child.get(b['tmpl']) or g_rag_by_child[('%s_01' % b['tmpl'][:-3])]
        c = copy.deepcopy(tmpl)
        c.name = b['name']
        P = bidx[b['parent']]['W'] if b['parent'] in bidx else S1
        Rrel = P[:3, :3].T @ b['W'][:3, :3]
        trel = P[:3, :3].T @ (b['W'][:3, 3] - P[:3, 3])
        a = c.data.atoms
        a.transforms.transformA = htrans(RFIX, np.zeros(3))
        a.transforms.transformB = htrans(Rrel @ RFIX, trel)
        a.ragdollMotors.target_bRca = tuple(list(htrans(Rrel @ RFIX, trel))[:12])
        c.entities = [bodies[b['name']], bodies[b['parent']]]
        constraints.append(c)
    # one ball-socket chain per strand
    for s in STRANDS:
        chain = [bodies['Spine1']] + [bodies[b['name']] for b in bones if b['strand'] == s]
        c = copy.deepcopy(g_chain)
        seg = np.mean([b['seglen'] for b in bones if b['strand'] == s])
        c.data.maxErrorDistance = float(g_chain.data.maxErrorDistance * seg / 0.495)  # giant back segment 0.495 m
        infos = []
        for k in range(1, len(chain)):
            par = S1 if k == 1 else bidx[chain[k - 1].name]['W']
            ch = bidx[chain[k].name]['W']
            inf = copy.deepcopy(c.data.infos[0])
            inf.pivotInA = V4(*(par[:3, :3].T @ (ch[:3, 3] - par[:3, 3])))
            inf.pivotInB = V4(0, 0, 0)
            infos.append(inf)
        c.data.infos = infos
        c.entities = [chain[0], chain[1]]
        c.chainedEntities = chain
        constraints.append(c)
    # stiff-spring cross-ties (rigid rods between bone origins)
    for s1, k1, s2, k2 in TIES:
        n1, n2 = bone_name(s1, k1), bone_name(s2, k2)
        c = copy.deepcopy(g_spring)
        c.name = n1
        L = float(np.linalg.norm(bidx[n1]['W'][:3, 3] - bidx[n2]['W'][:3, 3]))
        sp = c.data.atoms.spring
        sp.length = L; sp.maxLength = L
        c.data.atoms.pivots.translationA = V4(0, 0, 0); c.data.atoms.pivots.translationB = V4(0, 0, 0)
        c.entities = [bodies[n1], bodies[n2]]
        constraints.append(c)
        log.setdefault('ties', []).append((n1, n2, round(L, 3)))
    gsys.rigidBodies = [bodies['Spine1']] + [bodies[b['name']] for b in bones]
    gsys.constraints = constraints
    cloth_new = splice_thsh(bytes(gh.to_bytes()), g_raw)
    # verify reload + topology
    ch = HKX.from_bytes(cloth_new).root.namedVariants[0].variant.systems[0]
    assert [b.name for b in ch.rigidBodies] == ['Spine1'] + [b['name'] for b in bones]
    assert len(ch.constraints) == len(bones) + len(STRANDS) + len(TIES)
    for c in ch.constraints:
        if hasattr(c, 'chainedEntities'):
            assert c.chainedEntities[0].name == 'Spine1'
            assert all(c.data.infos[i].pivotInB[0] == 0 for i in range(len(c.data.infos)))
    log['cloth'] = dict(bodies=len(ch.rigidBodies), constraints=len(ch.constraints), size=len(cloth_new))
    log['inertia_scale'] = SCALE_LOG

    # ---- 3. hkxpwv: append empty per-bone entries
    pwv = entry(chr_ents, lambda e: e['id'] == 500)['data']
    nbones, nrag = struct.unpack_from('<HH', pwv, 8)
    assert nbones == 61 and nrag == 16 and len(pwv) == 0x20 + 4 * nrag + 8 * nbones + 8 * nrag, (nbones, nrag, len(pwv))
    cut = 0x20 + 4 * nrag + 8 * nbones
    pwv_new = bytearray(pwv[:cut] + struct.pack('<HHI', 0xFFFF, 0, 0) * len(bones) + pwv[cut:])
    struct.pack_into('<H', pwv_new, 8, nb_total)
    pwv_new = bytes(pwv_new)

    # ---- 4. chrbnd: replace pwv, add id 700
    ents = [dict(id=e['id'], name=e['name'], data=e['data']) for e in chr_ents]
    for e in ents:
        if e['id'] == 500:
            e['data'] = pwv_new
    assert not any(e['id'] == 700 for e in ents), 'c0000.chrbnd already has id 700 (installed?)'
    base = entry(chr_ents, lambda e: e['id'] == 300)['name']
    ents.append(dict(id=700, name=base[:-len('c0000.hkx')] + 'c0000_c.hkx', data=cloth_new))
    chr_new = dcx_write(chr_hdr, bnd3_write(chrb, ents))
    ani_i = next(i for i, e in enumerate(ani_ents) if e['id'] == 4000000)
    ani_new = dcx_write(ani_hdr, bnd3_rebuild(ani, {ani_i: sk_new}))

    # ---- 5. FLVER reskin
    parts_out = {}
    for pname in ('BD_A_2870', 'BD_A_2870_M'):
        phdr, pb, pents = read_bnd(src('parts', pname + '.partsbnd.dcx'))
        fi = next(i for i, e in enumerate(pents) if e['id'] == 200)
        fl_raw = pents[fi]['data']
        doc = fw.Doc(fl_raw)
        flv = Flver(fl_raw)
        fnames = [b['name'] for b in doc.bones]
        assert not any(n.startswith('Cloth_') for n in fnames)
        sp1_f = fnames.index('Spine1')
        # append FLVER bones (hierarchy, local TRS like the skeleton)
        start = len(doc.bone_raw)
        newidx = {}
        for b in bones:
            newidx[b['name']] = start + len(newidx)
        for b in bones:
            pW = S1 if b['parent'] == 'Spine1' else bidx[b['parent']]['W']
            L = np.linalg.inv(pW) @ b['W']
            r = bytearray(doc.bone_raw[sp1_f])
            e = flver_euler(L[:3, :3])
            struct.pack_into('<3f', r, 0x00, *L[:3, 3])
            struct.pack_into('<3f', r, 0x10, *e)
            par = sp1_f if b['parent'] == 'Spine1' else newidx[b['parent']]
            kids = [x for x in bones if x['parent'] == b['name']]
            struct.pack_into('<hh', r, 0x1C, par, newidx[kids[0]['name']] if kids else -1)
            struct.pack_into('<3f', r, 0x20, 1, 1, 1)
            struct.pack_into('<hh', r, 0x2C, -1, -1)
            struct.pack_into('<3f', r, 0x30, -0.05, -0.05, -0.05)
            struct.pack_into('<i', r, 0x3C, 0)
            struct.pack_into('<3f', r, 0x40, b['seglen'] + 0.05, 0.05, 0.05)
            doc.bone_raw.append(r)
            doc.bones.append(dict(name=b['name']))
        # sibling links: roots join Spine1's child list
        roots = [newidx[b['name']] for b in bones if b['parent'] == 'Spine1']
        first_child = struct.unpack_from('<h', doc.bone_raw[sp1_f], 0x1E)[0]
        sib = first_child
        if sib < 0:
            struct.pack_into('<h', doc.bone_raw[sp1_f], 0x1E, roots[0]); last = None
        else:
            while struct.unpack_from('<h', doc.bone_raw[sib], 0x2C)[0] >= 0:
                sib = struct.unpack_from('<h', doc.bone_raw[sib], 0x2C)[0]
            last = sib
        prev = last
        for ri in roots:
            if prev is not None:
                struct.pack_into('<h', doc.bone_raw[prev], 0x2C, ri)
                struct.pack_into('<h', doc.bone_raw[ri], 0x2E, prev)
            prev = ri
        struct.pack_into('<i', doc.header, 0x1C, len(doc.bone_raw))

        data = bytearray(doc.data)
        stats = {}
        for m in TABARD_MESHES:
            mesh = flv.meshes[m]
            pal = list(struct.unpack('<%di' % mesh['bone_count'], doc.mesh_parts[m]['bones']))
            vb = flv.vbuffers[mesh['vbuffers'][0]]
            lay = flv.layouts[vb['layout']]
            mI = next(x for x in lay if x['sem'] == 2); mW = next(x for x in lay if x['sem'] == 1); mP = next(x for x in lay if x['sem'] == 0)
            assert mI['type'] == 0x11 and mW['type'] == 0x1A and mP['type'] == 0x02
            changed = 0
            for k in range(vb['vcount']):
                o = vb['boff'] + k * vb['vsize']
                p = np.array(struct.unpack_from('<3f', data, o + mP['off']))
                infl = cloth_weights(p)
                if not infl:
                    continue
                slots = []
                for name, w in infl:
                    gi = newidx[name]
                    if gi not in pal:
                        pal.append(gi)
                    slots.append((pal.index(gi), w))
                slots = sorted(slots, key=lambda s: -s[1])[:4]
                tot = sum(w for _, w in slots)
                ws = [int(round(w / tot * 32767)) for _, w in slots]
                ws[0] += 32767 - sum(ws)
                idx = [s[0] for s in slots] + [0] * (4 - len(slots))
                ws = ws + [0] * (4 - len(ws))
                struct.pack_into('<4B', data, o + mI['off'], *idx)
                struct.pack_into('<4h', data, o + mW['off'], *ws)
                changed += 1
            assert len(pal) <= 38, ('palette', pname, m, len(pal))
            doc.mesh_parts[m]['bones'] = struct.pack('<%di' % len(pal), *pal)
            struct.pack_into('<i', doc.mesh_raw[m], 0x14, len(pal))
            stats[m] = dict(verts=vb['vcount'], reskinned=changed, palette=len(pal))
        doc.data = bytes(data)
        fl_new = doc.emit()
        f2 = Flver(fl_new)
        assert len([1 for _ in range(1)]) and f2.meshes[1]['bone_count'] == stats[1]['palette']
        pe = [dict(id=e['id'], name=e['name'], data=e['data']) for e in pents]
        pe[fi]['data'] = fl_new
        if PARTS_ROUTE:
            # parts dispatcher 0x559630: id 300 -> hkx slot 0, paired with model slot 0 (id 200)
            assert not any(e['id'] // 100 == 3 for e in pe), 'partsbnd already has an id 3xx'
            fname = pe[fi]['name']
            pe.append(dict(id=300, name=fname[:fname.rindex('.')] + '.hkx', data=cloth_new))
            pe.sort(key=lambda e: e['id'])
        parts_out[pname] = dcx_write(phdr, bnd3_write(pb, pe))
        log[pname] = stats

    # ---- write
    outs = {} if PARTS_ROUTE else {'c0000.anibnd.dcx': ani_new, 'c0000.chrbnd.dcx': chr_new}
    outs.update({k + '.partsbnd.dcx': v for k, v in parts_out.items()})
    for k, v in outs.items():
        open(os.path.join(OUT, k), 'wb').write(v)
        log.setdefault('files', {})[k] = sha(v)
    open(os.path.join(OUT, 'c0000_c.hkx'), 'wb').write(cloth_new)
    open(os.path.join(OUT, 'Skeleton.hkx'), 'wb').write(sk_new)
    open(os.path.join(OUT, 'build_log.json'), 'w').write(json.dumps(log, indent=1, default=str))
    print(json.dumps(log, indent=1, default=str))


# ---------------------------------------------------------------- skin weights
def _strand_at(s, y):
    """-> (x, segment float index) of strand s at height y, or None above root."""
    pts = np.array(STRANDS[s][1])
    if y > pts[0][1]:
        return None
    ys = pts[:, 1]
    k = np.clip(np.searchsorted(-ys, -y) - 1, 0, len(pts) - 2)
    f = (ys[k] - y) / (ys[k] - ys[k + 1])
    f = min(max(f, 0.0), 1.0) if k < len(pts) - 2 else max(f, 0.0)
    x = pts[k][0] + (pts[k + 1][0] - pts[k][0]) * min(f, 1.0)
    return x, k + f


def _along(s, t):
    """bone weights along strand s at segment coordinate t, blending +-25% around inner joints."""
    n = len(STRANDS[s][1]) - 1
    k = int(np.floor(t)); f = t - k
    k = min(k, n - 1)
    if k == n - 1 and t >= n - 1:
        f = min(t - k, 1.0)
    out = {bone_name(s, k): 1.0}
    if f < 0.25 and k > 0:
        a = 0.5 + 2 * f            # 0.5 at the joint -> 1.0 at 25 %
        out = {bone_name(s, k): a, bone_name(s, k - 1): 1 - a}
    elif f > 0.75 and k < n - 1:
        a = 0.5 + 2 * (1 - f)
        out = {bone_name(s, k): a, bone_name(s, k + 1): 1 - a}
    return out


def cloth_weights(p):
    x, y, z = p
    if y > ROOT_Y:
        return None
    if z < -0.054:                                   # front strap
        if abs(x) > 0.20:
            return None
        sx = _strand_at('F', y)
        return sorted(_along('F', sx[1]).items(), key=lambda kv: -kv[1]) if sx else None
    side = 'BL' if x >= 0 else 'BR'
    sm = _strand_at('BM', y); ss = _strand_at(side, y)
    if not sm or not ss:
        return None
    wl = min(max(abs(x) / max(abs(ss[0]), 1e-3), 0.0), 1.0)
    w = {}
    for n, v in _along('BM', sm[1]).items():
        w[n] = w.get(n, 0) + v * (1 - wl)
    for n, v in _along(side, ss[1]).items():
        w[n] = w.get(n, 0) + v * wl
    return sorted([(n, v) for n, v in w.items() if v > 1e-3], key=lambda kv: -kv[1])


if __name__ == '__main__':
    main()
