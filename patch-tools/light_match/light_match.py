"""Character light match: give every collision its own character LightBank row that copies the map-piece row
of its area, so the player / enemies / objects standing on it get the same light as the map around them.

How it works
- Characters, enemies and objects take their LightBank row from the collision they stand on (MSB Collision part,
  light byte). Map pieces take theirs from their own MSB part.
- Per collision: vote the light rows of the map pieces whose DrawGroups overlap the collision's DispGroups (the
  pieces drawn while standing on it). The winner is the collision's "area" map row.
- Per (bank, original character row, map row): append a clone row to the bank = the map row's values, except the
  three directional lights (only the character shaders read them; map rows leave them at defaults), which stay
  as the original character row's. The collision's light byte is re-pointed at the clone.
- Every LightBank file of the area gets the same clone ids (m.._LightBank and s.._LightBank). Where the map row
  there is unnamed (an unauthored filler row, e.g. s15_1 row 23), the clone copies the original character row
  unchanged, so that bank behaves as before.
- Clone ids are appended after the bank's last row (ids stay contiguous). New rows are named "LM c<chr> m<map>".

usage: py -3 -I light_match.py <game root> plan|build|install|restore
  plan     report only (light_match_report.csv / .md next to this script)
  build    plan + write the patched files to staged/
  install  copy staged/ over the game (backs up the originals to backup/ first, once); game must be closed
  restore  copy backup/ back
"""
import sys, os, glob, struct, shutil, collections, csv
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
sys.path.insert(0, os.path.join(HERE, '..', 'drawparam_compare'))
from msb1 import Msb1
import souls_io as S
import paramlib

DIR_FIELDS = [f'{k}_{i}' for i in range(3) for k in ('degRotX', 'degRotY', 'colR', 'colG', 'colB', 'colA')]
AMBIGUOUS = 0.60  # winner share below this is flagged in the report


def bank_prefix(mapname):
    aa, bb = mapname[1:3], int(mapname[4:6])
    # m15_01 (Anor Londo) reads m15_LightBank too, not m15_1_ (lightbank-editor-findings.md; fixed by al_bank_fix.py)
    return 'a%s' % aa, '%s_' % aa


# ------------------------------------------------------------------ PARAM rows
def parse_param(d):
    n = struct.unpack_from('<H', d, 0xA)[0]
    rows = []
    for i in range(n):
        rid, do, no = struct.unpack_from('<III', d, 0x30 + 12 * i)
        rows.append(rid)
    rsz = (struct.unpack_from('<III', d, 0x30 + 12)[1] - struct.unpack_from('<III', d, 0x30)[1]) if n > 1 else None
    return n, rsz


def param_rows(d):
    """-> list of (id, data bytes, name bytes)"""
    n, rsz = parse_param(d)
    out = []
    for i in range(n):
        rid, do, no = struct.unpack_from('<III', d, 0x30 + 12 * i)
        name = d[no:d.index(b'\0', no)] if no and no < len(d) else b''
        out.append((rid, bytes(d[do:do + rsz]), name))
    return out, rsz


def param_write(orig, rows):
    """Rebuild a PARAM with `rows` [(id, data, name)] keeping the original header (row count / offsets fixed)."""
    rows = sorted(rows, key=lambda r: r[0])
    n = len(rows)
    data_start = 0x30 + 12 * n
    rsz = len(rows[0][1])
    names_start = data_start + rsz * n
    out = bytearray(orig[:0x30])
    struct.pack_into('<I', out, 0, names_start)
    struct.pack_into('<H', out, 4, data_start & 0xFFFF)
    struct.pack_into('<H', out, 0xA, n)
    table = bytearray(); blob = bytearray(); names = bytearray()
    for i, (rid, dat, nm) in enumerate(rows):
        table += struct.pack('<III', rid, data_start + rsz * i, names_start + len(names))
        blob += dat
        names += nm + b'\0'
    return bytes(out + table + blob + names)


# ------------------------------------------------------------------ plan
def plan(root):
    mdir = os.path.join(root, 'map', 'MapStudio')
    msbs = {}
    per_col = []           # rows for the report
    keys = collections.defaultdict(set)   # (area, prefix) -> {(chr, map)}
    for f in sorted(glob.glob(os.path.join(mdir, 'm1*.msb'))):
        n = os.path.basename(f)[:-4]
        raw = open(f, 'rb').read()
        m = Msb1(raw)
        msbs[n] = (f, raw, m)
        area, pre = bank_prefix(n)
        mp = [p for p in m.parts if p['type'] == 'MapPiece' and p['light'] != 255]
        for c in m.parts:
            if c['type'] != 'Collision' or c['light'] == 255:
                continue
            v = collections.Counter()
            for p in mp:
                if any(a & b for a, b in zip(c['disp'], p['draw'])):
                    v[p['light']] += 1
            tot = sum(v.values())
            win, share = (v.most_common(1)[0][0], v.most_common(1)[0][1] / tot) if tot else (None, 0.0)
            per_col.append(dict(msb=n, area=area, prefix=pre, collision=c['name'], chr=c['light'], map=win,
                                share=share, votes=' '.join('%d:%d' % kv for kv in v.most_common(5)), part=c))
            if win is not None:
                keys[(area, pre)].add((c['light'], win))
    return msbs, per_col, keys


def build(root, write):
    msbs, per_col, keys = plan(root)
    pdir = os.path.join(root, 'param', 'DrawParam')
    staged = os.path.join(HERE, 'staged')
    clone_id = {}          # (area, prefix, chr, map) -> new id
    bank_log = []
    bundles = {}
    for (area, pre), pairs in sorted(keys.items()):
        bpath = os.path.join(pdir, area + '_DrawParam.parambnd.dcx')
        if area not in bundles:
            raw = open(bpath, 'rb').read()
            hdr, bnd = S.dcx_read(raw)
            bundles[area] = dict(path=bpath, hdr=hdr, bnd=bnd, ents=S.bnd3_read(bnd), replace={})
        B = bundles[area]
        # every LightBank file of this map prefix: m<pre>LightBank, s<pre>LightBank
        files = [(i, e) for i, e in enumerate(B['ents'])
                 if e['name'].split(S.SEP)[-1] in ('m%sLightBank.param' % pre, 's%sLightBank.param' % pre)]
        assert files, (area, pre)
        base_n = None
        for i, e in files:
            rows, rsz = param_rows(B['replace'].get(i, e['data']))
            n = max(r[0] for r in rows) + 1
            base_n = n if base_n is None else max(base_n, n)
        ordered = sorted(pairs)
        for k, (c, mrow) in enumerate(ordered):
            clone_id[(area, pre, c, mrow)] = base_n + k
        assert base_n + len(ordered) <= 254, (area, pre, base_n, len(ordered))
        fields, _ = paramlib.load_def('dsr', 'LightBank')
        for i, e in files:
            fname = e['name'].split(S.SEP)[-1]
            data = B['replace'].get(i, e['data'])
            rows, rsz = param_rows(data)
            by_id = {r[0]: r for r in rows}
            new = list(rows)
            for (c, mrow) in ordered:
                cid = clone_id[(area, pre, c, mrow)]
                crow, mr = by_id.get(c), by_id.get(mrow)
                if crow is None:
                    # the original row is missing in this bank too: leave the clone missing (same behaviour)
                    bank_log.append((fname, cid, c, mrow, 'skipped (chr row missing in this bank)'))
                    continue
                # m banks: the map row is what the map pieces render with, so always copy it. s banks: an unnamed
                # row there is unauthored filler (s15_1 row 23: hemi a0), keep the character row.
                if mr is None or (fname.startswith('s') and mr[2] == b''):
                    dat = crow[1]; how = 'copy of chr row (map row %s)' % ('missing' if mr is None else 'unnamed')
                else:
                    dat = bytearray(mr[1])
                    for (fn, ty, o, cnt, bit, bw) in fields:
                        if fn in DIR_FIELDS:
                            sz = struct.calcsize(paramlib.TY[ty]) * cnt
                            dat[o:o + sz] = crow[1][o:o + sz]
                    dat = bytes(dat); how = 'map row + chr dir lights'
                new.append((cid, dat, ('LM c%d m%d' % (c, mrow)).encode()))
                bank_log.append((fname, cid, c, mrow, how))
            B['replace'][i] = param_write(data, new)
    # MSB patches
    msb_out = {}
    for r in per_col:
        if r['map'] is None:
            r['new'] = r['chr']; continue
        r['new'] = clone_id[(r['area'], r['prefix'], r['chr'], r['map'])]
        f, raw, m = msbs[r['msb']]
        b = msb_out.setdefault(r['msb'], bytearray(raw))
        assert b[r['part']['_flags']] == r['chr']
        b[r['part']['_flags']] = r['new']
    report(per_col, bank_log)
    if write:
        os.makedirs(os.path.join(staged, 'param', 'DrawParam'), exist_ok=True)
        os.makedirs(os.path.join(staged, 'map', 'MapStudio'), exist_ok=True)
        for area, B in bundles.items():
            nb = S.bnd3_rebuild(B['bnd'], B['replace'])
            # verify round trip
            for i, e in enumerate(S.bnd3_read(nb)):
                assert e['data'] == B['replace'].get(i, B['ents'][i]['data'])
            open(os.path.join(staged, 'param', 'DrawParam', os.path.basename(B['path'])), 'wb').write(
                S.dcx_write(B['hdr'], nb))
        for n, b in msb_out.items():
            chk = Msb1(bytes(b))
            assert len(chk.parts) == len(msbs[n][2].parts)
            open(os.path.join(staged, 'map', 'MapStudio', n + '.msb'), 'wb').write(bytes(b))
        print('staged:', len(bundles), 'DrawParam bundles,', len(msb_out), 'MSBs ->', staged)


def report(per_col, bank_log):
    with open(os.path.join(HERE, 'light_match_report.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh)
        w.writerow(['msb', 'collision', 'chr_row', 'map_row', 'share', 'new_row', 'votes'])
        for r in per_col:
            w.writerow([r['msb'], r['collision'], r['chr'], r['map'], '%.2f' % r['share'], r.get('new'), r['votes']])
    amb = [r for r in per_col if r['map'] is not None and r['share'] < AMBIGUOUS]
    none = [r for r in per_col if r['map'] is None]
    with open(os.path.join(HERE, 'light_match_report.md'), 'w', encoding='utf-8') as fh:
        fh.write('# Light match report\n\n%d collisions, %d re-pointed, %d without map pieces in their groups '
                 '(unchanged), %d ambiguous (winner < %d%%).\n\n' % (len(per_col), len(per_col) - len(none),
                 len(none), len(amb), AMBIGUOUS * 100))
        fh.write('## Clone rows\n\n| bank | new id | chr row | map row | built as |\n|---|---|---|---|---|\n')
        for b in bank_log:
            fh.write('| %s | %d | %d | %d | %s |\n' % b)
        fh.write('\n## Ambiguous collisions\n\n| msb | collision | chr | winner | share | votes |\n|---|---|---|---|---|---|\n')
        for r in amb:
            fh.write('| %s | %s | %d | %d | %.0f%% | %s |\n' % (r['msb'], r['collision'], r['chr'], r['map'],
                     100 * r['share'], r['votes']))
    print('%d collisions, %d re-pointed, %d unchanged, %d ambiguous; %d clone rows' % (
        len(per_col), len(per_col) - len(none), len(none), len(amb), len(bank_log)))


def install(root):
    staged = os.path.join(HERE, 'staged'); bk = os.path.join(HERE, 'backup')
    for dp, _, fs in os.walk(staged):
        for f in fs:
            rel = os.path.relpath(os.path.join(dp, f), staged)
            dst = os.path.join(root, rel); b = os.path.join(bk, rel)
            if not os.path.exists(b):
                os.makedirs(os.path.dirname(b), exist_ok=True); shutil.copy2(dst, b)
            shutil.copy2(os.path.join(dp, f), dst); print('installed', rel)


def restore(root):
    bk = os.path.join(HERE, 'backup')
    for dp, _, fs in os.walk(bk):
        for f in fs:
            rel = os.path.relpath(os.path.join(dp, f), bk)
            shutil.copy2(os.path.join(dp, f), os.path.join(root, rel)); print('restored', rel)


if __name__ == '__main__':
    root, cmd = sys.argv[1], sys.argv[2]
    if cmd == 'plan':
        msbs, per_col, keys = plan(root)
        for r in per_col: r['new'] = None
        report(per_col, [])
    elif cmd == 'build':
        build(root, True)
    elif cmd == 'install':
        install(root)
    elif cmd == 'restore':
        restore(root)
