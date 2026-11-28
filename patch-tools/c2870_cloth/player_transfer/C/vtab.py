import pefile, struct, sys
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
raw = open(EXE,'rb').read()
IB = pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData, s.Name.rstrip(b'\0').decode()) for s in pe.sections]
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
def isfunc(r):
    import bisect
    fs=[f[0] for f in funcs]
    i=bisect.bisect_right(fs,r)-1
    return i>=0 and r<funcs[i][1]
def rva2off(r):
    for va,e,po,n in secs:
        if va<=r<e: return po+r-va
def sec_of(r):
    for va,e,po,n in secs:
        if va<=r<e: return n
rdata = [s for s in secs if s[3]=='.rdata'][0]
for cname in sys.argv[1:]:
    key = f'.?AV{cname}@NS_FRPG@@'.encode()
    idx = raw.find(key)
    if idx<0:
        key = f'.?AV{cname}@'.encode(); idx = raw.find(key)
    if idx<0: print(cname,'not found'); continue
    # convert idx to rva
    nm_rva = None
    for va,e,po,n in secs:
        if po<=idx<po+(e-va): nm_rva = va+idx-po
    td_rva = nm_rva-0x10
    # find COL with pTypeDescriptor == td_rva (dword at col+12)
    cols=[]
    for off in range(rdata[2], rdata[2]+rdata[1]-rdata[0]-0x20, 4):
        pass
    # scan in file raw section for dword td_rva
    tdb = struct.pack('<I', td_rva)
    p=0; cands=[]
    while True:
        p = raw.find(tdb, p)
        if p<0: break
        # map to rva of COL: COL field at +12 => col_off = p-12
        for va,e,po,n in secs:
            if po<=p-12<po+(e-va) and n=='.rdata':
                cands.append(va+(p-12-po))
        p+=4
    found=False
    for colr in cands:
        colabs = IB+colr
        vb = struct.pack('<Q', colabs)
        q=0
        while True:
            q = raw.find(vb, q)
            if q<0: break
            for va,e,po,n in secs:
                if po<=q<po+(e-va):
                    vtr = va+(q-po)+8
                    # method list
                    meths=[]
                    k=0
                    while True:
                        mq=struct.unpack_from('<Q', raw, rva2off(vtr+8*k))[0]-IB
                        if not (0x1000<=mq< 0x2000000) or not isfunc(mq): break
                        meths.append(mq); k+=1
                        if k>200: break
                    print(cname, 'vtable', hex(vtr), 'nmeth', len(meths))
                    print('   ', ' '.join(hex(m) for m in meths[:40]))
                    found=True
            q+=8
    if not found: print(cname, 'no vtable found')
