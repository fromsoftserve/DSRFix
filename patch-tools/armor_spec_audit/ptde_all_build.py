"""PTDE for everything: build stages (2026-11-24). Audit = ptde_albedo_all.py audit (work/albedo_all.json).
    py -3 ptde_all_build.py albedo     per-channel PTDE gains -> work/albedo_all/<md5>.dds (one per unique texture)
    py -3 ptde_all_build.py chrspec    chr metal B for the spec mode -> work/albedo_all/spec/chr_<stem>_<spec>.dds
    py -3 ptde_all_build.py partspec   parts metal maps with no aligned PTDE: B that keeps today's F0 in spec mode
    py -3 ptde_all_build.py stage      -> staged_ptdeall/ (generic list manifest; install_lanes.py install ptdeall)

Spec mode (metal_roughness_patch/ptde_specmode_patch.py): metal F0 = (PtdeSpec * B)^PtdeGamma, PtdeSpec 2.5 = PTDE's
P_Metal power, so B on metal = PTDE grey * PTDE MTD SpcPow / 2.5 (parts P_Metal: SpcPow 2.5 -> B = grey, already so).
Without an aligned PTDE map, B = today's F0^(1/2.2) / 2.5 (unchanged look at the defaults).
chr metal needs the tag-2 MTDs (metal_roughness_patch/ptde_chr_tag.py).
"""
import sys, os, json, hashlib, tempfile
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptde_albedo_all import *          # noqa: F401,F403  (common, BS, CC, F, X, REP, OUTD, G_MIN, G_MAX, md5)
import mtd_params as MP

SPD = os.path.join(OUTD, 'spec'); os.makedirs(SPD, exist_ok=True)
SPR = os.path.join(WORK, 'albedo_all_spec.json')
STG = os.path.join(HERE, 'staged_ptdeall')
lin = lambda x: np.power(np.clip(x, 0, 1), 2.2)


# ------------------------------------------------------------------ albedo gains
def gain_dds(dds, g, tmp):
    fmt = F.dds_layout(dds)[0]
    if fmt == 'BC7':
        td = tempfile.mkdtemp(dir=tmp)

        def fn(img):
            img = img.copy(); img[..., :3] = np.clip(img[..., :3] * g, 0, 1); return img
        return F.bc7_apply(dds, fn, td)
    if fmt == 'DXT1':
        def f1(k, c0, c1, bw, bh, lw, lh):
            a, b = F.split565(c0), F.split565(c1)
            return (F.join565(*(a[i] * g[i] for i in range(3))), F.join565(*(b[i] * g[i] for i in range(3))),
                    np.ones(len(c0), bool))
        return F.bc1_edit(dds, f1)[0]
    raise ValueError(fmt)


def _src_dds(r):
    if r['kind'] == 'parts':
        return load_archive(os.path.join(PARTS, r['file']))[0][r['tex']]['dds']
    return CC.load_chr(r['file'])[0][r['tex']]['dds']


def _albedo_one(r):
    out = os.path.join(OUTD, r['md5'] + '.dds')
    if os.path.exists(out):
        return r['md5'], 'cached'
    try:
        dds = _src_dds(r)
        assert md5(dds) == r['md5']
        g = np.clip(np.array(r['gain'], np.float32), G_MIN, G_MAX)
        tmp = os.path.join(OUTD, 'tmp'); os.makedirs(tmp, exist_ok=True)
        new = gain_dds(dds, g, tmp)
        assert len(new) == len(dds), 'size changed'
        open(out, 'wb').write(new)
        return r['md5'], 'ok'
    except Exception as e:
        return r['md5'], 'ERR ' + repr(e)


def albedo():
    rows = [r for r in json.load(open(REP)) if r['decision'] == 'gain']
    uniq = {}
    for r in rows:
        uniq.setdefault(r['md5'], r)
    print('albedo textures to re-gain:', len(uniq), flush=True)
    bad = []
    with Pool(4) as p:
        for i, (m, st) in enumerate(p.imap_unordered(_albedo_one, list(uniq.values()))):
            if st.startswith('ERR'):
                bad.append((m, st)); print(m, st, flush=True)
            if i % 25 == 0:
                print(i, '/', len(uniq), flush=True)
    print('albedo build done, errors:', len(bad), bad[:5])


# ------------------------------------------------------------------ chr metal B
def chr_tag2(mtd):
    p = MP.params(mtd)
    if not p or not p.get('found') or p['dif_pow'] is None or p['spc_pow'] is None:
        return False
    l = lambda c: c[0] * .212673 + c[1] * .715152 + c[2] * .072175
    return (mtd.startswith('C_') and l(p['spc_col']) * p['spc_pow'] > 0.75 and not p['ghost']
            and not p['spec_named'] and p.get('wf') != 1)


_PT = {}
def ptde_spcpow(mtd, default):
    if 'd' not in _PT:
        import albedo_audit as AA
        _PT['d'] = AA.mtd_dict(AA.Ptde().read('/mtd/Mtd.mtdbnd'))
    info = _PT['d'].get(mtd.lower())
    v = info['params'].get('g_SpecularMapColorPower') if info else None
    x = v[1] if v else None
    if isinstance(x, (list, tuple)): x = x[0]
    return float(x) if x else default


def _chrspec_one(stem):
    import chr_build as CB
    res = {}
    try:
        texs, flvers = CC.load_chr(stem)
        binders = CB.binders_of(flvers, texs)
        pt = None
        for sn, bl in binders.items():
            tagged = sorted({b['mtd'] for b in bl if chr_tag2(b['mtd'])})
            if not tagged:
                continue
            alb = next((b['dif'] for b in bl if b['dif']), None)
            if not alb:
                continue
            Sd = texs[sn]['dds']; kind = CB.fam(Sd)
            if kind not in ('BC7', 'BC1'):
                res[sn] = dict(skip='format ' + kind); continue
            S = decode(Sd); h, w = S.shape[:2]
            met = S[..., 1] >= 128
            if met.sum() < 100:
                continue
            A = np.asarray(Image.fromarray(decode(texs[alb]['dds'])).resize((w, h), Image.BILINEAR))
            if pt is None:
                pt = CC.ptde_chr(stem)
            P, corr_ = CB.ptde_aligned(pt, alb, sn, A)
            eff = MP.params(tagged[0])['spc_eff'] or 1.0
            if P is not None:
                pp = ptde_spcpow(tagged[0], eff)
                b = P * pp / 2.5; src = 'ptde'
            else:
                pp = None
                b = ((A[..., :3].astype(np.float32) / 255) @ X.LUM) * eff / 2.5; src = 'albedo (today F0)'
            b = np.clip(b, 0, 1)
            out = S.copy()
            out[..., 2] = np.where(met, (b * 255 + .5).astype(np.uint8), S[..., 2])
            alpha = bool((S[..., 3] < 255).any())
            o = os.path.join(SPD, 'chr_%s_%s.dds' % (stem, sn))
            dds, err = CB.encode(out, o, kind, alpha)
            res[sn] = dict(src=src, mtd=tagged, ptde_spcpow=pp, kind=kind, metal=round(float(met.mean()), 3), corr=corr_,
                           B_before=round(float(np.median(S[..., 2][met])) / 255, 3),
                           B_after=round(float(np.median(out[..., 2][met])) / 255, 3), err=err)
    except Exception as e:
        res['_error'] = repr(e)
    return stem, res


def chrspec():
    rep = {}
    with Pool(4) as p:
        for stem, r in p.imap_unordered(_chrspec_one, CC.chr_stems()):
            if r:
                rep[stem] = r
                print(stem, {k: (v.get('src') or v.get('skip')) if isinstance(v, dict) else v for k, v in r.items()}, flush=True)
    old = json.load(open(SPR)) if os.path.exists(SPR) else {}
    old['chr'] = rep
    json.dump(old, open(SPR, 'w'), indent=1)


# ------------------------------------------------------------------ parts metal without PTDE
def _partspec_one(r):
    arch, alb, sn = r['archive'], r['albedo'], r['spec']
    try:
        texs, _ = load_archive(os.path.join(PARTS, arch))
        if sn not in texs or alb not in texs:
            return sn, None
        if texs[sn]['format'] != 38:
            return sn, dict(skip='not BC7')
        A0 = decode(texs[alb]['dds'])
        P, _ = BS.ptde_aligned(arch, alb, A0)
        if P is not None:
            return sn, None                              # B on metal already = PTDE grey
        S = decode(texs[sn]['dds']); h, w = S.shape[:2]
        met = S[..., 1] >= 128
        if met.sum() < 100:
            return sn, None
        A = np.asarray(Image.fromarray(A0).resize((w, h), Image.BILINEAR)).astype(np.float32) / 255
        B = S[..., 2].astype(np.float32) / 255
        f0 = np.minimum((lin(A[..., :3]) @ X.LUM) * 3 * B, 1)           # today's tagged-metal F0
        b = np.clip(np.power(f0, 1 / 2.2) / 2.5, 0, 1)
        out = S.copy(); out[..., 2] = np.where(met, (b * 255 + .5).astype(np.uint8), S[..., 2])
        o = os.path.join(SPD, 'parts_%s.dds' % sn)
        png = o[:-4] + '.png'; Image.fromarray(out, 'RGBA').save(png)
        err = BS.encode(png, o, w, h, out)
        os.remove(png)
        return sn, dict(archive=arch, src='no PTDE: today F0', B_before=round(float(np.median(B[met])), 3),
                        B_after=round(float(np.median(b[met])), 3), err=err)
    except Exception as e:
        return sn, dict(error=repr(e))


def partspec():
    rows = {}
    for r in json.load(open(ISL_JSON)):
        if any(m.get('cls') == 'metal' for m in r.get('mats', [])):
            rows.setdefault(r['spec'], r)
    for r in json.load(open(os.path.join(WORK, 'wp', 'islands.json'))):
        if r.get('dup') or 'spec' not in r:
            continue
        if any(m.startswith('P_Metal[DSB]') for m in r.get('mtds', [])):
            rows.setdefault(r['spec'], r)
    print('parts metal maps to check:', len(rows), flush=True)
    rep = {}
    with Pool(4) as p:
        for sn, st in p.imap_unordered(_partspec_one, list(rows.values())):
            if st:
                rep[sn] = st; print(sn, st, flush=True)
    old = json.load(open(SPR)) if os.path.exists(SPR) else {}
    old['parts'] = rep
    json.dump(old, open(SPR, 'w'), indent=1)


# ------------------------------------------------------------------ unified spec pass (supersedes chrspec / partspec)
TAG1 = ('P_Metal[DSB].mtd', 'P_Metal[DSB]_Alp.mtd', 'P_Metal[DSB]_Edge.mtd')
HOLD = os.path.join(WORK, 'albedo_all_hold.json')
SPEC2 = os.path.join(WORK, 'albedo_all_spec2.json')
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
from ptde_chr_tag import wants_tag2   # noqa: E402
from PIL import ImageDraw              # noqa: E402

_L = lambda c: c[0] * .212673 + c[1] * .715152 + c[2] * .072175


def mtd_gate(m):
    p = MP.params(m)
    return bool(p and p.get('found') and p['spc_pow'] is not None and _L(p['spc_col']) * p['spc_pow'] > 0.75)


def mtd_tag(m):
    if m in TAG1:
        return 1
    p = MP.params(m)
    if p and p.get('found') and p['dif_pow'] is not None and p['spc_pow'] is not None and wants_tag2(m, p, mtd_gate(m)):
        return 2
    return 0


def raster(b, W, H):
    """mask of the texels this binder's LOD0 faces cover in its spec texture."""
    fl = b['fl']; img = Image.new('L', (W, H), 0); dr = ImageDraw.Draw(img)
    for mesh in fl.meshes:
        if mesh['material'] != b['mat']:
            continue
        uv = uvs(fl, mesh, 0)
        if uv is None:
            continue
        for fs in fl.mesh_lod0_facesets(mesh):
            for a, bb, c in fl.triangles(fs):
                pts = [((uv[i, 0] % 1.0) * W, (uv[i, 1] % 1.0) * H) for i in (a, bb, c)]
                xs = [p[0] for p in pts]; ys = [p[1] for p in pts]
                if max(xs) - min(xs) > W / 2 or max(ys) - min(ys) > H / 2:
                    continue
                dr.polygon(pts, fill=1)
    return np.asarray(img) > 0


def _spec_one(job):
    import chr_build as CB
    kind, name = job
    res, hold = {}, []
    try:
        if kind == 'chr':
            texs, flvers = CC.load_chr(name); pt = None
        else:
            texs, flvers = load_archive(os.path.join(PARTS, name))
        binders = CB.binders_of(flvers, texs)
        for sn, bl in binders.items():
            Sd = texs[sn]['dds']; key = md5(Sd)
            S_ = None
            # albedo hold: bound to a metal-capable MTD that the spec mode does not cover
            for b in bl:
                if b['dif'] and mtd_gate(b['mtd']) and not mtd_tag(b['mtd']):
                    if S_ is None: S_ = decode(Sd)
                    fr = float((S_[..., 1] >= 128).mean())
                    if fr >= 0.02:
                        hold.append((b['dif'], md5(texs[b['dif']]['dds']), b['mtd'], round(fr, 3), name))
            tb = [b for b in bl if mtd_tag(b['mtd'])]
            if not tb:
                continue
            alb = next((b['dif'] for b in tb if b['dif']), None)
            if not alb:
                continue
            o = os.path.join(SPD, 'u_%s_%s.dds' % (sn, key[:10]))
            if os.path.exists(o):
                res[sn] = dict(cached=os.path.basename(o)); continue
            fam_ = CB.fam(Sd)
            if fam_ not in ('BC7', 'BC1'):
                res[sn] = dict(skip='format ' + fam_); continue
            S = S_ if S_ is not None else decode(Sd); h, w = S.shape[:2]
            met = S[..., 1] >= 128
            if met.sum() < 100:
                continue
            A0 = decode(texs[alb]['dds'])
            A = np.asarray(Image.fromarray(A0).resize((w, h), Image.BILINEAR)).astype(np.float32) / 255
            if kind == 'chr':
                if pt is None: pt = CC.ptde_chr(name)
                P, _ = CB.ptde_aligned(pt, alb, sn, (A * 255).astype(np.uint8))
            else:
                Pf, _ = BS.ptde_aligned(name, alb, A0)
                P = None if Pf is None else np.asarray(Image.fromarray(Pf.astype(np.float32), 'F').resize((w, h), Image.BILINEAR))
            B = S[..., 2].astype(np.float32) / 255
            Alin = np.power(A[..., :3], 2.2) @ X.LUM
            Asrgb = A[..., :3] @ X.LUM
            # per-texel binder: higher PTDE power paints last; uncovered metal texels -> the largest tagged binder
            info = []
            for b in tb:
                eff = MP.params(b['mtd'])['spc_eff'] or 1.0
                info.append((ptde_spcpow(b['mtd'], eff), eff, mtd_tag(b['mtd']), b))
            info.sort(key=lambda x: x[0])
            idx = np.zeros((h, w), np.int8)
            for i, (pp, eff, tg, b) in enumerate(info):
                idx[raster(b, w, h)] = i + 1
            for b in bl:                                   # untagged binders over the top: keep their B
                if not mtd_tag(b['mtd']):
                    idx[raster(b, w, h)] = -1
            cnt = [int((idx == i + 1).sum()) for i in range(len(info))]
            idx[idx == 0] = int(np.argmax(cnt)) + 1
            bn = B.copy(); f0_now = np.zeros_like(B)
            for i, (pp, eff, tg, b) in enumerate(info):
                z = met & (idx == i + 1)
                if not z.any(): continue
                f0_now[z] = np.minimum(Alin[z] * 3 * B[z], 1) if tg == 1 else np.minimum(np.power(np.clip(Asrgb[z] * eff, 0, 1), 2.2), 1)
                if P is not None:
                    bn[z] = P[z] * pp / 2.5
                else:
                    bn[z] = np.power(f0_now[z], 1 / 2.2) / 2.5
            bn = np.clip(bn, 0, 1)
            z = met & (idx > 0)
            if not z.any():
                continue
            if np.abs(bn[z] - B[z]).mean() < 3 / 255:
                continue                                   # already PTDE (tag-1 armor/weapons with aligned PTDE)
            out = S.copy(); out[..., 2] = np.where(z, (bn * 255 + .5).astype(np.uint8), S[..., 2])
            alpha = bool((S[..., 3] < 255).any())
            dds, err = CB.encode(out, o, fam_, alpha)
            f0_new = np.minimum(np.power(np.clip(2.5 * bn[z], 0, 1), 2.2), 1)
            q = lambda a: [round(float(x), 3) for x in np.percentile(a, [50, 90])]
            res[sn] = dict(file=os.path.basename(o), src='ptde' if P is not None else 'today F0', mtds=[x[3]['mtd'] for x in info],
                           pow=[x[0] for x in info], kind=fam_, metal=round(float(z.mean()), 3),
                           F0_now=q(f0_now[z]), F0_new=q(f0_new), at1=round(float((f0_new >= 0.999).mean()), 3), err=err)
    except Exception as e:
        import traceback
        res['_error'] = traceback.format_exc()[-400:]
    return kind, name, res, hold


def spec():
    jobs = [('parts', f) for f in sorted(os.listdir(PARTS)) if f.endswith('.partsbnd.dcx')] + [('chr', s) for s in CC.chr_stems()]
    rep, hold = {}, []
    with Pool(4) as p:
        for i, (kind, name, r, hl) in enumerate(p.imap_unordered(_spec_one, jobs, chunksize=4)):
            hold += hl
            if r:
                rep['%s/%s' % (kind, name)] = r
                if '_error' in r: print(kind, name, r['_error'], flush=True)
            if i % 100 == 0: print(i, '/', len(jobs), flush=True)
    json.dump(rep, open(SPEC2, 'w'), indent=1)
    json.dump(hold, open(HOLD, 'w'), indent=1)
    built = [v for r in rep.values() for k, v in r.items() if isinstance(v, dict) and 'file' in v]
    print('spec maps rebuilt:', len(built), ' errors:', sum('_error' in r for r in rep.values()),
          ' albedo holds:', len({(h[0], h[1]) for h in hold}))


# ------------------------------------------------------------------ stage
def _replacements():
    """(texture name, live md5) -> new dds path, for every albedo gain (minus holds) and every rebuilt spec map."""
    hold = {(h[0], h[1]) for h in json.load(open(HOLD)) if 'Metal' in h[2] and '_Spec' not in h[2]}   # real metal MTDs only
    out, held = {}, 0
    for r in json.load(open(REP)):
        if r['decision'] != 'gain':
            continue
        if (r['tex'], r['md5']) in hold:
            held += 1; continue
        p = os.path.join(OUTD, r['md5'] + '.dds')
        if os.path.exists(p):
            out[(r['tex'], r['md5'])] = p
    nspec = 0
    for r in json.load(open(SPEC2)).values():
        for sn, st in r.items():
            if isinstance(st, dict) and ('file' in st or 'cached' in st):
                fn = st.get('file') or st['cached']
                key10 = fn[:-4].rsplit('_', 1)[1]
                out[(sn, key10)] = os.path.join(SPD, fn); nspec += 1
    return out, held, nspec


def _lookup(rep, name, dds):
    m = md5(dds)
    return rep.get((name, m)) or rep.get((name, m[:10]))


SK_CHR = os.path.join(MOD, 'chr_albedo_fix', 'sk_backup', 'chr')


def _parts_one(args):
    f, rep = args
    import pack
    path = os.path.join(PARTS, f)
    raw = open(path, 'rb').read()
    header, d = S.dcx_read(raw)
    ents = S.bnd3_read(d)
    repl, touched, newd = {}, [], {}
    for i, e in enumerate(ents):
        if e['data'][:4] != b'TPF\0':
            continue
        tr = {}
        for x in S.tpf_read(e['data']):
            p = _lookup(rep, x['name'], x['dds'])
            if p:
                tr[x['name']] = (x['format'], open(p, 'rb').read())
        if tr:
            t = bytearray(S.tpf_rebuild(e['data'], tr))
            for x in S.tpf_read(bytes(t)):
                if x['name'] in tr:
                    t[0x10 + x['_k'] * 0x14 + 10] = pack.dds_mips(tr[x['name']][1])
            repl[i] = bytes(t); touched += sorted(tr); newd.update(tr)
    if not repl:
        return f, None
    out = S.dcx_write(header, S.bnd3_rebuild(d, repl))
    for e0, e1 in zip(ents, S.bnd3_read(S.dcx_read(out)[1])):      # verify
        if e0['data'][:4] != b'TPF\0':
            assert e0['data'] == e1['data'], f; continue
        t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
        t1 = S.tpf_read(e1['data'])
        assert sorted(t0) == sorted(x['name'] for x in t1), f
        for x in t1:
            if x['name'] in newd:
                assert (x['format'], x['dds']) == newd[x['name']], (f, x['name']); decode(x['dds'])
            else:
                assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format'], (f, x['name'])
    os.makedirs(os.path.join(STG, 'parts'), exist_ok=True)
    open(os.path.join(STG, 'parts', f), 'wb').write(out)
    return f, dict(staged='parts/' + f, live='parts/' + f, live_md5=md5(raw), staged_md5=md5(out), textures=touched)


def _copy_entry(src, rel):
    dst = os.path.join(STG, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    data = open(src, 'rb').read(); open(dst, 'wb').write(data)
    return dict(staged=rel, live=rel, live_md5=md5(open(os.path.join(GAME, rel), 'rb').read()), staged_md5=md5(data), textures=[])


def stage():
    rep, held, nspec = _replacements()
    print('replacements: %d (albedo held %d, spec maps %d)' % (len(rep), held, nspec), flush=True)
    man = []
    files = sorted(f for f in os.listdir(PARTS) if f.endswith('.partsbnd.dcx'))
    with Pool(4) as p:
        for f, m in p.imap_unordered(_parts_one, [(f, rep) for f in files], chunksize=8):
            if m: man.append(m)
    np_ = len(man)
    sk = {}
    if os.path.exists(os.path.join(SK_CHR, 'c2410.chrbnd.dcx')):
        import shutil, tempfile as TF
        # pre-sk_bright c2410 albedos (PTDE-level copies of the player set): read them through load_chr on a temp root
        td = TF.mkdtemp(dir=os.path.join(OUTD, 'tmp'))
        for fn in ('c2410.chrbnd.dcx', 'c2410.chrtpfbdt'):
            shutil.copy2(os.path.join(SK_CHR, fn), os.path.join(td, fn))
        old = CC.CHR; CC.CHR = td
        try:
            t, _ = CC.load_chr('c2410')
        finally:
            CC.CHR = old
        sk = {n: v['dds'] for n, v in t.items() if not re.search(r'_(n|s|t|h|e)$', n)}
    for stem in CC.chr_stems():
        texs, _ = CC.load_chr(stem)
        r = {}
        for n, t in texs.items():
            if stem == 'c2410' and n in sk:
                if sk[n] != t['dds']: r[n] = (t['format'], sk[n])
                continue
            p = _lookup(rep, n, t['dds'])
            if p:
                r[n] = (t['format'], open(p, 'rb').read())
        if not r:
            continue
        files_, done = CC.rebuild(stem, r)
        assert sorted(done) == sorted(r), (stem, sorted(set(r) - set(done)))
        CC.verify(stem, files_, r)
        for pth, data in files_.items():
            bn = os.path.basename(pth)
            open(os.path.join(STG, 'chr', bn), 'wb').write(data) if os.path.isdir(os.path.join(STG, 'chr')) else (
                os.makedirs(os.path.join(STG, 'chr')), open(os.path.join(STG, 'chr', bn), 'wb').write(data))
            man.append(dict(staged='chr/' + bn, live='chr/' + bn, live_md5=md5(open(pth, 'rb').read()), staged_md5=md5(data),
                            textures=sorted(r)))
    nc = len(man) - np_
    mrp = os.path.join(MOD, 'metal_roughness_patch')
    for bn in ('Mtd.mtdbnd.dcx', 'MtdPatch.mtdbnd.dcx'):
        man.append(_copy_entry(os.path.join(mrp, 'build', 'ptdetag', bn), 'mtd/' + bn))
    man.append(_copy_entry(os.path.join(mrp, 'build', 'variants', 'fpo_ptdespec3.dcx'), 'shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'))
    json.dump(man, open(os.path.join(STG, 'manifest.json'), 'w'), indent=1)
    print('staged: %d parts archives, %d chr files, 2 MTD bnds, 1 shader bundle' % (np_, nc))


if __name__ == '__main__':
    {'albedo': albedo, 'spec': spec, 'stage': stage}[sys.argv[1]]()
