"""Pilot: per-archive, per-albedo, per-material UV islands with QLOC G, PTDE grey, albedo stats.
-> work/pilot_islands.json + sheets/pilot/<albedo>_islands.png (numbered islands)."""
import sys, json, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))) if False else None
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import ptde_gray, sat_val
from scipy import ndimage as ND
PILOT = [9550, 2570, 9300, 9540, 9440]


def mat_mask(fl, mi, W, H):
    img = Image.new('L', (W, H), 0); dr = ImageDraw.Draw(img)
    for mesh in fl.meshes:
        if mesh['material'] != mi: continue
        uv = uvs(fl, mesh, 0)
        if uv is None: continue
        for fs in fl.mesh_lod0_facesets(mesh):
            for a, b, c in fl.triangles(fs):
                pts = [((uv[i, 0] % 1.0) * W, (uv[i, 1] % 1.0) * H) for i in (a, b, c)]
                xs = [p[0] for p in pts]; ys = [p[1] for p in pts]
                if max(xs) - min(xs) > W / 2 or max(ys) - min(ys) > H / 2: continue
                dr.polygon(pts, fill=1)
    return np.asarray(img).astype(bool)


def pilot_archives():
    out = []
    for f in sorted(os.listdir(PARTS)):
        m = re.match(r'(HD|BD|AM|LG)_[AMF]_(\d{4})(_M)?\.partsbnd\.dcx$', f)
        if m and (RUN == 'fleet' or int(m.group(2)) in PILOT): out.append(f)
    return out


def analyse(arch):
    texs, flvers = load_archive(os.path.join(PARTS, arch))
    res = []
    for fname, d in flvers:
        fl = F.Flver(d); mt = mat_textures(fl)
        for dn in sorted({m.get('g_Diffuse') for m in mt if m.get('g_Diffuse') in texs}):
            sn = next(m['g_Specular'] for m in mt if m.get('g_Diffuse') == dn)
            if sn not in texs: continue
            A = decode(texs[dn]['dds']); h, w = A.shape[:2]
            Sx = np.asarray(Image.fromarray(decode(texs[sn]['dds'])).resize((w, h), Image.BILINEAR)).astype(np.float32) / 255
            P = ptde_gray(sn, (h, w), arch)
            S_, V_ = sat_val(A[..., :3].astype(np.float32) / 255)
            mats = []
            for mi, m in enumerate(mt):
                if m.get('g_Diffuse') != dn: continue
                mm = mat_mask(fl, mi, w, h)
                lab, n = ND.label(mm)
                isl = []
                for k in range(1, n + 1):
                    z = lab == k
                    if z.sum() < 0.0005 * h * w: continue
                    ze = ND.binary_erosion(z, iterations=3)
                    if ze.sum() < 20: ze = z
                    ys, xs = np.nonzero(z)
                    isl.append(dict(id=len(isl), area=float(z.mean()), bbox=[int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())],
                                    cy=float(ys.mean() / h), cx=float(xs.mean() / w),
                                    g=float(np.median(Sx[..., 1][ze])), g_metal=float((Sx[..., 1][ze] >= .5).mean()),
                                    r=float(np.median(Sx[..., 0][ze])), sat=float(np.median(S_[ze])), val=float(np.median(V_[ze])),
                                    ptde=None if P is None else float(np.median(P[ze]))))
                mats.append(dict(mat=mi, name=fl.materials[mi]['name'], mtd=fl.materials[mi]['mtd'].split(S.SEP)[-1],
                                 cls=mtd_class(fl.materials[mi]['mtd']), islands=isl))
            res.append(dict(archive=arch, flver=fname, albedo=dn, spec=sn, normal=mt[0].get('g_Bumpmap'), size=[w, h], mats=mats))
    return res


if __name__ == '__main__':
    out = []
    seen = set()
    from multiprocessing import Pool
    with Pool(12) as p:
        res = p.map(analyse, pilot_archives(), chunksize=2)
    for rr in res:
        for r in rr:
            key = (r['albedo'], tuple((m['mtd'], len(m['islands'])) for m in r['mats']))
            r['dup'] = key in seen; seen.add(key); out.append(r)
    json.dump(out, open(ISL_JSON, 'w'), indent=0)
    for r in out:
        if r['dup']: continue
        print('\n##', r['archive'], r['albedo'], r['size'])
        for m in r['mats']:
            for i in m['islands']:
                print('  m%d %-22s i%-2d area %.3f g %.2f gm %.2f r %.2f sat %.2f val %.2f ptde %s  @(%.2f,%.2f)' % (
                    m['mat'], m['mtd'][:22], i['id'], i['area'], i['g'], i['g_metal'], i['r'], i['sat'], i['val'],
                    None if i['ptde'] is None else round(i['ptde'], 3), i['cx'], i['cy']))
