"""Map-wide lightmap removal: move every map FLVER material whose MTD runs a `...Lit` spx onto its
non-lightmapped counterpart MTD (M[DB][L] -> M[DB], M[DB][ML] -> M[DB][M], M[DBH][L] -> M[DBH], ...).

Stages (py -3 lightmap_swap.py <stage>):
  audit    read-only. Every live map FLVER (map/mXX_YY_ZZ_WW/*.flver.dcx), every material:
           target choice + checks (target exists, spx = source spx minus `Lit`, texture slots = source
           slots minus g_Lightmap, every non-empty FLVER texture type has a slot), MTD param diffs,
           vertex UV layouts, textures missing from the block's archives (side finding), and
           Lit-program vs twin coverage of our shader passes. -> audit.json + audit.md (this folder)
  build    patched copies of the LIVE files -> staging/map/<area>/<file>; manifest.json (live md5,
           staged md5, per-material swaps). Refuses if a live file changed since the audit.
  verify   re-parse every staged file: decompressed bytes differ from live only inside the swapped
           MTD strings, material/texture tables unchanged, no Lit-spx material left except flagged.
  backup   byte copies of the live originals -> backup/map/... + backup/manifest.json (restore list)
  install  (lead only, game closed) checks/creates the backups, then copies staging in.
  restore  copies backup/ back (skips files that are neither live-original nor staged).
  status   live md5 vs manifest (original / staged / OTHER).
  --only m0002b1a10   build/verify/install/restore/status restricted to files whose name contains it.

Patch method = map_spec_swap.py / obj_spec_swap.py: the MTD path string is overwritten in place with
the counterpart (directory kept), the remainder zero-filled; the new name is always shorter, so no
offset moves; DCX re-deflated with the original header (DFLT, zlib 9).
"""
import sys, os, re, json, glob, struct, hashlib, shutil, collections

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import souls_io as S
import obj_spec_swap as O
import map_spec_swap as MS
import flver2

ROOT = O.ROOT
STAGE = os.path.join(HERE, 'staging')
BACKUP = os.path.join(HERE, 'backup')
AUDIT_JSON = os.path.join(HERE, 'audit.json')
AUDIT_MD = os.path.join(HERE, 'audit.md')
MANIFEST = os.path.join(STAGE, 'manifest.json')
SHADER = os.path.join(ROOT, 'shader', 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx')
REPORT = os.path.join(MOD, 'metal_roughness_patch', 'build', 'variants',
                      'k07_gate_ptde3_nolightmap_sun1_sssr_rc6_pcss_sdw_pcube_pcf015_playerao.json')
POM_STATE = os.path.join(MOD, 'metal_roughness_patch', 'build', 'variants', 'pom_perf.json')
md5, md5f = O.md5, O.md5f
UVT = {0x15: 'UV(1)', 0x16: 'UVPair(2)', 0x01: 'float2', 0x03: 'float4'}


def rel(p):
    return os.path.relpath(p, ROOT).replace(S.SEP, '/')


def only_filter(items):
    if '--only' in sys.argv:
        k = sys.argv[sys.argv.index('--only') + 1].lower()
        return {a: b for a, b in items.items() if k in a.lower()}
    return items


# ------------------------------------------------------------------ target rule
def candidates(base):
    """MTD basename -> ordered target basenames (first existing wins)."""
    stem, ext = base[:-4], base[-4:]
    out = []
    for a, b in (('[M][L]', '[M]'), ('[ML]', '[M]'), ('[D[L]]', '[D]'), ('[L]', '')):
        if a in stem:
            out.append(stem.replace(a, b, 1) + ext)
    # M[DH][ML] (height mul-lit): M[DH][M] may not exist; M[DBH][M] has the same idea plus DetailBump
    if stem.startswith('M[DH][ML]'):
        out.append(stem.replace('M[DH][ML]', 'M[DBH][M]') + ext)
    return out


def unlit_spx(spx):
    return spx.replace('MulHeightLit', 'MulHeight').replace('_Lit', '').replace('Lit.spx', '.spx')


# ------------------------------------------------------------------ texture index per block
def tpf_names(head):
    """texture names of a (DCX-compressed) TPF from its first bytes only (names precede the DDS data)."""
    import zlib
    try:
        if head[:4] == b'DCX\0':
            zs = head.index(b'DCA\0') + 8
            b = zlib.decompressobj().decompress(head[zs:], 1 << 20)
        else:
            b = head
        if b[:4] != b'TPF\0':
            return []
        n, enc = struct.unpack_from('<i', b, 8)[0], b[0xE]
        out = []
        for k in range(n):
            no = struct.unpack_from('<I', b, 0x10 + k * 0x14 + 0x10)[0]
            if enc == 1:
                e = no
                while b[e:e + 2] != b'\0\0':
                    e += 2
                out.append(b[no:e].decode('utf-16le'))
            else:
                out.append(b[no:b.index(b'\0', no)].decode('shift_jis'))
        return out
    except Exception:
        return []


class BlockTex:
    def __init__(self):
        self.T = MS.TexIndex()
        # TexIndex skips the block-level loose TPFs (map/mXX/mXX_9999.tpf.dcx, m12dlc_9999)
        for tp in sorted(glob.glob(os.path.join(MS.MAP, 'm[0-9][0-9]', '*.tpf.dcx'))):
            for t in S.tpf_read(S.maybe_dcx(open(tp, 'rb').read())):
                self.T.idx[t['name'].lower()].append((rel(tp), ('lab', '')))
        # ... and indexes BHF3 entries by entry name only; a TPF entry can hold more textures than its name.
        for hp in sorted(glob.glob(os.path.join(MS.MAP, 'm[0-9][0-9]', '*.tpfbhd'))):
            h = open(hp, 'rb').read()
            if h[:4] != b'BHF3':
                continue
            with open(hp[:-3] + 'bdt', 'rb') as bdt:
                for e in O.bhf3_entries(h):
                    bdt.seek(e['off'])
                    for nm in tpf_names(bdt.read(min(e['size'], 65536))):
                        self.T.idx[nm.lower()].append((rel(hp), ('inner', '')))

    def present(self, name, block):
        n = O.basename(name).rsplit('.', 1)[0].lower()
        if not n:
            return True
        where = [w for w, _ in self.T.idx.get(n, [])]
        return any(w.startswith('map/%s/' % block) or w.startswith('map/%s_' % block) for w in where), where


# ------------------------------------------------------------------ program coverage
def program_coverage():
    """Lit HemEnv programs vs their non-Lit twin (`Lit` -> `___`): which of our passes cover each."""
    names = {e['name'].split(S.SEP)[-1] for e in S.bnd3_read(S.maybe_dcx(open(SHADER, 'rb').read()))}
    rep = json.load(open(REPORT))
    passes = {'roughness/spc-gate': set(rep['patched']),
              'pcss': set(rep['pcss']['patched']), 'rc_composite': set(rep['rc_composite']['patched']),
              'sssr_gbuffer': set(rep['sssr_gbuffer']['patched']), 'sssr_composite': set(rep['sssr_composite']['patched']),
              'player_ao': set(rep['player_ao']['patched']), 'point_shadow': set(rep['point_shadow']['patched']),
              'sun_lobe': {k for k, v in rep['lighting'].items() if v.get('added', -1) not in (-1, 0, None)}}
    if os.path.exists(POM_STATE):
        try:
            ps = json.load(open(POM_STATE))
            passes['pom'] = set((ps.get('patched') or ps.get('programs') or {}))
        except Exception:
            pass
    out = collections.defaultdict(lambda: dict(lit_only=[], twin_only=[], both=0))
    pairs = 0
    for n in sorted(names):
        if 'Lit' not in n or 'HemEnv' not in n:
            continue
        t = n.replace('Lit', '___', 1)
        if t not in names:
            continue
        pairs += 1
        for p, s in passes.items():
            a, b = n in s, t in s
            if a and b:
                out[p]['both'] += 1
            elif a:
                out[p]['lit_only'].append(n)
            elif b:
                out[p]['twin_only'].append(n)
    return dict(pairs=pairs, passes=dict(out))


# ------------------------------------------------------------------ audit
def audit():
    sys.stdout.reconfigure(encoding='utf-8')
    mtds = O.load_mtds()

    def info(base):
        lst = mtds.get(base.lower())
        return lst[0][1] if lst else None

    bt = BlockTex()
    refs = MS.msb_refs()
    files, swaps, flagged, missing = [], [], [], []
    pair_stats = collections.OrderedDict()
    uv_stats = collections.Counter()
    for p in MS.map_flvers():
        rp = rel(p)
        area = rp.split('/')[1]
        block = area[:3]
        raw = open(p, 'rb').read()
        _, data = O.dcx_read(raw)
        f = O.flver_parse(data)
        try:
            F = flver2.Flver(data)
            mat_uv = collections.defaultdict(set)
            for me in F.meshes:
                for vbi in me['vbuffers']:
                    for m in F.layouts[F.vbuffers[vbi]['layout']]:
                        if m['sem'] == flver2.SEM_UV:
                            mat_uv[me['material']].add(UVT.get(m['type'], hex(m['type'])))
        except Exception:
            mat_uv = {}
        nsw = 0
        msb = sorted(refs.get(rp.lower(), ()))
        placed = any('no part' not in t for t in msb)
        for m in f['materials']:
            base = O.basename(m['mtd'])
            src = info(base)
            for typ, tp in m['textures']:
                if tp and src and typ in {t[0] for t in src['textures']}:
                    ok, where = bt.present(tp, block)
                    if not ok:
                        missing.append(dict(file=rp, placed=placed, mat=m['i'], mat_name=m['name'], mtd=base, slot=typ,
                                            texture=O.basename(tp), found_in=sorted(set(where))))
            if not src or not src['spx'] or 'Lit' not in src['spx']:
                continue
            uv = sorted(mat_uv.get(m['i'], []))
            rec = dict(file=rp, area=area, mat=m['i'], mat_name=m['name'], old=base, old_path=m['mtd'],
                       mtd_off=m['mtd_off'], spx=src['spx'], uv=uv)
            tgt, why = None, []
            for c in candidates(base):
                ti = info(c)
                if not ti:
                    why.append('%s missing' % c); continue
                if ti['spx'] != unlit_spx(src['spx']):
                    why.append('%s spx %s' % (c, ti['spx'])); continue
                sslots = {t[0] for t in src['textures']} - {'g_Lightmap'}
                tslots = {t[0] for t in ti['textures']}
                # target may add an (unused, BumpPower 0) g_DetailBumpmap slot: M[DBH][L] -> M[DBH]; 300 live
                # M[DBH] materials already carry exactly the M[DBH][L] texture list (Dif/Spc/Bmp/Lightmap/Height)
                extra = tslots - sslots
                if not sslots <= tslots or extra - {'g_DetailBumpmap'} or \
                        (extra and (ti['params'].get('g_DetailBump_BumpPower', (None, [0.0]))[1] or [0.0])[0] != 0.0):
                    why.append('%s slots %s vs %s' % (c, sorted(tslots), sorted(sslots))); continue
                # only textures the SOURCE MTD binds matter (a g_Height entry under a non-height MTD is never bound)
                used = {t for t, pth in m['textures'] if pth and t != 'g_Lightmap' and t in sslots}
                if used - tslots:
                    why.append('%s lacks used slot %s' % (c, sorted(used - tslots))); continue
                tgt = c; break
            key = (base, tgt)
            ps = pair_stats.setdefault(key, dict(old=base, new=tgt, spx=src['spx'], areas=collections.Counter(),
                                                 materials=0, files=set(), why=why, uv=collections.Counter()))
            ps['materials'] += 1; ps['areas'][area[:3]] += 1; ps['files'].add(rp)
            for u in uv:
                ps['uv'][u] += 1
                uv_stats[('Lit', u)] += 1
            if tgt is None:
                rec['why'] = why or ['no counterpart name']
                flagged.append(rec); continue
            cut = max(m['mtd'].rfind(S.SEP), m['mtd'].rfind('/')) + 1
            rec['new'] = tgt
            rec['new_path'] = m['mtd'][:cut] + tgt
            ti = info(tgt)
            rec['param_diff'] = {k: (src['params'].get(k, (None, None))[1], ti['params'].get(k, (None, None))[1])
                                 for k in set(src['params']) | set(ti['params'])
                                 if src['params'].get(k) != ti['params'].get(k)}
            swaps.append(rec); nsw += 1
        # non-Lit materials whose meshes carry a UV pair (precedent that an extra UV is harmless)
        for m in f['materials']:
            s = info(O.basename(m['mtd']))
            if s and s['spx'] and 'Lit' not in s['spx']:
                for u in mat_uv.get(m['i'], []):
                    uv_stats[('nonLit', u)] += 1
        files.append(dict(file=rp, md5=md5(raw), swaps=nsw, msb=msb, placed=placed))
    pairs = []
    for (o, n), v in pair_stats.items():
        ti = info(n) if n else None
        so = info(o)
        pd = {k: (so['params'].get(k, (None, None))[1], ti['params'].get(k, (None, None))[1])
              for k in set(so['params']) | set(ti['params'])
              if so['params'].get(k) != ti['params'].get(k)} if ti else {}
        pairs.append(dict(old=o, new=n, spx=v['spx'], new_spx=ti['spx'] if ti else None, materials=v['materials'],
                          files=len(v['files']), areas=dict(sorted(v['areas'].items())), uv=dict(v['uv']),
                          param_diff=pd, why=v['why'] if not n else []))
    cov = program_coverage()
    res = dict(shader_md5=md5f(SHADER), files=files, swaps=swaps, flagged=flagged, pairs=pairs,
               uv_stats={'%s %s' % k: v for k, v in sorted(uv_stats.items())}, missing_textures=missing,
               coverage=cov)
    json.dump(res, open(AUDIT_JSON, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    write_md(res)
    by_area = collections.Counter(r['area'][:3] for r in swaps)
    print('FLVERs', len(files), '| files with swaps', sum(1 for f in files if f['swaps']),
          '| swaps', len(swaps), '| flagged', len(flagged), '| missing textures', len(missing))
    print('per block', dict(sorted(by_area.items())))


def write_md(res):
    L = ['# Lightmap removal audit (generated by lightmap_swap.py audit)', '',
         'Shader bundle at audit time: `%s`.' % res['shader_md5'], '',
         '- map FLVERs scanned: %d; with swaps: %d; materials swapped: %d; flagged (left): %d' % (
             len(res['files']), sum(1 for f in res['files'] if f['swaps']), len(res['swaps']), len(res['flagged'])), '',
         '## MTD pairs', '', '| old | new | spx -> | materials | files | per block | UV layouts | param changes |',
         '|---|---|---|---|---|---|---|---|']
    for p in sorted(res['pairs'], key=lambda x: -x['materials']):
        L.append('| `%s` | %s | %s -> %s | %d | %d | %s | %s | %s |' % (
            p['old'], '`%s`' % p['new'] if p['new'] else '**FLAGGED** ' + '; '.join(p['why']), p['spx'], p['new_spx'],
            p['materials'], p['files'], ' '.join('%s:%d' % kv for kv in p['areas'].items()),
            ' '.join('%s:%d' % kv for kv in p['uv'].items()),
            '; '.join('%s %s->%s' % (k, a, b) for k, (a, b) in sorted(p['param_diff'].items()))))
    L += ['', '## UV layouts (material x mesh layout)', '']
    L += ['- %s: %d' % kv for kv in res['uv_stats'].items()]
    L += ['', '## Shader-pass coverage, Lit HemEnv programs vs non-Lit twin (%d pairs)' % res['coverage']['pairs'], '',
          '| pass | both | Lit only | twin only |', '|---|---|---|---|']
    for p, v in sorted(res['coverage']['passes'].items()):
        L.append('| %s | %d | %d | %d |' % (p, v['both'], len(v['lit_only']), len(v['twin_only'])))
    L += ['', '## Flagged materials', '']
    for r in res['flagged']:
        L.append('- %s mat %d `%s` %s: %s' % (r['file'], r['mat'], r['mat_name'], r['old'], '; '.join(r['why'])))
    mt = [r for r in res['missing_textures'] if r['placed']]
    agg = collections.OrderedDict()
    for r in sorted(mt, key=lambda r: (r['file'].split('/')[1][:3], r['texture'].lower())):
        k = (r['file'].split('/')[1][:3], r['texture'].lower())
        a = agg.setdefault(k, dict(slots=set(), files=set(), found=set(r['found_in']), tex=r['texture']))
        a['slots'].add(r['slot']); a['files'].add(r['file'].split('/')[-1])
    L += ['', '## Side finding: textures missing from their block archives', '',
          'Only FLVERs that an MSB places as a MapPiece part, and only slots the material\'s MTD binds. %d slots, '
          '%d distinct (block, texture). Full list in audit.json `missing_textures`. Not fixed.' % (len(mt), len(agg)), '',
          '| block | texture | slots | FLVERs | found in |', '|---|---|---|---|---|']
    for (blk, _), a in agg.items():
        fl = sorted(a['files'])
        L.append('| %s | %s | %s | %d: %s | %s |' % (blk, a['tex'], ' '.join(sorted(a['slots'])), len(fl),
                                                   ', '.join(fl[:4]) + (' ...' if len(fl) > 4 else ''),
                                                   ', '.join(sorted(a['found'])) or 'nowhere'))
    open(AUDIT_MD, 'w', encoding='utf-8').write('\n'.join(L) + '\n')


# ------------------------------------------------------------------ build / verify
def set_mtd(fl, mat, new_path, unicode, strings):
    """O.flver_set_mtd, but an equal-length name is allowed (M[DH][ML] -> M[DBH][M]): the original
    terminator after the span stays in place."""
    enc = new_path.encode('utf-16le' if unicode else 'shift_jis')
    o, ol = mat['mtd_off'], mat['mtd_len']
    assert len(enc) <= ol, (new_path, ol)
    for so, sl in strings:
        if so != o and o < so <= o + ol:
            raise AssertionError('string at 0x%x points inside MTD string 0x%x' % (so, o))
    assert fl[o + ol:o + ol + (2 if unicode else 1)] == b'\0' * (2 if unicode else 1)
    fl[o:o + ol] = enc + b'\0' * (ol - len(enc))


def patch_flver_dcx(raw, recs):
    hdr, data = O.dcx_read(raw)
    fl = bytearray(data)
    f = O.flver_parse(data)
    done = {}
    for r in recs:
        m = f['materials'][r['mat']]
        assert m['name'] == r['mat_name'] and m['mtd'] == r['old_path'] and m['mtd_off'] == r['mtd_off']
        if m['mtd_off'] in done:
            assert done[m['mtd_off']] == r['new_path'], 'shared string, different targets'
            continue
        set_mtd(fl, m, r['new_path'], f['unicode'], f['strings'])
        done[m['mtd_off']] = r['new_path']
    assert len(fl) == len(data)
    return S.dcx_write(hdr, bytes(fl))


def build():
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    src_md5 = {f['file']: f['md5'] for f in res['files']}
    by_file = collections.defaultdict(list)
    for r in res['swaps']:
        by_file[r['file']].append(r)
    by_file = only_filter(by_file)
    man = json.load(open(MANIFEST)) if os.path.exists(MANIFEST) and '--only' in sys.argv else {}
    for rp, recs in sorted(by_file.items()):
        raw = open(os.path.join(ROOT, rp), 'rb').read()
        assert md5(raw) == src_md5[rp], 'live file changed since audit (re-run audit): ' + rp
        new = patch_flver_dcx(raw, recs)
        out = os.path.join(STAGE, rp)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, 'wb').write(new)
        man[rp] = dict(live_md5=md5(raw), staged_md5=md5(new), live_size=len(raw), staged_size=len(new),
                       swaps=[dict(mat=r['mat'], name=r['mat_name'], old=r['old'], new=r['new']) for r in recs])
    json.dump(man, open(MANIFEST, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    print('built', len(by_file), 'files,', sum(len(v) for v in by_file.values()), 'materials ->', STAGE)


def verify():
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    man = only_filter(json.load(open(MANIFEST, encoding='utf-8')))
    flagged = {(r['file'], r['mat']) for r in res['flagged']}
    mtds = O.load_mtds()
    fails = 0
    for rp, v in sorted(man.items()):
        live = open(os.path.join(ROOT, rp), 'rb').read()
        st = open(os.path.join(STAGE, rp), 'rb').read()
        if md5(live) != v['live_md5'] or md5(st) != v['staged_md5']:
            print('MD5 MISMATCH', rp); fails += 1; continue
        hl, a = O.dcx_read(live)
        hs, b = O.dcx_read(st)
        if hl != hs and hl[:0x18] != hs[:0x18]:
            print('DCX header differs', rp); fails += 1
        fa, fb = O.flver_parse(a), O.flver_parse(b)
        spans = sorted({(m['mtd_off'], m['mtd_off'] + m['mtd_len']) for m in fa['materials']})
        ok, pos = len(a) == len(b), 0
        for s, e in spans + [(len(a), len(a))]:
            ok = ok and a[pos:s] == b[pos:s]
            pos = max(pos, e)
        if not ok:
            print('BYTES OUTSIDE MTD STRINGS', rp); fails += 1; continue
        for ma, mb in zip(fa['materials'], fb['materials']):
            if ma['textures'] != mb['textures'] or ma['name'] != mb['name']:
                print('TEXTURES CHANGED', rp, ma['i']); fails += 1
            info = mtds.get(O.basename(mb['mtd']).lower())
            if not info:
                print('UNKNOWN MTD', rp, mb['mtd']); fails += 1; continue
            if 'Lit' in (info[0][1]['spx'] or '') and (rp, mb['i']) not in flagged:
                print('LIT LEFT', rp, mb['i'], mb['mtd']); fails += 1
        if S.dcx_write(hl, a) != live:
            print('note: live DCX does not round-trip byte-identically (compression differs)', rp)
    print('VERIFY', len(man), 'files:', 'OK' if not fails else 'FAILED (%d)' % fails)
    return fails == 0


# ------------------------------------------------------------------ install / restore / status
def backup():
    """byte copies of the live build sources -> backup/map/... + backup/manifest.json (the restore list).
    Safe while the game runs (read only on the game folder)."""
    man = only_filter(json.load(open(MANIFEST, encoding='utf-8')))
    bm_p = os.path.join(BACKUP, 'manifest.json')
    bm = json.load(open(bm_p, encoding='utf-8')) if os.path.exists(bm_p) else {}
    for rp, v in sorted(man.items()):
        dst = os.path.join(BACKUP, rp)
        if os.path.exists(dst):
            assert md5f(dst) == v['live_md5'], 'existing backup differs from build source: ' + rp
        else:
            assert md5f(os.path.join(ROOT, rp)) == v['live_md5'], 'live file is not the build source: ' + rp
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(os.path.join(ROOT, rp), dst)
            assert md5f(dst) == v['live_md5']
        bm[rp] = dict(orig_md5=v['live_md5'], staged_md5=v['staged_md5'])
    json.dump(bm, open(bm_p, 'w', encoding='utf-8'), indent=1)
    print('backed up', len(man), 'files ->', BACKUP)


def install():
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    man = only_filter(json.load(open(MANIFEST, encoding='utf-8')))
    todo = []
    for rp, v in sorted(man.items()):
        h = md5f(os.path.join(ROOT, rp))
        if h == v['staged_md5']:
            continue
        if h != v['live_md5']:
            sys.exit('live file changed since build (re-run audit/build/verify): ' + rp)
        todo.append(rp)
    for rp in todo:
        dst = os.path.join(BACKUP, rp)
        if not os.path.exists(dst):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(os.path.join(ROOT, rp), dst)
        assert md5f(dst) == man[rp]['live_md5'], 'backup differs: ' + rp
    for rp in todo:
        shutil.copyfile(os.path.join(STAGE, rp), os.path.join(ROOT, rp))
        assert md5f(os.path.join(ROOT, rp)) == man[rp]['staged_md5']
    print('installed', len(todo), 'files; backups in', BACKUP)


def restore(force=False):
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    man = only_filter(json.load(open(MANIFEST, encoding='utf-8')))
    n = 0
    for rp, v in sorted(man.items()):
        live, bk = os.path.join(ROOT, rp), os.path.join(BACKUP, rp)
        h = md5f(live)
        if h == v['live_md5'] or not os.path.exists(bk):
            continue
        if h != v['staged_md5'] and not force:
            print('SKIP (live is neither original nor staged; --force):', rp); continue
        shutil.copyfile(bk, live)
        assert md5f(live) == v['live_md5']
        n += 1
    print('restored', n, 'files')


def status():
    man = only_filter(json.load(open(MANIFEST, encoding='utf-8')))
    c = collections.Counter()
    for rp, v in sorted(man.items()):
        h = md5f(os.path.join(ROOT, rp))
        s = 'original' if h == v['live_md5'] else 'staged' if h == v['staged_md5'] else 'OTHER'
        c[s] += 1
        if s == 'OTHER':
            print('  OTHER', rp)
    print(dict(c))


if __name__ == '__main__':
    st = sys.argv[1] if len(sys.argv) > 1 else 'audit'
    {'audit': audit, 'build': build, 'verify': verify, 'backup': backup, 'install': install,
     'restore': lambda: restore('--force' in sys.argv), 'status': status}[st]()
