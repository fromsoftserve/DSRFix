"""Validate a built archive: every .fpo must pass D3D11 CreatePixelShader
(which checks the DXBC checksum and bytecode), and patched shaders must
disassemble with the inserted remap. Also checks that a deliberately
corrupted shader is rejected, so a pass means something."""
import ctypes, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from patch_shaders import read_dcx, bnd3_entries, disassemble, code_lines, NAME

d3d11 = ctypes.WinDLL('d3d11.dll')


def make_device(driver):
    dev = ctypes.c_void_p()
    fl = ctypes.c_uint(0)
    hr = d3d11.D3D11CreateDevice(None, driver, None, 0, None, 0, 7, ctypes.byref(dev), ctypes.byref(fl), None)
    return (dev if hr == 0 else None), hr & 0xFFFFFFFF


def create_ps(dev, blob):
    vt = ctypes.cast(ctypes.cast(dev, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    fn = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p,
                            ctypes.POINTER(ctypes.c_void_p))(vt[15])
    ps = ctypes.c_void_p()
    hr = fn(dev, blob, len(blob), None, ctypes.byref(ps))
    if hr == 0 and ps.value:
        rel = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(
            ctypes.cast(ctypes.cast(ps, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))[2])
        rel(ps)
    return hr & 0xFFFFFFFF


def main(path, orig):
    dev, hr = make_device(1)  # hardware
    kind = 'hardware'
    if dev is None:
        dev, hr = make_device(5); kind = 'WARP'
    assert dev, 'no D3D11 device 0x%x' % hr
    _, d = read_dcx(path)
    _, od = read_dcx(orig)
    E, OE = bnd3_entries(d), bnd3_entries(od)
    fails, changed, sample = [], 0, None
    for e, oe in zip(E, OE):
        assert e[6] == oe[6]
        blob, oblob = d[e[2]:e[2] + e[1]], od[oe[2]:oe[2] + oe[1]]
        if not e[6].endswith('.fpo'):
            assert blob == oblob
            continue
        if blob != oblob:
            changed += 1
            sample = sample or (e[6], blob, oblob)
        hr = create_ps(dev, blob)
        if hr:
            fails.append((e[6], hex(hr)))
    bad = bytearray(sample[1]); bad[-5] ^= 0xFF
    neg = create_ps(dev, bytes(bad))
    print('device:', kind)
    print('fpo changed:', changed, ' CreatePixelShader failures:', len(fails), fails[:5])
    print('corrupted control rejected:', neg != 0, hex(neg))
    a = code_lines(disassemble(sample[2])); b = code_lines(disassemble(sample[1]))
    i = next(n for n, (x, y) in enumerate(zip(a, b)) if x != y)
    print('sample', sample[0].split('\\')[-1], 'diff at instruction', i)
    print('\n'.join('   ' + s for s in b[i - 2:i + 3]))
    return not fails and neg != 0


if __name__ == '__main__':
    here = os.path.dirname(os.path.abspath(__file__))
    ok = main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, 'build', NAME),
              os.path.join(here, 'original', NAME))
    sys.exit(0 if ok else 1)
