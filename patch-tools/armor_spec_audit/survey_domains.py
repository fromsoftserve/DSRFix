"""READ-ONLY scope survey for chr (bosses/enemies), obj and map: material rows, MTD classes, workflow param,
albedo/spec/normal sizes + formats, spec channel layout (packed vs grey PTDE-style), MTDs per albedo.
-> work/domains/<domain>.json + printed summary.   py -3 survey_domains.py chr|obj|map|all"""
import sys, os, glob, json, struct, collections, io
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import obj_spec_swap as O
import spec_map_audit as SA

OUTD = os.path.join(WORK, 'domains'); os.makedirs(OUTD, exist_ok=True)
CHR, OBJ, MAP = (os.path.join(GAME, d) for d in ('chr', 'obj', 'map'))


def tex_info(dds):
    h, w = struct.unpack_from('<II', dds, 12)
    return w, h, O.fmt_label(0, dds).split(' ', 1)[1]


def spec_layout(dds):
    try:
        x = SA.decode(dds, 64)
    except Exception:
        return None
    m = x.reshape(-1, 4).mean(0)
    grey = float(np.mean((np.abs(x[..., 0] - x[..., 1]) < .04) & (np.abs(x[..., 1] - x[..., 2]) < .04)))
    return dict(mean=[round(float(v), 3) for v in m], grey=round(grey, 3), g_hi=round(float((x[..., 1] > .5).mean()), 3))


def rows_from(container, flvers, texs):
    out = []
    for fname, d in flvers:
        try:
            mats = S.flver_materials(d)
        except Exception:
            continue
        for mn, mtd, ents in mats:
            sl = {}
            for t, n in ents:
                sl.setdefault(t, n)
            r = dict(c=container, flver=fname, mtd=mtd, dif=sl.get('g_Diffuse'), spec=sl.get('g_Specular'),
                     nrm=sl.get('g_Bumpmap'))
            for k in ('dif', 'spec', 'nrm'):
                t = texs(r[k]) if r[k] else None
                r[k + '_i'] = tex_info(t[1]) if t else None
                if k == 'spec' and t:
                    r['spec_tpf'] = t[0]; r['spec_lay'] = spec_layout(t[1])
            out.append(r)
    return out


# ------------------------------------------------------------------ chr
def chr_one(path):
    raw = open(path, 'rb').read()
    ents = S.bnd3_read(O.dcx_read(raw)[1])
    texs, flvers = {}, []
    stem = os.path.basename(path).split('.')[0]
    for e in ents:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d): texs[t['name'].lower()] = (t['format'], t['dds'])
        elif d[:6] == b'FLVER\0':
            flvers.append((e['name'].split(S.SEP)[-1], d))
        elif d[:4] == b'BHF3':
            bdt = os.path.join(CHR, stem + '.chrtpfbdt')
            if os.path.exists(bdt):
                with open(bdt, 'rb') as f:
                    for be in O.bhf3_entries(d):
                        f.seek(be['off']); blob = S.maybe_dcx(f.read(be['size']))
                        for t in S.tpf_read(blob): texs[t['name'].lower()] = (t['format'], t['dds'])
    return rows_from(stem, flvers, lambda n: texs.get(n.lower()))


def obj_one(path):
    raw = open(path, 'rb').read()
    ents = S.bnd3_read(O.dcx_read(raw)[1])
    texs, flvers = {}, []
    for e in ents:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d): texs[t['name'].lower()] = (t['format'], t['dds'])
        elif d[:6] == b'FLVER\0':
            flvers.append((e['name'].split(S.SEP)[-1], d))
    return rows_from(os.path.basename(path).split('.')[0], flvers, lambda n: texs.get(n.lower()))


_IDX = None
def map_tex(name):
    global _IDX
    if _IDX is None:
        _IDX = SA.build_tex_index()
    srcs = [s for s in _IDX.get(name.lower(), []) if s['tree'] == 'live']
    if not srcs:
        return None
    try:
        return SA.load_dds(srcs[0], name)
    except Exception:
        return None


def map_one(path):
    d = S.maybe_dcx(open(path, 'rb').read())
    return rows_from(os.path.relpath(path, MAP).replace(S.SEP, '/'), [(os.path.basename(path), d)], map_tex)


def run(domain):
    if domain == 'chr':
        files, fn = sorted(glob.glob(os.path.join(CHR, '*.chrbnd.dcx'))), chr_one
    elif domain == 'obj':
        files, fn = sorted(glob.glob(os.path.join(OBJ, '*.objbnd.dcx'))), obj_one
    else:
        files, fn = sorted(glob.glob(os.path.join(MAP, 'm*_*_*_*', '*.flver.dcx'))), map_one
    rows = []
    with Pool(14) as p:
        for o in p.imap_unordered(fn, files, chunksize=8):
            rows += o
    json.dump(rows, open(os.path.join(OUTD, domain + '.json'), 'w'))
    summarise(domain, rows, len(files))


def summarise(domain, rows, nfiles):
    mt = collections.Counter(r['mtd'] for r in rows)
    pairs = {}
    for r in rows:
        if r['dif_i'] and r['spec_i']:
            pairs.setdefault((r['dif'].lower(), r['spec'].lower()), r)
    rel = collections.Counter()
    for r in pairs.values():
        a, s = r['dif_i'][0], r['spec_i'][0]
        n = r['nrm_i'][0] if r['nrm_i'] else 0
        rel[('spec ' + ('half' if s * 2 == a else 'same' if s == a else 'lt' if s < a else 'gt'),
             'nrm ' + ('half' if n * 2 == a else 'same' if n == a else 'lt' if n < a else 'gt'))] += 1
    fmt = collections.Counter(r['spec_i'][2] for r in pairs.values())
    lay = collections.Counter('grey' if (r.get('spec_lay') or {}).get('grey', 0) > .6 else 'packed' for r in pairs.values())
    cls = collections.Counter(mtd_class(r['mtd']) for r in rows)
    per_alb = collections.defaultdict(set)
    for r in rows:
        if r['dif']: per_alb[r['dif'].lower()].add(mtd_class(r['mtd']))
    multi = collections.Counter(len(v) for v in per_alb.values())
    print('\n=== %s: %d files, %d material rows, %d albedo/spec pairs, %d albedos' % (domain, nfiles, len(rows), len(pairs), len(per_alb)))
    print('top MTDs:', mt.most_common(14))
    print('class:', dict(cls))
    print('size relation:', rel.most_common())
    print('spec formats:', fmt.most_common(), ' layout:', dict(lay))
    print('MTD classes per albedo:', dict(multi))


if __name__ == '__main__':
    for d in (['chr', 'obj', 'map'] if sys.argv[1] == 'all' else [sys.argv[1]]):
        run(d)
