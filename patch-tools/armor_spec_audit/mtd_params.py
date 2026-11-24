"""Live MTD parameters (chr lane; other lanes import this).

Reads the game's mtd/Mtd.mtdbnd.dcx + MtdPatch.mtdbnd.dcx (live, as the shader mod has it: patch_mtd.py
writes P_* spec powers into Mtd.mtdbnd) through obj_spec_swap.mtd_parse, caches the result in
work/mtd_params.json (invalidated by the two files' md5s).

    from mtd_params import params
    p = params('C_DullLeather[DSB].mtd')      # path or basename, case-insensitive
    p['spc_pow']   g_SpecularMapColorPower        (None if absent)
    p['spc_col']   g_SpecularMapColor (rgb)       p['spc_eff'] = spc_pow * mean(spc_col)
    p['dif_pow']   g_DiffuseMapColorPower         p['dif_col'] g_DiffuseMapColor
    p['wf']        g_MaterialWorkflow value (0/1) or None when the MTD has no such param
    p['has_wf']    bool                            p['spx']  shader
    p['ghost']     Ghost spx / Ps_ ghost MTD       p['spec_named'] '_Spec' in name (grey workflow-1 maps)
    p['dupes']     number of entries with this basename (first one, Mtd.mtdbnd order, is returned);
                   has_wf is True only if every duplicate has the param; wf_all lists all values
    p['tagged']    DifPow 0.51 (PTDE-mask tag: B on metal texels = PTDE mask)
    p['count_ok']  parser's param/texture counts match the header (refuse if False)
    p['found']     False when the MTD is in neither bnd (all other fields None/False)

Dielectric F0 in the live shader = B * 0.2 * spc_pow  ->  b_for_f0(mtd, f0).

    py -3 mtd_params.py [NAME ...]     prints params (all MTDs if no names)
"""
import os, sys, json, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
MTD_DIR = os.path.join(GAME, 'mtd')
CACHE = os.path.join(HERE, 'work', 'chr', 'mtd_params.json')
BNDS = ('Mtd.mtdbnd.dcx', 'MtdPatch.mtdbnd.dcx')
_DB = None


def _md5s():
    return {b: hashlib.md5(open(os.path.join(MTD_DIR, b), 'rb').read()).hexdigest() for b in BNDS}


def _val(p, k, i=None):
    v = p.get(k)
    if not v or v[1] is None:
        return None
    return v[1] if i is None else v[1][i]


def _build():
    import obj_spec_swap as O
    db = {}
    for base, ents in O.load_mtds().items():
        b, info = ents[0]
        p = info['params']
        sc = _val(p, 'g_SpecularMapColor')
        sp = _val(p, 'g_SpecularMapColorPower', 0)
        db[base] = dict(name=b, source=info['source'], spx=info['spx'], spc_pow=sp, spc_col=sc,
                        spc_eff=None if sp is None else round(sp * (sum(sc[:3]) / 3 if sc else 1.0), 5),
                        dif_pow=_val(p, 'g_DiffuseMapColorPower', 0), dif_col=_val(p, 'g_DiffuseMapColor'),
                        wf=_val(p, 'g_MaterialWorkflow', 0),
                        # true only if EVERY entry with this basename carries the param (engine pick unknown)
                        has_wf=all('g_MaterialWorkflow' in e[1]['params'] for e in ents),
                        wf_all=sorted({str(_val(e[1]['params'], 'g_MaterialWorkflow', 0)) for e in ents}),
                        tagged=abs((_val(p, 'g_DiffuseMapColorPower', 0) or 0) - 0.51) < 1e-3,
                        ghost=('Ghost' in (info['spx'] or '')) or b.lower().startswith('ps_wander_ghost') or 'ghost' in b.lower(),
                        spec_named='_spec' in b.lower(), dupes=len(ents),
                        dupe_differs=len({e[1]['md5'] for e in ents}) > 1, count_ok=info['count_ok'], found=True)
    return db


def _load():
    global _DB
    if _DB is not None:
        return _DB
    m = _md5s()
    if os.path.exists(CACHE):
        c = json.load(open(CACHE))
        if c.get('md5') == m:
            _DB = c['mtds']; return _DB
    _DB = _build()
    os.makedirs(os.path.dirname(CACHE), exist_ok=True)
    tmp = '%s.%d.tmp' % (CACHE, os.getpid())
    json.dump(dict(md5=m, mtds=_DB), open(tmp, 'w'), indent=0)
    os.replace(tmp, CACHE)                         # atomic: other lanes import this in parallel
    return _DB


def _key(mtd):
    return mtd.replace('\\', '/').split('/')[-1].lower()


def params(mtd):
    d = _load().get(_key(mtd))
    if d is None:
        return dict(name=mtd, source=None, spx=None, spc_pow=None, spc_col=None, spc_eff=None, dif_pow=None,
                    dif_col=None, wf=None, has_wf=False, wf_all=[], tagged=False, ghost='ghost' in mtd.lower(),
                    spec_named='_spec' in mtd.lower(), dupes=0, dupe_differs=False, count_ok=False, found=False)
    return d


def b_for_f0(mtd, f0, cap=1.0):
    """B that gives dielectric F0 = f0 through the live shader (F0 = B*0.2*SpcPow)."""
    sp = params(mtd)['spc_pow'] or 1.0
    return float(min(cap, f0 / (0.2 * sp)))


def all_params():
    return dict(_load())


if __name__ == '__main__':
    names = sys.argv[1:] or sorted(_load())
    for n in names:
        p = params(n)
        print('%-40s spc %-6s eff %-6s dif %-5s wf %-4s %s%s%s' % (
            p['name'], p['spc_pow'], p.get('spc_eff'), p['dif_pow'], p['wf'] if p['has_wf'] else '-',
            p.get('spx') or '', ' GHOST' if p['ghost'] else '', ' DUP%d%s' % (p['dupes'], '!' if p.get('dupe_differs') else '') if p['dupes'] > 1 else ''))
