"""READ-ONLY: add glint / sheen metrics to area_scan.json (re-decodes spec maps at <=512 px).
glint  = share of texels with roughness R < 0.25 and dielectric F0 = 0.2*B*(1-G) >= 0.02  (pinpoint highlights)
sssr   = share of texels with linear roughness R^2 < 0.2 (dsr_sssr.ini RoughnessThreshold: they get SSSR rays)
sheen  = mean of min(0.25*F0/a^2, 10), a = max(R,0.014)^2 (peak point-light spec in light units, capped)
"""
import sys, os, json
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import area_scan as AS
d = json.load(open(os.path.join(HERE, 'area_scan.json')))
idx = AS.index()
for k, t in d['tex'].items():
    if t['kind'] != 'spec':
        continue
    for tr in ('live', 'vanilla'):
        if not t[tr]:
            continue
        s, fb, dds = AS.load(idx, t['name'], tr)
        x = AS.A.decode(dds, 512).reshape(-1, 4)
        r, g, b, ao = x[:, 0], x[:, 1], x[:, 2], x[:, 3]
        f0 = 0.2 * b * (1 - g) * ao
        a = np.maximum(r, 0.014) ** 2
        hl = np.minimum(0.25 * f0 / a ** 2, 10)
        lo = r < 0.25
        ss = (r * r) < 0.2
        t[tr].update(glint=round(float((lo & (f0 >= 0.02)).mean()), 4), rlow=round(float(lo.mean()), 4),
                     sheen=round(float(hl.mean()), 4), sssr=round(float(ss.mean()), 4), sheen_p95=round(float(np.percentile(hl, 95)), 3),
                     b_at_rlow=round(float(b[lo].mean()), 3) if lo.any() else None)
json.dump(d, open(os.path.join(HERE, 'area_scan.json'), 'w'), indent=1)
print('ok')
