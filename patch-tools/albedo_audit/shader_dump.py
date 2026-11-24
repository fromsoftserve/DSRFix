"""READ-ONLY: disassemble the diffuse path of the vanilla DSR FlverPBL map programs and the PTDE SM3 ones.
py -3 shader_dump.py <regex> -> albedo_audit/asm/{dsr,ptde}/<name>.asm"""
import sys, os, re
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import patch_shaders as P, souls_io as S
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
pat = re.compile(sys.argv[1]); lst = '--list' in sys.argv
def dump(tag, ents):
    out = os.path.join(HERE, 'asm', tag); os.makedirs(out, exist_ok=True)
    for name, blob in ents:
        if not pat.search(name): continue
        print(tag, name, len(blob))
        if lst: continue
        p = blob.find(b'DXBC')
        b = blob[p:] if p >= 0 else blob
        try: txt = P.disassemble(b)
        except Exception as ex: txt = 'ERR %s' % ex
        open(os.path.join(out, name + '.asm'), 'w').write(txt)
d = S.maybe_dcx(open(os.path.join(HERE, '..', 'metal_roughness_patch', 'original', 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'), 'rb').read())
dump('dsr', [(e['name'].split(chr(92))[-1], e['data']) for e in S.bnd3_read(d)])
pa = S.PtdeArchive(PTDE)
raw = pa.read('/shader/FRPG_Flver_fpo.shaderbnd')
dump('ptde', [(e['name'].split(chr(92))[-1], e['data']) for e in S.bnd3_read(S.dcx_any(raw))])
