import sys, os, re
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import patch_shaders as P
src, pat = sys.argv[1], sys.argv[2]
out = sys.argv[3] if len(sys.argv) > 3 else None
h, d = P.read_dcx(src)
ents = P.bnd3_entries(d)
hits = [e for e in ents if re.search(pat, e[6])]
for e in hits: print(e[6].split(chr(92))[-1], e[1])
if out:
    os.makedirs(out, exist_ok=True)
    for e in hits:
        blob = d[e[2]:e[2] + e[1]]
        p = blob.find(b'DXBC')
        if p < 0: continue
        txt = P.disassemble(blob[p:])
        open(os.path.join(out, e[6].split(chr(92))[-1] + '.asm'), 'w').write(txt)
