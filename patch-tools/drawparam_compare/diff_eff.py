"""Effective diff: compare the PTDE row and DSR row that the SAME MSB part points at (part_pairs.json).
Writes out/eff_pairs.csv (one line per pair/field that differs) and out/eff_field_summary.csv
(weighted by number of Collision parts using the pair; collisions select the active DrawParam set)."""
import os, json, csv, math, statistics as st
import paramlib
HERE = os.path.dirname(os.path.abspath(__file__)); OUT = os.path.join(HERE, 'out')
pairs = json.load(open(os.path.join(OUT, 'part_pairs.json')))
def rows(game, key):
    bank, r, _ = paramlib.read_param(os.path.join(HERE, 'raw', game, *key.split('/')), game)
    return bank, {x['id']: x for x in r}
lines = []; agg = {}
for key, pp in sorted(pairs.items()):
    bank, P = rows('ptde', key); _, D = rows('dsr', key)
    for pk, info in pp.items():
        a, b = map(int, pk.split('>'))
        w = info['types'].get('Collision', 0)
        if a not in P or b not in D: continue
        pv, dv = P[a]['vals'], D[b]['vals']
        for f in dv:
            if f not in pv: continue
            x, y = pv[f], dv[f]
            if isinstance(x, list): continue
            same = x == y or (isinstance(x, float) and abs(x - y) <= 1e-5 * max(1, abs(x)))
            g = agg.setdefault((bank, f), dict(w=0, wd=0, ratios=[], diffs=[], areas=set(), xs=[], ys=[]))
            g['w'] += w; g['xs'] += [x]*max(w,0); g['ys'] += [y]*max(w,0)
            if not same:
                g['wd'] += w
                if w:
                    g['areas'].add(key.split('/')[0])
                    g['diffs'] += [y - x] * w
                    if x and y and (x > 0) == (y > 0): g['ratios'] += [y / x] * w
                lines.append(dict(file=key, bank=bank, ptde_row=a, dsr_row=b, ptde_name=P[a]['name'], dsr_name=D[b]['name'],
                                  collisions=w, parts=info['count'], field=f, ptde=x, dsr=y, diff=y - x, ratio=(y / x) if x else ''))
with open(os.path.join(OUT, 'eff_pairs.csv'), 'w', newline='', encoding='utf-8-sig') as fh:
    wr = csv.DictWriter(fh, fieldnames=list(lines[0])); wr.writeheader(); wr.writerows(lines)
summ = []
for (bank, f), g in sorted(agg.items()):
    if not g['w']: continue
    r = g['ratios']; lr = [math.log(abs(v)) for v in r]
    summ.append(dict(bank=bank, field=f, coll_w=g['w'], pct_differ=round(100 * g['wd'] / g['w'], 1),
                     ptde_wmedian=round(st.median(g['xs']), 4), dsr_wmedian=round(st.median(g['ys']), 4),
                     ptde_wmean=round(st.mean(g['xs']), 4), dsr_wmean=round(st.mean(g['ys']), 4),
                     median_ratio_of_changed=round(st.median(r), 4) if r else '', logratio_sd=round(st.pstdev(lr), 3) if len(lr) > 1 else '',
                     median_diff_of_changed=round(st.median(g['diffs']), 4) if g['diffs'] else '', areas=' '.join(sorted(g['areas']))))
with open(os.path.join(OUT, 'eff_field_summary.csv'), 'w', newline='', encoding='utf-8-sig') as fh:
    wr = csv.DictWriter(fh, fieldnames=list(summ[0])); wr.writeheader(); wr.writerows(summ)
for s in summ:
    if s['pct_differ'] > 0:
        print('%(bank)-20s %(field)-20s %(pct_differ)5s%%  P~%(ptde_wmedian)-8s D~%(dsr_wmedian)-8s Pmean=%(ptde_wmean)-9s Dmean=%(dsr_wmean)-9s r=%(median_ratio_of_changed)-7s sd=%(logratio_sd)-6s d=%(median_diff_of_changed)-8s %(areas)s' % s)
