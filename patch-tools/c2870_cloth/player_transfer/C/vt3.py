import pefile, struct, sys
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
raw = open(EXE,'rb').read()
IB = pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData) for s in pe.sections]
def rva2off(r):
    for va,e,po in secs:
        if va<=r<e: return po+r-va
for a in sys.argv[1:]:
    vt=int(a,16)
    vals=[struct.unpack_from('<Q', raw, rva2off(vt+8*k))[0]-IB for k in range(14)]
    print(a, ' '.join(hex(v) for v in vals))
