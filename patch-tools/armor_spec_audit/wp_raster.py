"""Weapons lane: UV-shell rasteriser at albedo resolution.

Fixes the shared `class_map` / `islands.mat_mask` skip ("triangle spans > W/2 or H/2 -> wrap, skip"), which drops
every long blade/haft triangle on weapon atlases (UVs are inside 0..1, nothing wraps). Here a triangle is unwrapped
by an integer offset (floor of its min UV) and always drawn.

Shells = connected triangles (vertex indices, plus vertices sharing an identical UV so hard-edge splits don't
fragment a UV shell). Shells that overlap in texture space (mirrored blade sides, stacked copies) are merged into
one group. Output per albedo:
    lab   int32 HxW   group id + 1 (0 = unused texel); later (smaller) groups paint over larger ones
    cls   int8  HxW   MTD class index (CLS) of the texel's group (metal wins on overlaps)
    groups list of dict(id, mats, mtds, cls, area_px, bbox, n_shells)
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

CLS = ['metal', 'leather', 'dull', 'cloth', 'wet', 'skin', 'other', 'ghost']


class UF:
    def __init__(s, n): s.p = np.arange(n)
    def f(s, a):
        p = s.p
        while p[a] != a:
            p[a] = p[p[a]]; a = p[a]
        return a
    def u(s, a, b):
        a, b = s.f(a), s.f(b)
        if a != b: s.p[max(a, b)] = min(a, b)


def mesh_shells(fl, mesh):
    """-> list of (tri array Nx3 of vertex ids, uv array)."""
    uv = uvs(fl, mesh, 0)
    if uv is None:
        return [], None
    tris = []
    for fs in fl.mesh_lod0_facesets(mesh):
        tris += [t for t in fl.triangles(fs) if len({*t}) == 3]
    if not tris:
        return [], uv
    T = np.array(tris, np.int64)
    n = len(uv)
    uf = UF(n)
    for a, b, c in T:
        uf.u(a, b); uf.u(a, c)
    # identical UVs -> same shell (hard-edge / normal splits)
    key = np.round(uv * 8192).astype(np.int64)
    k1 = key[:, 0] * 100003 + key[:, 1]
    order = np.argsort(k1, kind='stable')
    ks = k1[order]
    for i in range(1, n):
        if ks[i] == ks[i - 1]:
            uf.u(order[i], order[i - 1])
    root = np.array([uf.f(i) for i in range(n)])
    tr = root[T[:, 0]]
    out = []
    for r in np.unique(tr):
        out.append(T[tr == r])
    return out, uv


def draw_tris(T, uv, W, H):
    """Rasterise triangles -> (x0, y0, mask) cropped to bbox. Per-triangle integer unwrap."""
    P = uv[T]                                   # N,3,2
    off = np.floor(P.min(1, keepdims=True) + 1e-6)
    P = P - off
    P = P * np.array([W, H], np.float32)
    x0, y0 = int(np.floor(P[..., 0].min())), int(np.floor(P[..., 1].min()))
    x1, y1 = int(np.ceil(P[..., 0].max())) + 1, int(np.ceil(P[..., 1].max())) + 1
    im = Image.new('L', (max(1, x1 - x0), max(1, y1 - y0)), 0)
    dr = ImageDraw.Draw(im)
    for t in P:
        dr.polygon([(float(x - x0), float(y - y0)) for x, y in t], fill=1)
    m = np.asarray(im).astype(bool)
    return x0, y0, m


def paste(dst, x0, y0, m, W, H, fn):
    """Apply fn(dst_view, m_view) on the in-texture part of a cropped mask (wraps by modulo)."""
    h, w = m.shape
    ys = (np.arange(y0, y0 + h) % H); xs = (np.arange(x0, x0 + w) % W)
    if y0 >= 0 and x0 >= 0 and y0 + h <= H and x0 + w <= W:
        fn(dst[y0:y0 + h, x0:x0 + w], m)
    else:
        sub = dst[np.ix_(ys, xs)]
        fn(sub, m)
        dst[np.ix_(ys, xs)] = sub


def shell_raster(flvers, dn, W, H):
    """All materials binding albedo `dn` in the given parsed FLVERs. -> lab, cls, groups"""
    shells = []
    for fi, fl in enumerate(flvers):
        mt = mat_textures(fl)
        for mesh in fl.meshes:
            mi = mesh['material']
            if mt[mi].get('g_Diffuse') != dn:
                continue
            mtd = fl.materials[mi]['mtd'].split(S.SEP)[-1]
            c = mtd_class(mtd)
            sh, uv = mesh_shells(fl, mesh)
            for T in sh:
                x0, y0, m = draw_tris(T, uv, W, H)
                shells.append(dict(x0=x0, y0=y0, m=m, area=int(m.sum()), mat=(fi, mi), mtd=mtd, cls=c))
    shells.sort(key=lambda s: -s['area'])
    lab = np.zeros((H, W), np.int32)
    groups = []
    for s in shells:
        if s['area'] == 0:
            continue
        hit = []
        paste(lab, s['x0'], s['y0'], s['m'], W, H, lambda d, m: hit.append(d[m].copy()))
        h = hit[0]; h = h[h > 0]
        gid = None
        if len(h) > 0.3 * s['area']:
            vals, cnt = np.unique(h, return_counts=True)
            gid = int(vals[np.argmax(cnt)]) - 1
        if gid is None:
            gid = len(groups)
            groups.append(dict(id=gid, mats=[], mtds=[], classes=[], area_px=0, n_shells=0))
            def put(d, m, g=gid): d[m] = g + 1
            paste(lab, s['x0'], s['y0'], s['m'], W, H, put)
        else:
            def put(d, m, g=gid): d[m & (d == 0)] = g + 1
            paste(lab, s['x0'], s['y0'], s['m'], W, H, put)
        g = groups[gid]
        if list(s['mat']) not in g['mats']: g['mats'].append(list(s['mat']))
        if s['mtd'] not in g['mtds']: g['mtds'].append(s['mtd'])
        if s['cls'] not in g['classes']: g['classes'].append(s['cls'])
        g['n_shells'] += 1
    cls = np.full((H, W), -1, np.int8)
    for g in groups:
        c = 'metal' if 'metal' in g['classes'] else g['classes'][0]
        g['cls'] = c if c in CLS else 'other'
        z = lab == g['id'] + 1
        g['area_px'] = int(z.sum())
        if g['area_px']:
            ys, xs = np.nonzero(z)
            g['bbox'] = [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]
        cls[z] = CLS.index(g['cls'])
    groups = [g for g in groups if g['area_px'] > 0]
    return lab, cls, groups
