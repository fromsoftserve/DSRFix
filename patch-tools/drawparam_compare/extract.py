"""Extract DrawParam bundles from DSR (loose) and PTDE (dvdbnd) into raw/{dsr,ptde}/<area>/<param>.param. Read-only on games."""
import sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch'))
from souls_io import bnd3_read, maybe_dcx, dcx_any, PtdeArchive
HERE = os.path.dirname(os.path.abspath(__file__))
DSR = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\param\DrawParam'
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
AREAS = ['a10','a11','a12','a13','a14','a15','a16','a17','a18','a99','default']
def dump(game, area, bnd):
    d = os.path.join(HERE, 'raw', game, area); os.makedirs(d, exist_ok=True)
    for e in bnd3_read(bnd):
        n = e['name'].replace(chr(92),'/').split('/')[-1]
        open(os.path.join(d, n), 'wb').write(e['data'])
        print(game, area, e['id'], n, len(e['data']))
for a in AREAS:
    p = os.path.join(DSR, a + '_DrawParam.parambnd.dcx')
    dump('dsr', a, maybe_dcx(open(p,'rb').read()))
arc = PtdeArchive(PTDE)
for a in AREAS:
    raw = None
    for path in ['/param/DrawParam/%s_DrawParam.parambnd' % a, '/param/drawparam/%s_drawparam.parambnd' % a]:
        raw = arc.read(path)
        if raw: break
    if raw is None:
        print('PTDE missing', a); continue
    dump('ptde', a, dcx_any(raw))
