import pefile,numpy as np,sys
pe=pefile.PE(sys.argv[1],fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase; raw=open(sys.argv[1],'rb').read()
for s in pe.sections:
    if s.Name.rstrip(b'\0')!=b'.rdata': continue
    a=np.frombuffer(raw[s.PointerToRawData:s.PointerToRawData+(s.SizeOfRawData//8)*8],dtype=np.uint64)
    for x in sys.argv[2:]:
        T=int(x,16); ks=np.nonzero(a==IB+T)[0]
        print(x, 'in .rdata at', [hex(s.VirtualAddress+8*int(k)) for k in ks[:6]])
