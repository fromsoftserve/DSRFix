"""Install / restore the staged lane batches (weapons, chr, obj, map m10). Armor uses pack.py.
    py -3 install_lanes.py check|install|restore [wp chr obj m10 fixobj fixm10]
fixobj/fixm10 = staged_om/fix_mirror (grey->packed mirror-map fix); they back up into obj/m10, so
'restore obj m10' returns those files to their pre-lane originals.
Checks EVERY live md5 against the manifests before copying anything; backs each live file up once to
backup_lanes/<lane>/ (first copy kept forever = pre-lane original); verifies the staged md5 after copying."""
import sys, os, json, hashlib, shutil, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import GAME, PARTS, HERE

md5 = lambda p: hashlib.md5(open(p, 'rb').read()).hexdigest()
BK = os.path.join(HERE, 'backup_lanes')


def plan(lane):
    """-> [(staged_path, live_path, live_md5, staged_md5)]"""
    out = []
    if lane == 'wp':
        man = json.load(open(os.path.join(HERE, 'staged_wp', 'manifest.json')))
        for f, m in man.items():
            out.append((os.path.join(HERE, 'staged_wp', 'parts', f), os.path.join(PARTS, f), m['live'], m['staged']))
    elif lane == 'chr':
        man = json.load(open(os.path.join(HERE, 'staged_chr', 'manifest.json')))
        for c, m in man.items():
            for f, fm in m['files'].items():
                out.append((os.path.join(HERE, 'staged_chr', 'chr', f), os.path.join(GAME, 'chr', f), fm['live'], fm['staged']))
    elif lane in ('obj', 'fixobj'):
        d = os.path.join(HERE, 'staged_om', *(('fix_mirror', 'obj') if lane == 'fixobj' else ('obj',)))
        man = json.load(open(os.path.join(d, 'manifest.json')))
        for f, m in man.items():
            out.append((os.path.join(d, f), os.path.join(GAME, 'obj', f), m['live'], m['staged']))
    elif lane in ('m10', 'fixm10'):
        d = os.path.join(HERE, 'staged_om', *(('fix_mirror', 'map', 'm10') if lane == 'fixm10' else ('map', 'm10')))
        man = json.load(open(os.path.join(d, 'manifest.json')))
        for f, m in man.items():
            stem = f[:-len('.tpfbhd')]
            out.append((os.path.join(d, stem + '.tpfbhd'), os.path.join(GAME, 'map', 'm10', stem + '.tpfbhd'), m['live_bhd'], m['staged_bhd']))
            out.append((os.path.join(d, stem + '.tpfbdt'), os.path.join(GAME, 'map', 'm10', stem + '.tpfbdt'), m['live_bdt'], m['staged_bdt']))
    elif os.path.isdir(os.path.join(HERE, 'staged_' + lane)):
        # generic lane: staged_<lane>/manifest.json = [{"staged": rel-to-staged_<lane>, "live": rel-to-GAME,
        #                                               "live_md5": ..., "staged_md5": ...}]
        d = os.path.join(HERE, 'staged_' + lane)
        for e in json.load(open(os.path.join(d, 'manifest.json'))):
            out.append((os.path.join(d, e['staged']), os.path.join(GAME, e['live']), e['live_md5'], e['staged_md5']))
    else:
        raise SystemExit('unknown lane ' + lane)
    return out


def running():
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def check(lanes):
    bad, todo = [], []
    for lane in lanes:
        for s, l, lm, sm in plan(lane):
            assert os.path.exists(s), s
            cur = md5(l)
            if cur == sm: continue
            if cur != lm: bad.append((lane, l, cur))
            else: todo.append((lane, s, l, sm))
    return bad, todo


def install(lanes):
    if running(): raise SystemExit('game is running; close it first')
    bad, todo = check(lanes)
    if bad:
        for b in bad: print('CHANGED since build:', b)
        raise SystemExit('aborted, nothing copied')
    for lane, s, l, sm in todo:
        b = os.path.join(BK, {'fixobj': 'obj', 'fixm10': 'm10'}.get(lane, lane), os.path.relpath(l, GAME))
        os.makedirs(os.path.dirname(b), exist_ok=True)
        if not os.path.exists(b): shutil.copy2(l, b)
    for lane, s, l, sm in todo:
        shutil.copy2(s, l)
        assert md5(l) == sm, l
    print('installed %d files for %s (backup in %s)' % (len(todo), lanes, BK))


def restore(lanes):
    if running(): raise SystemExit('game is running; close it first')
    n = 0
    for lane in lanes:
        root = os.path.join(BK, lane)
        for dp, _, fs in os.walk(root):
            for f in fs:
                b = os.path.join(dp, f)
                shutil.copy2(b, os.path.join(GAME, os.path.relpath(b, root))); n += 1
    print('restored %d files' % n)


if __name__ == '__main__':
    cmd = sys.argv[1]; lanes = sys.argv[2:] or ['wp', 'chr', 'obj', 'm10']
    if cmd == 'check':
        bad, todo = check(lanes)
        print('to install:', len(todo), ' changed since build:', bad)
    else:
        {'install': install, 'restore': restore}[cmd](lanes)
