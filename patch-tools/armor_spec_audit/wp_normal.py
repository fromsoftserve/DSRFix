"""Weapons lane: 2x normal maps, only where the normal is exactly half the albedo size (rule 5).

Same method and gate as build_normal.py (bicubic existing normal + albedo detail in the new octave, relation learned
per texture, skipped when |corr| < MIN_CORR on either channel). Differences:
  * source normal = VANILLA payload (metal_roughness_patch/original/parts) when snapshotted: the 37 live weapon
    normals there are BC5 re-encodes of vanilla (same size, corr 0.995), so vanilla is the cleaner base (rule 7)
  * header = the LIVE header (keeps the live ATI2/DX10 form the game already loads), resized
  * previews in sheets/wp/normal/
    py -3 wp_normal.py [--only NAME ...]   -> work/wp/normal/<name>.dds, work/wp/normal_report.json
"""
import sys, os, json, struct, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch', 'heightgen'))
from common import *
from build_normal import lum, band, grad, STRENGTH, MIN_CORR
from build_spec import ORIG
from scipy import ndimage as ND
import bc5

OUT = os.path.join(WORK, 'wp', 'normal'); os.makedirs(OUT, exist_ok=True)
PREV = os.path.join(HERE, 'sheets', 'wp', 'normal'); os.makedirs(PREV, exist_ok=True)


def hl(d):
    return 148 if d[84:88] == b'DX10' else 128


def build(arch, alb, nn):
    texs, _ = load_archive(os.path.join(PARTS, arch))
    A = decode(texs[alb]['dds']); H, W = A.shape[:2]
    live = texs[nn]['dds']
    src, from_orig = live, False
    o = os.path.join(ORIG, arch)
    if os.path.exists(o):
        ot = load_archive(o)[0]
        if nn in ot:
            src, from_orig = ot[nn]['dds'], True
    w, h = struct.unpack_from('<I', src, 16)[0], struct.unpack_from('<I', src, 12)[0]
    st = dict(archive=arch, albedo=alb, from_orig=from_orig, size=[w, h], albedo_size=[W, H])
    if (w * 2, h * 2) != (W, H):
        st['skip'] = 'size %dx%d vs albedo %dx%d' % (w, h, W, H)
        return None, st
    is_bc5 = lambda d: (struct.unpack_from('<I', d, 128)[0] == 83) if d[84:88] == b'DX10' else d[84:88] == b'ATI2'
    assert is_bc5(src), (nn, 'source not BC5')
    # header base: live when it is BC5 (keeps the live form), else the vanilla BC5 header (WP_A_1536_n live is BC7)
    hdr_src = live if is_bc5(live) else src
    st['header'] = 'live' if hdr_src is live else 'vanilla (live not BC5)'
    L0 = hl(src)
    x8, y8 = bc5.bc5_decode(src[L0:L0 + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
    nx = (x8.astype(np.float32) - 127.5) / 127.5; ny = (y8.astype(np.float32) - 127.5) / 127.5
    L = lum(A)
    Ll = np.asarray(Image.fromarray(L).resize((w, h), Image.BOX), np.float32)
    lb = band(Ll, 0.6, 1.6); gx, gy = grad(lb)
    bx, by = band(nx, 0.6, 1.6), band(ny, 0.6, 1.6)
    fit = {}
    for name, nb, g in (('x', bx, gx), ('y', by, gy)):
        v = float((g * g).mean())
        k = float((nb * g).mean() / max(v, 1e-12))
        c = float(np.corrcoef(nb.ravel(), g.ravel())[0, 1]) if nb.std() > 0 and g.std() > 0 else 0.0
        fit[name] = (k, c)
    st['fit'] = {k: [round(v[0], 3), round(v[1], 3)] for k, v in fit.items()}
    if min(abs(fit['x'][1]), abs(fit['y'][1])) < MIN_CORR:
        st['skip'] = 'albedo does not predict relief (corr %.2f/%.2f)' % (fit['x'][1], fit['y'][1])
        return None, st
    upx = np.asarray(Image.fromarray(nx).resize((W, H), Image.BICUBIC), np.float32)
    upy = np.asarray(Image.fromarray(ny).resize((W, H), Image.BICUBIC), np.float32)
    top = L - ND.gaussian_filter(L, 1.0)
    tx, ty = grad(top)
    cap = 0.15
    dx = np.clip(STRENGTH * fit['x'][0] * 2 * tx, -cap, cap)
    dy = np.clip(STRENGTH * fit['y'][0] * 2 * ty, -cap, cap)
    X, Y = upx + dx, upy + dy
    r = np.sqrt(X * X + Y * Y); s = np.where(r > 0.98, 0.98 / np.maximum(r, 1e-6), 1)
    X, Y = X * s, Y * s
    st['detail_rms'] = round(float(np.sqrt((dx ** 2 + dy ** 2).mean())), 4)
    mips_live = max(1, struct.unpack_from('<I', hdr_src, 28)[0])
    nm = mips_live + 1 if mips_live > 1 else 1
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
    hdr = bytearray(hdr_src[:hl(hdr_src)])
    struct.pack_into('<II', hdr, 12, H, W)
    struct.pack_into('<I', hdr, 20, len(blobs[0]))
    struct.pack_into('<I', hdr, 28, nm)
    dds = bytes(hdr) + b''.join(blobs)
    st['mips'] = nm
    def shade(a, b):
        z = np.sqrt(np.clip(1 - a * a - b * b, 0, 1))
        l = np.array([-0.5, -0.5, 0.7]); l /= np.linalg.norm(l)
        return (np.clip(a * l[0] + b * l[1] + z * l[2], 0, 1) * 255).astype(np.uint8)
    cy, cx = H // 2, W // 2
    sl = (slice(max(0, cy - 256), cy + 256), slice(max(0, cx - 256), cx + 256))
    tiles = [A[sl][..., :3], np.repeat(shade(upx, upy)[sl][..., None], 3, 2), np.repeat(shade(X, Y)[sl][..., None], 3, 2)]
    Image.fromarray(np.concatenate(tiles, 1)).save(os.path.join(PREV, '%s.png' % nn))
    return dds, st


def one(args):
    arch, alb, nn = args
    try:
        dds, st = build(arch, alb, nn)
    except Exception:
        import traceback
        return nn, dict(error=traceback.format_exc())
    if dds:
        open(os.path.join(OUT, nn + '.dds'), 'wb').write(dds)
    return nn, st


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); a = ap.parse_args()
    rows = [r for r in json.load(open(os.path.join(WORK, 'wp', 'islands.json'))) if 'groups' in r and not r['dup']]
    jobs = []
    for r in rows:
        nn = r.get('normal')
        if not nn or r.get('normal_size') is None: continue
        if a.only and not any(o in nn for o in a.only): continue
        jobs.append((r['archive'], r['albedo'], nn))
    from multiprocessing import Pool
    rep = {}
    with Pool(10) as p:
        for nn, st in p.imap_unordered(one, jobs):
            rep[nn] = st
    json.dump(rep, open(os.path.join(WORK, 'wp', 'normal_report.json'), 'w'), indent=1)
    built = [k for k, v in rep.items() if 'skip' not in v and 'error' not in v]
    half = [k for k, v in rep.items() if not v.get('skip', '').startswith('size') and 'error' not in v]
    print('normals', len(rep), 'half-res', len(half), 'built', len(built), 'gate-skipped', len(half) - len(built),
          'errors', [k for k, v in rep.items() if 'error' in v])
    for k, v in sorted(rep.items()):
        if 'error' in v: print(k, v['error'][-400:])
