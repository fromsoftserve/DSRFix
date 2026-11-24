"""DofBank: PTDE vs DSR vanilla vs the bundles INSTALLED in the game folder (read only).
Pairing = convert.source_map (same MSB parts, Collision-weighted). Writes out/dof_compare.csv and prints a summary.

    py -3 dof_compare.py [--base <dir with aXX_DrawParam.parambnd.dcx>]
"""
import os, sys, csv, json, argparse, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
sys.path.insert(0, HERE)
import paramlib
from souls_io import dcx_read, bnd3_read
import convert

F = ['farDofBegin', 'farDofEnd', 'farDofMul', 'nearDofBegin', 'nearDofEnd', 'nearDofMul', 'dispersionSq']


def rows_from_bytes(b, tag):
    d = os.path.join(HERE, 'out', '_tmp'); os.makedirs(d, exist_ok=True); p = os.path.join(d, tag)
    open(p, 'wb').write(b)
    try:
        return {r['id']: r for r in paramlib.read_param(p, 'dsr')[1]}
    finally:
        os.remove(p)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', default=convert.DSR_DIR)
    ap.add_argument('--csv', default=os.path.join(HERE, 'out', 'dof_compare.csv'))
    o = ap.parse_args()
    pairs = json.load(open(os.path.join(HERE, 'out', 'part_pairs.json')))
    out = []
    for area in convert.AREAS:
        src = os.path.join(o.base, area + '_DrawParam.parambnd.dcx')
        md5 = hashlib.md5(open(src, 'rb').read()).hexdigest()[:8]
        ents = bnd3_read(dcx_read(open(src, 'rb').read())[1])
        for e in ents:
            fn = e['name'].replace(chr(92), '/').split('/')[-1]
            if paramlib.bank_of(fn) != 'DofBank':
                continue
            live = rows_from_bytes(e['data'], fn)
            van = {r['id']: r for r in paramlib.read_param(os.path.join(HERE, 'raw', 'dsr', area, fn), 'dsr')[1]}
            pp = os.path.join(HERE, 'raw', 'ptde', area, fn)
            P = {r['id']: r for r in paramlib.read_param(pp, 'ptde')[1]} if os.path.exists(pp) else {}
            smap = convert.source_map(pairs, '%s/%s' % (area, fn), set(P))
            key = '%s/%s' % (area, fn)
            for rid, r in sorted(live.items()):
                pid = smap.get(rid, rid if rid in P else None)
                col = sum(i['types'].get('Collision', 0) for k, i in pairs.get(key, {}).items()
                          if int(k.split('>')[1]) == rid)
                row = dict(area=area, file=fn, bundle_md5=md5, dsr_row=rid, name=r['name'], ptde_row=pid,
                           collisions=col)
                same_van = all(abs(r['vals'][f] - van[rid]['vals'][f]) < 1e-6 for f in F) if rid in van else None
                row['live_eq_vanilla'] = same_van
                eq_p = True
                for f in F:
                    lv = r['vals'][f]
                    pv = P[pid]['vals'][f] if pid is not None else None
                    row['ptde_' + f] = pv
                    row['live_' + f] = lv
                    if pv is None or abs(lv - pv) > 1e-6:
                        eq_p = False
                row['live_eq_ptde'] = eq_p if pid is not None else None
                out.append(row)
    with open(o.csv, 'w', newline='', encoding='utf-8-sig') as fh:
        w = csv.DictWriter(fh, fieldnames=list(out[0])); w.writeheader(); w.writerows(out)
    n = len(out); nv = sum(1 for r in out if r['live_eq_vanilla']); npd = sum(1 for r in out if r['live_eq_ptde'])
    print('rows %d: live==vanilla %d, live==PTDE(paired) %d -> %s' % (n, nv, npd, o.csv))
    for r in out:
        if r['collisions'] == 0:
            continue
        print('%-5s %-18s r%-3d %-4s<-p%-4s col%-4d | ' % (r['area'], r['file'][:18], r['dsr_row'], r['name'][:4], r['ptde_row'], r['collisions'])
              + ' '.join('%s %s/%s' % (f.replace('Dof', '')[:7], fmt(r['ptde_' + f]), fmt(r['live_' + f])) for f in F))


def fmt(v):
    if v is None: return '-'
    return ('%g' % v)


if __name__ == '__main__':
    main()
