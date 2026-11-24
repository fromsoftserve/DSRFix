"""Scan a binary file for int32 values that are FFX ids present in the SFX bnds.
usage: py -3 scan_ids.py <file> <ffx-dir> [<ffx-dir> ...]"""
import os, re, struct, sys

ids = {}
for d in sys.argv[2:]:
    for fn in os.listdir(d):
        m = re.match(r'f(\d+)\.ffx$', fn)
        if m:
            ids.setdefault(int(m.group(1)), d)
b = open(sys.argv[1], 'rb').read()
for o in range(0, len(b) - 3, 4):
    v = struct.unpack_from('<i', b, o)[0]
    if v in ids and v > 100:
        ctx = struct.unpack_from('<8i', b, max(0, o - 16)) if o >= 16 else ()
        print('0x%05x %d  %s  ctx=%s' % (o, v, os.path.basename(ids[v]), ctx))
