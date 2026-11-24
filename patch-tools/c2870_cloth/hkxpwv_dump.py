"""Decode cXXXX.hkxpwv: hdr 0x20 | 17x4 @0x20 | nbones x8 (u16 id,u16 sub,u32) @0x64 | 17x8 (u32,u32 flag) @0x3A4. usage: hkxpwv_dump.py file.hkxpwv Skeleton.hkx"""
import sys, struct
from soulstruct.havok.core import HKX
d = open(sys.argv[1], 'rb').read()
sk = HKX.from_path(sys.argv[2]).root.namedVariants[0].variant.skeletons[0]
print('header', struct.unpack_from('<4I', d, 0), 'len', len(d))
print('table A', set(struct.unpack_from('<17I', d, 0x20)))
nb = len(sk.bones)
for k in range(nb):
    i, s, z = struct.unpack_from('<HHI', d, 0x64 + 8*k)
    if i != 0xFFFF or z: print(f'  bone {k:3} {sk.bones[k].name:12} group {i} joint {s} u32 {z}')
o = 0x64 + 8*nb
for j in range(17):
    a, f = struct.unpack_from('<iI', d, o + 8*j)
    if f: print(f'  table C {j}: {a} flag {f}')
print('end', hex(o + 17*8), 'file', hex(len(d)))
