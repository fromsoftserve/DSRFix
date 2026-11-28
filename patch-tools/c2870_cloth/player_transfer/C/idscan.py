import pefile, re, bisect, collections
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
EXE = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/C/dsr.exe"
pe = pefile.PE(EXE, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
IB = pe.OPTIONAL_HEADER.ImageBase
funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
fs = [f[0] for f in funcs]
def fof(r):
    i = bisect.bisect_right(fs, r)-1
    return fs[i] if i>=0 and r < funcs[i][1] else None
text = [s for s in pe.sections if s.Name.rstrip(b'\0')==b'.text'][0]
code = open(EXE,'rb').read()[text.PointerToRawData: text.PointerToRawData+text.SizeOfRawData]
md = Cs(CS_ARCH_X86, CS_MODE_64); md.skipdata=True
vals = {200:'c200',300:'c300',500:'c500',700:'c700',800:'c800'}
hexv = {int(f'0x{v:x}',16): n for v,n in [(200,''),(300,''),(500,''),(700,''),(800,'')]}
res = collections.defaultdict(lambda: collections.Counter())
pat = re.compile(r'(?<![0-9a-fx])0x(c8|12c|1f4|2bc|320)(?![0-9a-f])')
map_ = {'c8':'200','12c':'300','1f4':'500','2bc':'700','320':'800'}
for ins in md.disasm(code, IB+text.VirtualAddress):
    s = ins.op_str
    if ins.mnemonic in ('cmp','mov','sub','add','lea','test','imul') and pat.search(s):
        f = fof(ins.address-IB)
        for m in pat.finditer(s):
            res[f][map_[m.group(1)]] += 1
rows = [(f, c) for f, c in res.items() if f and len(c) >= 2]
print("funcs with >=2 of the id-ish immediates:", len(rows))
for f, c in sorted(rows, key=lambda x: -len(x[1]))[:60]:
    print(hex(f), dict(c))
