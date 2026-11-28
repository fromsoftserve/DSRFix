import re
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
data = open(EXE,'rb').read()
import pefile
pe = pefile.PE(EXE, fast_load=True)
secs=[(s.PointerToRawData, s.PointerToRawData+s.SizeOfRawData, s.VirtualAddress) for s in pe.sections]
def rva(o):
    for a,b,va in secs:
        if a<=o<b: return hex(va+o-a)
for pat,label in [(rb'_c\x00\.\x00h\x00k\x00x', 'W _c.hkx'), (rb'_c\.hkx', 'A _c.hkx'), (rb'_c\x00', 'W _c'), (rb'\x00\x00_c\x00\x00', 'W _c ctx'), (rb'%s_c', 'A %s_c'), (rb'c\x00%\x00s\x00_\x00c', 'W c%s_c'),(rb'%\x00s\x00_\x00c\x00\.\x00', 'W %s_c.'), (rb'hkx\x00\x00', 'A hkx')]:
    for m in list(re.finditer(pat, data))[:10]:
        print(label, rva(m.start()), data[m.start()-20:m.start()+40])
