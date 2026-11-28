# for each function: vtables containing it (+slot) and RTTI names; vtables lea'd inside it
import pefile,numpy as np,sys,struct,bisect
from capstone import *
pe=pefile.PE(sys.argv[1],fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase; raw=open(sys.argv[1],'rb').read()
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs={e.struct.BeginAddress:e.struct.EndAddress for e in pe.DIRECTORY_ENTRY_EXCEPTION}
rd=[s for s in pe.sections if s.Name.rstrip(b'\0')==b'.rdata'][0]
A=np.frombuffer(raw[rd.PointerToRawData:rd.PointerToRawData+(rd.SizeOfRawData//8)*8],dtype=np.uint64)
def q(r): return struct.unpack('<Q',pe.get_data(r,8))[0]
def d(r): return struct.unpack('<I',pe.get_data(r,4))[0]
def rtti(vt):
    try:
        col=q(vt-8)-IB; td=d(col+12); nm=pe.get_data(td+16,80).split(b'\0')[0].decode()
        return nm if nm.startswith('.?A') else None
    except Exception: return None
def vtstart(slot):
    v=slot
    for _ in range(400):
        if rtti(v): return v
        v-=8
    return None
md=Cs(CS_ARCH_X86,CS_MODE_64); md.detail=True
for a in sys.argv[2:]:
    f=int(a,16); out=[]
    for k in np.nonzero(A==IB+f)[0][:4]:
        slot=rd.VirtualAddress+8*int(k); v=vtstart(slot)
        out.append(f"in-vt {rtti(v) if v else '?'}@{v and hex(v)} slot{(slot-v)//8 if v else '?'}")
    end=funcs.get(f,f+0x400); end=min(end,f+0x2000)
    for i in md.disasm(pe.get_data(f,end-f),f):
        if i.mnemonic=='lea' and 'rip' in i.op_str:
            t=i.address+i.size+i.disp
            n=rtti(t)
            if n: out.append(f"lea {n}@{t:#x}")
    print(a,'|',' ; '.join(out))
