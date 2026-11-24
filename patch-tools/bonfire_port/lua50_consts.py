"""Dump the constants of every function in a Lua 5.0 bytecode chunk (DS1's event lua),
to find the SFX ids the bonfire event functions pass.  usage: py -3 lua50_consts.py <file.lua> [filter]"""
import struct, sys

b = open(sys.argv[1], 'rb').read()
flt = sys.argv[2].lower() if len(sys.argv) > 2 else None
assert b[:5] == b'\x1bLuaP'
SZT = b[7]  # size_t
p = 22  # sig+ver, endian, int/size_t/instr sizes, op/a/b/c bits, number size, test number


def i32():
    global p
    v = struct.unpack_from('<i', b, p)[0]; p += 4; return v


def string():
    global p
    n = struct.unpack_from('<Q' if SZT == 8 else '<I', b, p)[0]; p += SZT
    s = b[p:p + n - 1] if n else b''; p += n
    return s.decode('latin1')


def func(depth, out):
    global p
    src = string(); line = i32(); p += 4  # nups, numparams, vararg, maxstack
    n = i32(); p += 4 * n                   # lineinfo
    n = i32()
    for _ in range(n): string(); i32(); i32()
    n = i32()
    for _ in range(n): string()
    n = i32(); consts = []
    for _ in range(n):
        t = b[p]; p += 1
        if t == 3:
            consts.append(struct.unpack_from('<d', b, p)[0]); p += 8
        elif t == 4:
            consts.append(string())
        elif t == 0:
            consts.append(None)
        else:
            raise ValueError('const type %d at %x' % (t, p))
    me = dict(line=line, consts=consts, depth=depth)
    out.append(me)
    n = i32()
    for _ in range(n): func(depth + 1, out)
    n = i32(); p += 4 * n


out = []
func(0, out)
for f in out:
    if flt and not any(isinstance(c, str) and flt in c.lower() for c in f['consts']):
        continue
    cs = ['%g' % c if isinstance(c, float) else repr(c) for c in f['consts']]
    print('--- fn@line %d depth %d: %s' % (f['line'], f['depth'], ' '.join(cs)))
