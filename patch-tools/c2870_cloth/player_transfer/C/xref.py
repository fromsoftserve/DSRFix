import pefile, re, bisect, json, time
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
S = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C"
pe = pefile.PE(EXE, fast_load=True)
IB = pe.OPTIONAL_HEADER.ImageBase
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
fstarts = [f[0] for f in funcs]
def func_of(rva):
    i = bisect.bisect_right(fstarts, rva) - 1
    if i >= 0 and funcs[i][0] <= rva < funcs[i][1]:
        return funcs[i][0]
    return None
text = [s for s in pe.sections if s.Name.rstrip(b'\0') == b'.text'][0]
tva = text.VirtualAddress; tsz = text.Misc_VirtualSize
code = open(EXE, 'rb').read()[text.PointerToRawData: text.PointerToRawData + text.SizeOfRawData]
# string targets
want = re.compile(r'chrbnd|partsbnd|hkx|ragdoll|Ragdoll|Physics|Cap$|TtCloth|TtPhysics|pwv|Pwv|facegen|FaceGen|cloth|rigid|Rigid|chr:|parts:|hkxbnd|maphkx|AM_|BD_|HD_|LG_|WP_|KeyframeRigid|ChrPhys|Skeleton|_c\b|Mapper', re.I)
targets = {}
for line in open(f"{S}/strings_hits.txt", encoding='utf-8'):
    parts = line.rstrip('\n').split(' ', 3)
    if len(parts) < 4 or parts[1] == '-': continue
    txt = parts[3]
    if 'TEAM_' in txt or 'text_param' in txt or 'Ghost' in txt or 'hit_parts' in txt: continue
    if want.search(txt):
        targets.setdefault(int(parts[1], 16), txt)
print("targets", len(targets))
md = Cs(CS_ARCH_X86, CS_MODE_64)
md.skipdata = True
hits = {}  # target rva -> list of (insn_rva, func, text)
imm_hits = []  # (insn_rva, func, asm)
t0 = time.time()
imm_re = re.compile(r'\b0x2bc\b|\b700\b')
for ins in md.disasm(code, IB + tva):
    rva = ins.address - IB
    s = ins.op_str
    if 'rip' in s:
        m = re.search(r'rip \+ (0x[0-9a-f]+)', s) or re.search(r'rip - (0x[0-9a-f]+)', s)
        if m:
            d = int(m.group(1), 16)
            if ' - ' in m.group(0): d = -d
            tgt = rva + ins.size + d
            if tgt in targets:
                hits.setdefault(tgt, []).append((rva, func_of(rva)))
    if ins.mnemonic in ('mov', 'cmp', 'imul', 'sub', 'add', 'lea') and imm_re.search(s):
        imm_hits.append((rva, func_of(rva), f"{ins.mnemonic} {s}"))
print("disasm secs", round(time.time() - t0, 1))
json.dump({"targets": {hex(k): v for k, v in targets.items()},
           "hits": {hex(k): [(hex(a), hex(f) if f else None) for a, f in v] for k, v in hits.items()},
           "imm": [(hex(a), hex(f) if f else None, t) for a, f, t in imm_hits]},
          open(f"{S}/xref_raw.json", "w"))
print("ref sites", sum(len(v) for v in hits.values()), "imm sites", len(imm_hits))
