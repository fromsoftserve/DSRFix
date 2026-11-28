import pefile,sys,struct
pe=pefile.PE(sys.argv[1],fast_load=True); IB=pe.OPTIONAL_HEADER.ImageBase
for a in sys.argv[2:]:
    r=int(a,16); print("==",a)
    for o in range(-0x40,0x30,8):
        q=struct.unpack('<Q',pe.get_data(r+o,8))[0]
        s=''
        if IB<=q<IB+0x3000000:
            try:
                b=pe.get_data(q-IB,40); s=b.split(b'\0')[0].decode('ascii') if b[:1].isascii() and b[:1].isalpha() else ''
            except Exception: pass
        print(f"  {r+o:#x} {q:#018x} {s}")
