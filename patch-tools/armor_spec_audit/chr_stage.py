"""Stage the chr lane: live chrbnd/chrtpfbdt copies with ONLY the rebuilt specs/normals replaced.
Nothing is installed (TEAM.md). Every staged pair is re-read through chrbnd -> BHF3 -> bdt and verified:
replaced textures == new DDS + TPF byte, every other texture/entry/FLVER byte-identical.

    py -3 chr_stage.py [--only c5270 ...]
-> staged_chr/chr/<stem>.chrbnd.dcx (+ .chrtpfbdt), staged_chr/manifest.json
"""
import sys, os, json, argparse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chr_common import *

STAGE = os.path.join(HERE, 'staged_chr'); SDIR = os.path.join(STAGE, 'chr')
MAN = os.path.join(STAGE, 'manifest.json')
# manifest of the batch currently installed (install_lanes.py) - its texture list must be fully re-covered
PREV_P = os.path.join(CWORK, 'manifest_installed_2026-11-23.json')
PREV = json.load(open(PREV_P)) if os.path.exists(PREV_P) else {}


def readable(p):
    try:
        with open(p, 'rb') as f: f.read(16)
        return True
    except OSError:
        return False


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--only', nargs='*'); a = ap.parse_args()
    rep = json.load(open(os.path.join(CWORK, 'report.json')))
    os.makedirs(SDIR, exist_ok=True)
    man = json.load(open(MAN)) if os.path.exists(MAN) and a.only else {}
    for stem in sorted(rep):
        if a.only and stem not in a.only: continue
        r = rep[stem]
        if 'error' in r: continue
        new = {}
        for sn, v in r['spec'].items():
            p = os.path.join(CWORK, 'spec', stem, sn + '.dds')
            if v.get('out_tpf') is not None and os.path.exists(p) and v.get('route') in ('packed', 'grey') and 'why' not in v:
                new[sn] = (v['out_tpf'], open(p, 'rb').read())
        for nn, v in r['normal'].items():
            p = os.path.join(CWORK, 'normal', stem, nn + '.dds')
            if v.get('built') and os.path.exists(p):
                new[nn] = (v['tpf'], open(p, 'rb').read())
        # textures this lane replaced in the INSTALLED batch but not now -> put the pre-lane original back
        prev = PREV.get(stem, {}).get('textures', {})
        gone = [n for n in prev if n not in new]
        if gone:
            to, _ = load_chr(stem, src=True)
            for n in gone:
                new[n] = (to[n]['format'], to[n]['dds'])
        if not new:
            for fn in (stem + '.chrbnd.dcx', stem + '.chrtpfbdt'):          # drop stale staging from an earlier build
                if os.path.exists(os.path.join(SDIR, fn)): os.remove(os.path.join(SDIR, fn))
            man.pop(stem, None); continue
        bp, dp = paths(stem)
        if not all(readable(x) for x in (bp, dp) if os.path.exists(x)):
            print(stem, 'LOCKED - skipped'); man[stem] = dict(skipped='locked'); continue
        live = {os.path.basename(x): md5(open(x, 'rb').read()) for x in (bp, dp) if os.path.exists(x)}
        files, done = rebuild(stem, new)
        assert sorted(done) == sorted(new), (stem, set(new) - set(done))
        verify(stem, files, new)
        out = {}
        for path, data in files.items():
            fn = os.path.basename(path)
            open(os.path.join(SDIR, fn), 'wb').write(data)
            out[fn] = dict(live=live[fn], staged=md5(data))
        man[stem] = dict(files=out, textures={n: dict(kind='normal' if n in r['normal'] else 'spec', tpf=t, md5=md5(d),
                                                      **({'restored_original': True} if n in gone else {}))
                                              for n, (t, d) in sorted(new.items())})
        print(stem, len(new), 'textures ->', sorted(out))
    tmp = MAN + '.tmp'; json.dump(man, open(tmp, 'w'), indent=1); os.replace(tmp, MAN)
    print('staged %d chr, %d textures' % (sum(1 for m in man.values() if 'files' in m), sum(len(m.get('textures', {})) for m in man.values())))


if __name__ == '__main__':
    main()
