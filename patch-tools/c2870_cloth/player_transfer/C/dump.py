import pefile, sys, bisect, json
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
IB = pe.OPTIONAL_HEADER.ImageBase
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
fs = [f[0] for f in funcs]
secs = [(s.VirtualAddress, s.VirtualAddress+s.Misc_VirtualSize, s.PointerToRawData, s.Name.rstrip(b'\0').decode()) for s in pe.sections]
raw = open(EXE,'rb').read()
def bytes_at(rva, n):
    for va, end, po, nm in secs:
        if va <= rva < end:
            o = po + (rva-va); return raw[o:o+n]
    return b''
md = Cs(CS_ARCH_X86, CS_MODE_64); md.skipdata=True
# strings map for annotation
strs = {}
for line in open("C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/strings_hits.txt", encoding='utf-8'):
    p = line.rstrip('\n').split(' ', 3)
    if len(p)==4 and p[1]!='-': strs.setdefault(int(p[1],16), p[3][:70])
def dump(start, maxn=4000):
    i = bisect.bisect_right(fs, start)-1
    s, e = funcs[i]
    if not (s <= start < e): s, e = start, start+0x600
    print(f"### FUNC {hex(s)}..{hex(e)} size {e-s}")
    code = bytes_at(s, e-s)
    for ins in md.disasm(code, IB+s):
        rva = ins.address-IB
        ann = ''
        if 'rip' in ins.op_str:
            import re
            m = re.search(r'rip ([+-]) (0x[0-9a-f]+)', ins.op_str)
            if m:
                d = int(m.group(2),16) * (1 if m.group(1)=='+' else -1)
                t = rva+ins.size+d
                if t in strs: ann = f'  ;"{strs[t]}"'
                else: ann = f'  ;[{hex(t)}]'
        if ins.mnemonic in ('call','jmp') and ins.op_str.startswith('0x'):
            ann += f'  ;->{ins.op_str}'
        print(f"{rva:#x}: {ins.mnemonic} {ins.op_str}{ann}")
for a in sys.argv[1:]:
    dump(int(a,16))
