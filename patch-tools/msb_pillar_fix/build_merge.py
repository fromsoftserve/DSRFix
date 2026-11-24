"""m10_01 pillar fix: the RC4 patch's m10_01_00_00.msb (m5101B0 parts -> m5102B0, m2060B1_2410 -> _2030/_2380)
with the live install's values re-applied where the two differ in fixed-size fields (user choice 2026-11-23).
usage: py -3 -I build_merge.py <live msb> <patch msb> <out msb>"""
import struct, sys, hashlib
sys.path.insert(0, r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\dsrr shader mod\metal_roughness_patch')
import msb1
live_p, patch_p, out_p = sys.argv[1:4]
live, patch = open(live_p, 'rb').read(), open(patch_p, 'rb').read()
L, P = msb1.Msb1(live), msb1.Msb1(patch)
pl = {p['name']: p for p in L.parts}
KEEP_PATCH = {"m2041B1_2430", "m2570B0_2380"}  # patch values win here (user 2026-11-23)
FLAGS = dict(light=0, fog=1, scatter=2, lensflare=3, shadow=4, dof=5, tonemap=6, tonecorrect=7, lantern=8, lod=9,
             cast_shadow=11, recv_shadow=12, shadow_only=13, draw_by_reflect=14, draw_only_reflect=15,
             depth_bias_float=16, no_pointlight=17)
out = bytearray(patch)
edits = []
for q in P.parts:
    x = pl.get(q['name'])
    if not x or q["name"] in KEEP_PATCH:
        continue
    for f, i in FLAGS.items():
        if x[f] != q[f]:
            out[q['_flags'] + i] = x[f]; edits.append((q['name'], f, q[f], x[f]))
    for f, off in (('pos', 0x14), ('rot', 0x20), ('scale', 0x2C)):
        if x[f] != q[f]:
            struct.pack_into('<3f', out, q['_o'] + off, *x[f]); edits.append((q['name'], f, q[f], x[f]))
    for f, off in (('draw', 0x38), ('disp', 0x48)):
        if x[f] != q[f]:
            struct.pack_into('<4I', out, q['_o'] + off, *x[f]); edits.append((q['name'], f, q[f], x[f]))
open(out_p, 'wb').write(out)
for e in edits: print('re-applied', *e)
print('edits', len(edits), 'out md5', hashlib.md5(out).hexdigest())
