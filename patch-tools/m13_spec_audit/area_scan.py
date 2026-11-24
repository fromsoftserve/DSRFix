"""READ-ONLY scan of the Tomb of the Giants (m13) spec maps: live (RC4) vs vanilla (rc4_backup).

py -3 area_scan.py            -> m13_spec_audit/area_scan.json, previews/ (m2000B1A13 maps), console tables

For every FLVER in map/m13_00_00_00, m13_01_00_00, m13_02_00_00 (live files) it collects the spec / normal /
diffuse maps per material, decodes each map (first mip <= 512 px) from the live archives and from the vanilla
copies in dsrr shader mod/rc4_backup (loose tpfs included, which spec_map_audit.py's index treats as unchanged),
and computes:
  stats      per-channel mean / p50 / p95 / p99 / max (R roughness, G metal, B reflectance, A AO for packed)
  class      spec_map_audit.classify()
  hl_*       peak point-light specular per texel for the QLOC GGX BRDF (lighting_patch.py / clustered loop):
             N = H = L = V, so F = F0, Vis = 0.25, D = 1 / (pi a^2), a = max(R, 0.014)^2
             hl = pi * D * Vis * F0 = 0.25 * F0 / a^2 ,  F0 = 0.2 * B * (1 - G) + albedo^2.2 * G   (x AO)
             i.e. the highlight in units of the light colour; hl_gt1 = share of texels whose peak > 1x light.
  nrm_dev    mean tangent-space slope of the normal map (1 - n.z), a proxy for how much the normal map breaks
             a highlight into speckle.
Nothing in the game root is written.
"""
import sys, os, json, struct, hashlib, glob, collections
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import spec_map_audit as A
import obj_spec_swap as O
import souls_io as S

ROOT = O.ROOT
MOD = O.MOD
RC4B = os.path.join(MOD, 'rc4_backup')
AREAS = ['m13_00_00_00', 'm13_01_00_00', 'm13_02_00_00']
FIRST = 'map/m13_01_00_00/m2000B1A13.flver.dcx'
PREV = os.path.join(HERE, 'previews')
SLOTS = ('g_Specular', 'g_Specular_2', 'g_Bumpmap', 'g_Bumpmap_2', 'g_Diffuse', 'g_Diffuse_2', 'g_Height')
SEP = chr(92)


def rel(p):
    return os.path.relpath(p, ROOT).replace(SEP, '/')


# ------------------------------------------------------------------ texture index (m13 only)
def index():
    """name(lower) -> {'live': [src], 'vanilla': [src]} for the m13 block archives and loose tpfs."""
    idx = collections.defaultdict(lambda: {'live': [], 'vanilla': []})

    def add_bhd(hp, tree):
        h = open(hp, 'rb').read()
        for e in O.bhf3_entries(h):
            nm = O.basename(e['name'])
            base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
            idx[base.lower()][tree].append(dict(kind='bdt', arc=rel(hp), bdt=hp[:-3] + 'bdt', off=e['off'], size=e['size']))

    def add_tpf(tp, tree):
        for k, t in enumerate(S.tpf_read(S.maybe_dcx(open(tp, 'rb').read()))):
            idx[t['name'].lower()][tree].append(dict(kind='tpf', arc=rel(tp), path=tp, k=k))

    live_dir = os.path.join(ROOT, 'map', 'm13')
    van_dir = os.path.join(RC4B, 'map', 'm13')
    for fn in sorted(os.listdir(live_dir)):
        p = os.path.join(live_dir, fn)
        vp = os.path.join(van_dir, fn)
        if fn.endswith('.tpfbhd') and fn.startswith('m13_'):
            add_bhd(p, 'live'); add_bhd(vp if os.path.exists(vp) else p, 'vanilla')
        elif fn.endswith('.tpf.dcx'):
            add_tpf(p, 'live'); add_tpf(vp if os.path.exists(vp) else p, 'vanilla')
    for a in AREAS:
        for tp in glob.glob(os.path.join(ROOT, 'map', a, '*.tpf.dcx')):
            vp = os.path.join(RC4B, 'map', a, os.path.basename(tp))
            add_tpf(tp, 'live'); add_tpf(vp if os.path.exists(vp) else tp, 'vanilla')
    return idx


# ------------------------------------------------------------------ decode + metrics
_cache = {}


def load(idx, name, tree):
    srcs = idx.get(name.lower(), {}).get(tree, [])
    for s in srcs:
        try:
            fb, dds = A.load_dds(s, name)
            return s, fb, dds
        except LookupError:
            continue
    return None, None, None


def pct(c, p):
    return round(float(np.percentile(c, p)), 3)


def chan(x):
    return dict(mean=[round(float(x[:, i].mean()), 4) for i in range(4)],
                p5=[pct(x[:, i], 5) for i in range(4)], p50=[pct(x[:, i], 50) for i in range(4)],
                p95=[pct(x[:, i], 95) for i in range(4)], p99=[pct(x[:, i], 99) for i in range(4)],
                max=[round(float(x[:, i].max()), 3) for i in range(4)])


def highlight(spec, alb=None):
    x = spec.reshape(-1, 4)
    r, g, b, ao = x[:, 0], x[:, 1], x[:, 2], x[:, 3]
    a = np.maximum(r, 0.014) ** 2
    base = 0.0 if alb is None else alb
    f0 = (0.2 * b * (1 - g) + base * g) * ao
    hl = 0.25 * f0 / a ** 2
    return dict(hl_mean=round(float(hl.mean()), 4), hl_p50=pct(hl, 50), hl_p95=pct(hl, 95), hl_p99=pct(hl, 99),
                hl_gt1=round(float((hl > 1).mean()), 4), f0_mean=round(float(f0.mean()), 4), f0_p95=pct(f0, 95))


def nrm_dev(img):
    x = img.reshape(-1, 4)
    nx, ny = x[:, 0] * 2 - 1, x[:, 1] * 2 - 1      # DSR _n: RG = XY (B/A vary by map); rebuild z
    nz = np.sqrt(np.clip(1 - nx * nx - ny * ny, 0, 1))
    return round(float((1 - nz).mean()), 4)


def info(idx, name, tree, kind, prev=None):
    key = (name.lower(), tree, kind)
    if key in _cache:
        return _cache[key]
    s, fb, dds = load(idx, name, tree)
    if s is None:
        _cache[key] = None
        return None
    h, w = struct.unpack_from('<II', dds, 12)
    lab = O.fmt_label(fb, dds)
    img = A.decode(dds, 512)
    r = dict(arc=s['arc'], label=lab, w=w, h=h, mips=max(1, struct.unpack_from('<I', dds, 28)[0]),
             md5=hashlib.md5(dds).hexdigest(), fmtwf=A.fmt_class(lab))
    if kind == 'spec':
        st = A.channel_stats(img)
        r.update(chan(img.reshape(-1, 4)), cls=A.classify(st), chroma=st['chroma'])
        r.update(highlight(img))
        if prev:
            os.makedirs(PREV, exist_ok=True)
            small = A.decode(dds, 256)
            u8 = (np.clip(small, 0, 1) * 255).astype(np.uint8)
            tiles = [Image.fromarray(u8[:, :, :3], 'RGB')] + [Image.fromarray(u8[:, :, i], 'L').convert('RGB') for i in range(4)]
            tw, th = tiles[0].size
            sheet = Image.new('RGB', (tw * 5, th))
            for i, t in enumerate(tiles):
                sheet.paste(t, (i * tw, 0))
            fn = '%s__%s.png' % (name, tree)
            sheet.save(os.path.join(PREV, fn))
            r['preview'] = 'previews/' + fn
    elif kind == 'nrm':
        r['nrm_dev'] = nrm_dev(img)
    else:
        x = img.reshape(-1, 4)
        r['alb_lin_mean'] = round(float((x[:, :3].mean(1) ** 2.2).mean()), 4)
    _cache[key] = r
    return r


# ------------------------------------------------------------------ main
def main():
    idx = index()
    mt = O.load_mtds()
    flvers = []
    for a in AREAS:
        for p in sorted(glob.glob(os.path.join(ROOT, 'map', a, '*.flver.dcx'))):
            if '.bak.' in p.lower():
                continue
            flvers.append(p)
    mats = []
    for p in flvers:
        rp = rel(p)
        try:
            f = A.flver_of(open(p, 'rb').read())
        except Exception as ex:
            print('skip', rp, ex); continue
        vp = os.path.join(RC4B, os.path.relpath(p, ROOT))
        fv = None
        if os.path.exists(vp):
            try:
                fv = A.flver_of(open(vp, 'rb').read())
            except Exception:
                fv = None
        for m in f['materials']:
            tx = A.mat_textures(m)
            vm = fv['materials'][m['i']] if fv and m['i'] < len(fv['materials']) else None
            mtd = O.basename(m['mtd'])
            info_m = mt.get(mtd.lower(), [[None, {}]])[0][1]
            prm = info_m.get('params', {})
            mats.append(dict(file=rp, i=m['i'], name=m['name'], mtd=mtd, mtd_vanilla=O.basename(vm['mtd']) if vm else None,
                             spx=info_m.get('spx'), wf=(prm.get('g_MaterialWorkflow') or (None, [None]))[1][0],
                             spcpow=(prm.get('g_SpecularPower') or (None, [None]))[1][0],
                             env=(prm.get('g_EnvSpcSlotNo') or (None, [None]))[1][0], tex=tx))
    # decode
    uniq = collections.OrderedDict()
    for m in mats:
        first = m['file'].lower() == FIRST.lower()
        for sl, n in m['tex'].items():
            kind = 'spec' if sl.startswith('g_Specular') else 'nrm' if sl.startswith('g_Bump') else 'alb' if sl.startswith('g_Diffuse') else None
            if not kind:
                continue
            k = (n.lower(), kind)
            u = uniq.setdefault(k, dict(name=n, kind=kind, uses=0, files=set(), mtds=collections.Counter(), prev=False))
            u['uses'] += 1; u['files'].add(m['file']); u['mtds'][m['mtd']] += 1
            u['prev'] |= first and kind == 'spec'
    tex = {}
    for (nl, kind), u in uniq.items():
        tex['%s|%s' % (nl, kind)] = dict(name=u['name'], kind=kind, uses=u['uses'], files=len(u['files']),
                                        mtds=dict(u['mtds']),
                                        live=info(idx, u['name'], 'live', kind, u['prev']),
                                        vanilla=info(idx, u['name'], 'vanilla', kind, u['prev']))
    json.dump(dict(mats=mats, tex=tex), open(os.path.join(HERE, 'area_scan.json'), 'w'), indent=1)
    # console summary
    specs = [t for t in tex.values() if t['kind'] == 'spec' and t['live']]
    print('flvers', len(flvers), 'materials', len(mats), 'spec maps', len(specs))
    print('MTDs:', collections.Counter(m['mtd'] for m in mats).most_common(25))
    changed = [m for m in mats if m['mtd_vanilla'] and m['mtd_vanilla'] != m['mtd']]
    print('MTD changed vs rc4_backup:', len(changed))
    for m in changed[:40]:
        print('  ', m['file'], m['i'], m['name'], m['mtd_vanilla'], '->', m['mtd'])


if __name__ == '__main__':
    main()
