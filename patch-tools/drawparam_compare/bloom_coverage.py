"""Which ToneMapBank rows the map parts use in DSR keep DSR's own bloom values after `convert.py --groups bloom_ptde`
(no PTDE source row, or a PTDE filler row). Under [Bloom] Mode=1 those values are read as PTDE display-space
thresholds / weights, so QLOC's low linear thresholds there can haze the whole screen.

    py -3 bloom_coverage.py [staging_bloom]     -> out/bloom_coverage.csv
"""
import os, sys, json, csv
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import paramlib
from souls_io import dcx_read, bnd3_read
import convert

FIELDS = ('bloomBegin', 'bloomMul', 'bloomBeginFar', 'bloomMulFar', 'bloomNearDist', 'bloomFarDist')


def tonemap_rows(bundle, area):
    for e in bnd3_read(dcx_read(open(bundle, 'rb').read())[1]):
        fn = e['name'].replace(chr(92), '/').split('/')[-1]
        if paramlib.bank_of(fn) != 'ToneMapBank':
            continue
        d = os.path.join(HERE, 'out', 'cov_tmp')
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, fn)
        open(p, 'wb').write(e['data'])
        _, rows, _ = paramlib.read_param(p, 'dsr')
        os.remove(p)
        yield fn, {r['id']: r for r in rows}


def main():
    stage = os.path.join(HERE, sys.argv[1] if len(sys.argv) > 1 else 'staging_bloom', 'param', 'DrawParam')
    used = json.load(open(os.path.join(HERE, 'out', 'used_rows.json')))['dsr']
    changed = set()
    for r in csv.DictReader(open(os.path.join(HERE, 'out', 'proposed_values_bloom.csv'), encoding='utf-8-sig')):
        changed.add((r['area'], r['file'], int(r['dsr_row'])))
    pairs = json.load(open(os.path.join(HERE, 'out', 'part_pairs.json')))
    out = []
    for bundle in sorted(os.listdir(stage)):
        area = bundle.split('_')[0]
        for fn, rows in tonemap_rows(os.path.join(stage, bundle), area):
            key = '%s/%s' % (area, fn)
            ids = used.get(key, {})
            ids = ids.keys() if isinstance(ids, dict) else ids
            # the same sourcing convert.py uses: dominant MSB pairing, else same id; filler PTDE rows are skipped
            praw = os.path.join(HERE, 'raw', 'ptde', area, fn)
            P = {}
            if os.path.exists(praw):
                _, prow, _ = paramlib.read_param(praw, 'ptde')
                P = {r['id']: r['vals'] for r in prow}
            smap = convert.source_map(pairs, key, set(P))
            for rid in sorted(int(i) for i in ids):
                if rid not in rows:
                    continue
                pid = smap.get(rid, rid if rid in P else None)
                sourced = pid is not None and P[pid]['grayKeyValue'] > 1e-3 and P[pid]['maxAdapredLum'] > 1e-4
                v = rows[rid]['vals']
                out.append(dict(area=area, file=fn, row=rid, sourced_from_ptde=int(sourced),
                                changed=int((area, fn, rid) in changed), **{f: v[f] for f in FIELDS}))
    p = os.path.join(HERE, 'out', 'bloom_coverage.csv')
    with open(p, 'w', newline='', encoding='utf-8-sig') as fh:
        w = csv.DictWriter(fh, fieldnames=list(out[0]))
        w.writeheader()
        w.writerows(out)
    kept = [r for r in out if not r['sourced_from_ptde']]
    print('%d used ToneMapBank rows, %d sourced from PTDE (%d changed), %d keep DSR values:' %
          (len(out), len(out) - len(kept), sum(r['changed'] for r in out), len(kept)))
    for r in kept:
        print('  %s %s row %d  begin %d/%d mul %d/%d dist %.0f/%.0f' % (r['area'], r['file'], r['row'], r['bloomBegin'],
              r['bloomBeginFar'], r['bloomMul'], r['bloomMulFar'], r['bloomNearDist'], r['bloomFarDist']))
    print('->', p)


if __name__ == '__main__':
    main()
