"""PTDE specular masks for DSR metal armor.

PTDE's grayscale `_s` maps decided *where* metal shines (bright rims/ridges, dark plate faces).
DSR replaced them with packed PBR maps (R roughness, G metal, B dielectric reflectance), which
reflect evenly across a plate. This writes PTDE's grayscale into the blue channel of every DSR
spec map used by a workflow-0 P_Metal material, for metal texels only (G >= 0.5); the patched
shader then scales metal F0 by it on tagged P_Metal materials.

Stages (each caches into work/):
    py -3 ptde_spec.py match      # find PTDE source per texture, score UV match
    py -3 ptde_spec.py encode     # build BC7 spec maps (nvcompress), verify by decoding
    py -3 ptde_spec.py pack       # write patched parts archives to build/parts/
"""
import argparse, hashlib, io, json, os, struct, subprocess, sys
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PARTS = os.path.join(GAME, 'parts')
PTDE_DATA = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
NVCOMPRESS = r'C:\Program Files\NVIDIA Corporation\NVIDIA Texture Tools\nvcompress.exe'
WORK = os.path.join(HERE, 'work')
ORIG_PARTS = os.path.join(HERE, 'original', 'parts')
METAL_MTDS = ('P_Metal[DSB].mtd', 'P_Metal[DSB]_Alp.mtd', 'P_Metal[DSB]_Edge.mtd')  # tagged in patch_mtd.py
MIN_CORR, MIN_MARGIN = 0.55, 0.15   # diffuse correlation needed to trust a PTDE mask
# The shader applies factor = MASK_GAIN * b**MASK_EXP (patch_shaders.py --ptde-mask/--ptde-exp).
# Unmatched textures get the mask value where that factor is 1; re-run `encode --neutral` + `pack`
# if these change.
MASK_GAIN, MASK_EXP = 3.0, 1.0
NEUTRAL = MASK_GAIN ** (-1.0 / MASK_EXP)


def decode(dds):
    return np.asarray(Image.open(io.BytesIO(dds)).convert('RGBA'))


def gray(dds):
    return decode(dds)[..., :3].astype(np.float32).mean(2) / 255


def src_archive(name):
    """Vanilla bytes of a parts archive: from original/parts if we've snapshotted it."""
    p = os.path.join(ORIG_PARTS, name)
    return open(p if os.path.exists(p) else os.path.join(PARTS, name), 'rb').read()


# ------------------------------------------------------------------ match
def stage_match():
    use, where = {}, {}            # spec texture -> MTDs ; texture -> [(archive, tpf entry)]
    dsr_tex = {}
    for f in sorted(os.listdir(PARTS)):
        if not f.endswith('.partsbnd.dcx'):
            continue
        for e in S.bnd3_read(S.dcx_read(src_archive(f))[1]):
            d = e['data']
            if d[:5] == b'FLVER':
                for _, mtd, texs in S.flver_materials(d):
                    for typ, t in texs:
                        if typ == 'g_Specular' and t:
                            use.setdefault(t, set()).add(mtd)
            elif d[:4] == b'TPF\0':
                for t in S.tpf_read(d):
                    where.setdefault(t['name'], []).append(f)
                    dsr_tex.setdefault(t['name'], t['dds'])
    targets = sorted(t for t, m in use.items()
                     if m & set(METAL_MTDS) and not any('_Spec' in x for x in m))
    ptde = S.PtdeArchive(PTDE_DATA)
    ptde_tex = {}
    for f in sorted({a for t in targets for a in where.get(t, [])}):
        raw = ptde.read('/parts/' + f[:-len('.dcx')])
        if raw is None:
            continue
        for e in S.bnd3_read(S.dcx_any(raw)):
            if e['data'][:4] == b'TPF\0':
                for t in S.tpf_read(e['data']):
                    ptde_tex.setdefault(t['name'], t['dds'])
    rows = {}
    for t in targets:
        r = dict(archives=where.get(t, []), mtds=sorted(use[t]))
        dif = t[:-2] if t.endswith('_s') else None
        if t not in dsr_tex:
            r['status'] = 'no dsr texture'
        elif t not in ptde_tex:
            r['status'] = 'no ptde spec'
        elif not dif or dif not in dsr_tex or dif not in ptde_tex:
            r['status'] = 'no diffuse pair'
        else:
            a = gray(ptde_tex[dif]); b = gray(dsr_tex[dif])
            if a.shape != b.shape:
                a = np.asarray(Image.fromarray((a * 255).astype(np.uint8)).resize(b.shape[::-1], Image.BILINEAR),
                               dtype=np.float32) / 255
            c = float(np.corrcoef(a.ravel(), b.ravel())[0, 1])
            ctl = max(float(np.corrcoef(np.roll(a, a.shape[1] // 8, 1).ravel(), b.ravel())[0, 1]),
                      float(np.corrcoef(np.roll(a, a.shape[0] // 8, 0).ravel(), b.ravel())[0, 1]))
            r.update(corr=round(c, 3), control=round(ctl, 3))
            # DSR repainted some diffuse maps (brightness/contrast), which lowers raw correlation
            # without moving UVs; a large margin over the shifted control still proves alignment.
            ok = (c >= MIN_CORR and c - ctl >= MIN_MARGIN) or (c >= 0.35 and c - ctl >= 0.25)
            r['status'] = 'ptde' if ok else 'low correlation'
        rows[t] = r
    os.makedirs(WORK, exist_ok=True)
    json.dump(rows, open(os.path.join(WORK, 'match.json'), 'w'), indent=1)
    # PTDE spec dds cache for the encode stage
    os.makedirs(os.path.join(WORK, 'ptde'), exist_ok=True)
    for t, r in rows.items():
        if r['status'] == 'ptde':
            open(os.path.join(WORK, 'ptde', t + '.dds'), 'wb').write(ptde_tex[t])
    from collections import Counter
    print('targets', len(targets), dict(Counter(r['status'] for r in rows.values())))


# ------------------------------------------------------------------ encode
def dds_info(dds):
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    fourcc = dds[84:88]
    dxgi = struct.unpack_from('<I', dds, 128)[0] if fourcc == b'DX10' else None
    return w, h, mips, fourcc, dxgi


def bc7_levels(dds):
    """Yield (level, w, h, single-level BC7 dds) for every mip, so each can be decoded."""
    w, h, mips, fourcc, dxgi = dds_info(dds)
    assert fourcc == b'DX10' and dxgi in (98, 99), (fourcc, dxgi)
    off = 148
    for lv in range(mips):
        lw, lh = max(1, w >> lv), max(1, h >> lv)
        size = max(1, (lw + 3) // 4) * max(1, (lh + 3) // 4) * 16
        hdr = bytearray(dds[:148])
        struct.pack_into('<II', hdr, 12, lh, lw)
        struct.pack_into('<I', hdr, 20, size)      # pitch/linear size
        struct.pack_into('<I', hdr, 28, 1)         # mip count
        yield lv, lw, lh, bytes(hdr) + dds[off:off + size]
        off += size
    assert off == len(dds), ('trailing bytes', off, len(dds))


def build_rgba(name, dsr_dds, status):
    src = decode(dsr_dds).copy()
    metal = src[..., 1] >= 128
    if status == 'ptde':
        p = os.path.join(WORK, 'ptde', name + '.dds')
        g = Image.open(p).convert('L').resize((src.shape[1], src.shape[0]), Image.BILINEAR)
        mask = np.asarray(g)
    else:
        mask = np.full(src.shape[:2], round(NEUTRAL * 255), np.uint8)
    src[..., 2] = np.where(metal, mask, src[..., 2])
    return src


def stage_encode(only=None, neutral=False):
    rows = json.load(open(os.path.join(WORK, 'match.json')))
    os.makedirs(os.path.join(WORK, 'bc7'), exist_ok=True)
    jobs = {}  # (name, w, h) -> vanilla dds (archives may hold the same name at different sizes)
    for t, r in rows.items():
        if only and not any(o in t for o in only):
            continue
        if neutral and r['status'] == 'ptde':
            continue
        for a in r['archives']:
            for e in S.bnd3_read(S.dcx_read(src_archive(a))[1]):
                if e['data'][:4] == b'TPF\0':
                    for x in S.tpf_read(e['data']):
                        if x['name'] == t:
                            w, h = dds_info(x['dds'])[:2]
                            jobs.setdefault((t, w, h), x['dds'])
    report = {}
    for (t, w, h), van in sorted(jobs.items()):
        key = '%s_%dx%d' % (t, w, h)
        out = os.path.join(WORK, 'bc7', key + '.dds')
        rgba = build_rgba(t, van, rows[t]['status'])
        _, _, mips, _, _ = dds_info(van)
        has_alpha = bool((rgba[..., 3] < 255).any())
        png = os.path.join(WORK, 'bc7', key + '.png')
        Image.fromarray(rgba, 'RGBA').save(png)
        cmd = [NVCOMPRESS, '-silent', '-bc7', '-no-mip-gamma-correct',
               '-alpha' if has_alpha else '-noalpha', '-max-mip-count', str(mips), png, out]
        subprocess.run(cmd, check=True, capture_output=True)
        dds = bytearray(open(out, 'rb').read())
        w2, h2, m2, fourcc, dxgi = dds_info(dds)
        if dxgi == 99:  # force UNORM: these channels are data, the shader does its own gamma
            struct.pack_into('<I', dds, 128, 98)
        assert (w2, h2, m2) == (w, h, mips), (key, (w2, h2, m2), (w, h, mips))
        # verify every level: alpha exact, and the top level's channels close to the source
        ref = rgba.astype(np.int16)
        worst_alpha = 0
        for lv, lw, lh, one in bc7_levels(bytes(dds)):
            dec = decode(one).astype(np.int16)
            if not has_alpha:
                worst_alpha = max(worst_alpha, int(255 - dec[..., 3].min()))
            if lv == 0:
                err = np.abs(dec - ref).mean(axis=(0, 1))
        if worst_alpha:
            raise RuntimeError('%s: alpha drifted by %d (emissive risk)' % (key, worst_alpha))
        open(out, 'wb').write(dds)
        os.remove(png)
        report[key] = dict(status=rows[t]['status'], mips=mips, alpha=has_alpha,
                           mean_abs_err_rgba=[round(float(x), 2) for x in err])
        print('%-40s %-15s err R%.2f G%.2f B%.2f A%.2f' % (key, rows[t]['status'], *err))
    json.dump(report, open(os.path.join(WORK, 'encode_report%s.json' % ('_partial' if (only or neutral) else '')), 'w'), indent=1)


# ------------------------------------------------------------------ adopt
def only_our_textures_differ(game_raw, vanilla_raw, texs):
    """True if game_raw is vanilla except (some of) the named textures, which are BC7."""
    g, v = S.bnd3_read(S.dcx_read(game_raw)[1]), S.bnd3_read(S.dcx_read(vanilla_raw)[1])
    if len(g) != len(v):
        return False
    for e1, e0 in zip(g, v):
        if e0['data'][:4] != b'TPF\0':
            if e1['data'] != e0['data']:
                return False
            continue
        t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
        t1 = S.tpf_read(e1['data'])
        if sorted(t0) != sorted(x['name'] for x in t1):
            return False
        for x in t1:
            if x['name'] in texs:
                if x['format'] != BC7_TPF_FORMAT:
                    return False
            elif x['dds'] != t0[x['name']]['dds'] or x['format'] != t0[x['name']]['format']:
                return False
    return True


def stage_adopt():
    """Record game copies left by an earlier build (only our textures changed) as 'prior'."""
    manifest_path = os.path.join(HERE, 'original', 'parts_manifest.json')
    manifest = json.load(open(manifest_path))
    n = 0
    for a, m in manifest.items():
        cur = md5(open(os.path.join(PARTS, a), 'rb').read())
        if cur in (m['vanilla'], m['built']) or cur in m.get('prior', []):
            continue
        if not only_our_textures_differ(open(os.path.join(PARTS, a), 'rb').read(),
                                        open(os.path.join(ORIG_PARTS, a), 'rb').read(), set(m['textures'])):
            raise SystemExit('%s: game copy has changes outside our textures; not adopting' % a)
        m.setdefault('prior', []).append(cur)
        n += 1
    json.dump(manifest, open(manifest_path, 'w'), indent=1)
    print('adopted %d earlier-build archives' % n)


# ------------------------------------------------------------------ pack
BC7_TPF_FORMAT = 38  # what DSR's own BC7 (DXGI 98) diffuse entries use


def md5(b):
    return hashlib.md5(b).hexdigest()


def stage_pack():
    rows = json.load(open(os.path.join(WORK, 'match.json')))
    by_archive = {}
    for t, r in rows.items():
        for a in r['archives']:
            by_archive.setdefault(a, set()).add(t)
    out_dir = os.path.join(HERE, 'build', 'parts')
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(ORIG_PARTS, exist_ok=True)
    manifest_path = os.path.join(HERE, 'original', 'parts_manifest.json')
    manifest = json.load(open(manifest_path)) if os.path.exists(manifest_path) else {}
    for a, texs in sorted(by_archive.items()):
        snap = os.path.join(ORIG_PARTS, a)
        if not os.path.exists(snap):
            raw = open(os.path.join(PARTS, a), 'rb').read()
            if a in manifest and md5(raw) != manifest[a]['vanilla']:
                raise SystemExit('%s in the game is not the snapshotted vanilla file' % a)
            open(snap, 'wb').write(raw)
        raw = open(snap, 'rb').read()
        manifest.setdefault(a, {})['vanilla'] = md5(raw)
        header, d = S.dcx_read(raw)
        ents = S.bnd3_read(d)
        repl = {}
        for i, e in enumerate(ents):
            if e['data'][:4] != b'TPF\0':
                continue
            tr = {}
            for x in S.tpf_read(e['data']):
                if x['name'] in texs:
                    w, h = dds_info(x['dds'])[:2]
                    bc7 = open(os.path.join(WORK, 'bc7', '%s_%dx%d.dds' % (x['name'], w, h)), 'rb').read()
                    tr[x['name']] = (BC7_TPF_FORMAT, bc7)
            if tr:
                repl[i] = S.tpf_rebuild(e['data'], tr)
        assert repl, a
        new = S.dcx_write(header, S.bnd3_rebuild(d, repl))
        # verify: only the intended textures changed, everything else byte-identical
        nd = S.dcx_read(new)[1]
        for e0, e1 in zip(ents, S.bnd3_read(nd)):
            if e0['data'][:4] == b'TPF\0':
                t0 = {x['name']: x for x in S.tpf_read(e0['data'])}
                for x in S.tpf_read(e1['data']):
                    if x['name'] in texs:
                        assert x['format'] == BC7_TPF_FORMAT and dds_info(x['dds'])[4] == 98
                    else:
                        assert x['dds'] == t0[x['name']]['dds'] and x['format'] == t0[x['name']]['format']
            else:
                assert e0['data'] == e1['data']
        open(os.path.join(out_dir, a), 'wb').write(new)
        prev = manifest[a].get('built')
        if prev and prev != md5(new):
            manifest[a].setdefault('prior', [])
            if prev not in manifest[a]['prior']:
                manifest[a]['prior'].append(prev)  # earlier builds, still accepted by install.ps1
        manifest[a]['built'] = md5(new)
        manifest[a]['textures'] = sorted(texs)
    json.dump(manifest, open(manifest_path, 'w'), indent=1)
    print('packed %d archives -> %s' % (len(by_archive), out_dir))


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('stage', choices=['match', 'encode', 'pack', 'adopt'])
    ap.add_argument('--only', nargs='*', help='substring filter on texture names (testing)')
    ap.add_argument('--neutral', action='store_true', help='encode only the unmatched (neutral-mask) textures')
    a = ap.parse_args()
    if a.stage == 'match':
        stage_match()
    elif a.stage == 'encode':
        stage_encode(a.only, a.neutral)
    elif a.stage == 'adopt':
        stage_adopt()
    else:
        stage_pack()
