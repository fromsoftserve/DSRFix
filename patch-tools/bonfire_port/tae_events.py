"""List the events of DS1/DSR TAE files (32-bit layout, version 0x1000B).
usage: py -3 tae_events.py <tae> [anim id ...]"""
import struct, sys


def events(b):
    assert b[:4] == b'TAE '
    tid, n, ao = struct.unpack_from('<iii', b, 0x50)
    for k in range(n):
        aid, ho = struct.unpack_from('<ii', b, ao + 8 * k)
        ec, eo = struct.unpack_from('<ii', b, ho)
        ev = []
        for j in range(ec):
            so, eno, do = struct.unpack_from('<iii', b, eo + 12 * j)
            t0 = struct.unpack_from('<f', b, so)[0]
            t1 = struct.unpack_from('<f', b, eno)[0]
            typ, po = struct.unpack_from('<ii', b, do)
            params = struct.unpack_from('<6i', b, po) if po + 24 <= len(b) else ()
            ev.append((t0, t1, typ, params))
        yield tid, aid, ev


if __name__ == '__main__':
    b = open(sys.argv[1], 'rb').read()
    want = {int(x) for x in sys.argv[2:]}
    for tid, aid, ev in events(b):
        if want and aid not in want:
            continue
        print('tae %d anim %d: %d events' % (tid, aid, len(ev)))
        for t0, t1, typ, prm in ev:
            print('   %6.3f-%6.3f type %3d  %s' % (t0, t1, typ, prm))
