"""Heuristic: find mov-imm32 instructions in the DSR exe whose immediate is a CommonEffects FFX id,
and print clusters (several such ids within a short code window) - used to locate the
engine-hardcoded bonfire SFX ids.  usage: py -3 exe_scan.py <exe> <ffxdir> [min_id]"""
import os, re, struct, sys
exe = open(sys.argv[1], 'rb').read()
ids = set()
for d in sys.argv[2].split(';'):
    for fn in os.listdir(d):
        m = re.match(r'f(\d+)\.ffx$', fn)
        if m:
            ids.add(int(m.group(1)))
lo = int(sys.argv[3]) if len(sys.argv) > 3 else 1000
hits = []
# mov r32, imm32: B8+r ; mov r/m32, imm32: C7 /0 ; mov r8d..r15d: 41 B8+r
for m in re.finditer(rb'[\xb8-\xbf]', exe):
    o = m.start()
    v = struct.unpack_from('<i', exe, o + 1)[0]
    if v in ids and v >= lo:
        hits.append((o, v))
hits.sort()
# clusters
clusters, cur = [], []
for h in hits:
    if cur and h[0] - cur[-1][0] > 0x80:
        if len(cur) >= 3: clusters.append(cur)
        cur = []
    cur.append(h)
if len(cur) >= 3: clusters.append(cur)
for c in clusters:
    print('0x%08x  %s' % (c[0][0], ' '.join(str(v) for _, v in c)))
