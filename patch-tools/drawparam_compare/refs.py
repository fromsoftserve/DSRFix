"""Collect DrawParam row IDs referenced by MSB parts (DSR loose MSBs and PTDE dvdbnd MSBs) -> out/used_rows.json"""
import os, sys, json, glob
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'metal_roughness_patch'))
from msb1 import Msb1
from souls_io import PtdeArchive, dcx_any
HERE = os.path.dirname(os.path.abspath(__file__))
DSRMAP = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\map\MapStudio'
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
KEYS = dict(light='LightBank', fog='FogBank', scatter='LightScatteringBank', lensflare='LensFlareBank',
            shadow='ShadowBank', dof='DofBank', tonemap='ToneMapBank', tonecorrect='ToneCorrectBank', lantern='PointLightBank')
def prefix(mapname):
    aa, bb = mapname[1:3], int(mapname[4:6])
    return 'a%s' % aa, ('m%s_%d_' % (aa, bb) if (aa == '15' and bb == 1) else 'm%s_' % aa)
used = {}
def add(game, mapname, msb):
    area, pre = prefix(mapname)
    for p in msb.parts:
        for k, bank in KEYS.items():
            v = p[k]
            if v == 255: continue
            d = used.setdefault(game, {}).setdefault(area + '/' + pre + bank + '.param', {})
            d.setdefault(str(v), {}).setdefault(p['type'], 0)
            d[str(v)][p['type']] += 1
names = []
for f in sorted(glob.glob(os.path.join(DSRMAP, 'm1*.msb'))):
    n = os.path.basename(f)[:-4]; names.append(n)
    add('dsr', n, Msb1(open(f, 'rb').read()))
arc = PtdeArchive(PTDE)
for n in names:
    raw = arc.read('/map/MapStudio/%s.msb' % n)
    if raw is None: print('PTDE missing', n); continue
    add('ptde', n, Msb1(dcx_any(raw)))
json.dump(used, open(os.path.join(HERE, 'out', 'used_rows.json'), 'w'), indent=1)
for g in used:
    for k in sorted(used[g]):
        if 'ToneMap' in k or 'LightBank' in k:
            print(g, k, sorted(map(int, used[g][k])))

# ---- part-level pairing: same part name in PTDE and DSR MSB -> (ptde row, dsr row) per bank
pairs = {}
for n in names:
    raw = arc.read('/map/MapStudio/%s.msb' % n)
    if raw is None: continue
    pm = {p['name']: p for p in Msb1(dcx_any(raw)).parts}
    dm = {p['name']: p for p in Msb1(open(os.path.join(DSRMAP, n + '.msb'), 'rb').read()).parts}
    area, pre = prefix(n)
    for name, dp in dm.items():
        pp = pm.get(name)
        if pp is None: continue
        for k, bank in KEYS.items():
            a, b = pp[k], dp[k]
            if a == 255 and b == 255: continue
            key = '%s/%s%s.param' % (area, pre, bank)
            d = pairs.setdefault(key, {})
            pk = '%d>%d' % (a, b)
            e = d.setdefault(pk, dict(count=0, types={}, maps=set()))
            e['count'] += 1; e['types'][dp['type']] = e['types'].get(dp['type'], 0) + 1; e['maps'].add(n)
for k in pairs:
    for pk in pairs[k]: pairs[k][pk]['maps'] = sorted(pairs[k][pk]['maps'])
json.dump(pairs, open(os.path.join(HERE, 'out', 'part_pairs.json'), 'w'), indent=1)
for k in sorted(pairs):
    if 'ToneMap' in k or 'm10_LightBank' in k:
        print(k, {pk: v['count'] for pk, v in pairs[k].items()})
