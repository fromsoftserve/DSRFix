"""Offline sun-shadow leak audit for a DSR map block (read only).

For every MSB map piece it loads the live FLVER (LOD0 face sets), places it with the MSB transform and
simulates the sun shadow map in software (orthographic, along the area's ShadowLightDir) three ways:

  G  "game, far cascades": a triangle casts only if its face set has CullBackfaces=0 or it faces the light
     (the game's sun pass culls BACK; the DLL's back-face replay does not run in these cascades)
  N  "near cascades with the DLL replay": as G, plus back faces of non-alpha (no PS bound) face sets
  T  "two-sided": every caster triangle, both sides (what a CullBackfaces=0 fix gives in all cascades)

Receivers are sample points on light-facing triangles of receiving pieces. A sample lit in G but shadowed in T
is a back-face leak; the T-map occluder above it is the culprit face set (flipping its cull byte fixes it).
Samples lit even in T are open to the sun (true openings / holes / missing casters); for those, an up-map
(straight down light) tells roofed from open sky.

Also: per collision display-group mask, receivers whose T occluder belongs to a piece hidden by draw groups;
welded-edge topology per piece (boundary edges, cracks between pieces).

    py -3 shadow_leak_audit.py --map m10_00_00_00 --light -0.2198,-0.9397,0.262 [--texel 0.1] [--json out.json]
"""
import argparse, collections, json, math, os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import souls_io, flver2, msb1  # noqa: E402

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))


# ------------------------------------------------------------------ scene
def euler_matrix(rot_deg):
    """FromSoftware MSB rotation (degrees), applied X then Z then Y (row vectors)."""
    rx, ry, rz = (math.radians(a) for a in rot_deg)
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    X = np.array([[1, 0, 0], [0, cx, sx], [0, -sx, cx]])
    Y = np.array([[cy, 0, -sy], [0, 1, 0], [sy, 0, cy]])
    Z = np.array([[cz, sz, 0], [-sz, cz, 0], [0, 0, 1]])
    return X @ Z @ Y


def load_scene(map_id, msb_path=None, flver_dir=None):
    flver_dir = flver_dir or os.path.join(GAME, 'map', map_id)
    msb = msb1.Msb1(open(msb_path or os.path.join(GAME, 'map', 'MapStudio', map_id + '.msb'), 'rb').read())
    files = {f.lower(): f for f in os.listdir(flver_dir)}
    cache = {}
    pieces, tris, tri_info = [], [], []
    fs_table = []   # (file, faceset index, mesh, mtd, cull, alpha, ntris)
    fs_key = {}
    win_agree = win_total = 0
    for p in msb.parts:
        if p['type'] != 'MapPiece':
            continue
        fn = files.get((p['model'] + 'A10.flver.dcx').lower())
        if fn is None:
            print('  no flver for', p['name'], p['model'])
            continue
        if fn not in cache:
            cache[fn] = flver2.Flver(souls_io.dcx_read(open(os.path.join(flver_dir, fn), 'rb').read())[1])
        fl = cache[fn]
        M = np.diag(p['scale']) @ euler_matrix(p['rot'])
        T = np.array(p['pos'])
        pi = len(pieces)
        pieces.append(dict(name=p['name'], file=fn, draw=p['draw'], cast=p['cast_shadow'],
                           recv=p['recv_shadow'], mirrored=np.linalg.det(M) < 0))
        for me in fl.meshes:
            mtd = fl.materials[me['material']]['mtd'].replace(chr(92), '/').split('/')[-1]
            pos = np.array(fl.positions(me), dtype=np.float64)
            nrm = fl.normals(me)
            pos_w = pos @ M + T
            for fs in fl.mesh_lod0_facesets(me):
                t = np.array(fl.triangles(fs), dtype=np.int64).reshape(-1, 3)
                if not len(t):
                    continue
                key = (fn, fs['i'])
                if key not in fs_key:
                    fs_key[key] = len(fs_table)
                    fs_table.append(dict(file=fn, faceset=fs['i'], mesh=me['i'], mtd=mtd, cull=fs['cull'],
                                         alpha='_Alp' in mtd, ntris=len(t)))
                fid = fs_key[key]
                if nrm is not None:   # winding calibration in model space
                    a, b, c = pos[t[:, 0]], pos[t[:, 1]], pos[t[:, 2]]
                    g = np.cross(b - a, c - a)
                    vn = np.array(nrm)[t].sum(axis=1)
                    d = (g * vn).sum(axis=1)
                    win_agree += int((d > 0).sum()); win_total += int((d != 0).sum())
                tris.append(pos_w[t])
                tri_info.append(np.stack([np.full(len(t), pi), np.full(len(t), fid)], axis=1))
    V = np.concatenate(tris)            # (n,3,3)
    info = np.concatenate(tri_info)     # (n,2) piece, faceset
    return msb, pieces, fs_table, V, info, (win_agree, win_total)


# ------------------------------------------------------------------ raster
def basis(L):
    w = np.asarray(L, float); w /= np.linalg.norm(w)
    a = np.array([0, 0, 1.0]) if abs(w[2]) < 0.9 else np.array([1.0, 0, 0])
    u = np.cross(a, w); u /= np.linalg.norm(u)
    v = np.cross(w, u)
    return u, v, w


def rasterize(V, L, texel, origin=None, size=None):
    """Point-sample every triangle (both sides) into a light-space grid.
    -> dict(pix, depth, tri) fragments sorted by (pix, depth), grid geometry."""
    u, v, w = basis(L)
    P = np.stack([V @ u, V @ v, V @ w], axis=-1)    # (n,3,3) light space
    if origin is None:
        lo = P[..., :2].reshape(-1, 2).min(0) - 2 * texel
        hi = P[..., :2].reshape(-1, 2).max(0) + 2 * texel
        origin = lo
        size = np.ceil((hi - lo) / texel).astype(int) + 1
    X = (P[..., 0] - origin[0]) / texel - 0.5
    Y = (P[..., 1] - origin[1]) / texel - 0.5
    Z = P[..., 2]
    x0 = np.ceil(X.min(1)).astype(np.int64); x1 = np.floor(X.max(1)).astype(np.int64)
    y0 = np.ceil(Y.min(1)).astype(np.int64); y1 = np.floor(Y.max(1)).astype(np.int64)
    bw = np.maximum(x1 - x0 + 1, 0); bh = np.maximum(y1 - y0 + 1, 0)
    area2 = (X[:, 1] - X[:, 0]) * (Y[:, 2] - Y[:, 0]) - (X[:, 2] - X[:, 0]) * (Y[:, 1] - Y[:, 0])
    ok = (bw > 0) & (bh > 0) & (np.abs(area2) > 1e-12)
    out_p, out_z, out_t = [], [], []
    # bucket by padded bbox size
    bwp = 1 << np.ceil(np.log2(np.maximum(bw, 1))).astype(int)
    bhp = 1 << np.ceil(np.log2(np.maximum(bh, 1))).astype(int)
    for (pw, ph) in set(zip(bwp[ok].tolist(), bhp[ok].tolist())):
        sel = np.flatnonzero(ok & (bwp == pw) & (bhp == ph))
        gx, gy = np.meshgrid(np.arange(pw), np.arange(ph))
        gx = gx.ravel(); gy = gy.ravel()
        chunk = max(1, 4_000_000 // (pw * ph))
        for s in range(0, len(sel), chunk):
            ti = sel[s:s + chunk]
            px = x0[ti, None] + gx[None, :]
            py = y0[ti, None] + gy[None, :]
            xa, xb, xc = X[ti, 0, None], X[ti, 1, None], X[ti, 2, None]
            ya, yb, yc = Y[ti, 0, None], Y[ti, 1, None], Y[ti, 2, None]
            A = area2[ti, None]
            w0 = ((xb - px) * (yc - py) - (xc - px) * (yb - py)) / A
            w1 = ((xc - px) * (ya - py) - (xa - px) * (yc - py)) / A
            w2 = 1 - w0 - w1
            inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0) & (px <= x1[ti, None]) & (py <= y1[ti, None])
            z = w0 * Z[ti, 0, None] + w1 * Z[ti, 1, None] + w2 * Z[ti, 2, None]
            r, c = np.nonzero(inside)
            out_p.append(py[r, c] * size[0] + px[r, c])
            out_z.append(z[r, c].astype(np.float32))
            out_t.append(ti[r])
    pix = np.concatenate(out_p); z = np.concatenate(out_z); tri = np.concatenate(out_t)
    order = np.lexsort((z, pix))
    return dict(pix=pix[order], z=z[order], tri=tri[order], origin=origin, size=size, texel=texel,
                u=u, v=v, w=w)


def depth_map(R, tri_mask):
    """Nearest-to-light fragment per pixel among triangles where tri_mask is True.
    -> (depth grid with +inf where empty, owner tri grid with -1)."""
    sel = np.flatnonzero(tri_mask[R['tri']])
    pix = R['pix'][sel]
    first = np.ones(len(pix), bool)
    first[1:] = pix[1:] != pix[:-1]
    win = sel[first]
    n = int(R['size'][0] * R['size'][1])
    D = np.full(n, np.inf, np.float32); O = np.full(n, -1, np.int64)
    D[R['pix'][win]] = R['z'][win]; O[R['pix'][win]] = R['tri'][win]
    return D, O


def receiver_samples(V, keep, spacing):
    """Area-weighted sample points on triangles `keep` (index array). -> pts, tri, weight."""
    a, b, c = V[keep, 0], V[keep, 1], V[keep, 2]
    area = 0.5 * np.linalg.norm(np.cross(b - a, c - a), axis=1)
    ns = np.clip(np.ceil(area / spacing ** 2), 1, 400).astype(int)
    rng = np.random.default_rng(1)
    rep = np.repeat(np.arange(len(keep)), ns)
    r1 = np.sqrt(rng.random(len(rep))); r2 = rng.random(len(rep))
    pts = (1 - r1)[:, None] * a[rep] + (r1 * (1 - r2))[:, None] * b[rep] + (r1 * r2)[:, None] * c[rep]
    return pts, keep[rep], (area / ns)[rep]


def lookup(R, D, pts):
    x = np.floor(((pts @ R['u']) - R['origin'][0]) / R['texel']).astype(np.int64)
    y = np.floor(((pts @ R['v']) - R['origin'][1]) / R['texel']).astype(np.int64)
    x = np.clip(x, 0, R['size'][0] - 1); y = np.clip(y, 0, R['size'][1] - 1)
    p = y * R['size'][0] + x
    return p, pts @ R['w']


# ------------------------------------------------------------------ topology
def topology(V, info, pieces, weld=0.01):
    q = np.round(V.reshape(-1, 3) / weld).astype(np.int64)
    _, vid = np.unique(q, axis=0, return_inverse=True)
    vid = vid.reshape(-1, 3)
    E = np.concatenate([vid[:, [0, 1]], vid[:, [1, 2]], vid[:, [2, 0]]])
    et = np.concatenate([np.arange(len(vid))] * 3)
    Es = np.sort(E, axis=1)
    key = Es[:, 0] * (int(vid.max()) + 1) + Es[:, 1]
    uk, inv, cnt = np.unique(key, return_inverse=True, return_counts=True)
    per_edge = cnt[inv]
    # same-piece-only welding: boundary within the piece itself
    piece_of = info[et, 0]
    out = collections.defaultdict(lambda: dict(boundary_m=0.0, nonmanifold=0, cracks=0))
    P = V.reshape(-1, 3)
    lv = q  # quantised positions for length
    ev = np.concatenate([np.stack([np.arange(len(vid)) * 3 + i, np.arange(len(vid)) * 3 + (i + 1) % 3], 1)
                         for i in range(3)])
    elen = np.linalg.norm(P[ev[:, 0]] - P[ev[:, 1]], axis=1)
    bnd = per_edge == 1
    for pi, L in zip(piece_of[bnd], elen[bnd]):
        out[pi]['boundary_m'] += float(L)
    for pi in piece_of[per_edge > 2]:
        out[pi]['nonmanifold'] += 1
    # cracks: boundary edges whose midpoint lies within 3 cm (but > weld) of another piece's boundary edge
    mid = 0.5 * (P[ev[bnd, 0]] + P[ev[bnd, 1]]); bp = piece_of[bnd]
    cell = np.floor(mid / 0.05).astype(np.int64)
    d = collections.defaultdict(list)
    for i, c in enumerate(map(tuple, cell)):
        d[c].append(i)
    crack_pairs = collections.Counter()
    for i, c in enumerate(map(tuple, cell)):
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    for j in d.get((c[0] + dx, c[1] + dy, c[2] + dz), ()):
                        if j > i and bp[j] != bp[i]:
                            dd = np.linalg.norm(mid[i] - mid[j])
                            if weld < dd < 0.05:
                                crack_pairs[(min(bp[i], bp[j]), max(bp[i], bp[j]))] += 1
    for (a, b), n in crack_pairs.items():
        out[a]['cracks'] += n; out[b]['cracks'] += n
    return out, crack_pairs, int(bnd.sum())


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--map', default='m10_00_00_00')
    ap.add_argument('--light', default='-0.2198,-0.9397,0.262', help='ShadowLightDir (direction light travels)')
    ap.add_argument('--texel', type=float, default=0.1)
    ap.add_argument('--spacing', type=float, default=0.25, help='receiver sample spacing (m)')
    ap.add_argument('--bias', type=float, default=0.05)
    ap.add_argument('--msb'); ap.add_argument('--flver-dir')
    ap.add_argument('--json')
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--force-caster', action='append', default=[],
                    help='MSB part name to treat as cast_shadow=1 with CullBackfaces=0 (what-if)')
    ap.add_argument('--no-receive', action='append', default=[], help='part names excluded as receivers')
    ap.add_argument('--draw-union', action='append', default=[],
                    help='part name whose draw groups get OR-ed with every collision display mask (what-if)')
    a = ap.parse_args()
    L = np.array([float(x) for x in a.light.split(',')]); L /= np.linalg.norm(L)

    msb, pieces, fst, V, info, (wa, wt) = load_scene(a.map, a.msb, a.flver_dir)
    print('pieces %d, LOD0 face sets %d, triangles %d' % (len(pieces), len(fst), len(V)))
    print('winding calibration: geometric normal (b-a)x(c-a) agrees with vertex normals on %.1f%% of %d tris'
          % (100.0 * wa / max(wt, 1), wt))
    sgn = 1.0 if wa >= wt - wa else -1.0
    g = np.cross(V[:, 1] - V[:, 0], V[:, 2] - V[:, 0]) * sgn
    mirrored = np.array([pieces[p]['mirrored'] for p in info[:, 0]])
    g[mirrored] *= -1
    gl = np.linalg.norm(g, axis=1); ok = gl > 1e-12
    N = np.zeros_like(g); N[ok] = g[ok] / gl[ok, None]
    facing = (N @ -L) > 0             # front side faces the light -> drawn under CULL_BACK

    cull = np.array([fst[f]['cull'] for f in info[:, 1]]).astype(bool)
    alpha = np.array([fst[f]['alpha'] for f in info[:, 1]])
    cast = np.array([pieces[p]['cast'] for p in info[:, 0]]).astype(bool)
    recv = np.array([pieces[p]['recv'] for p in info[:, 0]]).astype(bool)
    for nme in a.force_caster:
        sel = np.array([pieces[p]['name'] == nme for p in info[:, 0]])
        print('what-if: %s cast=1 two-sided (%d tris)' % (nme, sel.sum()))
        cast |= sel; cull &= ~sel
    for nme in a.no_receive:
        recv &= ~np.array([pieces[p]['name'] == nme for p in info[:, 0]])

    R = rasterize(V, L, a.texel)
    print('light grid %dx%d at %.2f m, %d fragments' % (R['size'][0], R['size'][1], a.texel, len(R['pix'])))
    mG = cast & (~cull | facing)
    mN = mG | (cast & ~alpha)
    mT = cast
    DG, OG = depth_map(R, mG); DN, ON = depth_map(R, mN); DT, OT = depth_map(R, mT)

    keep = np.flatnonzero(recv & facing & ((N @ -L) > 0.05))
    pts, rt, wgt = receiver_samples(V, keep, a.spacing)
    cosr = np.clip(N[rt] @ -L, 0.05, 1)
    bias = a.bias + a.texel * np.sqrt(1 - cosr ** 2) / cosr
    pix, z = lookup(R, None, pts)
    sh = lambda D: D[pix] < z - bias  # noqa: E731
    sG, sN, sT = sh(DG), sh(DN), sh(DT)
    # straight-down map for "roofed"
    Ru = rasterize(V[cast], np.array([0, -1.0, 0]), 0.25)
    DU, _ = depth_map(Ru, np.ones(int(cast.sum()), bool))
    pu, zu = lookup(Ru, None, pts)
    roofed = DU[pu] < zu - 0.3

    tot = wgt.sum()
    cat = dict(shadowed_in_game=float(wgt[sG].sum()), backface_leak_far=float(wgt[~sG & sT].sum()),
               alpha_leak_near=float(wgt[~sN & sT].sum()), open_roofed=float(wgt[~sT & roofed].sum()),
               open_sky=float(wgt[~sT & ~roofed].sum()))
    print('\nreceiver area facing the sun: %.0f m2' % tot)
    for k, v in cat.items():
        print('  %-20s %8.0f m2  %5.1f%%' % (k, v, 100 * v / tot))

    # culprit face sets for far-cascade back-face leaks: occluder in T
    leak = ~sG & sT
    occ_tri = OT[pix[leak]]
    by_fs = collections.Counter(); by_piece = collections.Counter(); by_fs_recv = collections.defaultdict(collections.Counter)
    for t, w_, r in zip(occ_tri, wgt[leak], rt[leak]):
        f = info[t, 1]; by_fs[f] += w_; by_piece[info[t, 0]] += w_
        by_fs_recv[f][pieces[info[r, 0]]['name']] += w_
    leakN = ~sN & sT
    by_fs_alpha = collections.Counter()
    for t, w_ in zip(OT[pix[leakN]], wgt[leakN]):
        by_fs_alpha[info[t, 1]] += w_
    # receivers affected
    recv_leak = collections.Counter(); recv_open = collections.Counter()
    for r, w_ in zip(rt[leak], wgt[leak]):
        recv_leak[pieces[info[r, 0]]['name']] += w_
    for r, w_ in zip(rt[~sT & roofed], wgt[~sT & roofed]):
        recv_open[pieces[info[r, 0]]['name']] += w_

    print('\nTOP CULPRIT FACE SETS (back faces to the sun, CullBackfaces=1; leaked receiver m2 in far cascades)')
    print('  %-24s %4s %4s %-34s %5s %6s %8s  receivers' % ('file', 'fs', 'mesh', 'mtd', 'alpha', 'tris', 'm2'))
    rows = []
    for f, w_ in by_fs.most_common(a.top):
        e = fst[f]
        rc = ', '.join('%s %.0f' % kv for kv in by_fs_recv[f].most_common(3))
        print('  %-24s %4d %4d %-34s %5s %6d %8.1f  %s' % (e['file'], e['faceset'], e['mesh'], e['mtd'][:34],
                                                         'alp' if e['alpha'] else '', e['ntris'], w_, rc))
    print('\nPIECES BY LEAK THEY CAUSE (m2)')
    for p, w_ in by_piece.most_common(a.top):
        print('  %-14s %8.1f' % (pieces[p]['name'], w_))
    print('\nRECEIVER PIECES: leaked m2 (far back-face) / open-but-roofed m2')
    names = set(recv_leak) | set(recv_open)
    for n in sorted(names, key=lambda n: -(recv_leak[n] + recv_open[n]))[:a.top]:
        print('  %-14s %8.1f %8.1f' % (n, recv_leak[n], recv_open[n]))
    sky = collections.Counter()
    for r, w_ in zip(rt[~sT & ~roofed], wgt[~sT & ~roofed]):
        sky[pieces[info[r, 0]]['name']] += w_
    print('\nOPEN-SKY RECEIVERS (nothing casting above at all), m2:')
    print('  ' + ', '.join('%s %.0f' % kv for kv in sky.most_common(25)))
    print('\nALPHA FACE SETS leaking in near cascades too (DLL skips PS-bound casters)')
    for f, w_ in by_fs_alpha.most_common(15):
        e = fst[f]
        print('  %-24s fs %3d %-34s cull %d %7.1f m2' % (e['file'], e['faceset'], e['mtd'][:34], e['cull'], w_))

    # open-but-roofed clusters (where light enters with every caster two-sided)
    op = ~sT & roofed
    cl = collections.Counter()
    for p_, w_ in zip(np.floor(pts[op] / 4).astype(int), wgt[op]):
        cl[tuple(p_ * 4)] += w_
    print('\nOPEN-BUT-ROOFED CLUSTERS (4 m cells, m2): sun reaches these even two-sided')
    for c, w_ in cl.most_common(20):
        print('  cell %-20s %6.1f' % (str(c), w_))

    # draw groups: per collision display mask
    cols = [p for p in msb.parts if p['type'] == 'Collision' and any(p['disp'])]
    masks = collections.Counter(p['disp'] for p in cols)
    piece_draw = [pc['draw'] for pc in pieces]
    U = tuple(int(np.bitwise_or.reduce([c['disp'][k] for c in cols])) for k in range(4))
    piece_draw = [tuple(x | y for x, y in zip(d, U)) if pc['name'] in a.draw_union else d
                  for d, pc in zip(piece_draw, pieces)]
    def visible(dm, M):  # noqa: E306
        return (not any(dm)) or any(x & y for x, y in zip(dm, M))
    dg_hidden = collections.Counter(); dg_area = 0.0
    for M, n in masks.items():
        vis = np.array([visible(d, M) for d in piece_draw])
        tv = vis[info[:, 0]]
        DM, _ = depth_map(R, mT & tv)
        rv = tv[rt]
        hid = rv & sT & ~(DM[pix] < z - bias)
        dg_area += float(wgt[hid].sum())
        for t, w_ in zip(OT[pix[hid]], wgt[hid]):
            dg_hidden[pieces[info[t, 0]]['name']] += w_ / len(masks)
    print('\nDRAW-GROUP HIDDEN CASTERS (two-sided shadow lost because the occluding piece is not in the')
    print('standing collision\'s display groups), mean m2 per mask over %d masks:' % len(masks))
    for nme, w_ in dg_hidden.most_common(15):
        print('  %-14s %8.1f' % (nme, w_))

    topo, cracks, nb = topology(V, info, pieces)
    print('\nTOPOLOGY (welded 1 cm, whole map): %d boundary edges' % nb)
    print('  %-14s %10s %6s %7s' % ('piece', 'boundary m', 'nonmf', 'cracks'))
    for pi, t in sorted(topo.items(), key=lambda kv: -kv[1]['boundary_m'])[:a.top]:
        print('  %-14s %10.1f %6d %7d' % (pieces[pi]['name'], t['boundary_m'], t['nonmanifold'], t['cracks']))
    print('  crack pairs (boundary edges 1-5 cm apart across pieces):',
          ', '.join('%s/%s %d' % (pieces[x]['name'], pieces[y]['name'], n) for (x, y), n in cracks.most_common(10)))

    if a.json:
        res = dict(light=L.tolist(), categories=cat, total=float(tot),
                   culprits=[dict(fst[f], m2=float(w_)) for f, w_ in by_fs.most_common()],
                   alpha=[dict(fst[f], m2=float(w_)) for f, w_ in by_fs_alpha.most_common()],
                   receivers_leak=dict(recv_leak), receivers_open=dict(recv_open),
                   drawgroup_hidden=dict(dg_hidden), open_cells=[[list(c), w_] for c, w_ in cl.most_common(50)],
                   facesets=fst)
        json.dump(res, open(a.json, 'w'), indent=1, default=float)


if __name__ == '__main__':
    main()
