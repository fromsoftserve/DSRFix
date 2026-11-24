"""All-areas build: the Firelink PTDE match (firelink_stage.py) applied to every map block m10-m18.
Policy (user, 2026-11-22): replicate PTDE's look first, stay PBR compliant, override RC4, keep RC4 resolution/detail.
Builds from the CURRENT live files (m10 already carries the installed Firelink build, m13 the installed spec retune).
Writes ONLY under albedo_audit/staging_all/ (mirrors game paths), and only archives that change.

    py -3 all_stage.py [m11 m12 ...]           plan (dry run), per block
    py -3 all_stage.py --build [m11 m12 ...]   encode, repack, verify, manifest.json + all-areas-install.md

Scope: every texture named as g_Diffuse(_2) / g_Specular(_2) by a live map material (any area), every copy of it in
every block's containers: map/mXX/mXX[dlc]_NNNN.tpfbhd/.tpfbdt, map/mXX/*.tpf.dcx, map/mXX_YY_ZZ_WW/*.tpf.dcx.
A copy is RC4 when rc4_backup has the same archive and its copy differs or is missing (RC4-added); an archive absent
from rc4_backup was not touched by RC4 (QLOC vanilla).

albedo  RC4 copies, plus QLOC `_L` LOD copies, that depart from their PTDE pair: per-channel sRGB affine to PTDE's
        mean/std (firelink_stage.albedo_xform), with the clip fallback / convergence check / flags from the Firelink build.
        PTDE pair: same archive name in PTDE; else the same block; else the audit's port pairing (then corr >= 0.6).
spec    RC4 packed BC1 maps: R/B mean/std back to QLOC vanilla (firelink_stage.spec_xform). Maps the m13 retune installed
        keep their R/B. RC4 non-BC1 spec maps (the engine reads these as PTDE-workflow spec colour) are matched to
        PTDE's spec map like an albedo.
demetal BC1 maps whose metal texels already had F0 < 0.2 from a dark albedo (dark non-metal tagged metal): G -> 0,
        B -> 0.2 per block. Metal that is NOT dim with the live albedo but WOULD go dim after the albedo match is true
        metal: that albedo copy is left as is and listed (the smith tools rule, user decision 2026-11-22).
"""
import sys, os, json, glob, collections, shutil, tempfile, re
from concurrent.futures import ThreadPoolExecutor
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import firelink_stage as F       # noqa: E402
X, S, MAO = F.X, F.S, F.MAO
ROOT, RC4B, LUM = F.ROOT, F.RC4B, F.LUM
STAGE = os.path.join(HERE, 'staging_all')
F.STAGE = STAGE                   # F.out_path / F.repack / F.verify write here
BLOCKS = ['m11', 'm12', 'm13', 'm14', 'm15', 'm16', 'm17', 'm18', 'm10']   # m10 last: it carries copies of other blocks' textures
REAL_METAL = set(F.REAL_METAL)    # user decision: smith tools stay as they are
# lead veto list: obvious metal objects never demetalled even when their metal is dim (listed in the install note)
KEEP_METAL_RE = re.compile(r'smith_tools|sword|chain|gold|bronze|engine|gear|saw_|lantern|chandelier|lattice|pendulum|_metal_|torch_holder|fence')
KEEP_METAL = set()
TRUE_METAL = set()                # albedo names found to be true metal (kept unmatched in every block)


def smith(n):
    return 'smith_tools' in n.lower()


def keep_metal(*names):
    return any(KEEP_METAL_RE.search(n.lower()) for n in names if n)


WALLWHITE = os.path.join(os.path.dirname(HERE), 'wallwhite_fix')
for _rel in ('map/m10/m10_0003.tpfbhd',):
    # the lead installs the 340-entry wallwhite m10_0003 (4 m15_wall_white_01 entries appended) first: build on top of it
    if os.path.exists(os.path.join(WALLWHITE, _rel)):
        F.SRC[_rel] = WALLWHITE
MOD = os.path.dirname(HERE)
FIRELINK_MAN = os.path.join(HERE, 'staging_firelink', 'manifest.json')
M13_MAN = os.path.join(MOD, 'm13_spec_audit', 'staging_m13', 'manifest.json')
md5 = F.md5
_r = F._r


def block_archives(b):
    out = []
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', b, '*.tpfbhd'))):
        if re.fullmatch(b + r'(dlc)?_\d{4}\.tpfbhd', os.path.basename(p)):
            out.append((X.rel(p), 'bhd'))
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', b, '*.tpf.dcx'))):
        out.append((X.rel(p), 'tpf'))
    for p in sorted(glob.glob(os.path.join(ROOT, 'map', b + '_[0-9][0-9]_[0-9][0-9]_[0-9][0-9]', '*.tpf.dcx'))):
        out.append((X.rel(p), 'tpf'))
    return out


def scan(b, names):
    """live copies of `names` in block b, with each copy's rc4_backup counterpart."""
    out = collections.defaultdict(list)
    bvan = collections.defaultdict(set)          # name -> md5s of every rc4_backup copy in this block
    for rel, kind in block_archives(b):
        if os.path.exists(os.path.join(RC4B, rel)):
            for i, _, tpf in F.iter_tpfs(rel, kind, RC4B):
                for t in S.tpf_read(tpf):
                    bvan[t['name'].lower()].add(md5(t['dds']))
    for rel, kind in block_archives(b):
        van = None
        if os.path.exists(os.path.join(RC4B, rel)):
            van = {}
            for i, _, tpf in F.iter_tpfs(rel, kind, RC4B):
                for t in S.tpf_read(tpf):
                    van[(i, t['name'])] = t['dds']
                    van.setdefault((None, t['name'].lower()), t['dds'])
        for i, _, tpf in F.iter_tpfs(rel, kind):
            for t in S.tpf_read(tpf):
                n = t['name'].lower()
                if n not in names:
                    continue
                vd = None if van is None else van.get((i, t['name']), van.get((None, n)))
                if van is None:
                    # archive RC4 did not replace (no rc4_backup copy): RC4 content only if the block's vanilla copies
                    # of this name all differ from it (a loose copy of an RC4 texture)
                    rc4 = bool(bvan.get(n)) and md5(t['dds']) not in bvan[n]
                    vd = next(iter(bvan_dds(b, n)), None) if rc4 else None
                else:
                    rc4 = vd is None or md5(vd) != md5(t['dds'])
                out[n].append(dict(arc=rel, kind=kind, entry=i, name=t['name'], fmt=t['format'], dds=t['dds'],
                                   vanilla_dds=vd, rc4=rc4, rc4_archive=van is not None))
    return out


_BVD = {}


def bvan_dds(b, n):
    """rc4_backup copies of name n in block b (bhd archives first)."""
    if b not in _BVD:
        d = collections.defaultdict(list)
        for rel, kind in block_archives(b):
            if os.path.exists(os.path.join(RC4B, rel)):
                for i, _, tpf in F.iter_tpfs(rel, kind, RC4B):
                    for t in S.tpf_read(tpf):
                        d[t['name'].lower()].append(t['dds'])
        _BVD[b] = d
    return _BVD[b].get(n, [])


def material_names():
    M = X.jload('mats.json')['mats']
    alb, spec, pairs = set(), set(), collections.defaultdict(set)
    for m in M:
        t = dict(m['tex'])
        for dsl, ssl in (('g_Diffuse', 'g_Specular'), ('g_Diffuse_2', 'g_Specular_2')):
            d, s = t.get(dsl), t.get(ssl)
            if d:
                alb.add(d.lower())
            if s:
                spec.add(s.lower())
            if d and s:
                pairs[s.lower()].add(d.lower())
    return alb, spec, pairs


class Ctx:
    def __init__(self):
        self.ptde = X.Ptde()
        MM = X.jload('mats.json')
        self.idx = X.build_index(self.ptde, MM['blocks'], MM['areas'])
        self.port = X.jload('port.json')
        self.port_arc = collections.defaultdict(set)
        for k, v in self.port.items():
            if 'ptde_arc' in v:
                self.port_arc[k.split('|')[0]].add(v['ptde_arc'])
        self.pcache = {}
        self.alb, self.spec, self.pairs = material_names()
        fl = json.load(open(FIRELINK_MAN))
        self.firelink = {t['staged_md5'] for t in fl['textures'] if 'staged_md5' in t}
        self.firelink_files = {f['path']: f['staged_md5'] for f in fl['files']}
        want = {t['staged_md5']: t['live_md5'] for t in fl['textures'] if 'staged_md5' in t}
        self.fl_bytes = {}          # Firelink live md5 -> its installed (staged) dds: same result for every copy of those bytes
        for f in fl['files']:
            if f['path'].endswith('.tpfbhd') or f['path'].endswith('.tpf.dcx'):
                kind = 'bhd' if f['path'].endswith('.tpfbhd') else 'tpf'
                for i, _, tpf in F.iter_tpfs(f['path'], kind, os.path.join(HERE, 'staging_firelink')):
                    for t in S.tpf_read(tpf):
                        h = md5(t['dds'])
                        if h in want:
                            self.fl_bytes[want[h]] = t['dds']
        self.adec, self.sdec = {}, {}   # live md5 -> decision, so every copy of the same bytes gets the same result
        m13 = json.load(open(M13_MAN))
        self.m13 = {}
        for arc, a in m13['archives'].items():
            for n, t in a['textures'].items():
                self.m13[t['new_md5']] = dict(rc4=t.get('rc4'), name=n)
        self.m13_files = {('map/m13/' + k): v for a in m13['archives'].values() for k, v in a['new_md5'].items()}

    def ptde_for(self, c):
        """-> (dds, ptde arc, same_place) or (None, None, None)."""
        n = c['name'].lower()
        srcs = [s for s in self.idx.get(n, []) if s['tree'] == 'ptde']
        if not srcs:
            return None, None, None
        base = c['arc'].split('/')[-1].lower()
        blk = c['arc'].split('/')[1][:3]
        same = [s for s in srcs if s['arc'].split('/')[-1].lower() == base]
        pick, sp = (same, True) if same else ([s for s in srcs if ('/map/%s/' % blk) in s['arc'] or ('/map/%s_' % blk) in s['arc']], True)
        if not pick:
            pick, sp = [s for s in srcs if s['arc'] in self.port_arc.get(n, ())] or srcs, False
        s = pick[0]
        k = (n, s['arc'])
        if k not in self.pcache:
            try:
                self.pcache[k] = X.load_dds(self.ptde, s, n)[1]
            except Exception:
                self.pcache[k] = None
        return self.pcache[k], s['arc'], sp


def fmt_of(dds):
    try:
        return F.dds_layout(dds)[0]
    except AssertionError:
        return 'other (%s)' % dds[84:88].decode('ascii', 'replace')


def clipf(img, mask):
    x = img[..., :3][mask]
    return float(((x <= 0.5 / 255) | (x >= 254.5 / 255)).mean())


def measure_match(dds, P_):
    """Firelink albedo-match decision on the common small size -> dict or skip string."""
    w, h = F.common(dds, P_)
    D, Pi = F.small(dds, w, h), F.small(P_, w, h)
    mask = X.alpha_mask(Pi) & X.alpha_mask(D)
    g, o, sd, sp = F.albedo_xform(D, Pi, mask)
    if not F.departs_albedo(sd, sp, g):
        return 'already within tolerance of PTDE'
    note = None

    def pred(g_, o_):
        Y = D.copy(); Y[..., :3] = np.clip(D[..., :3] * g_ + o_, 0, 1); return Y

    def conv(g_, o_):
        pa = F.rgb_stats(pred(g_, o_), mask)
        r0, r1 = abs(sd['lin'] / sp['lin'] - 1), abs(pa['lin'] / sp['lin'] - 1)
        s0, s1 = abs(sd['sat'] - sp['sat']), abs(pa['sat'] - sp['sat'])
        k0 = abs(sd['contrast'] / max(sp['contrast'], 1e-4) - 1); k1 = abs(pa['contrast'] / max(sp['contrast'], 1e-4) - 1)
        return not (r1 > 0.5 * r0 and s1 > 0.5 * s0 and k1 > 0.5 * k0)
    c0 = clipf(D, mask); cf = clipf(pred(g, o), mask) - c0
    if cf > 0.02:
        g2 = np.clip(sp['mu'] / np.maximum(sd['mu'], 1e-3), 0.25, 4).astype(np.float32); o2 = np.zeros(3, np.float32)
        if clipf(pred(g2, o2), mask) - c0 < cf and conv(g2, o2):
            g, o, note = g2, o2, 'mean-only (mean+contrast match clipped %.3f -> %.3f)' % (c0, c0 + cf)
    if not conv(g, o):
        return 'transform does not converge toward PTDE (alpha-masked stats), left alone'
    return dict(w=w, h=h, mask=mask, D=D, Pi=Pi, g=g, o=o, sd=sd, sp=sp, note=note, corr=F._corr(D, Pi, mask))


def encode_match(dds, g, o, tmp):
    fmt = F.dds_layout(dds)[0]
    if fmt == 'BC7':
        td = tempfile.mkdtemp(dir=tmp)

        def fn(img):
            img = img.copy(); img[..., :3] = img[..., :3] * g + o; return img
        return F.bc7_apply(dds, fn, td)

    def f1(k, c0, c1, bw, bh, lw, lh):
        a, b = F.split565(c0), F.split565(c1)
        return (F.join565(*(a[i] * g[i] + o[i] for i in range(3))), F.join565(*(b[i] * g[i] + o[i] for i in range(3))),
                np.ones(len(c0), bool))
    return F.bc1_edit(dds, f1)[0]


def metal_stats(spec_dds, alb_dds, g=None, o=None):
    sp = F.decode_level(spec_dds, 0)
    hh, ww = sp.shape[:2]
    s = min(1.0, 256 / max(hh, ww))
    w2, h2 = max(1, int(ww * s)), max(1, int(hh * s))
    spm = F.small(spec_dds, w2, h2)
    al = X.decode_to(alb_dds, w2, h2)[..., :3]
    if g is not None:
        al = np.clip(al * g + o, 0, 1)
    lin = np.power(al, 2.2) @ LUM
    met = spm[..., 1] > 0.5
    return float(met.mean()), (float((lin[met] < 0.2).mean()) if met.any() else 0.0)


def do_block(b, ctx, build, recs, files, vers, flags, metal_ex, partial, notes, dem_all):
    names = ctx.alb | ctx.spec
    live = scan(b, names)
    ncop = sum(len(v) for v in live.values())
    tmp = tempfile.mkdtemp(prefix='all_', dir=os.path.join(HERE, 'cache'))
    edits = collections.defaultdict(dict)
    try:
        # ---------- albedo decisions
        amatch = {}                      # (arc, entry, name) -> measure dict
        reuse = {}                       # copies whose bytes the Firelink build already matched
        for n, cps in sorted(live.items()):
            if n not in ctx.alb:
                continue
            for c in cps:
                k = (c['arc'], c['entry'], c['name'])
                lm = md5(c['dds'])
                if lm in ctx.firelink:
                    continue                                   # installed Firelink result
                if lm in ctx.fl_bytes:
                    reuse[k] = c; continue                     # same bytes as a Firelink input: same output
                if lm in ctx.adec:
                    d = ctx.adec[lm]
                    if isinstance(d, str):
                        if d != 'qloc':
                            recs.append(dict(fix='albedo-match', name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'], skipped=d + ' (same bytes as an earlier copy)'))
                    else:
                        amatch[k] = dict(d, c=c)
                    continue
                if not (c['rc4'] or n.endswith('_l')):
                    ctx.adec[lm] = 'qloc'; continue
                base = dict(fix='albedo-match', name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'])
                if smith(n):
                    ctx.adec[lm] = _sk = ('smith tools: left as they are (user decision)'); recs.append(dict(base, skipped=_sk)); continue
                if n in TRUE_METAL:
                    recs.append(dict(base, skipped='true metal (found in another copy): albedo kept')); continue
                fmt = fmt_of(c['dds'])
                if fmt not in ('BC7', 'DXT1'):
                    ctx.adec[lm] = _sk = ('unsupported format %s' % fmt); recs.append(dict(base, skipped=_sk)); continue
                P_, parc, same = ctx.ptde_for(c)
                if P_ is None:
                    ctx.adec[lm] = _sk = ('no PTDE pair'); recs.append(dict(base, skipped=_sk)); continue
                m = measure_match(c['dds'], P_)
                if isinstance(m, str):
                    ctx.adec[lm] = m; recs.append(dict(base, skipped=m, ptde_arc=parc)); continue
                if not same and m['corr'] < 0.6:
                    ctx.adec[lm] = 'PTDE pair from another block and corr %.2f < 0.6 (different picture?)' % m['corr']
                    recs.append(dict(base, skipped=ctx.adec[lm], ptde_arc=parc)); continue
                m['parc'] = parc
                ctx.adec[lm] = m
                amatch[k] = dict(m, c=c)

        def alb_copy(sc):
            """albedo copy paired with a spec copy: same archive, else same block."""
            for an in sorted(ctx.pairs.get(sc['name'].lower(), ())):
                cps = [a for a in live.get(an, []) if a['arc'] == sc['arc']] or live.get(an, [])
                if cps:
                    return an, cps[0]
            return None, None

        # ---------- metal checks: dark non-metal (demetal) vs true metal going dim (keep albedo)
        dem, dem_list = {}, []
        for n, cps in sorted(live.items()):
            if n not in ctx.spec:
                continue
            for c in cps:
                if fmt_of(c['dds']) != 'DXT1':
                    continue
                an, ac = alb_copy(c)
                if ac is None:
                    continue
                ak = (ac['arc'], ac['entry'], ac['name'])
                mf, dim0 = metal_stats(c['dds'], ac['dds'])
                if mf <= 0.05:
                    continue
                mm = amatch.get(ak)
                dim1 = metal_stats(c['dds'], ac['dds'], mm['g'], mm['o'])[1] if mm else dim0
                if smith(an) or smith(n):
                    continue
                if dim0 > 0.5 and dim1 > 0.5:
                    d = dict(albedo=an, albedo_arc=ac['arc'], metal_frac=_r(mf), dim_metal_frac=_r(dim0), dim_after_match=_r(dim1), _ak=ak)
                    if keep_metal(n, an):
                        KEEP_METAL.add(c['name'])
                        recs.append(dict(fix='demetal', name=c['name'], archive=c['arc'], entry=c['entry'], skipped='kept: true-metal veto list',
                                         demetal_check={kk: vv for kk, vv in d.items() if kk != '_ak'}))
                        continue
                    dem[(c['arc'], c['entry'], c['name'])] = d
                    dem_list.append(dict(spec=c['name'], archive=c['arc'], albedo=an, metal_frac=_r(mf), dim=_r(dim0), dim_after=_r(dim1)))
                elif dim0 <= 0.5 and dim1 > 0.5:
                    d = dict(spec=c['name'], albedo=ac['name'], archive=ac['arc'], metal_frac=_r(mf), dim_before=_r(dim0), dim_after=_r(dim1))
                    if mf > 0.3:
                        metal_ex.append(d); TRUE_METAL.add(an)
                    else:
                        partial.append(d)
        for k in [k for k in amatch if k[2].lower() in TRUE_METAL and not amatch[k].get('spec_colour')]:
            c = amatch.pop(k)['c']
            recs.append(dict(fix='albedo-match', name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'],
                             skipped='true metal: PTDE-matched albedo would make its metal dim (F0 < 0.2), kept'))
        # ---------- spec decisions
        sjobs = {}
        for n, cps in sorted(live.items()):
            if n not in ctx.spec:
                continue
            for c in cps:
                k = (c['arc'], c['entry'], c['name'])
                lm = md5(c['dds'])
                if lm in ctx.firelink:
                    continue
                if lm in ctx.fl_bytes:
                    reuse[k] = c; continue
                fmt = fmt_of(c['dds'])
                m13 = ctx.m13.get(lm)
                rc4 = m13['rc4'] if m13 else c['rc4']
                info = dict(rc4=rc4)
                if m13:
                    info['m13_retune'] = 'installed m13 spec retune kept (R/B not re-targeted)'
                if fmt != 'DXT1':
                    if not rc4 or smith(n):
                        recs.append(dict(fix='spec-colour-match', name=c['name'], archive=c['arc'], entry=c['entry'],
                                         skipped='not RC4 (%s)' % fmt if not rc4 else 'smith tools')); continue
                    if fmt not in ('BC7',):
                        recs.append(dict(fix='spec-colour-match', name=c['name'], archive=c['arc'], entry=c['entry'], skipped='unsupported %s' % fmt)); continue
                    P_, parc, same = ctx.ptde_for(c)
                    if P_ is None:
                        recs.append(dict(fix='spec-colour-match', name=c['name'], archive=c['arc'], entry=c['entry'], skipped='no PTDE spec map')); continue
                    m = measure_match(c['dds'], P_)
                    if isinstance(m, str) or (not same and m['corr'] < 0.6):
                        recs.append(dict(fix='spec-colour-match', name=c['name'], archive=c['arc'], entry=c['entry'], ptde_arc=parc,
                                         skipped=m if isinstance(m, str) else 'PTDE pair from another block, corr %.2f' % m['corr'])); continue
                    m['parc'] = parc; m['c'] = c; m['spec_colour'] = True
                    amatch[k] = m
                    continue
                g, o = np.ones(3, np.float32), np.zeros(3, np.float32)
                vd = c['vanilla_dds']
                if lm in ctx.sdec:
                    g, o, q = ctx.sdec[lm]
                    if q:
                        info['spec_to_qloc'] = q
                elif rc4 and not m13 and vd is not None and fmt_of(vd) == 'DXT1' and not smith(n):
                    w, h = F.common(c['dds'], vd)
                    L, V = F.small(c['dds'], w, h), F.small(vd, w, h)
                    if F.departs_spec(L, V):
                        g, o = F.spec_xform(L, V)
                        info['spec_to_qloc'] = dict(gain_RB=[round(float(g[0]), 3), round(float(g[2]), 3)],
                                                    offset_RB=[round(float(o[0]), 3), round(float(o[2]), 3)],
                                                    R_before=F._ms(L[..., 0]), R_qloc=F._ms(V[..., 0]), B_before=F._ms(L[..., 2]), B_qloc=F._ms(V[..., 2]))
                ctx.sdec.setdefault(lm, (g, o, info.get('spec_to_qloc')))
                di = dem.get(k)
                if di:
                    info['demetal_check'] = {kk: vv for kk, vv in di.items() if kk != '_ak'}
                if 'spec_to_qloc' in info or di:
                    sjobs[k] = (c, g, o, di, info)
        n_alb = sum(1 for m in amatch.values() if not m.get('spec_colour'))
        print('%s: firelink-reuse copies %d' % (b, len(reuse)), flush=True)
        print('%s: %d copies in scope, albedo-match %d, spec-colour-match %d, packed spec edits %d (demetal %d)' % (
            b, ncop, n_alb, len(amatch) - n_alb, len(sjobs), sum(1 for v in sjobs.values() if v[3])), flush=True)
        dem_all.extend(dem_list)
        if not build:
            sk = collections.Counter(r.get('skipped') for r in recs if r.get('archive', '').startswith('map/%s' % b) and 'skipped' in r)
            for why, nn in sk.most_common():
                print('    skip %4d  %s' % (nn, why))
            for d in dem_list:
                print('    demetal %-30s %-28s metal %.2f dim %.2f -> %.2f' % (d['spec'], d['archive'].split('/')[-1], d['metal_frac'], d['dim'], d['dim_after']))
            return
        # ---------- encode albedo / spec-colour matches (unique bytes, parallel)
        uniq = {}
        for k, m in amatch.items():
            uniq.setdefault((md5(m['c']['dds']), m['parc']), m)
        res = {}
        with ThreadPoolExecutor(4) as ex:
            ks = list(uniq)
            def safe(q):
                try:
                    return encode_match(uniq[q]['c']['dds'], uniq[q]['g'], uniq[q]['o'], tmp)
                except Exception as e:
                    return 'encode error: %r' % (e,)
            for key, new in zip(ks, ex.map(safe, ks)):
                res[key] = new
        for k, m in sorted(amatch.items(), key=lambda kv: (kv[0][0], str(kv[0][1]), kv[0][2])):
            c = m['c']; new = res[(md5(c['dds']), m['parc'])]
            if isinstance(new, str) or new == c['dds']:
                recs.append(dict(fix='albedo-match', name=c['name'], archive=c['arc'], entry=c['entry'],
                                 skipped=new if isinstance(new, str) else 'encode left it byte-identical')); continue
            A2 = F.small(new, m['w'], m['h'])
            sa = F.rgb_stats(A2, m['mask'])
            clip = [_r(clipf(m['D'], m['mask'])), _r(clipf(A2, m['mask']))]
            info = dict(fix='spec-colour-match' if m.get('spec_colour') else 'albedo-match', ptde_arc=m['parc'], corr=_r(m['corr']),
                        gain=[round(float(v), 3) for v in m['g']], offset=[round(float(v), 3) for v in m['o']], clipped_frac=clip,
                        before=F._st(m['sd'], m['sp']), after=F._st(sa, m['sp']))
            if m['note']:
                info['mode'] = m['note']
            r = dict(name=c['name'], archive=c['arc'], entry=c['entry'], rc4=c['rc4'], fmt_byte=c['fmt'],
                     live_md5=md5(c['dds']), staged_md5=md5(new), **info)
            lr = info['after']['lin_ratio']
            if not 0.95 <= lr <= 1.05 or clip[1] - clip[0] > 0.02:
                r['flag'] = 'after lin ratio %.3f, clipped %.3f -> %.3f' % (lr, clip[0], clip[1])
                flags.append(dict(name=c['name'], archive=c['arc'], flag=r['flag']))
            recs.append(r)
            edits[(c['arc'], c['kind'])].setdefault(c['entry'], {})[c['name']] = (c['fmt'], new)
        for k, c in sorted(reuse.items(), key=lambda kv: (kv[0][0], str(kv[0][1]), kv[0][2])):
            new = ctx.fl_bytes[md5(c['dds'])]
            assert F.dds_layout(new)[0] == F.dds_layout(c['dds'])[0] and len(new) == len(c['dds'])
            recs.append(dict(fix='firelink-reuse', name=c['name'], archive=c['arc'], entry=c['entry'], fmt_byte=c['fmt'],
                             live_md5=md5(c['dds']), staged_md5=md5(new), note='same bytes as a Firelink input: the installed Firelink result'))
            edits[(c['arc'], c['kind'])].setdefault(c['entry'], {})[c['name']] = (c['fmt'], new)
        # ---------- packed spec: R/B to QLOC and/or demetal (BC1 endpoint pass)
        for k, (c, g, o, di, info) in sorted(sjobs.items(), key=lambda kv: (kv[0][0], str(kv[0][1]), kv[0][2])):
            dds = c['dds']
            adds = ag = ao = None
            if di:
                ac = next(a for a in live[di['_ak'][2].lower()] if (a['arc'], a['entry'], a['name']) == di['_ak'])
                adds = ac['dds']
                if di['_ak'] in amatch:
                    ag, ao = amatch[di['_ak']]['g'], amatch[di['_ak']]['o']

            def f1(lv, c0, c1, bw, bh, lw, lh, g=g, o=o, adds=adds, ag=ag, ao=ao, dds=dds, sq='spec_to_qloc' in info):
                r0, r1 = F.split565(c0), F.split565(c1)
                n0 = [r0[i] * g[i] + o[i] for i in range(3)]; n1 = [r1[i] * g[i] + o[i] for i in range(3)]
                sel = np.zeros(len(c0), bool)
                if adds is not None:
                    sp = F.decode_level(dds, lv)
                    al = X.decode_to(adds, lw, lh)[..., :3]
                    if ag is not None:
                        al = np.clip(al * ag + ao, 0, 1)
                    lin = np.power(np.clip(al, 0, 1), 2.2) @ LUM
                    bad = (sp[..., 1] > 0.15) & (lin < 0.2)
                    H, W = bh * 4, bw * 4
                    pad = np.zeros((H, W), np.float32); pad[:lh, :lw] = bad
                    cnt = np.zeros((H, W), np.float32); cnt[:lh, :lw] = 1
                    frac = pad.reshape(bh, 4, bw, 4).sum((1, 3)) / np.maximum(cnt.reshape(bh, 4, bw, 4).sum((1, 3)), 1)
                    sel = (frac > 0.5).ravel()
                    for nn in (n0, n1):
                        nn[1] = np.where(sel, 0.0, nn[1]); nn[2] = np.where(sel, 0.2, nn[2])
                return F.join565(*n0), F.join565(*n1), sel | sq
            before = F.decode_level(dds, 0)
            try:
                new, st = F.bc1_edit(dds, f1)
            except Exception as e:
                recs.append(dict(fix='spec', name=c['name'], archive=c['arc'], entry=c['entry'], skipped='edit error: %r' % (e,))); continue
            if new == dds:
                continue
            after = F.decode_level(new, 0)
            info.update(fix='+'.join(x for x in (('spec-to-qloc' if 'spec_to_qloc' in info else ''), ('demetal' if di else '')) if x),
                        blocks=st, metal_frac=[_r((before[..., 1] > 0.5).mean()), _r((after[..., 1] > 0.5).mean())],
                        R_mean=[_r(before[..., 0].mean()), _r(after[..., 0].mean())], B_mean=[_r(before[..., 2].mean()), _r(after[..., 2].mean())])
            recs.append(dict(name=c['name'], archive=c['arc'], entry=c['entry'], fmt_byte=c['fmt'], live_md5=md5(dds), staged_md5=md5(new), **info))
            edits[(c['arc'], c['kind'])].setdefault(c['entry'], {})[c['name']] = (c['fmt'], new)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if not edits:
        return
    fs = F.repack(edits)
    for f in fs:
        f['touched_by'] = touched(f['path'], f['live_md5'], ctx)
        src = F.SRC.get(f['path']) or F.SRC.get(f['path'][:-3] + 'bhd')
        if src:
            f['source'] = X.rel(os.path.join(src, f['path'])) if False else os.path.relpath(os.path.join(src, f['path']), MOD).replace(chr(92), '/')
            f['touched_by'] = 'BUILT ON the staged wallwhite fix (%s); install that first, its md5 = live md5 here' % f['source']
        notes.append(f) if f['touched_by'] else None
    files.extend(fs)
    vers.extend(F.verify(edits, recs))
    del edits


def touched(rel, live_md5, ctx):
    if ctx.firelink_files.get(rel) == live_md5:
        return 'installed Firelink albedo build (firelink_albedo_backup_2026-11-22)'
    if ctx.m13_files.get(rel) == live_md5:
        return 'installed m13 spec retune (m13_spec_backup_2026-11-22)'
    vp = os.path.join(RC4B, rel)
    if os.path.exists(vp) and md5(open(vp, 'rb').read()) == live_md5:
        return 'live == rc4_backup (QLOC vanilla, RC4 did not change it)'
    if not os.path.exists(vp):
        return 'not in rc4_backup (QLOC vanilla or unknown origin)'
    return None


def main():
    build = '--build' in sys.argv
    blocks = [a for a in sys.argv[1:] if a in BLOCKS] or BLOCKS
    ctx = Ctx()
    recs, files, vers, flags, metal_ex, partial, notes, dem_all = [], [], [], [], [], [], [], []
    if build:
        if os.path.exists(STAGE):
            shutil.rmtree(STAGE)
        os.makedirs(STAGE)
    for b in blocks:
        do_block(b, ctx, build, recs, files, vers, flags, metal_ex, partial, notes, dem_all); _BVD.clear()
        if build:
            json.dump(dict(blocks_done=blocks[:blocks.index(b) + 1], files=files, textures=recs, flags=flags, true_metal_kept=metal_ex,
                           demetal=dem_all), open(F.out_path('progress.json'), 'w'), indent=1, default=float)
    if not build:
        print('true-metal exclusions:', [(d['albedo'], d['archive']) for d in metal_ex])
        print('partial metal going dim:', [(d['albedo'], d['archive']) for d in partial])
        return
    on_disk = sorted(os.path.relpath(os.path.join(dp, f), STAGE).replace(chr(92), '/') for dp, _, fs in os.walk(STAGE) for f in fs
                     if f not in ('progress.json', 'manifest.json'))
    assert on_disk == sorted(f['path'] for f in files), ('staging dir != manifest', on_disk)
    for f in files:
        assert md5(open(F.out_path(f['path']), 'rb').read()) == f['staged_md5'], f['path']
        assert md5(open(F.src_path(f['path']), 'rb').read()) == f['live_md5'], ('source changed during build', f['path'])
    man = dict(date='2026-11-22', policy='PTDE look first, PBR compliant, RC4 overridden; built on the current live files',
               blocks=blocks, files=files, textures=recs, verify=vers, flags=flags, true_metal_kept=metal_ex,
               partial_metal_dim_after_match=partial, demetal_detail=dem_all, keep_metal=sorted(KEEP_METAL),
               demetal=sorted({r['name'] for r in recs if 'demetal' in r.get('fix', '') and 'staged_md5' in r}))
    json.dump(man, open(F.out_path('manifest.json'), 'w'), indent=1, default=float)
    print('manifest ->', F.out_path('manifest.json'))
    note(man)


def note(man):
    T = man['textures']
    done = [t for t in T if 'staged_md5' in t]
    alb = [t for t in done if t['fix'] == 'albedo-match']
    scol = [t for t in done if t['fix'] == 'spec-colour-match']
    spc = [t for t in done if t['fix'] not in ('albedo-match', 'spec-colour-match', 'firelink-reuse')]
    reu = [t for t in done if t['fix'] == 'firelink-reuse']
    L = ['# All map areas PTDE-match build: install / restore', '',
         'Built %s by `albedo_audit/all_stage.py --build` from the CURRENT live files. Same steps as the installed Firelink build.' % man['date'],
         'Staged files mirror game paths under `albedo_audit/staging_all/`. Only archives that change are staged. Nothing in the game folder was written.', '',
         '## Install (game closed, after the user approves)', '',
         '1. Check every live file\'s md5 against `live md5` below. Stop if any differs: that archive changed after the build.',
         '2. Back up those live files (for example `dsrr shader mod/all_albedo_backup_<date>/<same path>`).',
         '3. Copy each `staging_all/<path>` over `<game>/<path>`, then check that the md5 equals `staged md5`. Copy a `.tpfbhd` and its `.tpfbdt` together.', '',
         '## Restore', '', 'Copy the backups back. The md5s must equal `live md5` again.', '',
         '| path | live md5 | staged md5 | size live -> staged | live state |', '|---|---|---|---|---|']
    for f in man['files']:
        L.append('| `%s` | `%s` | `%s` | %d -> %d | %s |' % (f['path'], f['live_md5'], f['staged_md5'], f['live_size'], f['staged_size'],
                                                             f.get('touched_by') or 'RC4 (differs from rc4_backup)'))
    L += ['', '## Summary', '',
          '- **%d albedo copies** matched per channel to PTDE (mean + contrast, so saturation and tint too). RC4 resolution and detail are kept.' % len(alb),
          '- **%d RC4 non-BC1 spec maps** (read by the engine as PTDE-workflow spec colour) matched to PTDE\'s spec map the same way.' % len(scol),
          '- **%d packed BC1 spec maps** changed: RC4 R/B back to QLOC vanilla, and/or demetal (G=0, B=0.2 on dark-metal blocks). Spec maps from the installed m13 retune keep their R/B.' % len(spc),
          '- The m10 textures already done by the installed Firelink build were not touched again. Copies elsewhere with the same original bytes get the Firelink result (`firelink-reuse`).',
          '- Copies of the same texture bytes in several blocks get the same decision and transform (blocks m11-m18 decide first, m10 last).',
          '- `map/m10/m10_0003` is built on the staged wallwhite fix (340 entries, 4 m15_wall_white_01 entries appended). Install the wallwhite fix first, or install this m10_0003 directly in place of both. Every entry and its order is kept.', '']
    L += ['## True metal kept (albedo not matched)', '',
          'These are true metal: with the live albedo their metal is not dim, but the PTDE-matched albedo would make most of it F0 < 0.2. Same rule as the smith tools, which also stay as they are (user decision).', '']
    L += ['- `%s` (spec `%s`, %s): metal %.0f %%, dim %.0f %% -> %.0f %%' % (d['albedo'], d['spec'], d['archive'], 100 * d['metal_frac'],
                                                                          100 * d['dim_before'], 100 * d['dim_after']) for d in man['true_metal_kept']] or ['- none']
    L += ['', '## Demetal veto (obvious metal objects kept as metal although dim; lead/user can lift this)', '',
          'Rule: name matches `%s`.' % KEEP_METAL_RE.pattern, '']
    L += ['- ' + ', '.join('`%s`' % n for n in man.get('keep_metal', []))] if man.get('keep_metal') else ['- none']
    L += ['', '## Demetalled (dim metal turned dielectric: G=0, B=0.2)', '']
    L += ['- `%s` (%s, albedo `%s`): metal %.0f %%, dim %.0f %%' % (d['spec'], d['archive'], d['albedo'], 100 * d['metal_frac'], 100 * d['dim_after'])
          for d in man.get('demetal_detail', [])] or ['- none']
    L += ['', '## Partial metal that goes dim after the match (albedo matched, spec untouched)', '']
    L += ['- `%s` (spec `%s`, %s): metal %.0f %%, dim %.0f %% -> %.0f %%' % (d['albedo'], d['spec'], d['archive'], 100 * d['metal_frac'],
                                                                          100 * d['dim_before'], 100 * d['dim_after']) for d in man['partial_metal_dim_after_match']] or ['- none']
    L += ['', '## Flagged (check in game)', '']
    L += ['- `%s` (%s): %s' % (x['name'], x['archive'], x['flag']) for x in man['flags']] or ['- none']
    low = [t for t in alb + scol if t.get('corr', 1) < 0.6]
    L += ['', '## Low-correlation pairs (RC4 redrew or offset the texture; matched on tone only)', '']
    L += ['- `%s` (%s) corr %.2f, ratio %.2f -> %.2f' % (t['name'], t['archive'], t['corr'], t['before']['lin_ratio'], t['after']['lin_ratio']) for t in low] or ['- none']
    L += ['', '## Albedo / spec-colour matches', '', '| texture | archive | fix | lin ratio before -> after | sat diff | contrast | corr |', '|---|---|---|---|---|---|---|']
    for t in sorted(alb + scol, key=lambda t: (t['archive'], t['name'])):
        L.append('| %s | %s | %s | %.2f -> %.2f | %+.3f -> %+.3f | %.2f -> %.2f | %.2f |' % (
            t['name'], t['archive'], t['fix'], t['before']['lin_ratio'], t['after']['lin_ratio'], t['before']['sat_diff'], t['after']['sat_diff'],
            t['before']['contrast_ratio'], t['after']['contrast_ratio'], t['corr']))
    L += ['', '## Firelink reuse (same original bytes as a Firelink input: the installed Firelink result)', '']
    L += ['- `%s` (%s)' % (t['name'], t['archive']) for t in reu] or ['- none']
    L += ['', '## Packed spec edits', '', '| texture | archive | fix | metal frac | R mean | B mean |', '|---|---|---|---|---|---|']
    for t in sorted(spc, key=lambda t: (t['archive'], t['name'])):
        L.append('| %s | %s | %s | %.2f -> %.2f | %.2f -> %.2f | %.3f -> %.3f |' % (
            t['name'], t['archive'], t['fix'], t['metal_frac'][0], t['metal_frac'][1], t['R_mean'][0], t['R_mean'][1], t['B_mean'][0], t['B_mean'][1]))
    sk = collections.defaultdict(list)
    for t in T:
        if 'skipped' in t:
            sk[t['skipped'] if not t['skipped'].startswith(('true metal', 'PTDE pair from')) else t['skipped'].split(':')[0].split(' and corr')[0].split(', corr')[0]].append(t)
    L += ['', '## Not changed', '']
    for why, ts in sorted(sk.items(), key=lambda kv: -len(kv[1])):
        L.append('- **%s** (%d): %s' % (why, len(ts), ', '.join(sorted({'`%s`' % t['name'] for t in ts}))[:4000]))
    L.append('')
    open(os.path.join(HERE, 'all-areas-install.md'), 'w', encoding='utf8').write('\n'.join(L))
    print('install note ->', os.path.join(HERE, 'all-areas-install.md'))


if __name__ == '__main__':
    if '--note' in sys.argv:
        note(json.load(open(os.path.join(STAGE, 'manifest.json'))))
    else:
        main()
