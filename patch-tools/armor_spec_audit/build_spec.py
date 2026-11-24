"""Pilot spec rebuild at albedo resolution (packed workflow 0: R rough, G metal, B refl/PTDE mask, A=255).

Label per texel = FLVER submesh class (UV raster at albedo size) + island decisions (work/pilot_decisions.json).
  metal mesh       : G = QLOC G (upsampled; keeps rust/grime patches); 'nonmetal' -> 0; 'metal_sat' -> grey texels 1
  non-metal mesh   : G = 0. 'metal'/'metal_sat' islands and PTDE-bright grey details (rivets, buckles) become a
                     high-reflectance dielectric (B=1, R<=0.45): the MTD gate makes real metal impossible there.
  B on metal       : PTDE grey (when the PTDE albedo aligns) else the neutral 1/3 (shader factor 1)
  B on dielectric  : solved for F0 through the MTD spec power: F0 = B * 0.2 * SpcPow
R/G come from the VANILLA QLOC maps (metal_roughness_patch/original/parts) when snapshotted, else live.
Outputs work/spec/<name>.png (RGBA), <name>.dds (BC7 UNORM), previews in sheets/pilot/spec_<name>.png.

    py -3 build_spec.py [--only NAME ...] [--no-encode]
"""
import sys, os, json, subprocess, struct, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import ptde_tex, sat_val
from islands import mat_mask
from scipy import ndimage as ND

ORIG = os.path.join(HERE, '..', 'metal_roughness_patch', 'original', 'parts')
NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
OUT = os.path.join(WORK, 'spec'); os.makedirs(OUT, exist_ok=True)
PREV = os.path.join(HERE, 'sheets', 'pilot'); os.makedirs(PREV, exist_ok=True)
SPC_POW = {'metal': 1.0, 'leather': 0.5, 'dull': 0.25, 'cloth': 0.025, 'wet': 1.0, 'skin': 1.0, 'other': 1.0}
F0_DIEL = {'metal': 0.04, 'leather': 0.04, 'dull': 0.02, 'cloth': 0.03, 'wet': 0.04, 'skin': 0.028, 'other': 0.04}
NEUTRAL = 1 / 3.0          # ptde_spec.py MASK_GAIN 3, EXP 1 -> factor 1
HI_DIEL_R = 0.45
PTDE_REF = 0.08            # median PTDE spec grey of non-metal armor islands (audit) -> class F0
ROUGH_MAX = 0.95
SAT_METAL = 0.22           # 'metal_sat': grey (mail, plate) vs tan/brown (leather patches)


def b_diel(cls):
    return float(min(1.0, F0_DIEL[cls] / (0.2 * SPC_POW[cls])))


def ptde_aligned(arch, alb, A):
    """PTDE spec grey at albedo size, only if the PTDE albedo correlates with ours (same UV layout)."""
    pt = ptde_tex(arch)
    sn = alb + '_s'
    if sn not in pt or alb not in pt:
        return None, None
    h, w = A.shape[:2]
    pa = np.asarray(Image.fromarray(decode(pt[alb])[..., :3]).convert('L').resize((w, h), Image.BILINEAR), np.float32)
    da = A[..., :3].astype(np.float32).mean(-1)
    c = float(np.corrcoef(pa[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ctl = float(np.corrcoef(np.roll(pa, w // 8, 1)[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ok = (c >= 0.55 and c - ctl >= 0.15) or (c >= 0.35 and c - ctl >= 0.25)
    if not ok:
        return None, (c, ctl)
    g = np.asarray(Image.fromarray(decode(pt[sn])[..., :3].mean(-1).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255
    return g, (c, ctl)


def vanilla_spec(arch, sn):
    for d in (ORIG, PARTS):
        p = os.path.join(d, arch)
        if os.path.exists(p):
            t, _ = load_archive(p)
            if sn in t:
                return decode(t[sn]['dds']), d == ORIG
    raise LookupError(sn)


def build(r, dec):
    arch, alb, sn = r['archive'], r['albedo'], r['spec']
    texs, flvers = load_archive(os.path.join(PARTS, arch))
    fl = F.Flver(next(d for n, d in flvers if n == r['flver']))
    A = decode(texs[alb]['dds']); h, w = A.shape[:2]
    V, from_orig = vanilla_spec(arch, sn)
    up = lambda ch: np.asarray(Image.fromarray(V[..., ch]).resize((w, h), Image.BICUBIC), np.float32) / 255
    Rq, Gq, Bq = up(0), up(1), up(2)
    P, corr = ptde_aligned(arch, alb, A)
    Sat, Val = sat_val(A[..., :3].astype(np.float32) / 255)
    Sat_s = ND.uniform_filter(Sat, 5)

    cls = np.full((h, w), -1, np.int8)            # index into CLS
    CLS = ['metal', 'leather', 'dull', 'cloth', 'wet', 'skin', 'other']
    G = np.zeros((h, w), np.float32)
    hi = np.zeros((h, w), bool)                    # high-reflectance dielectric texels
    covered = np.zeros((h, w), bool)
    report = collections_counter()
    # metal submeshes first: on shared texels the metal mesh needs its G, a leather mesh sharing them
    # only loses specular (the pre-existing behaviour)
    for m in sorted(r['mats'], key=lambda m: m['cls'] != 'metal'):
        c = m['cls'] if m['cls'] in CLS else 'other'
        mm = mat_mask(fl, m['mat'], w, h)
        new = mm & ~covered                        # first material wins on overlaps
        cls[new] = CLS.index(c); covered |= mm
        if c == 'metal':
            G[new] = Gq[new]
        lab, n = ND.label(mm)
        sizes = ND.sum(np.ones(mm.shape), lab, range(1, n + 1))
        keep = [k + 1 for k in range(n) if sizes[k] >= 0.0005 * h * w]
        for iid, k in enumerate(keep):
            d = dec.get('m%di%d' % (m['mat'], iid), {}).get('decision', 'metal' if c == 'metal' else 'nonmetal')
            z = (lab == k) & new
            if d == 'metal_sat':
                grey = ND.binary_opening(Sat_s < SAT_METAL, iterations=2)
                if c == 'metal':
                    G[z] = np.where(grey[z], 1.0, 0.0)
                else:
                    hi[z & grey] = True
                report['metal_sat'] += 1
            elif d == 'metal_full':
                if c == 'metal': G[z] = 1.0
                else: hi[z] = True
                report['metal_full'] += 1
            elif d == 'metal' and c != 'metal':
                hi[z] = True; report['hi_island'] += 1
            elif d == 'nonmetal' and c == 'metal':
                G[z] = 0.0; report['demetal'] += 1
            # PTDE-bright grey details (rivets, buckles, emblems) on non-metal islands
            if c != 'metal' and d == 'nonmetal' and P is not None:
                pm = float(np.median(P[z])) if z.any() else 0
                cand = z & (P > max(0.22, 2.2 * pm)) & (Sat < 0.3)
                cand = ND.binary_opening(cand, iterations=1)
                lab2, n2 = ND.label(cand)
                if n2:
                    s2 = ND.sum(np.ones(cand.shape), lab2, range(1, n2 + 1))
                    ok = np.isin(lab2, [j + 1 for j in range(n2) if 12 <= s2[j] <= 0.15 * z.sum()])
                    hi |= ok; report['detail_px'] += int(ok.sum())
    # dilate everything outward over unused texels so filtering/mips never pick up foreign values
    if covered.any():
        idx = ND.distance_transform_edt(~covered, return_distances=False, return_indices=True)
        fill = lambda a: a[idx[0], idx[1]]
    else:
        fill = lambda a: a
    is_metal_mesh = cls == 0
    G = np.where(is_metal_mesh, G, 0.0)
    R = Rq.copy()
    R[hi] = np.minimum(R[hi], HI_DIEL_R)
    bd = np.zeros((h, w), np.float32)
    for i, c in enumerate(CLS):
        bd[cls == i] = b_diel(c)
    if P is not None:
        # PTDE is the reference for HOW MUCH a dielectric reflects: class F0 at the typical PTDE leather
        # grey (PTDE_REF), scaled per texel; PTDE ~0 (fur, cloth) -> near-zero F0 and rough
        t = np.clip(P / PTDE_REF, 0.05, 1.5)
        diel = G < 0.5
        bd = np.where(diel, np.minimum(bd * t, 1.0), bd)
        rough_up = np.clip(1.0 - P / PTDE_REF, 0.0, 1.0)
        R = np.where(diel & ~hi, R + (ROUGH_MAX - R) * rough_up, R)
    bd[hi] = 1.0
    bm = P if P is not None else np.full((h, w), NEUTRAL, np.float32)
    B = G * bm + (1 - G) * bd
    R, G, B = fill(R), fill(G), fill(B)
    rgba = np.stack([R, G, B, np.ones_like(R)], -1)
    rgba = (np.clip(rgba, 0, 1) * 255 + 0.5).astype(np.uint8)
    stats = dict(size=[w, h], vanilla_size=list(V.shape[1::-1]), from_orig=from_orig, ptde_corr=corr, ptde=P is not None,
                 metal_frac=float((G >= .5).mean()), hi_frac=float(hi.mean()),
                 old_metal_frac=float((Gq >= .5)[covered].mean()) if covered.any() else None, **dict(report))
    return rgba, A, V, stats


def collections_counter():
    import collections
    return collections.Counter()


def preview(name, A, V, rgba, path, size=512):
    h, w = A.shape[:2]; s = size / w
    sz = (size, int(h * s))
    tiles = [Image.fromarray(A[..., :3]).resize(sz),
             Image.fromarray(V[..., 1]).resize(sz), Image.fromarray(rgba[..., 1]).resize(sz),
             Image.fromarray(V[..., 2]).resize(sz), Image.fromarray(rgba[..., 2]).resize(sz),
             Image.fromarray(V[..., 0]).resize(sz), Image.fromarray(rgba[..., 0]).resize(sz)]
    o = Image.new('RGB', (size * 7, sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s  albedo | G old | G new | B old | B new | R old | R new' % name, fill=(255, 255, 0))
    for i, t in enumerate(tiles): o.paste(t.convert('RGB'), (i * size, 14))
    o.save(path)


def mip_count(w, h):
    return int(np.floor(np.log2(max(w, h)))) + 1


def encode(png, out, w, h, ref):
    subprocess.run([NVCOMPRESS, '-silent', '-bc7', '-no-mip-gamma-correct', '-noalpha', '-max-mip-count',
                    str(mip_count(w, h)), png, out], check=True, capture_output=True)
    dds = bytearray(open(out, 'rb').read())
    assert dds[84:88] == b'DX10'
    if struct.unpack_from('<I', dds, 128)[0] == 99:
        struct.pack_into('<I', dds, 128, 98)       # UNORM: data channels
    assert struct.unpack_from('<I', dds, 128)[0] == 98
    sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
    from ptde_spec import bc7_levels, dds_info
    w2, h2, m2 = dds_info(bytes(dds))[:3]
    assert (w2, h2, m2) == (w, h, mip_count(w, h)), (w2, h2, m2)
    worst_a, err = 0, None
    for lv, lw, lh, one in bc7_levels(bytes(dds)):
        dec = decode(one).astype(np.int16)
        worst_a = max(worst_a, int(255 - dec[..., 3].min()))
        if lv == 0:
            err = np.abs(dec - ref.astype(np.int16)).mean(axis=(0, 1))
    if worst_a:
        raise RuntimeError('%s: alpha drifted by %d (emissive risk)' % (out, worst_a))
    open(out, 'wb').write(dds)
    return [round(float(x), 2) for x in err]


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); ap.add_argument('--no-encode', action='store_true')
    a = ap.parse_args()
    rows = {}
    for r in json.load(open(ISL_JSON)):
        rows.setdefault(r['albedo'], r)
    decs = json.load(open(DEC_JSON))
    rep = {}
    DONE = set(l.split(' ', 1)[0] for l in open(os.environ['AS_RESUME'], encoding='utf-8')) if os.environ.get('AS_RESUME') else set()
    for alb, r in sorted(rows.items()):
        if a.only and not any(o in alb for o in a.only): continue
        if os.environ.get('AS_RESUME') and r['spec'] in DONE: continue
        if any('_Spec' in m['mtd'] for m in r['mats']):
            print(r['spec'], 'SKIP: _Spec (grey workflow-1) MTD'); continue
        rgba, A, V, st = build(r, decs[alb]['decisions'])
        png = os.path.join(OUT, r['spec'] + '.png')
        Image.fromarray(rgba, 'RGBA').save(png)
        preview(r['spec'], A, V, rgba, os.path.join(PREV, 'spec_' + r['spec'] + '.png'))
        if not a.no_encode:
            st['bc7_err'] = encode(png, os.path.join(OUT, r['spec'] + '.dds'), rgba.shape[1], rgba.shape[0], rgba)
        rep[r['spec']] = st
        print(r['spec'], json.dumps(st))
    prev = json.load(open(os.path.join(WORK, 'spec_report.json'))) if os.path.exists(os.path.join(WORK, 'spec_report.json')) else {}
    prev.update(rep)
    json.dump(prev, open(os.path.join(WORK, 'spec_report.json'), 'w'), indent=1)
