"""Silver Knight PTDE pilot (2026-11-24; user: "PTDE albedo always matched, spec quantity and response from PTDE").
Puts the PTDE-level SK albedos (the pre-sk_bright DDS from chr_albedo_fix/sk_backup, measured 1.01x PTDE mean) back
into the CURRENT live archives (all *_9560* parts + WP_A_0212). Spec / normal / gloss maps stay as installed.
Reflection no longer depends on albedo brightness once the PTDE spec mode is on
(metal_roughness_patch/ptde_specmode_patch.py + DLL [Gloss] PtdeSpec).
c2410 (enemy SK, C_Metal MTD, untagged) is NOT in this lane: the spec mode only covers tagged P_Metal so far.
    py -3 sk_ptde.py stage          -> staged_sk/ (generic manifest; install_lanes.py install|restore sk)
"""
import sys, os, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import pack

SRC = os.path.join(HERE, '..', 'chr_albedo_fix', 'sk_backup', 'parts')
NAMES = ['AM_A_9560', 'BD_A_9560_1', 'BD_A_9560_2', 'HD_A_9560', 'LG_F_9560_LG_M_9560', 'LG_M_9560', 'WP_A_0212']


def albedos():
    out = {}
    for f in sorted(os.listdir(SRC)):
        t, _ = load_archive(os.path.join(SRC, f))
        for n in NAMES:
            if n in t:
                d = t[n]['dds']
                assert out.get(n, ('albedo', d))[1] == d, n      # same picture in every copy
                out[n] = ('albedo', d)
    assert sorted(out) == sorted(NAMES), sorted(out)
    return out


def stage():
    root = os.path.join(HERE, 'staged_sk')
    pack.STAGE = os.path.join(root, 'parts'); pack.MAN = os.path.join(root, 'manifest_dict.json')
    pack.new_textures = albedos
    pack.build()
    man = json.load(open(pack.MAN))
    lst = [dict(staged='parts/' + f, live='parts/' + f, live_md5=m['live'], staged_md5=m['staged'], textures=m['textures'])
           for f, m in man.items()]
    json.dump(lst, open(os.path.join(root, 'manifest.json'), 'w'), indent=1)
    print('generic manifest:', len(lst), [(e['live'], e['textures']) for e in lst])


if __name__ == '__main__':
    stage()
