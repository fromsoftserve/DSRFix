"""Extract PTDE (DX9) and DSR (DX11, vanilla) shader bundles and disassemble every program into shaders/<game>/<bundle>/<name>.asm"""
import sys, os, ctypes, struct
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch'))
from souls_io import PtdeArchive, dcx_any, maybe_dcx, bnd3_read
HERE = os.path.dirname(os.path.abspath(__file__))
DSRS = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\shader'
ORIG = os.path.join(HERE, '..', 'metal_roughness_patch', 'original')
d3d = ctypes.WinDLL('d3dcompiler_47.dll')
D3DDisassemble = d3d.D3DDisassemble
D3DDisassemble.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p)]
class Blob(ctypes.Structure): pass
def disasm(b):
    out = ctypes.c_void_p()
    buf = ctypes.create_string_buffer(b, len(b))
    hr = D3DDisassemble(buf, len(b), 0, None, ctypes.byref(out))
    if hr != 0: return None
    vt = ctypes.cast(out, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    GetPtr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])
    GetSize = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])
    Release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])
    s = ctypes.string_at(GetPtr(out), GetSize(out)); Release(out)
    return s.decode('latin1').rstrip('\0')
def find_prog(data):
    """Locate the DX9 (version token 0xFFFE0300/0xFFFF0300) or DXBC blob inside a shader entry."""
    i = data.find(b'DXBC')
    if i >= 0:
        sz = struct.unpack_from('<I', data, i + 24)[0]; return data[i:i + sz]
    for tok in (b'\x00\x03\xff\xff', b'\x00\x03\xfe\xff', b'\x00\x02\xff\xff', b'\x00\x02\xfe\xff'):
        i = data.find(tok)
        if i >= 0 and i % 4 == 0: return data[i:]
    for tok in (b'\x00\x03\xff\xff', b'\x00\x03\xfe\xff'):
        i = data.find(tok)
        if i >= 0: return data[i:]
    return None
def dump(game, bname, raw, only=None):
    od = os.path.join(HERE, 'shaders', game, bname); os.makedirs(od, exist_ok=True)
    n = 0
    for e in bnd3_read(raw):
        nm = e['name'].replace(chr(92), '/').split('/')[-1]
        if only and not any(k.lower() in nm.lower() for k in only): continue
        open(os.path.join(od, nm), 'wb').write(e['data'])
        p = find_prog(e['data'])
        a = disasm(p) if p else None
        if a is None and p is not None and p[:4] != b'DXBC':
            # trim to END token for DX9
            j = p.find(b'\xff\xff\x00\x00')
            a = disasm(p[:j + 4]) if j > 0 else None
        if a: open(os.path.join(od, nm + '.asm'), 'w').write(a); n += 1
        else: print('  no disasm', game, bname, nm, len(e['data']))
    print(game, bname, n, 'disassembled')
arc = PtdeArchive(r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA')
for b in ['FRPG_Filter', 'FRPG_Sfx', 'FRPG_Flver_fpo', 'FRPG_Flver_vpo']:
    dump('ptde', b, dcx_any(arc.read('/shader/%s.shaderbnd' % b)))
for b in ['FRPG_Filter_DX11', 'FRPG_Deferred_DX11', 'FRPG_SfxPBL_DX11', 'FRPG_FlverPBL_vpo_DX11', 'FRPG_Filter_DX9']:
    dump('dsr', b, maybe_dcx(open(os.path.join(DSRS, b + '.shaderbnd.dcx'), 'rb').read()))
dump('dsr', 'FRPG_FlverPBL_fpo_DX11_vanilla', maybe_dcx(open(os.path.join(ORIG, 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'), 'rb').read()))
