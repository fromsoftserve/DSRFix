"""Disassemble a window of the DSR exe around a file offset (for locating hardcoded SFX ids).
usage: py -3 disasm.py <exe> <file offset hex> [before] [after]"""
import struct, sys
import capstone

exe = open(sys.argv[1], 'rb').read()
off = int(sys.argv[2], 16)
before = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x100
after = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x100
# PE sections: map file offset -> RVA
pe = struct.unpack_from('<I', exe, 0x3C)[0]
nsec = struct.unpack_from('<H', exe, pe + 6)[0]
opt = struct.unpack_from('<H', exe, pe + 20)[0]
base = struct.unpack_from('<Q', exe, pe + 24 + 24)[0]
secs = []
for i in range(nsec):
    s = pe + 24 + opt + 40 * i
    name = exe[s:s + 8].rstrip(b'\0').decode()
    vsz, va, rsz, rptr = struct.unpack_from('<IIII', exe, s + 8)
    secs.append((name, va, rptr, rsz))


def f2va(o):
    for n, va, rp, rs in secs:
        if rp <= o < rp + rs:
            return base + va + (o - rp)
    return None


md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
start = off - before
# resync: try starting points until one lands on `off`
for s in range(start, start + 16):
    insns = list(md.disasm(exe[s:off + after], f2va(s)))
    if any(i.address == f2va(off) for i in insns):
        break
for i in insns:
    mark = '>>' if i.address == f2va(off) else '  '
    print('%s %x  %-8s %s' % (mark, i.address, i.mnemonic, i.op_str))
