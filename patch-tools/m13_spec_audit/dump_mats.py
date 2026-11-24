import sys, os, json, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import obj_spec_swap as O
ROOT = O.ROOT
def fl(p):
    raw = open(p,'rb').read()
    return O.flver_parse(O.dcx_read(raw)[1] if raw[:4]==b'DCX\0' else raw), hashlib.md5(raw).hexdigest()
paths = sys.argv[1:]
for p in paths:
    f, h = fl(p)
    print('==', os.path.relpath(p, ROOT), h, len(f['materials']))
    for m in f['materials']:
        print(' %2d %-28s %-36s %s' % (m['i'], m['name'], O.basename(m['mtd']), ' '.join('%s=%s'%(t,O.basename(x)) for t,x in m['textures'] if x)))
