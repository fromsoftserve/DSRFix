"""Silver Knight / Ornstein albedo brightness fix (2026-11-23). PTDE brightness for every copy of these sets.

Audit (live vs PTDE, mean sRGB luminance):
  parts _9560 (Silver Knight player set)  2048, 1.00x, PTDE picture             -> source for c2410
  chr c2410 (Silver Knight enemy)          1024, 1.6-1.9x, QLOC picture (= vanilla DSR parts)
  parts _9470 (Ornstein player set)        2048, 0.84-0.97x
  chr c5270 (Ornstein boss, user's swap)   2048, 1.28-1.31x, closest to PTDE picture
  WP_A_0212 (SK greatsword): parts copy 2048 PTDE brightness, c2410 copy 1.6x
  WP_A_1102 (Dragonslayer Spear): boss copy 0.69x, parts copy 1.34x

Edits:
  c2410 chr   c2410_<tex>_9560 and c2410_WP_A_0212 <- live parts DDS (verbatim)
  c5270 chr   c5270_<tex>_9470 <- boss albedo x per-channel gain to the PTDE mean; c5270_WP_A_1102 likewise
  parts _9470 (all files incl. _M / LG_F)  <tex>_9470 <- the same scaled boss albedo (PTDE chr and parts share UVs:
              checked, corr > 0.95)
  parts WP_A_1102  WP_A_1102 <- its own copy scaled to the PTDE mean
Spec / normal maps untouched.

    py -3 chr_albedo_fix.py build     writes staged/ (mirrors game paths) + report.md
    py -3 chr_albedo_fix.py install   game must be closed; backs up live files to backup/ once
    py -3 chr_albedo_fix.py restore   puts backup/ back
"""
import sys, os, io, glob, shutil, struct, hashlib, subprocess, tempfile
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(MOD, 'albedo_audit'))
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import firelink_stage as F   # noqa: E402
import albedo_audit as X     # noqa: E402
import souls_io as S         # noqa: E402
from material_ao import bhf3_entries, bxf3_rebuild  # noqa: E402

ROOT = os.path.dirname(MOD)
PT = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
STAGED, BACKUP = os.path.join(HERE, 'staged'), os.path.join(HERE, 'backup')
ORN = ['HD_A_9470', 'BD_A_9470_1', 'BD_A_9470_2', 'AM_A_9470', 'LG_M_9470']
SK = ['HD_A_9560', 'BD_A_9560_1', 'BD_A_9560_2', 'AM_A_9560', 'LG_M_9560']
SK_SRC = {'HD_A_9560': 'HD_A_9560', 'BD_A_9560_1': 'BD_A_9560', 'BD_A_9560_2': 'BD_A_9560',
          'AM_A_9560': 'AM_A_9560', 'LG_M_9560': 'LG_M_9560', 'WP_A_0212': 'WP_A_0212'}
pa = S.PtdeArchive(PT)
REPORT = []


def md5(b):
    return hashlib.md5(b).hexdigest()[:8]


# ------------------------------------------------------------------ containers
def tpf_replace(tpf, rep):
    """rep: name -> dds. Format byte and mip count byte follow the new DDS. Returns (new tpf, names replaced)."""
    raw = tpf
    dcx = tpf[:4] == b'DCX\0'
    if dcx:
        hdr, tpf = S.dcx_read(tpf)
    ents = S.tpf_read(tpf)
    hit = {e['name']: e for e in ents if e['name'] in rep}
    if not hit:
        return raw, []
    new = S.tpf_rebuild(tpf, {n: (FMT[F.dds_layout(rep[n])[0]], rep[n]) for n in hit})
    b = bytearray(new)
    for n, e in hit.items():
        mips = max(1, struct.unpack_from('<I', rep[n], 28)[0])
        b[0x10 + e['_k'] * 0x14 + 10] = mips
    new = bytes(b)
    return (S.dcx_write(hdr, new) if dcx else new), sorted(hit)


FMT = {}  # dds_layout name -> TPF format byte, learnt from the live files


def learn_formats(tpf):
    tpf = S.maybe_dcx(tpf)
    for e in S.tpf_read(tpf):
        try:
            FMT.setdefault(F.dds_layout(e['dds'])[0], e['format'])
        except AssertionError:
            pass


def chr_textures(path):
    """-> name -> dds for a DSR chrbnd (+ chrtpfbdt)."""
    out = {}
    d = S.dcx_read(open(path, 'rb').read())[1]
    for e in S.bnd3_read(d):
        if e['data'][:4] == b'TPF\0':
            learn_formats(e['data'])
            out.update({t['name']: t['dds'] for t in S.tpf_read(e['data'])})
        if e['name'].endswith('chrtpfbhd'):
            bdt = open(path.replace('.chrbnd.dcx', '.chrtpfbdt'), 'rb').read()
            for x in bhf3_entries(e['data']):
                t = bdt[x['off']:x['off'] + x['size']]
                learn_formats(t)
                out.update({t2['name']: t2['dds'] for t2 in S.tpf_read(S.maybe_dcx(t))})
    return out


def chr_rebuild(path, rep):
    """-> {relpath: bytes} for the chrbnd (and chrtpfbdt if touched), names replaced."""
    h, d = S.dcx_read(open(path, 'rb').read())
    ents = S.bnd3_read(d)
    brep, done, out = {}, [], {}
    bdtp = path.replace('.chrbnd.dcx', '.chrtpfbdt')
    for i, e in enumerate(ents):
        if e['data'][:4] == b'TPF\0':
            nt, hit = tpf_replace(e['data'], rep)
            if hit:
                brep[i] = nt; done += hit
        if e['name'].endswith('chrtpfbhd'):
            bdt = open(bdtp, 'rb').read()
            xrep = {}
            for x in bhf3_entries(e['data']):
                nt, hit = tpf_replace(bdt[x['off']:x['off'] + x['size']], rep)
                if hit:
                    xrep[x['i']] = nt; done += hit
            if xrep:
                nh, nd = bxf3_rebuild(e['data'], bdt, xrep)
                brep[i] = nh
                out[bdtp] = nd
    if brep:
        out[path] = S.dcx_write(h, S.bnd3_rebuild(d, brep))
    return out, done


def parts_rebuild(path, rep):
    h, d = S.dcx_read(open(path, 'rb').read())
    brep, done = {}, []
    for i, e in enumerate(S.bnd3_read(d)):
        if e['data'][:4] == b'TPF\0':
            learn_formats(e['data'])
            nt, hit = tpf_replace(e['data'], rep)
            if hit:
                brep[i] = nt; done += hit
    return ({path: S.dcx_write(h, S.bnd3_rebuild(d, brep))} if brep else {}), done


def parts_textures(path):
    d = S.dcx_read(open(path, 'rb').read())[1]
    out = {}
    for e in S.bnd3_read(d):
        if e['data'][:4] == b'TPF\0':
            learn_formats(e['data'])
            out.update({t['name']: t['dds'] for t in S.tpf_read(e['data'])})
    return out


def ptde_tex(kind, name, tex):
    raw = pa.read('/%s/%s.%s' % (kind, name, 'chrbnd' if kind == 'chr' else 'partsbnd'))
    d = S.dcx_any(raw)
    for e in S.bnd3_read(d):
        if e['data'][:4] == b'TPF\0':
            for t in S.tpf_read(e['data']):
                if t['name'] == tex:
                    return t['dds']
        if kind == 'chr' and e['name'].endswith('chrtpfbhd'):
            bdt = pa.read('/chr/%s.chrtpfbdt' % name)
            for x in bhf3_entries(e['data']):
                for t in S.tpf_read(S.dcx_any(bdt[x['off']:x['off'] + x['size']])):
                    if t['name'] == tex:
                        return t['dds']
    raise KeyError((kind, name, tex))


# ------------------------------------------------------------------ brightness match
def corr(a, b):
    la, lb = a[..., :3] @ X.LUM, b[..., :3] @ X.LUM
    return float(np.corrcoef(la.ravel(), lb.ravel())[0, 1])


def lum_mean(dds):
    w, h = X.dds_dims(dds)
    s = max(1, max(w, h) // 256)
    return float((F.small(dds, max(4, w // s), max(4, h // s))[..., :3] @ X.LUM).mean())


def scale_to(dds, ref, label, tmp):
    """Per-channel gain (sRGB values) so the masked mean matches PTDE `ref`; re-encodes keeping format + mips."""
    w, h = F.common(dds, ref)
    D, P = F.small(dds, w, h), F.small(ref, w, h)
    m = X.alpha_mask(D) & X.alpha_mask(P)
    g = np.clip(P[..., :3][m].mean(0) / np.maximum(D[..., :3][m].mean(0), 1e-3), 0.25, 4).astype(np.float32)
    x = D[..., :3][m]
    clip0 = float((x >= 254.5 / 255).mean()); clip1 = float((x * g >= 254.5 / 255).mean())
    fmt = F.dds_layout(dds)[0]
    if fmt == 'BC7':
        td = tempfile.mkdtemp(dir=tmp)

        def fn(img):
            img = img.copy(); img[..., :3] = img[..., :3] * g; return img
        out = F.bc7_apply(dds, fn, td)
    elif fmt == 'DXT1':
        def f1(k, c0, c1, bw, bh, lw, lh):
            a, b = F.split565(c0), F.split565(c1)
            return (F.join565(*(a[i] * g[i] for i in range(3))), F.join565(*(b[i] * g[i] for i in range(3))),
                    np.ones(len(c0), bool))
        out = F.bc1_edit(dds, f1)[0]
    else:
        raise SystemExit('%s: unsupported format %s' % (label, fmt))
    before, after, target = lum_mean(dds), lum_mean(out), lum_mean(ref)
    REPORT.append('| %s | %s %dx%d | %.3f | %.3f | %.3f | %s | %.3f | clip %.3f->%.3f |' % (
        label, fmt, *X.dds_dims(dds), before, after, target, ' '.join('%.2f' % v for v in g), corr(D, P), clip0, clip1))
    assert abs(after / target - 1) < 0.06, (label, before, after, target)
    return out


# ------------------------------------------------------------------ build
def build():
    if os.path.exists(STAGED):
        shutil.rmtree(STAGED)
    tmp = tempfile.mkdtemp()
    chr_dir, parts_dir = os.path.join(ROOT, 'chr'), os.path.join(ROOT, 'parts')
    staged = {}
    REPORT.extend(['# Silver Knight / Ornstein albedo fix (staged %s)' % 'build', '',
                   '| texture | format | before | after | PTDE | gain RGB | corr vs PTDE | clipped |', '|' + '---|' * 8])

    # Ornstein: scaled boss albedos
    boss = chr_textures(os.path.join(chr_dir, 'c5270.chrbnd.dcx'))
    orn = {}
    for t in ORN:
        ref = ptde_tex('chr', 'c5270', 'c5270_' + t)
        pref = ptde_tex('parts', t.rsplit('_', 1)[0] if t.startswith('BD_') else t, t)
        w, h = F.common(ref, pref)
        c = corr(F.small(ref, w, h), F.small(pref, w, h))
        assert c > 0.95, ('PTDE chr / parts differ', t, c)
        orn[t] = scale_to(boss['c5270_' + t], ref, 'c5270_' + t + ' (boss + parts)', tmp)
    spear_boss = scale_to(boss['c5270_WP_A_1102'], ptde_tex('chr', 'c5270', 'c5270_WP_A_1102'),
                          'c5270_WP_A_1102', tmp)
    out, done = chr_rebuild(os.path.join(chr_dir, 'c5270.chrbnd.dcx'),
                            dict({'c5270_' + t: v for t, v in orn.items()}, c5270_WP_A_1102=spear_boss))
    assert len(done) == 6, done
    staged.update(out)

    # Ornstein player set: every parts file holding one of these names
    pdone = []
    # female legs texture (own name, 1.27x PTDE): its live copy scaled to PTDE
    lgf = 'LG_F_9470_LG_M_9470'
    porn = dict(orn)
    porn[lgf] = scale_to(parts_textures(os.path.join(parts_dir, 'LG_F_9470.partsbnd.dcx'))[lgf],
                         ptde_tex('parts', 'LG_F_9470', lgf), lgf + ' (parts)', tmp)
    for p in sorted(glob.glob(os.path.join(parts_dir, '*_9470*.partsbnd.dcx'))):
        out, done = parts_rebuild(p, porn)
        staged.update(out); pdone += [(os.path.basename(p), n) for n in done]
    spear_p = parts_textures(os.path.join(parts_dir, 'WP_A_1102.partsbnd.dcx'))['WP_A_1102']
    spear_p = scale_to(spear_p, ptde_tex('parts', 'WP_A_1102', 'WP_A_1102'), 'WP_A_1102 (parts)', tmp)
    out, done = parts_rebuild(os.path.join(parts_dir, 'WP_A_1102.partsbnd.dcx'), {'WP_A_1102': spear_p})
    assert done == ['WP_A_1102']
    staged.update(out)

    # Silver Knight enemy: live parts DDS verbatim
    skrep = {}
    for t, src in SK_SRC.items():
        dds = parts_textures(os.path.join(parts_dir, src + '.partsbnd.dcx'))[t]
        old = chr_textures(os.path.join(chr_dir, 'c2410.chrbnd.dcx'))['c2410_' + t]
        ref = ptde_tex('chr', 'c2410', 'c2410_' + t)
        w, h = F.common(dds, ref)
        REPORT.append('| c2410_%s (<- parts %s) | %s %dx%d | %.3f | %.3f | %.3f | copy | %.3f | |' % (
            t, src, F.dds_layout(dds)[0], *X.dds_dims(dds), lum_mean(old), lum_mean(dds), lum_mean(ref),
            corr(F.small(dds, w, h), F.small(ref, w, h))))
        skrep['c2410_' + t] = dds
    out, done = chr_rebuild(os.path.join(chr_dir, 'c2410.chrbnd.dcx'), skrep)
    assert len(done) == len(SK_SRC), done
    staged.update(out)

    REPORT.extend(['', 'Parts textures replaced: ' + ', '.join('%s:%s' % x for x in pdone), '', '## Staged files', '',
                   '| file | live md5 | staged md5 |', '|---|---|---|'])
    for p, b in sorted(staged.items()):
        rel = os.path.relpath(p, ROOT)
        dst = os.path.join(STAGED, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, 'wb').write(b)
        REPORT.append('| %s | %s | %s |' % (rel, md5(open(p, 'rb').read()), md5(b)))
    # round trip: staged files read back with the new textures
    for t, v in orn.items():
        assert chr_textures(os.path.join(STAGED, 'chr', 'c5270.chrbnd.dcx'))['c5270_' + t] == v
    for k, v in skrep.items():
        assert chr_textures(os.path.join(STAGED, 'chr', 'c2410.chrbnd.dcx'))[k] == v
    open(os.path.join(HERE, 'report.md'), 'w', encoding='utf-8').write('\n'.join(REPORT) + '\n')
    print('\n'.join(REPORT))


def game_running():
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def files():
    for d, _, fs in os.walk(STAGED):
        for f in fs:
            yield os.path.relpath(os.path.join(d, f), STAGED)


def install():
    assert not game_running(), 'close the game first'
    for rel in files():
        live, bak = os.path.join(ROOT, rel), os.path.join(BACKUP, rel)
        if not os.path.exists(bak):
            os.makedirs(os.path.dirname(bak), exist_ok=True)
            shutil.copy2(live, bak)
        shutil.copyfile(os.path.join(STAGED, rel), live)
        assert md5(open(live, 'rb').read()) == md5(open(os.path.join(STAGED, rel), 'rb').read())
        print('installed', rel, md5(open(live, 'rb').read()))


def restore():
    assert not game_running(), 'close the game first'
    for d, _, fs in os.walk(BACKUP):
        for f in fs:
            rel = os.path.relpath(os.path.join(d, f), BACKUP)
            shutil.copyfile(os.path.join(BACKUP, rel), os.path.join(ROOT, rel))
            print('restored', rel)


if __name__ == '__main__':
    {'build': build, 'install': install, 'restore': restore}[sys.argv[1]]()
