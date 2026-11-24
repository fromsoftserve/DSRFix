"""Swap `_Spec` MTD variants in the map piece FLVERs (map/mXX_YY_ZZ_WW/*.flver.dcx) to the default
QLOC M[DB] / M[DBH] families. Companion of obj_spec_swap.py (parsers reused from there).

Stages (py -3 map_spec_swap.py <stage>):
  audit    read-only: every map FLVER, every material; target choice + safety checks; spec formats;
           MSB references; precedents. Writes ../map-spec-audit.json and ../map-spec-audit.md
  build    patched copies -> work/mapspec/build/map/<area>/<file> (live bytes, md5 recorded)
  verify   round-trip of every to-patch file + a random sample; byte diff restricted to the MTD
           strings; re-parse; residual _Spec scan of the would-be map tree
  backup   byte copies of the live originals -> ../map_spec_backup_2026-11-22/map/<area>/<file>
           + manifest.json (md5 orig/patched)
  install  refuses while DarkSoulsRemastered.exe runs, without a matching backup, or if a live file
           changed since the build
  restore  copies the backups back (skips files that are neither original nor patched unless --force)
  status   live md5 vs orig/patched per file

Target rule (the user's): for a material whose MTD basename contains `_Spec` (any case):
  family from the OLD MTD's spx (single / Lit / Mul / MulLit) + the pass suffix of the old name
  (_Alp / _Edge / _DetB); height = the FLVER material has a non-empty g_Height texture.
      single : M[DB]   M[DB]_Alp   M[DB]_Edge            | height: M[DBH]
      Lit    : M[DB][L] M[DB][L]_Alp M[DB][L]_Edge ...   | height: M[DBH][L] M[DBH][L]_Alp
      Mul    : M[DB][M]                                  | height: M[DBH][M]
      MulLit : M[DB][ML]                                 | height: M[DH][ML] (no M[DBH][ML] exists)
  A suffix/height variant that does not exist in mtd/ is FLAGGED (never downgraded).
  Lit vs non-Lit follows the old spx, not the FLVER texture list (many non-Lit _Spec materials carry
  an unused g_Lightmap texture; switching them to [L] would change shading).
Only the MTD path string changes (in place, zero-filled, directory kept); DCX re-deflated at the same
level with the original header.
"""
import sys, os, re, json, glob, struct, hashlib, shutil, random, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S
import obj_spec_swap as O
import msb1

ROOT = O.ROOT
MAP = os.path.join(ROOT, 'map')
MOD = O.MOD
WORK = os.path.join(MOD, 'metal_roughness_patch', 'work', 'mapspec')
BUILD = os.path.join(WORK, 'build')
BUILD_JSON = os.path.join(WORK, 'build.json')
BACKUP = os.path.join(MOD, 'map_spec_backup_2026-11-22')
AUDIT_JSON = os.path.join(MOD, 'map-spec-audit.json')
AUDIT_MD = os.path.join(MOD, 'map-spec-audit.md')
SPEC_RE = O.SPEC_RE
md5, md5f, basename = O.md5, O.md5f, O.basename

FAMILY = {  # (height, mul, lit) -> base name
    (0, 0, 0): 'M[DB]', (0, 0, 1): 'M[DB][L]', (0, 1, 0): 'M[DB][M]', (0, 1, 1): 'M[DB][ML]',
    (1, 0, 0): 'M[DBH]', (1, 0, 1): 'M[DBH][L]', (1, 1, 0): 'M[DBH][M]', (1, 1, 1): 'M[DH][ML]',
}


def rel(p):
    return os.path.relpath(p, ROOT).replace(S.SEP, '/')


def map_flvers():
    """the files DSR loads: map/mXX_YY_ZZ_WW/*.flver.dcx (no .bak, no WitchyBND dirs)."""
    out = []
    for d in sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]_[0-9][0-9]_[0-9][0-9]_[0-9][0-9]'))):
        for f in sorted(os.listdir(d)):
            p = os.path.join(d, f)
            if os.path.isfile(p) and f.lower().endswith('.flver.dcx') and not f.lower().endswith('.bak.dcx'):
                out.append(p)
    return out


def other_map_files():
    """scanned read-only, never patched: loose .flver, .bak.dcx copies, unpacked dirs."""
    out = []
    for d in sorted(glob.glob(os.path.join(MAP, 'm*'))):
        if not os.path.isdir(d):
            continue
        for f in sorted(os.listdir(d)):
            p = os.path.join(d, f)
            fl = f.lower()
            if os.path.isdir(p):
                if fl.endswith('-flver') or fl.endswith('-tpfbhd'):
                    out.append((rel(p), 'unpacked dir (skipped)'))
            elif fl.endswith('.flver') or fl.endswith('.flver.bak.dcx') or fl.endswith('.flver.bak'):
                out.append((rel(p), None))
    return out


def pass_suffix(stem):
    s = SPEC_RE.sub('', stem)
    if re.search(r'_?alp\b|_alp(?=_|$)', s, re.I):
        return '_Alp'
    if re.search(r'_edge?(?=_|$)', s, re.I):
        return '_Edge'
    if re.search(r'_DetB(?=_|$)', s, re.I):
        return '_DetB'
    return ''


# ------------------------------------------------------------------ textures
class TexIndex:
    """name (lower, no ext) -> list of (container label, loader). Formats decoded lazily."""

    def __init__(self):
        self.idx = collections.defaultdict(list)
        self.cache = {}
        for hp in sorted(glob.glob(os.path.join(MAP, 'm[0-9][0-9]', '*.tpfbhd'))):
            h = open(hp, 'rb').read()
            if h[:4] != b'BHF3':
                continue
            for e in O.bhf3_entries(h):
                nm = basename(e['name'])
                base = nm[:-8] if nm.lower().endswith('.tpf.dcx') else nm.rsplit('.', 1)[0]
                self.idx[base.lower()].append((rel(hp), ('bdt', hp[:-3] + 'bdt', e['off'], e['size'])))
        for tp in sorted(glob.glob(os.path.join(MAP, 'm*_*_*_*', '*.tpf.dcx'))):
            try:
                for t in S.tpf_read(S.maybe_dcx(open(tp, 'rb').read())):
                    self.idx[t['name'].lower()].append((rel(tp), ('lab', O.fmt_label(t['format'], t['dds']))))
            except Exception as ex:
                print('tpf read failed', tp, ex)

    def formats(self, name):
        k = name.lower()
        if k in self.cache:
            return self.cache[k]
        out = []
        for lab, src in self.idx.get(k, []):
            if src[0] == 'lab':
                out.append((src[1], lab)); continue
            _, bdt, off, size = src
            with open(bdt, 'rb') as f:
                f.seek(off); raw = f.read(size)
            ts = S.tpf_read(S.maybe_dcx(raw))
            ts = [x for x in ts if x['name'].lower() == k] or ts
            out.append((O.fmt_label(ts[0]['format'], ts[0]['dds']), lab))
        self.cache[k] = out
        return out

    def describe(self, path):
        n = basename(path).rsplit('.', 1)[0] if path else ''
        if not n:
            return dict(name='', label='(empty path)', workflow='n/a', conflict=False, where=[])
        fm = self.formats(n)
        if not fm:
            return dict(name=n, label='not found in map/', workflow='unknown', conflict=False, where=[])
        labs = sorted(set(l for l, _ in fm))
        return dict(name=n, label=' | '.join(labs), workflow=O.fmt_workflow_guess(labs[0]),
                    conflict=len(labs) > 1, where=sorted(set(w for _, w in fm)))


# ------------------------------------------------------------------ MSB references
def msb_refs():
    """flver rel path (lower) -> MSBs that place it as a MapPiece model. An exact model-name match is
    listed plainly; a match on the 4-digit piece id only (MSB model mXXXXB0, file mXXXXB1A12, as in
    m12_00) is marked '~id'."""
    exact, byid = collections.defaultdict(set), collections.defaultdict(set)
    for sub in ('MapStudio', 'MapStudioNew'):
        for mp in sorted(glob.glob(os.path.join(MAP, sub, '*.msb'))):
            area = os.path.basename(mp)[:-4]
            try:
                m = msb1.Msb1(open(mp, 'rb').read())
            except Exception as ex:
                print('msb read failed', mp, ex); continue
            used = {p['model'] for p in m.parts if p['type'] == 'MapPiece'}
            for md in m.models:
                if md['type'] != 'MapPiece':
                    continue
                tag = '%s/%s%s' % (sub, area, '' if md['name'] in used else ' (model, no part)')
                exact[('map/%s/%sA%s.flver.dcx' % (area, md['name'], area[1:3])).lower()].add(tag)
                byid[('map/%s/%s' % (area, md['name'][:5])).lower()].add(tag + ' ~id')
    refs = {}
    for p in map_flvers():
        rp = rel(p).lower()
        refs[rp] = exact.get(rp) or byid.get(rp[:rp.rindex('/') + 6], set())
    return refs


# ------------------------------------------------------------------ audit
def audit():
    mtds = O.load_mtds()

    def mtd(base):
        v = mtds.get(base.lower())
        return v[0][1] if v else None

    def mtd_name(base):
        v = mtds.get(base.lower())
        return v[0][0] if v else None

    tex = TexIndex()
    refs = msb_refs()
    files, swaps, flagged = [], [], []
    stats = collections.Counter()
    area_stats = collections.defaultdict(collections.Counter)
    mapping = collections.Counter()
    for p in map_flvers():
        rp = rel(p)
        area = rp.split('/')[1]
        raw = open(p, 'rb').read()
        hdr, data = O.dcx_read(raw)
        f = O.flver_parse(data)
        stats['flvers'] += 1; area_stats[area]['flvers'] += 1
        frec = dict(file=rp, md5=md5(raw), size=len(raw), dcx_hdr=hdr.hex(), unicode=f['unicode'],
                    materials=len(f['materials']), swaps=0, flagged=0,
                    msb=sorted(refs.get(rp.lower(), [])))
        recs = []
        for m in f['materials']:
            stats['materials'] += 1; area_stats[area]['materials'] += 1
            b = basename(m['mtd'])
            if not SPEC_RE.search(b):
                continue
            stats['spec'] += 1; area_stats[area]['spec'] += 1
            om = mtd(b)
            F = {t for t, x in m['textures'] if t and x}
            slots_all = [t for t, _ in m['textures']]
            has_h = 'g_Height' in F
            stem = b.rsplit('.', 1)[0]
            sfx = pass_suffix(stem)
            r = dict(file=rp, area=area, mat=m['i'], mat_name=m['name'], old=b, old_path=m['mtd'],
                     mtd_off=m['mtd_off'], flver_slots=slots_all, nonempty=sorted(F), has_height=has_h,
                     suffix=sfx, reasons=[], notes=[], msb=frec['msb'])
            if om is None:
                r['reasons'].append('old MTD not in mtd/ set')
            else:
                spx = om['spx'] or ''
                r['old_spx'] = spx
                if not spx.startswith('FRPG_Phn_ColDifSpcBmp'):
                    r['reasons'].append('old spx %s is not a Phn ColDifSpcBmp family' % spx)
                core = spx[len('FRPG_Phn_ColDifSpcBmp'):-4] if spx.startswith('FRPG_Phn_ColDifSpcBmp') else ''
                mul, lit = int('Mul' in core), int(core.endswith('Lit'))
                if 'Height' in core and not has_h:
                    r['notes'].append('old spx is a Height program but the material has no height texture')
                base = FAMILY[(int(has_h), mul, lit)]
                want = base + sfx + '.mtd'
                r['family'] = ('blend' if mul else 'single') + ('+lit' if lit else '') + ('+height' if has_h else '')
                nb = mtd_name(want)
                if nb is None:
                    alt = FAMILY[(0, mul, lit)] + sfx + '.mtd'
                    r['reasons'].append('no %s in mtd/%s' % (want, (' (non-height %s exists)' % alt) if has_h and mtd_name(alt) else ''))
                    r['new'] = want
                else:
                    nm_ = mtd(nb)
                    cut = max(m['mtd'].rfind(S.SEP), m['mtd'].rfind('/')) + 1
                    r.update(new=nb, new_path=m['mtd'][:cut] + nb, new_spx=nm_['spx'])
                    Os = [t for t, _, _ in om['textures']]
                    Ns = [t for t, _, _ in nm_['textures']]
                    r['old_mtd_slots'], r['new_mtd_slots'] = Os, Ns
                    Oset, Nset = set(Os), set(Ns)
                    for t in sorted((Oset - Nset) & F):
                        r['reasons'].append('new MTD drops slot %s that has a texture' % t)
                    for t in sorted((Oset - Nset) - F):
                        r['notes'].append('new MTD drops slot %s (no texture in material)' % t)
                    for t in sorted((Nset - Oset) & F):
                        if t == 'g_Height' and has_h:
                            r['notes'].append('g_Height now sampled by the MTD (POM height)')
                        else:
                            r['reasons'].append('new MTD starts sampling %s' % t)
                    for t in sorted(Nset - Oset - F):
                        r['notes'].append('new MTD slot %s has no texture (engine default)' % t)
                    for t in sorted(F - Nset - Oset):
                        r['notes'].append('pre-existing: %s texture not sampled by old or new MTD' % t)
                    if has_h and 'g_Height' not in Nset:
                        r['reasons'].append('height texture but new MTD has no g_Height')
                    if om['spx'] != nm_['spx']:
                        r['notes'].append('spx %s -> %s' % (om['spx'], nm_['spx']))
                    if not (om['count_ok'] and nm_['count_ok']):
                        r['reasons'].append('MTD parse count mismatch')
                    if len(m['mtd'].encode('utf-16le' if f['unicode'] else 'shift_jis')) <= \
                            len(r['new_path'].encode('utf-16le' if f['unicode'] else 'shift_jis')):
                        r['reasons'].append('new path not shorter than old (in-place patch impossible)')
                    pd = {}
                    for k in sorted(set(om['params']) | set(nm_['params'])):
                        ov, nv = om['params'].get(k), nm_['params'].get(k)
                        if ov != nv:
                            pd[k] = [ov[1] if ov else 'absent', nv[1] if nv else 'absent']
                    r['param_diff'] = pd
                    r['old_wf'] = om['params'].get('g_MaterialWorkflow', (None, 'absent'))[1]
                    r['new_wf'] = nm_['params'].get('g_MaterialWorkflow', (None, 'absent'))[1]
                # category-preserving alternative (obj sweep tier 1/2) for the user to overrule
                alt1 = SPEC_RE.sub('', stem, count=1) + '.mtd'
                alt2 = re.sub(r'^A_?\d+_', '', alt1)
                r['category_alt'] = mtd_name(alt1) or mtd_name(alt2)
            # textures
            r['spec_tex'] = [tex.describe(x) for t, x in m['textures'] if t == 'g_Specular']
            r['spec2_tex'] = [tex.describe(x) for t, x in m['textures'] if t == 'g_Specular_2']
            r['height_tex'] = [tex.describe(x) | dict(path=x) for t, x in m['textures'] if t == 'g_Height']
            recs.append(r)
        # shared MTD strings must agree on the target
        by_off = collections.defaultdict(list)
        for r in recs:
            by_off[r['mtd_off']].append(r)
        for off, rs in by_off.items():
            if len(rs) > 1:
                tg = {r.get('new_path') for r in rs}
                bad = any(r['reasons'] for r in rs)
                if len(tg) > 1 or bad:
                    for r in rs:
                        r['reasons'].append('MTD string shared by materials %s with different targets/flags'
                                            % [x['mat'] for x in rs])
                else:
                    for r in rs:
                        r['notes'].append('MTD string shared with materials %s (same target)' % [x['mat'] for x in rs if x is not r])
        for r in recs:
            r['reasons'] = sorted(set(r['reasons']))
            if r['reasons']:
                flagged.append(r); frec['flagged'] += 1
                stats['flagged'] += 1; area_stats[area]['flagged'] += 1
            else:
                swaps.append(r); frec['swaps'] += 1
                k = 'to_DBH' if r['has_height'] else 'to_DB'
                stats[k] += 1; area_stats[area][k] += 1
                if 'blend' in r.get('family', ''):
                    stats['blends'] += 1; area_stats[area]['blends'] += 1
                mapping[(r['old'], r['new'])] += 1
        if recs:
            frec['spec_materials'] = len(recs)
        files.append(frec)
    stats['areas'] = len(area_stats)
    stats['files_to_patch'] = sum(1 for f in files if f['swaps'])
    # precedents: earlier hand swaps (backup dirs vs live)
    live_by_name = collections.defaultdict(list)
    for p in map_flvers():
        live_by_name[os.path.basename(p).lower()].append(p)
    prec = collections.Counter()
    prec_files = {}
    for bdir in sorted(glob.glob(os.path.join(MOD, 'm1[0-9]*backup*'))):
        if 'leakfix' in bdir:
            continue
        am = re.match(r'(m\d\d_\d\d)_', os.path.basename(bdir))
        for bf in glob.glob(os.path.join(bdir, '**', '*.flver.dcx'), recursive=True):
            cands = live_by_name.get(os.path.basename(bf).lower(), [])
            if am:
                cands = [c for c in cands if os.path.basename(os.path.dirname(c)).startswith(am.group(1))]
            try:
                a = O.flver_parse(O.dcx_read(open(bf, 'rb').read())[1])['materials']
            except Exception:
                continue
            for lp in cands:
                c = O.flver_parse(O.dcx_read(open(lp, 'rb').read())[1])['materials']
                if [x['name'] for x in a] != [y['name'] for y in c] or                         [x['textures'] for x in a] != [y['textures'] for y in c]:
                    continue  # not the same model (basename shared across areas)
                for x, y in zip(a, c):
                    if basename(x['mtd']) != basename(y['mtd']):
                        k = (basename(x['mtd']), basename(y['mtd']))
                        prec[k] += 1
                        prec_files.setdefault(k, set()).add('%s -> %s' % (os.path.basename(bdir), rel(lp)))
    # other files (read-only)
    others = []
    for rp, why in other_map_files():
        if why:
            others.append(dict(path=rp, note=why)); continue
        try:
            d = open(os.path.join(ROOT, rp), 'rb').read()
            d = S.maybe_dcx(d)
            if d[:6] != b'FLVER\0':
                others.append(dict(path=rp, note='not a FLVER (%d bytes, magic %r)' % (len(d), d[:8]))); continue
            ms = O.flver_parse(d)['materials']
            others.append(dict(path=rp, note='%d materials, %d _Spec' % (len(ms), sum(1 for m in ms if SPEC_RE.search(basename(m['mtd']))))))
        except Exception as ex:
            others.append(dict(path=rp, note='unreadable: %s' % ex))
    res = dict(stats=dict(stats), areas={k: dict(v) for k, v in sorted(area_stats.items())},
               mapping=[[o, n, c] for (o, n), c in sorted(mapping.items())],
               precedents=[[o, n, c, sorted(prec_files[(o, n)])] for (o, n), c in sorted(prec.items())],
               swaps=swaps, flagged=flagged, others=others,
               files=files)
    json.dump(res, open(AUDIT_JSON, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    write_md(res, mtds)
    print(json.dumps(res['stats']))
    for x in res['mapping']:
        print('  map', x)
    print('flagged', len(flagged))
    for r in flagged:
        print('  FLAG', r['file'], r['mat'], r['old'], r['reasons'])
    return res


def _tex(lst):
    return '; '.join('%s: %s%s' % (t['name'], t['label'], ' (CONFLICT)' if t['conflict'] else '') for t in lst) or '-'


def write_md(res, mtds):
    st = res['stats']
    L = ['# map/ `_Spec` MTD audit (2026-11-22)', '',
         'Generated by `metal_roughness_patch/map_spec_swap.py audit`. Machine-readable: `map-spec-audit.json`.', '',
         '## Summary', '', '| | count |', '|---|---|']
    for k in ('areas', 'flvers', 'materials', 'spec', 'to_DBH', 'to_DB', 'blends', 'flagged', 'files_to_patch'):
        L.append('| %s | %d |' % (k, st.get(k, 0)))
    L += ['', '`spec` = materials whose MTD basename contains `_Spec`. `to_DBH` / `to_DB` = swapped '
          'materials by height; `blends` = swapped materials of a blend ([M]/[ML]) family (included in '
          'to_DBH/to_DB).', '',
          '## Rule', '',
          '- Family from the old MTD spx: `ColDifSpcBmp` single, `...Lit` [L], `...Mul` [M], `...MulLit` [ML]. '
          'Pass suffix (`_Alp`, `_Edge`, `_DetB`) from the old name.',
          '- Height: the FLVER material has a non-empty `g_Height` texture -> M[DBH] family '
          '(`M[DBH]`, `M[DBH][L]`, `M[DBH][L]_Alp`, `M[DBH][M]`, `M[DH][ML]`). Otherwise the M[DB] family.',
          '- A needed variant that does not exist in `mtd/` is flagged, never downgraded.',
          '- Lit or not follows the old spx, not the FLVER texture list.',
          '- Safety: a slot the new MTD drops that has a texture, or a newly sampled non-height slot with '
          'a texture, flags the material.', '',
          '## Per-area counts', '', '| area | FLVERs | materials | _Spec | -> M[DBH] | -> M[DB] | blends | flagged |',
          '|---|---|---|---|---|---|---|---|']
    for a, v in res['areas'].items():
        L.append('| %s | %d | %d | %d | %d | %d | %d | %d |' % (a, v.get('flvers', 0), v.get('materials', 0), v.get('spec', 0),
                                                           v.get('to_DBH', 0), v.get('to_DB', 0), v.get('blends', 0), v.get('flagged', 0)))
    L += ['', '## Mapping (old -> new)', '', '| old | new | materials |', '|---|---|---|']
    L += ['| `%s` | `%s` | %d |' % tuple(r) for r in res['mapping']]
    # pair comparison
    L += ['', '## Pair comparison (params, workflow, slots, category-preserving alternative)', '']
    seen = set()
    for r in res['swaps'] + res['flagged']:
        key = (r['old'], r.get('new'))
        if key in seen:
            continue
        seen.add(key)
        L.append('### `%s` -> `%s`' % key)
        L.append('- spx: %s -> %s' % (r.get('old_spx'), r.get('new_spx')))
        L.append('- slots: %s -> %s' % (r.get('old_mtd_slots'), r.get('new_mtd_slots')))
        L.append('- g_MaterialWorkflow: %s -> %s' % (r.get('old_wf'), r.get('new_wf')))
        for k, (a, b) in (r.get('param_diff') or {}).items():
            L.append('- param `%s`: %s -> %s' % (k, a, b))
        if r.get('category_alt'):
            L.append('- category-preserving alternative (obj-sweep rule): `%s`' % r['category_alt'])
        L.append('')
    L += ['## Flagged (left unchanged)', '']
    if not res['flagged']:
        L.append('None.')
    else:
        L += ['| file | mat | name | MTD | reasons | textures | spec |', '|---|---|---|---|---|---|---|']
        for r in res['flagged']:
            L.append('| %s | %d | %s | `%s` | %s | %s | %s |' % (r['file'], r['mat'], r['mat_name'], r['old'],
                                                             '; '.join(r['reasons']), ' '.join(r['nonempty']), _tex(r['spec_tex'])))
    hs = [r for r in res['swaps'] if r['has_height']]
    L += ['', '## Height swaps (M[DBH] family)', '',
          '| file | mat | name | old | new | height texture | spec | notes |', '|---|---|---|---|---|---|---|---|']
    for r in hs:
        L.append('| %s | %d | %s | `%s` | `%s` | %s | %s | %s |' % (r['file'], r['mat'], r['mat_name'], r['old'], r['new'],
                                                              _tex(r['height_tex']), _tex(r['spec_tex']), '; '.join(r['notes'])))
    # spec format summary
    fmt = collections.Counter()
    for r in res['swaps']:
        for t in r['spec_tex'] + r['spec2_tex']:
            fmt[(t['label'], t['workflow'])] += 1
    L += ['', '## Spec texture formats of swapped materials (g_Specular + g_Specular_2)', '',
          'Engine rule (material-ao notes): with no `g_MaterialWorkflow` in the MTD, BC1 = packed (QLOC), '
          'BC7/BC3 = PTDE-style. The `_Spec` MTDs set workflow 1; `M[DB]`-family MTDs lack the param '
          '(except `M[DBH]` / `M[DBH][M]` = 0). Textures are NOT changed.', '',
          '| format | workflow guess | slots |', '|---|---|---|']
    for (lab, wf), c in fmt.most_common():
        L.append('| %s | %s | %d |' % (lab, wf, c))
    L += ['', '## Swapped materials', '',
          '| file | mat | name | old | new | family | spec | spec_2 | notes | MSB |', '|---|---|---|---|---|---|---|---|---|---|']
    for r in res['swaps']:
        L.append('| %s | %d | %s | `%s` | `%s` | %s | %s | %s | %s | %s |' % (
            r['file'], r['mat'], r['mat_name'], r['old'], r['new'], r.get('family'), _tex(r['spec_tex']),
            _tex(r['spec2_tex']), '; '.join(r['notes']), ', '.join(r['msb']) or 'NOT REFERENCED'))
    L += ['', '## Precedents (earlier hand swaps: backup folder vs live)', '', '| old | new | materials | where |', '|---|---|---|---|']
    for o, n, c, w in res['precedents']:
        L.append('| `%s` | `%s` | %d | %s |' % (o, n, c, '<br>'.join(w[:6]) + (' ...' if len(w) > 6 else '')))
    L += ['', '## Other map files (scanned read-only, never patched)', '']
    L += ['- `%s`: %s' % (o['path'], o['note']) for o in res['others']] or ['None.']
    L += ['', '## Files to patch', '', '| file | md5 (live at audit) | swaps | flagged | MSB |', '|---|---|---|---|---|']
    for f in res['files']:
        if f.get('spec_materials'):
            L.append('| %s | %s | %d | %d | %s |' % (f['file'], f['md5'], f['swaps'], f['flagged'], ', '.join(f['msb']) or 'NOT REFERENCED'))
    open(AUDIT_MD, 'w', encoding='utf-8').write('\n'.join(L) + '\n')


# ------------------------------------------------------------------ build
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
        O.flver_set_mtd(fl, m, r['new_path'], f['unicode'], f['strings'])
        done[m['mtd_off']] = r['new_path']
    assert len(fl) == len(data)
    return S.dcx_write(hdr, bytes(fl)), data, bytes(fl)


def build():
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    src_md5 = {f['file']: f['md5'] for f in res['files']}
    by_file = collections.defaultdict(list)
    for r in res['swaps']:
        by_file[r['file']].append(r)
    man = {}
    for rp, recs in sorted(by_file.items()):
        raw = open(os.path.join(ROOT, rp), 'rb').read()
        assert md5(raw) == src_md5[rp], 'file changed since audit (re-run audit): ' + rp
        new, _, _ = patch_flver_dcx(raw, recs)
        out = os.path.join(BUILD, rp)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, 'wb').write(new)
        man[rp] = dict(src_md5=md5(raw), new_md5=md5(new), src_size=len(raw), new_size=len(new), materials=len(recs))
    json.dump(man, open(BUILD_JSON, 'w'), indent=1)
    print('built', len(man), 'files,', sum(v['materials'] for v in man.values()), 'materials ->', BUILD)


# ------------------------------------------------------------------ verify
def verify(sample=80):
    res = json.load(open(AUDIT_JSON, encoding='utf-8'))
    man = json.load(open(BUILD_JSON))
    swaps = collections.defaultdict(list)
    for r in res['swaps']:
        swaps[r['file']].append(r)
    flagged_keys = {(r['file'], r['mat']) for r in res['flagged']}
    fails = 0

    def src_bytes(rp):
        p = os.path.join(ROOT, rp)
        raw = open(p, 'rb').read()
        if rp in man and md5(raw) != man[rp]['src_md5']:
            raw = open(os.path.join(BACKUP, rp), 'rb').read()  # installed: compare against backup
        return raw

    # 1. round trip, no edits: every to-patch file + random sample of the rest
    allf = [f['file'] for f in res['files']]
    random.seed(1)
    rest = [x for x in allf if x not in man]
    pick = sorted(man) + random.sample(rest, min(sample, len(rest)))
    dec_ok = dcx_ok = 0
    miss = []
    for rp in pick:
        raw = src_bytes(rp)
        hdr, data = O.dcx_read(raw)
        f = O.flver_parse(data)
        fl = bytearray(data)
        for m in f['materials']:  # rewrite each MTD string with itself through the same writer path
            s = bytes(fl[m['mtd_off']:m['mtd_off'] + m['mtd_len']])
            fl[m['mtd_off']:m['mtd_off'] + m['mtd_len']] = s
        w = S.dcx_write(hdr, bytes(fl))
        h2, d2 = O.dcx_read(w)
        dec_ok += d2 == data and h2[:0x20] == hdr[:0x20] and h2[0x24:] == hdr[0x24:]
        if w == raw:
            dcx_ok += 1
        else:
            miss.append(rp)
    print('round-trip (no edits) %d files (%d to-patch + %d random): payload+header identical %d, DCX bytes identical %d'
          % (len(pick), len(man), len(pick) - len(man), dec_ok, dcx_ok))
    if miss:
        print('  DCX bytes differ (recompressed stream only; payload identical):', len(miss),
              '; to-patch among them:', sum(1 for x in miss if x in man))
    fails += dec_ok != len(pick)
    # 2. built files
    tot = 0
    for rp, v in sorted(man.items()):
        src = src_bytes(rp)
        new = open(os.path.join(BUILD, rp), 'rb').read()
        ok = md5(new) == v['new_md5'] and md5(src) == v['src_md5']
        h0, d0 = O.dcx_read(src); h1, d1 = O.dcx_read(new)
        hh0, hh1 = bytearray(h0), bytearray(h1)
        hh0[0x20:0x24] = hh1[0x20:0x24] = b'\0' * 4
        ok &= hh0 == hh1 and len(d0) == len(d1)
        fa, fb = O.flver_parse(d0), O.flver_parse(d1)
        allowed = set()
        want = {}
        for r in swaps[rp]:
            m = fa['materials'][r['mat']]
            allowed.update(range(m['mtd_off'], m['mtd_off'] + m['mtd_len']))
            want[r['mat']] = r['new_path']
        diff = [i for i in range(len(d0)) if d0[i] != d1[i]] if d0 != d1 else []
        ok &= bool(diff) and all(i in allowed for i in diff)
        for ma, mb in zip(fa['materials'], fb['materials']):
            exp = want.get(ma['i'], ma['mtd'])
            if ma['i'] in want:
                tot += 1
            ok &= mb['mtd'] == exp and mb['name'] == ma['name'] and mb['textures'] == ma['textures'] \
                and mb['gx'] == ma['gx'] and mb['flags'] == ma['flags'] and mb['tex_index'] == ma['tex_index']
        ok &= len(fa['materials']) == len(fb['materials'])
        if not ok:
            fails += 1; print('FAIL', rp)
    print('built files verified: %d, swapped materials re-parsed: %d, failures so far: %d' % (len(man), tot, fails))
    # 3. safety re-check: non-empty slots of swapped materials covered by new MTD slots (except pre-existing extras)
    unc = 0
    for r in res['swaps']:
        extra = set(r['nonempty']) - set(r['new_mtd_slots'])
        pre = extra - set(r['old_mtd_slots'])
        if extra - pre:
            unc += 1; print('  UNCOVERED', r['file'], r['mat'], extra - pre)
    print('slot coverage: %d swapped materials with a textured slot lost by the swap' % unc)
    fails += unc
    # 4. residual _Spec over the would-be map tree
    resid = []
    for p in map_flvers():
        rp = rel(p)
        q = os.path.join(BUILD, rp) if rp in man else p
        for m in O.flver_parse(O.dcx_read(open(q, 'rb').read())[1])['materials']:
            if SPEC_RE.search(basename(m['mtd'])):
                resid.append((rp, m['i'], basename(m['mtd']), (rp, m['i']) in flagged_keys))
    print('residual _Spec after patch: %d (all flagged: %s)' % (len(resid), all(x[3] for x in resid)))
    for x in resid:
        if not x[3]:
            print('  UNEXPECTED', x); fails += 1
    pairs = collections.Counter((r['old'], r['new']) for r in res['swaps'])
    print('material list diff (old -> new, count):')
    for (o, n), c in sorted(pairs.items()):
        print('  %s -> %s  x%d' % (o, n, c))
    print('VERIFY', 'OK' if not fails else 'FAILED (%d)' % fails)
    return fails == 0


# ------------------------------------------------------------------ backup / install / restore
def backup():
    man = json.load(open(BUILD_JSON))
    mp = os.path.join(BACKUP, 'manifest.json')
    bm = json.load(open(mp)) if os.path.exists(mp) else {}
    for rp, v in sorted(man.items()):
        dst = os.path.join(BACKUP, rp)
        if os.path.exists(dst):
            assert md5f(dst) == v['src_md5'], 'existing backup differs from build source: ' + rp
        else:
            src = os.path.join(ROOT, rp)
            assert md5f(src) == v['src_md5'], 'live file is not the build source: ' + rp
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(src, dst)
            assert md5f(dst) == v['src_md5']
        bm[rp] = dict(orig_md5=v['src_md5'], patched_md5=v['new_md5'])
    json.dump(bm, open(mp, 'w'), indent=1)
    print('backed up', len(man), 'files ->', BACKUP)


def install():
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    man = json.load(open(BUILD_JSON))
    bm = json.load(open(os.path.join(BACKUP, 'manifest.json')))
    # check everything first, then copy
    todo = []
    for rp, v in sorted(man.items()):
        if rp not in bm or md5f(os.path.join(BACKUP, rp)) != v['src_md5']:
            sys.exit('no matching backup for ' + rp + ' (run backup)')
        h = md5f(os.path.join(ROOT, rp))
        if h == v['new_md5']:
            continue
        if h != v['src_md5']:
            sys.exit('live file changed since build (re-run audit/build/verify/backup): ' + rp)
        todo.append(rp)
    for rp in todo:
        shutil.copyfile(os.path.join(BUILD, rp), os.path.join(ROOT, rp))
        assert md5f(os.path.join(ROOT, rp)) == man[rp]['new_md5']
    print('installed', len(todo), 'files (', len(man), 'in build )')


def restore(force=False):
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    bm = json.load(open(os.path.join(BACKUP, 'manifest.json')))
    n = 0
    for rp, v in sorted(bm.items()):
        live = os.path.join(ROOT, rp)
        h = md5f(live) if os.path.exists(live) else None
        if h == v['orig_md5']:
            continue
        if h != v['patched_md5'] and not force:
            print('SKIP (live is neither original nor patched; --force to overwrite):', rp); continue
        shutil.copyfile(os.path.join(BACKUP, rp), live)
        assert md5f(live) == v['orig_md5']
        n += 1
    print('restored', n, 'files')


def status():
    man = json.load(open(BUILD_JSON))
    c = collections.Counter()
    for rp, v in sorted(man.items()):
        h = md5f(os.path.join(ROOT, rp))
        s = 'original' if h == v['src_md5'] else 'patched' if h == v['new_md5'] else 'OTHER'
        c[s] += 1
        if s == 'OTHER':
            print('  OTHER', rp)
    print(dict(c))


if __name__ == '__main__':
    st = sys.argv[1] if len(sys.argv) > 1 else 'audit'
    {'audit': audit, 'build': build, 'verify': verify, 'backup': backup, 'install': install,
     'restore': lambda: restore('--force' in sys.argv), 'status': status}[st]()
