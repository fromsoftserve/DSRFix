import pefile, sys
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
raw = open(EXE,'rb').read()
secs=[(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData) for s in pe.sections]
def rd(rva, n=64):
    for va,e,po in secs:
        if va<=rva<e:
            return raw[po+rva-va: po+rva-va+n]
for a in sys.argv[1:]:
    r = int(a,16); b = rd(r, 80)
    w = b.decode('utf-16le', 'replace').split('\x00')[0] if b[:2] and b[1:2]==b'\x00' else None
    print(a, 'W:', repr(w), '| A:', repr(b[:40]))
