import pefile, re
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
OUT = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/strings_hits.txt"
pe = pefile.PE(EXE, fast_load=True)
print("ImageBase", hex(pe.OPTIONAL_HEADER.ImageBase))
secs = [(s.PointerToRawData, s.PointerToRawData + s.SizeOfRawData, s.VirtualAddress, s.Name.rstrip(b'\0').decode()) for s in pe.sections]
for s in pe.sections:
    print("SEC", s.Name.rstrip(b'\0').decode(), hex(s.VirtualAddress), hex(s.Misc_VirtualSize))
data = open(EXE, "rb").read()
pat = re.compile(r'_c\.hkx|%s_c|\.hkx|cloth|rigid|ragdoll|hkxpwv|partsbnd|chrbnd|TtCloth|hcl[A-Z]|disableCloth|PartsBnd|FaceGen|%s_%04d|HD_|BD_|AM_|LG_|WP_|hkp[A-Z]|hkpPhysics|Physics|ChrPhys|\.partsbnd|%s\.chrbnd|%s\.partsbnd|hkaRagdoll|hkaSkel|chrtpfbhd|parts\\|chr\\', re.I)
def off2rva(o):
    for a, b, va, n in secs:
        if a <= o < b:
            return va + (o - a), n
    return None, None
out = []
for m in re.finditer(rb'[\x20-\x7e]{4,}', data):
    s = m.group().decode('ascii')
    if pat.search(s):
        r, n = off2rva(m.start()); out.append(('A', r, n, s))
for m in re.finditer(rb'(?:[\x20-\x7e]\x00){4,}', data):
    s = m.group().decode('utf-16le')
    if pat.search(s):
        r, n = off2rva(m.start()); out.append(('W', r, n, s))
out.sort(key=lambda x: (x[1] or 0))
with open(OUT, "w", encoding="utf-8") as f:
    for t, r, n, s in out:
        f.write(f"{t} {hex(r) if r else '-'} {n} {s[:160]}\n")
print("hits", len(out))
