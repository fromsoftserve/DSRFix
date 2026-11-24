"""Baked material AO in map spec-map alpha (material-ao-findings.md).

DSR's packed workflow-0 spec maps use alpha as AO, and the map shaders already multiply albedo, F0 and the IBL by it.
Map spec maps are DXT1 (alpha = 1), so the slot is unused. This bakes a heightfield AO and writes it there:
DXT1 -> BC3, colour blocks copied bit-exact (3-colour blocks remapped), BC4-style alpha block = AO.

Stages (cache in work/mao/):
  py -3 material_ao.py plan   [--area m10_01_00_00]   pair spec maps with their normal / height / diffuse maps
  py -3 material_ao.py calib                          normal -> height sign convention, from M[DBH] height maps
  py -3 material_ao.py bake   [--strength S --floor F --radius R --relief K]
  py -3 material_ao.py sheet                          contact sheet PNG (diffuse | AO | diffuse x AO)
  py -3 material_ao.py pack                           encode BC3 + rebuild the touched map/mXX archives into build/map/
  py -3 material_ao.py install | restore              backup = original/map/<area>/ (hash-checked manifest)
"""
import argparse, glob, hashlib, io, json, os, re, shutil, struct, sys, collections
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as so

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
MAP = os.path.join(GAME, 'map')
WORK = os.path.join(HERE, 'work', 'mao')
BUILD = os.path.join(HERE, 'build', 'map')
ORIG = os.path.join(HERE, 'original', 'map')
MANIFEST = os.path.join(ORIG, 'mao_manifest.json')

EXCLUDE = re.compile(r'(_Alp|Foliage|Ivy|Tree|Glass|Water|water|River|Sky|mist|cloud|shaft|fog|Wet|_Edge|_edge|_Spec|'
                     r'\[Dn\]|\[We\]|\[W\]|^S\[|^P_)')
INCLUDE = re.compile(r'^(M\[|M_4Stone|M_1Wood|M_7Metal|A12_Ground|A12_Wall|A10_Stone|A_17_M_4Stone)')


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def jload(name):
    return json.load(open(os.path.join(WORK, name)))


def jsave(name, obj):
    os.makedirs(WORK, exist_ok=True)
    json.dump(obj, open(os.path.join(WORK, name), 'w'), indent=1)


# ------------------------------------------------------------------ BHF3 / BDT split archives
def bhf3_entries(h):
    assert h[:4] == b'BHF3', h[:4]
    n = struct.unpack_from('<i', h, 0x10)[0]
    out = []
    for i in range(n):
        o = 0x20 + i * 0x18
        fl, sz, off, idn, no, usz = struct.unpack_from('<IIIiII', h, o)
        out.append(dict(i=i, o=o, size=sz, off=off, usz=usz, name=h[no:h.index(b'\0', no)].decode('shift_jis')))
    return out


def bxf3_rebuild(h, d, replace):
    """replace: entry index -> new entry bytes. Returns (new bhd, new bdt); entries keep order and 16-byte alignment."""
    ents = bhf3_entries(h)
    align = 16 if all(e['off'] % 16 == 0 for e in ents) else 1
    # keep the BDF3 header (16 bytes before the first entry); dropping it broke the game's texture loading
    hb, out = bytearray(h), bytearray(d[:min(e['off'] for e in ents)])
    assert out[:4] == b'BDF3', out[:4]
    for e in ents:
        while len(out) % align:
            out += b'\0'
        blob = replace.get(e['i'], d[e['off']:e['off'] + e['size']])
        struct.pack_into('<II', hb, e['o'] + 4, len(blob), len(out))
        struct.pack_into('<I', hb, e['o'] + 20, len(blob))
        out += blob
    return bytes(hb), bytes(out)


def archives(area_prefix):
    """Map texture archives of an area block (m10_01_00_00 -> map/m10/m10_*.tpfbhd)."""
    blk = area_prefix[:3]
    return sorted(p for p in glob.glob(os.path.join(MAP, blk, blk + '_[0-9][0-9][0-9][0-9].tpfbhd')))


def texture_index(area_prefix):
    idx = {}
    for hp in archives(area_prefix):
        h = open(hp, 'rb').read()
        for e in bhf3_entries(h):
            nm = e['name'].replace('\\', '/').split('/')[-1]
            base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
            idx.setdefault(base.lower(), (hp, e['i']))
    return idx


def read_tpf_entry(hp, i, cache={}):
    if hp not in cache:
        cache.clear()
        cache[hp] = (open(hp, 'rb').read(), open(hp[:-3] + 'bdt', 'rb').read())
    h, d = cache[hp]
    e = bhf3_entries(h)[i]
    return d[e['off']:e['off'] + e['size']]


def first_dds(raw):
    t = so.tpf_read(so.maybe_dcx(raw))
    return t[0]


def decode(dds):
    return np.asarray(Image.open(io.BytesIO(dds)).convert('RGBA')).astype(np.float32) / 255


# ------------------------------------------------------------------ plan
def stage_plan(a):
    pairs = collections.defaultdict(collections.Counter)
    users = collections.defaultdict(collections.Counter)
    for fp in sorted(glob.glob(os.path.join(MAP, a.area, '*.flver.dcx'))):
        try:
            mats = so.flver_materials(so.maybe_dcx(open(fp, 'rb').read()))
        except Exception:
            continue
        for _, mtd, texs in mats:
            d = {}
            for t, p in texs:
                d.setdefault(t, p.lower())
            for sfx in ('', '_2'):
                s = d.get('g_Specular' + sfx)
                if not s:
                    continue
                ok = bool(INCLUDE.match(mtd)) and not EXCLUDE.search(mtd)
                users[s][(mtd, ok)] += 1
                if ok:
                    pairs[s][(d.get('g_Bumpmap' + sfx, ''), d.get('g_Height', '') if not sfx else '',
                              d.get('g_Diffuse' + sfx, ''))] += 1
    idx = texture_index(a.area)
    plan, skipped = {}, collections.Counter()
    for s, c in pairs.items():
        (nrm, hgt, dif), n = c.most_common(1)[0]
        if s not in idx:
            skipped['spec not in area archives'] += 1; continue
        if nrm not in idx and hgt not in idx:
            skipped['no normal/height in archives'] += 1; continue
        mixed = [m for (m, ok) in users[s] if not ok]
        plan[s] = dict(spec=idx[s], normal=idx.get(nrm), normal_name=nrm, height=idx.get(hgt), height_name=hgt,
                       diffuse=idx.get(dif), diffuse_name=dif, uses=n, alt_pairings=len(c) - 1, also_used_by=mixed)
    jsave('plan.json', dict(area=a.area, plan=plan))
    print('spec maps to bake: %d (skipped %s)' % (len(plan), dict(skipped)))
    print('with height map: %d, shared with excluded MTDs: %d, multiple pairings: %d' % (
        sum(1 for p in plan.values() if p['height']), sum(1 for p in plan.values() if p['also_used_by']),
        sum(1 for p in plan.values() if p['alt_pairings'])))


# ------------------------------------------------------------------ height + AO
def normal_gradients(n_rgba, sx, sy):
    x = n_rgba[..., 0] * 2 - 1
    y = n_rgba[..., 1] * 2 - 1
    z = np.sqrt(np.clip(1 - x * x - y * y, 1e-4, 1))
    return sx * -x / z, sy * -y / z          # dh/dcol, dh/drow in texels of height per texel


def tiles(img):
    """Edge-wrap test: seam difference vs typical neighbour difference."""
    g = img[..., :2].mean(-1)
    inner = (np.abs(np.diff(g, axis=0)).mean() + np.abs(np.diff(g, axis=1)).mean()) / 2 + 1e-6
    seam = (np.abs(g[0] - g[-1]).mean() + np.abs(g[:, 0] - g[:, -1]).mean()) / 2
    return seam / inner < 2.5


def integrate(gx, gy, periodic):
    """Frankot-Chellappa least-squares height from gradients. Non-periodic: mirror-extend first."""
    H, W = gx.shape
    if not periodic:
        gx = np.concatenate([gx, -gx[:, ::-1]], 1); gx = np.concatenate([gx, gx[::-1]], 0)
        gy = np.concatenate([gy, gy[:, ::-1]], 1); gy = np.concatenate([gy, -gy[::-1]], 0)
    h, w = gx.shape
    u = np.fft.fftfreq(w)[None, :] * 2 * np.pi
    v = np.fft.fftfreq(h)[:, None] * 2 * np.pi
    den = u * u + v * v
    den[0, 0] = 1
    Z = (-1j * u * np.fft.fft2(gx) - 1j * v * np.fft.fft2(gy)) / den
    Z[0, 0] = 0
    z = np.real(np.fft.ifft2(Z))[:H, :W]
    return z - z.mean()


def horizon_ao(hf, radius, periodic, dirs=8):
    """Mean over `dirs` directions of (1 - sin(horizon elevation)); heightfield in texel units."""
    H, W = hf.shape
    pad = int(np.ceil(radius)) + 1
    src = np.pad(hf, pad, mode='wrap' if periodic else 'reflect')
    steps = sorted({max(1, int(round(s))) for s in np.geomspace(1, radius, 8)})
    acc = np.zeros_like(hf)
    for k in range(dirs):
        ang = 2 * np.pi * (k + 0.5) / dirs
        dx, dy = np.cos(ang), np.sin(ang)
        best = np.zeros_like(hf)
        for s in steps:
            ox, oy = int(round(dx * s)), int(round(dy * s))
            dist = max(1e-3, np.hypot(ox, oy))
            nb = src[pad + oy:pad + oy + H, pad + ox:pad + ox + W]
            dh = nb - hf
            best = np.maximum(best, dh / np.sqrt(dh * dh + dist * dist))
        acc += 1 - best
    return acc / dirs


def load_tex(entry):
    if not entry:
        return None
    return decode(first_dds(read_tpf_entry(*entry))['dds'])


def resize(img, w, h):
    if img.shape[1] == w and img.shape[0] == h:
        return img
    return np.asarray(Image.fromarray(img.astype(np.float32), 'F').resize((w, h), Image.BOX
                                                                            if w < img.shape[1] else Image.BILINEAR))


def cap(img, n):
    s = max(img.shape[0], img.shape[1])
    if s <= n:
        return img
    f = n / s
    return np.stack([resize(img[..., c], int(img.shape[1] * f), int(img.shape[0] * f)) for c in range(img.shape[2])], -1)


def stage_calib(a):
    P = jload('plan.json')['plan']
    res = collections.Counter()
    n = 0
    for s, p in P.items():
        if not (p['height'] and p['normal']):
            continue
        nm, ht = cap(load_tex(p['normal']), 512), load_tex(p['height'])
        hh = resize(1 - ht[..., 0], nm.shape[1], nm.shape[0])         # t10.x is depth -> height = 1 - depth
        per = tiles(nm)
        for sx in (1, -1):
            for sy in (1, -1):
                z = integrate(*normal_gradients(nm, sx, sy), per)
                c = np.corrcoef(z.ravel(), hh.ravel())[0, 1]
                res[(sx, sy)] += c
        n += 1
        if n >= 24:
            break
    for k, v in sorted(res.items(), key=lambda kv: -kv[1]):
        print('sx %+d sy %+d  mean corr %.3f' % (k[0], k[1], v / max(n, 1)))
    best = max(res, key=res.get)
    jsave('calib.json', dict(sx=best[0], sy=best[1], corr=res[best] / max(n, 1), n=n))
    print('chosen', best, 'over', n, 'textures')


def bake_one(p, C, a):
    nm = load_tex(p['normal']) if p['normal'] else None
    ht = load_tex(p['height']) if p['height'] else None
    ref = nm if nm is not None else ht
    work = cap(ref, a.work_res)
    W, H = work.shape[1], work.shape[0]
    per = tiles(work)
    scale = W / 1024.0                      # radius / relief defined at 1024 texels across
    hz = None
    if nm is not None:
        n_ = cap(nm, a.work_res)
        gx, gy = normal_gradients(n_, C['sx'], C['sy'])
        hz = integrate(gx, gy, per) * a.relief
    if ht is not None:
        hh = resize(1 - ht[..., 0], W, H)
        hh = hh - hh.mean()
        if hz is not None and hh.std() > 1e-4:
            k = float((hz * hh).sum() / (hh * hh).sum())          # fit the height map to the normal's relief scale
            if k > 0:
                hz = hh * k
        elif hz is None:
            hz = hh * a.height_texels * scale
    ao = horizon_ao(hz, a.radius * scale, per)
    ao = np.clip(ao, 0, 1) ** a.gamma
    ao = 1 - a.strength * (1 - ao)
    ao = np.maximum(ao, a.floor)
    return ao.astype(np.float32), dict(tiles=bool(per), work=[W, H], src='height' if ht is not None else 'normal',
                                       mean=float(ao.mean()), p5=float(np.percentile(ao, 5)))


def stage_bake(a):
    P = jload('plan.json')['plan']
    C = jload('calib.json')
    out = os.path.join(WORK, 'ao')
    os.makedirs(out, exist_ok=True)
    meta = {}
    for i, (s, p) in enumerate(sorted(P.items())):
        if a.only and not any(o in s for o in a.only):
            continue
        ao, m = bake_one(p, C, a)
        Image.fromarray((ao * 255 + 0.5).astype(np.uint8), 'L').save(os.path.join(out, s + '.png'))
        meta[s] = m
        if i % 25 == 0:
            print('%d/%d %s %s' % (i, len(P), s, m))
    jsave('bake.json', dict(params=vars(a), textures=meta))
    v = np.array([[m['mean'], m['p5']] for m in meta.values()])
    print('baked %d; AO mean of means %.3f, mean p5 %.3f, tiling %d' % (len(meta), v[:, 0].mean(), v[:, 1].mean(),
                                                                        sum(m['tiles'] for m in meta.values())))


# ------------------------------------------------------------------ contact sheet
def stage_sheet(a):
    P = jload('plan.json')['plan']
    B = jload('bake.json')['textures']
    pick = sorted(B, key=lambda s: -P[s]['uses'])[:a.count]
    T = 256
    rows = []
    for s in pick:
        ao = np.asarray(Image.open(os.path.join(WORK, 'ao', s + '.png'))).astype(np.float32) / 255
        dif = load_tex(P[s]['diffuse']) if P[s]['diffuse'] else np.ones(ao.shape + (4,), np.float32) * 0.6
        d = cap(dif, T)[..., :3]
        d = np.stack([resize(d[..., c], T, T) for c in range(3)], -1)
        o = resize(ao, T, T)[..., None].repeat(3, -1)
        row = np.concatenate([d, o, d * o], 1)
        rows.append(row)
    sheet = np.concatenate(rows, 0)
    img = Image.fromarray((np.clip(sheet, 0, 1) * 255).astype(np.uint8))
    from PIL import ImageDraw
    dr = ImageDraw.Draw(img)
    for i, s in enumerate(pick):
        dr.text((4, i * T + 4), '%s (%s)' % (s, B[s]['src']), fill=(255, 255, 0))
    path = os.path.join(HERE, 'work', 'mao_sheet.png')
    img.save(path)
    print(path)


# ------------------------------------------------------------------ BC3 encode
def dds_levels(dds, bpb):
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    off = 128
    lv = []
    for m in range(mips):
        lw, lh = max(1, w >> m), max(1, h >> m)
        bw, bh = max(1, (lw + 3) // 4), max(1, (lh + 3) // 4)
        n = bw * bh * bpb
        lv.append((lw, lh, bw, bh, dds[off:off + n]))
        off += n
    assert off == len(dds), ('trailing', off, len(dds))
    return w, h, lv


def fix_colour_blocks(cb):
    """cb: (N,8) uint8 DXT1 blocks. BC3 decodes every colour block in 4-colour mode: remap 3-colour blocks."""
    c0 = cb[:, 0].astype(np.uint16) | (cb[:, 1].astype(np.uint16) << 8)
    c1 = cb[:, 2].astype(np.uint16) | (cb[:, 3].astype(np.uint16) << 8)
    idx = np.unpackbits(cb[:, 4:8], axis=1, bitorder='little').reshape(-1, 16, 2)
    idx = idx[..., 0] | (idx[..., 1] << 1)
    three = c0 <= c1
    eq = three & (c0 == c1)
    black = (three & ~eq)[:, None] & (idx == 3)
    swap = three & ~eq
    out = cb.copy()
    if swap.any():
        # 3-colour palette {c0, c1, (c0+c1)/2} -> 4-colour palette with e0 = A, e1 = A + 1.5 (B - A):
        # points at 0, 1/3, 2/3, 1 of (e1 - e0) = A, A + 0.5 (B-A) = mid, B, A + 1.5 (B-A).
        # Try A = c0 (c0 -> 0, mid -> 2, c1 -> 3), else A = c1; pick the variant whose e1 stays in 565 range.
        def unpack(c):
            return np.stack([(c >> 11) & 31, (c >> 5) & 63, c & 31], -1).astype(np.int32)

        def pack(v):
            return ((v[:, 0] << 11) | (v[:, 1] << 5) | v[:, 2]).astype(np.uint16)

        A0, B0 = unpack(c0[swap]), unpack(c1[swap])
        lim = np.array([31, 63, 31])
        cand = []
        for A, B, m in ((A0, B0, np.array([0, 3, 2, 1])), (B0, A0, np.array([3, 0, 2, 1]))):
            e1 = np.rint(A + 1.5 * (B - A)).astype(np.int32)
            ok = ((e1 >= 0) & (e1 <= lim)).all(1)
            cand.append((A, np.clip(e1, 0, lim), m, ok))
        (A1, E1, m1, ok1), (A2, E2, m2, ok2) = cand
        oi = idx[swap]
        plain = ~(oi == 2).any(1) | ~(ok1 | ok2)     # midpoint unused (exact) or no extension fits (approx)
        use1 = ok1
        e0 = np.where(use1[:, None], A1, A2)
        e1 = np.where(use1[:, None], E1, E2)
        # idx3 (transparent black in 3-colour mode) -> palette point 1 (rare; spec maps are opaque)
        ni = np.where(use1[:, None], m1[oi], m2[oi])
        # plain swap: e0 = c1, e1 = c0 (c1 > c0 so 4-colour); old 0 -> 1, 1 -> 0, mid -> 2 (1/6 range off), 3 -> 3
        e0 = np.where(plain[:, None], B0, e0)
        e1 = np.where(plain[:, None], A0, e1)
        ni = np.where(plain[:, None], np.array([1, 0, 2, 3])[oi], ni)
        p0, p1 = pack(e0), pack(e1)
        flip = p0 < p1                      # 4-colour mode needs e0 > e1: swap endpoints, invert 0<->1, 2<->3
        p0, p1 = np.where(flip, p1, p0), np.where(flip, p0, p1)
        ni = np.where(flip[:, None], ni ^ 1, ni)
        degen = p0 == p1
        ni = np.where(degen[:, None], 0, ni)
        bits = np.stack([ni & 1, ni >> 1], -1).reshape(-1, 32).astype(np.uint8)
        out[swap, 4:8] = np.packbits(bits, axis=1, bitorder='little')
        out[swap, 0], out[swap, 1] = (p0 & 255).astype(np.uint8), (p0 >> 8).astype(np.uint8)
        out[swap, 2], out[swap, 3] = (p1 & 255).astype(np.uint8), (p1 >> 8).astype(np.uint8)
    if eq.any():
        # c0 == c1: all colours equal c0 except idx3 (black in 3-colour mode) -> force all indices 0
        out[eq, 4:8] = 0
    return out, int(swap.sum()), int(eq.sum()), int(black.sum())


def bc4_blocks(a8, bw, bh):
    """a8: (bh*4, bw*4) uint8 -> (N,8) BC4 blocks, 8-value mode (a0 > a1)."""
    blk = a8.reshape(bh, 4, bw, 4).transpose(0, 2, 1, 3).reshape(-1, 16).astype(np.int32)
    a0, a1 = blk.max(1), blk.min(1)
    same = a0 == a1
    a0 = np.where(same & (a0 < 255), a0 + 1, a0)            # keep a0 > a1 (8-value mode)
    a1 = np.where(same & (a0 == a1), a1 - 1, a1)
    rng = (a0 - a1)[:, None].astype(np.float32)
    t = np.rint((a0[:, None] - blk) / rng * 7).clip(0, 7).astype(np.int32)
    code = np.where(t == 0, 0, np.where(t == 7, 1, t + 1))
    bits = ((code[:, :, None] >> np.arange(3)) & 1).astype(np.uint8).reshape(-1, 48)
    out = np.zeros((blk.shape[0], 8), np.uint8)
    out[:, 0], out[:, 1] = a0, a1
    out[:, 2:] = np.packbits(bits, axis=1, bitorder='little')
    return out


def to_bc3(dds, ao):
    assert dds[84:88] == b'DXT1', dds[84:88]
    w, h, lv = dds_levels(dds, 8)
    body, stats = bytearray(), [0, 0, 0]
    for m, (lw, lh, bw, bh, data) in enumerate(lv):
        cb = np.frombuffer(data, np.uint8).reshape(-1, 8)
        cb, s1, s2, s3 = fix_colour_blocks(cb)
        stats[0] += s1; stats[1] += s2; stats[2] += s3
        lvl = resize(ao, max(1, lw), max(1, lh))
        a8 = np.full((bh * 4, bw * 4), 255, np.uint8)
        a8[:lh, :lw] = np.clip(lvl * 255 + 0.5, 0, 255).astype(np.uint8)
        if lh < bh * 4: a8[lh:, :] = a8[lh - 1:lh, :]
        if lw < bw * 4: a8[:, lw:] = a8[:, lw - 1:lw]
        ab = bc4_blocks(a8, bw, bh)
        body += np.concatenate([ab, cb], 1).tobytes()
    hdr = bytearray(dds[:128])
    hdr[84:88] = b'DXT5'
    struct.pack_into('<I', hdr, 20, max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16)   # linear size
    return bytes(hdr) + bytes(body), stats


NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'


WF_MARKER = bytes.fromhex('20ff3f00f0ff03000000000000000000')   # BC7 mode 5, RGBA = (255, 0, 255, 0) exactly


def to_bc7(dds, ao, key):
    """The game's own spec-map path: BC7 UNORM (DX10 header, DXGI 98), TPF format 38, alpha = AO.
    (BC3 with a legacy DXT5 header broke in game, most likely decoded as sRGB.)"""
    import subprocess
    from ptde_spec import dds_info, bc7_levels
    rgba = (decode(dds) * 255 + 0.5).astype(np.uint8)
    H, W = rgba.shape[:2]
    rgba[..., 3] = np.clip(resize(ao, W, H) * 255 + 0.5, 0, 255).astype(np.uint8)
    mips = max(W, H).bit_length()       # always a full chain: the workflow marker must sit in a 1x1 mip
    tmp = os.path.join(WORK, 'bc7tmp')
    os.makedirs(tmp, exist_ok=True)
    png, out = os.path.join(tmp, key + '.png'), os.path.join(tmp, key + '.dds')
    Image.fromarray(rgba, 'RGBA').save(png)
    subprocess.run([NVCOMPRESS, '-silent', '-bc7', '-no-mip-gamma-correct', '-alpha', '-max-mip-count', str(mips),
                    png, out], check=True, capture_output=True)
    nd = bytearray(open(out, 'rb').read())
    w2, h2, m2, fourcc, dxgi = dds_info(nd)
    assert fourcc == b'DX10' and dxgi in (98, 99), (key, fourcc, dxgi)
    struct.pack_into('<I', nd, 128, 98)                  # force UNORM: data channels, no sRGB decode
    assert (w2, h2, m2) == (W, H, mips), (key, (w2, h2, m2), (W, H, mips))
    # Workflow tag: the engine picks the PTDE workflow for any non-BC1 spec map. wf_patch.py forces the packed branch
    # when the LAST mip decodes to exactly (1, 0, 1, 0). Mode-5 block, exact decode.
    sizes = [max(1, (max(1, W >> i) + 3) // 4) * max(1, (max(1, H >> i) + 3) // 4) * 16 for i in range(mips)]
    assert 148 + sum(sizes) == len(nd), (key, 148 + sum(sizes), len(nd))
    nd[len(nd) - sizes[-1]:] = WF_MARKER * (sizes[-1] // 16)
    os.remove(png); os.remove(out)
    return bytes(nd), [0, 0, 0]


def verify(old, new, ao):
    a, b = decode(old), decode(new)
    rgb = np.abs(a[..., :3] - b[..., :3]).max()
    lvl = resize(ao, b.shape[1], b.shape[0])
    aerr = np.abs(b[..., 3] - lvl).max()
    return float(rgb), float(aerr)


# ------------------------------------------------------------------ pack / install
def stage_pack(a):
    P = jload('plan.json')['plan']
    B = jload('bake.json')['textures']
    by_arch = collections.defaultdict(dict)
    for s in B:
        hp, i = P[s]['spec']
        by_arch[hp][i] = s
    report = {}
    os.makedirs(BUILD, exist_ok=True)
    for hp, ents in sorted(by_arch.items()):
        h, d = open(hp, 'rb').read(), open(hp[:-3] + 'bdt', 'rb').read()
        E = bhf3_entries(h)
        rep = {}
        for i, s in sorted(ents.items()):
            raw = d[E[i]['off']:E[i]['off'] + E[i]['size']]
            dcx_hdr, tpf = so.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
            T = so.tpf_read(tpf)
            assert len(T) == 1, (s, len(T))
            t = T[0]
            if t['dds'][84:88] != b'DXT1':
                report[s] = 'skip: %s' % t['dds'][84:88]; continue
            ao = np.asarray(Image.open(os.path.join(WORK, 'ao', s + '.png'))).astype(np.float32) / 255
            if a.codec == 'bc7':
                new, st = to_bc7(t['dds'], ao, s)
                fmt = 38
            else:
                new, st = to_bc3(t['dds'], ao)
                fmt = 5
            rgb, aerr = verify(t['dds'], new, ao)
            ntpf = so.tpf_rebuild(tpf, {t['name']: (fmt, new)})
            rep[i] = so.dcx_write(dcx_hdr, ntpf) if dcx_hdr else ntpf
            report[s] = dict(swap3=st[0], eq3=st[1], black=st[2], rgb_maxerr=round(rgb, 4), a_maxerr=round(aerr, 4))
        nh, nd = bxf3_rebuild(h, d, rep)
        base = os.path.basename(hp)
        open(os.path.join(BUILD, base), 'wb').write(nh)
        open(os.path.join(BUILD, base[:-3] + 'bdt'), 'wb').write(nd)
        print('%s: %d textures re-encoded, bdt %.1f -> %.1f MB' % (base, len(rep), len(d) / 2**20, len(nd) / 2**20))
    jsave('pack.json', report)
    bad = {s: r for s, r in report.items() if isinstance(r, dict) and (r['rgb_maxerr'] > 0.2 or r['a_maxerr'] > 0.05)}
    print('swapped 3-colour blocks %d, black texels %d; textures with large errors: %d %s' % (
        sum(r['swap3'] for r in report.values() if isinstance(r, dict)),
        sum(r['black'] for r in report.values() if isinstance(r, dict)), len(bad), list(bad)[:5]))


def stage_install(a):
    built = sorted(glob.glob(os.path.join(BUILD, '*.tpfbhd')))
    man = json.load(open(MANIFEST)) if os.path.exists(MANIFEST) else {}
    for bh in built:
        base = os.path.basename(bh)
        blk = base[:3]
        for ext in ('tpfbhd', 'tpfbdt'):
            nm = base[:-6] + ext
            game = os.path.join(MAP, blk, nm)
            cur = md5(game)
            bak = os.path.join(ORIG, blk, nm)
            if nm not in man:
                os.makedirs(os.path.dirname(bak), exist_ok=True)
                shutil.copy2(game, bak)
                man[nm] = dict(orig=cur)
            elif cur not in (man[nm]['orig'], man[nm].get('built')):
                sys.exit('%s changed outside this tool (%s); not touching' % (nm, cur[:8]))
            assert md5(bak) == man[nm]['orig']
            src = os.path.join(BUILD, nm)
            shutil.copy2(src, game)
            man[nm]['built'] = md5(game)
            assert man[nm]['built'] == md5(src)
            print('installed', nm, man[nm]['built'][:8])
    json.dump(man, open(MANIFEST, 'w'), indent=1)


def stage_restore(a):
    man = json.load(open(MANIFEST))
    for nm, m in man.items():
        game = os.path.join(MAP, nm[:3], nm)
        cur = md5(game)
        if cur == m['orig']:
            continue
        if cur != m.get('built'):
            print('%s changed outside this tool; not touching' % nm); continue
        shutil.copy2(os.path.join(ORIG, nm[:3], nm), game)
        assert md5(game) == m['orig']
        print('restored', nm)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('stage', choices=['plan', 'calib', 'bake', 'sheet', 'pack', 'install', 'restore'])
    ap.add_argument('--area', default='m10_01_00_00')
    ap.add_argument('--strength', type=float, default=0.7, help='0 = no AO, 1 = full horizon AO')
    ap.add_argument('--floor', type=float, default=0.7, help='AO never below this (conservative)')
    ap.add_argument('--gamma', type=float, default=1.0)
    ap.add_argument('--radius', type=float, default=24.0, help='max search radius in texels at 1024 across')
    ap.add_argument('--relief', type=float, default=1.0, help='height scale on the normal-integrated relief')
    ap.add_argument('--height-texels', type=float, default=16.0, help='height-map-only: full depth in texels at 1024')
    ap.add_argument('--work-res', type=int, default=1024)
    ap.add_argument('--count', type=int, default=16, help='sheet rows')
    ap.add_argument('--only', nargs='*')
    ap.add_argument('--codec', choices=['bc7', 'bc3'], default='bc7', help='bc3 broke in game (legacy DXT5 header)')
    a = ap.parse_args()
    globals()['stage_' + a.stage](a)
