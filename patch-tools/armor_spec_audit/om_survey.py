"""Objects+maps lane: runs survey_domains.obj_one / map_one per file with a per-file timeout and progress log
(survey_domains.run hung on one obj chunk). Same output: work/domains/<domain>.json + summarise().
    py -3 om_survey.py obj|map"""
import sys, os, glob, json, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import survey_domains as SD
from multiprocessing import Pool, TimeoutError

TIMEOUT = 240

if __name__ == '__main__':
    dom = sys.argv[1]
    if dom == 'obj':
        files, fn = sorted(glob.glob(os.path.join(SD.OBJ, '*.objbnd.dcx'))), SD.obj_one
    else:
        files, fn = sorted(glob.glob(os.path.join(SD.MAP, 'm*_*_*_*', '*.flver.dcx'))), SD.map_one
    rows, slow, failed = [], [], []
    t0 = time.time()
    with Pool(14) as p:
        jobs = [(f, p.apply_async(fn, (f,))) for f in files]
        for i, (f, j) in enumerate(jobs):
            try:
                rows += j.get(timeout=TIMEOUT)
            except TimeoutError:
                slow.append(f); print('TIMEOUT', f, flush=True)
            except Exception as e:
                failed.append((f, repr(e))); print('FAIL', f, e, flush=True)
            if i % 50 == 0:
                print('%d/%d %.0fs' % (i, len(files), time.time() - t0), flush=True)
        p.terminate()
    json.dump(rows, open(os.path.join(SD.OUTD, dom + '.json'), 'w'))
    json.dump(dict(timeout=slow, failed=failed), open(os.path.join(SD.WORK, 'om', 'survey_%s_problems.json' % dom), 'w'), indent=1)
    SD.summarise(dom, rows, len(files))
    print('timeouts', len(slow), 'failed', len(failed))
