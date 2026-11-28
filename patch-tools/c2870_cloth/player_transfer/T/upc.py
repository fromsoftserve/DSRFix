import pefile,numpy as np,sys,struct,bisect
pe=pefile.PE(sys.argv[1],fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase; raw=open(sys.argv[1],'rb').read()
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
import struct as _s
def root_of(ua):
    for _ in range(8):
        b=pe.get_data(ua,4); fl=b[0]>>3; cnt=b[2]
        if not fl&4: return None
        off=ua+4+2*((cnt+1)&~1); beg,end,ua2=_s.unpack('<III',pe.get_data(off,12)); last=beg; ua=ua2
        b2=pe.get_data(ua,1)[0]>>3
        if not b2&4: return beg
    return None
ents=sorted((e.struct.BeginAddress,e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
PAR={e.struct.BeginAddress:root_of(e.struct.UnwindData) for e in pe.DIRECTORY_ENTRY_EXCEPTION}; fs=[e[0] for e in ents]
def fo(r):
    i=bisect.bisect_right(fs,r)-1
    if i>=0 and ents[i][0]<=r<ents[i][1]:
        b=ents[i][0]; return PAR.get(b) or b
    return None
t=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.text'][0]
code=np.frombuffer(raw[t.PointerToRawData:t.PointerToRawData+t.SizeOfRawData],dtype=np.uint8); tva=t.VirtualAddress
n=len(code)-4
dd=(code[:n].astype(np.int64)|(code[1:n+1].astype(np.int64)<<8)|(code[2:n+2].astype(np.int64)<<16)|(code[3:n+3].astype(np.int64)<<24))
dd=np.where(dd>=2**31,dd-2**32,dd); tgt=np.arange(n)+tva+4+dd
prev=np.concatenate([[0],code[:n-1]]); isc=(prev==0xE8)|(prev==0xE9)
ci=np.nonzero(isc)[0]; ct=tgt[ci]; order=np.argsort(ct); cts=ct[order]; cis=ci[order]
def callers(T):
    lo=np.searchsorted(cts,T); hi=np.searchsorted(cts,T,'right'); return [int(x)+tva-1 for x in cis[lo:hi]]
rd=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.rdata'][0]
A=np.frombuffer(raw[rd.PointerToRawData:rd.PointerToRawData+(rd.SizeOfRawData//8)*8],dtype=np.uint64)
q=lambda r: struct.unpack('<Q',pe.get_data(r,8))[0]; d4=lambda r: struct.unpack('<I',pe.get_data(r,4))[0]
def rtti(vt):
    try:
        col=q(vt-8)-IB; td=d4(col+12); nm=pe.get_data(td+16,80).split(b'\0')[0].decode()
        return nm if nm.startswith('.?A') else None
    except Exception: return None
def vts(f):
    out=[]
    for k in np.nonzero(A==IB+f)[0][:3]:
        s=rd.VirtualAddress+8*int(k); v=s
        for _ in range(300):
            if rtti(v): out.append(f"{rtti(v)[4:]}#{(s-v)//8}"); break
            v-=8
    return out
depth=int(sys.argv[2])
for root in sys.argv[3:]:
    r0=int(root,16); r0=PAR.get(r0) or r0; print('ROOT',root,'->',hex(r0))
    fr=[(r0,0)]; seen=set()
    while fr:
        f,l=fr.pop(0)
        if f in seen or l>depth: continue
        seen.add(f); v=vts(f); cs=callers(f)
        print('  '*l+f"{f:#x} vt={v} callers={len(cs)}")
        for c in cs[:6]:
            g=fo(c)
            if g: fr.append((g,l+1))
            else: print('  '*(l+1)+f"(unbounded caller {c:#x})")
