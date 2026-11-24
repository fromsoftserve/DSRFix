"""Side-by-side PTDE vs DSR DrawParam diff. Writes out/diff_all.csv, out/diff.json, out/field_summary.csv."""
import os, glob, csv, json, math, statistics as st
import paramlib
HERE = os.path.dirname(os.path.abspath(__file__)); OUT = os.path.join(HERE, 'out'); os.makedirs(OUT, exist_ok=True)
def load(game):
    res = {}
    for p in glob.glob(os.path.join(HERE, 'raw', game, '*', '*.param')):
        area = os.path.basename(os.path.dirname(p)); fn = os.path.basename(p)
        bank, rows, rsz = paramlib.read_param(p, game)
        res[(area, fn)] = (bank, {r['id']: r for r in rows}, rsz)
    return res
P, D = load('ptde'), load('dsr')
def flat(v):
    return v if isinstance(v, list) else [v]
rows_out = []; per_field = {}
files = sorted(set(P) | set(D))
for key in files:
    area, fn = key
    if key not in P or key not in D:
        print('only in', 'PTDE' if key in P else 'DSR', key); continue
    bank, pr, _ = P[key]; _, dr, _ = D[key]
    for rid in sorted(set(pr) | set(dr)):
        if rid not in pr or rid not in dr:
            rows_out.append(dict(area=area, file=fn, bank=bank, row=rid, name=(pr.get(rid) or dr.get(rid))['name'], field='<row>', ptde='present' if rid in pr else 'absent', dsr='present' if rid in dr else 'absent', diff='', ratio=''))
            continue
        pv, dv = pr[rid]['vals'], dr[rid]['vals']
        for f in sorted(set(pv) | set(dv), key=lambda f: list(dv).index(f) if f in dv else 999):
            a = pv.get(f); b = dv.get(f)
            if a is None or b is None:
                rows_out.append(dict(area=area, file=fn, bank=bank, row=rid, name=dr[rid]['name'], field=f, ptde=a, dsr=b, diff='', ratio=''))
                continue
            for k, (x, y) in enumerate(zip(flat(a), flat(b))):
                fk = f if not isinstance(a, list) else '%s[%d]' % (f, k)
                same = (x == y) or (isinstance(x, float) and abs(x - y) <= 1e-6 * max(1, abs(x)))
                ratio = (y / x) if x not in (0, 0.0) else ('' if y == x else 'inf')
                pf = per_field.setdefault((bank, fk), dict(n=0, nd=0, ratios=[], diffs=[], pairs=[]))
                pf['n'] += 1
                if not same:
                    pf['nd'] += 1; pf['diffs'].append(y - x)
                    if isinstance(ratio, float): pf['ratios'].append(ratio)
                pf['pairs'].append((area, fn, rid, x, y))
                if not same:
                    rows_out.append(dict(area=area, file=fn, bank=bank, row=rid, name=dr[rid]['name'], field=fk, ptde=x, dsr=y, diff=y - x, ratio=ratio))
with open(os.path.join(OUT, 'diff_all.csv'), 'w', newline='', encoding='utf-8-sig') as f:
    w = csv.DictWriter(f, fieldnames=list(rows_out[0])); w.writeheader(); w.writerows(rows_out)
summ = []
for (bank, fk), s in sorted(per_field.items()):
    r = [x for x in s['ratios'] if x > 0]
    lr = [math.log(x) for x in r]
    summ.append(dict(bank=bank, field=fk, rows=s['n'], differ=s['nd'], pct=round(100*s['nd']/max(1, s['n']), 1),
        median_ratio=round(st.median(r), 4) if r else '', logratio_sd=round(st.pstdev(lr), 3) if len(lr) > 1 else '',
        median_diff=round(st.median(s['diffs']), 4) if s['diffs'] else '',
        ptde_median=round(st.median([p[3] for p in s['pairs']]), 4), dsr_median=round(st.median([p[4] for p in s['pairs']]), 4)))
with open(os.path.join(OUT, 'field_summary.csv'), 'w', newline='', encoding='utf-8-sig') as f:
    w = csv.DictWriter(f, fieldnames=list(summ[0])); w.writeheader(); w.writerows(summ)
# full dump of both games for reference
full = {}
for g, src in (('ptde', P), ('dsr', D)):
    for (area, fn), (bank, rows, rsz) in src.items():
        full.setdefault(g, {}).setdefault(area, {})[fn] = {str(i): dict(name=r['name'], **r['vals']) for i, r in rows.items()}
json.dump(full, open(os.path.join(OUT, 'drawparams_both.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=0)
print(len(rows_out), 'diff lines;', len(summ), 'fields')
