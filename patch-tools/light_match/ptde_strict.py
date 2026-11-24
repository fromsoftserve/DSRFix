"""Strict PTDE character light for the whole game (2026-11-23; user: "do what you just did [Anor Londo] for the rest").

Characters / enemies / objects take their LightBank row from the collision they stand on (or the enemy's assigned
collision). For every collision in every MSB that light_match covered, this gives it exactly what PTDE gave it:
  - row id: the PTDE MSB's light id for that collision (the remaster re-assigned many, e.g. m10_02 25-29 -> 43);
  - row values: the whole PTDE m<aa>_LightBank row of that id (all 45 fields), from drawparam_compare/raw/ptde.
One row "PTDE <id>" per (area, PTDE id) in m<aa>_LightBank (the bank the game reads, incl. Anor Londo); its id
reuses a light_match clone id no longer referenced, else is appended. The s<aa>_ bank gets the same id (copy of its
own row <PTDE id>, or row 0) so both banks stay aligned. Collisions PTDE does not have keep their current byte.
Reads and writes the live files (keeps later DrawParam / MSB edits); every row's map-piece users are untouched.

  py -3 -I ptde_strict.py build     stage to ptde_strict/staged + ptde_strict/report.csv
  py -3 -I ptde_strict.py install   game closed; backs up live files to ptde_strict/backup (once), installs
  py -3 -I ptde_strict.py restore   puts ptde_strict/backup back
"""
import sys, os, csv, struct, shutil, hashlib, subprocess, collections
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from light_match import S, paramlib, Msb1, param_rows, param_write

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
RAW = os.path.join(HERE, '..', 'drawparam_compare', 'raw', 'ptde')
OUT = os.path.join(HERE, 'ptde_strict')
pa = S.PtdeArchive(PTDE)


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def msbs():
    return sorted({r['msb'] for r in csv.DictReader(open(os.path.join(HERE, 'light_match_report.csv'), encoding='utf-8'))
                   if r['msb'].startswith('m')})


def bundle_path(aa):
    return os.path.join(GAME, 'param', 'DrawParam', 'a%s_DrawParam.parambnd.dcx' % aa)


def msb_path(m):
    return os.path.join(GAME, 'map', 'MapStudio', m + '.msb')


def build():
    dfields = paramlib.load_def('dsr', 'LightBank')[0]
    pf = {fn: (ty, o) for (fn, ty, o, cnt, bit, bw) in paramlib.load_def('ptde', 'LightBank')[0] if bit is None}
    areas = collections.defaultdict(list)
    for m in msbs():
        areas[m[1:3]].append(m)
    staged, log = {}, []
    for aa, ms in sorted(areas.items()):
        # collisions: live byte + PTDE id
        msbdata, want, keep_ids = {}, {}, set()
        for m in ms:
            live = open(msb_path(m), 'rb').read()
            L = Msb1(live)
            P = {p['name']: p['light'] for p in Msb1(S.maybe_dcx(pa.read('/map/MapStudio/%s.msb' % m))).parts
                 if p['type'] == 'Collision'}
            msbdata[m] = (live, L)
            for p in L.parts:
                if p['type'] != 'Collision':
                    continue
                if p['name'] in P:
                    want[(m, p['name'])] = P[p['name']]
                else:
                    keep_ids.add(p['light'])  # not in PTDE: stays, and so does the row it uses
                    log.append((m, p['name'], p['light'], p['light'], 'not in PTDE, unchanged'))
        hdr, bnd = S.dcx_read(open(bundle_path(aa), 'rb').read())
        ents = S.bnd3_read(bnd)
        idx = {e['name'].split(S.SEP)[-1]: i for i, e in enumerate(ents)}
        mi, si = idx['m%s_LightBank.param' % aa], idx['s%s_LightBank.param' % aa]
        mrows, _ = param_rows(ents[mi]['data'])
        srows, _ = param_rows(ents[si]['data'])
        ptrows = {r[0]: r[1] for r in param_rows(open(os.path.join(RAW, 'a' + aa, 'm%s_LightBank.param' % aa), 'rb').read())[0]}
        # free ids: light_match clone rows (named "LM ...") that no kept collision uses
        sid = {r[0] for r in srows}
        free = sorted(r[0] for r in mrows if r[2].startswith(b'LM ') and r[0] not in keep_ids and r[0] in sid)
        nxt = max(max(r[0] for r in mrows), max(sid)) + 1
        assign = {}
        for pid in sorted(set(want.values())):
            if free:
                assign[pid] = free.pop(0)
            else:
                assign[pid] = nxt; nxt += 1
        assert nxt <= 256, (aa, nxt)
        mby, sby = {r[0]: r for r in mrows}, {r[0]: r for r in srows}
        mnew, snew = dict(mby), dict(sby)
        for pid, rid in assign.items():
            base = mby[pid][1] if pid in mby else mrows[0][1]
            dat, n = bytearray(base), 0
            for (fn, ty, o, cnt, bit, bw) in dfields:
                if bit is None and fn in pf and pf[fn][0] == ty:
                    sz = struct.calcsize(paramlib.TY[ty]) * cnt
                    dat[o:o + sz] = ptrows[pid][pf[fn][1]:pf[fn][1] + sz]; n += 1
            assert n >= 45, n
            mnew[rid] = (rid, bytes(dat), b'PTDE %d' % pid)
            srow = sby.get(pid, sby[min(sby)])
            snew[rid] = (rid, srow[1], b'PTDE %d' % pid)
        rep = {mi: param_write(ents[mi]['data'], [mnew[k] for k in sorted(mnew)]),
               si: param_write(ents[si]['data'], [snew[k] for k in sorted(snew)])}
        nb = S.bnd3_rebuild(bnd, rep)
        chk = S.bnd3_read(nb)
        for i, e in enumerate(chk):
            assert e['data'] == rep.get(i, ents[i]['data'])
        got = {r[0]: r[1] for r in param_rows(chk[mi]['data'])[0]}
        for pid, rid in assign.items():  # PTDE values read back
            for fn, (ty, o) in pf.items():
                do = next(f[2] for f in dfields if f[0] == fn)
                sz = struct.calcsize(paramlib.TY[ty])
                assert got[rid][do:do + sz] == ptrows[pid][o:o + sz], (aa, pid, fn)
        staged[bundle_path(aa)] = S.dcx_write(hdr, nb)
        for m in ms:
            live, L = msbdata[m]
            b = bytearray(live)
            for p in L.parts:
                if p['type'] == 'Collision' and (m, p['name']) in want:
                    pid = want[(m, p['name'])]
                    b[p['_flags']] = assign[pid]
                    log.append((m, p['name'], p['light'], assign[pid], 'PTDE row %d' % pid))
            chkm = Msb1(bytes(b))
            assert len(chkm.parts) == len(L.parts)
            staged[msb_path(m)] = bytes(b)
        print('a%s: %d PTDE rows -> ids %s' % (aa, len(assign), ', '.join('%d->%d' % kv for kv in sorted(assign.items()))))
    os.makedirs(os.path.join(OUT, 'staged'), exist_ok=True)
    for p, data in staged.items():
        open(os.path.join(OUT, 'staged', os.path.basename(p)), 'wb').write(data)
    with open(os.path.join(OUT, 'report.csv'), 'w', newline='', encoding='utf-8') as f:
        w = csv.writer(f); w.writerow(['msb', 'collision', 'old_row', 'new_row', 'note']); w.writerows(log)
    print('staged %d files; %d collisions -> PTDE, %d unchanged (not in PTDE)' % (
        len(staged), sum(1 for x in log if x[4].startswith('PTDE')), sum(1 for x in log if not x[4].startswith('PTDE'))))


def targets():
    for f in sorted(os.listdir(os.path.join(OUT, 'staged'))):
        yield f, (bundle_path(f[1:3]) if f.endswith('.dcx') else msb_path(f[:-4]))


def game_running():
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def install():
    assert not game_running(), 'close the game first'
    os.makedirs(os.path.join(OUT, 'backup'), exist_ok=True)
    for f, live in targets():
        bak = os.path.join(OUT, 'backup', f)
        if not os.path.exists(bak):
            shutil.copy2(live, bak)
    for f, live in targets():
        st = os.path.join(OUT, 'staged', f)
        shutil.copy2(st, live)
        assert md5(live) == md5(st)
        print('installed', f, md5(live)[:8])


def restore():
    assert not game_running(), 'close the game first'
    for f, live in targets():
        shutil.copy2(os.path.join(OUT, 'backup', f), live)
        print('restored', f, md5(live)[:8])


if __name__ == '__main__':
    {'build': build, 'install': install, 'restore': restore}[sys.argv[1] if len(sys.argv) > 1 else 'build']()
