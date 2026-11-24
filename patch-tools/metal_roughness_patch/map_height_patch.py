"""Generated height maps for map surfaces: patcher / packer stages (heightmap team, see
../heightmap-contract.md and ../heightmap-patcher.md).

Stages (py -3 map_height_patch.py <stage> [options]):
  build    census.json (+ heights/manifest.json) -> patched FLVERs + texture archives under
           work/mapheight/build/<game-relative path>, and work/mapheight/build.json
             --only FILE:MAT[,FILE:MAT...]  pilot: exactly these materials (MAT = index or name)
             --dummy                        dev stand-in: flat depth-0 BC1 instead of generated heights
                                            (build.json dummy=true; install refuses it)
             --exclude-mapspec              skip every FLVER that map_spec_swap's build patches
             --stack-mapspec                use map_spec_swap's built FLVER as the base for those files
                                            (installing then also applies its _Spec swaps there)
             --buckets A,B[,C]              census buckets to convert (default A,B; C waits for gate 1)
             --allow-flat                   also reuse existing _h the census marks reuse?flat (default: skip)
  verify   re-derives every check from build.json: FLVER deep compare (resolved pointers, data block
           identical, independent parsers), archive append-only + blob checks, every g_Height of a
           patched material reachable from an archive its block loads (built archives in place)
  backup   live originals -> ../map_height_backup_2026-11-23/<game path> + manifest.json
  install  LEAD ONLY. Refuses: game running, dummy build, missing/mismatched backup, any live file not
           the md5 it was built from. Order: BDTs, then BHDs, then FLVERs.
  restore  reverse order (FLVERs, BHDs, BDTs); skips files that are neither original nor patched
           unless --force
  status   live md5 vs original / patched per file
Without --exclude-mapspec / --stack-mapspec, build refuses a selection that touches a FLVER map_spec_swap
also patches (the two must be reconciled explicitly).
"""
import sys, os, json, shutil, hashlib, collections, argparse, datetime

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import souls_io as S
import obj_spec_swap as O
import flver_write as W
import tpf_pack as T

ROOT = O.ROOT
MOD = O.MOD
WORK = os.path.join(HERE, 'work', 'mapheight')
CENSUS = os.path.join(WORK, 'census.json')
HEIGHTS = os.path.join(WORK, 'heights')
MANIFEST = os.path.join(HEIGHTS, 'manifest.json')
BUILD = os.path.join(WORK, 'build')
BUILD_JSON = os.path.join(WORK, 'build.json')
BACKUP = os.path.join(MOD, 'map_height_backup_2026-11-23')
SPEC_BUILD = os.path.join(HERE, 'work', 'mapspec', 'build')
SPEC_BUILD_JSON = os.path.join(HERE, 'work', 'mapspec', 'build.json')
BUCKET = {'A': 'A_noheight', 'B': 'B_h_empty', 'C': 'C_h_dummy'}
ORDER = {'bdt': 0, 'bhd': 1, 'flver': 2}   # install order; restore is the reverse
md5 = O.md5
md5f = T.md5_file


def live(rp):
    return os.path.join(ROOT, rp)


def basename(p):
    return O.basename(p)


# ------------------------------------------------------------------ inputs
def load_manifest():
    """generator manifest -> {h name lower: dict(file, md5, skip, reason, ...)}. Accepts a dict keyed by
    name, {'textures': {...}} or a list of records with a name field."""
    if not os.path.exists(MANIFEST):
        return None
    raw = json.load(open(MANIFEST, encoding='utf-8'))
    if isinstance(raw, dict) and isinstance(raw.get('textures'), (dict, list)):
        raw = raw['textures']
    recs = raw.items() if isinstance(raw, dict) else [(None, r) for r in raw]
    out = {}
    for k, r in recs:
        name = k or next((r[f] for f in ('h', 'name', 'wanted_h', 'out_name') if r.get(f)), None)
        if not name:
            continue
        name = os.path.basename(name)
        name = name[:-4] if name.lower().endswith('.dds') else name
        f = next((r[x] for x in ('file', 'path', 'out', 'dds') if r.get(x)), name + '.dds')
        f = f if os.path.isabs(f) else os.path.join(HEIGHTS, os.path.basename(f))
        out[name.lower()] = dict(name=name, file=f, md5=next((r[x] for x in ('md5', 'out_md5', 'output_md5') if r.get(x)), None),
                                 skip=bool(r.get('skip')), reason=r.get('reason') or r.get('skip_reason'), rec=r)
    return out


def parse_only(s):
    out = []
    for part in s.split(','):
        part = part.strip()
        k = part.lower().find('.flver.dcx:')   # material names often contain ':' (e.g. 1:壁1)
        if k < 0:
            sys.exit('--only wants FILE.flver.dcx:MAT, got %r' % part)
        out.append((part[:k + 10].replace('\\', '/'), part[k + 11:]))
    return out


# ------------------------------------------------------------------ vanilla run orders / MTD slots
def vanilla_orders():
    """'mtd lower|type,type,...' -> count over every live map FLVER material (cached)."""
    p = os.path.join(WORK, 'build', '_proofs', 'vanilla_orders.json')
    if os.path.exists(p):
        return json.load(open(p))
    import map_spec_swap as M
    c = collections.Counter()
    for f in M.map_flvers():
        for m in O.flver_parse(O.dcx_read(open(f, 'rb').read())[1])['materials']:
            c[basename(m['mtd']).lower() + '|' + ','.join(t for t, _ in m['textures'])] += 1
    os.makedirs(os.path.dirname(p), exist_ok=True)
    json.dump(dict(c), open(p, 'w'), indent=0)
    return dict(c)


def mtd_slots():
    return {k: {t[0] for t in v[0][1]['textures']} for k, v in O.load_mtds().items()}


# ------------------------------------------------------------------ build
def build(a):
    C = json.load(open(CENSUS, encoding='utf-8'))
    files = {f['file']: f for f in C['files']}
    texs = C['textures']
    spec = json.load(open(SPEC_BUILD_JSON)) if os.path.exists(SPEC_BUILD_JSON) else {}
    buckets = {BUCKET[x.strip().upper()] for x in a.buckets.split(',')}
    skipped = []

    # ---- selection
    if a.only:
        sel = []
        for f, m in parse_only(a.only):
            hit = [r for r in C['materials'] if r['file'].lower() == f.lower() and (str(r['mat']) == m or r['name'] == m)]
            if len(hit) != 1:
                sys.exit('--only %s:%s matches %d census materials' % (f, m, len(hit)))
            r = hit[0]
            if r['status'] != 'ok' or r['bucket'] not in BUCKET.values():
                sys.exit('--only %s:%s is %s/%s (%s): not convertible' % (f, m, r['bucket'], r['status'], '; '.join(r.get('flag') or [])))
            sel.append(r)
    else:
        sel = [r for r in C['materials'] if r['status'] == 'ok' and r['bucket'] in buckets]
    # map_spec_swap overlap only matters while its build is NOT installed: once live == its new_md5 the
    # census already read the swapped MTDs and the live file is the right base (restore order: heights
    # first, then map_spec_swap).
    spec_state = {}
    for rp in {r['file'] for r in sel if r['file'] in spec}:
        h = md5f(live(rp))
        spec_state[rp] = 'installed' if h == spec[rp]['new_md5'] else 'pending' if h == spec[rp]['src_md5'] else 'stale'
    in_spec = [r for r in sel if spec_state.get(r['file']) == 'pending']
    if in_spec and not (a.exclude_mapspec or a.stack_mapspec):
        sys.exit('%d selected materials are in FLVERs map_spec_swap also patches (e.g. %s): pass --exclude-mapspec '
                 'or --stack-mapspec' % (len(in_spec), in_spec[0]['file']))
    if a.exclude_mapspec:
        for r in in_spec:
            skipped.append((r['file'], r['mat'], 'map_spec_swap patches this FLVER (--exclude-mapspec)'))
        sel = [r for r in sel if spec_state.get(r['file']) != 'pending']

    # ---- heights: generated (per archive copy), reused, or dummy
    man = None if a.dummy else load_manifest()
    if man is None and not a.dummy:
        sys.exit('no %s yet (generator lane); use --dummy for a dev build' % MANIFEST)
    hsrc = {}   # h lower -> dict(name, kind=generated|dummy|reuse, dds, variants)

    def read_dds(f, want_md5, what):
        f = f if os.path.isabs(f) else os.path.join(WORK, f)
        if not os.path.exists(f):
            f = os.path.join(HEIGHTS, os.path.relpath(f, os.path.join(WORK, 'heights'))) if f.startswith(WORK) else f
        dds = open(f, 'rb').read()
        if want_md5 and md5(dds) != want_md5:
            sys.exit('%s: %s md5 %s != manifest %s' % (what, f, md5(dds), want_md5))
        return dds

    def height_for(r):
        t = texs.get((r.get('normal') or '').lower())
        if t is None:
            return dict(name=None, kind='skip', reason='normal %r not in census textures' % r.get('normal'))
        hname = t['wanted_h']  # the generator's name (normal-based) for every bucket
        k = hname.lower()
        if k in hsrc:
            return hsrc[k]
        if t.get('action') == 'reuse?flat' and not a.allow_flat:
            hsrc[k] = dict(name=hname, kind='skip', reason='existing %s is flat/near-constant (census reuse?flat; --allow-flat to use it)' % hname)
        elif t.get('h_exists'):
            hsrc[k] = dict(name=hname, kind='reuse', where=t['h_exists'])
        elif a.dummy:
            nc = t['normal_copies'][0]
            hsrc[k] = dict(name=hname, kind='dummy', dds=T.dummy_bc1(nc['w'], nc['h'], gray=0), variants={})
        else:
            g = man.get(k)
            if g is None:
                return None
            if g['skip']:
                hsrc[k] = dict(name=hname, kind='skip', reason=g['reason'] or 'generator skip'); return hsrc[k]
            dds = read_dds(g['file'], g['md5'], hname)
            hsrc[k] = dict(name=hname, kind='generated', dds=dds, file=g['file'], md5=md5(dds),
                           primary=g['rec'].get('src_archive'), variants=g['rec'].get('variants') or {})
        return hsrc[k]

    # ---- texture plan first: a material whose height cannot be made visible from its area is skipped
    names_cache = {}

    def live_names(ar):
        if ar not in names_cache:
            p = live(ar)
            if ar.endswith('.tpfbhd'):
                names_cache[ar] = {T.entry_base(e['name']).lower() for e in T.bhf3_parse(open(p, 'rb').read())['entries']}
            elif ar.endswith('.tpf.dcx') and os.path.exists(p):
                names_cache[ar] = {t['name'].lower() for t in S.tpf_read(S.maybe_dcx(open(p, 'rb').read()))}
            else:
                names_cache[ar] = set()
        return names_cache[ar]

    arch_items = collections.defaultdict(dict)   # archive rel -> {h lower: (entry name, blob, info)}
    var_cache = {}

    def place(r, h):
        """-> (where list, None) or (None, reason). Packs per normal copy (generator variants)."""
        loads = files[r['file']]['loads']
        k = h['name'].lower()
        vis = [x for x in loads if k in live_names(x) or k in arch_items.get(x, {})]
        if vis:
            return vis, None
        bhds = [x for x in loads if x.endswith('.tpfbhd') and not os.path.basename(x).startswith('GI_')]
        if not bhds:
            return None, 'area loads no texture archive'
        homes = [x['archive'] for x in texs[r['normal'].lower()]['normal_copies'] if x['archive'] in bhds]
        if h['kind'] == 'reuse':
            dst = homes[0] if homes else sorted(bhds)[0]
            srcs = [w if isinstance(w, str) else w.get('archive') for w in h['where']]
            bh = [x for x in srcs if x.endswith('.tpfbhd')]
            if bh:   # copy the archive entry byte for byte (verbatim reuse)
                src = bh[0]
                hb = T.bhf3_parse(open(live(src), 'rb').read())
                e = next(e for e in hb['entries'] if T.entry_base(e['name']).lower() == k)
                with open(live(src)[:-3] + 'bdt', 'rb') as fb:
                    fb.seek(e['off']); blob = fb.read(e['size'])
                arch_items[dst][k] = (e['name'], blob, dict(h=h['name'], kind='reuse', src=src))
            else:    # only in a loose multi-texture .tpf.dcx: re-wrap that texture canonically
                src = srcs[0]
                tx = next(t for t in S.tpf_read(S.maybe_dcx(open(live(src), 'rb').read())) if t['name'].lower() == k)
                blob = S.dcx_write(T.DCX_TEMPLATE, T.tpf_build(tx['name'], tx['dds'], tx['format']))
                arch_items[dst][k] = (tx['name'] + '.tpf.dcx', blob, dict(h=h['name'], kind='reuse-loose', src=src))
            return [dst], None
        packed, why = [], []
        for A in (homes or [sorted(bhds)[0]]):
            v = h['variants'].get(A)
            if v is not None:
                if v.get('skip'):
                    why.append('%s copy: %s' % (A, v.get('reason'))); continue
                key = (k, A)
                if key not in var_cache:
                    var_cache[key] = read_dds(v['file'], v.get('out_md5') or v.get('md5'), h['name'] + ' variant ' + A)
                dds, kind = var_cache[key], h['kind'] + '-variant'
            else:
                dds, kind = h['dds'], h['kind']
            arch_items[A][k] = (h['name'] + '.tpf.dcx', T.entry_blob(h['name'], dds),
                                dict(h=h['name'], kind=kind, dds_md5=md5(dds), normal_archive=A))
            packed.append(A)
        if not packed:
            return None, 'every normal copy this area sees has a skipped height (%s)' % '; '.join(why)
        return packed, None

    by_file = collections.defaultdict(list)
    for r in sel:
        h = height_for(r)
        if h is None:
            skipped.append((r['file'], r['mat'], 'no generated height for %s' % texs[r['normal'].lower()]['wanted_h'])); continue
        if h['kind'] == 'skip':
            skipped.append((r['file'], r['mat'], 'height skipped: %s' % h['reason'])); continue
        where, why = place(r, h)
        if where is None:
            skipped.append((r['file'], r['mat'], why)); continue
        by_file[r['file']].append((r, h, where))

    # ---- texture-run order: match a vanilla run of the target MTD where possible
    orders = vanilla_orders()
    slots = mtd_slots()

    def choose_order(m, target):
        run = [t['type'] for t in m['textures']]
        empty_extra = [t['type'] for t in m['textures'] if not t['path'] and t['type'] not in slots.get(target.lower(), set())
                       and t['type'] != 'g_Height']
        best = None
        for drop in ([], empty_extra) if empty_extra else ([],):
            base = [x for x in run if x not in drop]
            for at in range(len(base), -1, -1):        # end first: ties keep the plain append
                seq = base[:at] + ['g_Height'] + base[at:]
                n = orders.get(target.lower() + '|' + ','.join(seq), 0)
                if best is None or n > best[0]:
                    best = (n, list(drop), at, seq)
        return best

    # ---- FLVERs
    man_out = collections.OrderedDict()
    for rp, recs in sorted(by_file.items()):
        f = files[rp]
        raw_live = open(live(rp), 'rb').read()
        if md5(raw_live) != f['md5']:
            sys.exit('live file changed since census (re-run census): ' + rp)
        base = 'live'
        raw = raw_live
        if spec_state.get(rp) == 'installed':
            base = 'live (map_spec_swap installed)'
        if spec_state.get(rp) == 'pending' and a.stack_mapspec:
            if md5(raw_live) != spec[rp]['src_md5']:
                sys.exit('live %s is not map_spec_swap\'s build source' % rp)
            raw = open(os.path.join(SPEC_BUILD, rp), 'rb').read()
            if md5(raw) != spec[rp]['new_md5']:
                sys.exit('map_spec_swap build of %s changed since its build.json' % rp)
            base = 'mapspec'
        hdr, data = O.dcx_read(raw)
        doc = W.Doc(data)
        edits, mats = {}, []
        for r, h, where in recs:
            m = doc.mats[r['mat']]
            okm = {r['mtd'].lower()} | ({r['mapspec'].lower()} if r.get('mapspec') else set())
            if m['name'] != r['name'] or basename(m['mtd']).lower() not in okm:
                sys.exit('%s mat %d is %r %r, census says %r %r' % (rp, r['mat'], m['name'], basename(m['mtd']), r['name'], r['mtd']))
            bump = next((t['path'] for t in m['textures'] if t['type'] == 'g_Bumpmap' and t['path']), None)
            if bump is None or os.path.splitext(basename(bump))[0].lower() != r['normal'].lower():
                sys.exit('%s mat %d g_Bumpmap %r != census normal %s' % (rp, r['mat'], bump, r['normal']))
            if r['target'] == basename(m['mtd']):
                new_mtd = m['mtd']          # B/C buckets: already on the height MTD
            else:
                new_mtd = r['target_path']
            if basename(new_mtd) != r['target']:
                sys.exit('census target_path/target mismatch ' + rp)
            hp = W.height_path_like(bump, h['name'])
            e = dict(textures=[('g_Height', hp)])
            if new_mtd != m['mtd']:
                doc.set_mtd(r['mat'], new_mtd); e['mtd'] = new_mtd
            if any(t['type'] == 'g_Height' for t in m['textures']):
                how = doc.set_texture(r['mat'], 'g_Height', hp)    # fill the existing entry in place
                seq = [t['type'] for t in m['textures']]
                vc = orders.get(r['target'].lower() + '|' + ','.join(seq), 0)
            else:
                vc, drop, at, seq = choose_order(m, r['target'])
                for typ in drop:
                    doc.remove_texture(r['mat'], typ)
                how = doc.set_texture(r['mat'], 'g_Height', hp, at=at)
                if drop:
                    e['remove'] = drop
                e['at'] = at
            edits[r['mat']] = e
            mats.append(dict(mat=r['mat'], name=r['name'], bucket=r['bucket'], old_mtd=basename(m['mtd']) if 'mtd' not in e else r['mtd'],
                             new_mtd=r['target'], g_height=hp, how=how, h_kind=h['kind'], normal=r['normal'],
                             remove=e.get('remove', []), at=e.get('at'), run=seq, vanilla_run_count=vc, h_in=where))
        new_data = doc.emit()
        P = W.deep_compare(data, new_data, edits)
        if P:
            sys.exit('deep compare failed for %s: %s' % (rp, P[:5]))
        new = S.dcx_write(hdr, new_data)
        out = os.path.join(BUILD, rp)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, 'wb').write(new)
        man_out[rp] = dict(kind='flver', src_md5=md5(raw_live), new_md5=md5(new), src_size=len(raw_live), new_size=len(new),
                           base=base, base_md5=md5(raw), materials=mats, block=f['block'])

    # ---- archives
    for ar, items in sorted(arch_items.items()):
        if not items:
            continue
        h0 = open(live(ar), 'rb').read()
        bdt = live(ar)[:-3] + 'bdt'
        size0, m0 = os.path.getsize(bdt), md5f(bdt)
        lst = [(n, b) for n, b, _ in items.values()]
        h1, tail, rep = T.plan_add(h0, size0, lst, mode='add')
        ob = os.path.join(BUILD, ar)
        os.makedirs(os.path.dirname(ob), exist_ok=True)
        open(ob, 'wb').write(h1)
        T.write_bdt(bdt, ob[:-3] + 'bdt', tail)
        verb = [n for n, b, i in items.values() if i['kind'] == 'reuse']
        P = T.verify_add(h0, size0, m0, h1, ob[:-3] + 'bdt', lst, verbatim=verb)
        if P:
            sys.exit('archive verify failed %s: %s' % (ar, P))
        bdr = ar[:-3] + 'bdt'
        added = [dict(i, entry=n, size=len(b), md5=md5(b)) for n, b, i in items.values()]
        man_out[ar] = dict(kind='bhd', src_md5=md5(h0), new_md5=md5(h1), src_size=len(h0), new_size=len(h1), pair=bdr, added=added)
        man_out[bdr] = dict(kind='bdt', src_md5=m0, new_md5=md5f(ob[:-3] + 'bdt'), src_size=size0,
                            new_size=size0 + len(tail), pair=ar, appended=len(tail))
    meta = dict(date=datetime.datetime.now().isoformat(timespec='seconds'), dummy=bool(a.dummy), only=a.only,
                mapspec='stack' if a.stack_mapspec else 'exclude' if a.exclude_mapspec else 'none pending',
                mapspec_state=collections.Counter(spec_state.values()),
                buckets=sorted(buckets), census_md5=md5f(CENSUS), manifest_md5=md5f(MANIFEST) if os.path.exists(MANIFEST) and not a.dummy else None,
                heights={h['name']: dict(kind=h['kind'], md5=md5(h['dds']) if 'dds' in h else None) for h in hsrc.values()})
    os.makedirs(os.path.dirname(BUILD_JSON), exist_ok=True)
    json.dump(dict(meta=meta, files=man_out, skipped=skipped), open(BUILD_JSON, 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    nf = sum(1 for v in man_out.values() if v['kind'] == 'flver')
    nm = sum(len(v['materials']) for v in man_out.values() if v['kind'] == 'flver')
    print('built %d FLVERs / %d materials, %d archives (+%d textures), %d skipped%s -> %s' % (
        nf, nm, sum(1 for v in man_out.values() if v['kind'] == 'bhd'),
        sum(len(v['added']) for v in man_out.values() if v['kind'] == 'bhd'), len(skipped), ' [DUMMY heights]' if a.dummy else '', BUILD))
    for s in skipped[:10]:
        print('  skipped', s)


# ------------------------------------------------------------------ verify
def src_path(rp, v):
    p = live(rp)
    if os.path.exists(p) and md5f(p) == v['src_md5']:
        return p
    b = os.path.join(BACKUP, rp)
    if os.path.exists(b) and md5f(b) == v['src_md5']:
        return b  # installed: compare against the backup
    raise SystemExit('no source bytes for %s (live is neither the build source nor backed up)' % rp)


def verify(a=None):
    B = json.load(open(BUILD_JSON, encoding='utf-8'))
    F = B['files']
    C = json.load(open(CENSUS, encoding='utf-8'))
    loads = {f['file']: f['loads'] for f in C['files']}
    fails = 0
    nm = 0
    for rp, v in F.items():
        new = os.path.join(BUILD, rp)
        if md5f(new) != v['new_md5']:
            print('FAIL built md5', rp); fails += 1; continue
        if v['kind'] != 'flver':
            continue
        src = open(src_path(rp, v), 'rb').read()
        if v['base'] == 'mapspec':
            src = open(os.path.join(SPEC_BUILD, rp), 'rb').read()
            assert md5(src) == v['base_md5']
        h0, d0 = O.dcx_read(src)
        h1, d1 = O.dcx_read(open(new, 'rb').read())
        hh0, hh1 = bytearray(h0), bytearray(h1)
        hh0[0x1C:0x24] = hh1[0x1C:0x24] = b'\0' * 8
        if hh0 != hh1:
            print('FAIL DCX header', rp); fails += 1
        doc0 = W.Doc(d0)
        edits = {}
        for m in v['materials']:
            e = dict(textures=[('g_Height', m['g_height'])])
            if m.get('remove'):
                e['remove'] = m['remove']
            if m.get('at') is not None:
                e['at'] = m['at']
            if m['new_mtd'] != basename(doc0.mats[m['mat']]['mtd']):
                p = doc0.mats[m['mat']]['mtd']
                e['mtd'] = p[:max(p.rfind(S.SEP), p.rfind('/')) + 1] + m['new_mtd']
            edits[m['mat']] = e
            nm += 1
        P = W.deep_compare(d0, d1, edits)
        if P:
            print('FAIL', rp, P[:5]); fails += 1
    # archives
    for rp, v in F.items():
        if v['kind'] != 'bhd':
            continue
        h0 = open(src_path(rp, v), 'rb').read()
        bv = F[v['pair']]
        items = []
        hb = T.bhf3_parse(open(os.path.join(BUILD, rp), 'rb').read())
        for ad in v['added']:
            e = next(e for e in hb['entries'] if e['name'] == ad['entry'])
            with open(os.path.join(BUILD, v['pair']), 'rb') as f:
                f.seek(e['off']); blob = f.read(e['size'])
            if md5(blob) != ad['md5']:
                print('FAIL blob md5', rp, ad['entry']); fails += 1
            items.append((ad['entry'], blob))
        P = T.verify_add(h0, bv['src_size'], bv['src_md5'], open(os.path.join(BUILD, rp), 'rb').read(),
                         os.path.join(BUILD, v['pair']), items, verbatim=[x['entry'] for x in v['added'] if x['kind'] == 'reuse'])
        if P:
            print('FAIL archive', rp, P); fails += 1
        if B['meta']['dummy'] is False:
            for ad in v['added']:
                if ad['kind'] == 'dummy':
                    print('FAIL dummy texture in non-dummy build', ad); fails += 1
    # reachability: every g_Height of a patched material is in an archive its area loads
    names_in = {}

    def archive_names(ar):
        if ar not in names_in:
            p = os.path.join(BUILD, ar) if ar in F else live(ar)
            if ar.endswith('.tpfbhd'):
                names_in[ar] = {T.entry_base(e['name']).lower() for e in T.bhf3_parse(open(p, 'rb').read())['entries']}
            elif os.path.exists(p):
                names_in[ar] = {t['name'].lower() for t in S.tpf_read(S.maybe_dcx(open(p, 'rb').read()))}
            else:
                names_in[ar] = set()
        return names_in[ar]
    unreach = 0
    for rp, v in F.items():
        if v['kind'] != 'flver':
            continue
        for m in v['materials']:
            hn = os.path.splitext(basename(m['g_height']))[0].lower()
            if not any(hn in archive_names(ar) for ar in loads[rp]):
                print('FAIL unreachable', rp, m['mat'], hn); unreach += 1
    fails += unreach
    print('verified %d FLVERs / %d materials, %d archives; unreachable heights %d; dummy build: %s' % (
        sum(1 for v in F.values() if v['kind'] == 'flver'), nm, sum(1 for v in F.values() if v['kind'] == 'bhd'),
        unreach, B['meta']['dummy']))
    print('VERIFY', 'OK' if not fails else 'FAILED (%d)' % fails)
    return fails == 0


# ------------------------------------------------------------------ backup / install / restore / status
def backup(a=None):
    F = json.load(open(BUILD_JSON, encoding='utf-8'))['files']
    mp = os.path.join(BACKUP, 'manifest.json')
    bm = json.load(open(mp)) if os.path.exists(mp) else {}
    for rp, v in sorted(F.items()):
        dst = os.path.join(BACKUP, rp)
        if os.path.exists(dst):
            if md5f(dst) != v['src_md5']:
                sys.exit('existing backup differs from build source: ' + rp)
        else:
            if md5f(live(rp)) != v['src_md5']:
                sys.exit('live file is not the build source: ' + rp)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(live(rp), dst)
            if md5f(dst) != v['src_md5']:
                sys.exit('backup copy md5 mismatch: ' + rp)
        bm[rp] = dict(orig_md5=v['src_md5'], patched_md5=v['new_md5'], kind=v['kind'])
    json.dump(bm, open(mp, 'w'), indent=1)
    print('backed up', len(F), 'files ->', BACKUP)


def install(a=None):
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    B = json.load(open(BUILD_JSON, encoding='utf-8'))
    if B['meta']['dummy']:
        sys.exit('this is a --dummy build (flat stand-in heights): install refused')
    F = B['files']
    mp = os.path.join(BACKUP, 'manifest.json')
    if not os.path.exists(mp):
        sys.exit('no backup (run backup)')
    bm = json.load(open(mp))
    todo = []
    for rp, v in sorted(F.items(), key=lambda kv: (ORDER[kv[1]['kind']], kv[0])):
        if rp not in bm or md5f(os.path.join(BACKUP, rp)) != v['src_md5']:
            sys.exit('no matching backup for ' + rp + ' (run backup)')
        h = md5f(live(rp))
        if h == v['new_md5']:
            continue
        if h != v['src_md5']:
            sys.exit('live file changed since build (re-run census/build/verify/backup): ' + rp)
        todo.append(rp)
    for rp in todo:   # BDTs (append-only supersets) first, then BHDs, then FLVERs
        shutil.copyfile(os.path.join(BUILD, rp), live(rp))
        if md5f(live(rp)) != F[rp]['new_md5']:
            sys.exit('copy md5 mismatch after install: ' + rp)
    print('installed', len(todo), 'files (', len(F), 'in build )')


def restore(a=None):
    if O.game_running():
        sys.exit('DarkSoulsRemastered.exe is running: close the game first')
    force = bool(a and a.force)
    bm = json.load(open(os.path.join(BACKUP, 'manifest.json')))
    n = 0
    for rp, v in sorted(bm.items(), key=lambda kv: (-ORDER[kv[1].get('kind', 'flver')], kv[0])):
        p = live(rp)
        h = md5f(p) if os.path.exists(p) else None
        if h == v['orig_md5']:
            continue
        if h != v['patched_md5'] and not force:
            print('SKIP (live is neither original nor patched; --force to overwrite):', rp); continue
        shutil.copyfile(os.path.join(BACKUP, rp), p)
        if md5f(p) != v['orig_md5']:
            sys.exit('restore md5 mismatch: ' + rp)
        n += 1
    print('restored', n, 'files')


def status(a=None):
    B = json.load(open(BUILD_JSON, encoding='utf-8'))
    c = collections.Counter()
    for rp, v in sorted(B['files'].items()):
        h = md5f(live(rp))
        s = 'original' if h == v['src_md5'] else 'patched' if h == v['new_md5'] else 'OTHER'
        c[(v['kind'], s)] += 1
        if s == 'OTHER':
            print('  OTHER', rp)
    print('dummy build' if B['meta']['dummy'] else 'build', B['meta']['date'], dict(c))


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('stage', choices=['build', 'verify', 'backup', 'install', 'restore', 'status'])
    ap.add_argument('--only')
    ap.add_argument('--dummy', action='store_true')
    ap.add_argument('--exclude-mapspec', action='store_true')
    ap.add_argument('--stack-mapspec', action='store_true')
    ap.add_argument('--buckets', default='A,B')
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--allow-flat', action='store_true', help='reuse existing _h the census marks reuse?flat')
    ap.add_argument('--manifest', help='generator manifest (default work/mapheight/heights/manifest.json)')
    ap.add_argument('--build-dir', help='write build + build.json elsewhere (tests); stages read it back')
    a = ap.parse_args()
    if a.manifest:
        MANIFEST = os.path.abspath(a.manifest); HEIGHTS = os.path.dirname(MANIFEST)
    if a.build_dir:
        BUILD = os.path.join(os.path.abspath(a.build_dir), 'build'); BUILD_JSON = os.path.join(os.path.abspath(a.build_dir), 'build.json')
    if a.exclude_mapspec and a.stack_mapspec:
        sys.exit('--exclude-mapspec and --stack-mapspec are exclusive')
    r = {'build': build, 'verify': verify, 'backup': backup, 'install': install, 'restore': restore, 'status': status}[a.stage](a)
    if a.stage == 'verify' and r is False:
        sys.exit(1)
