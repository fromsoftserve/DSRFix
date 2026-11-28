"""Build the drop-in release zip straight from the live game root (no staging copy).

    py -3 build_release_zip.py --rc4 <RC4 download folder> [--cache hashcache.json] [--out <zip>] [--verify-only]

Classification (same method as the 2026-11-22 payload, PAYLOAD-REPORT.md):
  * files whose mtime is in the Steam install window (2026-11-18 02:00-02:30) are vanilla and not shipped;
  * every other game file is a candidate; junk (WitchyBND unpacked folders, xml, backups, logs, loose
    uncompressed duplicates, "- Copy" files) is excluded;
  * a candidate byte-identical to a vanilla reference (rc4_backup/, metal_roughness_patch/original/) is excluded;
    everything else ships with the exact current bytes;
  * the RC4 download is only used to label the category (rc4 = RC4 bytes unchanged, mod = anything else).
The game root is only read. Entry paths are game-root relative, forward slashes, no wrapper folder.
"""
import argparse, collections, datetime, hashlib, io, json, os, re, sys, time, zipfile

G = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
M = os.path.join(G, 'dsrr shader mod')
HERE = os.path.dirname(os.path.abspath(__file__))
RB = os.path.join(M, 'rc4_backup')
OR = os.path.join(M, 'metal_roughness_patch', 'original')
REDIST = r'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\v143\vc_redist.x64.exe'
README = os.path.join(HERE, 'README.txt')
EXTRA_DIR = '_DSRR_README_and_Redist'
SKIP_TOP = {'dlaa-native', 'dsrr shader mod', 'reremastered mod'}
VAN_LO = datetime.datetime(2026, 11, 18, 2, 0).timestamp()
VAN_HI = datetime.datetime(2026, 11, 18, 2, 30).timestamp()
LOADER = {'d3d11.dll', 'dxgi.dll'}
MOD_DLL = 'dsrfix.dll'
VANILLA_BIN = {'darksoulsremastered.exe', 'steam_api64.dll', 'fmod_event64.dll', 'fmod_event_net64.dll',
               'fmodex64.dll', 'binkw64.dll', 'xinput1_3.dll'}
# dsrfix.ini = core settings; dsr_dlaa.ini is the retired pre-rename file (only read once to migrate), never shipped.
INI_RE = re.compile(r'dsrfix\.ini|dsr_(?!dlaa\.ini)[a-z0-9_]+\.ini', re.I)
UNPACK = re.compile(r'-(tpfbhd|tpf|tpf-dcx|objbnd-dcx|partsbnd-dcx|chrbnd-dcx|bnd|dcx)$', re.I)
GAME_EXT = re.compile(r'\.(dcx|chrtpfbdt|chrtpfbhd|tpfbdt|tpfbhd|hkxbdt|hkxbhd|msb|nvm|mcp|mcg|btab|btl|breakobj|'
                      r'luabnd|emevd|ffxbnd|fmg|tpf|flver)$', re.I)
JUNK = re.compile(r'(\.bak|\.pre_|\.orig$|\.old$|\.log$|\.csv$|\.xml$| - copy|\.partsbnd$|\.flver$)', re.I)
STORE_EXT = re.compile(r'\.(dcx|bdt|bhd|tpfbdt|tpfbhd|chrtpfbdt|chrtpfbhd|hkxbdt|hkxbhd|tpf|msb|exe)$', re.I)

# Release edits to the live inis: pure logging/debug state only. (file, key, live value, release value).
INI_EDITS = {'dsr_pointshadow.ini': [('PointShadow', 'LogEvery', '600', '0')]}
# Keys added: (file, section, comment, key, value). Section must not already contain the key.
INI_ADDS = {'dsr_vol.ini': [('Vol', '; Release default: no periodic recon bursts in dsrfix.log '
                             '(startup / scene-change bursts still run).', 'PeriodFrames', '0')]}

cache = {}

def sha_file(p):
    st = os.stat(p)
    k = '%s|%d|%d' % (p, st.st_size, int(st.st_mtime))
    if k in cache:
        return cache[k]
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 22), b''):
            h.update(b)
    cache[k] = h.hexdigest()
    return cache[k]

def sha_fresh(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 22), b''):
            h.update(b)
    return h.hexdigest()

def scan():
    rows = []
    for r, ds, fs in os.walk(G):
        if os.path.normcase(r) == os.path.normcase(G):
            ds[:] = [d for d in ds if d not in SKIP_TOP]
        for f in fs:
            p = os.path.join(r, f)
            st = os.stat(p)
            rows.append((os.path.relpath(p, G).replace(os.sep, '/'), st.st_size, st.st_mtime))
    return rows

def refs(rel):
    out = []
    a = os.path.join(RB, rel)
    if os.path.isfile(a):
        out.append(a)
    if rel.startswith('parts/'):
        b = os.path.join(OR, 'parts', rel.split('/')[-1])
        if os.path.isfile(b):
            out.append(b)
    if rel == 'shader/FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx':
        out.append(os.path.join(OR, 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'))
    if rel == 'mtd/Mtd.mtdbnd.dcx':
        out.append(os.path.join(OR, 'Mtd.mtdbnd.dcx'))
    return out

def classify(rows, rc4dir):
    newfiles = set(x.replace('\\', '/') for x in json.load(open(os.path.join(RB, '_new_files.json'))))
    ship, excl = [], collections.Counter()
    for p, size, mt in rows:
        if VAN_LO <= mt < VAN_HI:
            continue
        segs = p.split('/')
        low = p.lower()
        if len(segs) == 1:
            if INI_RE.fullmatch(p):
                ship.append({'path': p, 'src': 'ini'})
            elif low == MOD_DLL:
                ship.append({'path': p, 'src': 'mod'})
            elif low in LOADER:
                ship.append({'path': p, 'src': 'loader'})
            else:
                excl['root junk (log/dump/backup)'] += 1
            continue
        if any(UNPACK.search(s) for s in segs[:-1]):
            excl['WitchyBND unpacked folder'] += 1; continue
        if JUNK.search(low):
            excl['backup / xml / loose duplicate'] += 1; continue
        if not GAME_EXT.search(low):
            sys.exit('unclassified file (unusual extension): ' + p)
        h = sha_file(os.path.join(G, p))
        rf = refs(p)
        if any(os.path.getsize(a) == size and sha_file(a) == h for a in rf):
            excl['identical to vanilla reference'] += 1; continue
        e = {'path': p, 'sha256_scan': h}
        if not rf and p not in newfiles:
            e['noVanillaReference'] = True
        a = os.path.join(rc4dir, p)
        if not os.path.isfile(a):
            e['rc4Status'] = 'not-in-rc4'
        elif os.path.getsize(a) == size and sha_file(a) == h:
            e['rc4Status'] = 'rc4-bytes'
        else:
            e['rc4Status'] = 'modified-after-rc4'
        e['src'] = 'rc4' if e['rc4Status'] == 'rc4-bytes' else 'mod'
        ship.append(e)
    return ship, excl

def edit_ini(name, b):
    nl = '\r\n' if b'\r\n' in b else '\n'
    lines = b.decode('utf-8').split(nl)
    changes = []
    def section_of(i):
        for j in range(i, -1, -1):
            s = lines[j].strip()
            if s.startswith('[') and s.endswith(']'):
                return s[1:-1]
        return None
    def keyidx(key, sec):
        return [i for i, l in enumerate(lines) if not l.lstrip().startswith(';') and '=' in l
                and l.split('=')[0].strip().lower() == key.lower() and (section_of(i) or '').lower() == sec.lower()]
    for sec, key, live, rel in INI_EDITS.get(name, []):
        hits = keyidx(key, sec)
        assert len(hits) == 1, (name, key, hits)
        cur = lines[hits[0]].split('=', 1)[1].strip()
        assert cur == live, (name, key, cur)
        lines[hits[0]] = key + '=' + rel
        changes.append({'file': name, 'section': sec, 'key': key, 'live': live, 'release': rel})
    for sec, comment, key, rel in INI_ADDS.get(name, []):
        assert not keyidx(key, sec), (name, key)
        secs = [i for i, l in enumerate(lines) if l.strip().lower() == '[%s]' % sec.lower()]
        assert len(secs) == 1, (name, sec)
        end = next((i for i in range(secs[0] + 1, len(lines)) if lines[i].strip().startswith('[')), len(lines))
        while end > secs[0] + 1 and lines[end - 1].strip() == '':
            end -= 1
        lines[end:end] = [comment, key + '=' + rel]
        changes.append({'file': name, 'section': sec, 'key': key, 'live': None, 'release': rel})
    return nl.join(lines).encode('utf-8'), changes

def zinfo(name, mtime, compress):
    t = time.localtime(max(mtime, 315532800 + 86400))
    zi = zipfile.ZipInfo(name, date_time=t[:6])
    zi.compress_type = compress
    if compress == zipfile.ZIP_DEFLATED:
        zi._compresslevel = 6
        zi.compress_level = 6
    zi.external_attr = 0o100644 << 16
    return zi

def build(ship, out):
    entries, ini_changes = [], []
    tmp = out + '.part'
    with zipfile.ZipFile(tmp, 'w', allowZip64=True) as zf:
        items = sorted(ship, key=lambda e: e['path'].lower())
        items += [{'path': EXTRA_DIR + '/README.txt', 'src': 'readme', 'from': README},
                  {'path': EXTRA_DIR + '/vc_redist.x64.exe', 'src': 'readme', 'from': REDIST}]
        for n, e in enumerate(items):
            src = e.get('from') or os.path.join(G, e['path'].replace('/', os.sep))
            st = os.stat(src)
            comp = zipfile.ZIP_STORED if STORE_EXT.search(e['path']) else zipfile.ZIP_DEFLATED
            zi = zinfo(e['path'], st.st_mtime, comp)
            rec = {'path': e['path'], 'category': e['src']}
            for k in ('rc4Status', 'noVanillaReference'):
                if k in e:
                    rec[k] = e[k]
            if e['src'] == 'ini':
                live = open(src, 'rb').read()
                data, ch = edit_ini(e['path'], live)
                if not ch:
                    data = live
                else:
                    ini_changes += ch
                    rec['editedFromLive'] = True
                    rec['liveSha256'] = hashlib.sha256(live).hexdigest()
                zf.writestr(zi, data)
                rec['size'] = len(data); rec['sha256'] = hashlib.sha256(data).hexdigest()
            elif e['path'].endswith('README.txt'):
                data = open(src, 'rb').read().replace(b'\r\n', b'\n').replace(b'\n', b'\r\n')
                zf.writestr(zi, data)
                rec['size'] = len(data); rec['sha256'] = hashlib.sha256(data).hexdigest()
            else:
                h = hashlib.sha256(); size = 0
                with open(src, 'rb') as f, zf.open(zi, 'w', force_zip64=st.st_size > (1 << 31) - (1 << 24)) as w:
                    for b in iter(lambda: f.read(1 << 22), b''):
                        h.update(b); w.write(b); size += len(b)
                rec['size'] = size; rec['sha256'] = h.hexdigest()
                if 'sha256_scan' in e and e['sha256_scan'] != rec['sha256']:
                    sys.exit('file changed between scan and build: ' + e['path'])
            entries.append(rec)
            if n % 250 == 0:
                print('  %d/%d %s' % (n, len(items), e['path']), flush=True)
    os.replace(tmp, out)
    return entries, ini_changes

def verify(out, manifest):
    ents = {e['path']: e for e in manifest['entries']}
    errs = []
    names = []
    with zipfile.ZipFile(out) as zf:
        infos = zf.infolist()
        names = [i.filename for i in infos]
        low = collections.Counter(n.lower() for n in names)
        dup = [n for n, c in low.items() if c > 1]
        if dup: errs.append('duplicate paths: %r' % dup[:10])
        for n in names:
            if n.startswith('/') or '\\' in n or ':' in n or '..' in n.split('/') or n.endswith('/'):
                errs.append('bad path ' + n)
            base = n.split('/')[-1].lower()
            top = n.split('/')[0]
            if (top in SKIP_TOP or base in VANILLA_BIN or JUNK.search(n.lower()) and not n.startswith(EXTRA_DIR)
                    or any(UNPACK.search(s) for s in n.split('/')[:-1])):
                errs.append('excluded item slipped in: ' + n)
        if set(names) != set(ents):
            errs.append('zip/manifest mismatch: %r' % sorted(set(names) ^ set(ents))[:10])
        print('CRC + content check of %d entries...' % len(infos), flush=True)
        for k, i in enumerate(infos):
            h = hashlib.sha256()
            with zf.open(i) as r:   # zipfile raises BadZipFile on a CRC mismatch at EOF
                for b in iter(lambda: r.read(1 << 22), b''):
                    h.update(b)
            e = ents[i.filename]
            if h.hexdigest() != e['sha256'] or i.file_size != e['size']:
                errs.append('zip content != manifest: ' + i.filename)
            if e['category'] == 'readme':
                ref = None
            else:
                ref = sha_fresh(os.path.join(G, i.filename.replace('/', os.sep)))
            if ref is not None:
                want = e.get('liveSha256', e['sha256'])
                if ref != want:
                    errs.append('game root differs from shipped bytes: ' + i.filename)
            if k % 500 == 0:
                print('  %d/%d' % (k, len(infos)), flush=True)
    return errs

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rc4', required=True, help='RC4 download folder (category labels only)')
    ap.add_argument('--cache', default=None)
    ap.add_argument('--out', default=os.path.join(M, 'release', 'DSRR-2026-11-22.zip'))
    ap.add_argument('--verify-only', action='store_true')
    a = ap.parse_args()
    global cache
    if a.cache and os.path.exists(a.cache):
        cache = json.load(open(a.cache))
    mpath = os.path.splitext(a.out)[0] + '.manifest.json'
    if not a.verify_only:
        print('scanning...', flush=True)
        rows = scan()
        ship, excl = classify(rows, a.rc4)
        if a.cache:
            json.dump(cache, open(a.cache, 'w'))
        print('excluded:', dict(excl))
        print('building %s ...' % a.out, flush=True)
        entries, ini_changes = build(ship, a.out)
        cats = collections.Counter(); sizes = collections.Counter()
        for e in entries:
            cats[e['category']] += 1; sizes[e['category']] += e['size']
        manifest = {'name': 'DSRR drop-in build', 'build': '2026-11-22',
                    'layout': 'entry paths are relative to the folder containing DarkSoulsRemastered.exe',
                    'gameExeSha256': sha_fresh(os.path.join(G, 'DarkSoulsRemastered.exe')),
                    'totals': {'files': len(entries), 'bytes': sum(sizes.values())},
                    'categories': {k: {'files': cats[k], 'bytes': sizes[k]} for k in sorted(cats)},
                    'iniChangesFromLive': ini_changes, 'entries': entries}
        json.dump(manifest, open(mpath, 'w', newline='\n'), indent=1)
    manifest = json.load(open(mpath))
    errs = verify(a.out, manifest)
    t = manifest['totals']
    print('files %d, uncompressed %.3f GB, zip %.3f GB' % (t['files'], t['bytes'] / 2**30, os.path.getsize(a.out) / 2**30))
    for k, v in manifest['categories'].items():
        print('  %-7s %5d files %8.1f MB' % (k, v['files'], v['bytes'] / 2**20))
    print('ini changes:', manifest['iniChangesFromLive'])
    print('VERIFY:', 'OK' if not errs else '%d ERRORS' % len(errs))
    for e in errs[:50]:
        print('  ', e)
    sys.exit(1 if errs else 0)

if __name__ == '__main__':
    main()
