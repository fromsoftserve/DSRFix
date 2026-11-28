import pefile,numpy as np,sys
pe=pefile.PE(sys.argv[1],fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase; raw=open(sys.argv[1],'rb').read()
T=[int(x,16) for x in sys.argv[2:]]
for s in pe.sections:
    nm=s.Name.rstrip(b'\0').decode(errors='replace')
    c=np.frombuffer(raw[s.PointerToRawData:s.PointerToRawData+s.SizeOfRawData],dtype=np.uint8)
    if len(c)<16: continue
    n=len(c)-8; va=s.VirtualAddress
    d=c[:n].astype(np.int64)|(c[1:n+1].astype(np.int64)<<8)|(c[2:n+2].astype(np.int64)<<16)|(c[3:n+3].astype(np.int64)<<24)
    d=np.where(d>=2**31,d-2**32,d); rel=np.arange(n)+va+4+d
    q=d.copy() # abs32 low
    for t in T:
        for h in np.nonzero(rel==t)[0]:
            print(f"{t:#x} rel32 in {nm} @ {va+h:#x} prevbyte {c[h-1]:#04x}")
        # abs64
        lo=(IB+t)&0xffffffff; hi=(IB+t)>>32
        for h in np.nonzero((d&0xffffffff)==lo)[0]:
            if h+8<=len(c) and int.from_bytes(c[h+4:h+8].tobytes(),'little')==hi:
                print(f"{t:#x} abs64 in {nm} @ {va+h:#x} prev {c[max(0,h-2):h].tobytes().hex()}")
