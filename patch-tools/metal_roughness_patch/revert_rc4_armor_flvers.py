"""Put vanilla DSR FLVERs back into armor parts archives whose FLVERs RC4 edited.

RC4's armor FLVERs select the PTDE-style (spec/gloss) material path, which reads our packed
rough/metal/mask `_s` maps as a spec colour (green armor). For every AM/BD/HD/LG archive
where RC4 changed a FLVER:
  * FLVER entries        -> vanilla (pre-RC4) bytes
  * `_s` textures        -> ours (archives in parts_manifest) or vanilla (others)
  * everything else      -> as installed (RC4 albedo/normal maps)
Vanilla textures missing from the result are reported (and the archive is skipped).

    py -3 revert_rc4_armor_flvers.py [--install]
"""
import argparse, hashlib, json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

HERE = os.path.dirname(os.path.abspath(__file__))
GAME_PARTS = os.path.normpath(os.path.join(HERE, '..', '..', 'parts'))
RC4 = r'D:\download\Dark Souls Re-Remastered RC4 02062026\parts'
BAK = os.path.join(HERE, '..', 'rc4_backup', 'parts')
MANIFEST = os.path.join(HERE, 'original', 'parts_manifest.json')
LOG = os.path.join(HERE, 'build', 'rc4_armor_flver_revert.json')
ARMOR = ('AM_', 'BD_', 'HD_', 'LG_')


def md5(b):
    return hashlib.md5(b).hexdigest()


def short(n):
    return n.replace('\\', '/').split('/')[-1]


def tex_of(d):
    out = {}
    for e in S.bnd3_read(d):
        if e['data'][:4] == b'TPF\0':
            t = e['data']
            for x in S.tpf_read(t):
                o = 0x10 + x['_k'] * 0x14
                out[x['name']] = (x['format'], t[o + 10], x['dds'])
    return out


def rebuild(cur_raw, van_raw, owned):
    header, d = S.dcx_read(cur_raw)
    vd = S.dcx_read(van_raw)[1]
    vfl = {short(e['name']): e['data'] for e in S.bnd3_read(vd) if short(e['name']).lower().endswith('.flver')}
    vtex = tex_of(vd)
    ents = S.bnd3_read(d)
    repl, info = {}, {'flver': [], 's_from_vanilla': [], 'missing_vanilla_tex': []}
    for i, e in enumerate(ents):
        n = short(e['name'])
        if n.lower().endswith('.flver'):
            if n not in vfl:
                raise SystemExit('no vanilla FLVER %s' % n)
            if e['data'] != vfl[n]:
                repl[i] = vfl[n]; info['flver'].append(n)
        elif e['data'][:4] == b'TPF\0' and not owned:
            tr = {x['name']: vtex[x['name']][::2] for x in S.tpf_read(e['data'])
                  if x['name'].endswith('_s') and x['name'] in vtex and x['dds'] != vtex[x['name']][2]}
            if tr:
                out = bytearray(S.tpf_rebuild(e['data'], tr))
                for x in S.tpf_read(bytes(out)):
                    if x['name'] in tr:
                        out[0x10 + x['_k'] * 0x14 + 10] = vtex[x['name']][1]
                repl[i] = bytes(out); info['s_from_vanilla'] += sorted(tr)
    new = S.dcx_write(header, S.bnd3_rebuild(d, repl))
    have = tex_of(S.dcx_read(new)[1])
    info['missing_vanilla_tex'] = sorted(set(vtex) - set(have))
    # verify: FLVERs == vanilla, non-FLVER non-TPF entries unchanged
    for e0, e1 in zip(ents, S.bnd3_read(S.dcx_read(new)[1])):
        n = short(e0['name'])
        if n.lower().endswith('.flver'):
            assert e1['data'] == vfl[n]
        elif e0['data'][:4] != b'TPF\0':
            assert e1['data'] == e0['data']
    return new, info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--install', action='store_true')
    ap.add_argument('--prefixes', default='AM_,BD_,HD_,LG_', help='archive name prefixes to process')
    ap.add_argument('--list', required=True, help='json {archive: [changed flvers]} from the RC4 scan')
    a = ap.parse_args()
    man = json.load(open(MANIFEST))
    todo = [f for f in json.load(open(a.list)) if f.startswith(tuple(a.prefixes.split(',')))]
    log = json.load(open(LOG)) if os.path.exists(LOG) else {}
    for f in sorted(todo):
        owned = f in man
        van = os.path.join(HERE, 'original', 'parts', f) if owned else os.path.join(BAK, f)
        g = os.path.join(GAME_PARTS, f)
        cur = open(g, 'rb').read()
        if owned:
            assert md5(cur) == man[f]['built'], f + ': game file is not our merged build'
        else:
            assert md5(cur) == md5(open(os.path.join(RC4, f), 'rb').read()), f + ': game file is not RC4'
        new, info = rebuild(cur, open(van, 'rb').read(), owned)
        if info['missing_vanilla_tex']:
            print('SKIP %s: vanilla textures missing %s' % (f, info['missing_vanilla_tex'][:5]))
            continue
        info.update(owned=owned, before=md5(cur), after=md5(new))
        log[f] = info
        if a.install:
            os.makedirs(os.path.join(HERE, 'build', 'parts'), exist_ok=True)
            if owned:
                prior = man[f].setdefault('prior', [])
                if man[f]['built'] not in prior:
                    prior.append(man[f]['built'])
                man[f]['built'] = md5(new)
                open(os.path.join(HERE, 'build', 'parts', f), 'wb').write(new)
                json.dump(man, open(MANIFEST, 'w'), indent=1)
            open(g, 'wb').write(new)
            assert md5(open(g, 'rb').read()) == md5(new)
        json.dump(log, open(LOG, 'w'), indent=1)
        print('%s %-28s flver %d  _s<-vanilla %d' % ('OK ' if a.install else 'dry', f, len(info['flver']), len(info['s_from_vanilla'])))


if __name__ == '__main__':
    main()
