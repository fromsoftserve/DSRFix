"""READ-ONLY albedo audit: DSR map albedo (g_Diffuse) vs PTDE, and DSR albedo + spec energy conservation.

    py -3 albedo_audit.py collect   materials of every live map FLVER (m10..m18) + MTD multipliers (DSR live,
                                    DSR vanilla, PTDE) + the PTDE FLVER's MTD for the same material
    py -3 albedo_audit.py port      decode every referenced albedo in live DSR, vanilla DSR (rc4_backup) and PTDE
                                    at a matched mip; port class, luminance / saturation / contrast / hue deltas
    py -3 albedo_audit.py energy    per (albedo, spec) layer pair: energy-conservation and plausibility metrics
                                    under the workflow the engine applies
    py -3 albedo_audit.py report    -> ../albedo-audit.md, ../albedo-audit.json, ../albedo-audit.csv
    py -3 albedo_audit.py sheet     contact sheet of the worst offenders -> sheets/ (not in git)
    py -3 albedo_audit.py all

Cache: albedo_audit/cache/ (not in git). Nothing in either game folder is written: every game file is opened 'rb'.

Shader facts used (vanilla DSR FRPG_Phn_DifSpcBmp______Csd_HemEnv.fpo, PTDE same name, see asm/ and the md):
  DSR wf0  base = (tex*vtx*lerp(DifMapMulCol, SpcMapMulCol, G))^2.2 ; diffCol = base*(1-G)*AO ;
           F0 = sat(AO*lerp(min(0.2*B*lum(SpcMapMulCol),1), base, G)) ; rough = R ; no (1-F) on diffuse
  DSR wf1  diffCol = (tex*vtx*DifMapMulCol)^2.2 ; F0 = sat(spec.rgb*SpcMapMulCol)^2.2 ; rough = A
  PTDE     diffuse = (tex + c156)*c100*vtx * (EnvDif*c86*shadow + hemi), gamma space, no pow
  HemDir3  (DSR and PTDE) gamma-space Phong, albedo*c100, spec.rgb*c101, output saturated
"""
import sys, os, io, re, json, csv, glob, struct, hashlib, collections, math
import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
MRP = os.path.join(HERE, '..', 'metal_roughness_patch')
sys.path.insert(0, MRP)
import souls_io as S                 # noqa: E402
import obj_spec_swap as O            # noqa: E402  (read-only helpers only)
import spec_map_audit as A           # noqa: E402  (decode / classify only; never its stages)

ROOT = O.ROOT
MOD = O.MOD
MAP = os.path.join(ROOT, 'map')
RC4B = os.path.join(MOD, 'rc4_backup')
PTDE_DATA = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
ORIG_MTD = os.path.join(MRP, 'original', 'Mtd.mtdbnd.dcx')
CACHE = os.path.join(HERE, 'cache')
SHEETS = os.path.join(HERE, 'sheets')
OUT_MD = os.path.join(MOD, 'albedo-audit.md')
OUT_JSON = os.path.join(MOD, 'albedo-audit.json')
OUT_CSV = os.path.join(MOD, 'albedo-audit.csv')
AREA_RE = re.compile(r'^m1[0-8]_\d\d_\d\d_\d\d$')
MAXDIM = 256
LAYERS = (('g_Diffuse', 'g_Specular'), ('g_Diffuse_2', 'g_Specular_2'))
SEP = chr(92)


def rel(p):
    return os.path.relpath(p, ROOT).replace(SEP, '/')


def md5(b):
    return hashlib.md5(b).hexdigest()


def jsave(name, obj):
    os.makedirs(CACHE, exist_ok=True)
    json.dump(obj, open(os.path.join(CACHE, name), 'w', encoding='utf8'), indent=1)


def jload(name):
    return json.load(open(os.path.join(CACHE, name), encoding='utf8'))


# ------------------------------------------------------------------ MTDs
def mtd_dict(blob):
    out = {}
    for e in S.bnd3_read(S.maybe_dcx(blob) if blob[:4] == b'DCX\0' and blob[0x28:0x2C] == b'DFLT' else S.dcx_any(blob)):
        base = e['name'].split(SEP)[-1].lower()
        try:
            out.setdefault(base, O.mtd_parse(e['data']))
        except Exception:
            pass
    return out


def pvals(info, name, default):
    if not info:
        return default
    v = info['params'].get(name)
    return v[1] if v and v[1] is not None else default


def mul_cols(info):
    """(DifMapMulCol rgb, SpcMapMulCol rgb, workflow, lighting type, spx) from an MTD."""
    if not info:
        return None
    dc = pvals(info, 'g_DiffuseMapColor', [1, 1, 1])[:3]
    dp = pvals(info, 'g_DiffuseMapColorPower', [1])[0]
    sc = pvals(info, 'g_SpecularMapColor', [1, 1, 1])[:3]
    sp = pvals(info, 'g_SpecularMapColorPower', [1])[0]
    return dict(dif=[round(c * dp, 4) for c in dc], spc=[round(c * sp, 4) for c in sc],
                wf=pvals(info, 'g_MaterialWorkflow', [None])[0], lt=pvals(info, 'g_LightingType', [None])[0],
                spx=info.get('spx'))


def load_mtd_sets(ptde):
    live = {}
    for bn in ('Mtd.mtdbnd.dcx', 'MtdPatch.mtdbnd.dcx'):
        p = os.path.join(ROOT, 'mtd', bn)
        if os.path.exists(p):
            for k, v in mtd_dict(open(p, 'rb').read()).items():
                live.setdefault(k, v)          # Mtd first, MtdPatch fills the rest (as O.load_mtds order)
    van = mtd_dict(open(ORIG_MTD, 'rb').read())
    pt = mtd_dict(ptde.read('/mtd/Mtd.mtdbnd'))
    return live, van, pt


# ------------------------------------------------------------------ texture indices
class Ptde:
    def __init__(self):
        self.a = S.PtdeArchive(PTDE_DATA)
        self._bdt = {}

    def has(self, p):
        return S.from_path_hash(p) in self.a.idx or S.from_path_hash(p + '.dcx') in self.a.idx

    def read(self, p):
        return self.a.read(p)

    def bdt(self, p):
        if p not in self._bdt:
            self._bdt[p] = self.a.read(p)
        return self._bdt[p]


def add_bhd(idx, tree, hp_bytes, bdt_ref, arc):
    for e in O.bhf3_entries(hp_bytes):
        nm = O.basename(e['name'])
        base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
        idx[base.lower()].append(dict(tree=tree, kind='bdt', arc=arc, bdt=bdt_ref, off=e['off'], size=e['size']))


def add_tpf(idx, tree, raw, arc, path):
    for k, t in enumerate(S.tpf_read(S.dcx_any(raw))):
        idx[t['name'].lower()].append(dict(tree=tree, kind='tpf', arc=arc, path=path, k=k))


def build_index(ptde, blocks, areas):
    """name(lower) -> [src]; trees live / vanilla (rc4_backup counterpart, loose tpfs included) / ptde."""
    idx = collections.defaultdict(list)
    for blk in blocks:
        d = os.path.join(MAP, blk)
        for fn in sorted(os.listdir(d)):
            p = os.path.join(d, fn)
            vp = os.path.join(RC4B, 'map', blk, fn)
            if fn.lower().startswith(blk + '_') and fn.lower().endswith('.tpfbhd'):
                add_bhd(idx, 'live', open(p, 'rb').read(), p[:-3] + 'bdt', rel(p))
                v = vp if os.path.exists(vp) else p
                add_bhd(idx, 'vanilla', open(v, 'rb').read(), v[:-3] + 'bdt', rel(v))
                pp = '/map/%s/%s' % (blk, fn)
                if ptde.has(pp):
                    add_bhd(idx, 'ptde', S.dcx_any(ptde.read(pp)), 'PTDE:' + pp[:-3] + 'bdt', 'PTDE' + pp)
            elif fn.lower().endswith('.tpf.dcx'):
                add_tpf(idx, 'live', open(p, 'rb').read(), rel(p), p)
                v = vp if os.path.exists(vp) else p
                add_tpf(idx, 'vanilla', open(v, 'rb').read(), rel(v), v)
                pp = '/map/%s/%s' % (blk, fn[:-4])
                if ptde.has(pp):
                    add_tpf(idx, 'ptde', ptde.read(pp), 'PTDE' + pp, 'PTDE:' + pp)
    for a in areas:
        for p in sorted(glob.glob(os.path.join(MAP, a, '*.tpf.dcx'))):
            fn = os.path.basename(p)
            vp = os.path.join(RC4B, 'map', a, fn)
            add_tpf(idx, 'live', open(p, 'rb').read(), rel(p), p)
            v = vp if os.path.exists(vp) else p
            add_tpf(idx, 'vanilla', open(v, 'rb').read(), rel(v), v)
            pp = '/map/%s/%s' % (a, fn[:-4])
            if ptde.has(pp):
                add_tpf(idx, 'ptde', ptde.read(pp), 'PTDE' + pp, 'PTDE:' + pp)
    return idx


def load_dds(ptde, src, name):
    """-> (tpf format byte, dds bytes)."""
    if src['kind'] == 'bdt':
        if src['bdt'].startswith('PTDE:'):
            blob = ptde.bdt(src['bdt'][5:])
            raw = blob[src['off']:src['off'] + src['size']]
        else:
            with open(src['bdt'], 'rb') as f:
                f.seek(src['off']); raw = f.read(src['size'])
        ts = S.tpf_read(S.dcx_any(raw))
    else:
        raw = ptde.read(src['path'][5:]) if src['path'].startswith('PTDE:') else open(src['path'], 'rb').read()
        ts = S.tpf_read(S.dcx_any(raw))
    hit = [x for x in ts if x['name'].lower() == name.lower()]
    if not hit:
        raise LookupError(name)
    return hit[0]['format'], hit[0]['dds']


def pick(idx, name, tree, area):
    """sources in a tree, the area's loose tpfs first, then its own block, then the rest."""
    blk = area[:3]
    allsrc = idx.get(name.lower(), [])
    srcs = [s for s in allsrc if s['tree'] == tree]
    # outside the own block, prefer the texture's original home: a block where PTDE has the same name
    # (RC4 added same-named, different textures to other blocks, e.g. m12_00_wood_01 in m11_0000)
    home = {s['arc'].replace('PTDE/', '').split('/')[1] for s in allsrc if s['tree'] == 'ptde'}
    srcs.sort(key=lambda s: (0 if ('/%s/' % area) in s['arc'] else 1 if ('/%s/' % blk) in s['arc'] else
                             2 if s['arc'].replace('dsrr shader mod/rc4_backup/', '').replace('PTDE/', '').split('/')[1] in home
                             else 3, s['arc']))
    return srcs


# ------------------------------------------------------------------ decode helpers
def dds_dims(dds):
    h, w = struct.unpack_from('<II', dds, 12)
    return w, h


def decode_to(dds, w, h):
    """decode the first mip with max side <= max(w, h), resized to (w, h) when the aspect differs."""
    img = A.decode(dds, max(w, h))
    if img.shape[1] != w or img.shape[0] != h:
        u8 = (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)
        img = np.asarray(Image.fromarray(u8, 'RGBA').resize((w, h), Image.BILINEAR)).astype(np.float32) / 255
    return img


def target_dims(*dims):
    """common size: the smallest of the inputs, capped at MAXDIM, keeping the first one's aspect."""
    w0, h0 = dims[0]
    m = min([MAXDIM] + [max(w, h) for w, h in dims])
    s = m / max(w0, h0)
    return max(1, int(round(w0 * s))), max(1, int(round(h0 * s)))


LUM = np.array([0.2126, 0.7152, 0.0722], np.float32)


def srgb_lin(x):
    return np.power(np.clip(x, 0, 1), 2.2)          # the shader's own decode (pow 2.2), not the sRGB curve


def hsv_sat(rgb):
    mx, mn = rgb.max(-1), rgb.min(-1)
    return np.where(mx > 1e-4, (mx - mn) / np.maximum(mx, 1e-4), 0)


def hue_vec(rgb):
    """chroma-weighted mean hue as a unit-ish vector (a, b) in an opponent plane."""
    r, g, b = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    a = r - 0.5 * (g + b)
    bb = (math.sqrt(3) / 2) * (g - b)
    return float(a.mean()), float(bb.mean())


def alb_stats(img, mask):
    rgb = img[..., :3][mask]
    if len(rgb) == 0:
        rgb = img[..., :3].reshape(-1, 3)
    lin = srgb_lin(rgb)
    ls = rgb @ LUM                                   # sRGB-space luma
    ll = lin @ LUM
    sat = hsv_sat(rgb)
    ha, hb = hue_vec(rgb)
    return dict(lin=float(ll.mean()), srgb=float(ls.mean()), sat=float(sat.mean()),
                p5=float(np.percentile(ls, 5)), p50=float(np.percentile(ls, 50)), p95=float(np.percentile(ls, 95)),
                p99=float(np.percentile(ls, 99)), hue=(ha, hb), n=int(len(rgb)))


def alpha_mask(img):
    a = img[..., 3]
    if (a < 0.5).mean() > 0.02 and (a >= 0.5).mean() > 0.02:
        return a >= 0.5
    return np.ones(a.shape, bool)


# ------------------------------------------------------------------ stage: collect
def areas_blocks():
    areas = sorted(d for d in os.listdir(MAP) if AREA_RE.match(d) and os.path.isdir(os.path.join(MAP, d)))
    blocks = sorted({a[:3] for a in areas})
    return areas, blocks


def collect():
    ptde = Ptde()
    areas, blocks = areas_blocks()
    live, van, pt = load_mtd_sets(ptde)
    mats = []
    nfl = 0
    for a in areas:
        for p in sorted(glob.glob(os.path.join(MAP, a, '*.flver.dcx'))):
            if '.bak' in p.lower():
                continue
            fn = os.path.basename(p)
            try:
                f = A.flver_of(open(p, 'rb').read())
            except Exception as ex:
                print('skip', rel(p), ex); continue
            nfl += 1
            vp = os.path.join(RC4B, 'map', a, fn)
            fv = None
            if os.path.exists(vp):
                try:
                    fv = A.flver_of(open(vp, 'rb').read())
                except Exception:
                    fv = None
            fp = None
            raw = ptde.read('/map/%s/%s' % (a, fn[:-4]))
            if raw:
                try:
                    fp = O.flver_parse(S.dcx_any(raw))
                except Exception:
                    fp = None
            for m in f['materials']:
                tx = A.mat_textures(m)
                if 'g_Diffuse' not in tx:
                    continue
                mtd = O.basename(m['mtd'])
                pm = None
                if fp and m['i'] < len(fp['materials']) and fp['materials'][m['i']]['name'] == m['name']:
                    pm = fp['materials'][m['i']]
                vm = fv['materials'][m['i']] if fv and m['i'] < len(fv['materials']) else None
                pmtd = O.basename(pm['mtd']) if pm else None
                mats.append(dict(area=a, file=rel(p), i=m['i'], name=m['name'], mtd=mtd, tex=tx,
                                 rc4_flver=bool(fv), mtd_vanilla=O.basename(vm['mtd']) if vm else None,
                                 ptde_mtd=pmtd, ptde_tex=A.mat_textures(pm) if pm else None,
                                 mul_live=mul_cols(live.get(mtd.lower())), mul_van=mul_cols(van.get(mtd.lower())),
                                 mul_ptde=mul_cols(pt.get(pmtd.lower())) if pmtd else None,
                                 mul_ptde_same=mul_cols(pt.get(mtd.lower()))))
    jsave('mats.json', dict(mats=mats, areas=areas, blocks=blocks))
    print('flvers', nfl, 'materials with g_Diffuse', len(mats))


# ------------------------------------------------------------------ stage: port (albedo DSR vs PTDE)

def compare(dds, pdds):
    """decoded comparison at a matched mip (<= MAXDIM, detail) and at 64 px (tone / colour only)."""
    w, h = dds_dims(dds); pw, ph = dds_dims(pdds)
    out = {}
    for tag, cap in (('', MAXDIM), ('64', 64)):
        tw, th = target_dims((w, h), (pw, ph))
        s = min(1.0, cap / max(tw, th)); tw, th = max(1, int(tw * s)), max(1, int(th * s))
        di = decode_to(dds, tw, th); pi = decode_to(pdds, tw, th)
        mask = alpha_mask(pi) & alpha_mask(di)
        d = di[..., :3][mask] - pi[..., :3][mask]
        out['mae' + tag] = float(np.abs(d).mean())
        out['bias' + tag] = [float(x) for x in d.mean(0)]
        if tag == '64':
            # dsr = gain * ptde + offset on sRGB luma (tone curve change) and the saturation shift
            a, b = (di[..., :3][mask] @ LUM), (pi[..., :3][mask] @ LUM)
            if b.std() > 1e-3:
                gain, off = np.polyfit(b, a, 1)
                out['gain64'], out['off64'] = float(gain), float(off)
            out['sat64'] = float(hsv_sat(di[..., :3][mask]).mean() - hsv_sat(pi[..., :3][mask]).mean())
            out['lin64'] = float((srgb_lin(di[..., :3][mask]) @ LUM).mean() / max((srgb_lin(pi[..., :3][mask]) @ LUM).mean(), 1e-4))
        if tag == '':
            a, b = (di[..., :3][mask] @ LUM), (pi[..., :3][mask] @ LUM)
            out['corr'] = float(np.corrcoef(a, b)[0, 1]) if a.std() > 1e-3 and b.std() > 1e-3 else None
            out['dsr'] = alb_stats(di, mask); out['ptde'] = alb_stats(pi, mask)
            out['dsr_alpha_mean'] = float(di[..., 3].mean()); out['ptde_alpha_mean'] = float(pi[..., 3].mean())
    return out


def port_class(c, same_dims):
    """identical / re-encoded / resized: a port; adjusted: same picture, tone or colour moved (64 px);
    redetailed: same tone at 64 px but new detail at full size (upscale / repaint); different: other picture."""
    if c['mae'] < 0.004:
        return 'identical' if same_dims else 'resized-identical'
    tone = c['mae64'] < 0.02 and max(abs(x) for x in c['bias64']) < 0.01
    if c['mae'] < 0.025 and tone and (c['corr'] or 1) > 0.97:
        return 're-encoded' if same_dims else 'resized'
    if tone:
        return 'redetailed'
    if (c['corr'] or 0) > 0.85 and c['mae64'] < 0.08:
        return 'adjusted'
    return 'different'

def port():
    ptde = Ptde()
    M = jload('mats.json')
    idx = build_index(ptde, M['blocks'], M['areas'])
    want = collections.OrderedDict()
    for m in M['mats']:
        for dsl, _ in LAYERS:
            n = m['tex'].get(dsl)
            if n:
                want.setdefault((n.lower(), m['area']), n)
    out = {}
    seen = {}
    for (nl, area), n in want.items():
        res = dict(name=n, area=area)
        got = {}
        for tree in ('live', 'vanilla', 'ptde'):
            cands = pick(idx, n, tree, area)
            if tree != 'live' and 'live' in got:
                # same container as the live copy first (names repeat across blocks with different content)
                la = got['live'][0]['arc']
                tail = la.split('/', 1)[-1] if not la.startswith('map/') else la
                cands.sort(key=lambda s_: 0 if s_['arc'].replace('PTDE/', '').endswith(tail.split('/')[-1]) and
                           ('/%s/' % la.split('/')[1]) in s_['arc'] else 1)
                res.setdefault('arc_match', {})
            for s in cands:
                try:
                    fb, dds = load_dds(ptde, s, n)
                except LookupError:
                    continue
                got[tree] = (s, fb, dds)
                if tree != 'live' and 'live' in got:
                    res['arc_match'][tree] = s['arc'].replace('PTDE/', '').split('/')[-1] == got['live'][0]['arc'].split('/')[-1]
                break
        if 'live' not in got:
            res['status'] = 'no live texture'
            out['%s|%s' % (nl, area)] = res; continue
        s, fb, dds = got['live']
        key = (md5(dds), md5(got['ptde'][2]) if 'ptde' in got else None)
        if key in seen:                          # same bytes already measured (shared block texture)
            r2 = dict(out[seen[key]]); r2['area'] = area
            out['%s|%s' % (nl, area)] = r2; continue
        w, h = dds_dims(dds)
        res.update(arc=s['arc'], label=O.fmt_label(fb, dds), w=w, h=h, md5=md5(dds),
                   mips=max(1, struct.unpack_from('<I', dds, 28)[0]))
        if 'vanilla' in got:
            vd = got['vanilla'][2]
            res['vanilla_md5'] = md5(vd); res['vanilla_arc'] = got['vanilla'][0]['arc']
            res['rc4'] = md5(vd) != md5(dds)
            res['vanilla_label'] = O.fmt_label(got['vanilla'][1], vd); res['vanilla_wh'] = dds_dims(vd)
        if 'ptde' not in got:
            res['status'] = 'no ptde texture'
            img = decode_to(dds, *target_dims((w, h)))
            res['dsr'] = alb_stats(img, alpha_mask(img))
            out['%s|%s' % (nl, area)] = res; seen[key] = '%s|%s' % (nl, area); continue
        ps, pfb, pdds = got['ptde']
        pw, ph = dds_dims(pdds)
        res.update(ptde_arc=ps['arc'], ptde_label=O.fmt_label(pfb, pdds), ptde_w=pw, ptde_h=ph)
        try:
            c = compare(dds, pdds)
        except Exception as ex:
            res['status'] = 'decode error %s' % ex
            out['%s|%s' % (nl, area)] = res; continue
        res.update(c)
        res['size_ratio'] = round(max(w, h) / max(pw, ph), 3)
        res['status'] = port_class(c, (w, h) == (pw, ph))
        if res.get('rc4') and 'vanilla' in got:
            try:
                cv = compare(got['vanilla'][2], pdds)
                res['vanilla_vs_ptde'] = dict(status=port_class(cv, tuple(res['vanilla_wh']) == (pw, ph)),
                                              **{k: cv.get(k) for k in ('mae', 'mae64', 'bias64', 'corr', 'dsr', 'lin64', 'sat64', 'gain64', 'off64')})
                cl = compare(dds, got['vanilla'][2])
                res['live_vs_vanilla'] = dict(status=port_class(cl, True), **{k: cl.get(k) for k in ('mae', 'mae64', 'bias64', 'corr', 'lin64', 'sat64')})
            except Exception as ex:
                res['vanilla_vs_ptde'] = dict(status='decode error %s' % ex)
        out['%s|%s' % (nl, area)] = res
        seen[key] = '%s|%s' % (nl, area)
    jsave('port.json', out)
    print('albedo textures', len(out), collections.Counter(r['status'] for r in out.values()))


# ------------------------------------------------------------------ stage: energy
def engine_wf(label, mtd_wf):
    f = A.fmt_class(label)
    return f, ('packed' if mtd_wf == 0 else 'ptde' if mtd_wf == 1 else f)


def energy_metrics(alb, spec, wf, prog, dif, spc):
    """alb, spec: HxWx4 float (same size). wf: 'packed' / 'ptde'. prog: 'HemEnv' / 'HemDir3'."""
    mask = alpha_mask(alb)
    t = np.clip(alb[..., :3], 0, 1)
    dif = np.array(dif, np.float32); spc = np.array(spc, np.float32)
    r, g, b, ao = spec[..., 0], spec[..., 1], spec[..., 2], spec[..., 3]
    out = dict(n=int(mask.sum()))
    eff = np.clip(t * dif, 0, None)                 # gamma-space effective albedo (multiplier inside the pow)
    effl = eff @ LUM
    m = mask
    rawl = t @ LUM
    # authoring range on the texture itself (30-240 sRGB), the shader's effective albedo separately
    out['raw_srgb'] = float(rawl[m].mean())
    out['dark_frac'] = float((rawl[m] < 30 / 255).mean())
    out['white_frac'] = float((rawl[m] > 240 / 255).mean())
    out['lin_gt09_frac'] = float((np.power(t, 2.2).max(-1)[m] > 0.9).mean())
    out['eff_srgb'] = float(effl[m].mean())
    out['eff_lin'] = float((np.power(np.clip(eff, 0, 1), 2.2) @ LUM)[m].mean())
    out['eff_lin_gt09_frac'] = float((np.power(np.clip(eff, 0, 1), 2.2).max(-1)[m] > 0.9).mean())
    if prog == 'HemDir3':
        # gamma-space Phong: diffuse = eff, spec colour = spec.rgb*c101; both full weight
        sc = np.clip(spec[..., :3] * spc, 0, None) @ LUM
        tot = effl + sc
        out.update(kind='HemDir3', spec_mean=float(sc[m].mean()), sum_gt1=float((tot[m] > 1).mean()),
                   sum_gt09=float((tot[m] > 0.9).mean()), sum_p99=float(np.percentile(tot[m], 99)))
        return out
    if wf == 'packed':
        G = g
        base = np.power(np.clip(t * (dif + (spc - dif) * G[..., None]), 0, None), 2.2)
        rho = (base * ((1 - G) * ao)[..., None]) @ LUM
        f0d = np.minimum(0.2 * b * max(float(spc @ LUM), 1e-3), 1)
        F0 = np.clip(ao[..., None] * (f0d[..., None] + (base - f0d[..., None]) * G[..., None]), 0, 1) @ LUM
        tot = rho + F0
        metal = (G > 0.5) & m
        diel = (G <= 0.5) & m
        out.update(kind='packed', rho=float(rho[m].mean()), f0=float(F0[m].mean()),
                   sum_gt1=float((tot[m] > 1).mean()), sum_gt09=float((tot[m] > 0.9).mean()),
                   sum_p99=float(np.percentile(tot[m], 99)), metal_frac=float(metal.mean() / max(m.mean(), 1e-6)),
                   partial_metal_frac=float((((G > 0.15) & (G < 0.85)) & m).mean() / max(m.mean(), 1e-6)))
        bl = base @ LUM
        if metal.sum():
            out['metal_base_lin'] = float(bl[metal].mean())
            out['metal_srgb'] = float(effl[metal].mean())
            out['dim_metal_frac'] = float((bl[metal] < 0.2).mean())   # metal F0 < 0.2 (real metals 0.5-0.98)
        else:
            out['metal_base_lin'] = None; out['metal_srgb'] = None; out['dim_metal_frac'] = 0.0
        # dielectric: high reflectance together with bright albedo
        hot = diel & (b > 0.4) & (bl > 0.5)
        out['hot_diel_frac'] = float(hot.sum() / max(diel.sum(), 1))
        out['diel_f0_mean'] = float(f0d[diel].mean()) if diel.sum() else None
        # baked lighting heuristics (albedo already holds AO / highlights that the shader adds again)
        al = effl[m]
        out['corr_alb_ao'] = _corr(al, ao[m])
        out['corr_alb_gloss'] = _corr(al, 1 - r[m])
        out['ao_mean'] = float(ao[m].mean())
        out['rough_mean'] = float(r[m].mean())
    else:
        base = np.power(np.clip(t * dif, 0, None), 2.2)
        rho = base @ LUM
        F0c = np.power(np.clip(spec[..., :3] * spc, 0, 1), 2.2)
        F0 = F0c @ LUM
        tot = rho + F0
        out.update(kind='ptde', rho=float(rho[m].mean()), f0=float(F0[m].mean()),
                   sum_gt1=float((tot[m] > 1).mean()), sum_gt09=float((tot[m] > 0.9).mean()),
                   sum_p99=float(np.percentile(tot[m], 99)),
                   hot_diel_frac=float(((F0 > 0.08) & (rho > 0.5))[m].mean()),
                   corr_alb_gloss=_corr(effl[m], spec[..., 3][m]), rough_mean=float(spec[..., 3][m].mean()))
    # bright desaturated tail (baked specular highlight) in the albedo itself
    tail = effl[m] >= np.percentile(effl[m], 99)
    sat = hsv_sat(eff[m])
    out['tail_gap'] = float(np.percentile(effl[m], 99) - np.percentile(effl[m], 50))
    out['tail_desat'] = float(sat[~tail].mean() - sat[tail].mean()) if tail.sum() and (~tail).sum() else 0.0
    return out


def _corr(u, v):
    su, sv = u.std(), v.std()
    return float(((u - u.mean()) * (v - v.mean())).mean() / (su * sv)) if su > 1e-3 and sv > 1e-3 else None


def energy():
    ptde = Ptde()
    M = jload('mats.json')
    idx = build_index(ptde, M['blocks'], M['areas'])
    groups = collections.OrderedDict()
    for m in M['mats']:
        mul = m['mul_live'] or dict(dif=[1, 1, 1], spc=[1, 1, 1], wf=None, lt=None, spx=None)
        for li, (dsl, ssl) in enumerate(LAYERS):
            dn, sn = m['tex'].get(dsl), m['tex'].get(ssl)
            if not dn or not sn:
                continue
            k = (dn.lower(), sn.lower(), m['area'][:3], json.dumps(mul['dif']), json.dumps(mul['spc']), mul['wf'], mul['lt'])
            g = groups.setdefault(k, dict(alb=dn, spec=sn, area=m['area'], areas=collections.Counter(), mul=mul,
                                          slots=0, mtds=collections.Counter(), files=set(), layer=li + 1))
            g['slots'] += 1; g['mtds'][m['mtd']] += 1; g['files'].add(m['file']); g['areas'][m['area']] += 1
    tex_cache = {}

    def get(name, area, tree):
        k = (name.lower(), area[:3], tree)
        if k not in tex_cache:
            tex_cache[k] = None
            for s in pick(idx, name, tree, area):
                try:
                    fb, dds = load_dds(ptde, s, name)
                except LookupError:
                    continue
                tex_cache[k] = (s['arc'], O.fmt_label(fb, dds), dds)
                break
        return tex_cache[k]
    rows = []
    for k, g in groups.items():
        a = get(g['alb'], g['area'], 'live'); s = get(g['spec'], g['area'], 'live')
        row = dict(alb=g['alb'], spec=g['spec'], block=g['area'][:3], areas=dict(g['areas']), slots=g['slots'],
                   files=len(g['files']), mtds=dict(g['mtds']), layer=g['layer'], dif=g['mul']['dif'],
                   spc=g['mul']['spc'], mtd_wf=g['mul']['wf'], lt=g['mul']['lt'], spx=g['mul']['spx'])
        if not a or not s:
            row['status'] = 'missing ' + ('albedo' if not a else 'spec'); rows.append(row); continue
        va = get(g['alb'], g['area'], 'vanilla'); vs = get(g['spec'], g['area'], 'vanilla')
        row.update(alb_arc=a[0], alb_label=a[1], spec_arc=s[0], spec_label=s[1],
                   alb_rc4=bool(va and md5(va[2]) != md5(a[2])), spec_rc4=bool(vs and md5(vs[2]) != md5(s[2])))
        fwf, mwf = engine_wf(s[1], g['mul']['wf'])
        row['wf_format'] = fwf; row['wf_mtd'] = mwf
        prog = 'HemDir3' if g['mul']['lt'] == 1 else 'HemEnv'
        row['prog'] = prog
        try:
            aw, ah = dds_dims(a[2]); sw, sh = dds_dims(s[2])
            tw, th = target_dims((aw, ah), (sw, sh))
            ai = decode_to(a[2], tw, th); si = decode_to(s[2], tw, th)
            sst = A.channel_stats(A.decode(s[2]))
            row['spec_class'] = A.classify(sst)
            wf = fwf if fwf != 'unknown' else mwf
            row['wf'] = wf
            row.update(energy_metrics(ai, si, wf, prog, g['mul']['dif'], g['mul']['spc']))
            if fwf != mwf and fwf != 'unknown' and prog == 'HemEnv':
                alt = energy_metrics(ai, si, mwf, prog, g['mul']['dif'], g['mul']['spc'])
                row['alt_sum_gt1'] = alt.get('sum_gt1'); row['alt_kind'] = alt.get('kind')
            row['status'] = 'ok'
        except Exception as ex:
            row['status'] = 'error %s' % ex
        rows.append(row)
    jsave('energy.json', rows)
    print('pairs', len(rows), collections.Counter(r['status'].split(' ')[0] for r in rows))


# ------------------------------------------------------------------ stage: report
def sev(r):
    """(score, reasons) of one albedo/spec pair; score weights the share of bad texels by slot count."""
    if r.get('status') != 'ok':
        return 0, []
    why, sc = [], 0.0
    if r.get('sum_gt1', 0) > 0.01:
        why.append('diffuse+F0 > 1 on %.0f%% texels' % (100 * r['sum_gt1'])); sc += 3 * r['sum_gt1']
    if r.get('kind') == 'packed' and r.get('metal_frac', 0) > 0.05 and r.get('dim_metal_frac', 0) > 0.5:
        why.append('metal %.0f%% of texels, %.0f%% of them F0 < 0.2 (albedo sRGB %.2f)'
                   % (100 * r['metal_frac'], 100 * r['dim_metal_frac'], r['metal_srgb']))
        sc += r['metal_frac'] * r['dim_metal_frac']
    if r.get('hot_diel_frac', 0) > 0.02:
        why.append('bright albedo + high reflectance on %.0f%% of dielectric texels' % (100 * r['hot_diel_frac']))
        sc += r['hot_diel_frac']
    if r.get('dark_frac', 0) > 0.25:
        why.append('albedo < 30 sRGB on %.0f%%' % (100 * r['dark_frac'])); sc += 0.3 * r['dark_frac']
    if r.get('white_frac', 0) > 0.02 or r.get('lin_gt09_frac', 0) > 0.02:
        why.append('albedo > 240 sRGB on %.0f%% (lin > 0.9 on %.0f%%)' % (100 * r['white_frac'], 100 * r['lin_gt09_frac']))
        sc += r['white_frac'] + r['lin_gt09_frac']
    if r.get('corr_alb_ao') is not None and r['corr_alb_ao'] > 0.5 and r.get('ao_mean', 1) < 0.9:
        why.append('albedo tracks AO (r %.2f, AO mean %.2f): AO baked twice' % (r['corr_alb_ao'], r['ao_mean']))
        sc += 0.3 * r['corr_alb_ao'] * (1 - r['ao_mean'])
    if r.get('kind') == 'ptde' and r.get('corr_alb_gloss') is not None and r['corr_alb_gloss'] > 0.6:
        why.append('albedo bright where glossy (r %.2f): baked highlight?' % r['corr_alb_gloss']); sc += 0.1 * r['corr_alb_gloss']
    if r.get('tail_gap', 0) > 0.45 and r.get('tail_desat', 0) > 0.1:
        why.append('desaturated bright tail (p99-p50 %.2f): baked highlight?' % r['tail_gap']); sc += 0.1
    return sc * math.log2(1 + r['slots']), why


def ratio(a, b):
    return a / b if b > 1e-6 else None


def report():
    M = jload('mats.json')
    P = jload('port.json')
    E = jload('energy.json')
    mats = M['mats']
    # ---- step 2a: port classes
    pr = [r for r in P.values() if 'status' in r]
    uniq = {}
    for r in pr:
        uniq.setdefault((r['name'].lower(), r.get('md5')), r)
    pu = list(uniq.values())
    port_cnt = collections.Counter(r['status'] for r in pu)
    paired = [r for r in pu if 'ptde' in r and 'dsr' in r]

    def agg(rs):
        if not rs:
            return None
        lr = [r['dsr']['lin'] / r['ptde']['lin'] for r in rs if r['ptde']['lin'] > 0.005]
        sr = [r['dsr']['sat'] - r['ptde']['sat'] for r in rs]
        return dict(n=len(rs), lin_ratio_median=float(np.median(lr)) if lr else None,
                    lin_ratio_p10=float(np.percentile(lr, 10)) if lr else None,
                    lin_ratio_p90=float(np.percentile(lr, 90)) if lr else None,
                    lin_ratio_pooled=float(sum(r['dsr']['lin'] for r in rs) / max(sum(r['ptde']['lin'] for r in rs), 1e-6)),
                    srgb_diff_mean=float(np.mean([r['dsr']['srgb'] - r['ptde']['srgb'] for r in rs])),
                    sat_diff_mean=float(np.mean(sr)), sat_diff_median=float(np.median(sr)),
                    mae_median=float(np.median([r['mae'] for r in rs])))
    by_rc4 = {'all': agg(paired), 'rc4': agg([r for r in paired if r.get('rc4')]),
              'vanilla': agg([r for r in paired if not r.get('rc4')])}
    by_block = {}
    for r in paired:
        by_block.setdefault(r['area'][:3], []).append(r)
    by_block = {k: agg(v) for k, v in sorted(by_block.items())}
    not_ports = sorted([r for r in paired if r['status'] in ('adjusted', 'different')], key=lambda r: -r['mae'])
    resized = [r for r in paired if r['status'].startswith('resized')]
    srgb_fmt = collections.Counter(r.get('label', '').split(' ')[-1] for r in pu)
    rc4_alb = [r for r in pu if r.get('rc4')]
    # ---- step 2b: MTD multipliers. Reference MTD per material: the PTDE FLVER's MTD when the PTDE FLVER was
    # found, else the pre-swap MTD (map_spec_swap / hand swaps) or the vanilla DSR FLVER's MTD; its multiplier
    # is read from PTDE's Mtd.mtdbnd (same name), else DSR vanilla Mtd.mtdbnd.
    live_m, van_m, pt_m = load_mtd_sets(Ptde())
    old = {}
    msa = os.path.join(MOD, 'map-spec-audit.json')
    if os.path.exists(msa):
        for sw in json.load(open(msa, encoding='utf8')).get('swaps', []):
            old[(sw['file'].lower(), sw['mat'])] = sw['old']
    rows_p = os.path.join(MRP, 'work', 'specaudit', 'rows.json')   # read only
    if os.path.exists(rows_p):
        for rw in json.load(open(rows_p, encoding='utf8'))['rows']:
            if rw['src'] in ('map', 'hand'):
                old.setdefault((rw['file'].lower(), rw['mat']), rw['old'])
    mul_rows = collections.Counter()
    mul_diff = []
    lin_gain = []
    area_gain = {}
    for m in mats:
        L = m['mul_live']
        pre = m['ptde_mtd'] or old.get((m['file'].lower(), m['i'])) or m['mtd_vanilla'] or m['mtd']
        src = 'ptde flver' if m['ptde_mtd'] else 'swap old' if (m['file'].lower(), m['i']) in old else             'vanilla flver' if m['mtd_vanilla'] else 'same mtd'
        R = mul_cols(pt_m.get(pre.lower())) or mul_cols(van_m.get(pre.lower()))
        RV = mul_cols(van_m.get(pre.lower()))
        m['ref_mtd'], m['ref_src'] = pre, src
        if L and R:
            g_ = (float(np.dot(L['dif'], LUM)) / max(float(np.dot(R['dif'], LUM)), 1e-4)) ** 2.2
            if abs(g_ - 1) > 0.05:
                k_ = (m['area'], 'up' if g_ > 1 else 'down')
                area_gain[k_] = area_gain.get(k_, 0) + 1
                # who changed the MTD: this mod's _Spec swaps, RC4's FLVERs, or QLOC (vanilla DSR FLVER != PTDE)
                key = (m['file'].lower(), m['i'])
                if key in old:
                    cause = 'mod _Spec swap'
                elif m['mtd_vanilla'] and m['mtd_vanilla'].lower() != m['mtd'].lower():
                    cause = 'RC4 FLVER'
                elif pre.lower() != m['mtd'].lower():
                    cause = 'QLOC (DSR FLVER MTD != PTDE)'
                else:
                    cause = 'same MTD name, value changed'
                mul_rows['gain %s: %s' % ('up' if g_ > 1 else 'down', cause)] += 1
        if RV and R and any(abs(a - b) > 1e-3 for a, b in zip(RV['dif'], R['dif'])):
            mul_rows['reference MTD: PTDE and DSR-vanilla values differ'] += 1
        if not L or not R:
            mul_rows['no reference mtd'] += 1; continue
        same = all(abs(a - b) < 1e-3 for a, b in zip(L['dif'], R['dif']))
        mul_rows['DifMul same' if same else 'DifMul differs'] += 1
        g = (float(np.dot(L['dif'], LUM)) / max(float(np.dot(R['dif'], LUM)), 1e-4)) ** 2.2
        lin_gain.append(g)
        if not same:
            mul_diff.append((m['mtd'], pre, src, tuple(L['dif']), tuple(R['dif'])))
    mul_diff_c = collections.Counter(mul_diff)
    lin_gain = np.array(lin_gain)
    mul_rows['linear diffuse gain vs reference: mean %.3f, >1.05 on %d, <0.95 on %d materials' % (
        lin_gain.mean(), int((lin_gain > 1.05).sum()), int((lin_gain < 0.95).sum()))] = len(lin_gain)
    dif_vals = collections.Counter(tuple(m['mul_live']['dif']) for m in mats if m['mul_live'])
    # ---- step 3
    ok = [r for r in E if r.get('status') == 'ok']
    for r in ok:
        r['score'], r['why'] = sev(r)
    ok.sort(key=lambda r: -r['score'])
    viol = [r for r in ok if r.get('sum_gt1', 0) > 0.01]
    kinds = collections.Counter(r.get('kind') for r in ok)

    def wsum(rs, key):
        return sum(r.get(key, 0) * r['n'] * r['slots'] for r in rs) / max(sum(r['n'] * r['slots'] for r in rs), 1)
    e_sum = dict(pairs=len(E), measured=len(ok), kinds=dict(kinds),
                 slots=sum(r['slots'] for r in ok),
                 viol_pairs=len(viol), viol_slots=sum(r['slots'] for r in viol),
                 texel_sum_gt1=wsum(ok, 'sum_gt1'), texel_sum_gt09=wsum(ok, 'sum_gt09'),
                 by_kind={k: dict(pairs=len([r for r in ok if r.get('kind') == k]),
                                  viol_pairs=len([r for r in viol if r.get('kind') == k]),
                                  texel_sum_gt1=wsum([r for r in ok if r.get('kind') == k], 'sum_gt1'),
                                  rho=wsum([r for r in ok if r.get('kind') == k], 'rho'),
                                  f0=wsum([r for r in ok if r.get('kind') == k], 'f0')) for k in kinds},
                 dim_metal_pairs=len([r for r in ok if r.get('metal_frac', 0) > 0.05 and r.get('dim_metal_frac', 0) > 0.5]),
                 metal_pairs=len([r for r in ok if r.get('metal_frac', 0) > 0.05]),
                 hot_diel_pairs=len([r for r in ok if r.get('hot_diel_frac', 0) > 0.02]),
                 dark_pairs=len([r for r in ok if r.get('dark_frac', 0) > 0.25]),
                 white_pairs=len([r for r in ok if r.get('white_frac', 0) > 0.02 or r.get('lin_gt09_frac', 0) > 0.02]),
                 ao_baked_pairs=len([r for r in ok if r.get('corr_alb_ao') is not None and r['corr_alb_ao'] > 0.5 and r.get('ao_mean', 1) < 0.9]),
                 gloss_baked_pairs=len([r for r in ok if r.get('corr_alb_gloss') is not None and r['corr_alb_gloss'] > 0.5]),
                 wf_disagree=len([r for r in ok if r['wf_format'] != r['wf_mtd'] and r['prog'] == 'HemEnv']),
                 rc4_spec_pairs=len([r for r in ok if r['spec_rc4']]), rc4_alb_pairs=len([r for r in ok if r['alb_rc4']]))
    by_area = {}
    for r in ok:
        b = by_area.setdefault(r['block'], dict(pairs=0, slots=0, viol=0, dim_metal=0, ao_baked=0, flagged=0))
        b['pairs'] += 1; b['slots'] += r['slots']; b['viol'] += r.get('sum_gt1', 0) > 0.01
        b['dim_metal'] += r.get('metal_frac', 0) > 0.05 and r.get('dim_metal_frac', 0) > 0.5
        b['ao_baked'] += bool(r.get('corr_alb_ao') is not None and r['corr_alb_ao'] > 0.5 and r.get('ao_mean', 1) < 0.9)
        b['flagged'] += bool(r['why'])
    res = dict(date='2026-11-22', port=dict(counts=dict(port_cnt), unique=len(pu), paired=len(paired), agg=by_rc4,
                                            by_block=by_block, formats=dict(srgb_fmt), rc4_albedos=len(rc4_alb),
                                            not_ports=[_slim_port(r) for r in not_ports],
                                            resized=[_slim_port(r) for r in resized[:60]]),
               mtd=dict(counts=dict(mul_rows), by_area={'%s %s' % k: v for k, v in sorted(area_gain.items())}, live_dif_values={str(k): v for k, v in dif_vals.most_common(20)},
                        differs=[dict(mtd=a, ref_mtd=b, ref_src=sr, live=list(c), ref=list(d), lin_gain=round((float(np.dot(c, LUM)) / max(float(np.dot(d, LUM)), 1e-4)) ** 2.2, 3), n=n) for (a, b, sr, c, d), n in mul_diff_c.most_common(60)]),
               energy=e_sum, by_area=by_area, worst=[_slim(r) for r in ok[:60]])
    json.dump(res, open(OUT_JSON, 'w', encoding='utf8'), indent=1)
    cols = ['score', 'alb', 'spec', 'block', 'slots', 'files', 'layer', 'prog', 'wf', 'wf_format', 'wf_mtd', 'mtd_wf', 'lt',
            'alb_label', 'spec_label', 'spec_class', 'alb_rc4', 'spec_rc4', 'dif', 'spc', 'eff_srgb', 'rho', 'f0',
            'sum_gt1', 'sum_gt09', 'sum_p99', 'metal_frac', 'metal_srgb', 'dim_metal_frac', 'hot_diel_frac', 'dark_frac',
            'white_frac', 'lin_gt09_frac', 'corr_alb_ao', 'ao_mean', 'corr_alb_gloss', 'rough_mean', 'tail_gap',
            'tail_desat', 'alb_arc', 'spec_arc', 'mtds', 'why']
    with open(OUT_CSV, 'w', newline='', encoding='utf8') as f:
        w = csv.writer(f)
        w.writerow(cols)
        for r in ok:
            w.writerow([_fmt(r.get(c)) for c in cols])
    write_md(res, ok, paired)
    print('report written', OUT_MD)


def _fmt(v):
    if isinstance(v, float):
        return round(v, 4)
    if isinstance(v, (list, dict)):
        return json.dumps(v, ensure_ascii=False)
    return v


def _slim(r):
    keys = ('score', 'alb', 'spec', 'block', 'areas', 'slots', 'files', 'prog', 'wf', 'wf_format', 'wf_mtd', 'alb_label',
            'spec_label', 'spec_class', 'alb_rc4', 'spec_rc4', 'dif', 'spc', 'eff_srgb', 'rho', 'f0', 'sum_gt1', 'metal_frac',
            'metal_srgb', 'dim_metal_frac', 'hot_diel_frac', 'dark_frac', 'white_frac', 'corr_alb_ao', 'ao_mean',
            'corr_alb_gloss', 'alb_arc', 'spec_arc', 'mtds', 'why')
    return {k: (round(r[k], 4) if isinstance(r.get(k), float) else r.get(k)) for k in keys}


def _slim_port(r):
    return dict(name=r['name'], area=r['area'], status=r['status'], arc=r.get('arc'), label=r.get('label'),
                wh=[r.get('w'), r.get('h')], ptde_wh=[r.get('ptde_w'), r.get('ptde_h')], ptde_label=r.get('ptde_label'),
                mae=round(r.get('mae', 0), 4), corr=r.get('corr') and round(r['corr'], 3), rc4=r.get('rc4'),
                lin_ratio=round(r['dsr']['lin'] / r['ptde']['lin'], 3) if r['ptde']['lin'] > 0.005 else None,
                sat_diff=round(r['dsr']['sat'] - r['ptde']['sat'], 3))


def write_md(res, ok, paired):
    # the narrative lives in the hand-written report; this writes the generated tables next to it
    L = []
    p = res['port']
    L.append('<!-- generated by albedo_audit/albedo_audit.py report -->')
    L.append('### Port check (unique albedo textures, live DSR vs PTDE at a matched mip <= %d px)\n' % MAXDIM)
    L.append('| class | textures |\n|---|---|')
    for k, v in sorted(p['counts'].items(), key=lambda x: -x[1]):
        L.append('| %s | %d |' % (k, v))
    L.append('\nAlbedo DDS formats (live): ' + ', '.join('%s %d' % kv for kv in sorted(p['formats'].items(), key=lambda x: -x[1])))
    L.append('\n| set | n | lin ratio median (p10-p90) | pooled lin ratio | sRGB mean diff | saturation diff | MAE median |\n|---|---|---|---|---|---|---|')
    for k, a in list(p['agg'].items()) + [('block ' + b, v) for b, v in p['by_block'].items()]:
        if a:
            L.append('| %s | %d | %.3f (%.3f-%.3f) | %.3f | %+.4f | %+.4f | %.4f |' % (
                k, a['n'], a['lin_ratio_median'] or 0, a['lin_ratio_p10'] or 0, a['lin_ratio_p90'] or 0,
                a['lin_ratio_pooled'], a['srgb_diff_mean'], a['sat_diff_mean'], a['mae_median']))
    L.append('\nNot ports (decoded image differs from PTDE beyond re-encode noise):\n')
    L.append('| texture | area | class | DSR | PTDE | MAE | corr | lin ratio | sat diff | RC4 |\n|---|---|---|---|---|---|---|---|---|---|')
    for r in p['not_ports'][:40]:
        L.append('| %s | %s | %s | %s %sx%s | %s %sx%s | %.3f | %s | %s | %+.3f | %s |' % (
            r['name'], r['area'], r['status'], r['label'], r['wh'][0], r['wh'][1], r['ptde_label'], r['ptde_wh'][0],
            r['ptde_wh'][1], r['mae'], r['corr'], r['lin_ratio'], r['sat_diff'], 'RC4' if r['rc4'] else ''))
    m = res['mtd']
    L.append('\n### MTD diffuse multiplier (g_DiffuseMapColor x Power), live DSR vs the reference MTD\n')
    L.append(', '.join('%s %d' % kv for kv in m['counts'].items()))
    L.append('\nMaterials with |linear gain - 1| > 5%% per area: ' + ', '.join('%s %d' % kv for kv in m['by_area'].items()))
    L.append('\n| live MTD | reference MTD | ref from | live DifMul | ref DifMul | linear gain | materials |\n|---|---|---|---|---|---|---|')
    for d in m['differs'][:40]:
        L.append('| %s | %s | %s | %s | %s | %.2f | %d |' % (d['mtd'], d['ref_mtd'], d['ref_src'], d['live'], d['ref'], d['lin_gain'], d['n']))
    e = res['energy']
    L.append('\n### Energy conservation summary\n')
    L.append('```\n' + json.dumps(e, indent=1) + '\n```')
    L.append('\n| block | pairs | slots | diffuse+F0>1 | dim metal | AO baked | any flag |\n|---|---|---|---|---|---|---|')
    for b, v in sorted(res['by_area'].items()):
        L.append('| %s | %d | %d | %d | %d | %d | %d |' % (b, v['pairs'], v['slots'], v['viol'], v['dim_metal'], v['ao_baked'], v['flagged']))
    L.append('\n### Worst offenders (score = flagged-texel share x log2(1 + slots))\n')
    L.append('| # | albedo | spec | block | slots | prog/wf | formats (alb / spec) | RC4 alb/spec | eff sRGB | metal % | reasons |\n|---|---|---|---|---|---|---|---|---|---|---|')
    for i, r in enumerate(ok[:40]):
        L.append('| %d | %s | %s | %s | %d | %s/%s | %s / %s | %s/%s | %.2f | %s | %s |' % (
            i + 1, r['alb'], r['spec'], r['block'], r['slots'], r['prog'], r['wf'], r['alb_label'].split(' ', 1)[1],
            r['spec_label'].split(' ', 1)[1], 'Y' if r['alb_rc4'] else '-', 'Y' if r['spec_rc4'] else '-', r['eff_srgb'],
            '%.0f' % (100 * r['metal_frac']) if r.get('metal_frac') is not None else '-', '; '.join(r['why'])))
    open(os.path.join(CACHE, 'tables.md'), 'w', encoding='utf8').write('\n'.join(L) + '\n')
    import narrative                                        # hand-written findings; generated tables appended
    open(OUT_MD, 'w', encoding='utf8').write(narrative.TEXT.strip() + '\n\n## Generated tables\n\n' + '\n'.join(L) + '\n')


# ------------------------------------------------------------------ stage: sheet
def sheet(n=24):
    ptde = Ptde()
    M = jload('mats.json')
    idx = build_index(ptde, M['blocks'], M['areas'])
    res = json.load(open(OUT_JSON, encoding='utf8'))
    rows = res['worst'][:n]
    T = 160
    os.makedirs(SHEETS, exist_ok=True)
    img = Image.new('RGB', (T * 6 + 260, (T + 4) * len(rows) + 24), (24, 24, 24))
    dr = ImageDraw.Draw(img)
    for j, h in enumerate(['DSR albedo', 'spec RGB', 'R rough', 'G metal', 'B refl', 'A AO/gloss']):
        dr.text((260 + j * T + 4, 4), h, fill=(220, 220, 220))
    dr.text((4, 4), 'PTDE albedo | name', fill=(220, 220, 220))
    for i, r in enumerate(rows):
        y = 24 + i * (T + 4)
        area = list(r['areas'])[0]

        def first(name, tree):
            for s in pick(idx, name, tree, area):
                try:
                    return load_dds(ptde, s, name)[1]
                except LookupError:
                    continue
        a, s, p = first(r['alb'], 'live'), first(r['spec'], 'live'), first(r['alb'], 'ptde')
        tiles = []
        if a is not None:
            ai = decode_to(a, T, T); tiles.append(ai[..., :3])
        if s is not None:
            si = decode_to(s, T, T)
            tiles += [si[..., :3]] + [np.repeat(si[..., c:c + 1], 3, 2) for c in range(4)]
        for j, t in enumerate(tiles):
            img.paste(Image.fromarray((np.clip(t, 0, 1) * 255).astype(np.uint8), 'RGB'), (260 + j * T, y))
        if p is not None:
            pi = decode_to(p, 96, 96)
            img.paste(Image.fromarray((np.clip(pi[..., :3], 0, 1) * 255).astype(np.uint8), 'RGB'), (4, y))
        txt = '#%d %s\n%s\n%s/%s %s\nslots %d\n%s' % (i + 1, r['alb'], r['spec'], r['prog'], r['wf'], r['block'], r['slots'],
                                                      '\n'.join(w[:40] for w in r['why'][:3]))
        dr.text((104, y + 2), txt, fill=(230, 230, 230))
    out = os.path.join(SHEETS, 'worst_offenders.png')
    img.save(out)
    print('sheet', out)


if __name__ == '__main__':
    st = sys.argv[1] if len(sys.argv) > 1 else 'all'
    for s in (['collect', 'port', 'energy', 'report', 'sheet'] if st == 'all' else [st]):
        globals()[s]()
