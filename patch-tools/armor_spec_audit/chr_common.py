"""chr lane helpers: read DSR chrbnd (+ chrtpfbdt via the BHF3 header), PTDE chr textures, rebuild with replaced
textures (TPF format + mip byte follow the new DDS), byte-verify. Read-only on the game folder."""
import os, sys, struct, hashlib, glob
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from common import *                                   # S, F, np, Image, decode, GAME, PTDE_DATA, mat_textures
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
from material_ao import bhf3_entries, bxf3_rebuild
import obj_spec_swap as O

CHR = os.path.join(GAME, 'chr')
CWORK = os.path.join(WORK, 'chr')
os.makedirs(CWORK, exist_ok=True)
md5 = lambda b: hashlib.md5(b).hexdigest()
BC7_TPF = 38


def chr_stems():
    return sorted(os.path.basename(p).split('.')[0] for p in glob.glob(os.path.join(CHR, '*.chrbnd.dcx')))


# pre-lane originals kept by install_lanes.py (first copy = original). Build INPUTS come from here when present,
# so a rebuild after install never re-processes its own output; staging still bases on the live containers.
ORIG_CHR = os.path.join(HERE, 'backup_lanes', 'chr', 'chr')


def paths(stem):
    return os.path.join(CHR, stem + '.chrbnd.dcx'), os.path.join(CHR, stem + '.chrtpfbdt')


def src_paths(stem):
    """original (pre-lane) files where backed up, else live (never touched by this lane)."""
    out = []
    for p in paths(stem):
        o = os.path.join(ORIG_CHR, os.path.basename(p))
        out.append(o if os.path.exists(o) else p)
    return tuple(out)


def load_chr(stem, src=False):
    """-> texs {name: dict(format, dds, where)}, flvers [(name, bytes)]. Names keep their case.
    src=True reads the pre-lane originals (build inputs); default reads live."""
    bp, dp = src_paths(stem) if src else paths(stem)
    ents = S.bnd3_read(O.dcx_read(open(bp, 'rb').read())[1])
    texs, flvers = {}, []
    for e in ents:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d):
                texs[t['name']] = dict(format=t['format'], dds=t['dds'], where='bnd')
        elif d[:6] == b'FLVER\0':
            flvers.append((e['name'].split(S.SEP)[-1], d))
        elif d[:4] == b'BHF3' and os.path.exists(dp):
            with open(dp, 'rb') as f:
                for be in bhf3_entries(d):
                    f.seek(be['off'])
                    for t in S.tpf_read(S.maybe_dcx(f.read(be['size']))):
                        texs[t['name']] = dict(format=t['format'], dds=t['dds'], where='bdt')
    return texs, flvers


_PA = {}
def ptde_chr(stem):
    """PTDE textures for a chr id: {name: dds} (chrbnd TPF or chrtpfbdt)."""
    if stem in _PA:
        return _PA[stem]
    if 'arc' not in _PA:
        _PA['arc'] = S.PtdeArchive(PTDE_DATA)
    pa = _PA['arc']
    out = {}
    raw = pa.read('/chr/%s.chrbnd' % stem)
    if raw:
        for e in S.bnd3_read(S.dcx_any(raw)):
            if e['data'][:4] == b'TPF\0':
                out.update({t['name']: t['dds'] for t in S.tpf_read(e['data'])})
            elif e['name'].endswith('chrtpfbhd'):
                bdt = pa.read('/chr/%s.chrtpfbdt' % stem)
                if bdt:
                    for x in bhf3_entries(e['data']):
                        for t in S.tpf_read(S.dcx_any(bdt[x['off']:x['off'] + x['size']])):
                            out[t['name']] = t['dds']
    _PA[stem] = out
    return out


def dds_mips(d):
    return max(1, struct.unpack_from('<I', d, 28)[0])


def _tpf_replace(blob, rep):
    """rep: name -> (tpf format byte, dds). Mip byte follows the new DDS. Returns (new blob, names)."""
    dcx = blob[:4] == b'DCX\0'
    if dcx:
        hdr, tpf = S.dcx_read(blob)
    else:
        tpf = blob
    ents = S.tpf_read(tpf)
    hit = {e['name']: e for e in ents if e['name'] in rep}
    if not hit:
        return blob, []
    b = bytearray(S.tpf_rebuild(tpf, {n: rep[n] for n in hit}))
    for x in S.tpf_read(bytes(b)):
        if x['name'] in hit:
            b[0x10 + x['_k'] * 0x14 + 10] = dds_mips(rep[x['name']][1])
    new = bytes(b)
    return (S.dcx_write(hdr, new) if dcx else new), sorted(hit)


def rebuild(stem, rep):
    """rep: name -> (format byte, dds). -> ({path: bytes} for touched files, names placed)."""
    bp, dp = paths(stem)
    h, d = S.dcx_read(open(bp, 'rb').read())
    ents = S.bnd3_read(d)
    brep, done, out = {}, [], {}
    for i, e in enumerate(ents):
        if e['data'][:4] == b'TPF\0' or (e['data'][:4] == b'DCX\0' and S.maybe_dcx(e['data'])[:4] == b'TPF\0'):
            nt, hit = _tpf_replace(e['data'], rep)
            if hit:
                brep[i] = nt; done += hit
        elif e['name'].endswith('chrtpfbhd'):
            bdt = open(dp, 'rb').read()
            xrep = {}
            for x in bhf3_entries(e['data']):
                nt, hit = _tpf_replace(bdt[x['off']:x['off'] + x['size']], rep)
                if hit:
                    xrep[x['i']] = nt; done += hit
            if xrep:
                nh, nd = bxf3_rebuild(e['data'], bdt, xrep)
                brep[i] = nh
                out[dp] = nd
    if brep:
        out[bp] = S.dcx_write(h, S.bnd3_rebuild(d, brep))
    return out, done


def verify(stem, files, rep):
    """Re-read the rebuilt pair like the game would (chrbnd + BHF3 -> bdt) and check: every replaced texture is
    exactly the new dds with the new format byte; every other texture and every non-texture entry identical."""
    bp, dp = paths(stem)
    t0, f0 = load_chr(stem)
    nb = files.get(bp, open(bp, 'rb').read())
    nd = files.get(dp, open(dp, 'rb').read() if os.path.exists(dp) else b'')
    ents0 = S.bnd3_read(O.dcx_read(open(bp, 'rb').read())[1])
    ents1 = S.bnd3_read(O.dcx_read(nb)[1])
    assert [e['name'] for e in ents0] == [e['name'] for e in ents1], stem
    t1 = {}
    for e0, e1 in zip(ents0, ents1):
        d1 = S.maybe_dcx(e1['data'])
        if d1[:4] == b'TPF\0':
            for t in S.tpf_read(d1): t1[t['name']] = (t['format'], t['dds'])
        elif d1[:4] == b'BHF3':
            for be in bhf3_entries(d1):
                for t in S.tpf_read(S.maybe_dcx(nd[be['off']:be['off'] + be['size']])): t1[t['name']] = (t['format'], t['dds'])
        else:
            assert e0['data'] == e1['data'], (stem, e0['name'])
    assert sorted(t0) == sorted(t1), stem
    for n, (fm, dds) in t1.items():
        if n in rep:
            assert (fm, dds) == rep[n], (stem, n)
            decode(dds)
        else:
            assert fm == t0[n]['format'] and dds == t0[n]['dds'], (stem, n)
    f1 = [(e['name'].split(S.SEP)[-1], S.maybe_dcx(e['data'])) for e in ents1 if S.maybe_dcx(e['data'])[:6] == b'FLVER\0']
    assert [x[1] for x in f1] == [x[1] for x in f0], stem
    return True
