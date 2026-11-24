"""Read / poke QLOC's leftover renderer debug variables in a running DarkSoulsRemastered.exe.

The retail exe still holds a table of m_dbg* renderer variables (the backing
store of the stripped debug menu) and the render code still reads them.
Addresses are RVAs in the build this was made against; before touching memory the
tool checks them against the exe's own m_dbg name table and refuses on mismatch.

Play offline while experimenting.

    py -3 dsr_dbgvars.py list
    py -3 dsr_dbgvars.py set GIEnvLightMode 0
    py -3 dsr_dbgvars.py set ForceRoughness 0.15      # -1 = off
    py -3 dsr_dbgvars.py reset                        # restore all defaults
"""
import ctypes, ctypes.wintypes as wt, struct, sys

# name: (rva, fmt, default, note)
VARS = {
    'GIEnvLightMode':     (0x1A2A0F4, '<B', 1,    'apply GI env-light probes to characters (1 on / 0 off)'),
    'UseDetailBump':      (0x1A2A0F5, '<B', 1,    'detail normal maps'),
    'ForceMetalness':     (0x1A2A0F8, '<f', -1.0, '-1 off, else forced metalness'),
    'ForceRoughness':     (0x1A2A0FC, '<f', -1.0, '-1 off, else forced roughness'),
    'ForceDiffuseF0':     (0x1A2A100, '<f', -1.0, '-1 off, else forced dielectric F0'),
    'ForceEmissiveMul':   (0x1A2A104, '<f', 1.0,  'emissive multiplier'),
    'EnvMap':             (0x1A2A108, '<i', -1,   'env map override (-1 = none); semantics unknown'),
    'PointLightFalloffMode': (0x1A2A10C, '<i', 3, '0..4 LEGACY_LINEAR/QLOC/QLOC_WITH_START/PERCEIVED_LINEAR/FIXED_LINEAR (order unverified)'),
    'PointLightFalloffDecay': (0x1A2A110, '<f', 2.0, ''),
    'LightMapMul':        (0x1A2A114, '<f', 1.5,  'lightmap multiplier'),
    'LightMapPow':        (0x1A2A118, '<f', 2.0,  'lightmap power'),
    'NormalStrength':     (0x1A2A11C, '<f', 1.0,  ''),
    'AmbientStrength':    (0x1A2A130, '<f', 1.5,  'ambient strength'),
    'BloomStrengthMul':   (0x1A2A134, '<f', 0.16, ''),
    'DirLightCount':      (0x1A2A138, '<i', 2,    ''),
    'LightingModel':      (0x1A2A13C, '<i', 1,    'Directional/EnvMap/HDR EnvMap/EnvMap Plus (index order unverified)'),
    'DirSpcMultiplier':   (0x1A2A140, '<f', 1.0,  'directional light specular multiplier'),
    'DirDifMultiplier':   (0x1A2A144, '<f', 1.0,  'directional light diffuse multiplier'),
}
MDBG = {  # our name -> name in the exe's m_dbg table
    'GIEnvLightMode': 'm_dbgGIEnvLightMode', 'UseDetailBump': 'm_dbgUseDetailBump',
    'ForceMetalness': 'm_dbgForceMetalnessChangeMode', 'ForceRoughness': 'm_dbgForceRoughnessChangeMode',
    'ForceDiffuseF0': 'm_dbgForceDiffuseF0ChangeMode', 'ForceEmissiveMul': 'm_dbgForceEmissiveMulChangeMode',
    'EnvMap': 'm_dbgEnvMap', 'PointLightFalloffMode': 'm_dbgPointLightFalloffMode',
    'PointLightFalloffDecay': 'm_dbgPointLightFalloffDecay', 'LightMapMul': 'm_dbgLightMapMul',
    'LightMapPow': 'm_dbgLightMapPow', 'NormalStrength': 'm_dbgNormalStrength',
    'AmbientStrength': 'm_dbgAmbientStrength', 'BloomStrengthMul': 'm_dbgBloomStrengthMultiplier',
    'DirLightCount': 'm_dbgDirLightCount', 'LightingModel': 'm_dbgLightingModel',
    'DirSpcMultiplier': 'm_dbgDirSpcMultiplier', 'DirDifMultiplier': 'm_dbgDirDifMultiplier',
}
TABLE_RVA, TABLE_STRIDE, TABLE_LEN = 0x1A2A160, 0x70, 28   # name wchar[], +0x64 type, +0x68 pointer

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
TH32CS_SNAPPROCESS, TH32CS_SNAPMODULE, TH32CS_SNAPMODULE32 = 0x2, 0x8, 0x10


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [('dwSize', wt.DWORD), ('cntUsage', wt.DWORD), ('th32ProcessID', wt.DWORD),
                ('th32DefaultHeapID', ctypes.c_void_p), ('th32ModuleID', wt.DWORD), ('cntThreads', wt.DWORD),
                ('th32ParentProcessID', wt.DWORD), ('pcPriClassBase', ctypes.c_long), ('dwFlags', wt.DWORD),
                ('szExeFile', ctypes.c_wchar * 260)]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [('dwSize', wt.DWORD), ('th32ModuleID', wt.DWORD), ('th32ProcessID', wt.DWORD),
                ('GlblcntUsage', wt.DWORD), ('ProccntUsage', wt.DWORD), ('modBaseAddr', ctypes.c_void_p),
                ('modBaseSize', wt.DWORD), ('hModule', wt.HMODULE), ('szModule', ctypes.c_wchar * 256),
                ('szExePath', ctypes.c_wchar * 260)]


k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.OpenProcess.restype = wt.HANDLE


def find_game():
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    pe = PROCESSENTRY32W(); pe.dwSize = ctypes.sizeof(pe)
    ok = k32.Process32FirstW(snap, ctypes.byref(pe)); pid = None
    while ok:
        if pe.szExeFile.lower() == 'darksoulsremastered.exe':
            pid = pe.th32ProcessID; break
        ok = k32.Process32NextW(snap, ctypes.byref(pe))
    k32.CloseHandle(snap)
    if not pid:
        sys.exit('DarkSoulsRemastered.exe is not running')
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    me = MODULEENTRY32W(); me.dwSize = ctypes.sizeof(me)
    ok = k32.Module32FirstW(snap, ctypes.byref(me)); base = None
    while ok:
        if me.szModule.lower() == 'darksoulsremastered.exe':
            base = me.modBaseAddr; break
        ok = k32.Module32NextW(snap, ctypes.byref(me))
    k32.CloseHandle(snap)
    h = k32.OpenProcess(0x0010 | 0x0020 | 0x0008 | 0x0400, False, pid)  # VM_READ|VM_WRITE|VM_OPERATION|QUERY_INFO
    if not h or not base:
        sys.exit('could not open the game process (try running as the same user / admin)')
    return h, base


def rd(h, addr, fmt):
    buf = ctypes.create_string_buffer(struct.calcsize(fmt)); n = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, len(buf), ctypes.byref(n)):
        raise OSError(ctypes.get_last_error())
    return struct.unpack(fmt, buf.raw)[0]


def wr(h, addr, fmt, v):
    data = struct.pack(fmt, v); n = ctypes.c_size_t()
    if not k32.WriteProcessMemory(h, ctypes.c_void_p(addr), data, len(data), ctypes.byref(n)):
        raise OSError(ctypes.get_last_error())


def verify_build(h, base):
    """Check the exe's own m_dbg name table: every variable we touch must be listed
    there with a pointer equal to base + our RVA. This doesn't depend on current values."""
    table = {}
    for i in range(TABLE_LEN):
        a = base + TABLE_RVA + i * TABLE_STRIDE
        raw = b''.join(struct.pack('<H', rd(h, a + 2 * j, '<H')) for j in range(0x30))
        name = raw.decode('utf-16le').split('\0')[0]
        table[name] = rd(h, a + 0x68, '<Q') - base
    bad = [k for k, v in VARS.items() if table.get(MDBG[k]) != v[0]]
    return bad


def main(argv):
    if not argv or argv[0] not in ('list', 'set', 'reset'):
        print(__doc__); return
    h, base = find_game()
    bad = verify_build(h, base)
    if bad:
        sys.exit('this exe build does not match (table mismatch for %s); refusing to touch memory' % bad)
    cur = {k: rd(h, base + v[0], v[1]) for k, v in VARS.items()}
    if argv[0] == 'list':
        for k, (rva, fmt, dflt, note) in VARS.items():
            print('%-22s = %-8.4g (default %-6g) %s' % (k, cur[k], dflt, note))
        return
    if argv[0] == 'set':
        if len(argv) < 3 or argv[1] not in VARS:
            sys.exit('usage: set <name> <value>; names from `list`')
        name, val = argv[1], argv[2]
    if argv[0] == 'reset':
        for k, (rva, fmt, dflt, _) in VARS.items():
            wr(h, base + rva, fmt, dflt)
        print('all variables reset to defaults'); return
    rva, fmt, dflt, _ = VARS[name]
    v = float(val) if fmt == '<f' else int(val)
    wr(h, base + rva, fmt, v)
    print('%s: %g -> %g' % (name, cur[name], rd(h, base + rva, fmt)))


if __name__ == '__main__':
    main(sys.argv[1:])
