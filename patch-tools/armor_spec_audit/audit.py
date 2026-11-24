"""READ-ONLY fleet audit of armor spec maps. For every albedo texture bound by an armor FLVER:
sizes (albedo/spec/normal), spec channel sanity, and per UV island: MTD class vs QLOC metal (G),
albedo saturation and the PTDE spec grey (when cached). -> work/audit.json"""
import sys, json, hashlib, collections
from multiprocessing import Pool
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from common import *
from scipy import ndimage as ND
PTDE_CACHE = os.path.join(HERE, '..', 'metal_roughness_patch', 'work', 'ptde')
ISLAND_MIN = 0.002   # fraction of texture area


def sat_val(rgb):
    mx = rgb.max(-1); mn = rgb.min(-1)
    return np.where(mx > 0, (mx - mn) / np.maximum(mx, 1e-6), 0), mx


_PT = {}
def ptde_tex(arch):
    if arch not in _PT:
        if 'arc' not in _PT: _PT['arc'] = S.PtdeArchive(PTDE_DATA)
        raw = _PT['arc'].read('/parts/' + arch[:-len('.dcx')])
        d = {}
        if raw:
            for e in S.bnd3_read(S.dcx_any(raw)):
                if e['data'][:4] == b'TPF\0':
                    for t in S.tpf_read(e['data']): d[t['name']] = t['dds']
        _PT[arch] = d
    return _PT[arch]


def ptde_gray(name, shape, arch=None):
    p = os.path.join(PTDE_CACHE, name + '.dds')
    if os.path.exists(p):
        dds = open(p, 'rb').read()
    else:
        dds = ptde_tex(arch).get(name) if arch else None
        if dds is None:
            return None
    g = Image.fromarray(decode(dds)[..., :3].mean(-1).astype(np.uint8)).resize(shape[::-1], Image.BILINEAR)
    return np.asarray(g, np.float32) / 255


def one(arch):
    out = []
    try:
        texs, flvers = load_archive(os.path.join(PARTS, arch))
    except Exception as e:
        return [dict(archive=arch, error='archive: %r' % e)]
    for fname, d in flvers:
        try:
            fl = F.Flver(d); mt = mat_textures(fl)
        except Exception as e:
            out.append(dict(archive=arch, flver=fname, error='flver: %r' % e)); continue
        for dn in sorted({m.get('g_Diffuse') for m in mt if m.get('g_Diffuse')}):
            ms = [m for m in mt if m.get('g_Diffuse') == dn]
            sn = ms[0].get('g_Specular'); nn = ms[0].get('g_Bumpmap')
            mtds = sorted({fl.materials[i]['mtd'].split(S.SEP)[-1] for i, m in enumerate(mt) if m.get('g_Diffuse') == dn})
            r = dict(archive=arch, flver=fname, albedo=dn, spec=sn, normal=nn, mtds=mtds)
            if dn not in texs or sn not in texs:
                r['missing'] = [x for x in (dn, sn) if x not in texs]; out.append(r); continue
            A = decode(texs[dn]['dds']).astype(np.float32) / 255
            Sx = decode(texs[sn]['dds']).astype(np.float32) / 255
            r['spec_md5'] = hashlib.md5(texs[sn]['dds']).hexdigest()
            r['albedo_size'] = A.shape[1::-1]; r['spec_size'] = Sx.shape[1::-1]
            r['normal_size'] = decode(texs[nn]['dds']).shape[1::-1] if nn in texs else None
            r['spec_fmt'] = texs[sn]['format']
            h, w = Sx.shape[:2]
            Ad = np.asarray(Image.fromarray((A[..., :3] * 255).astype(np.uint8)).resize((w, h), Image.BOX), np.float32) / 255
            cm, ov = class_map(fl, dn, w, h, mt)
            R, G, B, Al = (Sx[..., i] for i in range(4))
            # channel sanity
            r['grey_like'] = float(np.mean((np.abs(R - G) < 0.04) & (np.abs(G - B) < 0.04)))
            r['alpha_min'] = float(Al.min()); r['alpha_lt1'] = float(np.mean(Al < 0.99))
            r['g_soft'] = float(np.mean((G > 0.2) & (G < 0.8)))
            S_, V_ = sat_val(Ad)
            P = ptde_gray(sn, (h, w), arch)
            # per-class texel stats on an eroded class map
            stats = {}
            for cname, cid in CLASS_ID.items():
                if cid == 0: continue
                m = ND.binary_erosion(cm == cid, iterations=2)
                n = int(m.sum())
                if n < 50: continue
                stats[cname] = dict(n=n, g_mean=float(G[m].mean()), g_metal=float((G[m] >= .5).mean()),
                                    r_mean=float(R[m].mean()), b_metal=float(B[m & (G >= .5)].mean()) if (m & (G >= .5)).any() else None,
                                    b_diel=float(B[m & (G < .5)].mean()) if (m & (G < .5)).any() else None)
            r['classes'] = stats
            # islands
            metal_ptde = float(np.median(P[ND.binary_erosion(cm == 1, iterations=2)])) if P is not None and (cm == 1).any() else None
            isl = []
            for cname, cid in CLASS_ID.items():
                if cid == 0: continue
                lab, n = ND.label(ND.binary_erosion(cm == cid, iterations=2))
                if not n: continue
                sizes = ND.sum(np.ones_like(G), lab, range(1, n + 1))
                for k in np.nonzero(sizes >= ISLAND_MIN * h * w)[0]:
                    m = lab == k + 1
                    ys, xs = np.nonzero(m)
                    isl.append(dict(cls=cname, area=float(m.mean()), bbox=[int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())],
                                    g_med=float(np.median(G[m])), g_metal=float((G[m] >= .5).mean()),
                                    sat=float(np.median(S_[m])), val=float(np.median(V_[m])),
                                    ptde=float(np.median(P[m])) if P is not None else None))
            r['metal_ptde_median'] = metal_ptde
            r['islands'] = isl
            r['overlap_px'] = int((ov > 1).sum())
            out.append(r)
    return out


if __name__ == '__main__':
    files = sorted(f for f in os.listdir(PARTS) if f.endswith('.partsbnd.dcx') and f[:3] in ('HD_', 'BD_', 'AM_', 'LG_'))
    res = []
    with Pool(14) as p:
        for i, o in enumerate(p.imap_unordered(one, files, chunksize=4)):
            res += o
            if i % 100 == 0: print(i, len(files), flush=True)
    json.dump(res, open(os.path.join(WORK, 'audit.json'), 'w'), indent=0)
    print('rows', len(res), 'errors', sum('error' in r for r in res), 'missing', sum('missing' in r for r in res))
