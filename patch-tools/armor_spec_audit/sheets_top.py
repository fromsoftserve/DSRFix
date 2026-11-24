import json, os, re, io, contextlib
from multiprocessing import Pool
import sheet
def run(j):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        try: sheet.sheet(*j)
        except Exception as e: print('ERR', j[0], e)
    return buf.getvalue()
if __name__ == '__main__':
    rows = json.load(open('work/sets.json'))[:30]
    jobs = [(a, os.path.join('sheets', a.split('.')[0] + '.png')) for r in rows for a in sorted(os.listdir(sheet.PARTS))
            if re.match(r'(HD|BD|AM|LG)_[AM]_%04d\.partsbnd\.dcx$' % r['model'], a)]
    with Pool(12) as p: out = p.map(run, jobs)
    open('work/sheets.log', 'w', encoding='utf8').write(''.join(out))
    print(len(jobs), 'sheets', sum('ERR' in o for o in out), 'errors')
