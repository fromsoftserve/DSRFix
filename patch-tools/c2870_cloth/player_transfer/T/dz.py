import pefile,sys,bisect
from capstone import *
pe=pefile.PE(sys.argv[1],fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs={e.struct.BeginAddress:e.struct.EndAddress for e in pe.DIRECTORY_ENTRY_EXCEPTION}
md=Cs(CS_ARCH_X86,CS_MODE_64)
for a in sys.argv[2:]:
    r=int(a,16); end=funcs.get(r,r+0x200); end=min(end,r+0x600)
    print(f"== func {r:#x}..{end:#x}")
    for i in md.disasm(pe.get_data(r,end-r),r):
        print(f"  {i.address:#x} {i.mnemonic} {i.op_str}")
