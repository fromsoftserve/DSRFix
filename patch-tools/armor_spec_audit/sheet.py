"""Contact sheet for one archive: per albedo texture -> albedo | MTD class map | R rough | G metal | B mask | A | disagreement."""
import sys
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from common import *

def sheet(arch, out, size=384):
    texs, flvers = load_archive(os.path.join(PARTS, arch))
    rows = []
    for fname, d in flvers:
        fl = F.Flver(d); mt = mat_textures(fl)
        for dn in sorted({m.get('g_Diffuse') for m in mt if m.get('g_Diffuse') in texs}):
            sn = next(m.get('g_Specular') for m in mt if m.get('g_Diffuse') == dn)
            if sn not in texs: continue
            A = decode(texs[dn]['dds']); Sx = decode(texs[sn]['dds'])
            h, w = Sx.shape[:2]
            cm, ov = class_map(fl, dn, w, h, mt)
            G = Sx[..., 1] / 255.
            dis = np.zeros((h, w, 3), np.uint8)
            dis[(cm == 1) & (G < 0.5)] = (255, 0, 0)        # metal MTD but texel not metal
            dis[(cm > 1) & (G >= 0.5)] = (255, 255, 0)      # non-metal MTD but texel metal (gated)
            dis[(cm == 1) & (G >= 0.5)] = (40, 80, 160)
            dis[(cm > 1) & (G < 0.5)] = (60, 60, 60)
            dis[ov > 1] = (255, 0, 255)
            cls = np.zeros((h, w, 3), np.uint8)
            for k, c in CLASS_RGB.items(): cls[cm == k] = c
            tiles = [A[..., :3], cls] + [np.repeat(Sx[..., i:i+1], 3, 2) for i in range(4)] + [dis]
            tiles = [Image.fromarray(np.ascontiguousarray(t)).resize((size, int(size * h / w))) for t in tiles]
            rows.append((dn, sn, A.shape[:2], Sx.shape[:2], tiles))
            n1 = (cm == 1).sum(); 
            print(dn, A.shape[:2], sn, Sx.shape[:2], 'metalMTD texels', n1, 'of which G<.5: %.1f%%' % (100 * ((cm == 1) & (G < .5)).sum() / max(n1, 1)),
                  ' nonmetal G>=.5: %.1f%%' % (100 * ((cm > 1) & (G >= .5)).sum() / max((cm > 1).sum(), 1)), 'overlap px', (ov > 1).sum())
    Wt = size * 7; Ht = sum(r[4][0].size[1] + 18 for r in rows)
    im = Image.new('RGB', (Wt, Ht), (20, 20, 20)); dr = ImageDraw.Draw(im); y = 0
    for dn, sn, ash, ssh, tiles in rows:
        dr.text((4, y + 2), '%s %s   %s %s   [albedo | MTD class | R rough | G metal | B ptde | A | disagree]' % (dn, ash, sn, ssh), fill=(255, 255, 255))
        y += 18
        for i, t in enumerate(tiles): im.paste(t, (i * size, y))
        y += tiles[0].size[1]
    im.save(out)

if __name__ == '__main__':
    sheet(sys.argv[1], sys.argv[2])
