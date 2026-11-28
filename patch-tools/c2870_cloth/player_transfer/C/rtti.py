import pefile, struct, sys
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
raw = open(EXE,'rb').read()
IB = pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData, s.Name.rstrip(b'\0').decode()) for s in pe.sections]
def rva2off(r):
    for va,e,po,n in secs:
        if va<=r<e: return po+r-va
def q(r): return struct.unpack_from('<Q', raw, rva2off(r))[0]
def d(r): return struct.unpack_from('<I', raw, rva2off(r))[0]
def name_of_vt(vt):
    col = q(vt-8)  # absolute
    colr = col-IB
    tdr = d(colr+12)
    o = rva2off(tdr+0x10)
    end = raw.index(b'\x00', o)
    return raw[o:end].decode('latin1')
for a in sys.argv[1:]:
    slot = int(a,16)
    for k in range(0, 80):
        vt = slot - 8*k
        try:
            nm = name_of_vt(vt)
            if nm.startswith('.?A'):
                print(a, 'vtable', hex(vt), 'slot index', k, nm); break
        except Exception as e:
            pass
    else:
        print(a, 'no rtti found')
