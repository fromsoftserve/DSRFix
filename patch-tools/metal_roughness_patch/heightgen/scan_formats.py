"""Inventory: every map _n and _h texture (header-only reads), its DDS format / size / mips / TPF bits,
and the _n/_h pairs that ship both.  py -3 scan_formats.py  -> ../work/mapheight/heights/scan.json"""
import collections, json, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import archives as A

OUT = os.path.join(A.MRP, 'work', 'mapheight', 'heights', 'scan.json')


def struct_flags(dds):
    return dict(flags=hex(struct.unpack_from('<I', dds, 8)[0]), pitch=struct.unpack_from('<I', dds, 20)[0],
                caps=hex(struct.unpack_from('<I', dds, 108)[0]), caps2=hex(struct.unpack_from('<I', dds, 112)[0]))


def main():
    idx = A.index()
    recs, files = {}, {}
    for base, locs in sorted(idx.items()):
        if not (base.endswith('_n') or base.endswith('_h')):
            continue
        hp, i, sz, off = locs[0]
        try:
            f = files.setdefault(hp, open(hp[:-3] + 'bdt', 'rb'))
            tpf, texs = A.read_tpf_head(hp, off, sz, f)
            if texs and texs[0][4] is None:
                tpf, texs = A.read_tpf_head(hp, off, sz, f, want=1 << 20)
            name, fmt, mips, fl, hdr = texs[0]
            info = A.dds_info(hdr)
            recs[base] = dict(name=name, arch=[A.rel(l[0]) for l in locs], fmt=A.fmt_name(info), fourcc=info['fourcc'],
                              w=info['w'], h=info['h'], mips=info['mips'], tpf_fmt=fmt, tpf_mips=mips, tpf_flags=fl,
                              tpf_hdr=tpf[:0x10].hex(), ntex=len(texs), dds_flags=struct_flags(hdr), dds_hdr=hdr[:128].hex())
        except Exception as e:
            recs[base] = dict(err=repr(e), arch=[A.rel(l[0]) for l in locs])
    pairs = sorted(b[:-2] for b in recs if b.endswith('_n') and b[:-2] + '_h' in recs)
    json.dump(dict(recs=recs, pairs=pairs), open(OUT, 'w'), indent=0)
    c = collections.Counter((r.get('fmt'), b[-2:]) for b, r in recs.items())
    print('counts', sorted(c.items(), key=str))
    print('errors', sum('err' in r for r in recs.values()))
    hc = collections.Counter((r.get('fmt'), r.get('tpf_fmt'), r.get('tpf_flags'), r.get('dds_flags', {}).get('flags'),
                              r.get('dds_flags', {}).get('caps'), r.get('mips') == full(r)) for b, r in recs.items() if b.endswith('_h'))
    print('_h (fmt, tpf fmt, tpf flags, dds flags, caps, fullmips)', hc.most_common(12))
    nc = collections.Counter((r.get('fmt'), r.get('tpf_fmt'), r.get('tpf_flags')) for b, r in recs.items() if b.endswith('_n'))
    print('_n (fmt, tpf fmt, tpf flags)', nc.most_common(12))
    rel = collections.Counter()
    for p in pairs:
        n, h = recs[p + '_n'], recs[p + '_h']
        rel[(n.get('fmt'), h.get('fmt'), 'same' if (n.get('w'), n.get('h')) == (h.get('w'), h.get('h')) else
             '%sx%s vs %sx%s' % (n.get('w'), n.get('h'), h.get('w'), h.get('h')))] += 1
    print('pairs', len(pairs))
    for k, v in rel.most_common(40):
        print('  ', v, k)


def full(r):
    w, h, n = r.get('w', 1), r.get('h', 1), 1
    while max(w, h) > 1:
        w, h, n = max(1, w // 2), max(1, h // 2), n + 1
    return n


if __name__ == '__main__':
    main()
