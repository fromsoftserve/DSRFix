import pefile, numpy as np, sys, bisect
EXE=sys.argv[1]; targets=[int(x,16) for x in sys.argv[2:]]
pe=pefile.PE(EXE,fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
ents=[(e.struct.BeginAddress,e.struct.EndAddress,e.struct.UnwindData) for e in pe.DIRECTORY_ENTRY_EXCEPTION]
ents.sort(); fs=[f[0] for f in ents]
def fo(r):
    i=bisect.bisect_right(fs,r)-1
    return ents[i][0] if i>=0 and ents[i][0]<=r<ents[i][1] else None
raw=open(EXE,'rb').read()
t=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.text'][0]
code=np.frombuffer(raw[t.PointerToRawData:t.PointerToRawData+t.SizeOfRawData],dtype=np.uint8); tva=t.VirtualAddress
n=len(code)-4
d=(code[:n].astype(np.int64)|(code[1:n+1].astype(np.int64)<<8)|(code[2:n+2].astype(np.int64)<<16)|(code[3:n+3].astype(np.int64)<<24))
d=np.where(d>=2**31,d-2**32,d); tgt=np.arange(n)+tva+4+d
prev=np.concatenate([[0],code[:n-1]])
rip=(prev&0xC7)==0x05; call=(prev==0xE8)|(prev==0xE9)
for T in targets:
    out=[]
    for h in np.nonzero(tgt==T)[0]:
        if rip[h] or call[h]:
            r=h+tva; f=fo(r); kind='call' if call[h] and prev[h]==0xE8 else ('jmp' if call[h] else 'rip')
            out.append(f"{kind}@{r-1:#x}(f{f:#x})" if f else f"{kind}@{r-1:#x}")
    print(f"{T:#x}: {len(out)} -> "+' '.join(out[:25]))
