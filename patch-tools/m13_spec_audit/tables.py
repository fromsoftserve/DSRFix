"""READ-ONLY: markdown tables for the report from area_scan.json + mat_area.json -> tables.md (and stdout)."""
import os, json, collections
HERE = os.path.dirname(os.path.abspath(__file__))
d = json.load(open(os.path.join(HERE, 'area_scan.json')))
area = json.load(open(os.path.join(HERE, 'mat_area.json')))
T = d['tex']
TARGET = 'map/m13_01_00_00/m2000B1A13.flver.dcx'
BAK = {  # before = map/m13_01_00_00/m2000b1a13.flver.bak.dcx (md5 8c789b0d, the sweep audit's copy)
    17: 'M_9Glass[DSB].mtd'}
out = []
P = out.append


def tx(n, k):
    return T.get('%s|%s' % (n.lower(), k))


def f3(v):
    return '%.2f / %.2f / %.2f / %.2f' % tuple(v)


# ---------------------------------------------------------------- 1. materials of the target
P('### m2000B1A13 materials\n')
P('| # | name | MTD vanilla (rc4_backup) | MTD before (.bak) | MTD now | LOD0 area m2 | g_Diffuse | g_Specular | g_Bumpmap | 2nd layer (g_*_2) |')
P('|---|---|---|---|---|---|---|---|---|---|')
mats = [m for m in d['mats'] if m['file'].lower() == TARGET.lower()]
ar = area[TARGET]
for m in mats:
    t = m['tex']
    before = BAK.get(m['i'], m['mtd'])
    lay2 = ', '.join(t[k] for k in ('g_Diffuse_2', 'g_Specular_2', 'g_Bumpmap_2') if t.get(k)) or '-'
    P('| %d | %s | `%s` | `%s` | `%s`%s | %.0f | %s | %s | %s | %s |' % (
        m['i'], m['name'], m['mtd_vanilla'], before, m['mtd'], ' **changed today**' if before != m['mtd'] else '',
        ar[m['i']], t.get('g_Diffuse', '-'), t.get('g_Specular', '-'), t.get('g_Bumpmap', '-'), lay2))
P('\nNo material has g_Height, g_DetailBumpmap or any other slot.\n')

# ---------------------------------------------------------------- 2. spec maps of the target
P('### m2000B1A13 spec maps, live (RC4) vs vanilla\n')
P('Channels for the packed read (workflow 0): R roughness, G metal, B reflectance (f0 = 0.2 B), A AO. '
  'Stats on the first mip <= 512 px. `area` = LOD0 m2 of the materials that use the map in this FLVER. '
  '`glint` = texels with R < 0.25 and f0 >= 0.02; `sssr` = texels with R^2 < 0.2 (get SSSR rays); '
  '`sheen` = mean peak point-light spec in light units, capped at 10 (see area_scan.py).\n')
P('| map | area | tree | format | size | mips | class | R p5/p50/p95/max | B mean/p50/p95/max | G max | A min | f0 mean | glint | sssr | sheen | preview |')
P('|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|')
seen = collections.OrderedDict()
for m in mats:
    for sl in ('g_Specular', 'g_Specular_2'):
        n = m['tex'].get(sl)
        if n:
            seen.setdefault(n, 0.0)
            seen[n] += ar[m['i']]
for n, a in sorted(seen.items(), key=lambda kv: -kv[1]):
    t = tx(n, 'spec')
    for tr in ('live', 'vanilla'):
        x = t[tr]
        same = tr == 'vanilla' and x['md5'] == t['live']['md5']
        P('| %s | %.0f | %s%s | %s | %dx%d | %d | %s | %.2f / %.2f / %.2f / %.2f | %.3f / %.3f / %.3f / %.3f | %.2f | %.2f | %.4f | %.3f | %.3f | %.3f | %s |' % (
            n if tr == 'live' else '', a if tr == 'live' else 0, tr, ' (identical)' if same else '', x['label'], x['w'], x['h'], x['mips'], x['cls'],
            x['p5'][0], x['p50'][0], x['p95'][0], x['max'][0], x['mean'][2], x['p50'][2], x['p95'][2], x['max'][2],
            x['max'][1], x['p5'][3], x['f0_mean'], x['glint'], x['sssr'], x['sheen'], x.get('preview', '-')))

# ---------------------------------------------------------------- 3. albedo + normals of the target
P('\n### m2000B1A13 diffuse and normal maps (live vs vanilla)\n')
P('| map | live format / size | vanilla format / size | live linear albedo | vanilla linear albedo | normal slope live / vanilla |')
P('|---|---|---|---|---|---|')
for m in sorted(mats, key=lambda m: -ar[m['i']]):
    n = m['tex'].get('g_Diffuse'); b = m['tex'].get('g_Bumpmap')
    if not n:
        continue
    a, nb = tx(n, 'alb'), tx(b, 'nrm') if b else None
    key = n + str(b)
    if key in seen:
        continue
    seen[key] = 1
    P('| %s / %s | %s %dx%d | %s %dx%d | %.3f | %.3f | %s |' % (
        n, b, a['live']['label'], a['live']['w'], a['live']['h'], a['vanilla']['label'], a['vanilla']['w'], a['vanilla']['h'],
        a['live']['alb_lin_mean'], a['vanilla']['alb_lin_mean'],
        '%.3f / %.3f' % (nb['live']['nrm_dev'], nb['vanilla']['nrm_dev']) if nb and nb['live'] and nb['vanilla'] else '-'))

# ---------------------------------------------------------------- 4. area-wide
P('\n### All m13 FLVERs (m13_00_00_00, m13_01_00_00, m13_02_00_00): spec maps ranked by area x sheen\n')
amap = collections.defaultdict(float)
mt_by = collections.defaultdict(collections.Counter)
for m in d['mats']:
    a = area.get(m['file'], [0] * 999)[m['i']] if m['file'] in area else 0
    for sl in ('g_Specular', 'g_Specular_2'):
        n = m['tex'].get(sl)
        if n:
            amap[n.lower()] += a
            mt_by[n.lower()][m['mtd']] += 1
rows = []
for k, t in T.items():
    if t['kind'] != 'spec' or not t['live']:
        continue
    a = amap[t['name'].lower()]
    rows.append((a * t['live']['sheen'], a, t))
rows.sort(key=lambda r: -r[0])
tot = sum(r[1] for r in rows)
P('Total spec-mapped LOD0 area %.0f m2 over %d maps; %d maps differ from vanilla (RC4).\n' % (
    tot, len(rows), sum(1 for r in rows if r[2]['vanilla'] and r[2]['vanilla']['md5'] != r[2]['live']['md5'])))
P('| map | area m2 | slots | RC4? | live R p50 | live B mean | live glint | live sssr | live sheen | van R p50 | van B mean | van glint | van sheen | sheen x | top MTDs |')
P('|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|')
for s, a, t in rows[:30]:
    L, V = t['live'], t['vanilla'] or {}
    chg = 'RC4' if V and V['md5'] != L['md5'] else 'vanilla'
    ratio = L['sheen'] / V['sheen'] if V and V.get('sheen') else float('nan')
    P('| %s | %.0f | %d | %s | %.2f | %.3f | %.3f | %.3f | %.3f | %.2f | %.3f | %.3f | %.3f | %.1f | %s |' % (
        t['name'], a, t['uses'], chg, L['p50'][0], L['mean'][2], L['glint'], L['sssr'], L['sheen'],
        V.get('p50', [0])[0], V.get('mean', [0, 0, 0])[2], V.get('glint', 0), V.get('sheen', 0), ratio,
        ', '.join('%s %d' % kv for kv in mt_by[t['name'].lower()].most_common(3))))
wl = sum(a * t['live']['sheen'] for _, a, t in rows) / tot
wv = sum(a * (t['vanilla'] or t['live'])['sheen'] for _, a, t in rows) / tot
bl = sum(a * t['live']['mean'][2] for _, a, t in rows) / tot
bv = sum(a * (t['vanilla'] or t['live'])['mean'][2] for _, a, t in rows) / tot
gl = sum(a * t['live']['glint'] for _, a, t in rows) / tot
gv = sum(a * (t['vanilla'] or t['live'])['glint'] for _, a, t in rows) / tot
sl_ = sum(a * t['live']['sssr'] for _, a, t in rows) / tot
sv = sum(a * (t['vanilla'] or t['live'])['sssr'] for _, a, t in rows) / tot
P('\nArea-weighted over all m13 spec maps: sheen live %.3f vs vanilla %.3f (x%.1f); B mean %.3f vs %.3f (x%.1f); '
  'glint %.3f vs %.3f; sssr share %.3f vs %.3f.' % (wl, wv, wl / wv, bl, bv, bl / bv, gl, gv, sl_, sv))
txt = '\n'.join(out)
open(os.path.join(HERE, 'tables.md'), 'w', encoding='utf8').write(txt)
print(txt)
