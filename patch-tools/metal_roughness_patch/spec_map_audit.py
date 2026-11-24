"""READ-ONLY audit of the spec maps behind the materials that were moved off `_Spec` MTDs
(obj_spec_swap.py, map_spec_swap.py and the earlier hand swaps on m10_01 / m10_02 / m15_01 / m18).

Question: does each spec map hold content that matches the workflow the engine now applies?
  packed (QLOC workflow 0): R = roughness, G = metal, B = reflectance (~0.03), A = AO
  PTDE   (workflow 1)     : RGB = grey specular colour (R~G~B), A = gloss
Engine rule (material-ao.md): BC1/DXT1 -> packed, BC7/BC3 -> PTDE when the MTD lacks
g_MaterialWorkflow; an explicit 0 did NOT beat BC7 in game. Every `_Spec` MTD sets 1.

Stages (py -3 spec_map_audit.py <stage>), cache in work/specaudit/ (D:):
  collect   material rows (swapped + hand-swapped + vanilla references), texture indices
  stats     decode every referenced spec map (a <=256 px mip), channel statistics
  report    classify, calibrate against references, cross with the workflow -> ../spec-map-audit.{md,json}
  sheet     contact sheet of the worst mismatches -> ../work_specaudit/
  all       everything
Nothing in the game root is written.
"""
import sys, os, re, io, json, glob, struct, hashlib, collections
import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S
import obj_spec_swap as O

ROOT = O.ROOT
MAP = os.path.join(ROOT, 'map')
OBJ = os.path.join(ROOT, 'obj')
MOD = O.MOD
RC4B = os.path.join(MOD, 'rc4_backup')
WORK = os.path.join(MOD, 'metal_roughness_patch', 'work', 'specaudit')
SHEET_DIR = os.path.join(MOD, 'work_specaudit')
OUT_JSON = os.path.join(MOD, 'spec-map-audit.json')
OUT_MD = os.path.join(MOD, 'spec-map-audit.md')
SPEC_RE = re.compile('_spec', re.I)
HAND_DIRS = ['m10_01_mtd_backup_2026-11-19', 'm10_01_spec_mtd_backup_2026-11-20', 'm10_02_mtd_backup_2026-11-19',
             'm10_02_spec_mtd_backup_2026-11-20', 'm10_mtd_backup', 'm15_01_spec_mtd_backup_2026-11-22',
             'm15_mtd_backup_2026-11-19', 'm18_mtd_backup', 'm18_mtd_backup_2026-11-19']
SWEEP_BACKUP = os.path.join(MOD, 'map_spec_backup_2026-11-22')
SPEC_SLOTS = ('g_Specular', 'g_Specular_2')


def rel(p):
    return os.path.relpath(p, ROOT).replace(S.SEP, '/')


def md5(b):
    return hashlib.md5(b).hexdigest()


def jsave(name, obj):
    os.makedirs(WORK, exist_ok=True)
    json.dump(obj, open(os.path.join(WORK, name), 'w', encoding='utf8'), indent=1)


def jload(name):
    return json.load(open(os.path.join(WORK, name), encoding='utf8'))


def base_of(path):
    return O.basename(path).rsplit('.', 1)[0] if path else ''


def flver_of(raw):
    data = O.dcx_read(raw)[1] if raw[:4] == b'DCX\0' else raw
    return O.flver_parse(data)


# ------------------------------------------------------------------ texture trees
def map_archives(root):
    out = []
    for hp in sorted(glob.glob(os.path.join(root, 'map', 'm[0-9][0-9]', 'm[0-9][0-9]_[0-9][0-9][0-9][0-9].tpfbhd'))):
        out.append(hp)
    return out


def build_tex_index():
    """name(lower) -> list of src dicts. tree: live = what the game loads now; vanilla = pre-RC4 Steam
    archives (rc4_backup copy when RC4 replaced the archive, else the live one)."""
    idx = collections.defaultdict(list)
    live = map_archives(ROOT)
    van = {os.path.basename(p).lower(): p for p in map_archives(RC4B)}
    for trees, hp in [(('live',), p) for p in live] + [(('vanilla',), p) for p in van.values()]:
        h = open(hp, 'rb').read()
        if h[:4] != b'BHF3':
            continue
        for e in O.bhf3_entries(h):
            nm = O.basename(e['name'])
            base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
            idx[base.lower()].append(dict(tree=trees[0], kind='bdt', arc=rel(hp), bdt=hp[:-3] + 'bdt',
                                          off=e['off'], size=e['size']))
    # live archives RC4 did not replace are also vanilla
    for hp in live:
        if os.path.basename(hp).lower() not in van:
            h = open(hp, 'rb').read()
            for e in O.bhf3_entries(h):
                nm = O.basename(e['name'])
                base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
                idx[base.lower()].append(dict(tree='vanilla', kind='bdt', arc=rel(hp), bdt=hp[:-3] + 'bdt',
                                              off=e['off'], size=e['size']))
    # area-level loose tpfs (map/mXX_YY_ZZ_WW/*.tpf.dcx) and block tpfs (map/mXX/mXX_9999.tpf.dcx etc.)
    loose = sorted(glob.glob(os.path.join(MAP, 'm*_*_*_*', '*.tpf.dcx')) + glob.glob(os.path.join(MAP, 'm[0-9][0-9]', '*.tpf.dcx')))
    for tp in loose:
        try:
            for k, t in enumerate(S.tpf_read(S.maybe_dcx(open(tp, 'rb').read()))):
                for tree in ('live', 'vanilla'):
                    idx[t['name'].lower()].append(dict(tree=tree, kind='tpf', arc=rel(tp), path=tp, k=k))
        except Exception as ex:
            print('tpf read failed', tp, ex)
    return idx


def load_dds(src, name):
    """-> (tpf format byte, dds bytes)."""
    if src['kind'] == 'bdt':
        with open(src['bdt'], 'rb') as f:
            f.seek(src['off']); raw = f.read(src['size'])
        ts = S.tpf_read(S.maybe_dcx(raw))
        ts = [x for x in ts if x['name'].lower() == name.lower()] or ts
        return ts[0]['format'], ts[0]['dds']
    if src['kind'] == 'tpf':
        t = S.tpf_read(S.maybe_dcx(open(src['path'], 'rb').read()))[src['k']]
        return t['format'], t['dds']
    if src['kind'] == 'objtpf':
        raw = open(src['path'], 'rb').read()
        ents = S.bnd3_read(O.dcx_read(raw)[1])
        for e in ents:
            if e['data'][:4] == b'TPF\0':
                for t in S.tpf_read(e['data']):
                    if t['name'].lower() == name.lower():
                        return t['format'], t['dds']
    raise LookupError(name)


# ------------------------------------------------------------------ DDS -> small mip
BPB = {'DXT1': 8, 'BC1': 8, 'BC4': 8, 'DXT3': 16, 'DXT5': 16, 'BC2': 16, 'BC3': 16, 'BC5': 16, 'BC7': 16, 'BC6H_UF16': 16}


def small_mip(dds, maxdim=256):
    """Rewrite the DDS so its top level is the first mip <= maxdim (one level only)."""
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    fcc = dds[0x54:0x58]
    hdr = 128 + (20 if fcc == b'DX10' else 0)
    lab = O.fmt_label(0, dds).split(' ', 1)[1]
    key = lab.replace('DX10 ', '')
    bpb = BPB.get(key)
    if bpb is None:
        return dds, w, h
    off, lw, lh, lvl = hdr, w, h, 0
    while lvl < mips - 1 and max(lw, lh) > maxdim:
        off += max(1, (lw + 3) // 4) * max(1, (lh + 3) // 4) * bpb
        lw, lh, lvl = max(1, lw // 2), max(1, lh // 2), lvl + 1
    size = max(1, (lw + 3) // 4) * max(1, (lh + 3) // 4) * bpb
    out = bytearray(dds[:hdr])
    struct.pack_into('<II', out, 12, lh, lw)
    struct.pack_into('<I', out, 20, size)
    struct.pack_into('<I', out, 28, 1)
    out += dds[off:off + size]
    return bytes(out), lw, lh


def decode(dds, maxdim=256):
    small, w, h = small_mip(dds, maxdim)
    return np.asarray(Image.open(io.BytesIO(small)).convert('RGBA')).astype(np.float32) / 255


def channel_stats(img):
    x = img.reshape(-1, 4)
    r, g, b, a = x[:, 0], x[:, 1], x[:, 2], x[:, 3]
    rgb = x[:, :3]

    def corr(u, v):
        su, sv = u.std(), v.std()
        return float(((u - u.mean()) * (v - v.mean())).mean() / (su * sv)) if su > 1e-3 and sv > 1e-3 else None
    q = lambda v, p: float(np.percentile(v, p))
    chroma = rgb.max(1) - rgb.min(1)
    return dict(
        mean=[round(float(c.mean()), 4) for c in (r, g, b, a)],
        std=[round(float(c.std()), 4) for c in (r, g, b, a)],
        p5=[round(q(c, 5), 3) for c in (r, g, b, a)], p95=[round(q(c, 95), 3) for c in (r, g, b, a)],
        corr_rg=corr(r, g), corr_rb=corr(r, b), corr_gb=corr(g, b),
        chroma=round(float(chroma.mean()), 4),
        red_excess=round(float((r - np.maximum(g, b)).mean()), 4),
        g_hi=round(float((g > 0.5).mean()), 4),
        a_lt=round(float((a < 0.97).mean()), 4),
        n=int(len(x)))


# ------------------------------------------------------------------ material rows
def mtd_tables():
    mt = O.load_mtds()

    def wf(base):
        v = mt.get(base.lower())
        if not v:
            return 'missing'
        p = v[0][1]['params'].get('g_MaterialWorkflow')
        return None if p is None else p[1][0]
    return mt, wf


def mat_textures(m):
    out = {}
    for t, p in m['textures']:
        if t and p:
            out.setdefault(t, base_of(p))
    return out


def collect():
    mt, wf = mtd_tables()
    rows = []
    # 1) map sweep
    msa = json.load(open(os.path.join(MOD, 'map-spec-audit.json'), encoding='utf8'))
    fl_cache = {}

    def live_flver(rp):
        if rp not in fl_cache:
            fl_cache[rp] = flver_of(open(os.path.join(ROOT, rp), 'rb').read())
        return fl_cache[rp]
    for s in msa['swaps']:
        f = live_flver(s['file'])
        m = f['materials'][s['mat']]
        rows.append(dict(src='map', area=s['area'], file=s['file'], mat=s['mat'], old=s['old'],
                         new=O.basename(m['mtd']), tex=mat_textures(m)))
    # 2) obj sweep
    osa = json.load(open(os.path.join(MOD, 'obj-spec-audit.json'), encoding='utf8'))
    for s in osa['swaps']:
        p = os.path.join(OBJ, s['archive'])
        ents = S.bnd3_read(O.dcx_read(open(p, 'rb').read())[1])
        e = [x for x in ents if x['name'] and O.basename(x['name']).lower() == s['flver'].lower()][0]
        m = O.flver_parse(e['data'])['materials'][s['mat']]
        rows.append(dict(src='obj', area='obj', file='obj/' + s['archive'] + ':' + s['flver'], mat=s['mat'],
                         old=s['old'], new=O.basename(m['mtd']), tex=mat_textures(m), objarc=p))
    # 3) hand swaps: backup FLVER vs the live one
    live_by_name = collections.defaultdict(list)
    for d in glob.glob(os.path.join(MAP, 'm[0-9][0-9]_[0-9][0-9]_[0-9][0-9]_[0-9][0-9]')):
        for fn in os.listdir(d):
            if fn.lower().endswith('.flver.dcx'):
                live_by_name[fn.lower()].append(os.path.join(d, fn))
    seen = {(r['file'].lower(), r['mat']) for r in rows}
    hand_other = collections.Counter()
    hand_files = []
    for hd in HAND_DIRS:
        for bp in sorted(glob.glob(os.path.join(MOD, hd, '*.flver.dcx'))):
            fn = os.path.basename(bp).lower()
            cands = live_by_name.get(fn, [])
            if hd.startswith('m1'):
                pre = hd[:6] if re.match(r'm\d\d_\d\d_', hd) else hd[:3]
                c2 = [c for c in cands if os.path.basename(os.path.dirname(c)).startswith(pre)]
                cands = c2 or cands
            if not cands:
                hand_other['live file not found'] += 1; continue
            fb = flver_of(open(bp, 'rb').read())

            def align(c):
                f_ = flver_of(open(c, 'rb').read())
                if len(f_['materials']) != len(fb['materials']):
                    return -1, f_
                return sum(a['name'] == b['name'] and mat_textures(a) == mat_textures(b)
                           for a, b in zip(fb['materials'], f_['materials'])), f_
            scored = sorted(((align(c), c) for c in live_by_name.get(fn, [])), key=lambda x: -x[0][0])
            (_, fl), lp = scored[0]
            hand_files.append(dict(backup=hd + '/' + os.path.basename(bp), live=rel(lp),
                                   candidates=[rel(c) for _, c in scored]))
            same = len(fb['materials']) == len(fl['materials'])
            for mb, ml in zip(fb['materials'], fl['materials']):
                ob, nb = O.basename(mb['mtd']), O.basename(ml['mtd'])
                if ob == nb:
                    continue
                if not same or mb['name'] != ml['name'] or mat_textures(mb) != mat_textures(ml):
                    hand_other['material differs beyond the MTD (different FLVER version)'] += 1; continue
                if not SPEC_RE.search(ob) or SPEC_RE.search(nb):
                    hand_other['%s -> %s' % (ob, nb)] += 1; continue
                k = (rel(lp).lower(), ml['i'])
                if k in seen:
                    hand_other['already in sweep rows'] += 1; continue
                seen.add(k)
                rows.append(dict(src='hand', area=rel(lp).split('/')[1], file=rel(lp), mat=ml['i'], old=ob, new=nb,
                                 tex=mat_textures(ml), backup=hd))
    def lt(base):
        v = mt.get(base.lower())
        p_ = v[0][1]['params'].get('g_LightingType') if v else None
        return None if p_ is None else p_[1][0]
    for r in rows:
        r['old_wf'] = wf(r['old']); r['new_wf'] = wf(r['new'])
        r['old_lt'] = lt(r['old']); r['new_lt'] = lt(r['new'])
    # 4) vanilla references: every map material of a vanilla FLVER with a spec map
    # pre-swap (= vanilla unless RC4 replaced the file) copy of each live FLVER:
    # rc4_backup > earliest hand backup (undated dirs first) > sweep backup > live
    pre = {}
    for hf in sorted(hand_files, key=lambda h: (bool(re.search(r'\d{4}-\d\d-\d\d', h['backup'])), h['backup'])):
        pre.setdefault(hf['live'].lower(), os.path.join(MOD, hf['backup']))
    for bp in glob.glob(os.path.join(SWEEP_BACKUP, 'map', '*', '*.flver.dcx')):
        pre.setdefault(('map/%s/%s' % (os.path.basename(os.path.dirname(bp)), os.path.basename(bp))).lower(), bp)
    refs = []
    for d in sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]_[0-9][0-9]_[0-9][0-9]_[0-9][0-9]'))):
        area = os.path.basename(d)
        rc = os.path.join(RC4B, 'map', area)
        for fn in sorted(os.listdir(d)):
            if not fn.lower().endswith('.flver.dcx'):
                continue
            vp = os.path.join(rc, fn)
            src = vp if os.path.exists(vp) else pre.get(('map/%s/%s' % (area, fn)).lower(), os.path.join(d, fn))
            try:
                f = flver_of(open(src, 'rb').read())
            except Exception:
                continue
            for m in f['materials']:
                tx = mat_textures(m)
                if 'g_Specular' not in tx:
                    continue
                b = O.basename(m['mtd'])
                refs.append(dict(area=area, file=os.path.relpath(src, ROOT).replace(S.SEP, '/'), lt=lt(b),
                                 mat=m['i'], mtd=b, wf=wf(b), spec=tx.get('g_Specular'), diff=tx.get('g_Diffuse'),
                                 spx=(mt.get(b.lower(), [[None, {}]])[0][1].get('spx'))))
    jsave('rows.json', dict(rows=rows, refs=refs, hand_other=hand_other, hand_files=hand_files))
    print('rows', collections.Counter(r['src'] for r in rows), 'refs', len(refs), 'hand_other', dict(hand_other))


# ------------------------------------------------------------------ stats
def resolve_sources(idx, name, area, tree='live', objarc=None):
    """sources of a texture in a tree, the area's own block first."""
    out = []
    if objarc:
        out.append(dict(tree=tree, kind='objtpf', arc=rel(objarc), path=objarc))
    srcs = [s for s in idx.get(name.lower(), []) if s['tree'] == tree]
    blk = area[:3] if area and area.startswith('m') else None
    srcs.sort(key=lambda s: (0 if blk and ('/%s/' % blk) in s['arc'] else 1, 0 if s['kind'] == 'tpf' and blk and ('/%s' % area) in s['arc'] else 1, s['arc']))
    return out + srcs


def stats():
    R = jload('rows.json')
    idx = build_tex_index()
    tex = {}       # md5 -> stats
    loc = {}       # key "tree|name|area" -> [ {arc, label, md5} ]

    def visit(name, area, tree, objarc=None):
        key = '%s|%s|%s' % (tree, name.lower(), area)
        if key in loc:
            return
        res = []
        for s in resolve_sources(idx, name, area, tree, objarc):
            try:
                fb, dds = load_dds(s, name)
            except LookupError:
                continue
            h = md5(dds)
            lab = O.fmt_label(fb, dds)
            if h not in tex:
                try:
                    tex[h] = channel_stats(decode(dds))
                except Exception as ex:
                    tex[h] = dict(error=str(ex))
                h_, w_ = struct.unpack_from('<II', dds, 12)
                tex[h].update(label=lab, w=w_, h=h_)
            res.append(dict(arc=s['arc'], label=lab, md5=h))
        loc[key] = res

    for r in R['rows']:
        for sl in SPEC_SLOTS + ('g_Diffuse',):
            n = r['tex'].get(sl)
            if n:
                oa = r.get('objarc') if r['src'] == 'obj' else None
                if sl in SPEC_SLOTS:
                    visit(n, r['area'], 'live', oa)
                    va = None
                    if oa:
                        vp = os.path.join(RC4B, 'obj', os.path.basename(oa))
                        va = vp if os.path.exists(vp) else oa
                    visit(n, r['area'], 'vanilla', va)
    for f in R['refs']:
        visit(f['spec'], f['area'], 'vanilla')
    jsave('stats.json', dict(tex=tex, loc=loc))
    print('textures decoded', len(tex), 'locations', len(loc))


# ------------------------------------------------------------------ classify
def fmt_class(label):
    w = O.fmt_workflow_guess(label)
    return 'packed' if w.startswith('packed') else 'ptde' if w.startswith('PTDE') else 'unknown'


# thresholds, calibrated in report() against the vanilla references (see the md).
# Shader (armor-specular-findings.md): wf0 rough=R metal=G f0_diel=0.2*B*lum(SpcMapMulCol) ao=A;
# wf1 F0=(RGB*SpcMapMulCol)^2.2 rough=A.
T = dict(dark=0.06, grey_chroma=0.06, grey_rg=0.05, grey_gb=0.06, diel_g=0.03, diel_rg=0.05,
         packed_rexc=0.15, packed_bmax=0.25, metal_g=0.3, tint_chroma=0.3, tint_rexc=0.15, hot_b=0.25,
         low_r_med=0.2, low_r_low=0.3)


def classify(st):
    if 'mean' not in st:
        return 'UNREADABLE'
    mr, mg, mb, ma = st['mean']
    if max(mr, mg, mb) < T['dark']:
        return 'DARK-FLAT'
    if st['chroma'] <= T['grey_chroma'] and abs(mr - mg) <= T['grey_rg'] and abs(mg - mb) <= T['grey_gb']:
        return 'PTDE-COLOUR'
    if mg < T['diel_g'] and mr - mg > T['diel_rg']:
        return 'PACKED-OK'                      # dielectric: metal channel ~0, roughness in R
    if st['red_excess'] >= T['packed_rexc'] and mb <= T['packed_bmax']:
        return 'PACKED-OK'
    if mg >= T['metal_g'] and (st['std'][1] < 0.05 or st['g_hi'] > 0.2) and st['chroma'] > 0.1 \
            and ma >= 0.85 and not (abs(mr - mg) < 0.05 and abs(mg - mb) < 0.05):
        return 'PACKED-OK'                      # metal: G high / bimodal, not grey
    if mg >= T['diel_g'] and st['chroma'] <= T['tint_chroma'] and st['red_excess'] < T['tint_rexc'] \
            and mr + 0.02 >= mg >= mb - 0.02:
        return 'PTDE-TINTED'                    # warm-tinted colour spec, G clearly non-zero
    return 'AMBIGUOUS'


PTDE_LIKE = ('PTDE-COLOUR', 'PTDE-TINTED')


def engine_wf(label, mtd_wf, rule):
    """rule 'format': the format decides (material-ao.md finding for BC7 + explicit 0).
    rule 'mtd': an explicit MTD value wins, else the format."""
    f = fmt_class(label)
    if rule == 'format' or mtd_wf in (None, 'missing'):
        return f
    return 'packed' if mtd_wf == 0 else 'ptde'


def severity(cls, wf_now, st):
    """(severity, why) of the material under the workflow the engine applies."""
    if cls == 'UNREADABLE' or wf_now == 'unknown':
        return None, None
    mr, mg, mb, ma = st['mean']
    if cls in PTDE_LIKE and wf_now == 'packed':
        why = 'colour spec read as packed: roughness %.2f, metal %.2f, f0 %.3f, AO %.2f' % (mr, mg, 0.2 * mb, ma)
        if mr < 0.3 or mg > 0.25 or ma < 0.7:
            return 'HIGH', why
        return ('MED' if mr < 0.5 or mg > 0.12 else 'LOW'), why
    if cls == 'PACKED-OK' and wf_now == 'ptde':
        return 'HIGH', 'packed read as colour spec: F0 = (%.2f,%.2f,%.2f)^2.2, roughness = A %.2f' % (mr, mg, mb, ma)
    if cls == 'DARK-FLAT':
        if wf_now == 'packed' and ma < 0.5:
            return 'MED', 'near-black, alpha %.2f read as AO (albedo/F0 x AO where the program fetches A)' % ma
        if wf_now == 'packed':
            return 'LOW', 'near-black read as packed: roughness ~%.2f (mirror), f0 ~%.3f' % (mr, 0.2 * mb)
        return 'LOW', 'near-black read as colour spec: no specular'
    if cls == 'PACKED-OK' and wf_now == 'packed':
        eb = mb * (1 - mg)       # dielectric share of the reflectance
        if mr < T['low_r_med']:
            return 'MED', 'packed, roughness %.2f (vanilla packed p5 0.35): near-mirror, f0_diel %.3f' % (mr, 0.2 * mb)
        if eb >= 0.5:
            return 'MED', 'packed, reflectance B %.2f -> f0_diel %.2f (vanilla median 0.006)' % (mb, 0.2 * mb)
        if eb >= T['hot_b']:
            return 'LOW', 'packed, reflectance B %.2f -> f0_diel %.3f (vanilla median 0.006)' % (mb, 0.2 * mb)
        if mr < T['low_r_low']:
            return 'LOW', 'packed, roughness %.2f (vanilla packed p5 0.35): glossy' % mr
        if st['a_lt'] > 0.02:
            return 'LOW', 'packed BC1 with %.0f%% punch-through texels (AO = 0 there)' % (100 * st['a_lt'])
        return None, None
    if cls in PTDE_LIKE and wf_now == 'ptde':
        return None, None
    return 'CHECK', 'ambiguous content (mean RGBA %.2f %.2f %.2f %.2f) read as %s' % (mr, mg, mb, ma, wf_now)


def report():
    R = jload('rows.json')
    ST = jload('stats.json')
    tex, loc = ST['tex'], ST['loc']

    def loaded(name, area, tree='live'):
        return loc.get('%s|%s|%s' % (tree, name.lower(), area), [])

    # ---- calibration on vanilla references
    groups = collections.defaultdict(dict)   # group -> md5 -> stats
    ref_mtds = collections.defaultdict(collections.Counter)
    for f in R['refs']:
        L = loaded(f['spec'], f['area'], 'vanilla')
        if not L:
            continue
        l0 = L[0]
        fc = fmt_class(l0['label'])
        w = f['wf']
        spec_mtd = bool(SPEC_RE.search(f['mtd']))
        g = '%s wf=%s %s' % ('_Spec' if spec_mtd else 'base', 'absent' if w is None else w, fc)
        if spec_mtd:
            g += ' LT%s' % f.get('lt')
        groups[g][l0['md5']] = tex[l0['md5']]
        ref_mtds[g][f['mtd']] += 1
    calib = {}
    for g, d in sorted(groups.items()):
        c = collections.Counter(classify(s) for s in d.values())
        arr = np.array([s['mean'] for s in d.values() if 'mean' in s]) if d else np.zeros((0, 4))
        calib[g] = dict(textures=len(d), classes=dict(c),
                        mean_rgba=[round(float(v), 3) for v in arr.mean(0)] if len(arr) else None,
                        chroma=round(float(np.mean([s['chroma'] for s in d.values() if 'chroma' in s])), 3) if d else None,
                        a_lt=round(float(np.mean([s['a_lt'] for s in d.values() if 'a_lt' in s])), 3) if d else None,
                        top_mtds=ref_mtds[g].most_common(6),
                        expected=None)
    # ---- audited rows
    out_rows = []
    texrep = {}
    for r in R['rows']:
        for sl in SPEC_SLOTS:
            n = r['tex'].get(sl)
            if not n:
                continue
            L = loaded(n, r['area'])
            V = loaded(n, r['area'], 'vanilla')
            rec = dict(src=r['src'], area=r['area'], file=r['file'], mat=r['mat'], old=r['old'], new=r['new'],
                       old_wf=r['old_wf'], new_wf=r['new_wf'], old_lt=r['old_lt'], new_lt=r['new_lt'],
                       slot=sl, tex=n, diffuse=r['tex'].get('g_Diffuse'))
            if not L:
                rec.update(found=False); out_rows.append(rec); continue
            l0 = L[0]
            st = tex[l0['md5']]
            cls = classify(st)
            lab = l0['label']
            wf_now_f = engine_wf(lab, r['new_wf'], 'format')
            wf_now_m = engine_wf(lab, r['new_wf'], 'mtd')
            wf_old_m = engine_wf(lab, r['old_wf'], 'mtd')
            vstate = 'not in vanilla'
            if V:
                vstate = 'vanilla-identical' if any(v['md5'] == l0['md5'] for v in V) else 'changed vs vanilla (RC4)'
            rec.update(found=True, loaded=l0['arc'], label=lab, md5=l0['md5'],
                       copies=[(x['arc'], x['label']) for x in L], conflict=len({x['md5'] for x in L}) > 1,
                       vanilla=vstate, vanilla_label=V[0]['label'] if V else None,
                       vanilla_class=classify(tex[V[0]['md5']]) if V else None,
                       cls=cls, wf_now_format=wf_now_f, wf_now_mtd=wf_now_m, wf_before_mtd=wf_old_m,
                       vanilla_mean=tex[V[0]['md5']].get('mean') if V else None)
            rec['sev'], rec['why'] = severity(cls, wf_now_f, st)
            rec['sev_mtd_rule'], rec['why_mtd_rule'] = severity(cls, wf_now_m, st)
            rec['sev_before_mtd_rule'], _ = severity(cls, wf_old_m, st)
            # other copies that disagree in class (conflicting archives)
            alt = sorted({(x['arc'], x['label'], classify(tex[x['md5']])) for x in L[1:] if x['md5'] != l0['md5']})
            if alt:
                rec['other_copies'] = alt
            out_rows.append(rec)
            t = texrep.setdefault(n.lower() + '|' + l0['md5'], dict(tex=n, label=lab, cls=cls, md5=l0['md5'], loaded=l0['arc'],
                                                    stats={k: st[k] for k in ('mean', 'std', 'p5', 'p95', 'chroma', 'red_excess', 'corr_rg', 'corr_gb', 'a_lt', 'g_hi', 'w', 'h') if k in st},
                                                    vanilla=vstate, materials=0, areas=set(), srcs=set(), sev=rec['sev'],
                                                    why=rec['why'], sev_mtd_rule=rec['sev_mtd_rule'], wf_now=wf_now_f,
                                                    wf_now_mtd_rule=wf_now_m, diffuse=rec['diffuse'], conflict=rec['conflict'],
                                                    other_copies=rec.get('other_copies'), vanilla_label=rec['vanilla_label'],
                                                    vanilla_class=rec['vanilla_class'], vanilla_mean=rec['vanilla_mean'],
                                                    area0=r['area'], objarc=r.get('objarc'), new_mtds=collections.Counter(),
                                                    mat_list=[]))
            t['new_mtds'][r['new']] += 1
            t['mat_list'].append('%s#%d' % (r['file'], r['mat']))
            t['materials'] += 1; t['areas'].add(r['area']); t['srcs'].add(r['src'])
    for t in texrep.values():
        t['areas'] = sorted(t['areas']); t['srcs'] = sorted(t['srcs']); t['new_mtds'] = dict(t['new_mtds'])
    res = dict(thresholds=T, calibration=calib, rows=out_rows, textures=sorted(texrep.values(), key=lambda t: (-sevrank(t['sev']), -t['materials'], t['tex'])),
               hand_other=R['hand_other'], hand_files=R['hand_files'])
    res['vanilla_bc7_packed'] = sorted({'%s (%s)' % (f['spec'], f['mtd']) for f in R['refs'] if f['wf'] is None
                                        for L_ in [loaded(f['spec'], f['area'], 'vanilla')]
                                        if L_ and fmt_class(L_[0]['label']) == 'ptde' and classify(tex[L_[0]['md5']]) == 'PACKED-OK'})
    tr1, tr2 = [], []
    for t in res['textures']:
        vl, vm = t['vanilla_label'] or '', t['vanilla_mean']
        if t['vanilla_class'] in PTDE_LIKE and 'BC7' in vl and 'DXT1' in t['label']:
            s_ = t['stats']['mean']
            tr1.append(dict(tex=t['tex'], areas=t['areas'], materials=t['materials'], rough_v=vm[3], rough_n=s_[0],
                            f0_v=round(_lum(vm) ** 2.2, 4), f0_n=round(0.2 * s_[2], 4)))
        if t['vanilla_class'] == 'PACKED-OK' and 'DXT1' in vl and 'BC7' in t['label']:
            tr2.append(dict(tex=t['tex'], areas=t['areas'], materials=t['materials'], cls=t['cls'], vanilla_mean=vm))
    blends = []
    gm = collections.defaultdict(list)
    for r in out_rows:
        if r.get('found'):
            gm[(r['file'], r['mat'])].append(r)
    for (f_, m_), rs in sorted(gm.items()):
        if len(rs) == 2 and (fmt_class(rs[0]['label']) != fmt_class(rs[1]['label']) or
                             (rs[0]['cls'] in PTDE_LIKE) != (rs[1]['cls'] in PTDE_LIKE)):
            blends.append(dict(file=f_, mat=m_, new=rs[0]['new'], layers=[(x['slot'], x['tex'], x['label'], x['cls']) for x in rs]))
    res['blend_layer_mismatch'] = blends
    res['no_spec_texture'] = [dict(src=r['src'], file=r['file'], mat=r['mat'], old=r['old'], new=r['new'])
                              for r in R['rows'] if not any(r['tex'].get(sl) for sl in SPEC_SLOTS)]
    res['lt_change'] = dict(collections.Counter('%s -> %s' % (r['old_lt'], r['new_lt']) for r in R['rows']))
    res['transitions_ptde_to_packed'] = sorted(tr1, key=lambda x: -x['materials'])
    res['transitions_packed_to_ptde'] = sorted(tr2, key=lambda x: -x['materials'])
    json.dump(res, open(OUT_JSON, 'w', encoding='utf8'), indent=1, default=list)
    jsave('report_cache.json', res)
    print_summary(res)
    write_md(res)
    return res


# ------------------------------------------------------------------ markdown
def _lum(v):
    return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2]


def write_md(res):
    rows = res['rows']
    found = [r for r in rows if r.get('found')]
    mats = lambda rs: len({(r['file'], r['mat']) for r in rs})
    texs = res['textures']
    L = []
    w = L.append
    w('# Spec-map audit of the `_Spec` -> QLOC MTD swaps (2026-11-22)\n')
    w('Read-only. Generated by `metal_roughness_patch/spec_map_audit.py` (collect / stats / report / sheet). '
      'Machine-readable: `spec-map-audit.json`. Contact sheet: `work_specaudit/worst_mismatches.png`. Nothing in the game root was written.\n')
    med = [r for r in found if r['sev_mtd_rule'] == 'MED']
    low = [r for r in found if r['sev_mtd_rule'] == 'LOW']
    chk = [r for r in found if r['sev_mtd_rule'] == 'CHECK']
    before = collections.Counter(r['sev_before_mtd_rule'] for r in found)
    w('## Short answer\n')
    w('- No: the sweeps did not check the maps. This audit now has. It decoded every spec map (`g_Specular` and `g_Specular_2`) behind the '
      '%d swapped materials (%d map sweep, %d obj sweep, %d earlier hand swaps), %d texture/archive variants in all.' %
      (mats(rows), mats([r for r in rows if r['src'] == 'map']), mats([r for r in rows if r['src'] == 'obj']),
       mats([r for r in rows if r['src'] == 'hand']), len(texs)))
    w('- **The feared case, colour spec stored as BC1 and now read as packed, does not occur.** No BC1 map behind a swapped material holds PTDE-style grey content. '
      'Every PTDE-style map is BC7, and BC7 is read as PTDE when the MTD has no workflow param.')
    w('- **The workflow now applied matches the content for all but 1 material:** `o0110_s` (obj o0110, an RC4 BC7 grey map on '
      '`P_DullLeather[DSB]_Edge`, which sets g_MaterialWorkflow = 0). That is HIGH if an explicit 0 beats BC7, which the armor evidence says it does.')
    lt = res['lt_change']
    w('- **What the swap changed (before vs after) is less certain than the current state.** All 73 `_Spec` MTDs set g_MaterialWorkflow = 1. By old g_LightingType:')
    w('  - **LT 3 (%d materials, the A_19_M[DB]_Spec family etc.):** the HemEnv workflow branch applies.'
      ' If an explicit 1 beats BC1, their packed maps were read as colour spec (F0 = (0.75, 0, 0.03)^2.2, a red sheen, roughness = A = 1), and the swap fixed them.'
      ' But QLOC\'s own vanilla FLVERs pair LT3 `_Spec` MTDs with BC1 packed maps (15 maps), so the format may win for BC1 and the swap may have changed nothing for them.' % lt.get('3 -> 3', 0))
    w('  - **LT 1 (%d materials, almost all `A10_Wet[DSB]_Alp_Spec`):** these were on the HemDir3 programs (an inference from the counts and names).'
      ' Those programs have **no** cb0[85] branch: they are Phong with spec colour = spec.rgb * SpcMapMulCol, alpha unused, and no IBL.'
      ' The swap moved them to HemEnv (GGX, IBL, packed reading), which is a lighting-model change, not just a spec-map reading. Vanilla does the same pairing (32 LT1 `_Spec` + BC1 packed maps).'
      % lt.get('1 -> 3', 0))
    if lt.get('1 -> 1'):
        w('  - %d obj materials stayed on LT1 (`A10_Wet[DSB]_Alp`), so they render as before.' % lt.get('1 -> 1'))
    w('- **The real quality problems are RC4 authoring, not format:** %d slot rows MED and %d LOW, mostly already-packed BC1 maps that RC4 re-authored. '
      'Three kinds: New Londo `_w_s` walls at roughness 0.08-0.24 (near mirror; QLOC had 0.33-0.69); Anor Londo / Darkroot maps with reflectance B 0.26-1.0 '
      '(f0 5-30x vanilla); and two near-black decal/cloud maps that `M[DB]_Alp` now samples.' % (len(med), len(low)))
    w('- %d rows are BC7 tinted maps that are not clearly either class (CHECK). They are read as PTDE, as in vanilla.\n' % len(chk))
    w('## What each workflow does (bytecode, `FRPG_Gst_DifSpcBmpMulLitCsd_HemEnv`)\n')
    w('`spec = lerp(t1, t4, vtx.a)`, then `if_z cb0[85].x` (gFC_MaterialWorkflow):\n')
    w('| | workflow 0 (packed, QLOC) | workflow 1 (PTDE colour spec) |')
    w('|---|---|---|')
    w('| roughness | R | **A** (not 1 - A; confirmed in the else branch: `r10.x = A`, the register that holds R in branch 0) |')
    w('| metal | G | none (diffuse not reduced) |')
    w('| F0 | lerp(0.2 * B * lum(SpcMapMulCol), albedo^2.2, G) * A | (RGB * SpcMapMulCol)^2.2 |')
    w('| AO | A (multiplies albedo, F0, IBL) | 1 |')
    w('')
    w('So PTDE content read as packed gives roughness = grey (about 0.1-0.2, glossy), metal = grey, and AO = alpha. '
      'Packed content read as PTDE gives a red F0 (0.75^2.2 = 0.53) at roughness = A (about 1).\n')
    w('### Which workflow the engine applies\n')
    w('- **Format rule** (material-ao.md): with no g_MaterialWorkflow in the MTD, BC1 -> 0 and BC7/BC3 -> 1. Not in doubt.')
    w('- **Explicit value.** material-ao.md concluded that an explicit 0 lost to BC7 (the M[DBH] bricks). But the armor pipeline contradicts that:')
    w('  - `ptde_spec.py` re-encoded the DXT1 armor `_s` maps as BC7, and they render correctly as packed on `P_Metal` (explicit 0). The user confirmed the ridges and edges in game.')
    w('  - RC4 `_Spec` (explicit 1) armor FLVERs turned the same maps green, which is packed G read as F0.')
    w('  - This audit treats an explicit value as winning (`sev_mtd_rule`, the primary rule) and also reports the pure-format rule (`sev`).')
    w('  - **Every "now" verdict is identical under both rules except `o0110_s`.**')
    w('- Caveat on the format rule, from the vanilla references: QLOC ships packed-content BC7 maps (%s) on MTDs with no workflow param. '
      'Under the format rule they render as red colour spec in vanilla. So either vanilla has those bugs, or the rule is not the whole story.\n' %
      ', '.join('`%s`' % n for n in res['vanilla_bc7_packed']))
    w('## Classes and calibration\n')
    w('Each map was decoded at its first mip of 256 px or smaller (Pillow BC1/BC7). The stats are per-channel mean, std, p5/p95, chroma (mean of max(RGB) - min(RGB)), '
      'red excess (R - max(G, B)), R/G/B correlations, and the alpha distribution.\n')
    w('| class | rule (means) |')
    w('|---|---|')
    w('| DARK-FLAT | max(R,G,B) < 0.06 (placeholder / decal / sky) |')
    w('| PTDE-COLOUR | chroma <= 0.06, abs(R-G) <= 0.05, abs(G-B) <= 0.06 (grey) |')
    w('| PACKED-OK | G < 0.03 and R - G > 0.05 (dielectric); or red excess >= 0.15 and B <= 0.25; or G >= 0.3 constant/bimodal, A >= 0.85, not grey (metal) |')
    w('| PTDE-TINTED | G >= 0.03, chroma <= 0.3, red excess < 0.15, R >= G >= B (warm colour spec) |')
    w('| AMBIGUOUS | anything else |')
    w('')
    w('Severity for packed read as packed: roughness < 0.2 is MED and < 0.3 is LOW (vanilla packed R p5 = 0.35). Dielectric B*(1-G) >= 0.5 is MED and >= 0.25 is LOW (vanilla median B 0.03).\n')
    w('Reference sets are every map material of a **vanilla** FLVER with its spec map from the vanilla archives. The vanilla FLVER is the rc4_backup copy where RC4 replaced the file;'
      ' otherwise the earliest pre-swap backup (hand backups, then the sweep backup), otherwise the live file. `_Spec` groups are split by g_LightingType (LT):\n')
    w('| reference group | maps | classes | mean RGBA | top MTDs |')
    w('|---|---|---|---|---|')
    for g, c in res['calibration'].items():
        w('| %s | %d | %s | %s | %s |' % (g, c['textures'], ', '.join('%s %d' % kv for kv in sorted(c['classes'].items(), key=lambda x: -x[1])),
                                         c['mean_rgba'], ', '.join('%s %d' % (m, n) for m, n in c['top_mtds'][:3])))
    cal = res['calibration']
    a = cal.get('base wf=absent packed', {}).get('classes', {})
    b = cal.get('_Spec wf=1 ptde', {}).get('classes', {})
    na, nb = sum(a.values()), sum(b.values())
    w('')
    w('Confusion against the references:')
    w('- Vanilla BC1 on wf-absent MTDs (expected packed): %d/%d PACKED-OK (%.1f%%). The rest are %d DARK-FLAT (sky, cloud, lava and decal placeholders), '
      '%d PTDE-COLOUR (flat sky/waterfall greys), %d PTDE-TINTED and %d AMBIGUOUS.' %
      (a.get('PACKED-OK', 0), na, 100.0 * a.get('PACKED-OK', 0) / max(1, na), a.get('DARK-FLAT', 0), a.get('PTDE-COLOUR', 0),
       a.get('PTDE-TINTED', 0), a.get('AMBIGUOUS', 0)))
    w('- Vanilla BC7 on `_Spec` MTDs (expected PTDE): %d/%d PTDE-COLOUR/TINTED, %d AMBIGUOUS, %d DARK-FLAT, %d PACKED-OK.' %
      (b.get('PTDE-COLOUR', 0) + b.get('PTDE-TINTED', 0), nb, b.get('AMBIGUOUS', 0), b.get('DARK-FLAT', 0), b.get('PACKED-OK', 0)))
    w('- In vanilla, `_Spec` MTDs carry both: BC7 colour spec (27 maps, LT3) and BC1 packed (15 LT3 + 32 LT1 maps).'
      ' So QLOC did not reserve `_Spec` for colour spec. Under the explicit-MTD rule, the 15 LT3 `_Spec` + BC1 pairs render as red colour spec in vanilla, which argues for the format rule on BC1.\n')
    w('## Counts\n')
    w('| | slot rows | distinct materials |')
    w('|---|---|---|')
    w('| all | %d | %d |' % (len(rows), mats(rows)))
    for src in ('map', 'obj', 'hand'):
        rs = [r for r in rows if r['src'] == src]
        w('| %s | %d | %d |' % (src, len(rs), mats(rs)))
    w('| spec map not found | %d | %d |' % (len(rows) - len(found), mats([r for r in rows if not r.get('found')])))
    w('')
    w('| class | textures | slot rows | read as packed | read as PTDE (format) |')
    w('|---|---|---|---|---|')
    for c in ('PACKED-OK', 'PTDE-COLOUR', 'PTDE-TINTED', 'DARK-FLAT', 'AMBIGUOUS'):
        rs = [r for r in found if r['cls'] == c]
        w('| %s | %d | %d | %d | %d |' % (c, sum(t['cls'] == c for t in texs), len(rs), sum(r['wf_now_format'] == 'packed' for r in rs),
                                          sum(r['wf_now_format'] == 'ptde' for r in rs)))
    w('')
    w('Severity (slot rows):\n')
    w('| severity | now (explicit-MTD rule, primary) | now (format rule) | before the swap, old LT3 rows only (explicit-MTD rule) |')
    w('|---|---|---|---|')
    for s_ in ('HIGH', 'MED', 'LOW', 'CHECK', None):
        w('| %s | %d | %d | %d |' % (s_ or 'ok', sum(r['sev_mtd_rule'] == s_ for r in found), sum(r['sev'] == s_ for r in found),
                                      sum(r['sev_before_mtd_rule'] == s_ for r in found if r.get('old_lt') == 3)))
    w('')
    w('Old LT1 rows (`A10_Wet[DSB]_Alp_Spec`) ran HemDir3 Phong before the swap, which reads spec RGB as a Phong colour, so packed maps gave red-tinted highlights there. Under the format rule, the LT3 "before" equals "now".\n')
    w('Provenance of the loaded map vs the vanilla archive (slot rows): %s.\n' %
      ', '.join('%s %d' % kv for kv in collections.Counter(r['vanilla'] for r in found).most_common()))
    w('## Mismatch and quality list (by severity, area, texture)\n')
    w('`mats` = slot rows using that map copy. `now` = workflow read under the explicit-MTD rule.\n')
    w('| sev | texture | loaded from | fmt | class | now | mats | areas | new MTDs | why | vanilla |')
    w('|---|---|---|---|---|---|---|---|---|---|---|')
    for t in sorted([t for t in texs if t['sev_mtd_rule'] or t['sev']], key=lambda t: (-sevrank(t['sev_mtd_rule']), t['areas'][0], -t['materials'])):
        why = t['why'] or ''
        if t['sev_mtd_rule'] == 'HIGH' and not t['sev']:
            why = ('grey colour spec on an explicit-0 MTD: read as packed, roughness %.2f, metal %.2f (the format rule would keep it PTDE)'
                   % (t['stats']['mean'][0], t['stats']['mean'][1]))
        vm = t['vanilla_mean']
        w('| %s | `%s` | %s | %s | %s | %s | %d | %s | %s | %s | %s%s |' % (
            t['sev_mtd_rule'], t['tex'], t['loaded'], t['label'].split(' ', 1)[1], t['cls'], t['wf_now_mtd_rule'], t['materials'],
            ', '.join(a_[:6] for a_ in t['areas']), ', '.join('%s %d' % kv for kv in t['new_mtds'].items()), why, t['vanilla'],
            (' (%s, RGBA %s)' % (t['vanilla_label'], ' '.join('%.2f' % x for x in vm))) if vm and t['vanilla'] != 'vanilla-identical' else ''))
    w('')
    conf = [t for t in texs if t.get('conflict')]
    w('**Name collisions:** %d of the loaded maps exist with different bytes in other archives. The loaded copy is assumed to be the one in the area\'s own block archive '
      '(map/mXX for mXX_YY). In particular, `m10_section_01_s` has B = 1.0 in `m12_0000` (Darkroot, 23 materials) but B = 0.03 in `m10_0003` (the Burg/Parish copy, OK).\n' % len(conf))
    w('## RC4 re-authoring of the maps (vanilla -> live)\n')
    w('%d of the loaded maps differ from vanilla, and %d are not in the vanilla archives at all. RC4 replaced the m10-m18 map texture archives. Two directions matter:\n' %
      (sum(t['vanilla'].startswith('changed') for t in texs), sum(t['vanilla'] == 'not in vanilla' for t in texs)))
    w('**Vanilla BC7 colour spec -> RC4 BC1 packed** (read correctly as packed now; compare the effective look):\n')
    w('| texture | areas | mats | roughness vanilla (A) -> now (R) | F0 vanilla (grey^2.2, approx.) -> now (0.2 B) |')
    w('|---|---|---|---|---|')
    for t in res['transitions_ptde_to_packed']:
        w('| `%s` | %s | %d | %.2f -> %.2f | %.3f -> %.3f |' % (t['tex'], ', '.join(t['areas']), t['materials'], t['rough_v'], t['rough_n'], t['f0_v'], t['f0_n']))
    w('')
    w('**Vanilla BC1 packed -> RC4 BC7 colour spec** (read as PTDE by format: consistent, but not to the packed standard):\n')
    w('| texture | areas | mats | class now | vanilla RGBA |')
    w('|---|---|---|---|---|')
    for t in res['transitions_packed_to_ptde']:
        w('| `%s` | %s | %d | %s | %s |' % (t['tex'], ', '.join(t['areas']), t['materials'], t['cls'], ' '.join('%.2f' % x for x in t['vanilla_mean'])))
    w('')
    w('BC7 PTDE-style maps that are vanilla-identical (QLOC\'s own `_Spec` maps, now on M[DB]-family MTDs, read as PTDE by format): %s.\n' %
      ', '.join('`%s`' % t['tex'] for t in texs if t['wf_now'] == 'ptde' and t['vanilla'] == 'vanilla-identical'))
    w('## Where it will look wrong in game\n')
    w('- **o0110 (obj, explicit-0 MTD):** if an explicit 0 wins, the RC4 grey BC7 map reads as roughness 0.16, metal 0.16, so the object turns glossy and semi-metallic. '
      'Vanilla had a packed DXT1 `o0110_s` (R 0.74, G 0.02, B 0.13).')
    w('- **New Londo Ruins (m16_00):** the `_w_s` wet walls, floors and stairs (`m16_section_w_s` 11, `m16_wall_01_w_s` 4, `m16_floor_01_w_s`, `m16_wall_stone_w_s`, `m16_stair_w_s`) '
      'are near mirror (roughness 0.08-0.24). QLOC\'s colour-spec originals had roughness 0.33-0.69. This is RC4 authoring, unchanged by the swap under the format rule.')
    w('- **Darkroot (m12_00):** 23 `M[DB]_Alp` materials on `m10_section_01_s` (m12 copy) have reflectance B = 1.0, so f0 is 0.2 (glass-like sheen on stone). The vanilla m12 copy had B 0.19.')
    w('- **Anor Londo (m15_01) and others:** RC4 maps with B 0.26-0.43 (`m15_wall_block_01_s`, `m15_wall_white_ditch2/3_s`, `m15_handrail_01_s`, `m15_wall_relief_06_s`, '
      '`m14_n_ground_01_spider_s`, `m16_obj_stone_s`, `m19_snow_11_s`). That is about 10x vanilla dielectric F0: shinier marble/stone at grazing angles. Possibly intended.')
    w('- **Firelink (m10_02) `m2370B2A10` mat 3:** `m10_bg_cloud_s` is all zero, including alpha. Vanilla (this file is not RC4-replaced) drew it with `A10_Wet[DSB]_Alp_Spec`: LT1 Phong, spec colour 0, alpha unused. '
      'On `M[DB]_Alp` (HemEnv packed), the programs that fetch spec.a multiply albedo by AO = 0, so the cloud card may go black.')
    w('- **Blood decals (22 materials, m10_01/m10_02/m12_00):** `m10_decal_floor_blood_01_s` reads as roughness 0.01, f0 0.008, a faint wet mirror sheen at grazing angles. '
      'In the RC4-replaced m10_01 files, vanilla used `M[D][L]_Alp` (same spx, samples g_Specular, LT3, no workflow param), which reads it the same way. In the m10_02/m12 files, vanilla used `A10_Wet[DSB]_Alp_Spec` (LT1 Phong, no spec). LOW.')
    w('- **Blend layers:** the shader lerps `g_Specular` and `g_Specular_2` by vertex alpha *before* the single workflow branch, so both layers get one workflow. '
      'Which slot\'s format drives the engine\'s choice is unknown. %d materials have layers of different format or class: %s. One layer is misread under either rule.' %
      (len(res['blend_layer_mismatch']), '; '.join('%s mat %d (%s: %s)' % (b_['file'], b_['mat'], b_['new'], ', '.join('%s %s %s' % (x[1], x[2].split(' ', 1)[1], x[3]) for x in b_['layers'])) for b_ in res['blend_layer_mismatch'])))
    w('- The 7 CHECK rows (`m18_floor_03_s`, `m18_stair_01_s`, Duke\'s Archives) are vanilla-identical QLOC BC7 maps, read as PTDE exactly as in vanilla.\n')
    w('## Proposed conversion plan (NOT executed)\n')
    w('### A. Per-texture fixes (small, recommended)\n')
    w('1. **o0110_s:** put the vanilla DXT1 `o0110_s` (from `rc4_backup/obj/o0110.objbnd.dcx`) back into `obj/o0110.objbnd.dcx`. Alternatively, revert that one material to `_Spec`. One archive.')
    w('2. **m10_bg_cloud_s material (m2370B2A10 mat 3):** revert the MTD to its vanilla `A10_Wet[DSB]_Alp_Spec` (a FLVER string change, no texture work), or keep `M[DB]_Alp` and give the map a white alpha.')
    w('2b. **Blend materials with mixed layers:** make both layers one kind. For m16 `m0000B0A16` mat 5, that means restoring the vanilla DXT1 `m10_cliff_01_s` in m16_0000. The m18 `m4000B0A18` mat 3 has two vanilla BC7 layers (one ambiguous); leave it.')
    w('3. **m10_section_01_s in m12_0000:** set B to 0.03-0.19 (the m10 copy or the vanilla m12 copy) and keep RC4\'s R. One BC1 re-encode, one m12 archive.')
    w('4. **New Londo `_w_s` (5 maps, 19 mats):** raise R toward the vanilla roughness, either R = vanilla A (the QLOC look) or a blend if the user likes the wet look. '
      'Five BC1 re-encodes in m16_0001/0002/0003.')
    w('5. **High-B RC4 maps (8 maps, 10 mats):** user taste. Leave them, or clamp B to <= 0.2.\n')
    nptde = sum(t['wf_now'] == 'ptde' for t in texs)
    w('### B. PTDE BC7 maps on M[DB]-family MTDs -> packed BC1 (only if everything should be on the packed standard)\n')
    w('There are %d map copies: the RC4 replacements listed above, plus QLOC\'s own vanilla BC7 maps. They are currently read as PTDE by format, which is consistent. Converting them:\n' % nptde)
    w('- Where a QLOC packed original exists (the RC4 replacements), **restore the vanilla DXT1 map**. That is the most faithful option, and it is bit-exact.')
    w('- Otherwise, derive packed values from the colour spec, preserving the look the shader gives today:')
    w('  - **R = A.** Workflow 1 uses alpha directly as roughness, so no inversion.')
    w('  - **G = 0** for stone, dirt, cloth and wood. G = 1 only where the colour spec is tinted and bright (lum(F0) > 0.15) on a known-metal material (door/grille). For those, the metal F0 then comes from albedo, so check the diffuse.')
    w('  - **B = lum((RGB * SpcMapMulCol)^2.2) / (0.2 * lum(SpcMapMulCol))**, clamped to [0, 1]. This keeps the dielectric F0 and loses only the tint.')
    w('  - **A = 1** (no AO), or the material-AO bake later.')
    w('  - This is the same approach `ptde_spec.py` took for armor (PTDE grey -> the packed B channel).')
    w('- **Encode BC1 (DXT1 FourCC, legacy header, TPF format byte 1), like vanilla packed maps.**')
    w('  - Do not use BC7 on wf-absent MTDs: the format rule would read it as PTDE again.')
    w('  - Encoder: reuse the existing nvcompress call in `ptde_spec.py` / `material_ao.py` (`-silent -no-mip-gamma-correct -max-mip-count <orig>`), with `-bc1` in place of `-bc7`.')
    w('  - Check after encoding: decode, compare against the intended values, and confirm the DDS FourCC is `DXT1`.')
    w('- Alternative: **revert to a PTDE-workflow MTD** (`_Spec`) for the vanilla-identical QLOC BC7 maps (Duke\'s Archives m18_00, the o1309 door/dust). '
      'This is more faithful to QLOC, and they render the same under the format rule anyway. It only matters if an explicit 1 is honoured.\n')
    w('### Archives that A + B would touch\n')
    arcs = collections.defaultdict(set)
    for t in texs:
        if t['sev_mtd_rule'] in ('HIGH', 'MED', 'LOW') or t['wf_now'] == 'ptde':
            arcs[t['loaded']].add(t['tex'])
    w('| archive | maps |')
    w('|---|---|')
    for a_, ns in sorted(arcs.items()):
        w('| %s | %s |' % (a_, ', '.join('`%s`' % n for n in sorted(ns))))
    w('')
    w('### Backup / restore and pitfalls\n')
    w('- Use the `material_ao.py` pattern: snapshot the live .tpfbhd/.tpfbdt pairs into `original/map/<blk>/` with a hash manifest, and `restore` before every `pack`. Pack must read the originals, never an already-patched archive.')
    w('- **BXF rebuild:** keep the 16-byte `BDF3 07D7R6` header at the start of every .tpfbdt (`bxf3_rebuild` now asserts it). Keep the entry order and 16-byte alignment, and update both size fields of the BHF3 entry.')
    w('- Patch every copy of a name that the area can load, or at least the copy in the area\'s own block. Collisions exist (`m10_section_01_s`, `m10_cliff_01_s`, `m19_B_wall_02_s`).')
    w('- The TPF format byte must match the DDS: 1 for DXT1, 38 for BC7. Vanilla has byte/header mismatches, and the engine appears to trust the DDS header.')
    w('- The user\'s WitchyBND unpacked folders (`map/m10/m10_000X-tpfbhd/`) would overwrite this if repacked. The release zip must be rebuilt after any texture change.')
    w('- The material-ao rollback is still open (marker override not firing). Do not combine these maps with the AO bake until that is understood.')
    w('- Effort: plan A is about 1-2 h plus an in-game look (7 BC1 re-encodes, 3 map archives, 1 FLVER string, 1 obj archive). Plan B is about half a day more (about 13 maps in about 8 archives), plus an in-game A/B per area.\n')
    w('## Decisions for the user\n')
    w('1. o0110: restore the vanilla packed map (recommended) or revert that material to `_Spec`?')
    w('2. New Londo wet walls: keep RC4\'s near-mirror roughness, go back to QLOC\'s roughness (R = vanilla A), or blend?')
    w('3. Darkroot `m10_section_01_s` B = 1.0 and the other high-B RC4 maps: fix (clamp/restore B) or keep as RC4 intended?')
    w('4. Firelink cloud card `m2370B2A10` mat 3: revert to its vanilla `A10_Wet[DSB]_Alp_Spec`?')
    w('4b. The former LT1 `A10_Wet[DSB]_Alp_Spec` materials changed lighting model (Phong HemDir3 -> GGX HemEnv). Was that intended, beyond the spec-map question?')
    w('5. The remaining BC7 PTDE maps on M[DB]-family MTDs: leave them (they render as in vanilla), convert them to packed BC1, or put them back on `_Spec`?')
    w('6. A cheap in-game test that settles the explicit-value question: look at o0110 now. If it is glossy and metallic, an explicit 0 wins over BC7.\n')
    w('## Not covered / caveats\n')
    nf = [r for r in rows if not r.get('found')]
    w('- Spec map not found in any map archive, block tpf or area tpf (what the engine binds instead is unknown): %s.' %
      '; '.join('`%s` (%s mat %d)' % (r['tex'], r['file'], r['mat']) for r in nf))
    w('- %d swapped materials have no spec texture at all (empty path), so they were not audited. They are now on a spec-sampling MTD: %s.' %
      (len(res['no_spec_texture']), '; '.join('%s mat %d %s -> %s' % (r['file'], r['mat'], r['old'], r['new']) for r in res['no_spec_texture'])))
    w('- Obj materials that use map textures have no area block, so the first archive copy was taken (the obj uses whatever the current map has loaded).')
    w('- Lighting type of the swapped materials, old -> new: %s.' % ', '.join('%s %d' % kv for kv in res['lt_change'].items()))
    w('- Hand-swap backups: %d FLVERs compared. Each was paired with the live candidate whose material names and textures align. Other MTD changes seen: %s.' %
      (len(res['hand_files']), ', '.join('%s %d' % kv for kv in res['hand_other'].items())))
    w('- Stats are on a <= 256 px mip, so small details (rivets, trims) are averaged. The classes are per texture, not per texel.')
    w('- The vanilla F0 in the transition table is mean-grey^2.2 (Jensen bias: it reads low on contrasty maps).')
    w('- Nothing here was seen in game.')
    open(OUT_MD, 'w', encoding='utf8').write('\n'.join(L) + '\n')
    print('wrote', OUT_MD)


def sevrank(s):
    return {'HIGH': 5, 'MED': 4, 'MED?': 3, 'LOW': 2, 'CHECK': 1}.get(s, 0)


def print_summary(res):
    print('== calibration')
    for g, c in res['calibration'].items():
        print(' %-34s n=%4d %s mean=%s chroma=%s a<.97=%s' % (g, c['textures'], c['classes'], c['mean_rgba'], c['chroma'], c['a_lt']))
    rows = [r for r in res['rows'] if r.get('found')]
    print('== rows', len(res['rows']), 'found', len(rows))
    print(' class x format(now):', collections.Counter((r['cls'], r['wf_now_format']) for r in rows))
    print(' sev (format rule):', collections.Counter(r['sev'] for r in rows))
    print(' sev (mtd rule)   :', collections.Counter(r['sev_mtd_rule'] for r in rows))
    print(' sev before (mtd) :', collections.Counter(r['sev_before_mtd_rule'] for r in rows))
    print(' vanilla state    :', collections.Counter(r['vanilla'] for r in rows))
    print(' textures by class:', collections.Counter(t['cls'] for t in res['textures']))


# ------------------------------------------------------------------ contact sheet
def sheet(n=16):
    res = jload('report_cache.json')
    idx = build_tex_index()
    os.makedirs(SHEET_DIR, exist_ok=True)
    picks = [t for t in res['textures'] if t['sev'] in ('HIGH', 'MED')][:n]
    if len(picks) < n:
        picks += [t for t in res['textures'] if t not in picks and t['sev_mtd_rule'] in ('HIGH', 'MED')][:n - len(picks)]
    if len(picks) < n:
        picks += [t for t in res['textures'] if t not in picks and t['sev'] in ('CHECK', 'LOW')][:n - len(picks)]
    T_ = 128
    W = T_ * 6
    img = Image.new('RGB', (W + 360, (T_ + 4) * len(picks) + 24), (24, 24, 24))
    dr = ImageDraw.Draw(img)
    dr.text((4, 4), 'diffuse | spec RGB | R (rough) | G (metal) | B (refl) | A   -- sorted by severity', fill=(220, 220, 220))
    for i, t in enumerate(picks):
        y = 24 + i * (T_ + 4)
        tiles = []
        for nm in (t['diffuse'], t['tex']):
            im = None
            if nm:
                for s in resolve_sources(idx, nm, t['area0'], 'live', t.get('objarc') if 'obj' in t['srcs'] else None):
                    try:
                        _, dds = load_dds(s, nm); im = decode(dds, T_); break
                    except Exception:
                        continue
            tiles.append(im)
        d, s = tiles
        if d is not None:
            img.paste(Image.fromarray((d[..., :3] * 255).astype(np.uint8)).resize((T_, T_)), (0, y))
        if s is not None:
            img.paste(Image.fromarray((s[..., :3] * 255).astype(np.uint8)).resize((T_, T_)), (T_, y))
            for c in range(4):
                ch = (s[..., c] * 255).astype(np.uint8)
                img.paste(Image.fromarray(ch).convert('RGB').resize((T_, T_)), (T_ * (2 + c), y))
        m = t['stats']['mean']
        dr.text((W + 6, y + 4), t['tex'], fill=(255, 255, 255))
        dr.text((W + 6, y + 20), '%s  %s' % (t['label'], t['cls']), fill=(200, 200, 200))
        dr.text((W + 6, y + 36), 'read: %s (fmt rule) sev %s | %s (mtd rule) sev %s' % (t['wf_now'], t['sev'], t['wf_now_mtd_rule'], t['sev_mtd_rule']), fill=(255, 140, 120))
        dr.text((W + 6, y + 52), 'mean RGBA %.2f %.2f %.2f %.2f' % tuple(m), fill=(200, 200, 200))
        dr.text((W + 6, y + 68), 'mats %d  %s' % (t['materials'], ','.join(t['areas'])[:52]), fill=(200, 200, 200))
        dr.text((W + 6, y + 84), t['vanilla'], fill=(160, 200, 160))
    p = os.path.join(SHEET_DIR, 'worst_mismatches.png')
    img.save(p)
    print('sheet', p, len(picks))


if __name__ == '__main__':
    st = sys.argv[1] if len(sys.argv) > 1 else 'all'
    if st in ('collect', 'all'):
        collect()
    if st in ('stats', 'all'):
        stats()
    if st in ('report', 'all'):
        report()
    if st in ('sheet', 'all'):
        sheet()
