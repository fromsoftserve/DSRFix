"""Objects + maps lane: shared helpers (MTD params, classes, guided upsample, BC1 encode + checks, BC5 2x normals
with wrap support, previews). Imports the shared armor tools read-only; never writes outside work/om, staged_om,
sheets/om."""
import sys, os, io, struct, subprocess, json, hashlib, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *                                   # S, F, np, Image, ImageDraw, GAME, PTDE_DATA, decode ...
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch', 'heightgen'))
import obj_spec_swap as O
import bc5
from scipy import ndimage as ND

OMW = os.path.join(WORK, 'om'); os.makedirs(OMW, exist_ok=True)
STAGE = os.path.join(HERE, 'staged_om'); SHEETS = os.path.join(HERE, 'sheets', 'om')
for d in (STAGE, SHEETS): os.makedirs(d, exist_ok=True)
NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
md5 = lambda b: hashlib.md5(b).hexdigest()

# ------------------------------------------------------------------ MTD params
_MTD = None
def mtd_info(mtd_path):
    """-> dict(name, spc=g_SpecularMapColorPower, dif=g_DiffuseMapColorPower, wf=g_MaterialWorkflow or None,
    samples_spec, cls). Uses the chr lane's mtd_params.params() when it exists, else the live mtdbnd."""
    global _MTD
    base = mtd_path.replace('/', S.SEP).split(S.SEP)[-1]
    if _MTD is None:
        _MTD = O.load_mtds()
    v = _MTD.get(base.lower())
    tex = [t[0] for t in v[0][1]['textures']] if v else []
    try:
        import mtd_params                                  # chr lane: real SpcPow/DifPow/workflow
        p = mtd_params.params(base)
    except Exception:
        p = None
    if p and p.get('found'):
        return dict(name=base, spc=float(p['spc_eff'] if p.get('spc_eff') is not None else (p['spc_pow'] or 1.0)),
                    dif=float(p['dif_pow'] or 0.6), wf=p['wf'] if p.get('has_wf') else None,
                    samples_spec=('g_Specular' in tex), cls=om_class(base), spx=p.get('spx'), tagged=p.get('tagged'))
    if not v:
        return dict(name=base, spc=1.0, dif=0.6, wf=None, samples_spec=True, cls=om_class(base), missing=True)
    info = v[0][1]; pr = info['params']
    g = lambda k, d: (pr.get(k, (None, None))[1] or [d])[0]
    return dict(name=base, spc=float(g('g_SpecularMapColorPower', 1.0)), dif=float(g('g_DiffuseMapColorPower', 0.6)),
                wf=pr['g_MaterialWorkflow'][1][0] if 'g_MaterialWorkflow' in pr and pr['g_MaterialWorkflow'][1] else None,
                samples_spec=('g_Specular' in tex), cls=om_class(base), spx=info['spx'])


def om_class(base):
    b = base
    if re.search(r'Metal|Iron|RustyDoor', b): return 'metal'
    if re.search(r'Foliage|Ivy|Grass|weed|Tree', b, re.I): return 'foliage'
    if re.search(r'Glass|Crystal|water|Wet|lava|sludge|yuki', b, re.I): return 'special'
    if '1Wood' in b or 'Wood' in b: return 'wood'
    if 'Stone' in b: return 'stone'
    c = mtd_class(b)                                       # leather / dull / cloth / skin / other
    return c


# ------------------------------------------------------------------ image helpers
def sat_val(rgb):
    mx = rgb.max(-1); mn = rgb.min(-1)
    return np.where(mx > 0, (mx - mn) / np.maximum(mx, 1e-6), 0), mx


def lum01(a):
    x = (a[..., :3].astype(np.float32) / 255) ** 2.2
    return x @ np.array([0.2126, 0.7152, 0.0722], np.float32)


def resize_f(x, w, h, wrap=False, method=Image.BICUBIC):
    """float32 resize; wrap=True pads 4 texels toroidally first (tiling map textures: no border seams)."""
    if not wrap:
        return np.asarray(Image.fromarray(x.astype(np.float32)).resize((w, h), method), np.float32)
    H0, W0 = x.shape; p = 4
    xp = np.pad(x.astype(np.float32), p, mode='wrap')
    sx, sy = w / W0, h / H0
    big = np.asarray(Image.fromarray(xp).resize((int(round((W0 + 2 * p) * sx)), int(round((H0 + 2 * p) * sy))), method), np.float32)
    oy, ox = int(round(p * sy)), int(round(p * sx))
    return big[oy:oy + h, ox:ox + w]


def box_mean(x, r, wrap):
    return ND.uniform_filter(x, 2 * r + 1, mode='wrap' if wrap else 'reflect')


def guided(p, I, r=2, eps=1e-3, wrap=False):
    """He et al. guided filter: edges of p follow the guide I (albedo luminance at full res)."""
    mI, mp = box_mean(I, r, wrap), box_mean(p, r, wrap)
    cov = box_mean(I * p, r, wrap) - mI * mp
    var = box_mean(I * I, r, wrap) - mI * mI
    a = cov / (var + eps); b = mp - a * mI
    return box_mean(a, r, wrap) * I + box_mean(b, r, wrap)


def up_channels(V, w, h, guide, wrap):
    """V: vanilla/live RGBA uint8 at spec size -> R,G,B float at albedo size. Same size: unchanged.
    Bigger: bicubic + guided filter on the albedo luminance (only in the new octave: the result is
    re-anchored to the bicubic at the old resolution so values never drift)."""
    out = []
    for c in range(3):
        x = V[..., c].astype(np.float32) / 255
        if x.shape == (h, w):
            out.append(x); continue
        u = resize_f(x, w, h, wrap)
        g = guided(u, guide, r=2, eps=2e-3, wrap=wrap)
        # keep the low band of the bicubic (old octave), take the high band from the guided result
        lo = ND.gaussian_filter(g, 1.0, mode='wrap' if wrap else 'reflect')
        lo_u = ND.gaussian_filter(u, 1.0, mode='wrap' if wrap else 'reflect')
        out.append(np.clip(lo_u + (g - lo), 0, 1))
    return out


# ------------------------------------------------------------------ BC1 encode + checks
def mip_count(w, h):
    return max(w, h).bit_length()


def bc1_blocks_ok(dds):
    """every block of every mip in 4-colour mode, or 3-colour mode without index 3 (no punch-through alpha).
    -> (ok, n_bad_blocks)."""
    w, h = struct.unpack_from('<I', dds, 16)[0], struct.unpack_from('<I', dds, 12)[0]
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    o, bad = 128, 0
    for _ in range(mips):
        n = max(1, (w + 3) // 4) * max(1, (h + 3) // 4)
        a = np.frombuffer(dds, np.uint8, n * 8, o).reshape(n, 8)
        c0 = a[:, 0].astype(np.uint16) | (a[:, 1].astype(np.uint16) << 8)
        c1 = a[:, 2].astype(np.uint16) | (a[:, 3].astype(np.uint16) << 8)
        idx = np.frombuffer(a[:, 4:8].tobytes(), '<u4')
        three = c0 <= c1
        has3 = np.zeros(n, bool)
        for k in range(16):
            has3 |= ((idx >> (2 * k)) & 3) == 3
        bad += int((three & has3).sum())
        o += n * 8; w, h = max(1, w // 2), max(1, h // 2)
    return bad == 0 and o == len(dds), bad


def encode_bc1(rgba, out_dds):
    """RGBA uint8 -> legacy DXT1 DDS with a full mip chain (nvcompress), alpha must stay 255 everywhere."""
    h, w = rgba.shape[:2]
    png = out_dds[:-4] + '.png'
    Image.fromarray(rgba, 'RGBA').save(png)
    subprocess.run([NVCOMPRESS, '-silent', '-bc1', '-noalpha', '-no-mip-gamma-correct', '-max-mip-count',
                    str(mip_count(w, h)), png, out_dds], check=True, capture_output=True)
    dds = open(out_dds, 'rb').read()
    import tpf_pack
    tpf_pack.check_bc1(os.path.basename(out_dds), dds)    # DXT1 fourcc, full chain, exact payload
    ok, bad = bc1_blocks_ok(dds)
    if not ok:
        raise RuntimeError('%s: %d punch-through blocks (emissive risk)' % (out_dds, bad))
    dec = decode(dds).astype(np.int16)
    assert dec[..., 3].min() == 255
    err = np.abs(dec[..., :3] - rgba[..., :3].astype(np.int16)).mean(axis=(0, 1))
    return dds, [round(float(x), 2) for x in err]


# ------------------------------------------------------------------ 2x normals (build_normal.py, wrap-aware)
STRENGTH, MIN_CORR, CAP = 0.45, 0.15, 0.15


def normal_2x(A, dds0, wrap=False):
    """A: albedo RGBA at full size; dds0: normal at half size (BC5 / ATI2). -> (dds or None, stats)."""
    H, W = A.shape[:2]
    w, h = struct.unpack_from('<I', dds0, 16)[0], struct.unpack_from('<I', dds0, 12)[0]
    if dds0[84:88] == b'DX10':
        if struct.unpack_from('<I', dds0, 128)[0] != 83:
            return None, dict(skip='normal dxgi %d' % struct.unpack_from('<I', dds0, 128)[0])
        HL = 148
    elif dds0[84:88] == b'ATI2':
        HL = 128
    else:
        return None, dict(skip='normal format %r' % dds0[84:88])
    if (w * 2, h * 2) != (W, H):
        return None, dict(skip='size %dx%d vs albedo %dx%d' % (w, h, W, H))
    mode = 'wrap' if wrap else 'reflect'
    x8, y8 = bc5.bc5_decode(dds0[HL:HL + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
    nx = (x8.astype(np.float32) - 127.5) / 127.5; ny = (y8.astype(np.float32) - 127.5) / 127.5
    L = lum01(A)
    Ll = L.reshape(h, 2, w, 2).mean((1, 3))
    band = lambda x, a, b: ND.gaussian_filter(x, a, mode=mode) - ND.gaussian_filter(x, b, mode=mode)
    def grad(x):
        if wrap:
            return (np.roll(x, -1, 1) - np.roll(x, 1, 1)) / 2, (np.roll(x, -1, 0) - np.roll(x, 1, 0)) / 2
        return np.gradient(x, axis=1), np.gradient(x, axis=0)
    lb = band(Ll, 0.6, 1.6); gx, gy = grad(lb)
    fit = {}
    for name, nb, g in (('x', band(nx, 0.6, 1.6), gx), ('y', band(ny, 0.6, 1.6), gy)):
        v = float((g * g).mean())
        if v < 1e-12:
            fit[name] = (0.0, 0.0); continue
        fit[name] = (float((nb * g).mean() / v), float(np.corrcoef(nb.ravel(), g.ravel())[0, 1]))
    st = dict(fit={k: [round(v[0], 3), round(v[1], 3)] for k, v in fit.items()})
    if min(abs(fit['x'][1]), abs(fit['y'][1])) < MIN_CORR or not np.isfinite([fit['x'][1], fit['y'][1]]).all():
        st['skip'] = 'albedo does not predict relief (corr %.2f/%.2f)' % (fit['x'][1], fit['y'][1])
        return None, st
    upx, upy = resize_f(nx, W, H, wrap), resize_f(ny, W, H, wrap)
    top = L - ND.gaussian_filter(L, 1.0, mode=mode)
    tx, ty = grad(top)
    dx = np.clip(STRENGTH * fit['x'][0] * 2 * tx, -CAP, CAP)
    dy = np.clip(STRENGTH * fit['y'][0] * 2 * ty, -CAP, CAP)
    X, Y = upx + dx, upy + dy
    r = np.sqrt(X * X + Y * Y); s = np.where(r > 0.98, 0.98 / np.maximum(r, 1e-6), 1)
    X, Y = X * s, Y * s
    st['detail_rms'] = round(float(np.sqrt((dx ** 2 + dy ** 2).mean())), 4)
    mips0 = max(1, struct.unpack_from('<I', dds0, 28)[0])
    nm = mips0 + 1
    blobs, lx, ly = [], X, Y
    for lv, (mw, mh) in enumerate(bc5.mip_sizes(W, H, nm)):
        if lv:
            if lx.shape[0] >= 2 and lx.shape[1] >= 2:
                lx = lx[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3)); ly = ly[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3))
            else:
                lx, ly = lx[:mh, :mw], ly[:mh, :mw]
        r8 = np.clip(lx * 127.5 + 127.5, 0, 255); g8 = np.clip(ly * 127.5 + 127.5, 0, 255)
        blobs.append(bc5.bc5_encode(r8, g8))
        if lv == 0:
            dr, dg = bc5.bc5_decode(blobs[0], W, H)
            st['bc5_err'] = round(float(np.abs(dr - r8).mean() + np.abs(dg - g8).mean()) / 2, 3)
    hdr = bytearray(dds0[:HL])
    struct.pack_into('<II', hdr, 12, H, W)
    struct.pack_into('<I', hdr, 20, len(blobs[0]))
    struct.pack_into('<I', hdr, 28, nm)
    st['shade'] = (upx, upy, X, Y)
    return bytes(hdr) + b''.join(blobs), st


def shade(a, b):
    z = np.sqrt(np.clip(1 - a * a - b * b, 0, 1))
    l = np.array([-0.5, -0.5, 0.7]); l /= np.linalg.norm(l)
    return (np.clip(a * l[0] + b * l[1] + z * l[2], 0, 1) * 255).astype(np.uint8)


# ------------------------------------------------------------------ previews
def spec_preview(name, A, V, rgba, path, size=384, tiled=False, note=''):
    """albedo | G old | G new | B old | B new | R old | R new ; tiled=True adds a 2x2 tile of R new (seam check)."""
    h, w = A.shape[:2]; s = size / max(w, h)
    sz = (max(1, int(w * s)), max(1, int(h * s)))
    tiles = [Image.fromarray(A[..., :3]).resize(sz)]
    for c in (1, 2, 0):
        tiles += [Image.fromarray(V[..., c]).resize(sz), Image.fromarray(rgba[..., c]).resize(sz)]
    if tiled:
        t = np.tile(rgba[..., 0], (2, 2)); tiles.append(Image.fromarray(t).resize(sz))
    o = Image.new('RGB', (size * len(tiles), sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s  albedo | G old | G new | B old | B new | R old | R new%s  %s' % (name, ' | R tiled 2x2' if tiled else '', note), fill=(255, 255, 0))
    for i, t in enumerate(tiles): o.paste(t.convert('RGB'), (i * size, 14))
    o.save(path)
