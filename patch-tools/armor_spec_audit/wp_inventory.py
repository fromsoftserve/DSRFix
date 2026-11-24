"""Weapons lane, READ-ONLY inventory of parts/WP_* : materials, MTDs, texture sizes/formats, live vs original,
PTDE availability. -> work/wp/inventory.json"""
import sys, os, json, hashlib, struct, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import ptde_tex
ORIG = os.path.join(HERE, '..', 'metal_roughness_patch', 'original', 'parts')
OUTD = os.path.join(WORK, 'wp'); os.makedirs(OUTD, exist_ok=True)


def wp_archives():
    return sorted(f for f in os.listdir(PARTS) if f.startswith('WP_') and f.endswith('.partsbnd.dcx'))


def tinfo(t):
    d = t['dds']; h, w = struct.unpack_from('<II', d, 12)
    fourcc = d[84:88]
    fmt = fourcc.decode('latin1')
    if fourcc == b'DX10': fmt = 'DX10:%d' % struct.unpack_from('<I', d, 128)[0]
    return dict(w=w, h=h, fmt=fmt, tpf=t['format'], md5=hashlib.md5(d).hexdigest())


def one(arch):
    texs, flvers = load_archive(os.path.join(PARTS, arch))
    o = os.path.join(ORIG, arch)
    otex = load_archive(o)[0] if os.path.exists(o) else {}
    try:
        pt = ptde_tex(arch)
    except Exception as e:
        pt = {}
    r = dict(archive=arch, textures={}, flvers=[])
    for n, t in texs.items():
        i = tinfo(t)
        if n in otex: i['orig'] = tinfo(otex[n]); i['modded'] = i['orig']['md5'] != i['md5']
        i['ptde'] = n in pt
        if n in pt: i['ptde_size'] = list(struct.unpack_from('<II', pt[n], 12))[::-1]
        r['textures'][n] = i
    for fname, d in flvers:
        fl = F.Flver(d); mt = mat_textures(fl)
        mats = [dict(i=k, name=fl.materials[k]['name'], mtd=fl.materials[k]['mtd'].split(S.SEP)[-1], tex=mt[k]) for k in range(len(mt))]
        r['flvers'].append(dict(name=fname, mats=mats))
    return r


if __name__ == '__main__':
    from multiprocessing import Pool
    with Pool(12) as p:
        res = p.map(one, wp_archives(), chunksize=4)
    json.dump(res, open(os.path.join(OUTD, 'inventory.json'), 'w'), indent=0)
    print(len(res), 'archives')
