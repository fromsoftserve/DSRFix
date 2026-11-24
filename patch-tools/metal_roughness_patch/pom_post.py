"""pom_patch.py's perf pass (default knobs) as a pure file-to-file post-pass, for reproducible rebuilds.

pom_patch.py build reads the INSTALLED bundle and rewrites build/variants/pom_perf.json (its install / restore state);
this wrapper does neither: it reads IN, applies the same pom_patch.patch() to the same 18 Parallax programs and writes
OUT. On the 38d03b79 base it reproduces the installed 1b8960d5 byte for byte.

  py -3 pom_post.py IN.dcx OUT.dcx
"""
import argparse, hashlib, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_shaders as ps
import pom_patch


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('inp')
    ap.add_argument('out')
    a = ap.parse_args()
    knobs = argparse.Namespace(fade=[0.5, 1.5], flat=0.98, nfix=True)
    h, d = ps.read_dcx(a.inp)
    ents = ps.bnd3_entries(d)
    new = {}
    for j, e in enumerate(ents):
        blob = d[e[2]:e[2] + e[1]]
        txt = ps.disassemble(blob).replace('\0', '')
        if not re.search(r'gFC_ParallaxParams;\s*// Offset:\s*\d+ Size:\s*\d+\s*\n', txt):
            continue
        new[j], _ = pom_patch.patch(blob, knobs)
    assert len(new) == 18, len(new)
    open(a.out, 'wb').write(ps.write_dcx(h, ps.bnd3_rebuild(d, ents, new)))
    print('pom post-pass: 18 programs -> %s (%s)' % (a.out, hashlib.md5(open(a.out, 'rb').read()).hexdigest()))


if __name__ == '__main__':
    main()
