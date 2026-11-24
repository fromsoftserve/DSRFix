"""Decode PTDE vs DSR versions of SFX textures (mip 0) with Pillow and report the mean absolute RGBA
difference; writes side-by-side PNGs (PTDE | DSR) to work/texdiff/ for a visual check.
usage: py -3 -I texdiff.py <tex ids,>"""
import io, os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from PIL import Image
import numpy as np
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import texcmp as T
import souls_io as S

OUT = os.path.join(HERE, 'work', 'texdiff')


def decode(dds):
    im = Image.open(io.BytesIO(dds))
    im.load()
    return np.asarray(im.convert('RGBA')).astype(np.float32)


if __name__ == '__main__':
    os.makedirs(OUT, exist_ok=True)
    P, D = T.load_ptde(), T.load_dsr()
    for i in [int(x) for x in sys.argv[1].split(',') if x]:
        n = 's%05d.tpf' % i
        if n not in P or n not in D:
            print(n, 'missing', n in P, n in D); continue
        a = S.tpf_read(P[n])[0]['dds']
        b = S.tpf_read(D[n][0][1])[0]['dds']
        try:
            A, B = decode(a), decode(b)
        except Exception as e:
            print(n, 'decode failed', e); continue
        if A.shape != B.shape:
            print(n, 'shape', A.shape, B.shape); continue
        d = np.abs(A - B).mean(axis=(0, 1))
        print('%s  mean|diff| RGBA %s   PTDE mean %s  DSR mean %s' % (
            n, np.round(d, 1), np.round(A.mean(axis=(0, 1)), 1), np.round(B.mean(axis=(0, 1)), 1)))
        h, w = A.shape[:2]
        img = Image.new('RGBA', (w * 2 + 4, h), (255, 0, 255, 255))
        img.paste(Image.fromarray(A.astype(np.uint8)), (0, 0))
        img.paste(Image.fromarray(B.astype(np.uint8)), (w + 4, 0))
        img.save(os.path.join(OUT, n.replace('.tpf', '.png')))
