import pefile, struct, bisect, sys
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
raw = open(EXE,'rb').read()
IB = pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData, s.Name.rstrip(b'\0').decode()) for s in pe.sections]
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
fs=[f[0] for f in funcs]
def isfunc(r):
    i=bisect.bisect_right(fs,r)-1
    return i>=0 and r<funcs[i][1]
def rva2off(r):
    for va,e,po,n in secs:
        if va<=r<e: return po+r-va
def vt_methods(vt):
    out=[]
    for k in range(60):
        v=struct.unpack_from('<Q', raw, rva2off(vt+8*k))[0]
        m=v-IB
        if isfunc(m): out.append(m)
        else: break
    return out
vt_list = [int(a,16) for a in sys.argv[1:]]
for vt in vt_list:
    m=vt_methods(vt)
    print(hex(vt), len(m), ' '.join(hex(x) for x in m))
for vt in vt_list:
    print([hex(struct.unpack_from('<Q', raw, rva2off(vt+8*k))[0]-IB) for k in range(10)])
