"""Scan the INSTALLED FLVER pixel-shader bundle: which `Lit` programs still sample the lightmap (t6)?
    py -3 lit_program_scan.py [bundle]  -> lit_program_scan.json"""
import os, sys, re, json, collections, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import souls_io as S, patch_shaders as P
GAME = os.path.dirname(MOD)
b = sys.argv[1] if len(sys.argv) > 1 else os.path.join(GAME, 'shader', 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx')
raw = open(b, 'rb').read()
res = {}
for e in S.bnd3_read(S.maybe_dcx(raw)):
    n = e['name'].split(S.SEP)[-1]
    if 'Lit' not in n:
        continue
    t = P.disassemble(e['data']).replace('\x00', '')
    samp = len(re.findall(r'^\s*sample\S* r\d+\.\w+, v\d+\.\w+, t6\.', t, re.M))
    light = 'HemEnv' if 'HemEnv' in n else 'HemDir3' if 'HemDir3' in n else 'Non' if n.endswith('_Non.fpo') else 'other'
    res[n] = dict(t6_sample=samp, lighting=light)
c = collections.Counter((v['lighting'], v['t6_sample'] > 0) for v in res.values())
out = dict(bundle=b, md5=hashlib.md5(raw).hexdigest(), counts={'%s lightmap=%s' % k: v for k, v in sorted(c.items())},
           still_lit=sorted(k for k, v in res.items() if v['t6_sample']))
json.dump(dict(out, programs=res), open(os.path.join(HERE, 'lit_program_scan.json'), 'w'), indent=1)
print(out['md5'], out['counts'])
for k in out['still_lit']:
    if res[k]['lighting'] == 'HemEnv':
        print('  HemEnv still sampling lightmap:', k)
