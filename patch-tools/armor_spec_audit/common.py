"""Shared helpers for the armor spec audit (read-only)."""
import os, sys, io, struct
import numpy as np
from PIL import Image, ImageDraw
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S
import flver2 as F
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
PARTS = os.path.join(GAME, 'parts')
WORK = os.path.join(HERE, 'work')
PTDE_DATA = r'D:\SteamLibrary\steamapps\common\Dark Souls Prepare to Die Edition\DATA'

CLASS_OF = [('Metal', 'metal'), ('DullLeather', 'dull'), ('Leather', 'leather'), ('RoughCloth', 'cloth'),
            ('Wet', 'wet'), ('Body', 'skin'), ('Ghost', 'ghost')]
CLASS_ID = {'none': 0, 'metal': 1, 'leather': 2, 'dull': 3, 'cloth': 4, 'wet': 5, 'skin': 6, 'ghost': 7, 'other': 8}
CLASS_RGB = {0: (0, 0, 0), 1: (90, 170, 255), 2: (200, 120, 40), 3: (120, 80, 40), 4: (60, 160, 60),
             5: (200, 200, 255), 6: (255, 160, 160), 7: (128, 0, 128), 8: (255, 255, 0)}


def mtd_class(mtd):
    for k, c in CLASS_OF:
        if k in mtd:
            return c
    return 'other'


def decode(dds):
    return np.asarray(Image.open(io.BytesIO(dds)).convert('RGBA'))


def load_archive(path):
    bnd = S.bnd3_read(S.maybe_dcx(open(path, 'rb').read()))
    texs, flvers = {}, []
    for e in bnd:
        d = S.maybe_dcx(e['data'])
        if d[:4] == b'TPF\0':
            for t in S.tpf_read(d):
                texs[t['name']] = t
        elif d[:6] == b'FLVER\0':
            flvers.append((e['name'].split(S.SEP)[-1], d))
    return texs, flvers


def uvs(fl, mesh, idx=0):
    """UV set `idx` (counting UV members and UV pairs) for a mesh, as float arrays (u, v)."""
    for vbi in mesh['vbuffers']:
        vb = fl.vbuffers[vbi]
        k = 0
        for m in fl.layouts[vb['layout']]:
            if m['sem'] != F.SEM_UV:
                continue
            t = m['type']
            n = 2 if t == 0x16 else 1
            if idx < k + n:
                sub = idx - k
                base = fl.data_off + vb['boff'] + m['off']
                raw = fl.b
                cnt, vs = vb['vcount'], vb['vsize']
                arr = np.frombuffer(raw, dtype=np.uint8, count=cnt * vs, offset=fl.data_off + vb['boff']).reshape(cnt, vs)
                o = m['off']
                if t in (0x01,):
                    a = arr[:, o:o + 8].copy().view('<f4').reshape(cnt, 2)
                elif t == 0x02:
                    a = arr[:, o:o + 12].copy().view('<f4').reshape(cnt, 3)[:, :2]
                elif t in (0x15, 0x16, 0x1A):
                    a = arr[:, o:o + (8 if t == 0x16 else 4) + (4 if t == 0x1A else 0)].copy().view('<i2')
                    a = a.reshape(cnt, -1)[:, 2 * sub:2 * sub + 2].astype(np.float32) / 1024.0
                elif t == 0x03:
                    a = arr[:, o:o + 16].copy().view('<f4').reshape(cnt, 4)[:, 2 * sub:2 * sub + 2]
                else:
                    raise ValueError('uv type %x' % t)
                return a
            k += n
    return None


def class_map(fl, tex_name, W, H, mats_tex):
    """Rasterize every LOD0 face of every material that binds `tex_name` as g_Diffuse into an
    HxW map of class ids (later materials paint over earlier). Also returns per-class coverage
    counts so overlaps can be reported."""
    img = Image.new('L', (W, H), 0)
    dr = ImageDraw.Draw(img)
    overlap = np.zeros((H, W), np.uint8)
    for mesh in fl.meshes:
        mat = fl.materials[mesh['material']]
        tx = mats_tex[mesh['material']]
        if tx.get('g_Diffuse') != tex_name:
            continue
        cid = CLASS_ID[mtd_class(mat['mtd'])]
        uv = uvs(fl, mesh, 0)
        if uv is None:
            continue
        layer = Image.new('L', (W, H), 0)
        ld = ImageDraw.Draw(layer)
        for fs in fl.mesh_lod0_facesets(mesh):
            if fs['flags'] & F.FS_EDGE:
                pass
            for a, b, c in fl.triangles(fs):
                pts = [((uv[i, 0] % 1.0) * W, (uv[i, 1] % 1.0) * H) for i in (a, b, c)]
                # skip triangles that wrap (rare in armor atlases)
                xs = [p[0] for p in pts]; ys = [p[1] for p in pts]
                if max(xs) - min(xs) > W / 2 or max(ys) - min(ys) > H / 2:
                    continue
                ld.polygon(pts, fill=1)
                dr.polygon(pts, fill=cid)
        overlap += np.asarray(layer)
    return np.asarray(img), overlap


def mat_textures(fl):
    out = []
    for m in fl.materials:
        d = {}
        for typ, path in fl.textures[m['tex_index']:m['tex_index'] + m['tex_count']]:
            d.setdefault(typ, path.replace(S.SEP, '/').split('/')[-1].rsplit('.', 1)[0] if path else '')
        out.append(d)
    return out

# which island/decision set the tools work on: 'pilot' (5 sets) or 'fleet' (all armor)
RUN = os.environ.get('AS_RUN', 'pilot')
ISL_JSON = os.path.join(WORK, RUN + '_islands.json')
DEC_JSON = os.path.join(WORK, RUN + '_decisions.json')
