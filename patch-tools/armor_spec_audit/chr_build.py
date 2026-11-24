"""chr lane (bosses + enemies): spec at albedo resolution with per-MTD dielectric B, 2x normals where the normal is
half the albedo. Reads the LIVE chr files (no vanilla chr snapshot exists; SK/Ornstein albedo fix is the base).

Routing per spec texture (all MTDs that bind it, via mtd_params):
  skip    any binder Ghost / Ps_ / _Add / _Sub / Eyes / M_* / unknown MTD; override "_skip"
  grey    every binder wf == 1  -> keep grey layout incl. alpha; only resampled to albedo size when smaller
  packed  every binder wf 0 / absent -> rebuilt (below); live alpha must be 255 (else flagged, untouched)
  mixed   -> flagged, untouched
Packed rebuild (R rough, G metal, B dielectric reflectance / PTDE mask on tagged P_Metal, A 255):
  metal-capable binder (SpcPow >= 0.9: C_Metal, P_Metal, C_DullLeather 1.2, C_Wet, ...):
      G = QLOC G (upsampled). Flood strip only where TWO signals agree: saturated albedo AND PTDE dark
      (texel level, opened). Ambiguous islands are flagged for the sheets, not changed.
  gate-0 binder (SpcPow < 0.9: C_Leather 0.2, C_RoughCloth 0.5, C_DullLeatherUnShine 0.7, P_Leather, ...):
      G = 0 (metal is impossible there); QLOC-metal grey texels -> high-reflectance dielectric (F0 0.1 cap, R<=0.45)
  B dielectric = F0(class) / (0.2 * SpcPow(MTD)) (TEAM rule 2), x clip(PTDE/0.08, .05, 1.5) when PTDE aligns,
      else x clip((1-R)/median(1-R), .3, 1.5) (flag no_ptde). R pushed to 0.95 where PTDE dark.
  B on metal texels: PTDE grey / 1/3 on tagged (DifPow 0.51) binders, else the dielectric value.
Format: BC7 if live is BC7 or every binder has g_MaterialWorkflow; else BC1 (live DXT1, TPF byte kept).
Overrides: work/chr/chr_overrides.json  {"<stem>/<spec>": {"_skip": true, "_from_ptde": true (grey map on packed
MTDs -> synthesized packed source), "_flood": "strip" (no metal on leather-named meshes), "m<mat>i<id>": "strip"|"keep"|"metal"}}

    py -3 chr_build.py [--only c5270 c5370 ...] [--no-encode] [--jobs 12]
-> work/chr/spec/<stem>/<name>.dds, work/chr/normal/<stem>/<name>.dds, work/chr/report.json, sheets/chr/<stem>/
"""
import sys, os, json, subprocess, struct, argparse, re, collections, traceback
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *
from islands import mat_mask
from audit import sat_val
import mtd_params as MP
from scipy import ndimage as ND
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch', 'heightgen'))
import bc5

NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
SPEC_OUT = os.path.join(CWORK, 'spec'); NRM_OUT = os.path.join(CWORK, 'normal')
SHEETS = os.path.join(HERE, 'sheets', 'chr')
OVR = os.path.join(CWORK, 'chr_overrides.json')
F0 = {'metal': 0.04, 'leather': 0.04, 'dull': 0.02, 'cloth': 0.03, 'wet': 0.04, 'skin': 0.028, 'other': 0.04}
HI_F0, HI_R = 0.10, 0.45
NEUTRAL = 1 / 3.0
PTDE_REF = 0.047         # chr calibration (2026-11-23, main session): 0.08 x 0.59 (C_DullLeather median) so
                         # dielectric classes land on their F0 targets on average; armor keeps 0.08
ROUGH_PUSH_REL = 0.3     # roughness push only where PTDE < 0.3 x its island median
ROUGH_MAX = 0.95
METAL_OK = 0.9          # SpcPow at which G renders as real metal (F0 = (albedo*SpcPow)^2.2, gate ~1)
SAT_FLOOD = 0.40        # albedo saturation above which QLOC metal is suspicious
PTDE_DARK = 0.35        # x median PTDE of the texture's grey metal texels (metal-mesh suspect flag)
PTDE_VETO = 0.16        # PTDE grey above which QLOC metal on a leather-named MTD is kept (2x PTDE_REF)
VAL_MIN = 0.12          # albedo value below which a texel can't count as grey steel
PTDE_GOLD = 0.30        # PTDE grey that keeps saturated metal (gold, brass trim) on leather-named MTDs
SAT_STEEL = 0.15        # grey albedo -> metal kept on leather-named MTDs (steel, iron, horn blades)
KEEP_BLOB = 0.01        # kept-metal blobs smaller than this fraction of the island are cleared
G_SOFT = 0.3            # QLOC soft/half metal (BC1 G~0.5 floods) counts as metal for the strip test
ISLAND_MAJ = 0.6        # stripped fraction above which the whole island is stripped
BC1_B_BLUR = 0.8        # B is low-frequency; a light blur keeps BC1's shared endpoints from smearing it
NRM_STRENGTH, NRM_MIN_CORR, NRM_CAP = 0.45, 0.15, 0.15
SKIP_RE = re.compile(r'ghost|^ps_|_add|_sub|eyes|^m_|^m\[', re.I)


def cls_of(mtd):
    n = mtd.lower()
    if 'skin' in n: return 'skin'
    for k, c in (('metal', 'metal'), ('dullleather', 'dull'), ('leather', 'leather'), ('roughcloth', 'cloth'), ('wet', 'wet')):
        if k in n: return c
    return 'other'


SKIN_TEX = re.compile(r'skin|body|head|face', re.I)


def b_diel(mtd, skin=False):
    """skin: texture is skin/flesh by name (user-approved 2026-11-23) -> F0 0.028 instead of the MTD-name class
    (not for RoughCloth / Metal-named MTDs)."""
    p = MP.params(mtd); c = cls_of(mtd)
    if skin and c not in ('cloth', 'metal'): c = 'skin'
    return float(min(1.0, F0[c] / (0.2 * (p['spc_pow'] or 1.0))))


def spc(mtd):
    return MP.params(mtd)['spc_pow'] or 1.0


# ------------------------------------------------------------------ texture helpers
def dds_wh(d):
    return struct.unpack_from('<I', d, 16)[0], struct.unpack_from('<I', d, 12)[0]


def fam(d):
    f = O.fmt_label(0, d).split(' ', 1)[1]
    return 'BC7' if 'BC7' in f else 'BC1' if f in ('DXT1', 'DX10 BC1') else f


def bc1_alpha_ok(dds):
    """True when no BC1 block (any mip) can decode to alpha 0 (3-colour mode with index 3)."""
    hl = 148 if dds[84:88] == b'DX10' else 128
    b = np.frombuffer(dds[hl:], np.uint8)
    b = b[:len(b) // 8 * 8].reshape(-1, 8)
    c0 = b[:, 0].astype(np.uint16) | (b[:, 1].astype(np.uint16) << 8)
    c1 = b[:, 2].astype(np.uint16) | (b[:, 3].astype(np.uint16) << 8)
    idx = np.unpackbits(b[:, 4:8], axis=1, bitorder='little').reshape(-1, 16, 2)
    i3 = (idx[..., 0] & idx[..., 1]).any(1)
    return not np.any((c0 <= c1) & i3)


def mip_count(w, h):
    return int(np.floor(np.log2(max(w, h)))) + 1


def encode(rgba, out, kind, alpha):
    """kind 'BC7' (DXGI 98 UNORM) or 'BC1'. alpha False -> A must stay 255 on every mip."""
    h, w = rgba.shape[:2]
    png = out[:-4] + '.png'
    Image.fromarray(rgba, 'RGBA').save(png)
    args = [NVCOMPRESS, '-silent', '-bc7' if kind == 'BC7' else '-bc1', '-no-mip-gamma-correct', '-max-mip-count', str(mip_count(w, h))]
    if not alpha: args.append('-noalpha')
    subprocess.run(args + [png, out], check=True, capture_output=True)
    dds = bytearray(open(out, 'rb').read())
    if kind == 'BC7':
        assert dds[84:88] == b'DX10'
        if struct.unpack_from('<I', dds, 128)[0] == 99: struct.pack_into('<I', dds, 128, 98)
        assert struct.unpack_from('<I', dds, 128)[0] == 98
        from ptde_spec import bc7_levels
        worst = 0
        for lv, lw, lh, one in bc7_levels(bytes(dds)):
            dec = decode(one)
            if not alpha: worst = max(worst, int(255 - dec[..., 3].min()))
            if lv == 0: err = np.abs(dec.astype(np.int16) - rgba.astype(np.int16)).mean((0, 1))
        if worst: raise RuntimeError('%s alpha drift %d' % (out, worst))
    else:
        assert dds[84:88] == b'DXT1', dds[84:88]
        if not bc1_alpha_ok(bytes(dds)): raise RuntimeError('%s BC1 punch-through alpha' % out)
        err = np.abs(decode(bytes(dds)).astype(np.int16) - rgba.astype(np.int16)).mean((0, 1))
    assert dds_wh(bytes(dds)) == (w, h) and dds_mips(bytes(dds)) == mip_count(w, h)
    open(out, 'wb').write(dds); os.remove(png)
    return bytes(dds), [round(float(x), 2) for x in err]


def up(ch, w, h):
    return np.asarray(Image.fromarray(ch).resize((w, h), Image.BICUBIC), np.float32) / 255


def ptde_aligned(pt, alb, sn, A):
    """PTDE spec grey at albedo size, only if the PTDE albedo correlates with ours (same UV layout)."""
    if sn not in pt or alb not in pt:
        return None, None
    h, w = A.shape[:2]
    try:
        pa = np.asarray(Image.fromarray(decode(pt[alb])[..., :3]).convert('L').resize((w, h), Image.BILINEAR), np.float32)
        ps = decode(pt[sn])
    except Exception:
        return None, None
    da = A[..., :3].astype(np.float32).mean(-1)
    c = float(np.corrcoef(pa[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ctl = float(np.corrcoef(np.roll(pa, w // 8, 1)[::4, ::4].ravel(), da[::4, ::4].ravel())[0, 1])
    ok = (c >= 0.55 and c - ctl >= 0.15) or (c >= 0.35 and c - ctl >= 0.25)
    if not ok:
        return None, [round(c, 3), round(ctl, 3)]
    g = np.asarray(Image.fromarray(ps[..., :3].mean(-1).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255
    return g, [round(c, 3), round(ctl, 3)]


# ------------------------------------------------------------------ packed spec
def build_packed(stem, sn, binders, A, Sd, pt, ov, kind='BC7'):
    h, w = A.shape[:2]
    Rq, Gq, Bq = (up(Sd[..., i], w, h) for i in range(3))
    P, corr = ptde_aligned(pt, binders[0]['dif'], sn, A)
    Sat, Val = sat_val(A[..., :3].astype(np.float32) / 255)
    Sat_s = ND.uniform_filter(Sat, 5); Val_s = ND.uniform_filter(Val, 5)
    G = np.zeros((h, w), np.float32); bd = np.zeros((h, w), np.float32); tag = np.zeros((h, w), bool)
    okm = np.zeros((h, w), bool); hi = np.zeros((h, w), bool); covered = np.zeros((h, w), bool)
    strip = np.zeros((h, w), bool)
    Pmed = np.full((h, w), -1.0, np.float32)            # per-island PTDE median (roughness push)
    isl, flags = [], collections.Counter()
    # texture-wide PTDE reference: median PTDE over grey QLOC-metal texels
    pref = None
    if P is not None:
        z = (Gq >= .5) & (Sat_s < 0.25)
        if z.sum() > 200: pref = float(np.median(P[z]))
    order = sorted(binders, key=lambda b: spc(b['mtd']) < METAL_OK)        # metal-capable first on overlaps
    masks = {}
    for b in order:
        key = (b['flver'], b['mat'])
        if key in masks: continue
        mm = mat_mask(b['fl'], b['mat'], w, h); masks[key] = mm
        new = mm & ~covered; covered |= mm
        mtd = b['mtd']; ok = spc(mtd) >= METAL_OK
        bd[new] = b_diel(mtd, bool(SKIN_TEX.search(sn))); okm[new] = ok; tag[new] = MP.params(mtd)['tagged']
        if ok: G[new] = Gq[new]
        lab, n = ND.label(mm)
        sizes = ND.sum(np.ones(mm.shape), lab, range(1, n + 1)) if n else []
        keep = [k + 1 for k in range(n) if sizes[k] >= 0.0005 * h * w]
        for iid, k in enumerate(keep):
            z = (lab == k) & new
            if not z.any(): continue
            ikey = 'm%di%d' % (b['mat'], iid)
            gm = float((Gq[z] >= .5).mean()); sm = float(np.median(Sat_s[z]))
            pm = None if P is None else float(np.median(P[z]))
            if pm is not None: Pmed[z] = pm
            d = ov.get(ikey)
            rec = dict(key=ikey, flver=b['flver'], mtd=mtd, area=round(float(z.mean()), 4), g_metal=round(gm, 3),
                       sat=round(sm, 3), ptde=None if pm is None else round(pm, 3), flags=[])
            if ok:
                if d == 'metal':
                    G[z] = 1.0
                elif d == 'strip':
                    G[z] = 0.0; strip |= z
                elif d != 'keep' and gm >= .3 and cls_of(mtd) != 'metal':
                    # leather-named but metal-capable MTD (C_DullLeather 1.2, C_Wet...). QLOC floods metal over hair,
                    # flesh, cloth, paint (user-approved 2026-11-23, "flood rule"): metal survives only where it looks
                    # like metal - grey albedo (steel, horn blades) or PTDE bright (gold, trim). Rest -> non-metal;
                    # an island keeping < KEEP_MIN of its metal is cleared whole.
                    cand = z & (Gq >= G_SOFT)
                    # rule 4: PTDE-bright alone is not metal (wet flesh, glossy hair) -> PTDE only rescues gold on a
                    # lit albedo; near-black texels have no reliable saturation
                    keep = cand & (Sat_s < SAT_STEEL) & (Val_s > VAL_MIN)
                    if P is not None:
                        keep |= cand & (P > PTDE_GOLD) & (Val_s > 0.3)
                    if ov.get('_flood') == 'strip': keep[:] = False      # organic creature: no metal anywhere
                    keep = ND.binary_opening(keep, iterations=2)
                    lk, nk = ND.label(keep)
                    if nk:                                  # drop leftover specks; real metal parts are blobs
                        sk = ND.sum(np.ones(keep.shape), lk, range(1, nk + 1))
                        keep = np.isin(lk, [j + 1 for j in range(nk) if sk[j] >= max(64, KEEP_BLOB * z.sum())])
                    c = cand & ~keep
                    G[c] = 0.0; strip |= c
                    sf = float(c.sum() / max(1, cand.sum()))
                    rec['stripped'] = round(sf, 3)
                    if sf >= .1: rec['flags'].append('strip')
                    if .2 <= sf <= .8: rec['flags'].append('strip_partial')
                    if P is None and sf >= .1: rec['flags'].append('strip_noptde')
                elif d != 'keep' and cls_of(mtd) == 'metal' and gm >= .3 and P is not None and pref:
                    # metal-named mesh: QLOC G kept (gold/brass is saturated metal); suspicious texels only flagged
                    c = z & (Gq >= .5) & (Sat_s > SAT_FLOOD) & (P < PTDE_DARK * pref)
                    c = ND.binary_opening(c, iterations=2)
                    sf = float(c.sum() / max(1, (z & (Gq >= .5)).sum()))
                    rec['suspect'] = round(sf, 3)
                    if sf >= .25: rec['flags'].append('metal_suspect')
                if cls_of(mtd) == 'metal' and gm < .3 and sm < 0.22 and d is None:
                    rec['flags'].append('g0_grey_on_metal')       # QLOC dielectric on a metal mesh (Chain-armor case)
            else:
                cand = z & (Gq >= .5) & (Sat_s < 0.3)
                if P is not None and pm is not None:
                    cand &= P >= 1.2 * pm
                if d == 'metal': cand = z.copy()
                cand = ND.binary_opening(cand, iterations=1)
                hi |= cand
                if gm >= .5: rec['flags'].append('gate0_qloc_metal')
                rec['hi_px'] = int(cand.sum())
            isl.append(rec)
            for f in rec['flags']: flags[f] += 1
    # no-PTDE structure: QLOC roughness
    diel = G < 0.5
    if P is not None:
        t = np.clip(P / PTDE_REF, 0.05, 1.5)
    else:
        sm1 = 1 - Rq
        med = float(np.median(sm1[covered & diel])) if (covered & diel).any() else 0.5
        t = np.clip(sm1 / max(med, 1e-3), 0.3, 1.5)
        flags['no_ptde'] += 1
    bd = np.minimum(bd * t, 1.0)
    R = Rq.copy()
    if P is not None:
        push = diel & ~hi & (Pmed > 0) & (P < ROUGH_PUSH_REL * Pmed)
        R = np.where(push, R + (ROUGH_MAX - R) * np.clip(1 - P / PTDE_REF, 0, 1), R)
    # high-reflectance dielectric on gate-0 texels
    hb = np.zeros((h, w), np.float32)
    for b in binders:
        mm = masks[(b['flver'], b['mat'])]
        hb[mm & hi] = min(1.0, HI_F0 / (0.2 * spc(b['mtd'])))
    bd = np.where(hi, hb, bd); R = np.where(hi, np.minimum(R, HI_R), R)
    bm = np.where(tag, P if P is not None else NEUTRAL, bd)
    B = G * bm + (1 - G) * bd
    if kind == 'BC1':
        B = ND.gaussian_filter(B, BC1_B_BLUR)
    if covered.any():
        idx = ND.distance_transform_edt(~covered, return_distances=False, return_indices=True)
        R, G, B = (a[idx[0], idx[1]] for a in (R, G, B))
    rgba = (np.clip(np.stack([R, G, B, np.ones_like(R)], -1), 0, 1) * 255 + .5).astype(np.uint8)
    old_f0 = Bq * 0.2  # info only
    st = dict(ptde=P is not None, ptde_corr=corr, ptde_ref=pref, metal_old=round(float((Gq >= .5)[covered].mean()), 3) if covered.any() else None,
              metal_new=round(float((G >= .5)[covered].mean()), 3) if covered.any() else None,
              strip_frac=round(float(strip[covered].mean()), 4) if covered.any() else 0, hi_frac=round(float(hi.mean()), 4),
              B_old=round(float(np.median(Bq[covered])), 3) if covered.any() else None,
              B_new_diel=round(float(np.median(B[covered & diel])), 3) if (covered & diel).any() else None,
              islands=isl, flags=dict(flags))
    return rgba, st, dict(Gq=Gq, Rq=Rq, Bq=Bq, strip=strip, hi=hi, masks=masks)


def synth_from_grey(binders, A, Sd, pt, sn):
    """A grey PTDE-style spec sitting on packed MTDs (o0110 pattern, c5300). Make a QLOC-like packed source at
    the spec's size: G = metal on grey albedo for Metal-named binders, PTDE-bright grey details elsewhere;
    R from the PTDE gloss (bright = smoother); B neutral 8/255. build_packed then applies the normal rules."""
    h, w = Sd.shape[:2]
    Ad = np.asarray(Image.fromarray(A[..., :3]).resize((w, h), Image.BOX))
    Sat, _ = sat_val(Ad.astype(np.float32) / 255); Sat = ND.uniform_filter(Sat, 5)
    P = Sd[..., :3].astype(np.float32).mean(-1) / 255
    G = np.zeros((h, w), np.float32); isM = np.zeros((h, w), bool)
    for b in binders:
        mm = mat_mask(b['fl'], b['mat'], w, h)
        if cls_of(b['mtd']) == 'metal':             # metal mesh = metal, minus PTDE-dark grime
            isM |= mm; pm = float(np.median(P[mm])) if mm.any() else 0
            G[mm & ~ND.binary_opening(P < 0.3 * pm, iterations=1)] = 1.0
        # leather-named binders: no metal (teeth, rings on a face are not metal; rule 4)
    med = float(np.median(P))
    base = np.where(G > .5, 0.45, 0.80)
    R = np.clip(base - (P - med) * 1.5, 0.25, 0.95)
    out = np.stack([R, G, np.full_like(R, 8 / 255), np.ones_like(R)], -1)
    return (out * 255 + .5).astype(np.uint8)


# ------------------------------------------------------------------ normals
def build_normal(A, dds0):
    H, W = A.shape[:2]
    w, h = dds_wh(dds0)
    if dds0[84:88] == b'DX10':
        if struct.unpack_from('<I', dds0, 128)[0] != 83: return None, dict(skip='dxgi %d' % struct.unpack_from('<I', dds0, 128)[0])
        HL = 148
    elif dds0[84:88] == b'ATI2':
        HL = 128
    else:
        return None, dict(skip='format %r' % dds0[84:88])
    if (w * 2, h * 2) != (W, H):
        return None, dict(skip='size %dx%d vs albedo %dx%d' % (w, h, W, H))
    x8, y8 = bc5.bc5_decode(dds0[HL:HL + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
    nx = (x8.astype(np.float32) - 127.5) / 127.5; ny = (y8.astype(np.float32) - 127.5) / 127.5
    L = ((A[..., :3].astype(np.float32) / 255) ** 2.2) @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    Ll = np.asarray(Image.fromarray(L).resize((w, h), Image.BOX), np.float32)
    band = lambda x, a, b: ND.gaussian_filter(x, a) - ND.gaussian_filter(x, b)
    grad = lambda x: (np.gradient(x, axis=1), np.gradient(x, axis=0))
    lb = band(Ll, 0.6, 1.6); gx, gy = grad(lb)
    fit = {}
    for nm, nb, g in (('x', band(nx, .6, 1.6), gx), ('y', band(ny, .6, 1.6), gy)):
        k = float((nb * g).mean() / max(float((g * g).mean()), 1e-12))
        c = float(np.corrcoef(nb.ravel(), g.ravel())[0, 1]) if g.std() > 0 and nb.std() > 0 else 0.0
        fit[nm] = (k, c)
    st = dict(fit={k: [round(v[0], 3), round(v[1], 3)] for k, v in fit.items()})
    if min(abs(fit['x'][1]), abs(fit['y'][1])) < NRM_MIN_CORR:
        st['skip'] = 'gate: albedo does not predict relief (corr %.2f/%.2f)' % (fit['x'][1], fit['y'][1])
        return None, st
    upx = np.asarray(Image.fromarray(nx).resize((W, H), Image.BICUBIC), np.float32)
    upy = np.asarray(Image.fromarray(ny).resize((W, H), Image.BICUBIC), np.float32)
    tx, ty = grad(L - ND.gaussian_filter(L, 1.0))
    dx = np.clip(NRM_STRENGTH * fit['x'][0] * 2 * tx, -NRM_CAP, NRM_CAP)
    dy = np.clip(NRM_STRENGTH * fit['y'][0] * 2 * ty, -NRM_CAP, NRM_CAP)
    X, Y = upx + dx, upy + dy
    r = np.sqrt(X * X + Y * Y); s = np.where(r > 0.98, 0.98 / np.maximum(r, 1e-6), 1); X, Y = X * s, Y * s
    st['detail_rms'] = round(float(np.sqrt((dx ** 2 + dy ** 2).mean())), 4)
    nm_ = dds_mips(dds0) + 1
    blobs, lx, ly = [], X, Y
    for lv, (mw, mh) in enumerate(bc5.mip_sizes(W, H, nm_)):
        if lv:
            lx = lx[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3)) if lx.shape[0] >= 2 and lx.shape[1] >= 2 else lx[:mh, :mw]
            ly = ly[:mh * 2, :mw * 2].reshape(mh, 2, mw, 2).mean((1, 3)) if ly.shape[0] >= 2 and ly.shape[1] >= 2 else ly[:mh, :mw]
        blobs.append(bc5.bc5_encode(np.clip(lx * 127.5 + 127.5, 0, 255), np.clip(ly * 127.5 + 127.5, 0, 255)))
    hdr = bytearray(dds0[:HL])
    struct.pack_into('<II', hdr, 12, H, W); struct.pack_into('<I', hdr, 20, len(blobs[0])); struct.pack_into('<I', hdr, 28, nm_)
    return bytes(hdr) + b''.join(blobs), st


def ptde_normal_check(pt, nn, dds0):
    """corr of QLOC normal x/y vs PTDE normal R/G at the smaller size (negative = flipped relief)."""
    if nn not in pt: return None
    try:
        q = decode(dds0) if dds0[84:88] != b'DX10' or struct.unpack_from('<I', dds0, 128)[0] != 83 else None
        if q is None:
            w, h = dds_wh(dds0)
            x8, y8 = bc5.bc5_decode(dds0[148:148 + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
            q = np.stack([x8, y8], -1)
        p = decode(pt[nn])
    except Exception as e:
        return dict(err=repr(e)[:80])
    h, w = min(q.shape[0], p.shape[0]), min(q.shape[1], p.shape[1])
    rs = lambda a: np.asarray(Image.fromarray(a.astype(np.uint8)).resize((w, h), Image.BILINEAR), np.float32)
    out = {}
    for i, c in enumerate('xy'):
        a = rs(q[..., i]); b = rs(p[..., i])
        a = a - ND.gaussian_filter(a, 8); b = b - ND.gaussian_filter(b, 8)     # relief, not the flat bias
        out[c] = round(float(np.corrcoef(a.ravel(), b.ravel())[0, 1]), 3) if a.std() > 0 and b.std() > 0 else None
    return out


# ------------------------------------------------------------------ preview
def preview(path, title, A, old, rgba, aux, isl_flags):
    h, w = A.shape[:2]; size = 384; sz = (size, max(1, int(h * size / w)))
    flag_m = np.zeros((h, w), bool)
    for (fv, mi), mm in aux['masks'].items():
        lab, n = ND.label(mm)
        sizes = ND.sum(np.ones(mm.shape), lab, range(1, n + 1)) if n else []
        keep = [k + 1 for k in range(n) if sizes[k] >= 0.0005 * h * w]
        for iid, k in enumerate(keep):
            if isl_flags.get(('m%di%d' % (mi, iid), fv)):
                flag_m |= lab == k
    edge = flag_m & ~ND.binary_erosion(flag_m, iterations=max(1, w // 256))
    alb = A[..., :3].copy(); alb[edge] = (255, 0, 255)
    tiles = [alb, old[..., 1], rgba[..., 1], old[..., 2], rgba[..., 2], old[..., 0], rgba[..., 0]]
    o = Image.new('RGB', (size * 7, sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s   albedo(magenta=flagged) | G old | G new | B old | B new | R old | R new' % title, fill=(255, 255, 0))
    for i, t in enumerate(tiles):
        o.paste(Image.fromarray(t).convert('RGB').resize(sz), (i * size, 14))
    o.save(path)


# ------------------------------------------------------------------ per chr
def binders_of(flvers, texs):
    low = {n.lower(): n for n in texs}
    out = collections.defaultdict(list)
    for fname, d in flvers:
        try:
            fl = F.Flver(d)
        except Exception:
            continue
        for mi, m in enumerate(mat_textures(fl)):
            sn = low.get((m.get('g_Specular') or '').lower())
            if not sn: continue
            out[sn].append(dict(flver=fname, fl=fl, mat=mi, mtd=fl.materials[mi]['mtd'].replace(S.SEP, '/').split('/')[-1],
                                dif=low.get((m.get('g_Diffuse') or '').lower()), nrm=low.get((m.get('g_Bumpmap') or '').lower())))
    return out


def do_chr(args):
    stem, encode_on, ovr = args
    try:
        return _do_chr(stem, encode_on, ovr)
    except Exception as e:
        return dict(stem=stem, error=traceback.format_exc()[-1500:])


def _do_chr(stem, encode_on, ovr):
    texs, flvers = load_chr(stem, src=True)            # originals, not this lane's installed output
    pt = ptde_chr(stem)
    res = dict(stem=stem, spec={}, normal={})
    sd = os.path.join(SPEC_OUT, stem); nd = os.path.join(NRM_OUT, stem); shd = os.path.join(SHEETS, stem)
    for sn, bs in sorted(binders_of(flvers, texs).items()):
        ov = ovr.get('%s/%s' % (stem, sn), {})
        mtds = sorted({b['mtd'] for b in bs})
        r = dict(mtds=mtds, binders=len(bs))
        res['spec'][sn] = r
        difs = collections.Counter(b['dif'] for b in bs if b['dif'])
        if not difs:
            r['route'] = 'skip'; r['why'] = 'no albedo'; continue
        alb = difs.most_common(1)[0][0]
        if len(difs) > 1: r['multi_albedo'] = sorted(difs)
        r['albedo'] = alb
        ps = [MP.params(m) for m in mtds]
        bad = [m for m, p in zip(mtds, ps) if SKIP_RE.search(m) or not p['found'] or not p['count_ok'] or p['ghost']]
        if ov.get('_skip'):
            r['route'] = 'skip'; r['why'] = 'override'; continue
        if bad:
            r['route'] = 'skip'; r['why'] = 'mtd ' + ','.join(bad); continue
        wfs = {(p['wf'] if p['has_wf'] else None) for p in ps}
        Sdds = texs[sn]['dds']; Adds = texs[alb]['dds']
        A = decode(Adds); h, w = A.shape[:2]
        sw, sh = dds_wh(Sdds)
        r.update(albedo_size=[w, h], spec_size=[sw, sh], spec_fmt=fam(Sdds), tpf=texs[sn]['format'])
        if sw > w or sh > h:
            r['route'] = 'flag'; r['why'] = 'spec larger than albedo (kept as is)'; continue
        if any(dds_wh(texs[a]['dds']) != (w, h) for a in difs):
            r['route'] = 'flag'; r['why'] = 'albedos of different size share this spec'; continue
        Sd = decode(Sdds)
        grey = float(np.mean((np.abs(Sd[..., 0].astype(int) - Sd[..., 1]) < 10) & (np.abs(Sd[..., 1].astype(int) - Sd[..., 2]) < 10)))
        amin = int(Sd[..., 3].min())
        r.update(grey=round(grey, 3), alpha_min=amin)
        if wfs == {1}:
            r['route'] = 'grey'
            if grey < 0.6:
                r['route'] = 'flag'; r['why'] = 'wf1 MTDs but packed-looking map'; continue
            if (sw, sh) == (w, h):
                r['action'] = 'none (already albedo size)'; continue
            if (w / sw) != (h / sh):
                r['route'] = 'flag'; r['why'] = 'aspect differs'; continue
            kind = fam(Sdds)
            if kind not in ('BC7', 'BC1'):
                r['route'] = 'flag'; r['why'] = 'format ' + kind; continue
            if kind == 'BC1' and amin < 255:
                r['route'] = 'flag'; r['why'] = 'grey BC1 with punch-through alpha'; continue
            rgba = np.stack([(up(Sd[..., i], w, h) * 255 + .5).clip(0, 255).astype(np.uint8) for i in range(4)], -1)
            r['action'] = 'resample x%g (grey, alpha kept)' % (w / sw)
            if encode_on:
                os.makedirs(sd, exist_ok=True)
                dds, err = encode(rgba, os.path.join(sd, sn + '.dds'), kind, alpha=kind == 'BC7')
                r['err'] = err; r['out_fmt'] = kind; r['out_tpf'] = texs[sn]['format']
            continue
        if wfs - {0, None}:
            r['route'] = 'flag'; r['why'] = 'mixed workflow %s' % sorted(map(str, wfs)); continue
        r['route'] = 'packed'
        if amin < 250:
            r['route'] = 'flag'; r['why'] = 'packed MTDs but spec alpha carries data (min %d) - emissive/PTDE-style, untouched' % amin; continue
        if grey > 0.6:
            if not ov.get('_from_ptde'):
                r['route'] = 'flag'; r['why'] = 'packed MTDs but grey (PTDE-style) map'; continue
            Sd = synth_from_grey(bs, A, Sd, pt, sn)
            r['synth_from_ptde'] = True
        all_wf = all(p['has_wf'] for p in ps)
        kind = 'BC7' if fam(Sdds) == 'BC7' or all_wf else 'BC1'
        rgba, st, aux = build_packed(stem, sn, bs, A, Sd, pt, ov, kind)
        r.update(st)
        if fam(Sdds) not in ('BC7', 'BC1'):
            r['route'] = 'flag'; r['why'] = 'format ' + fam(Sdds); continue
        r['out_fmt'] = kind
        r['out_tpf'] = BC7_TPF if kind == 'BC7' else texs[sn]['format']
        old = np.stack([(up(Sd[..., i], w, h) * 255).astype(np.uint8) for i in range(4)], -1)
        os.makedirs(shd, exist_ok=True)
        fl_isl = {(i['key'], i['flver']): bool(i['flags']) for i in st['islands']}
        r['flagged_islands'] = sum(fl_isl.values())
        preview(os.path.join(shd, 'spec_%s.png' % sn), '%s/%s %s->%s %s' % (stem, sn, r['spec_fmt'], kind, ','.join(mtds)), A, old, rgba, aux, fl_isl)
        if encode_on:
            os.makedirs(sd, exist_ok=True)
            dds, err = encode(rgba, os.path.join(sd, sn + '.dds'), kind, alpha=False)
            r['err'] = err
    # normals: per (normal, albedo) where normal is half the albedo
    seen = set()
    for sn, bs in binders_of(flvers, texs).items():
        for b in bs:
            nn, alb = b['nrm'], b['dif']
            if not nn or not alb or nn in seen: continue
            seen.add(nn)
            rr = dict(albedo=alb, mtds=sorted({x['mtd'] for x in bs if x['nrm'] == nn}))
            res['normal'][nn] = rr
            if any(SKIP_RE.search(m) or MP.params(m)['ghost'] for m in rr['mtds']):
                rr['skip'] = 'mtd'; continue
            A = decode(texs[alb]['dds']); dds0 = texs[nn]['dds']
            rr['ptde_check'] = ptde_normal_check(pt, nn, dds0)
            if dds_wh(dds0) == dds_wh(texs[alb]['dds']):
                rr['skip'] = 'same size'; continue
            dds, st = build_normal(A, dds0)
            rr.update(st)
            if dds:
                rr['built'] = True; rr['tpf'] = texs[nn]['format']
                os.makedirs(nd, exist_ok=True)
                open(os.path.join(nd, nn + '.dds'), 'wb').write(dds)
    return res


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--only', nargs='*'); ap.add_argument('--no-encode', action='store_true'); ap.add_argument('--jobs', type=int, default=12)
    a = ap.parse_args()
    MP.all_params()                                     # build the cache once before forking
    ovr = json.load(open(OVR)) if os.path.exists(OVR) else {}
    stems = a.only or chr_stems()
    from multiprocessing import Pool
    repp = os.path.join(CWORK, 'report.json')
    rep = json.load(open(repp)) if os.path.exists(repp) and a.only else {}
    with Pool(a.jobs) as p:
        for r in p.imap_unordered(do_chr, [(s, not a.no_encode, ovr) for s in stems]):
            rep[r['stem']] = r
            if 'error' in r:
                print(r['stem'], 'ERROR', r['error'][-400:]); continue
            c = collections.Counter(v.get('route') for v in r['spec'].values())
            nb = sum(1 for v in r['normal'].values() if v.get('built'))
            print(r['stem'], dict(c), 'normals built', nb, flush=True)
    tmp = repp + '.tmp'; json.dump(rep, open(tmp, 'w'), indent=1); os.replace(tmp, repp)
