import pefile, struct, re, bisect, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
IB = pe.OPTIONAL_HEADER.ImageBase
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
fs=[f[0] for f in funcs]
def fof(r):
    i=bisect.bisect_right(fs,r)-1
    return fs[i] if i>=0 and r<funcs[i][1] else None
text=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.text'][0]
code=open(EXE,'rb').read()[text.PointerToRawData:text.PointerToRawData+text.SizeOfRawData]
raw=open(EXE,'rb').read()
targets=[int(a,16) for a in sys.argv[1:]]
md=Cs(CS_ARCH_X86,CS_MODE_64); md.skipdata=True
calls={t:[] for t in targets}
for ins in md.disasm(code, IB+text.VirtualAddress):
    if ins.mnemonic=='call' and ins.op_str.startswith('0x'):
        t=int(ins.op_str,16)-IB
        if t in calls: calls[t].append(ins.address-IB)
# vtable pointer scan in .rdata/.data (8-byte absolute pointers)
absv={t+IB:t for t in targets}
vt={t:[] for t in targets}
for s in pe.sections:
    if s.Name.rstrip(b'\0') in (b'.rdata', b'.data'):
        base=s.PointerToRawData; n=s.SizeOfRawData
        for off in range(0, n-7, 8):
            v=struct.unpack_from('<Q', raw, base+off)[0]
            if v in absv:
                vt[absv[v]].append(s.VirtualAddress+off)
for t in targets:
    print(hex(t), 'callers', [hex(c)+'@'+hex(fof(c) or 0) for c in calls[t]][:30], 'vtable slots', [hex(x) for x in vt[t]][:10])
