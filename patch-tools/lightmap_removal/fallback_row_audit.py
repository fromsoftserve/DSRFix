"""Read-only audit of the installed DrawParam conversion (drawparam_compare/convert.py): DSR rows that no
same-named MSB part pairs with a PTDE row fall back to the PTDE row with the SAME ID. Rows QLOC added
(e.g. a10 Fog/Scatter 45 'B1基本_1', used only by the m0002B1 backdrop) then inherit an unrelated or
default PTDE row (PTDE a10 Fog 45 is 'PolyG-': white, 100% max fog).

    py -3 -I fallback_row_audit.py            -> prints + writes fallback_rows.json next to this script

Lists, for every screen/drawable bank the converter touched, each DSR row that MSB parts reference,
that has no part pairing, and whose INSTALLED values differ from vanilla DSR."""
import os, sys, json, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
GAME = os.path.dirname(MOD)
sys.path.insert(0, os.path.join(MOD, 'drawparam_compare'))
sys.path.insert(0, os.path.join(MOD, 'metal_roughness_patch'))
import paramlib
from souls_io import maybe_dcx, bnd3_read

DC = os.path.join(MOD, 'drawparam_compare')
VAN = os.path.join(MOD, 'drawparam_backup_2026-11-22')
LIVE = os.path.join(GAME, 'param', 'DrawParam')
BANKS = ('FogBank', 'LightScatteringBank', 'ToneMapBank', 'ToneCorrectBank')


def bundle_rows(path):
    out = {}
    for e in bnd3_read(maybe_dcx(open(path, 'rb').read())):
        fn = e['name'].replace(chr(92), '/').split('/')[-1]
        d = os.path.join(tempfile.gettempdir(), 'fallback_row_audit'); os.makedirs(d, exist_ok=True)
        p = os.path.join(d, fn)
        open(p, 'wb').write(e['data'])
        try:
            _, rs, _ = paramlib.read_param(p, 'dsr')
        except Exception:
            continue
        finally:
            os.remove(p)
        out[fn] = {r['id']: r for r in rs}
    return out


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    used = json.load(open(os.path.join(DC, 'out', 'used_rows.json'), encoding='utf-8'))
    pairs = json.load(open(os.path.join(DC, 'out', 'part_pairs.json'), encoding='utf-8'))
    res = []
    for fn in sorted(os.listdir(LIVE)):
        area = fn.split('_')[0]
        live, van = bundle_rows(os.path.join(LIVE, fn)), bundle_rows(os.path.join(VAN, fn))
        for pfn, lrows in live.items():
            bank = paramlib.bank_of(pfn)
            if bank not in BANKS:
                continue
            key = '%s/%s' % (area, pfn)
            ptp = os.path.join(DC, 'raw', 'ptde', area, pfn)
            prow = {}
            if os.path.exists(ptp):
                prow = {r['id']: r for r in paramlib.read_param(ptp, 'ptde')[1]}
            paired = {int(k.split('>')[1]) for k in pairs.get(key, {})}
            refs = used.get('dsr', {}).get(key, {})
            prefs = used.get('ptde', {}).get(key, {})
            for rid, r in sorted(lrows.items()):
                if str(rid) not in refs or rid in paired:
                    continue
                v = van.get(pfn, {}).get(rid)
                if v is None or v['vals'] == r['vals']:
                    continue
                diff = {k: (v['vals'][k], r['vals'][k]) for k in r['vals'] if v['vals'].get(k) != r['vals'][k]}
                res.append(dict(file=key, row=rid, dsr_name=v['name'], ptde_name=prow.get(rid, {}).get('name'),
                                ptde_row_used_in_ptde=str(rid) in prefs, dsr_refs=refs[str(rid)], diff=diff))
    json.dump(res, open(os.path.join(HERE, 'fallback_rows.json'), 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    for x in res:
        print('%-36s row %3d  dsr %-14s ptde %-14s ptde-used %-5s refs %s' % (x['file'], x['row'], x['dsr_name'], x['ptde_name'],
              x['ptde_row_used_in_ptde'], x['dsr_refs']))
        print('      ', {k: v for k, v in list(x['diff'].items())[:10]})
    print(len(res), 'fallback rows changed by the conversion')


if __name__ == '__main__':
    main()
