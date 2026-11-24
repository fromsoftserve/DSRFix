"""Contact sheets for flagged chr textures, bosses first -> sheets/chr/flagged_NN_<stem>.png + work/chr/flagged.json"""
import sys, os, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *
BOSS = ['c5270', 'c5370', 'c4100', 'c4500', 'c2410']       # Ornstein, Gwyn, Artorias, Manus, Silver Knight
rep = json.load(open(os.path.join(CWORK, 'report.json')))
rows = []
for st, r in rep.items():
    for sn, v in r.get('spec', {}).items():
        if v.get('route') == 'packed' and v.get('flagged_islands'):
            fl = [dict(key=i['key'], mtd=i['mtd'], flags=i['flags'], area=i['area'], g=i['g_metal'], sat=i['sat'], ptde=i['ptde'])
                  for i in v['islands'] if i['flags']]
            rows.append(dict(stem=st, spec=sn, n=len(fl), area=round(sum(i['area'] for i in fl), 3), islands=fl))
rows.sort(key=lambda x: (x['stem'] not in BOSS, BOSS.index(x['stem']) if x['stem'] in BOSS else 0, -x['area']))
json.dump(rows, open(os.path.join(CWORK, 'flagged.json'), 'w'), indent=1)
out = os.path.join(HERE, 'sheets', 'chr'); page, k = [], 0
def flush():
    global page, k
    if not page: return
    ims = [Image.open(p) for p in page]
    W = max(i.size[0] for i in ims); H = sum(i.size[1] for i in ims)
    o = Image.new('RGB', (W, H)); y = 0
    for i in ims: o.paste(i, (0, y)); y += i.size[1]
    o.save(os.path.join(out, 'flagged_%02d.png' % k)); k += 1; page = []
for r in rows:
    page.append(os.path.join(out, r['stem'], 'spec_%s.png' % r['spec']))
    if len(page) == 8: flush()
flush()
print(len(rows), 'flagged textures,', k, 'pages; first:', [(r['stem'], r['spec']) for r in rows[:10]])
