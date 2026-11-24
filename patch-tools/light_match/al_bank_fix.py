"""Anor Londo light-match fix (2026-11-23).

light_match.py's bank_prefix sent m15_01 (Anor Londo) to the m15_1_ / s15_1_ LightBanks, but the game reads
m15_LightBank there (lightbank-editor-findings.md: an all-row edit of m15_ changed the frame, m15_1_ / s15_1_ did
nothing). So the 85 re-pointed Anor Londo collisions (rows 66-74) read unrelated m15_ rows: 66-71 other "B1 outdoor"
copies, 72-74 Sen's Fortress clones (the O&S arena, map row 23, got 72 = "LM c10 m0").

This does what light_match.py meant, in the right banks, touching only Anor Londo:
- per (original character row, map row) pair of the m15_01 collisions (from light_match_report.csv), append a clone
  row to m15_LightBank and s15_LightBank (ids after the larger of their last ids) = the map row with the character
  row's three directional lights, built from the same bank (s bank: unnamed map row -> copy of the character row);
- re-point those collisions in m15_01_00_00.msb (current byte must equal the report's new_row).
The m15_1_ clones stay (unused). Sen's Fortress (m15_00) clones 72-78 are untouched.

  py -3 -I al_bank_fix.py build             write al_fix/staged/ and report
  py -3 -I al_bank_fix.py install           back up the two live files to al_fix/backup/ (once) and install; game closed
  py -3 -I al_bank_fix.py restore           put the backups back
"""
import sys, os, csv, struct, shutil, hashlib, subprocess
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import light_match as LM
from light_match import S, paramlib, Msb1, param_rows, param_write, DIR_FIELDS

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
BUNDLE = os.path.join(GAME, 'param', 'DrawParam', 'a15_DrawParam.parambnd.dcx')
MSB = os.path.join(GAME, 'map', 'MapStudio', 'm15_01_00_00.msb')
EXPECT = {BUNDLE: '057544c6', MSB: 'f36926cb'}   # light_match install (memory char-light-match)
OUT = os.path.join(HERE, 'al_fix')
BANKS = ('m15_LightBank.param', 's15_LightBank.param')
# collision -> map row, overriding light_match's vote. h0022B1_0000 is the O&S boss parts' assigned collision
# (Enemy CollisionPartIndex 542; also c2360 x2, disp group 22): 45% vote picked outdoor row 20, so the bosses were
# lit half as bright as the arena floor h0031B1_0001 (row 23) the player stands on. Vanilla gave both chr row 33.
MAP_ROW_OVERRIDE = {'h0022B1_0000': 23}
# Character cubemap balance (user 2026-11-23): PTDE Anor Londo character light had env diffuse = env spec (150/150);
# DSR / the map rows are 300/150. Clone rows get envSpc_colA raised to envDif_colA (spec 150 -> 300), diffuse kept.
SPEC_MATCH = False  # superseded by PTDE_STRICT (user: "match ptde strictly")
# Strict PTDE (user 2026-11-23): the m15_ clone rows take every LightBank value of PTDE m15_ row <chr> (hemi, env
# diffuse / spec, directional lights). PTDE's m15_01 MSB has the same 85 collision light ids as DSR's (checked), so this
# is what PTDE characters got on each collision. DSR rows 30/31 were repurposed as map copies; PTDE's are char rows.
PTDE_STRICT = True
PTDE_BANK = os.path.join(HERE, '..', 'drawparam_compare', 'raw', 'ptde', 'a15', 'm15_LightBank.param')


def src(p):
    b = os.path.join(OUT, 'backup', os.path.basename(p))
    return b if os.path.exists(b) else p


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def build():
    for p, m in EXPECT.items():
        assert md5(src(p)).startswith(m), '%s is %s, expected %s (changed since light_match install)' % (src(p), md5(src(p))[:8], m)
    rep = [r for r in csv.DictReader(open(os.path.join(HERE, 'light_match_report.csv'), encoding='utf-8'))
           if r['msb'] == 'm15_01_00_00']
    for r in rep:
        if r['collision'] in MAP_ROW_OVERRIDE:
            r['map_row'] = str(MAP_ROW_OVERRIDE[r['collision']])
    pairs = sorted({(int(r['chr_row']), int(r['map_row'])) for r in rep if r['map_row']})
    raw = open(src(BUNDLE), 'rb').read()
    hdr, bnd = S.dcx_read(raw)
    ents = S.bnd3_read(bnd)
    files = [(i, e) for i, e in enumerate(ents) if e['name'].split(S.SEP)[-1] in BANKS]
    assert len(files) == 2, [e['name'] for _, e in files]
    base = max(max(r[0] for r in param_rows(e['data'])[0]) for _, e in files) + 1
    ids = {p: base + k for k, p in enumerate(pairs)}
    assert base + len(pairs) <= 254
    fields, _ = paramlib.load_def('dsr', 'LightBank')
    replace, log = {}, []
    for i, e in files:
        fname = e['name'].split(S.SEP)[-1]
        rows, rsz = param_rows(e['data'])
        by_id = {r[0]: r for r in rows}
        new = list(rows)
        for (c, mrow) in pairs:
            crow, mr = by_id.get(c), by_id.get(mrow)
            assert crow is not None, (fname, c)
            if mr is None or (fname.startswith('s') and mr[2] == b''):
                dat, how = crow[1], 'copy of chr row'
            else:
                dat = bytearray(mr[1])
                for (fn, ty, o, cnt, bit, bw) in fields:
                    if fn in DIR_FIELDS:
                        sz = struct.calcsize(paramlib.TY[ty]) * cnt
                        dat[o:o + sz] = crow[1][o:o + sz]
                dat, how = bytes(dat), 'map row + chr dir lights'
            if PTDE_STRICT and fname.startswith('m'):
                pf = {fn: (ty, o) for (fn, ty, o, cnt, bit, bw) in paramlib.load_def('ptde', 'LightBank')[0] if bit is None}
                prow = {r[0]: r[1] for r in param_rows(open(PTDE_BANK, 'rb').read())[0]}[c]
                dat, n = bytearray(crow[1]), 0
                for (fn, ty, o, cnt, bit, bw) in fields:
                    if bit is None and fn in pf and pf[fn][0] == ty:
                        sz = struct.calcsize(paramlib.TY[ty]) * cnt
                        dat[o:o + sz] = prow[pf[fn][1]:pf[fn][1] + sz]; n += 1
                assert n >= 45, n
                dat, how = bytes(dat), 'PTDE m15_ row %d (%d fields)' % (c, n)
            if SPEC_MATCH and fname.startswith('m'):  # the bank the game reads for m15_01
                dat = bytearray(dat)
                fo = {fn: (ty, o) for (fn, ty, o, cnt, bit, bw) in fields}
                (td, od), (ts, os_) = fo['envDif_colA'], fo['envSpc_colA']
                dif = struct.unpack_from('<' + paramlib.TY[td], dat, od)[0]
                spc = struct.unpack_from('<' + paramlib.TY[ts], dat, os_)[0]
                if spc < dif:
                    struct.pack_into('<' + paramlib.TY[ts], dat, os_, dif)
                    how += ', spec %s -> %s' % (spc, dif)
                dat = bytes(dat)
            new.append((ids[(c, mrow)], dat, ('LM c%d m%d AL' % (c, mrow)).encode()))
            log.append('%s %d <- c%d m%d (%s)' % (fname, ids[(c, mrow)], c, mrow, how))
        replace[i] = param_write(e['data'], new)
    nb = S.bnd3_rebuild(bnd, replace)
    for i, e in enumerate(S.bnd3_read(nb)):
        assert e['data'] == replace.get(i, ents[i]['data'])
    msb = open(src(MSB), 'rb').read()
    m = Msb1(msb)
    b = bytearray(msb)
    by_name = {p['name']: p for p in m.parts if p['type'] == 'Collision'}
    moved = 0
    for r in rep:
        if not r['map_row']:
            c = int(r['chr_row'])
            alt = [v for (cc, _), v in sorted(ids.items()) if cc == c]
            if PTDE_STRICT and alt:  # unvoted collision: still give it the PTDE row of its own chr id
                p = by_name[r['collision']]
                assert b[p['_flags']] == c, (r['collision'], b[p['_flags']], c)
                b[p['_flags']] = alt[0]
                moved += 1
            continue
        p = by_name[r['collision']]
        assert b[p['_flags']] == int(r['new_row']), (r['collision'], b[p['_flags']], r['new_row'])
        b[p['_flags']] = ids[(int(r['chr_row']), int(r['map_row']))]
        moved += 1
    assert len(Msb1(bytes(b)).parts) == len(m.parts)
    os.makedirs(os.path.join(OUT, 'staged'), exist_ok=True)
    open(os.path.join(OUT, 'staged', os.path.basename(BUNDLE)), 'wb').write(S.dcx_write(hdr, nb))
    open(os.path.join(OUT, 'staged', os.path.basename(MSB)), 'wb').write(bytes(b))
    print('\n'.join(log))
    print('re-pointed %d m15_01 collisions; staged %s %s, %s %s' % (
        moved, os.path.basename(BUNDLE), md5(os.path.join(OUT, 'staged', os.path.basename(BUNDLE)))[:8],
        os.path.basename(MSB), md5(os.path.join(OUT, 'staged', os.path.basename(MSB)))[:8]))


def game_running():
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def install():
    assert not game_running(), 'close the game first'
    os.makedirs(os.path.join(OUT, 'backup'), exist_ok=True)
    for p in (BUNDLE, MSB):
        bak = os.path.join(OUT, 'backup', os.path.basename(p))
        if not os.path.exists(bak):
            assert md5(p).startswith(EXPECT[p])
            shutil.copy2(p, bak)
            print('backed up', os.path.basename(p), md5(bak)[:8])
    for p in (BUNDLE, MSB):
        st = os.path.join(OUT, 'staged', os.path.basename(p))
        shutil.copy2(st, p)
        assert md5(p) == md5(st)
        print('installed', os.path.basename(p), md5(p)[:8])


def restore():
    assert not game_running(), 'close the game first'
    for p in (BUNDLE, MSB):
        shutil.copy2(os.path.join(OUT, 'backup', os.path.basename(p)), p)
        print('restored', os.path.basename(p), md5(p)[:8])


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'build'
    {'build': build, 'install': lambda: (build(), install()), 'restore': restore}[cmd]()
