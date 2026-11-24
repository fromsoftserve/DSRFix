"""List call sites of a function in the DSR exe and the imm32 constants loaded just before each call
(to enumerate hardcoded SFX ids passed to an SFX-spawn routine).
usage: py -3 callsites.py <exe> <target VA hex> [window bytes]"""
import struct, sys
import numpy as np
import capstone

exe = open(sys.argv[1], 'rb').read()
target = int(sys.argv[2], 16)
win = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x30
pe = struct.unpack_from('<I', exe, 0x3C)[0]
nsec = struct.unpack_from('<H', exe, pe + 6)[0]
opt = struct.unpack_from('<H', exe, pe + 20)[0]
base = struct.unpack_from('<Q', exe, pe + 24 + 24)[0]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
for i in range(nsec):
    s = pe + 24 + opt + 40 * i
    name = exe[s:s + 8].rstrip(b'\0').decode()
    vsz, va, rsz, rptr = struct.unpack_from('<IIII', exe, s + 8)
    if not struct.unpack_from('<I', exe, s + 36)[0] & 0x20000000:  # executable
        continue
    a = np.frombuffer(exe, dtype=np.uint8, count=rsz - 8, offset=rptr)
    e8 = np.nonzero(a == 0xE8)[0]
    e8 = e8[e8 + 5 < rsz]
    rel = np.frombuffer(exe[rptr:rptr + rsz], dtype=np.uint8)
    r = (rel[e8 + 1].astype(np.int64) | (rel[e8 + 2].astype(np.int64) << 8) |
         (rel[e8 + 3].astype(np.int64) << 16) | (rel[e8 + 4].astype(np.int64) << 24))
    r = np.where(r >= 2 ** 31, r - 2 ** 32, r)
    dst = base + va + e8 + 5 + r
    for o in e8[dst == target]:
        fo = rptr + int(o)
        cva = base + va + int(o)
        consts = []
        for st in range(fo - win, fo - win + 16):
            ins = list(md.disasm(exe[st:fo + 5], base + va + (st - rptr)))
            if ins and ins[-1].address == cva:
                for x in ins:
                    if x.mnemonic == 'mov' and ', 0x' in x.op_str and '[' not in x.op_str.split(',')[0]:
                        consts.append('%s=%s' % (x.op_str.split(',')[0], int(x.op_str.split(', ')[1], 16)))
                break
        print('%x  %s' % (cva, ' '.join(consts)))
