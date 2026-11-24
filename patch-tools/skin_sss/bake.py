"""Skin SSS thickness bake for the human player / NPC parts (2026-11-23, see ../sss-findings.md).

For every skin texel of BD_{M,F}_body_t, FC_{M,F}_face_t and FG_face_gen_t / FG_face_t, cast a small cone of rays
inward (-N) against ONE combined closed mesh (face front FG + back of head FC + body BD + arms AM + legs LG of that
gender, bind pose, metres) and take the mean distance to the first surface (miss = thick). Then:

    R = vanilla R (SSS width mask, all 1 on these maps)
    G = sqrt(min(d, DMAX) / DMAX)          thickness, full 6-bit range for 0 .. 6 cm
    B = 16/31 (0.516)                      the "baked skin" tag the patched shader looks for

The vanilla Subsurf shader reads G as sqrt(thickness in m) (s = 8.25 (1 - Translucency) G^2 / (0.012 R Strength),
Jimenez SSSSTransmittance). skin_patch.py multiplies G by (1 + cb5[0].y) on tagged texels; the DLL sends
sqrt(DMAX) * Thickness - 1, so G_eff = sqrt(d) * Thickness. Without the DLL (b5 unbound) G_eff = G, which is >= 0.26 for
anything thicker than 4 mm: the effect falls back to (almost) off.

  py -3 bake.py              bake + write build/*.dds, build/*.png previews, seam report
"""
import io, math, os, struct, sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
MRP = os.path.join(HERE, '..', 'metal_roughness_patch')
sys.path[:0] = [MRP, os.path.join(MRP, 'heightgen')]
import souls_io as S  # noqa: E402
import flver2  # noqa: E402
from decode import decode_rgba  # noqa: E402

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
DMAX = 0.06            # m; thicker = no transmission at any sane Thickness setting
TAG_B5 = 16            # blue 5-bit code of the skin tag
CONE = [(0.0, 0.0)] + [(math.radians(25), k * math.pi / 2) for k in range(4)] + \
       [(math.radians(45), math.pi / 4 + k * math.pi / 2) for k in range(4)]
EPS = 0.0004           # m; self-hit guard
SKIN_MTD = ('Ps_Body[DSBT]', 'Ps_FaceGen[DST][M]')
BAKE_RES = 512         # thickness is low-frequency; bake at <= 512 and upsample


# ---------------------------------------------------------------- FLVER geometry
def _uv(fl, mesh):
    for vbi in mesh['vbuffers']:
        vb = fl.vbuffers[vbi]
        m = fl._member(vb, flver2.SEM_UV)
        if m is None:
            continue
        base = fl.data_off + vb['boff'] + m['off']
        out = np.empty((vb['vcount'], 2), np.float32)
        for k in range(vb['vcount']):
            o = base + k * vb['vsize']
            if m['type'] in (0x15, 0x16):      # short2 / short4 (first pair), / 1024
                u, v = struct.unpack_from('<2h', fl.b, o)
                out[k] = (u / 1024.0, v / 1024.0)
            elif m['type'] == 0x01:
                out[k] = struct.unpack_from('<2f', fl.b, o)
            else:
                raise ValueError('uv type 0x%x' % m['type'])
        return out
    raise LookupError('no uv')


def load_part(name):
    """-> list of dicts (mtd, tex_t, P, N, UV, tris) for every LOD0 mesh of parts/<name>.partsbnd.dcx."""
    out = []
    raw = S.maybe_dcx(open(os.path.join(GAME, 'parts', name + '.partsbnd.dcx'), 'rb').read())
    for e in S.bnd3_read(raw):
        if not e['name'].lower().endswith('.flver'):
            continue
        fl = flver2.Flver(e['data'])
        for mesh in fl.meshes:
            mat = fl.materials[mesh['material']]
            mtd = mat['mtd'].replace('\\', '/').split('/')[-1].rsplit('.', 1)[0]
            texs = fl.textures[mat['tex_index']:mat['tex_index'] + mat['tex_count']]
            tex_t = next((p.replace('\\', '/').split('/')[-1].rsplit('.', 1)[0] for t, p in texs if t == 'g_Subsurf' and p), None)
            P = np.array(fl.positions(mesh), np.float64)
            N = fl.normals(mesh)
            N = np.array(N, np.float64) if N is not None else None
            tris = []
            for fs in fl.mesh_lod0_facesets(mesh):
                if fs['flags'] & flver2.FS_EDGE:
                    continue
                tris += fl.triangles(fs)
            out.append(dict(part=name, mtd=mtd, tex_t=tex_t, P=P, N=N, UV=_uv(fl, mesh),
                            tris=np.array(tris, np.int64).reshape(-1, 3)))
    return out


# ---------------------------------------------------------------- ray casting
class Caster:
    """Brute-force Moller-Trumbore over a uniform grid of triangle AABBs (enough for ~10k triangles)."""

    def __init__(self, V0, V1, V2, cell=0.04):
        self.V0, self.E1, self.E2 = V0, V1 - V0, V2 - V0
        lo = np.minimum(np.minimum(V0, V1), V2)
        hi = np.maximum(np.maximum(V0, V1), V2)
        self.lo, self.hi, self.cell = lo, hi, cell
        self.org = lo.min(0) - DMAX
        self.cells = {}
        a = np.floor((lo - self.org) / cell).astype(int)
        b = np.floor((hi - self.org) / cell).astype(int)
        for t in range(len(V0)):
            for x in range(a[t, 0], b[t, 0] + 1):
                for y in range(a[t, 1], b[t, 1] + 1):
                    for z in range(a[t, 2], b[t, 2] + 1):
                        self.cells.setdefault((x, y, z), []).append(t)

    def candidates(self, key, reach):
        r = int(math.ceil(reach / self.cell))
        s = set()
        x, y, z = key
        for dx in range(-r, r + 1):
            for dy in range(-r, r + 1):
                for dz in range(-r, r + 1):
                    s.update(self.cells.get((x + dx, y + dy, z + dz), ()))
        return np.fromiter(s, np.int64)

    def nearest(self, O, D, tmax):
        """O, D (n,3) -> distance to the first hit in (EPS, tmax], else tmax. Rays grouped per origin cell."""
        out = np.full(len(O), tmax)
        keys = np.floor((O - self.org) / self.cell).astype(int)
        order = np.lexsort(keys.T)
        ks = keys[order]
        brk = np.flatnonzero(np.any(np.diff(ks, axis=0) != 0, axis=1)) + 1
        for grp in np.split(order, brk):
            cand = self.candidates(tuple(keys[grp[0]]), tmax)
            if not len(cand):
                continue
            o, d = O[grp][:, None, :], D[grp][:, None, :]
            v0, e1, e2 = self.V0[cand][None], self.E1[cand][None], self.E2[cand][None]
            p = np.cross(d, e2)
            det = np.einsum('rtk,rtk->rt', e1, p)
            ok = np.abs(det) > 1e-12
            inv = np.where(ok, 1.0 / np.where(ok, det, 1), 0)
            s = o - v0
            u = np.einsum('rtk,rtk->rt', s, p) * inv
            q = np.cross(s, e1)
            v = np.einsum('rtk,rtk->rt', d, q) * inv
            t = np.einsum('rtk,rtk->rt', e2, q) * inv
            hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > EPS) & (t <= tmax)
            t = np.where(hit, t, tmax)
            out[grp] = t.min(1)
        return out


def cone_dirs(n):
    """(k, m, 3) unit directions around -n for every cone sample."""
    n = -n / np.linalg.norm(n, axis=1, keepdims=True)
    a = np.where(np.abs(n[:, 1:2]) < 0.9, np.array([[0, 1, 0]]), np.array([[1, 0, 0]]))
    t = np.cross(n, a); t /= np.linalg.norm(t, axis=1, keepdims=True)
    b = np.cross(n, t)
    return np.stack([math.cos(th) * n + math.sin(th) * (math.cos(ph) * t + math.sin(ph) * b) for th, ph in CONE])


# ---------------------------------------------------------------- UV raster
def raster(meshes, res):
    """Texel centres covered by the meshes' UV triangles -> (iy, ix, P, N) arrays (last write wins on overlap)."""
    cov = -np.ones((res, res), np.int64)
    Pm = np.zeros((res, res, 3)); Nm = np.zeros((res, res, 3))
    for m in meshes:
        uv, P, N = m['UV'], m['P'], m['N']
        for a, b, c in m['tris']:
            ua, ub, uc = uv[a] * res - 0.5, uv[b] * res - 0.5, uv[c] * res - 0.5
            x0, x1 = int(math.floor(min(ua[0], ub[0], uc[0]))), int(math.ceil(max(ua[0], ub[0], uc[0])))
            y0, y1 = int(math.floor(min(ua[1], ub[1], uc[1]))), int(math.ceil(max(ua[1], ub[1], uc[1])))
            x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, res - 1), min(y1, res - 1)
            if x1 < x0 or y1 < y0:
                continue
            xs, ys = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
            p = np.stack([xs.ravel(), ys.ravel()], 1).astype(np.float64)
            d = (ub[1] - uc[1]) * (ua[0] - uc[0]) + (uc[0] - ub[0]) * (ua[1] - uc[1])
            if abs(d) < 1e-12:
                continue
            l0 = ((ub[1] - uc[1]) * (p[:, 0] - uc[0]) + (uc[0] - ub[0]) * (p[:, 1] - uc[1])) / d
            l1 = ((uc[1] - ua[1]) * (p[:, 0] - uc[0]) + (ua[0] - uc[0]) * (p[:, 1] - uc[1])) / d
            l2 = 1 - l0 - l1
            ins = (l0 >= -1e-6) & (l1 >= -1e-6) & (l2 >= -1e-6)
            if not ins.any():
                continue
            ix, iy = p[ins, 0].astype(int), p[ins, 1].astype(int)
            L = np.stack([l0[ins], l1[ins], l2[ins]], 1)
            Pm[iy, ix] = L @ np.stack([P[a], P[b], P[c]])
            Nm[iy, ix] = L @ np.stack([N[a], N[b], N[c]])
            cov[iy, ix] = 1
    iy, ix = np.nonzero(cov >= 0)
    return iy, ix, Pm[iy, ix], Nm[iy, ix]


def dilate(img, mask, n):
    """Grow covered values into uncovered texels (n passes, 4-neighbour mean) so mips/bilinear don't pull in junk."""
    img, mask = img.copy(), mask.copy()
    for _ in range(n):
        acc = np.zeros_like(img); cnt = np.zeros_like(img)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            acc += np.roll(np.roll(np.where(mask, img, 0), dy, 0), dx, 1)
            cnt += np.roll(np.roll(mask.astype(float), dy, 0), dx, 1)
        grow = (~mask) & (cnt > 0)
        img[grow] = acc[grow] / cnt[grow]
        mask = mask | grow
    return img, mask


def bake_texture(meshes, caster, res):
    iy, ix, P, N = raster(meshes, res)
    N /= np.linalg.norm(N, axis=1, keepdims=True) + 1e-12
    dirs = cone_dirs(N)                                     # (k, n, 3)
    acc = np.zeros(len(P))
    for D in dirs:
        acc += caster.nearest(P + D * EPS * 0.5, D, DMAX)
    d = acc / len(dirs)
    img = np.full((res, res), DMAX); mask = np.zeros((res, res), bool)
    img[iy, ix] = d; mask[iy, ix] = True
    img, _ = dilate(img, mask, 8)
    return img, mask


# ---------------------------------------------------------------- BC1 (R, G, B-tag) encoder
def _q(v, bits):
    return np.clip(np.rint(v * ((1 << bits) - 1)), 0, (1 << bits) - 1).astype(np.int64)


def encode_bc1_rg(r, g):
    """r, g float (h, w) in 0..1 -> BC1 bytes; B fixed at TAG_B5 in every endpoint (so every texel decodes to it)."""
    h, w = r.shape
    def blocks(x):
        return x.reshape(h // 4, 4, w // 4, 4).transpose(0, 2, 1, 3).reshape(-1, 16)
    R, G = blocks(r), blocks(g)
    r0, r1 = _q(R.max(1), 5), _q(R.min(1), 5)
    g0, g1 = _q(G.max(1), 6), _q(G.min(1), 6)
    c0 = (r0 << 11) | (g0 << 5) | TAG_B5
    c1 = (r1 << 11) | (g1 << 5) | TAG_B5
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    e0 = np.stack([(c0 >> 11) / 31.0, ((c0 >> 5) & 63) / 63.0], 1)
    e1 = np.stack([(c1 >> 11) / 31.0, ((c1 >> 5) & 63) / 63.0], 1)
    pal = np.stack([e0, e1, (2 * e0 + e1) / 3, (e0 + 2 * e1) / 3], 1)        # 4-colour mode (c0 > c1)
    same = c0 == c1
    px = np.stack([R, G], 2)                                                     # (n, 16, 2)
    err = ((px[:, :, None, :] - pal[:, None, :, :]) ** 2 * np.array([0.25, 1.0])).sum(3)
    idx = np.where(same[:, None], 0, err.argmin(2))
    bits = (idx << (2 * np.arange(16))).sum(1).astype(np.uint32)
    out = np.zeros((len(c0), 2), np.uint32)
    out[:, 0] = (c0 | (c1 << 16)).astype(np.uint32)
    out[:, 1] = bits
    return out.astype('<u4').tobytes()


def dds_with_mips(template, r, g):
    """Same DDS header (size, mip count) as the vanilla template; data rebuilt with a box-filtered mip chain."""
    h, w = struct.unpack_from('<II', template, 12)
    mips = max(1, struct.unpack_from('<I', template, 28)[0])
    assert template[84:88] == b'DXT1' and r.shape == (h, w)
    data = b''
    for _ in range(mips):
        hh, ww = r.shape
        pad = lambda x: np.pad(x, ((0, max(4, hh) - hh), (0, max(4, ww) - ww)), mode='edge')
        data += encode_bc1_rg(pad(r), pad(g))
        if hh > 1 or ww > 1:
            r = r.reshape(max(hh // 2, 1), hh // max(hh // 2, 1), max(ww // 2, 1), ww // max(ww // 2, 1)).mean((1, 3))
            g = g.reshape(max(hh // 2, 1), hh // max(hh // 2, 1), max(ww // 2, 1), ww // max(ww // 2, 1)).mean((1, 3))
    out = template[:128] + data
    assert len(out) == len(template), (len(out), len(template))
    return out


def upsample(img, size):
    return np.asarray(Image.fromarray(img.astype(np.float32), 'F').resize((size, size), Image.BILINEAR))


# ---------------------------------------------------------------- main
def vanilla_textures():
    tex = {}
    for f in ('Common_Body.tpf',):
        tex.update({t['name']: t for t in S.tpf_read(open(os.path.join(GAME, 'parts', f), 'rb').read())})
    fg = S.maybe_dcx(open(os.path.join(GAME, 'facegen', 'FaceGen.fgbnd'), 'rb').read())
    for e in S.bnd3_read(fg):
        if e['data'][:4] == b'TPF\0':
            tex.update({t['name']: t for t in S.tpf_read(e['data'])})
    return tex


def main():
    out_dir = os.path.join(HERE, 'build')
    os.makedirs(out_dir, exist_ok=True)
    backup = os.path.join(HERE, 'vanilla')
    tex = vanilla_textures()
    results = {}
    for gender in ('M', 'F'):
        parts = ['FG_A_0000', 'FC_%s_0000' % gender, 'BD_%s_0000' % gender, 'AM_%s_0000' % gender, 'LG_%s_0000' % gender]
        meshes = [m for p in parts for m in load_part(p)]
        allP = [m['P'][m['tris']] for m in meshes if len(m['tris'])]
        T = np.concatenate(allP)
        caster = Caster(T[:, 0], T[:, 1], T[:, 2])
        print('%s: %d triangles (all meshes of %s)' % (gender, len(T), ', '.join(parts)))
        skin = [m for m in meshes if m['mtd'] in SKIN_MTD and m['tex_t']]
        by_tex = {}
        for m in skin:
            by_tex.setdefault(m['tex_t'], []).append(m)
        for name, ms in by_tex.items():
            if name in results:
                continue  # FG_face_gen_t is shared by both genders: bake it once, on the male head
            t0 = tex[name]['dds']
            size = struct.unpack_from('<I', t0, 16)[0]
            res = min(size, BAKE_RES)
            d, mask = bake_texture(ms, caster, res)
            van = decode_rgba(t0)
            R = van[..., 0]
            G = np.sqrt(np.clip(upsample(d, size), 0, DMAX) / DMAX)
            dds = dds_with_mips(t0, R.astype(np.float64), G.astype(np.float64))
            results[name] = dict(dds=dds, format=tex[name]['format'], d=d, mask=mask, parts=sorted({m['part'] for m in ms}))
            cov = d[mask]
            print('  %-14s %4d^2 (bake %d^2) from %s: skin texels %d, d mm p5 %.1f / median %.1f, '
                  'share < 15 mm %.1f%%' % (name, size, res, '+'.join(results[name]['parts']), mask.sum(),
                                            1000 * np.percentile(cov, 5), 1000 * np.median(cov), 100 * (cov < 0.015).mean()))
            open(os.path.join(out_dir, name + '.dds'), 'wb').write(dds)
            dec = decode_rgba(dds)
            Image.fromarray((dec[..., :3] * 255).astype(np.uint8)).save(os.path.join(out_dir, name + '.png'))
    # FG_face_t is the same face UV as FG_face_gen_t (both in FaceGen.fgbnd)
    if 'FG_face_gen_t' in results and 'FG_face_t' in tex:
        results['FG_face_t'] = dict(results['FG_face_gen_t'])
        open(os.path.join(out_dir, 'FG_face_t.dds'), 'wb').write(results['FG_face_t']['dds'])
    np.save(os.path.join(out_dir, 'thickness.npy'), {k: v['d'] for k, v in results.items()}, allow_pickle=True)
    return results


if __name__ == '__main__':
    main()
