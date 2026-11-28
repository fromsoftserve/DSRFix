"""Offline read-back checks of player_cloth/build_parts (the partsbnd id-300 route) against the live parts.
Run: <venv>/python -I verify_parts.py"""
import sys, os, struct, numpy as np
sys.argv.append('--parts')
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


def ents(p):
    return {e['id']: e for e in bnd3_read(maybe_dcx(open(p, 'rb').read()))}


def flver_world(f):
    nd, nm, nb = struct.unpack_from('<3i', f.b, 0x14); bo = 0x80 + nd * 0x40 + nm * 0x20
    rows = []
    for i in range(nb):
        o = bo + i * 0x80
        t = np.array(struct.unpack_from('<3f', f.b, o)); r = struct.unpack_from('<3f', f.b, o + 16)
        par = struct.unpack_from('<h', f.b, o + 28)[0]
        M = np.eye(4); M[:3, :3] = B.Rax('y', r[1]) @ B.Rax('z', r[2]) @ B.Rax('x', r[0]); M[:3, 3] = t
        rows.append((_u16(f.b, struct.unpack_from('<i', f.b, o + 12)[0]), par, M))
    out = {}
    for n, par, M in rows:
        G = M; p = par
        while p >= 0:
            G = rows[p][2] @ G; p = rows[p][1]
        out[n] = G
    return out


for pn in ('BD_A_2870', 'BD_A_2870_M'):
    a = ents(B.src('parts', pn + '.partsbnd.dcx'))
    b = ents(os.path.join(HERE, 'build_parts', pn + '.partsbnd.dcx'))
    check(sorted(b) == sorted(a) + [300] if 300 not in a else False, f'{pn}: ids {sorted(a)} -> {sorted(b)}')
    check(a[100]['data'] == b[100]['data'], f'{pn}: tpf untouched')
    check(b[300]['name'].endswith(pn + '.hkx'), f'{pn}: id 300 name {b[300]["name"]}')
    sysm = HKX.from_bytes(b[300]['data']).root.namedVariants[0].variant.systems[0]
    check(len(sysm.rigidBodies) == 15 and len(sysm.constraints) == 22, f'{pn}: hkx reloads, 15 bodies / 22 constraints')
    kf = [x.name for x in sysm.rigidBodies if x.motion.motionState is not None and list(x.motion.inertiaAndMassInv)[3] == 0]
    check(kf == ['Spine1'], f'{pn}: only keyframed (zero inverse mass) body is {kf}')
    f = Flver(b[200]['data'])
    fw_ = flver_world(f)
    missing = [x.name for x in sysm.rigidBodies if x.name not in fw_]
    check(not missing, f'{pn}: every body names a bone in the part FLVER {missing or ""}')
    worst = 0.0
    for x in sysm.rigidBodies:
        t = x.motion.motionState.transform
        worst = max(worst, float(np.linalg.norm(np.array(t[12:15]) - fw_[x.name][:3, 3])))
    check(worst < 0.02, f'{pn}: body origins sit on their part-FLVER bones (max {worst * 1000:.1f} mm)')
    orig_names = list(flver_world(Flver(a[200]['data'])))
    check(list(fw_)[:len(orig_names)] == orig_names, f'{pn}: original {len(orig_names)} bones unchanged in order, now {len(fw_)}')
    for m in (1, 3):
        check(f.meshes[m]['bone_count'] <= 38, f'{pn} mesh {m} palette {f.meshes[m]["bone_count"]}')
print('ALL OK' if ok else 'FAILURES')
