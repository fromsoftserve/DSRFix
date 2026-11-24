"""PTDE -> DSR DrawParam converter. Writes STAGING copies only (drawparam_compare/staging/...), never the game folder.

    py -3 convert.py                       # all areas, default options
    py -3 convert.py --areas a10 --exposure-ev 2 --fps 60
    py -3 convert.py --identity            # self-test: rebuild with no changes, must equal vanilla bytes
    py -3 convert.py --groups tonemap,fog  # only some banks (see GROUPS)
    py -3 convert.py --groups bloom_ptde --out staging_bloom --csv proposed_values_bloom.csv
                                           # PTDE bloom fields for the DLL's [Bloom] Mode=1, on top of the
                                           # bundles currently in the game folder (../bloom-ptde-vs-dsr.md)

For every DSR row the PTDE source row is the one the same MSB parts point at in PTDE (out/part_pairs.json,
dominant pair by part count). A DSR row that DSR MSB parts reference but that has NO part pairing (parts that
exist only in DSR/RC4) never takes PTDE's same-id row (2026-11-22 fix: a10
Fog/Scatter 45 'B1基本_1', used only by the RC4 backdrop m0002B1, had taken PTDE 45 'PolyG-' = white 100 % fog).
Instead (clone_source): if its vanilla DSR values are identical to those of other DSR rows of the same bank that
ARE paired, and all of those rows agree on one PTDE source, it is converted from that source (QLOC cloned rows,
e.g. 45 = copy of 10); otherwise it keeps its vanilla DSR values. Decisions: out/<csv>_fallback.csv.
Rows no DSR MSB part references keep the same-id mapping (if events/scripts select them, they select the same id
in both games). Pass --same-id-fallback for the old behaviour everywhere.
Formulas and their confidence: see ../drawparam-ptde-vs-dsr.md.
"""
import os, sys, json, csv, struct, argparse, math, re, xml.etree.ElementTree as ET
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import paramlib
from tonemodel import H, W, hable_gain
from souls_io import dcx_read, dcx_write, bnd3_read, bnd3_rebuild

DSR_DIR = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED\param\DrawParam'
GAME_ROOTS = [os.path.normcase(r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'),
              os.path.normcase(r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition')]
AREAS = ['a10', 'a11', 'a12', 'a13', 'a14', 'a15', 'a16', 'a17', 'a18', 'a99', 'default']
# bloom = the old Mode=0 approximation (threshold/weight solved for DSR's pre-exposure bloom);
# bloom_ptde = copy PTDE's six bloom fields verbatim, exact for dsr_tonemap.ini [Bloom] Mode=1 (not in the default set)
GROUPS = ['tonemap', 'bloom', 'light', 'fog', 'scatter', 'tonecorrect', 'shadow', 'dof', 'lensflare', 'pointlight']

# ---------------------------------------------------------------- engine constants (from the DSR runtime capture)
BLOOM_MUL = 0.16          # m_dbgBloomStrengthMultiplier: captured bloomW = bloomMul/100 * 0.16
AMBIENT_STRENGTH = 1.5    # m_dbgAmbientStrength: captured HemAmbCol = 1.5 * ((c/255)*(a/100))^2.2
ADAPT_K_DSR = 0.029146    # CalcAdaptedLum_PBL: blend/frame = 1 - 2^(-0.029146 * adaptSpeed), no dt
ADAPT_K_PTDE = 0.874390364  # CalcAdaptedLum (PTDE): 1 - 2^(-0.87439 * c54.x); 0.87439/0.029146 = 30.0
L_REF_LIN = 0.0096        # median measured (linear geo-mean) scene luminance, 12385 captured DSR frames
BG_DISPLAY = 0.30         # bloom matching: display value of the background the halo lands on


def ranges(game, bank):
    sub = 'DS1R' if game == 'dsr' else 'DS1'
    root = ET.parse(os.path.join(paramlib.PDX, sub, 'Defs', bank + '.xml')).getroot()
    out = {}
    for f in root.iter('Field'):
        name = re.match(r'\w+\s+(\w+)', f.get('Def')).group(1)
        mn, mx = f.findtext('Minimum'), f.findtext('Maximum')
        out[name] = (float(mn) if mn else None, float(mx) if mx else None)
    return out


TYPE_RANGE = {'s8': (-128, 127), 'u8': (0, 255), 's16': (-32768, 32767), 'u16': (0, 65535)}


def lin(c, a):
    return max(0.0, c / 255.0 * a / 100.0) ** 2.2


# ---------------------------------------------------------------- per-bank conversion: (ptde vals, dsr vals) -> new dsr vals
def conv_tonemap(p, d, o, notes):
    n = {}
    if not (p['grayKeyValue'] > 1e-3 and p['maxAdapredLum'] > 1e-4 and p['minAdaptedLum'] >= 0):
        notes.append('PTDE row is an unused/zero filler row: kept DSR values')
        return n
    if 'tonemap' in o.groups:
        G = hable_gain(o.x_ref)
        n['grayKeyValue'] = G * p['grayKeyValue'] ** 2.2 / 2 ** o.exposure_ev
        n['minAdaptedLum'] = p['minAdaptedLum'] ** 2.2
        n['maxAdapredLum'] = p['maxAdapredLum'] ** 2.2
        # PTDE: per-frame blend with c54.x = speed*dt (dt = 1/30 at PTDE's 30 fps); DSR: per frame, no dt
        n['adaptSpeed'] = p['adaptSpeed'] * (ADAPT_K_PTDE / 30.0) / ADAPT_K_DSR * (30.0 / o.fps)
    if 'bloom_ptde' in o.groups:
        # [Bloom] Mode=1 runs PTDE's bloom math: threshold on the exposed gamma image (bloomBegin/100), display-space
        # add with bloomMul/100 (the DLL divides out the engine's x0.16), same near/far depth lerp. PTDE s8 -> DSR s16,
        # same units, so the conversion is the identity.
        for f in ('bloomBegin', 'bloomMul', 'bloomBeginFar', 'bloomMulFar', 'bloomNearDist', 'bloomFarDist'):
            n[f] = p[f]
    if 'bloom' in o.groups:
        Lg = L_REF_LIN ** (1 / 2.2)
        Ep = p['grayKeyValue'] / (min(max(Lg, p['minAdaptedLum']), p['maxAdapredLum']) + 0.001)
        key_d = n.get('grayKeyValue', d['grayKeyValue'])
        mn_d, mx_d = n.get('minAdaptedLum', d['minAdaptedLum']), n.get('maxAdapredLum', d['maxAdapredLum'])
        Ed = key_d / (min(max(L_REF_LIN, mn_d), mx_d) + 1e-4) * 2 ** o.exposure_ev
        for tb, mb in (('bloomBegin', 'bloomMul'), ('bloomBeginFar', 'bloomMulFar')):
            Tp = p[tb] / 100.0
            Td = (Tp * o.ptde_encode / Ep) ** 2.2          # PTDE threshold is on the exposed gamma scene
            n[tb] = 100.0 * Td
            n[mb] = 100.0 * bloom_weight(p[mb] / 100.0, Tp, Td, Ep, Ed, o)
        for f in ('bloomNearDist', 'bloomFarDist'):
            n[f] = p[f]
    return n


def bloom_weight(wp, Tp, Td, Ep, Ed, o):
    """DSR bloom % (before the engine's x0.16) giving the same display-space halo increment as PTDE for a
    white (exposed value 1) source over a BG_DISPLAY background. Approximation, see report."""
    if wp <= 0:
        return 0.0
    src_lin = (o.ptde_encode / Ep) ** 2.2                 # pre-exposure linear value of a just-white PTDE pixel
    Bd = max(0.0, min(1.0, (src_lin - Td) / max(1e-6, 1 - Td)))
    Bp = max(0.0, min(1.0, (1.0 / o.ptde_encode - Tp) / max(1e-6, 1 - Tp)))
    target = min(1.0, BG_DISPLAY + wp * Bp)
    def disp(x): return max(0.0, min(1.0, H(x) / H(W))) ** (1 / 2.2)
    lo, hi = 0.0, 100.0                                    # exposed linear background
    for _ in range(80):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if disp(m) < BG_DISPLAY else (lo, m)
    xbg = lo
    if Bd <= 0:
        return wp / BLOOM_MUL
    lo, hi = 0.0, 1000.0
    for _ in range(80):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if disp(xbg + Ed * BLOOM_MUL * m * Bd) < target else (lo, m)
    return lo


def conv_light(p, d, o, notes):
    if 'light' not in o.groups:
        return {}
    n = {}
    for sfx in ('0', '1', '2', 's'):                      # directional + spec light: CPU (c*a)^2.2, single term -> exact
        for f in ('degRotX_', 'degRotY_', 'colR_', 'colG_', 'colB_', 'colA_'):
            if f + sfx in p:
                n[f + sfx] = p[f + sfx]
    for sfx in ('u', 'd'):                                 # hemisphere: DSR = 1.5*(c*a)^2.2 -> divide alpha by 1.5^(1/2.2)
        for f in ('colR_', 'colG_', 'colB_'):
            n[f + sfx] = p[f + sfx]
        n['colA_' + sfx] = p['colA_' + sfx] / AMBIENT_STRENGTH ** (1 / 2.2)
    g = 2 ** (-o.ibl_ev / 2.2)                             # IBL: absolute probe scale unknown (LightProbeParam.x)
    for pre in ('envDif_', 'envSpc_'):
        for f in ('colR', 'colG', 'colB'):
            n[pre + f] = p[pre + f]
        n[pre + 'colA'] = p[pre + 'colA'] * g
    return n                                               # envDif / envSpc_0..3 (cube ids) stay DSR's


def conv_fog(p, d, o, notes):
    if 'fog' not in o.groups:
        return {}
    n = {f: p[f] for f in ('fogBeginZ', 'fogEndZ', 'degRotZ', 'degRotW')}
    # DSR linearises FogCol on the CPU but the shader lerps fog AFTER pow(1/2.2): pre-compensate so that
    # ((c'/255)*(a'/100))^2.2 == (c/255)*(a/100)  ->  a' = 100, c' = 255*((c/255)*(a/100))^(1/2.2)
    for f in ('colR', 'colG', 'colB'):
        n[f] = 255.0 * max(0.0, p[f] / 255.0 * p['colA'] / 100.0) ** (1 / 2.2)
    n['colA'] = 100
    return n


def copy_from_ptde(fields, group):
    def f(p, d, o, notes):
        return {k: p[k] for k in fields if k in p} if group in o.groups else {}
    return f


CONV = {
    'ToneMapBank': conv_tonemap,
    'LightBank': conv_light,
    'FogBank': conv_fog,
    'LightScatteringBank': copy_from_ptde(['sunRotX', 'sunRotY', 'distanceMul', 'sunR', 'sunG', 'sunB', 'sunA', 'lsHGg',
                                           'lsBetaRay', 'lsBetaMie', 'blendCoef', 'reflectanceR', 'reflectanceG',
                                           'reflectanceB', 'reflectanceA'], 'scatter'),
    'ToneCorrectBank': copy_from_ptde(['brightnessR', 'brightnessG', 'brightnessB', 'contrastR', 'contrastG', 'contrastB',
                                       'saturation', 'hue'], 'tonecorrect'),
    'ShadowBank': copy_from_ptde(['lightDegRotX', 'lightDegRotY', 'densityRatio', 'colR', 'colG', 'colB'], 'shadow'),
    'DofBank': copy_from_ptde(['farDofBegin', 'farDofEnd', 'farDofMul', 'nearDofBegin', 'nearDofEnd', 'nearDofMul',
                               'dispersionSq'], 'dof'),
    'LensFlareBank': copy_from_ptde(['texId', 'isFlare', 'enableRoll', 'enableScale', 'locateDistRate', 'texScale',
                                     'colR', 'colG', 'colB', 'colA'], 'lensflare'),
    'LensFlareExBank': copy_from_ptde(['lightDegRotX', 'lightDegRotY', 'colR', 'colG', 'colB', 'colA', 'lightDist'], 'lensflare'),
    'PointLightBank': copy_from_ptde(['dwindleBegin', 'dwindleEnd', 'colR', 'colG', 'colB', 'colA'], 'pointlight'),
    # EnvLightTexBank (identical in both games; DSR mostly uses baked GI probes) and LodBank: kept as DSR's.
}


AMBIG = []
FALLBACK = []


def clone_source(rid, drows, smap):
    """PTDE source for an unpaired DSR row that is a verbatim clone of paired DSR rows (all agreeing), else None."""
    me = drows[rid]['vals']
    srcs = {smap[o] for o, r in drows.items() if o != rid and o in smap and r['vals'] == me}
    return (srcs.pop(), sorted(o for o, r in drows.items() if o != rid and o in smap and r['vals'] == me))         if len(srcs) == 1 else (None, [])


def per_drawable(key):
    return key.endswith('_LightBank.param') or key.endswith('PointLightBank.param')


def source_map(pairs, key, ptde_ids):
    """dsr row id -> ptde row id, from the dominant MSB part pairing weighted by Collision parts (collisions select
    the active DrawParam set; all parts as a tie-break / fallback); fallback: same id.
    DSR rows fed by several PTDE rows are logged to out/source_ambiguity.csv."""
    cand = {}
    for pk, info in pairs.get(key, {}).items():
        a, b = map(int, pk.split('>'))
        if a in ptde_ids:
            col = info['types'].get('Collision', 0)
            # per-drawable banks (each part carries its own light id): weight by all parts; screen-wide banks
            # (tone map, fog, scatter, DOF, ...) are selected by the collision the player is on
            w = info['count'] if per_drawable(key) else col
            cand.setdefault(b, []).append((w, info['count'], a))
    out = {}
    for b, lst in cand.items():
        lst.sort(reverse=True)
        out[b] = lst[0][2]
        tot = sum(c for c, _, _ in lst) or 1
        if len(lst) > 1 and lst[1][0] > 0:
            AMBIG.append(dict(file=key, dsr_row=b, chosen_ptde_row=lst[0][2],
                              shares=' '.join('%d:%d%%' % (a, round(100 * c / tot)) for c, _, a in lst if c)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--areas', default=','.join(AREAS))
    ap.add_argument('--groups', default=','.join(GROUPS))
    ap.add_argument('--exposure-ev', type=float, default=0.0, help='ExposureEV the DLL will apply on top (dsr_tonemap.ini); key is divided by 2^EV')
    ap.add_argument('--fps', type=float, default=60.0)
    ap.add_argument('--x-ref', type=float, default=0.18, help='display-linear value at which the Hable curve is matched to PTDE')
    ap.add_argument('--ibl-ev', type=float, default=0.0, help='EV to remove from DSR IBL (envDif/envSpc colA); probe scale is unknown')
    ap.add_argument('--ptde-encode', type=float, default=1.0, help='PTDE c135.y (scene encode range); not captured, 1 assumed')
    ap.add_argument('--identity', action='store_true')
    ap.add_argument('--same-id-fallback', action='store_true', help='old behaviour: unpaired rows take the PTDE row with the same id')
    ap.add_argument('--out', default=os.path.join(HERE, 'staging'))
    ap.add_argument('--base', default=DSR_DIR, help='bundles to build on (default: the game folder, read only)')
    ap.add_argument('--csv', default='proposed_values.csv', help='change table name under out/')
    o = ap.parse_args()
    o.groups = set() if o.identity else set(o.groups.split(','))
    out_dir = os.path.abspath(os.path.join(o.out, 'param', 'DrawParam'))
    assert not any(os.path.normcase(out_dir).startswith(r) for r in GAME_ROOTS if not os.path.normcase(out_dir).startswith(os.path.normcase(HERE))), out_dir
    assert os.path.normcase(out_dir).startswith(os.path.normcase(HERE)), 'staging must live under drawparam_compare'
    os.makedirs(out_dir, exist_ok=True)
    pairs = json.load(open(os.path.join(HERE, 'out', 'part_pairs.json')))
    used_dsr = json.load(open(os.path.join(HERE, 'out', 'used_rows.json'), encoding='utf-8'))['dsr']
    table = []
    for area in o.areas.split(','):
        src = os.path.join(o.base, area + '_DrawParam.parambnd.dcx')
        raw = open(src, 'rb').read()
        hdr, bnd = dcx_read(raw)
        ents = bnd3_read(bnd)
        repl = {}
        for i, e in enumerate(ents):
            fn = e['name'].replace(chr(92), '/').split('/')[-1]
            ppath = os.path.join(HERE, 'raw', 'ptde', area, fn)
            bank = paramlib.bank_of(fn)
            data = bytearray(e['data'])
            if bank not in CONV or not os.path.exists(ppath) or not o.groups:
                continue
            tmp = os.path.join(HERE, 'raw', 'dsr', area, fn)
            _, drows, _ = paramlib.read_param(tmp, 'dsr')
            # values of the bundle we build on (may differ from vanilla raw/dsr): the change table compares to these
            os.makedirs(os.path.join(HERE, 'out', 'base_tmp'), exist_ok=True)
            btmp = os.path.join(HERE, 'out', 'base_tmp', fn)
            open(btmp, 'wb').write(e['data'])
            _, brows, _ = paramlib.read_param(btmp, 'dsr')
            os.remove(btmp)
            base_vals = {r['id']: r['vals'] for r in brows}
            _, prows, _ = paramlib.read_param(ppath, 'ptde')
            P = {r['id']: r for r in prows}
            smap = source_map(pairs, '%s/%s' % (area, fn), set(P))
            dmap = {r['id']: r for r in drows}
            rng_d = ranges('dsr', bank)
            fields, rsz = paramlib.load_def('dsr', bank)
            ftype = {f[0]: f[1] for f in fields if f[2] + struct.calcsize(paramlib.TY[f[1]]) <= rsz}
            for r in drows:
                if r['id'] in smap:
                    pid = smap[r['id']]
                elif o.same_id_fallback or str(r['id']) not in used_dsr.get('%s/%s' % (area, fn), {}):
                    pid = r['id'] if r['id'] in P else None
                else:
                    pid, clones = clone_source(r['id'], dmap, smap)
                    FALLBACK.append(dict(area=area, file=fn, dsr_row=r['id'], dsr_name=r['name'],
                                         same_id_ptde_name=P[r['id']]['name'] if r['id'] in P else '',
                                         decision=('clone of DSR rows %s -> PTDE row %d' % (clones, pid)) if pid is not None
                                         else 'kept DSR vanilla'))
                if pid is None:
                    continue
                notes = []
                new = CONV[bank](P[pid]['vals'], r['vals'], o, notes)
                new = {k: v for k, v in new.items() if k in r['vals'] and k in ftype}
                for k, v in list(new.items()):
                    mn, mx = rng_d.get(k, (None, None))
                    if ftype[k] in TYPE_RANGE:
                        tmn, tmx = TYPE_RANGE[ftype[k]]
                        mn = tmn if mn is None else max(mn, tmn); mx = tmx if mx is None else min(mx, tmx)
                    if mn is not None and v < mn: v = mn
                    if mx is not None and v > mx: v = mx
                    new[k] = v
                paramlib.write_fields(data, r['_off'], bank, 'dsr', new)
                for k, v in new.items():
                    old = base_vals[r['id']][k]
                    nv = v if ftype[k] == 'f32' else int(round(v))
                    if (abs(nv - old) > 1e-7 * max(1, abs(old))):
                        table.append(dict(area=area, file=fn, bank=bank, dsr_row=r['id'], name=r['name'], ptde_row=pid,
                                          field=k, ptde=P[pid]['vals'].get(k), dsr_vanilla=r['vals'][k], base=old,
                                          proposed=nv))
            if bytes(data) != e['data']:
                repl[i] = bytes(data)
        new_bnd = bnd3_rebuild(bnd, repl)
        if not repl:
            assert new_bnd == bnd, 'identity rebuild differs for ' + area
        out = dcx_write(hdr, new_bnd)
        assert dcx_read(out)[1] == new_bnd
        dst = os.path.join(out_dir, area + '_DrawParam.parambnd.dcx')
        open(dst, 'wb').write(out)
        # re-parse the staged bundle
        for e in bnd3_read(dcx_read(out)[1]):
            fn = e['name'].replace(chr(92), '/').split('/')[-1]
            chk = os.path.join(HERE, 'out', 'reparse_' + paramlib.bank_of(fn) + '.param')
            open(chk, 'wb').write(e['data'])
            paramlib.read_param(chk, 'dsr')
            os.remove(chk)
        print('%s: %d param files changed -> %s' % (area, len(repl), dst))
    if table:
        p = os.path.join(HERE, 'out', o.csv)
        with open(p, 'w', newline='', encoding='utf-8-sig') as fh:
            w = csv.DictWriter(fh, fieldnames=list(table[0])); w.writeheader(); w.writerows(table)
        print(len(table), 'changed fields ->', p)
    if FALLBACK:
        p = os.path.join(HERE, 'out', o.csv.replace('.csv', '_fallback.csv'))
        with open(p, 'w', newline='', encoding='utf-8-sig') as fh:
            w = csv.DictWriter(fh, fieldnames=list(FALLBACK[0])); w.writeheader(); w.writerows(FALLBACK)
        print(len(FALLBACK), 'unpaired DSR rows (%d cloned from a paired row, rest kept vanilla) ->' %
              sum(1 for f in FALLBACK if f['decision'].startswith('clone')), p)
    if AMBIG:
        p = os.path.join(HERE, 'out', o.csv.replace('proposed_values', 'source_ambiguity'))
        with open(p, 'w', newline='', encoding='utf-8-sig') as fh:
            w = csv.DictWriter(fh, fieldnames=list(AMBIG[0])); w.writeheader(); w.writerows(AMBIG)
        print(len(AMBIG), 'DSR rows fed by several PTDE rows ->', p)


if __name__ == '__main__':
    main()
