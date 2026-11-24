"""Ornstein & Smough gold: PTDE-like contrast (2026-11-24, main-session request). STAGE ONLY -> staged_os/.

1. Ornstein albedo back to vanilla QLOC brightness (sk_bright method). chr_albedo_fix (11-23) re-gained the same pictures (x0.78 boss, per-channel on LG_F + parts spear,
   boss picture copied into parts _9470, spear copies x0.69 / x1.34). Gaining back to the pre-fix reference
   (chr_albedo_fix/backup) is therefore the pre-fix texture itself; we restore those bytes (no second lossy encode):
     c5270_<T>                          <- backup chr c5270_<T>          (T = HD/BD_1/BD_2/AM/LG_M _9470, WP_A_1102)
     parts <T> (every *_9470* file)     <- backup chr c5270_<T>          (same picture as the boss, as the fix set it)
     parts LG_F_9470_LG_M_9470, WP_A_1102 <- their own backup parts copies
   c5271 was never touched by the fix (its albedos == pre-fix c5270) -> unchanged.
2. Gold highlight contrast on Ornstein (c5270, c5271: armor + spear) and Smough (c2360: body, legs, hammer WP_A_0652;
   NOT c5280, which is Quelaag). Specs are regenerated from the pre-lane originals with the chr pipeline
   (chr_build.build_packed: G/B exactly as decided), then on METAL texels (G >= .5) roughness is remapped per texel
   from the PTDE spec structure: PTDE-bright raised/clean metal -> R_GLOSS, PTDE-dark cavities/grime -> R_ROUGH,
   plus the live roughness micro-detail. No PTDE alignment -> albedo luminance + cavity proxy.
3. Previews sheets/os/: albedo | G | R before/after and a GGX one-light render before/after (shader F0 formula).
4. staged_os/{chr,parts}/ + staged_os/manifest.json (LIST of {staged, live, live_md5, staged_md5}), byte-verified.

    py -3 os_build.py
"""
import sys, os, json, struct, tempfile, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *
from chr_common import _tpf_replace
import chr_build as CB
import mtd_params as MP
from scipy import ndimage as ND
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch', 'heightgen'))
import bc5

ALB_FIX = os.path.join(HERE, '..', 'chr_albedo_fix', 'backup')
STAGE = os.path.join(HERE, 'staged_os'); SHEETS = os.path.join(HERE, 'sheets', 'os'); OWORK = os.path.join(WORK, 'os')
ORN = ['HD_A_9470', 'BD_A_9470_1', 'BD_A_9470_2', 'AM_A_9470', 'LG_M_9470']
GOLD = {'c5270': None, 'c5271': None, 'c2360': None}        # all packed specs of these chr whose binders include metal
R_GLOSS, R_ROUGH = 0.22, 0.70
P_LO, P_HI = 15, 80          # PTDE percentiles over the texture's metal texels -> rough .. gloss
GAMMA = 0.7
DETAIL = 0.5                 # live roughness high-pass kept


def tex_of_bnd(path):
    """name -> (format, dds) for a partsbnd / chrbnd(+bdt next to it)."""
    out = {}
    ents = S.bnd3_read(O.dcx_read(open(path, 'rb').read())[1])
    for e in ents:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d): out[t['name']] = (t['format'], t['dds'])
        elif d[:4] == b'BHF3':
            bd = open(path.replace('.chrbnd.dcx', '.chrtpfbdt'), 'rb').read()
            for x in bhf3_entries(d):
                for t in S.tpf_read(S.maybe_dcx(bd[x['off']:x['off'] + x['size']])): out[t['name']] = (t['format'], t['dds'])
    return out


# ------------------------------------------------------------------ 1. albedo
def albedo_plan():
    bchr = tex_of_bnd(os.path.join(ALB_FIX, 'chr', 'c5270.chrbnd.dcx'))
    chr_rep = {'c5270_' + t: bchr['c5270_' + t] for t in ORN + ['WP_A_1102']}
    parts_rep = {t: bchr['c5270_' + t] for t in ORN}
    for f, n in (('LG_F_9470', 'LG_F_9470_LG_M_9470'), ('WP_A_1102', 'WP_A_1102')):
        parts_rep[n] = tex_of_bnd(os.path.join(ALB_FIX, 'parts', f + '.partsbnd.dcx'))[n]
    # main-session decision 2026-11-24: boss spears (c5270 + c5271 WP_A_1102) sit at the vanilla PLAYER spear level
    # (restored parts WP_A_1102, ~131 mean) - sk_bright-style per-channel gain on the current (QLOC) picture
    sys.path.insert(0, os.path.join(HERE, '..', 'chr_albedo_fix'))
    import chr_albedo_fix as CAF
    tmp = tempfile.mkdtemp()
    ref = parts_rep['WP_A_1102'][1]
    f0, d0 = chr_rep['c5270_WP_A_1102']
    chr_rep['c5270_WP_A_1102'] = (f0, CAF.scale_to(d0, ref, 'c5270_WP_A_1102', tmp))
    live71, _ = load_chr('c5271')
    s71 = {'c5271_WP_A_1102': (live71['c5271_WP_A_1102']['format'],
                               CAF.scale_to(live71['c5271_WP_A_1102']['dds'], ref, 'c5271_WP_A_1102', tmp))}
    print(chr(10).join(CAF.REPORT))
    return chr_rep, parts_rep, s71


# ------------------------------------------------------------------ 2. roughness
def remap_rough(rgba, P, A):
    """rgba uint8 (albedo size). P = aligned PTDE grey or None. Metal texels only."""
    R = rgba[..., 0].astype(np.float32) / 255; G = rgba[..., 1].astype(np.float32) / 255
    met = G >= 0.5
    if met.sum() < 100:
        return rgba, dict(metal_px=int(met.sum()))
    if P is not None:
        sig = ND.gaussian_filter(P, 0.7); src = 'ptde'
    else:
        L = (A[..., :3].astype(np.float32) / 255) @ np.array([0.2126, 0.7152, 0.0722], np.float32)
        cav = L - ND.gaussian_filter(L, 8)
        rk = lambda x: (np.argsort(np.argsort(x[met])) / max(1, met.sum() - 1)).astype(np.float32)
        sig = np.zeros_like(L); sig[met] = 0.6 * rk(L) + 0.4 * rk(cav); src = 'albedo proxy'
    lo, hi = np.percentile(sig[met], [P_LO, P_HI])
    t = np.clip((sig - lo) / max(hi - lo, 1e-4), 0, 1) ** GAMMA
    # ceiling follows the texture's own rough end, so an already-glossy item (the spear) isn't dulled
    p90 = float(np.percentile(R[met], 90))
    # already-glossy metal (live median < .35, i.e. the spear): rough end = live p90, so the median doesn't rise
    r_rough = p90 if np.median(R[met]) < 0.35 else float(np.clip(p90 + 0.12, 0.45, R_ROUGH))
    Rm = r_rough + (R_GLOSS - r_rough) * t
    Rn = np.clip(Rm + DETAIL * (R - ND.gaussian_filter(R, 3)), 0.12, 0.95)
    # soft edge so metal/dielectric borders don't step
    w = ND.gaussian_filter(met.astype(np.float32), 1.0)
    Rf = w * Rn + (1 - w) * R
    if np.median(R[met]) < 0.35:      # glossy item: never duller than live at the median
        Rf = np.clip(Rf - w * max(0.0, float(np.median(Rf[met]) - np.median(R[met]))), 0.12, 0.95)
    out = rgba.copy(); out[..., 0] = (np.clip(Rf, 0, 1) * 255 + .5).astype(np.uint8)
    return out, dict(src=src, metal_px=int(met.sum()), r_rough=round(r_rough, 3), p_lo=round(float(lo), 4), p_hi=round(float(hi), 4),
                     R_metal_before=round(float(np.median(R[met])), 3), R_metal_after=round(float(np.median(Rf[met])), 3),
                     R_p10_after=round(float(np.percentile(Rf[met], 10)), 3), R_p90_after=round(float(np.percentile(Rf[met], 90)), 3),
                     R_p10_before=round(float(np.percentile(R[met], 10)), 3), at_gloss=round(float((Rf[met] < R_GLOSS + .03).mean()), 3), at_rough=round(float((Rf[met] > r_rough - .03).mean()), 3), R_p90_before=round(float(np.percentile(R[met], 90)), 3))


# ------------------------------------------------------------------ Smough plate = metal (user decision 2026-11-24)
SMOUGH = 'c2360'          # NOT c5280 (Quelaag); c5281 does not exist


def smough_metal(sn, rgba, A, G_live):
    """All gold/iron plate -> G=255. Albedo only draws the boundary of the non-plate parts: on c2360 those are the
    black soft leather/cloth wraps on the legs map (no skin/face/fur/hair on any Smough map; the body 'face' is a
    relief on the breastplate). cloth = desaturated albedo, closed/filled, components >= 0.3% of the map with median value < .30."""
    a = A[..., :3].astype(np.float32) / 255
    V = a.max(-1); Sat = (V - a.min(-1)) / np.maximum(V, 1e-4)
    cand = (Sat < 0.22) & (V < 0.55)
    cand = ND.binary_closing(cand, iterations=6)
    cand = ND.binary_fill_holes(cand)
    cand = ND.binary_opening(cand, iterations=4)
    lab, n = ND.label(cand)
    cloth = np.zeros_like(cand)
    for i in range(1, n + 1):
        c = lab == i
        # big, dark components only (gold is saturated; the iron grating strip is lighter and small)
        ys, xs = np.nonzero(c)
        hh, ww = np.ptp(ys) + 1, np.ptp(xs) + 1
        strip = max(hh, ww) / max(1, min(hh, ww)) > 5          # long thin iron strap / grating = hardware, metal
        if c.sum() >= 0.003 * c.size and float(np.median(V[c])) < 0.30 and not strip:
            cloth |= c
    cloth = ND.binary_fill_holes(ND.binary_closing(cloth, iterations=3))
    if not sn.startswith('c2360_LG'):
        cloth[:] = False                      # body + hammer: plate only
    q = G_live < 128                          # QLOC's own non-metal islands, for the report
    iou = float((cloth & q).sum() / max(1, (cloth | q).sum()))
    Gf = np.where(cloth, 0.0, 1.0).astype(np.float32)
    Gf = ND.gaussian_filter(Gf, 0.7)
    out = rgba.copy(); out[..., 1] = (Gf * 255 + .5).astype(np.uint8)
    return out, cloth, dict(metal_frac_before=round(float((rgba[..., 1] >= 128).mean()), 3),
                            G_mean_before=round(float(rgba[..., 1].mean() / 255), 3),
                            metal_frac_after=round(float((out[..., 1] >= 128).mean()), 3),
                            cloth_frac=round(float(cloth.mean()), 3), cloth_iou_vs_qloc=round(iou, 3))


def mask_sheet(path, title, A, cloth, G0, G1):
    size = 420; h, w = A.shape[:2]; sz = (size, max(1, int(h * size / w)))
    ov = A[..., :3].astype(np.float32).copy()
    ov[~cloth] = ov[~cloth] * 0.55 + np.array([255, 200, 40]) * 0.45
    ov[cloth] = ov[cloth] * 0.55 + np.array([40, 120, 255]) * 0.45
    tiles = [A[..., :3], ov.astype(np.uint8), G0, G1]
    o = Image.new('RGB', (size * 4, sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s   albedo | mask (gold = metal plate, blue = cloth/leather) | G before | G after' % title, fill=(255, 255, 0))
    for i, t in enumerate(tiles):
        o.paste(Image.fromarray(t).convert('RGB').resize(sz, Image.BILINEAR), (i * size, 14))
    o.save(path)


# ------------------------------------------------------------------ render
def normal_xy(dds, W, H):
    w, h = CB.dds_wh(dds)
    hl = 148 if dds[84:88] == b'DX10' else 128
    x8, y8 = bc5.bc5_decode(dds[hl:hl + ((w + 3) // 4) * ((h + 3) // 4) * 16], w, h)
    rs = lambda a: np.asarray(Image.fromarray(a.astype(np.float32)).resize((W, H), Image.BILINEAR), np.float32)
    return rs((x8 - 127.5) / 127.5), rs((y8 - 127.5) / 127.5)


def render(A, spec, nx, ny, mtd):
    """texture-space GGX, one key light + small ambient. F0 = lerp(B*.2*SpcPow, (alb*lerp(DifPow,SpcPow,G))^2.2, G);
    metal diffuse cut (MetalDiffuse P=1)."""
    p = MP.params(mtd); sp = p['spc_pow'] or 1.0; dp = p['dif_pow'] or 0.5
    alb = A[..., :3].astype(np.float32) / 255
    R, G, B = (spec[..., i].astype(np.float32) / 255 for i in range(3))
    nz = np.sqrt(np.clip(1 - nx * nx - ny * ny, 0, 1)); N = np.stack([nx, ny, nz], -1)
    Ld = np.array([-0.22, -0.28, 0.93], np.float32); Ld /= np.linalg.norm(Ld); V = np.array([0, 0, 1], np.float32)
    Hh = Ld + V; Hh /= np.linalg.norm(Hh)
    NL = np.clip(N @ Ld, 0, 1); NV = np.clip(N @ V, 1e-3, 1); NH = np.clip(N @ Hh, 0, 1); VH = float(np.clip(V @ Hh, 0, 1))
    a = np.clip(R, 0.05, 1) ** 2; a2 = a * a
    D = a2 / (np.pi * (NH * NH * (a2 - 1) + 1) ** 2)
    k = a / 2; Gs = (NL / (NL * (1 - k) + k)) * (NV / (NV * (1 - k) + k))
    f0d = B * 0.2 * sp
    f0m = (alb * (dp + (sp - dp) * G[..., None])) ** 2.2
    F0 = f0d[..., None] * (1 - G[..., None]) + f0m * G[..., None]
    Fr = F0 + (1 - F0) * (1 - VH) ** 5
    spec_t = (D * Gs / (4 * NV + 1e-4))[..., None] * Fr
    diff = (alb ** 2.2) * dp * (1 - G[..., None]) / np.pi
    col = 5.0 * (diff + spec_t) * NL[..., None] + 0.08 * (alb ** 2.2) * dp + 0.05 * F0
    col = col / (1 + col)
    return (np.clip(col, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)


def sheet(path, title, A0, A1, s0, s1, r0, r1):
    size = 320
    h, w = A1.shape[:2]; sz = (size, max(1, int(h * size / w)))
    tiles = [A0[..., :3], A1[..., :3], s1[..., 1], s0[..., 0], s1[..., 0], r0, r1]
    o = Image.new('RGB', (size * len(tiles), sz[1] + 14)); d = ImageDraw.Draw(o)
    d.text((2, 1), '%s   albedo before | albedo after | G | R before | R after | lit before | lit after' % title, fill=(255, 255, 0))
    for i, t in enumerate(tiles):
        o.paste(Image.fromarray(t).convert('RGB').resize(sz, Image.BILINEAR), (i * size, 14))
    o.save(path)
    # full-res crop of the lit render (centre of the densest metal) for contrast
    cy, cx = h // 2, w // 2; c = 384
    sl = (slice(max(0, cy - c // 2), cy + c // 2), slice(max(0, cx - c // 2), cx + c // 2))
    Image.fromarray(np.concatenate([r0[sl], r1[sl]], 1)).save(path.replace('.png', '_crop.png'))


# ------------------------------------------------------------------ main
def main():
    os.makedirs(SHEETS, exist_ok=True); os.makedirs(OWORK, exist_ok=True)
    if os.path.exists(STAGE): shutil.rmtree(STAGE)
    chr_alb, parts_alb, alb71 = albedo_plan()
    ovr = json.load(open(CB.OVR)) if os.path.exists(CB.OVR) else {}
    report = dict(albedo={}, spec={}, notes=[])
    chr_rep = {}
    for stem in GOLD:
        texs_o, flvers = load_chr(stem, src=True)            # pre-lane originals (specs) for the regeneration
        live, _ = load_chr(stem)
        pt = ptde_chr(stem)
        alb_new = dict(chr_alb) if stem == 'c5270' else dict(alb71) if stem == 'c5271' else {}
        rep = {}
        for n, fv in alb_new.items():
            rep[n] = fv
            report['albedo']['chr/%s:%s' % (stem, n)] = dict(before=[round(float(x), 1) for x in decode(live[n]['dds'])[..., :3].reshape(-1, 3).mean(0)],
                                                              after=[round(float(x), 1) for x in decode(fv[1])[..., :3].reshape(-1, 3).mean(0)])
        for sn, bs in sorted(CB.binders_of(flvers, texs_o).items()):
            mt = sorted({b['mtd'] for b in bs})
            if not any(CB.cls_of(m) == 'metal' for m in mt): continue
            alb = collections_mc(bs)
            A_live = decode(live[alb]['dds']); A_new = decode(alb_new[alb][1]) if alb in alb_new else A_live
            Sd = decode(texs_o[sn]['dds'])
            ps = [MP.params(m) for m in mt]
            kind = 'BC7' if CB.fam(texs_o[sn]['dds']) == 'BC7' or all(p['has_wf'] for p in ps) else 'BC1'
            rgba, st, aux = CB.build_packed(stem, sn, bs, A_new, Sd, pt, ovr.get('%s/%s' % (stem, sn), {}), kind)
            s_live = decode(live[sn]['dds'])
            if s_live.shape[:2] != rgba.shape[:2]:
                raise SystemExit('%s/%s: live spec size differs from rebuild' % (stem, sn))
            dG = float(np.abs(s_live[..., 1].astype(int) - rgba[..., 1]).mean())
            P, corr = CB.ptde_aligned(pt, alb, sn, A_new)
            sm = None
            if stem == SMOUGH:
                g0 = rgba[..., 1].copy()
                rgba, cloth, sm = smough_metal(sn, rgba, A_new, s_live[..., 1])
                mask_sheet(os.path.join(SHEETS, '%s_%s_metalmask.png' % (stem, sn)), '%s/%s' % (stem, sn), A_new, cloth, g0, rgba[..., 1])
            new, rs = remap_rough(rgba, P, A_new)
            if sm: rs['smough_mask'] = sm
            rs.update(ptde_corr=corr, G_vs_live_mae=round(dG, 2), kind=kind, mtds=mt)
            out = os.path.join(OWORK, stem, sn + '.dds'); os.makedirs(os.path.dirname(out), exist_ok=True)
            dds, err = CB.encode(new, out, kind, alpha=False)
            rs['err'] = err
            tpf = BC7_TPF if kind == 'BC7' else live[sn]['format']
            rep[sn] = (tpf, dds)
            report['spec']['%s/%s' % (stem, sn)] = rs
            print(stem, sn, json.dumps(rs))
            # previews
            nn = next((b['nrm'] for b in bs if b['nrm'] and b['nrm'] in live), None)
            H, W = A_new.shape[:2]
            nx, ny = normal_xy(live[nn]['dds'], W, H) if nn else (np.zeros((H, W), np.float32),) * 2
            mtd = next(m for m in mt if CB.cls_of(m) == 'metal')
            s1 = decode(dds)
            sheet(os.path.join(SHEETS, '%s_%s.png' % (stem, sn)), '%s/%s (%s, R from %s)' % (stem, sn, mtd, rs['src'] if 'src' in rs else '-'),
                  A_live, A_new, s_live, s1, render(A_live, s_live, nx, ny, mtd), render(A_new, s1, nx, ny, mtd))
        chr_rep[stem] = rep
    # ---- stage chr
    man = []
    for stem, rep in chr_rep.items():
        files, done = rebuild(stem, rep)
        assert sorted(done) == sorted(rep), (stem, set(rep) - set(done))
        verify(stem, files, rep)
        for p, b in files.items():
            rel = os.path.join('chr', os.path.basename(p))
            os.makedirs(os.path.join(STAGE, 'chr'), exist_ok=True)
            open(os.path.join(STAGE, rel), 'wb').write(b)
            man.append(dict(staged=rel.replace('\\', '/'), live='chr/' + os.path.basename(p), live_md5=md5(open(p, 'rb').read()), staged_md5=md5(b)))
    # ---- stage parts (albedo only)
    import glob
    for p in sorted(glob.glob(os.path.join(GAME, 'parts', '*_9470*.partsbnd.dcx')) + [os.path.join(GAME, 'parts', 'WP_A_1102.partsbnd.dcx')]):
        raw = open(p, 'rb').read(); h, d = S.dcx_read(raw); ents = S.bnd3_read(d)
        brep, done = {}, []
        for i, e in enumerate(ents):
            if e['data'][:4] == b'TPF\0':
                nt, hit = _tpf_replace(e['data'], parts_alb)
                if hit: brep[i] = nt; done += hit
        if not brep: continue
        out = S.dcx_write(h, S.bnd3_rebuild(d, brep))
        t0 = tex_of_bnd(p)
        for e0, e1 in zip(ents, S.bnd3_read(S.dcx_read(out)[1])):          # verify
            if e0['data'][:4] != b'TPF\0':
                assert e0['data'] == e1['data'], p; continue
            for t in S.tpf_read(e1['data']):
                if t['name'] in parts_alb: assert (t['format'], t['dds']) == parts_alb[t['name']], (p, t['name'])
                else: assert (t['format'], t['dds']) == t0[t['name']], (p, t['name'])
        for n in done:
            report['albedo']['parts/%s:%s' % (os.path.basename(p), n)] = dict(
                before=[round(float(x), 1) for x in decode(t0[n][1])[..., :3].reshape(-1, 3).mean(0)],
                after=[round(float(x), 1) for x in decode(parts_alb[n][1])[..., :3].reshape(-1, 3).mean(0)])
        rel = 'parts/' + os.path.basename(p)
        os.makedirs(os.path.join(STAGE, 'parts'), exist_ok=True)
        open(os.path.join(STAGE, rel), 'wb').write(out)
        man.append(dict(staged=rel, live=rel, live_md5=md5(raw), staged_md5=md5(out)))
    json.dump(man, open(os.path.join(STAGE, 'manifest.json'), 'w'), indent=1)
    json.dump(report, open(os.path.join(OWORK, 'report.json'), 'w'), indent=1)
    print('staged %d files' % len(man))
    for k, v in report['albedo'].items(): print('albedo', k, v)


def collections_mc(bs):
    import collections
    return collections.Counter(b['dif'] for b in bs if b['dif']).most_common(1)[0][0]


if __name__ == '__main__':
    main()
