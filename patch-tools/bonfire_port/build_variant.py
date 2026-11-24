"""Build the PTDE-bonfire variant of DSR's FRPG_SfxBnd_CommonEffects.ffxbnd.dcx.

The variant is the vanilla DSR bnd with only the bonfire effects (f00900xx.ffx) replaced by PTDE's,
converted to DSR's 64-bit FXR1 layout by fxr1tool (see bonfire-port.md). Every other entry, the BND3 header,
entry table, names and IDs are kept; textures and models are not touched (the PTDE effects' textures exist
in DSR under the same ids with the same art; the models are byte-identical).

usage: py -3 -I build_variant.py [--mult M] [--keep-dsr-light] [--out DIR]
  --mult M          DS1R colour-mod multiplier for the converted particles (default 1 = PTDE brightness)
  --keep-dsr-light  keep DSR's lit-bonfire light effect f0090006 instead of PTDE's
Output: <out>/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx (+ build_report.json). Never writes to the
game's sfx folder."""
import argparse, hashlib, json, os, struct, subprocess, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S

GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PTDE = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'
SRC = os.path.join(GAME, 'sfx', 'FRPG_SfxBnd_CommonEffects.ffxbnd.dcx')
TOOL = os.path.join(HERE, 'fxr1tool', 'bin', 'fxr1tool.exe')
OUTNAME = 'FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx'

# The bonfire effects. Spawned by the engine's bonfire object update (DarkSoulsRemastered.exe 0x1404cd1a0..
# 0x1404cd960, see bonfire-port.md): 90000 unlit / base state, 90001-90004 lit at kindle level 1-4,
# 90006 the lit companion (the bonfire's point light), 90007 the burst on becoming lit, 90009/90010/90011
# kindle / first-light events, 90008 the bonfire warp effect (also spawned from the warp code), and 90012 the
# rest-at-bonfire effect (player TAE anim 7700). 90005 is an empty effect in both games and is not touched.
BONFIRE = [90000, 90001, 90002, 90003, 90004, 90006, 90007, 90008, 90009, 90010, 90011, 90012]


def md5(b):
    return hashlib.md5(b).hexdigest()


def base(n):
    return n.replace(chr(92), '/').split('/')[-1].lower()


def fxr_convert(ptde_bytes, mult, work, name):
    src = os.path.join(work, 'ptde_' + name)
    dst = os.path.join(work, 'dsr_' + name)
    open(src, 'wb').write(ptde_bytes)
    r = subprocess.run([TOOL, 'convert', src, dst, '--mult', repr(mult)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit('fxr1tool convert failed for %s:\n%s%s' % (name, r.stdout, r.stderr))
    return open(dst, 'rb').read(), r.stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--mult', type=float, default=1.0)
    ap.add_argument('--keep-dsr-light', action='store_true')
    ap.add_argument('--out', default=os.path.join(HERE, 'build'))
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    if os.path.normcase(out).startswith(os.path.normcase(os.path.join(GAME, 'sfx'))):
        raise SystemExit('refusing to write into the game sfx folder')
    work = os.path.join(out, 'ffx')
    os.makedirs(work, exist_ok=True)

    raw = open(SRC, 'rb').read()
    hdr, d = S.dcx_read(raw)
    assert S.bnd3_rebuild(d, {}) == d, 'BND3 rebuild of the vanilla bnd is not byte-identical'
    ents = S.bnd3_read(d)
    index = {base(e['name']): i for i, e in enumerate(ents)}

    arc = S.PtdeArchive(PTDE)
    pents = S.bnd3_read(S.dcx_any(arc.read('/sfx/FRPG_SfxBnd_CommonEffects.ffxbnd')))
    pindex = {base(e['name']): e for e in pents}

    ids = [i for i in BONFIRE if not (a.keep_dsr_light and i == 90006)]
    replace, report = {}, {'source': {'file': SRC, 'md5': md5(raw)}, 'mult': a.mult,
                           'keep_dsr_light': a.keep_dsr_light, 'effects': {}}
    for fid in ids:
        name = 'f%07d.ffx' % fid
        i = index[name]
        new, log = fxr_convert(pindex[name]['data'], a.mult, work, name)
        replace[i] = new
        report['effects'][name] = dict(entry=i, bnd_id=ents[i]['id'], dsr_md5=md5(ents[i]['data']),
                                       ptde_md5=md5(pindex[name]['data']), ported_md5=md5(new),
                                       ported_size=len(new), log=log)
        print('%s  dsr %6d -> ported %6d bytes   %s' % (name, len(ents[i]['data']), len(new), log.splitlines()[-1]))

    nd = S.bnd3_rebuild(d, replace)
    # DCX: same header as vanilla (DFLT); souls_io fixes the two size fields
    variant = S.dcx_write(hdr, nd)

    # ---- verification
    vh, vd = S.dcx_read(variant)
    assert vh[:0x1C] == hdr[:0x1C] and vh[0x24:] == hdr[0x24:], 'DCX header fields changed'
    assert vd[:0x20] == d[:0x20], 'BND3 header changed'
    vents = S.bnd3_read(vd)
    assert len(vents) == len(ents)
    changed = 0
    for i, (e, v) in enumerate(zip(ents, vents)):
        assert e['id'] == v['id'] and e['name'] == v['name'], 'entry %d id/name changed' % i
        if i in replace:
            assert v['data'] == replace[i]
            changed += 1
        else:
            assert v['data'] == e['data'], 'unmodified entry %d (%s) differs' % (i, e['name'])
    # header + entry table + name block identical apart from each entry's size / offset words
    _, _, has_unc, esz = S._bnd3_layout(d)
    first = min(e['_off'] for e in ents)
    def masked(buf):
        m = bytearray(buf[:first])
        for e in ents:
            m[e['_o'] + 4:e['_o'] + 12] = bytes(8)
            if has_unc:
                m[e['_o'] + esz - 4:e['_o'] + esz] = bytes(4)
        return bytes(m)
    assert masked(vd) == masked(d), 'BND3 header / entry table / names changed'
    # every ported entry re-parses as a 64-bit FXR1 (fxr1tool round trip must be byte-identical)
    for fid in ids:
        p = os.path.join(work, 'dsr_f%07d.ffx' % fid)
        r = subprocess.run([TOOL, 'roundtrip', p, p + '.rt'], capture_output=True, text=True)
        assert r.returncode == 0 and open(p + '.rt', 'rb').read() == open(p, 'rb').read(), 'roundtrip ' + p
        os.remove(p + '.rt')

    dst = os.path.join(out, OUTNAME)
    open(dst, 'wb').write(variant)
    report.update(output={'file': dst, 'md5': md5(variant), 'size': len(variant),
                          'bnd_md5': md5(nd), 'entries': len(vents), 'replaced': changed,
                          'unmodified_identical': len(vents) - changed})
    json.dump(report, open(os.path.join(out, 'build_report.json'), 'w'), indent=1)
    print('wrote %s  %d bytes  md5 %s  (%d entries, %d replaced, rest byte-identical)' % (
        dst, len(variant), md5(variant), len(vents), changed))


if __name__ == '__main__':
    main()
