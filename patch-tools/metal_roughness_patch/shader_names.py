"""Map 32-hex DXBC hashes (bytes 4..19 of the DXBC blob, as the DLL logs them) to shader names.

Usage: py -3 shader_names.py <log file or hashes...>
Scans the installed bundles in ../../shader plus original/ (pre-patch fpo), and annotates every hash it finds.
"""
import sys, re, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..', 'shader'))


def table():
    names = {}
    srcs = [(os.path.join(GAME, f), '') for f in os.listdir(GAME) if f.endswith('_DX11.shaderbnd.dcx')]
    srcs.append((os.path.join(HERE, 'original', 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'), ' (orig)'))
    for path, tag in srcs:
        if not os.path.exists(path):
            continue
        for e in S.bnd3_read(S.maybe_dcx(open(path, 'rb').read())):
            d = e['data']
            i = d.find(b'DXBC')
            if i < 0:
                continue
            names.setdefault(d[i + 4:i + 20].hex(), e['name'].split(chr(92))[-1] + tag)
    return names


def main():
    names = table()
    args = sys.argv[1:]
    if len(args) == 1 and os.path.exists(args[0]):
        text = open(args[0], encoding='utf-8', errors='replace').read()
        if '[reflect]' in text:
            text = '\n'.join(l for l in text.splitlines() if '[reflect]' in l)
        print(re.sub(r'\b([0-9a-f]{32})\b', lambda m: m.group(1)[:8] + '=' + names.get(m.group(1), '?'), text))
    else:
        for h in args:
            print(h, names.get(h.lower(), '?'))


if __name__ == '__main__':
    main()
