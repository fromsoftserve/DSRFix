"""Firelink build: match PTDE's albedo look, push RC4 spec maps back to QLOC's PTDE-derived values, demetal.
Policy (user, 2026-11-22): replicate PTDE's appearance first, stay inside the packed-PBR rules, override RC4.
Writes ONLY under albedo_audit/staging_firelink/ (mirrors game paths). The game folder is only read.

    py -3 firelink_stage.py            plan (dry run)
    py -3 firelink_stage.py --build    encode, repack, verify, write manifest.json

Scope: textures of the materials of the live map/m10_02_00_00 FLVERs (Firelink), every copy of each name in the m10
block's containers (map/m10/m10_000N.tpfbhd/.tpfbdt, map/m10/*.tpf.dcx, map/m10_0x_00_00/*.tpf.dcx).

albedo   every RC4-replaced albedo (live != rc4_backup), plus the QLOC m10_01_side_01 and m10_decal_floor_rubble,
         that departs from PTDE's paired texture (|lin mean ratio - 1| > 5 %, any channel contrast off by > 10 %,
         or |saturation diff| > 0.02). Per-channel affine in sRGB, x' = mu_P + (x - mu_D) * sd_P / sd_D (gain clamped
         0.5..2), stats from mip 0 of both, BOX-downsampled to a common size <= 256 px with alpha-cut texels masked:
         matches PTDE's mean, contrast and per-channel balance (saturation / tint) while RC4's resolution and detail stay.
         Alpha untouched. Applied identically to every mip.
spec     RC4-replaced packed BC1 spec maps whose R or B depart from QLOC's vanilla copy (QLOC converted PTDE's spec to
         packed, so it is the PTDE look inside the packed rules): affine on R (mean and std) and B (mean and std) back
         to QLOC vanilla. G and A untouched.
demetal  packed BC1 spec maps whose metal texels get F0 < 0.2 from a dark albedo (rust, torch, grille, barrel ...):
         per BC1 block, G -> 0 and B -> 0.2 (f0 0.04) where most texels have G > 0.15 and albedo lin < 0.2.
         Real metal (smith tools) left alone.
Encoding keeps format / size / mip count / TPF format byte:
  BC1 (DXT1): endpoint edit of every block of every mip (all transforms are per-channel affine or constant).
  BC7: each mip level decoded, transformed, re-encoded alone with nvcompress (-bc7 -nomips); original DDS header kept.
BHF3/BDF3 repack keeps the BDF3 header (material_ao.bxf3_rebuild).
"""
import sys, os, io, json, glob, struct, hashlib, subprocess, collections, shutil, tempfile
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import albedo_audit as X          # noqa: E402
import material_ao as MAO         # noqa: E402
import souls_io as S              # noqa: E402

ROOT = X.ROOT
RC4B = X.RC4B
STAGE = os.path.join(HERE, 'staging_firelink')
NVC = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
AREA = 'm10_02_00_00'
BLOCK = 'm10'
REAL_METAL = ('m10_smith_tools_01', 'm10_smith_tools_04', 'm10_smith_tools_05')
QLOC_INCLUDE = ('m10_01_side_01', 'm10_decal_floor_rubble')
LUM = X.LUM


def md5(b):
    return hashlib.md5(b).hexdigest()


def out_path(rel):
    p = os.path.abspath(os.path.join(STAGE, rel))
    assert p.startswith(os.path.abspath(STAGE) + os.sep), p
    return p


# ------------------------------------------------------------------ containers
def block_archives():
    out = []
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', BLOCK, BLOCK + '_[0-9][0-9][0-9][0-9].tpfbhd'))):
        out.append((X.rel(p), 'bhd'))
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', BLOCK, '*.tpf.dcx'))):
        out.append((X.rel(p), 'tpf'))
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', BLOCK + '_[0-9][0-9]_00_00', '*.tpf.dcx'))):
        out.append((X.rel(p), 'tpf'))
    return out


SRC = {}   # rel -> alternative source root for a live archive (a staged fix the lead installs first)


def src_path(rel):
    return os.path.join(SRC.get(rel, ROOT), rel)


def iter_tpfs(rel, kind, root=ROOT):
    p = src_path(rel) if root == ROOT else os.path.join(root, rel)
    if not os.path.exists(p):
        return
    if kind == 'bhd':
        h, d = open(p, 'rb').read(), open(p[:-3] + 'bdt', 'rb').read()
        for e in MAO.bhf3_entries(h):
            raw = d[e['off']:e['off'] + e['size']]
            hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
            yield e['i'], hdr, tpf
    else:
        raw = open(p, 'rb').read()
        hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
        yield None, hdr, tpf


def scan(names, root=ROOT):
    """name(lower) -> [dict(arc, kind, entry, name, fmt, dds)] over the m10 block (root = game or rc4_backup)."""
    out = collections.defaultdict(list)
    for rel, kind in block_archives():
        for i, _, tpf in iter_tpfs(rel, kind, root):
            for t in S.tpf_read(tpf):
                if t['name'].lower() in names:
                    out[t['name'].lower()].append(dict(arc=rel, kind=kind, entry=i, name=t['name'], fmt=t['format'], dds=t['dds']))
    return out


# ------------------------------------------------------------------ DDS helpers
def dds_layout(dds):
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    fcc = dds[84:88]
    hdr = 148 if fcc == b'DX10' else 128
    if fcc == b'DX10':
        dx = struct.unpack_from('<I', dds, 128)[0]
        bpb = 16 if dx in (98, 99, 74, 77, 78) else 8
        fmt = {98: 'BC7', 99: 'BC7', 71: 'BC1', 72: 'BC1'}.get(dx, 'dxgi%d' % dx)
    else:
        fmt = fcc.decode('ascii', 'replace')
        bpb = 8 if fcc == b'DXT1' else 16
    lv, off = [], hdr
    for i in range(mips):
        lw, lh = max(1, w >> i), max(1, h >> i)
        sz = max(1, (lw + 3) // 4) * max(1, (lh + 3) // 4) * bpb
        lv.append((off, sz, lw, lh)); off += sz
    assert off == len(dds), ('dds size', off, len(dds))
    return fmt, hdr, lv


def decode_level(dds, k):
    fmt, hdr, lv = dds_layout(dds)
    off, sz, lw, lh = lv[k]
    one = bytearray(dds[:hdr])
    struct.pack_into('<II', one, 12, lh, lw)
    struct.pack_into('<I', one, 20, sz)
    struct.pack_into('<I', one, 28, 1)
    one += dds[off:off + sz]
    return np.asarray(Image.open(io.BytesIO(bytes(one))).convert('RGBA')).astype(np.float32) / 255


def small(dds, w, h):
    img = decode_level(dds, 0)
    u8 = (np.clip(img, 0, 1) * 255 + .5).astype(np.uint8)
    return np.asarray(Image.fromarray(u8, 'RGBA').resize((w, h), Image.BOX)).astype(np.float32) / 255


def rgb_stats(img, mask):
    x = img[..., :3][mask]
    return dict(mu=x.mean(0), sd=x.std(0), lin=float((np.power(x, 2.2) @ LUM).mean()), sat=float(X.hsv_sat(x).mean()),
                contrast=float(np.percentile(x @ LUM, 95) - np.percentile(x @ LUM, 5)))


def common(dds_a, dds_b):
    return X.target_dims(X.dds_dims(dds_a), X.dds_dims(dds_b))


# ------------------------------------------------------------------ encoders
def bc7_apply(dds, fn, tmp):
    fmt, hdr, lv = dds_layout(dds)
    assert fmt == 'BC7', fmt
    out = bytearray(dds[:hdr])
    for k, (off, sz, lw, lh) in enumerate(lv):
        img = fn(decode_level(dds, k))
        has_a = bool((img[..., 3] < 0.999).any())
        src = os.path.join(tmp, 'l%d.png' % k); dst = os.path.join(tmp, 'l%d.dds' % k)
        Image.fromarray((np.clip(img, 0, 1) * 255 + .5).astype(np.uint8), 'RGBA').save(src)
        subprocess.run([NVC, '-silent', '-bc7', '-nomips', '-alpha' if has_a else '-noalpha', src, dst],
                       check=True, stdout=subprocess.DEVNULL)
        e = open(dst, 'rb').read()
        _, eh, elv = dds_layout(e)
        assert len(elv) == 1 and elv[0][1] == sz, ('nvcompress level size', k, elv, sz)
        out += e[eh:eh + sz]
    assert len(out) == len(dds)
    return bytes(out)


def bc1_edit(dds, fn):
    """fn(level k, c0, c1, bw, bh, lw, lh) -> (new c0, new c1, edited mask). Keeps each block's BC1 mode."""
    fmt, hdr, lv = dds_layout(dds)
    assert fmt == 'DXT1', fmt
    out = bytearray(dds)
    tot = dict(blocks=0, edited=0)
    sh = np.arange(16, dtype=np.uint32) * 2
    for k, (off, sz, lw, lh) in enumerate(lv):
        bw, bh = max(1, (lw + 3) // 4), max(1, (lh + 3) // 4)
        blk = np.frombuffer(dds, np.uint8, count=sz, offset=off).reshape(-1, 8).copy()
        c0 = blk[:, 0].astype(np.uint32) | (blk[:, 1].astype(np.uint32) << 8)
        c1 = blk[:, 2].astype(np.uint32) | (blk[:, 3].astype(np.uint32) << 8)
        idx = blk[:, 4].astype(np.uint32) | (blk[:, 5].astype(np.uint32) << 8) | \
            (blk[:, 6].astype(np.uint32) << 16) | (blk[:, 7].astype(np.uint32) << 24)
        mode4 = c0 > c1
        n0, n1, sel = fn(k, c0, c1, bw, bh, lw, lh)
        ix = (idx[:, None] >> sh[None, :]) & 3
        flip4 = mode4 & (n0 < n1); eq4 = mode4 & (n0 == n1); flip3 = (~mode4) & (n0 > n1)
        swap = flip4 | flip3
        a0 = np.where(swap, n1, n0); a1 = np.where(swap, n0, n1)
        m4 = np.array([1, 0, 3, 2], np.uint32); m3 = np.array([1, 0, 2, 3], np.uint32)
        ix = np.where(flip4[:, None], m4[ix], ix)
        ix = np.where(flip3[:, None], m3[ix], ix)
        ix = np.where(eq4[:, None], 0, ix)
        nidx = (ix << sh[None, :]).sum(axis=1).astype(np.uint32)
        nb = np.empty_like(blk)
        nb[:, 0] = a0 & 255; nb[:, 1] = a0 >> 8; nb[:, 2] = a1 & 255; nb[:, 3] = a1 >> 8
        for q in range(4):
            nb[:, 4 + q] = (nidx >> (8 * q)) & 255
        out[off:off + sz] = nb.tobytes()
        tot['blocks'] += len(blk); tot['edited'] += int(sel.sum())
    return bytes(out), tot


def split565(c):
    return ((c >> 11) & 31) / 31.0, ((c >> 5) & 63) / 63.0, (c & 31) / 31.0


def join565(r, g, b):
    q = lambda v, m: np.clip(np.rint(v * m), 0, m).astype(np.uint32)
    return (q(r, 31) << 11) | (q(g, 63) << 5) | q(b, 31)


# ------------------------------------------------------------------ transforms
def albedo_xform(D, P, mask):
    sd, sp = rgb_stats(D, mask), rgb_stats(P, mask)
    g = np.clip(sp['sd'] / np.maximum(sd['sd'], 1e-3), 0.5, 2.0)
    o = sp['mu'] - sd['mu'] * g
    return g.astype(np.float32), o.astype(np.float32), sd, sp


def spec_xform(L, V):
    """affine on R and B of a packed map back to the QLOC vanilla copy's mean/std (both at a common size)."""
    gs, os_ = np.ones(3, np.float32), np.zeros(3, np.float32)
    for c in (0, 2):
        a, b = L[..., c].ravel(), V[..., c].ravel()
        g = float(np.clip(b.std() / max(a.std(), 1e-3), 0.5, 2.0)) if a.std() > 0.01 and b.std() > 0.01 else 1.0
        gs[c] = g; os_[c] = b.mean() - a.mean() * g
    return gs, os_


def departs_albedo(sd, sp, g):
    r = sd['lin'] / max(sp['lin'], 1e-4)
    return abs(r - 1) > 0.05 or bool((np.abs(g - 1) > 0.10).any()) or abs(sd['sat'] - sp['sat']) > 0.02


def departs_spec(L, V):
    dR = abs(L[..., 0].mean() - V[..., 0].mean()); rs = L[..., 0].std() / max(V[..., 0].std(), 1e-3)
    bm = (L[..., 2].mean() + 1e-3) / (V[..., 2].mean() + 1e-3)
    return dR > 0.03 or not 0.85 < rs < 1.15 or not 0.8 < bm < 1.25


# ------------------------------------------------------------------ plan
def firelink_names():
    M = X.jload('mats.json')['mats']
    alb, spec, pairs = collections.Counter(), collections.Counter(), collections.defaultdict(set)
    for m in M:
        if m['area'] != AREA:
            continue
        for dsl, ssl in (('g_Diffuse', 'g_Specular'), ('g_Diffuse_2', 'g_Specular_2')):
            d, s = m['tex'].get(dsl), m['tex'].get(ssl)
            if d:
                alb[d.lower()] += 1
            if s:
                spec[s.lower()] += 1
            if d and s:
                pairs[s.lower()].add(d.lower())
    return alb, spec, pairs


def plan(verbose=True):
    P = X.jload('port.json')
    alb, spec, pairs = firelink_names()
    live = scan(set(alb) | set(spec))
    van = scan(set(alb) | set(spec), RC4B)
    vmd5 = {(c['arc'], c['name']): md5(c['dds']) for v in van.values() for c in v}
    vdds = {(c['arc'], c['name']): c['dds'] for v in van.values() for c in v}
    ptde_src = {}
    for n in alb:
        x = P.get('%s|%s' % (n, AREA))
        if x and 'ptde' in x:
            ptde_src[n] = x['ptde_arc']
    A, Sx, skipped = [], [], []
    for n, cps in sorted(live.items()):
        for c in cps:
            rc4 = vmd5.get((c['arc'], c['name'])) not in (None, md5(c['dds']))
            c['rc4'] = rc4
            c['vanilla_dds'] = vdds.get((c['arc'], c['name']))
            if n in alb:
                if not (rc4 or n in QLOC_INCLUDE):
                    continue
                if n not in ptde_src:
                    skipped.append(dict(name=c['name'], arc=c['arc'], why='no PTDE pair')); continue
                if n in REAL_METAL:
                    # matching PTDE's darker diffuse on these metal texels leaves F0 < 0.2 (94-100 % dim metal), not PBR
                    skipped.append(dict(name=c['name'], arc=c['arc'], why='real metal: PTDE-matched albedo would make F0 < 0.2 (dim metal), kept'))
                    continue
                A.append(c)
            if n in spec and rc4:
                Sx.append(c)
    dem = set()   # decided in build(), after the rescale
    return dict(albedo=A, spec_rc4=Sx, demetal=dem, ptde_src=ptde_src, skipped=skipped, live=live, pairs=pairs)


# ------------------------------------------------------------------ build
def build():
    pl = plan()
    ptde = X.Ptde()
    MM = X.jload('mats.json')
    idx = X.build_index(ptde, MM['blocks'], MM['areas'])
    pcache = {}

    def ptde_for(c):
        # PTDE copy from the same archive name when PTDE has one (RC4 added same-name variants), else the port pairing
        n = c['name'].lower()
        srcs = [s for s in idx.get(n, []) if s['tree'] == 'ptde']
        base = c['arc'].split('/')[-1].lower()
        pick = [s for s in srcs if s['arc'].split('/')[-1].lower() == base] or                [s for s in srcs if s['arc'] == pl['ptde_src'][n]]
        if not pick:
            return None, None
        k = (n, pick[0]['arc'])
        if k not in pcache:
            pcache[k] = X.load_dds(ptde, pick[0], n)[1]
        return pcache[k], pick[0]['arc']
    edits = collections.defaultdict(dict)   # (arc, kind) -> entry -> {name: (fmt, dds)}
    recs, flags = [], []
    tmp = tempfile.mkdtemp(prefix='flk_', dir=os.path.join(HERE, 'cache'))
    staged_alb = {}                          # (arc, name lower) -> albedo dds after the rescale
    try:
        # ---- albedo: measure, then encode the unique textures in parallel (nvcompress runs on the GPU)
        jobs, cache = {}, {}
        for c in pl['albedo']:
            P_, parc = ptde_for(c)
            if P_ is None:
                c['_key'] = None; continue
            key = (md5(c['dds']), parc); c['_key'] = key
            if key in cache:
                continue
            dds = c['dds']
            w, h = common(dds, P_)
            D, Pi = small(dds, w, h), small(P_, w, h)
            mask = X.alpha_mask(Pi) & X.alpha_mask(D)
            g, o, sd, sp = albedo_xform(D, Pi, mask)
            fmt = dds_layout(dds)[0]
            note = None
            dep = departs_albedo(sd, sp, g)
            if dep:
                # predict on the small image: clipping, and whether the match actually converges
                def clipf(img):
                    x = img[..., :3][mask]; return float(((x <= 0.5 / 255) | (x >= 254.5 / 255)).mean())

                def pred(g_, o_):
                    Y = D.copy(); Y[..., :3] = np.clip(D[..., :3] * g_ + o_, 0, 1); return Y
                c0 = clipf(D)

                def conv(g_, o_):
                    pa = rgb_stats(pred(g_, o_), mask)
                    r0, r1 = abs(sd['lin'] / sp['lin'] - 1), abs(pa['lin'] / sp['lin'] - 1)
                    s0, s1 = abs(sd['sat'] - sp['sat']), abs(pa['sat'] - sp['sat'])
                    k0 = abs(sd['contrast'] / max(sp['contrast'], 1e-4) - 1); k1 = abs(pa['contrast'] / max(sp['contrast'], 1e-4) - 1)
                    return not (r1 > 0.5 * r0 and s1 > 0.5 * s0 and k1 > 0.5 * k0)
                cf = clipf(pred(g, o)) - c0
                if cf > 0.02:
                    # the mean+contrast match clips: use a per-channel multiplicative mean match when that clips less and still converges
                    g2 = np.clip(sp['mu'] / np.maximum(sd['mu'], 1e-3), 0.25, 4).astype(np.float32); o2 = np.zeros(3, np.float32)
                    if clipf(pred(g2, o2)) - c0 < cf and conv(g2, o2):
                        g, o, note = g2, o2, 'mean-only (mean+contrast match clipped %.3f -> %.3f)' % (c0, c0 + cf)
                if not conv(g, o):
                    cache[key] = 'transform does not converge toward PTDE (alpha-masked stats), left alone'; continue
            if not dep:
                cache[key] = 'already within tolerance of PTDE'
            elif fmt not in ('BC7', 'DXT1'):
                cache[key] = 'unsupported ' + fmt
            else:
                cache[key] = dict(w=w, h=h, mask=mask, D=D, Pi=Pi, g=g, o=o, sd=sd, sp=sp, fmt=fmt, dds=dds, parc=parc, note=note)
                jobs[key] = cache[key]

        def encode(key):
            j = jobs[key]; g, o = j['g'], j['o']
            if j['fmt'] == 'BC7':
                td = os.path.join(tmp, md5(repr(key).encode())); os.makedirs(td, exist_ok=True)

                def fn(img):
                    img = img.copy(); img[..., :3] = img[..., :3] * g + o; return img
                return bc7_apply(j['dds'], fn, td)

            def f1(k, c0, c1, bw, bh, lw, lh):
                r = [split565(c0), split565(c1)]
                return (join565(*(r[0][i] * g[i] + o[i] for i in range(3))), join565(*(r[1][i] * g[i] + o[i] for i in range(3))),
                        np.ones(len(c0), bool))
            return bc1_edit(j['dds'], f1)[0]
        from concurrent.futures import ThreadPoolExecutor
        print('albedo: %d unique textures to encode' % len(jobs), flush=True)
        with ThreadPoolExecutor(4) as ex:
            for key, new in zip(list(jobs), ex.map(encode, list(jobs))):
                j = jobs[key]
                A2 = small(new, j['w'], j['h'])
                sa = rgb_stats(A2, j['mask'])
                img, img0 = A2[..., :3][j['mask']], j['D'][..., :3][j['mask']]
                clip = [_r(((img0 <= 0.5 / 255) | (img0 >= 254.5 / 255)).mean()), _r(((img <= 0.5 / 255) | (img >= 254.5 / 255)).mean())]
                cache[key] = (new, dict(fix='albedo-match', ptde_arc=j['parc'], corr=_r(_corr(j['D'], j['Pi'], j['mask'])),
                                        gain=[round(float(v), 3) for v in j['g']], offset=[round(float(v), 3) for v in j['o']],
                                        clipped_frac=clip, before=_st(j['sd'], j['sp']), after=_st(sa, j['sp']), **({'mode': j['note']} if j['note'] else {})))
                print('  encoded', key[0][:8], flush=True)
        for c in pl['albedo']:
            v = cache.get(c['_key'], 'PTDE source not loadable')
            if isinstance(v, str):
                recs.append(dict(fix='albedo-match', name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'], skipped=v)); continue
            new, info = v
            r = dict(name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'], fmt_byte=c['fmt'],
                     live_md5=md5(c['dds']), staged_md5=md5(new), **info)
            lr = info['after']['lin_ratio']
            if not 0.95 <= lr <= 1.05 or info['clipped_frac'][1] - info['clipped_frac'][0] > 0.02:
                r['flag'] = 'after lin ratio %.3f, clipped %.3f -> %.3f' % (lr, info['clipped_frac'][0], info['clipped_frac'][1])
                flags.append(dict(name=c['name'], archive=c['arc'], flag=r['flag']))
            recs.append(r)
            staged_alb[(c['arc'], c['name'].lower())] = new
            edits[(c['arc'], c['kind'])].setdefault(c['entry'], {})[c['name']] = (c['fmt'], new)
            print('albedo  %-28s %-26s ratio %.2f -> %.2f  sat %+.3f -> %+.3f  contrast %.2f -> %.2f %s' % (
                c['name'], c['arc'].split('/')[-1], info['before']['lin_ratio'], lr, info['before']['sat_diff'],
                info['after']['sat_diff'], info['before']['contrast_ratio'], info['after']['contrast_ratio'], r.get('flag', '')), flush=True)

        # ---- albedo paired with a spec copy: same archive first; the staged (rescaled) one when it was rescaled
        def alb_for(c):
            for an in sorted(pl['pairs'].get(c['name'].lower(), ())):
                cps = [a for a in pl['live'].get(an, []) if a['arc'] == c['arc']] or pl['live'].get(an, [])
                if cps:
                    a = cps[0]
                    return an, staged_alb.get((a['arc'], an), a['dds']), (a['arc'], an) in staged_alb
            return None, None, False

        # ---- demetal candidates, measured AFTER the rescale: metal texels whose albedo now gives F0 < 0.2
        dem_info = {}
        for n in sorted(pl['pairs']):
            for c in pl['live'].get(n, []):
                if dds_layout(c['dds'])[0] != 'DXT1':
                    continue
                an, adds, st_ = alb_for(c)
                if adds is None:
                    continue
                sp_ = decode_level(c['dds'], 0); hh, ww = sp_.shape[:2]
                al = X.decode_to(adds, ww, hh)
                lin = np.power(np.clip(al[..., :3], 0, 1), 2.2) @ LUM
                met = sp_[..., 1] > 0.5
                mf = float(met.mean()); dim = float((lin[met] < 0.2).mean()) if met.any() else 0.0
                if mf > 0.05 and dim > 0.5:
                    d = dict(albedo=an, albedo_rescaled=st_, metal_frac=_r(mf), dim_metal_frac=_r(dim))
                    if an in REAL_METAL:
                        d['left_alone'] = 'real metal (smith tools)'
                    dem_info[(c['arc'], c['entry'], c['name'])] = (d, c)

        # ---- spec (RC4 -> QLOC vanilla affine on R/B) and demetal, in one BC1 endpoint pass
        specs = {(c['arc'], c['entry'], c['name']): c for c in pl['spec_rc4']}
        for k, (d, c) in dem_info.items():
            specs.setdefault(k, c)
        for (arc, entry, name), c in sorted(specs.items(), key=lambda kv: (kv[0][0], str(kv[0][1]), kv[0][2])):
            dds = c['dds']
            vd = c.get('vanilla_dds')
            if dds_layout(dds)[0] != 'DXT1' or (c.get('rc4') and vd is not None and dds_layout(vd)[0] != 'DXT1'):
                recs.append(dict(fix='spec', name=name, archive=arc, entry=entry,
                                 skipped='live or QLOC copy not packed BC1 (live %s, QLOC %s)' % (dds_layout(dds)[0], dds_layout(vd)[0] if vd else None)))
                continue
            g, o = np.ones(3, np.float32), np.zeros(3, np.float32)
            info = dict(rc4=c.get('rc4'))
            if c.get('rc4') and vd is not None:
                w, h = common(dds, vd)
                L, V = small(dds, w, h), small(vd, w, h)
                if departs_spec(L, V):
                    g, o = spec_xform(L, V)
                    info['spec_to_qloc'] = dict(gain_RB=[round(float(g[0]), 3), round(float(g[2]), 3)],
                                                offset_RB=[round(float(o[0]), 3), round(float(o[2]), 3)],
                                                R_before=_ms(L[..., 0]), R_qloc=_ms(V[..., 0]), B_before=_ms(L[..., 2]), B_qloc=_ms(V[..., 2]))
            di = dem_info.get((arc, entry, name), (None, None))[0]
            do_dem = bool(di) and 'left_alone' not in di
            if di:
                info['demetal_check'] = di
            adds = alb_for(c)[1] if do_dem else None
            if 'spec_to_qloc' not in info and not do_dem:
                if di:
                    recs.append(dict(fix='demetal', name=name, archive=arc, entry=entry, skipped=di['left_alone'], demetal_check=di))
                continue

            def f1(k, c0, c1, bw, bh, lw, lh, g=g, o=o, do_dem=do_dem, adds=adds, dds=dds, sq='spec_to_qloc' in info):
                r0, r1 = split565(c0), split565(c1)
                n0 = [r0[i] * g[i] + o[i] for i in range(3)]; n1 = [r1[i] * g[i] + o[i] for i in range(3)]
                sel = np.zeros(len(c0), bool)
                if do_dem:
                    sp = decode_level(dds, k)
                    al = X.decode_to(adds, lw, lh)
                    lin = np.power(np.clip(al[..., :3], 0, 1), 2.2) @ LUM
                    bad = (sp[..., 1] > 0.15) & (lin < 0.2)
                    H, W = bh * 4, bw * 4
                    pad = np.zeros((H, W), np.float32); pad[:lh, :lw] = bad
                    cnt = np.zeros((H, W), np.float32); cnt[:lh, :lw] = 1
                    frac = pad.reshape(bh, 4, bw, 4).sum((1, 3)) / np.maximum(cnt.reshape(bh, 4, bw, 4).sum((1, 3)), 1)
                    sel = (frac > 0.5).ravel()
                    for nn in (n0, n1):
                        nn[1] = np.where(sel, 0.0, nn[1]); nn[2] = np.where(sel, 0.2, nn[2])
                return join565(*n0), join565(*n1), sel | sq
            before = decode_level(dds, 0)
            new, st = bc1_edit(dds, f1)
            after = decode_level(new, 0)
            info.update(fix='+'.join(x for x in (('spec-to-qloc' if 'spec_to_qloc' in info else ''), ('demetal' if do_dem else '')) if x),
                        blocks=st, metal_frac=[_r((before[..., 1] > 0.5).mean()), _r((after[..., 1] > 0.5).mean())],
                        R_mean=[_r(before[..., 0].mean()), _r(after[..., 0].mean())], B_mean=[_r(before[..., 2].mean()), _r(after[..., 2].mean())])
            recs.append(dict(name=name, archive=arc, entry=entry, fmt_byte=c['fmt'], live_md5=md5(dds), staged_md5=md5(new), **info))
            edits[(arc, c['kind'])].setdefault(entry, {})[name] = (c['fmt'], new)
            print('spec    %-28s %-26s %-22s metal %.2f -> %.2f  R %.2f -> %.2f  B %.3f -> %.3f' % (
                name, arc.split('/')[-1], info['fix'], info['metal_frac'][0], info['metal_frac'][1],
                info['R_mean'][0], info['R_mean'][1], info['B_mean'][0], info['B_mean'][1]), flush=True)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    files = repack(edits)
    ver = verify(edits, recs)
    man = dict(date='2026-11-22', policy='PTDE look first, packed-PBR rules, RC4 overridden',
               install='game closed; check every live_md5; back up the live files; copy staging_firelink/<path> over <game>/<path>',
               files=files, textures=recs, verify=ver, skipped=pl['skipped'], flags=flags,
               demetal=sorted({r['name'] for r in recs if 'demetal' in r.get('fix', '') and 'staged_md5' in r}),
               same_names_outside_m10_not_patched=other_blocks({r['name'].lower() for r in recs if 'staged_md5' in r}))
    json.dump(man, open(out_path('manifest.json'), 'w'), indent=1, default=float)
    print('manifest ->', out_path('manifest.json'))
    install_note(man)


def _corr(a, b, m):
    x, y = a[..., :3][m] @ LUM, b[..., :3][m] @ LUM
    return float(np.corrcoef(x, y)[0, 1]) if x.std() > 1e-4 and y.std() > 1e-4 else 0.0


def _r(v):
    return round(float(v), 4)


def _ms(a):
    return [_r(a.mean()), _r(a.std())]


def _st(s, p):
    return dict(lin_ratio=_r(s['lin'] / max(p['lin'], 1e-4)), sat_diff=_r(s['sat'] - p['sat']),
                contrast_ratio=_r(s['contrast'] / max(p['contrast'], 1e-4)), mu=[_r(v) for v in s['mu']], sd=[_r(v) for v in s['sd']])


def repack(edits):
    files = []
    for (rel, kind), ents in sorted(edits.items()):
        p = src_path(rel)
        if kind == 'bhd':
            h, d = open(p, 'rb').read(), open(p[:-3] + 'bdt', 'rb').read()
            byi = {e['i']: e for e in MAO.bhf3_entries(h)}
            newents = {}
            for i, texs in ents.items():
                e = byi[i]
                raw = d[e['off']:e['off'] + e['size']]
                hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
                nt = S.tpf_rebuild(tpf, texs)
                newents[i] = S.dcx_write(hdr, nt) if hdr else nt
            nh, nd = MAO.bxf3_rebuild(h, d, newents)
            for rp, old, new in ((rel, h, nh), (rel[:-3] + 'bdt', d, nd)):
                q = out_path(rp); os.makedirs(os.path.dirname(q), exist_ok=True); open(q, 'wb').write(new)
                files.append(dict(path=rp, live_md5=md5(old), staged_md5=md5(new), live_size=len(old), staged_size=len(new)))
        else:
            raw = open(p, 'rb').read()
            hdr, tpf = S.dcx_read(raw) if raw[:4] == b'DCX\0' else (None, raw)
            nt = S.tpf_rebuild(tpf, ents[None])
            nb = S.dcx_write(hdr, nt) if hdr else nt
            q = out_path(rel); os.makedirs(os.path.dirname(q), exist_ok=True); open(q, 'wb').write(nb)
            files.append(dict(path=rel, live_md5=md5(raw), staged_md5=md5(nb), live_size=len(raw), staged_size=len(nb)))
    return files


def verify(edits, recs):
    want = {(r['archive'], r['entry'], r['name']): r['staged_md5'] for r in recs if 'staged_md5' in r}
    ver = []
    for (rel, kind) in sorted(edits):
        live = {(j, t['name']): (t['format'], t['dds']) for j, _, tpf in iter_tpfs(rel, kind) for t in S.tpf_read(tpf)}
        sp = out_path(rel)
        if kind == 'bhd':
            h1, d1 = open(sp, 'rb').read(), open(sp[:-3] + 'bdt', 'rb').read()
            assert h1[:4] == b'BHF3' and d1[:4] == b'BDF3'
            E0 = MAO.bhf3_entries(open(src_path(rel), 'rb').read()); E1 = MAO.bhf3_entries(h1)
            assert [e['name'] for e in E0] == [e['name'] for e in E1]
            stg = {}
            for e in E1:
                raw = d1[e['off']:e['off'] + e['size']]
                for t in S.tpf_read(S.maybe_dcx(raw)):
                    stg[(e['i'], t['name'])] = (t['format'], t['dds'])
        else:
            stg = {(None, t['name']): (t['format'], t['dds']) for t in S.tpf_read(S.maybe_dcx(open(sp, 'rb').read()))}
        assert set(stg) == set(live), rel
        same = changed = 0
        for k, (f0, d0) in live.items():
            f1, d1_ = stg[k]
            hl = 148 if d0[84:88] == b'DX10' else 128
            assert f0 == f1 and len(d0) == len(d1_) and d0[:hl] == d1_[:hl], (rel, k)
            if d0 == d1_:
                same += 1
            else:
                assert want.get((rel, k[0], k[1])) == md5(d1_), ('unexpected change', rel, k)
                for lv in range(len(dds_layout(d1_)[2])):
                    decode_level(d1_, lv)        # every mip decodes
                changed += 1
        ver.append(dict(archive=rel, rewritten=changed, unchanged=same))
        print('verify %-36s rewritten %d, byte-identical %d' % (rel, changed, same))
    return ver


def other_blocks(names):
    out = collections.defaultdict(list)
    for hp in sorted(glob.glob(os.path.join(ROOT, 'map', 'm[0-9][0-9]', 'm[0-9][0-9]_[0-9][0-9][0-9][0-9].tpfbhd'))):
        if os.path.basename(os.path.dirname(hp)) == BLOCK:
            continue
        for e in MAO.bhf3_entries(open(hp, 'rb').read()):
            base = e['name'].replace(chr(92), '/').split('/')[-1]
            base = (base[:-8] if base.lower().endswith('.tpf.dcx') else base.rsplit('.', 1)[0]).lower()
            if base in names:
                out[base].append(X.rel(hp))
    return dict(out)


def install_note(man):
    """albedo_audit/firelink-install.md, generated from the manifest."""
    T = man['textures']
    done = [t for t in T if 'staged_md5' in t]
    alb = [t for t in done if t.get('fix') == 'albedo-match']
    spc = [t for t in done if t.get('fix') != 'albedo-match']
    L = ['# Firelink PTDE-match build: install / restore', '',
         'Built %s by `albedo_audit/firelink_stage.py --build`. Policy: PTDE look first, packed-PBR rules, RC4 choices overridden.' % man['date'],
         'Staged files mirror game paths under `albedo_audit/staging_firelink/`. Nothing in the game folder was written.', '',
         '## Install (game closed)', '',
         '1. Check every live file\'s md5 against `live_md5` below (manifest.json has the same list). Stop if any differs: the archive changed since the build.',
         '2. Back up those live files (for example to `dsrr shader mod/firelink_backup_<date>/<same path>`).',
         '3. Copy each `staging_firelink/<path>` over `<game>/<path>`. Then check that the md5 equals `staged_md5`.',
         '4. For a `.tpfbhd`, always copy its `.tpfbdt` too. The two files are a pair.', '',
         '| path | live md5 | staged md5 | size live -> staged |', '|---|---|---|---|']
    for f in man['files']:
        L.append('| `%s` | `%s` | `%s` | %d -> %d |' % (f['path'], f['live_md5'], f['staged_md5'], f['live_size'], f['staged_size']))
    L += ['', '## Restore', '', 'Copy the backed-up files back over the same paths. The md5s must equal `live_md5` again.', '',
          '## What changes in game', '',
          '- **Shared archives.** The m10 block archives (`map/m10/m10_000N.tpfbhd/.tpfbdt`) also feed the Depths (m10_00) and the Undead Burg/Parish (m10_01).'
          ' Every texture listed here changes in those areas too, wherever they use it.',
          '- **%d albedo copies** were rescaled per channel to PTDE\'s mean and contrast (this also matches saturation and tint). RC4\'s resolution and detail are kept.' % len(alb),
          '- **%d spec copies** changed: RC4 R/B pushed back to QLOC\'s PTDE-derived values, and/or demetal (G=0, B=0.2 on dark-metal blocks).' % len(spc), '']
    if man.get('flags'):
        L += ['## Flagged (check in game)', ''] + ['- `%s` (%s): %s' % (x['name'], x['archive'], x['flag']) for x in man['flags']] + ['']
    L += ['## Albedo', '', '| texture | archive | lin ratio vs PTDE before -> after | sat diff before -> after | contrast before -> after | corr |', '|---|---|---|---|---|---|']
    for t in sorted(alb, key=lambda t: -abs(t['before']['lin_ratio'] - 1)):
        L.append('| %s | %s | %.2f -> %.2f | %+.3f -> %+.3f | %.2f -> %.2f | %.2f |' % (
            t['name'], t['archive'].split('/')[-1], t['before']['lin_ratio'], t['after']['lin_ratio'], t['before']['sat_diff'],
            t['after']['sat_diff'], t['before']['contrast_ratio'], t['after']['contrast_ratio'], t['corr']))
    L += ['', '## Spec', '', '| texture | archive | fix | metal frac | R mean | B mean |', '|---|---|---|---|---|---|']
    for t in spc:
        L.append('| %s | %s | %s | %.2f -> %.2f | %.2f -> %.2f | %.3f -> %.3f |' % (
            t['name'], t['archive'].split('/')[-1], t['fix'], t['metal_frac'][0], t['metal_frac'][1], t['R_mean'][0], t['R_mean'][1],
            t['B_mean'][0], t['B_mean'][1]))
    sk = [t for t in T if 'skipped' in t] + [dict(s, skipped=s['why'], archive=s['arc']) for s in man['skipped']]
    L += ['', '## Not changed', ''] + ['- `%s` (%s): %s' % (t['name'], t['archive'], t['skipped']) for t in sk]
    L += ['', '## Same names outside the m10 block (not patched)', '']
    L += ['- `%s`: %s' % (k, ', '.join(sorted(set(v)))) for k, v in sorted(man['same_names_outside_m10_not_patched'].items())] or ['- none']
    low = [t for t in alb if t.get('corr', 1) < 0.6]
    L += ['', '## Choices the lead should know', '',
          '- **Spec PTDE proxy = QLOC vanilla** (`rc4_backup`). PTDE has no packed spec maps. QLOC converted PTDE\'s spec to the packed layout, so RC4 spec maps get R (roughness) and B (reflectance) mean/std moved back to QLOC\'s copy. G (metal) and A are untouched.'
          ' Many RC4 maps were glossier, so R goes up by as much as ~0.3 (rougher). This also changes the Burg, Parish and Depths.',
          '- **Smith tools left alone** (`m10_smith_tools_01/04/05`, albedo and spec). They are real metal: matching PTDE\'s darker diffuse would leave 94-100 % of their metal texels with F0 < 0.2.'
          ' 04/05 therefore stay 5.15x / 3.45x brighter than PTDE (PBR placed ahead of PTDE-first here; the lead decides).',
          '- **Low-correlation pairs** (RC4 redrew the texture, or it is offset): stats matched to PTDE\'s tone anyway: ' +
          ', '.join('`%s` (%.2f)' % (t['name'], t['corr']) for t in low) + '.',
          '- **BC7 re-encode**: colour error vs the exact transform is ~0.003 mean (p99 < 0.035). Alpha is re-encoded too: <0.8 % of texels cross the 0.5 alpha-test cut on mips, 0 on mip 0 of the checked textures.', '',
          '## Not done', '',
          '- 5 BC7 spec maps (skipped: not packed BC1).',
          '- Loose copies outside the m10_000N archives (no rc4_backup counterpart, not Firelink): `m10_cliff_01`/`m10_cliff_01_s` in `map/m10_01_00_00/m0009b0a10.tpf.dcx` and `m2500b1a10.tpf.dcx`; `m10_ivy_diteal_01`, `m14_b_wall_00(_s)` in `map/m10/m10_9999.tpf.dcx`.',
          '- The same names in other blocks (listed above).',
          '- The QLOC `_L` LOD textures (1.26-1.64x brighter than PTDE).', '']
    open(os.path.join(HERE, 'firelink-install.md'), 'w', encoding='utf8').write('\n'.join(L))
    print('install note ->', os.path.join(HERE, 'firelink-install.md'))


if __name__ == '__main__':
    pl = plan()
    print('albedo copies (RC4 or QLOC-included):', len(pl['albedo']), ' rc4 spec copies:', len(pl['spec_rc4']),
          ' demetal names:', sorted(pl['demetal']), ' skipped:', pl['skipped'])
    if '--build' in sys.argv:
        if os.path.exists(STAGE):
            shutil.rmtree(STAGE)
        build()
