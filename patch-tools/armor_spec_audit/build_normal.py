"""Pilot 2x normal maps, only where the normal map is half the albedo size (user rule; equal sizes are skipped).

new = bicubic(existing normal)  +  albedo detail in the NEW octave only.
The albedo->normal relation is LEARNED per texture in the band just below the old Nyquist:
    n_xy(band) ~= k * grad(albedo luminance band)      (least squares per channel; gives sign + gain)
and extrapolated one octave up at STRENGTH. A texture whose learned relation is weak (|corr| < MIN_CORR
on either channel) is skipped: its albedo does not predict its relief, so new detail would be paint.
Encoded BC5 (numpy codec, DXGI 83 UNORM), full mip chain, header copied from the original.

    py -3 build_normal.py [--only NAME ...]
"""
import sys, os, json, struct, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch', 'heightgen'))
from common import *
from scipy import ndimage as ND
import bc5

OUT = os.path.join(WORK, 'normal'); os.makedirs(OUT, exist_ok=True)
PREV = os.path.join(HERE, 'sheets', 'pilot')
STRENGTH = 0.45
MIN_CORR = 0.15


def lum(a):
    x = (a[..., :3].astype(np.float32) / 255) ** 2.2
    return x @ np.array([0.2126, 0.7152, 0.0722], np.float32)


def band(x, s0, s1):
    return ND.gaussian_filter(x, s0) - ND.gaussian_filter(x, s1)


def grad(x):
    return np.gradient(x, axis=1), np.gradient(x, axis=0)


def build(arch, alb, nn):
    texs, _ = load_archive(os.path.join(PARTS, arch))
    A = decode(texs[alb]['dds']); H, W = A.shape[:2]
    ent = texs[nn]; dds0 = ent['dds']
    w, h = struct.unpack_from('<I', dds0, 16)[0], struct.unpack_from('<I', dds0, 12)[0]
    if dds0[84:88] == b'DX10':
        if struct.unpack_from('<I', dds0, 128)[0] != 83:
            return None, dict(skip='not BC5 (dxgi %d)' % struct.unpack_from('<I', dds0, 128)[0])
        HL = 148
    else:
        if dds0[84:88] != b'ATI2':
            return None, dict(skip='not BC5 (%r)' % dds0[84:88])
        HL = 128
    if (w * 2, h * 2) != (W, H):
        return None, dict(skip='size %dx%d vs albedo %dx%d' % (w, h, W, H))
    x8, y8 = bc5.bc5_decode(dds0[HL:HL + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
    nx = (x8.astype(np.float32) - 127.5) / 127.5; ny = (y8.astype(np.float32) - 127.5) / 127.5
    L = lum(A)
    Ll = np.asarray(Image.fromarray(L).resize((w, h), Image.BOX), np.float32)
    # learn in the octave below the old Nyquist
    lb = band(Ll, 0.6, 1.6); gx, gy = grad(lb)
    bx, by = band(nx, 0.6, 1.6), band(ny, 0.6, 1.6)
    sel = np.abs(lb) > 0  # all
    fit = {}
    for name, nb, g in (('x', bx, gx), ('y', by, gy)):
        v = float((g * g).mean())
        k = float((nb * g).mean() / max(v, 1e-12))
        c = float(np.corrcoef(nb.ravel(), g.ravel())[0, 1])
        fit[name] = (k, c)
    st = dict(fit={k: [round(v[0], 3), round(v[1], 3)] for k, v in fit.items()})
    if min(abs(fit['x'][1]), abs(fit['y'][1])) < MIN_CORR:
        st['skip'] = 'albedo does not predict relief (corr %.2f/%.2f)' % (fit['x'][1], fit['y'][1])
        return None, st
    upx = np.asarray(Image.fromarray(nx).resize((W, H), Image.BICUBIC), np.float32)
    upy = np.asarray(Image.fromarray(ny).resize((W, H), Image.BICUBIC), np.float32)
    top = L - ND.gaussian_filter(L, 1.0)          # new octave (above the old Nyquist)
    tx, ty = grad(top)
    # per-new-texel gradients are half the per-old-texel ones for the same slope -> x2
    dx = STRENGTH * fit['x'][0] * 2 * tx
    dy = STRENGTH * fit['y'][0] * 2 * ty
    # cap detail so it never dominates the authored shape
    cap = 0.15
    dx = np.clip(dx, -cap, cap); dy = np.clip(dy, -cap, cap)
    X, Y = upx + dx, upy + dy
    r = np.sqrt(X * X + Y * Y); s = np.where(r > 0.98, 0.98 / np.maximum(r, 1e-6), 1)
    X, Y = X * s, Y * s
    st.update(detail_rms=round(float(np.sqrt((dx ** 2 + dy ** 2).mean())), 4))
    # mips (box on xy) + BC5
    mips0 = max(1, struct.unpack_from('<I', dds0, 28)[0])
    nm = mips0 + 1
    blobs, lx, ly = [], X, Y
    for lv, (mw, mh) in enumerate(bc5.mip_sizes(W, H, nm)):
        if lv:
            lx = lx[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3)) if lx.shape[0] >= 2 and lx.shape[1] >= 2 else lx[:mh, :mw]
            ly = ly[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3)) if ly.shape[0] >= 2 and ly.shape[1] >= 2 else ly[:mh, :mw]
        r8 = np.clip(lx * 127.5 + 127.5, 0, 255); g8 = np.clip(ly * 127.5 + 127.5, 0, 255)
        blobs.append(bc5.bc5_encode(r8, g8))
        if lv == 0:
            dr, dg = bc5.bc5_decode(blobs[0], W, H)
            st['bc5_err'] = round(float(np.abs(dr - r8).mean() + np.abs(dg - g8).mean()) / 2, 3)
    hdr = bytearray(dds0[:HL])
    struct.pack_into('<II', hdr, 12, H, W)
    struct.pack_into('<I', hdr, 20, len(blobs[0]))
    struct.pack_into('<I', hdr, 28, nm)
    dds = bytes(hdr) + b''.join(blobs)
    # preview: lit shading old (upsampled) vs new, 512 crop at the centre of the densest UV area
    def shade(a, b):
        z = np.sqrt(np.clip(1 - a * a - b * b, 0, 1))
        l = np.array([-0.5, -0.5, 0.7]); l /= np.linalg.norm(l)
        return (np.clip(a * l[0] + b * l[1] + z * l[2], 0, 1) * 255).astype(np.uint8)
    cy, cx = H // 2, W // 2
    sl = (slice(max(0, cy - 256), cy + 256), slice(max(0, cx - 256), cx + 256))
    tiles = [A[sl][..., :3], np.repeat(shade(upx, upy)[sl][..., None], 3, 2), np.repeat(shade(X, Y)[sl][..., None], 3, 2)]
    Image.fromarray(np.concatenate(tiles, 1)).save(os.path.join(PREV, 'normal_%s.png' % nn))
    return dds, st


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); a = ap.parse_args()
    rows = {}
    for r in json.load(open(ISL_JSON)):
        texs, flvers = load_archive(os.path.join(PARTS, r['archive']))
        mt = mat_textures(F.Flver(next(d for n, d in flvers if n == r['flver'])))
        nn = next((m.get('g_Bumpmap') for m in mt if m.get('g_Diffuse') == r['albedo'] and m.get('g_Bumpmap') in texs), None)
        if nn: rows.setdefault(nn, r)
    rep = {}
    for nn, r in sorted(rows.items()):
        if a.only and not any(o in nn for o in a.only): continue
        dds, st = build(r['archive'], r['albedo'], nn)
        if dds:
            open(os.path.join(OUT, nn + '.dds'), 'wb').write(dds)
        rep[nn] = st
        print(nn, json.dumps(st))
    json.dump(rep, open(os.path.join(WORK, 'normal_report.json'), 'w'), indent=1)
