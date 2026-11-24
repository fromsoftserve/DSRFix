"""Tally, per FXR1 ActionCallNode / FXAction type, how many parameter nodes its container holds, across a
directory of effects (from fxr1tool dumps). Used to spot actions whose parameter count changed between
PTDE and DSR (e.g. the point light, action 24: 12 nodes in PTDE, 13 in DSR).
usage: py -3 -I action_arity.py <fxr1tool.exe> <ffx dir> [action type ...]"""
import collections, os, re, subprocess, sys

exe, d = sys.argv[1], sys.argv[2]
want = {int(x) for x in sys.argv[3:]}
tally = collections.defaultdict(collections.Counter)
where = collections.defaultdict(list)
for fn in sorted(os.listdir(d)):
    if not fn.endswith('.ffx'):
        continue
    lines = subprocess.run([exe, 'dump', os.path.join(d, fn)], capture_output=True, text=True).stdout.splitlines()
    for i, l in enumerate(lines):
        m = re.match(r'\s*ActionType = (\d+)$', l)
        if not m:
            continue
        t = int(m.group(1))
        if want and t not in want:
            continue
        # the container's node list follows: "Container : FXContainer" then flags, then "FXNodes [n]"
        for l2 in lines[i + 1:i + 8]:
            m2 = re.match(r'\s*FXNodes \[(\d+)\]', l2)
            if m2:
                n = int(m2.group(1))
                tally[t][n] += 1
                where[(t, n)].append(fn)
                break
for t in sorted(tally):
    print('action %d: %s' % (t, dict(sorted(tally[t].items()))))
    for n in sorted(tally[t]):
        print('    %d nodes e.g. %s' % (n, where[(t, n)][:6]))
