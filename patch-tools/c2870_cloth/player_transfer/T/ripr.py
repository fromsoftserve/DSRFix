import pefile, numpy as np, sys, bisect
EXE=sys.argv[1]; targets=[int(x,16) for x in sys.argv[2:]]
pe=pefile.PE(EXE,fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs=sorted((e.struct.BeginAddress,e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION); fs=[f[0] for f in funcs]
def fo(r):
    i=bisect.bisect_right(fs,r)-1
    return funcs[i][0] if i>=0 and funcs[i][0]<=r<funcs[i][1] else None
raw=open(EXE,'rb').read()
t=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.text'][0]
code=np.frombuffer(raw[t.PointerToRawData:t.PointerToRawData+t.SizeOfRawData],dtype=np.uint8); tva=t.VirtualAddress
# disp32 at every offset
n=len(code)-4
d=(code[:n].astype(np.int64)|(code[1:n+1].astype(np.int64)<<8)|(code[2:n+2].astype(np.int64)<<16)|(code[3:n+3].astype(np.int64)<<24))
d=np.where(d>=2**31,d-2**32,d)
modrm=np.concatenate([[0],code[:n-1]])  # byte before disp
rip=(modrm & 0xC7)==0x05
for T in targets:
    # target = rva_of_disp + 4 + disp (+imm size ignored; lea/mov have none)
    tgt=np.arange(n)+tva+4+d; hits=np.nonzero(rip & (tgt>=T-0x60) & (tgt<=T+0x10))[0]
    print(f"target {T:#x}: {len(hits)} refs")
    for h in hits[:20]:
        r=h+tva; print(f"   ->{int(tgt[h]):#x} ref@{r:#x} func {fo(r) and hex(fo(r))} op {bytes(code[h-3:h]).hex()}")
# also .data qwords pointing to targets (hkClass name fields etc)
for s in pe.sections:
    if s.Name.rstrip(b'\0') in (b'.data',b'.rdata'):
        a=np.frombuffer(raw[s.PointerToRawData:s.PointerToRawData+(s.SizeOfRawData//8)*8],dtype=np.uint64)
        for T in targets:
            for k in np.nonzero(a==IB+T)[0][:5]: print(f"  ptr to {T:#x} in {s.Name.rstrip(bytes(1)).decode()} @ {s.VirtualAddress+8*k:#x}")
