"""Stage a10_DrawParam variants built from the LIVE param/DrawParam/a10_DrawParam.parambnd.dcx.

Variant A  (fog45)        : the white-backdrop fix. a10 FogBank 45 and LightScatteringBank 45 (used only by
                            the three m0002B1 parts) back to QLOC's 'B1基本_1' (a clone of row 10), converted
                            the way convert.py converts row 10. convert.py had id-matched DSR row 45 to PTDE
                            row 45 = 'PolyG-' (white fog, begin 50 / end 100 m, max 100%).
Variant B  (fog45_sh600)  : A + ShadowBank 10 (Burg) endDist 200 -> 600, fade 540..600 m.
Variant C  (fog45_sh1000) : A + ShadowBank 10 endDist 200 -> 1000, fade 900..1000 m (covers m0002B1).

    py -3 a10_param_fix.py
Built from the CONVERTED a10 bundle (002f8abf: drawparam_current_2026-11-22/, = staging_bloom/, the set that
was live until the lead reverted the DrawParams to vanilla at 20:42) -> staging_params/<variant>/..., and the
shadow-only variants from the vanilla a10 (bac8c4c8, live now) -> staging_params/vanilla_<variant>/...
manifest: staging_params/manifest.json (base md5, staged md5, field changes). Never writes into the game folder.
"""
import os, sys, json, hashlib, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
GAME = os.path.dirname(MOD)
sys.path.insert(0, os.path.join(MOD, 'drawparam_compare'))
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import paramlib
import souls_io as S

CONVERTED = os.path.join(MOD, 'drawparam_current_2026-11-22', 'a10_DrawParam.parambnd.dcx')
VANILLA = os.path.join(MOD, 'drawparam_backup_2026-11-22', 'a10_DrawParam.parambnd.dcx')
OUT = os.path.join(HERE, 'staging_params')
BASES = {'': (CONVERTED, '002f8abf3131831c974cb91b3f2119fa'), 'vanilla_': (VANILLA, 'bac8c4c801ca5bbb37f82d76f0d5d849')}

FOG45 = dict(fogBeginZ=0, fogEndZ=100, degRotZ=0, degRotW=33, colR=99, colG=139, colB=156, colA=100)  # = live row 10
LS45 = dict(sunRotX=58, sunRotY=-19, distanceMul=230, sunR=245, sunG=245, sunB=255, sunA=75, lsHGg=0.66,
            lsBetaRay=7.0, lsBetaMie=0.7, blendCoef=65, reflectanceR=195, reflectanceG=210, reflectanceB=255,
            reflectanceA=100)  # = vanilla DSR row 45 = live row 10
SH600 = dict(endDist=600.0, fadeBeginDist=540.0, fadeDist=60.0)
SH1000 = dict(endDist=1000.0, fadeBeginDist=900.0, fadeDist=100.0)
VANILLA_VARIANTS = {'sh600': {('ShadowBank', 10): SH600}, 'sh1000': {('ShadowBank', 10): SH1000}}
VARIANTS = {
    'fog45': {('FogBank', 45): FOG45, ('LightScatteringBank', 45): LS45},
    'fog45_sh600': {('FogBank', 45): FOG45, ('LightScatteringBank', 45): LS45,
                    ('ShadowBank', 10): dict(endDist=600.0, fadeBeginDist=540.0, fadeDist=60.0)},
    'fog45_sh1000': {('FogBank', 45): FOG45, ('LightScatteringBank', 45): LS45,
                     ('ShadowBank', 10): dict(endDist=1000.0, fadeBeginDist=900.0, fadeDist=100.0)},
}


def rows(data, fn):
    d = os.path.join(tempfile.gettempdir(), 'a10_param_fix'); os.makedirs(d, exist_ok=True)
    p = os.path.join(d, fn); open(p, 'wb').write(data)
    return paramlib.read_param(p, 'dsr')[1]


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    man = {}
    for prefix, (path, want) in BASES.items():
        build(prefix, path, want, VARIANTS if not prefix else VANILLA_VARIANTS, man)
    json.dump(man, open(os.path.join(OUT, 'manifest.json'), 'w', encoding='utf-8'), indent=1, ensure_ascii=False)


def build(prefix, path, want, variants, man):
    raw = open(path, 'rb').read()
    live_md5 = hashlib.md5(raw).hexdigest()
    assert live_md5 == want, (path, live_md5, want)
    hdr, bnd = S.dcx_read(raw)
    ents = S.bnd3_read(bnd)
    for vname, edits in variants.items():
        vname = prefix + vname
        repl, changes = {}, []
        for i, e in enumerate(ents):
            fn = e['name'].replace(chr(92), '/').split('/')[-1]
            bank = paramlib.bank_of(fn)
            mine = {rid: v for (b, rid), v in edits.items() if b == bank}
            if not mine:
                continue
            data = bytearray(e['data'])
            before = {r['id']: r for r in rows(e['data'], fn)}
            for rid, vals in mine.items():
                paramlib.write_fields(data, before[rid]['_off'], bank, 'dsr', vals)
            after = {r['id']: r for r in rows(bytes(data), fn)}
            for rid in before:
                for k in before[rid]['vals']:
                    a, b = before[rid]['vals'][k], after[rid]['vals'][k]
                    if a != b:
                        assert rid in mine and k in mine[rid], (fn, rid, k)
                        changes.append(dict(bank=bank, row=rid, field=k, base=a, staged=b))
            repl[i] = bytes(data)
        new = S.dcx_write(hdr, S.bnd3_rebuild(bnd, repl))
        out = os.path.join(OUT, vname, 'param', 'DrawParam', 'a10_DrawParam.parambnd.dcx')
        os.makedirs(os.path.dirname(out), exist_ok=True)
        open(out, 'wb').write(new)
        man[vname] = dict(file='param/DrawParam/a10_DrawParam.parambnd.dcx', base=os.path.relpath(path, MOD), base_md5=live_md5,
                          staged_md5=hashlib.md5(new).hexdigest(), changes=changes)
        print(vname, man[vname]['staged_md5'], len(changes), 'fields')
        for c in changes:
            print('   %s %d %s: %s -> %s' % (c['bank'], c['row'], c['field'], c['base'], c['staged']))


if __name__ == '__main__':
    main()
