"""Weapons lane: raw-signal sheets (albedo | mesh class | QLOC G | QLOC R | QLOC B | PTDE spec | PTDE albedo)."""
import sys, os, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from audit import ptde_tex
from build_spec import vanilla_spec, ptde_aligned
OUT = os.path.join(HERE, 'sheets', 'wp', 'explore'); os.makedirs(OUT, exist_ok=True)


def sheet(arch, size=320):
    texs, flvers = load_archive(os.path.join(PARTS, arch))
    for fname, d in flvers:
        fl = F.Flver(d); mt = mat_textures(fl)
        for dn in sorted({m.get('g_Diffuse') for m in mt if m.get('g_Diffuse') in texs}):
            sn = next(m['g_Specular'] for m in mt if m.get('g_Diffuse') == dn)
            A = decode(texs[dn]['dds']); h, w = A.shape[:2]
            cm, ov = class_map(fl, dn, w, h, mt)
            try: V, _ = vanilla_spec(arch, sn)
            except LookupError: continue
            P, corr = ptde_aligned(arch, dn, A)
            pt = ptde_tex(arch)
            sc = size / max(w, h); sz = (max(1, int(w * sc)), max(1, int(h * sc)))
            cmrgb = np.zeros((h, w, 3), np.uint8)
            for k, c in CLASS_RGB.items(): cmrgb[cm == k] = c
            tl = [A[..., :3], cmrgb, V[..., 1], V[..., 0], V[..., 2]]
            tl.append((P * 255).astype(np.uint8) if P is not None else (decode(pt[sn + '']) [..., :3] if sn in pt else np.zeros((8, 8, 3), np.uint8)))
            tl.append(decode(pt[dn])[..., :3] if dn in pt else np.zeros((8, 8, 3), np.uint8))
            if sn in pt: tl.append(decode(pt[sn])[..., :3])
            o = Image.new('RGB', (sz[0] * len(tl), sz[1] + 14)); dd = ImageDraw.Draw(o)
            dd.text((2, 1), '%s %dx%d spec %s corr %s | alb cls G R B P(aligned) PTDEalb PTDEspec(raw rgb)' % (dn, w, h, V.shape[1::-1], corr), fill=(255, 255, 0))
            for i, t in enumerate(tl):
                im = Image.fromarray(t).convert('RGB').resize(sz)
                o.paste(im, (i * sz[0], 14))
            o.save(os.path.join(OUT, dn + '.png'))


if __name__ == '__main__':
    for a in sys.argv[1:]:
        sheet(a if a.endswith('.dcx') else a + '.partsbnd.dcx')
