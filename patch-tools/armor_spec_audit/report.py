"""Aggregate work/audit.json per armor set -> work/sets.json + work/sets.csv (read-only)."""
import json, os, re, collections, csv
HERE = os.path.dirname(os.path.abspath(__file__)); W = os.path.join(HERE, 'work')
res = json.load(open(os.path.join(W, 'audit.json'))); names = {int(k): v for k, v in json.load(open(os.path.join(W, 'names.json'))).items()}
u = {}
for r in res:
    if 'missing' not in r and 'error' not in r and not r['archive'].endswith(('_M.partsbnd.dcx', '_S.partsbnd.dcx', '_L.partsbnd.dcx')):
        u.setdefault(r['albedo'], r)
for r in res:   # textures only seen in _M/_S archives
    if 'missing' not in r and 'error' not in r: u.setdefault(r['albedo'], r)
sets = collections.defaultdict(lambda: dict(tex=[], A=0., B=0., nonmetal=0., metal=0., half_spec=0, half_n=0, n_tex=0, archives=set()))
for t, r in u.items():
    m = re.search(r'_(\d{4})', t); mid = int(m.group(1)) if m else -1
    s = sets[mid]; s['tex'].append(t); s['n_tex'] += 1; s['archives'].add(r['archive'])
    a, sp, n = r['albedo_size'][0], r['spec_size'][0], (r['normal_size'] or [0])[0]
    s['half_spec'] += sp * 2 == a; s['half_n'] += n * 2 == a
    for i in r['islands']:
        if i['cls'] in ('leather', 'dull', 'cloth', 'wet'):
            s['nonmetal'] += i['area']
            if i['g_metal'] >= .5: s['A'] += i['area']
        elif i['cls'] == 'metal':
            s['metal'] += i['area']
            if i['g_metal'] < .4: s['B'] += i['area']
rows = []
for mid, s in sets.items():
    rows.append(dict(model=mid, names='; '.join(names.get(mid, [])), textures=s['n_tex'], spec_half=s['half_spec'], normal_half=s['half_n'],
                     A_nonmetal_marked_metal=round(s['A'] / max(s['nonmetal'], 1e-6), 3), B_metal_marked_nonmetal=round(s['B'] / max(s['metal'], 1e-6), 3),
                     score=round(s['A'] + s['B'], 3), tex=' '.join(sorted(s['tex']))))
rows.sort(key=lambda r: -r['score'])
with open(os.path.join(W, 'sets.csv'), 'w', newline='', encoding='utf8') as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0])); w.writeheader(); w.writerows(rows)
json.dump(rows, open(os.path.join(W, 'sets.json'), 'w'), indent=0)
print('sets', len(rows), 'spec half in', sum(r['spec_half'] > 0 for r in rows), 'normal half in', sum(r['normal_half'] > 0 for r in rows),
      'normal all same', sum(r['normal_half'] == 0 for r in rows))
print('A>0.3:', sum(r['A_nonmetal_marked_metal'] > .3 for r in rows), ' B>0.3:', sum(r['B_metal_marked_nonmetal'] > .3 for r in rows), ' clean(<0.1 both):',
      sum(r['A_nonmetal_marked_metal'] < .1 and r['B_metal_marked_nonmetal'] < .1 for r in rows))
for r in rows[:35]: print(r['model'], r['names'][:60], r['textures'], 'A %.2f B %.2f' % (r['A_nonmetal_marked_metal'], r['B_metal_marked_nonmetal']), 'specHalf', r['spec_half'], 'nHalf', r['normal_half'])
