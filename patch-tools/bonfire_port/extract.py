"""Extract the SFX bnds of DSR and PTDE into bonfire_port/work/{dsr,ptde}/<bnd>/ for inspection.
usage: py -3 extract.py [bnd basename ...]   (default: CommonEffects)"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
WORK = os.path.join(HERE, 'work')


def dump(tag, name, raw):
    d = S.dcx_any(raw)
    out = os.path.join(WORK, tag, name)
    os.makedirs(out, exist_ok=True)
    ents = S.bnd3_read(d)
    with open(os.path.join(out, '_index.txt'), 'w', encoding='utf-8') as f:
        for e in ents:
            f.write('%s\t%d\t%s\n' % (e['id'], len(e['data']), e['name']))
            fn = e['name'].replace('\\', '/').split('/')[-1]
            open(os.path.join(out, fn), 'wb').write(e['data'])
    print(tag, name, 'header', d[:0x20].hex(), 'entries', len(ents))


if __name__ == '__main__':
    names = sys.argv[1:] or ['CommonEffects']
    arc = S.PtdeArchive(PTDE)
    for n in names:
        fn = 'FRPG_SfxBnd_%s.ffxbnd' % n
        p = os.path.join(GAME, 'sfx', fn + '.dcx')
        if os.path.exists(p):
            dump('dsr', n, open(p, 'rb').read())
        r = arc.read('/sfx/' + fn)
        if r:
            dump('ptde', n, r)
        else:
            print('ptde: missing', fn)
