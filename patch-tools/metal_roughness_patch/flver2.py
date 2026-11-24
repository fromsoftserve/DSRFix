"""Read-only-ish FLVER2 parser for DS1 / DSR (version 0x2000C..0x2000D, little endian).

Parses the header, materials, meshes, face sets, vertex buffers and buffer layouts, decodes
positions (and normals when present) and triangulates face sets the way SoulsFormats does
(strips with 0xFFFF restarts and degenerate-triangle skipping, or plain lists).

Writes are limited to in-place byte patches that keep every offset (see `patch_cull`), plus a
data-appending helper (`append_faces`) that adds index data at the end of the file.

Layout reference: SoulsFormats FLVER2 (JKAnderson / soulsmods), cross-checked against the
DSR map pieces in map/m10_00_00_00.
"""
import struct

HDR = 0x80
DUMMY_SZ, MAT_SZ, BONE_SZ, MESH_SZ, FS_SZ, VB_SZ, LAYOUT_SZ, TEX_SZ = \
    0x40, 0x20, 0x80, 0x30, 0x20, 0x20, 0x10, 0x20

FS_LOD1, FS_LOD2, FS_EDGE, FS_MBLUR = 0x01000000, 0x02000000, 0x40000000, 0x80000000

# Buffer layout member types -> byte size
TYPE_SIZE = {0x01: 8, 0x02: 12, 0x03: 16, 0x10: 4, 0x11: 4, 0x12: 4, 0x13: 4, 0x15: 4,
             0x16: 8, 0x18: 8, 0x1A: 8, 0x2E: 4, 0x2F: 4, 0xF0: 0}
SEM_POS, SEM_WEIGHT, SEM_BONE, SEM_NORMAL, SEM_UV, SEM_TANGENT, SEM_BITAN, SEM_COLOR = \
    0, 1, 2, 3, 5, 6, 7, 10


def _u16(b, o):
    e = o
    while b[e:e + 2] != b'\0\0':
        e += 2
    return b[o:e].decode('utf-16le')


class Flver:
    def __init__(self, data):
        self.b = b = bytes(data)
        assert b[:6] == b'FLVER\0' and b[6:8] == b'L\0', b[:8]
        (self.version, self.data_off, self.data_len, nd, nm, nb, nmesh, nvb) = \
            struct.unpack_from('<8i', b, 0x08)
        self.bbmin = struct.unpack_from('<3f', b, 0x28)
        self.bbmax = struct.unpack_from('<3f', b, 0x34)
        self.true_faces, self.total_faces = struct.unpack_from('<ii', b, 0x40)
        self.index_size = b[0x48]
        self.unicode = b[0x49]
        nfs, nlay, ntex = struct.unpack_from('<3i', b, 0x50)
        o = HDR + nd * DUMMY_SZ
        self.mat_off = o
        self.materials = []
        for i in range(nm):
            no, mo, tc, ti, flags, gx, u18, _ = struct.unpack_from('<8i', b, o + i * MAT_SZ)
            self.materials.append(dict(name=_u16(b, no), mtd=_u16(b, mo), tex_count=tc,
                                       tex_index=ti, flags=flags))
        o += nm * MAT_SZ + nb * BONE_SZ
        self.mesh_off = o
        self.meshes = []
        for i in range(nmesh):
            mo = o + i * MESH_SZ
            dyn = b[mo]
            mat, z1, z2, defbone, bcount, bbo, boneo, fsc, fso, vbc, vbo = \
                struct.unpack_from('<11i', b, mo + 4)
            fs_idx = list(struct.unpack_from('<%di' % fsc, b, fso))
            vb_idx = list(struct.unpack_from('<%di' % vbc, b, vbo))
            self.meshes.append(dict(i=i, dynamic=dyn, material=mat, default_bone=defbone,
                                    bone_count=bcount, facesets=fs_idx, vbuffers=vb_idx))
        o += nmesh * MESH_SZ
        self.fs_off = o
        self.facesets = []
        for i in range(nfs):
            fo = o + i * FS_SZ
            flags, = struct.unpack_from('<I', b, fo)
            strip, cull, u06, u07 = b[fo + 4], b[fo + 5], b[fo + 6], b[fo + 7]
            icount, ioff, ilen, z, isz, z2 = struct.unpack_from('<6i', b, fo + 8)
            isz = isz or self.index_size
            self.facesets.append(dict(i=i, hdr=fo, flags=flags, strip=strip, cull=cull,
                                      u06=u06, u07=u07, icount=icount, ioff=ioff,
                                      ilen=ilen, isz=isz))
        o += nfs * FS_SZ
        self.vb_off = o
        self.vbuffers = []
        for i in range(nvb):
            bi, li, vsz, vcount, z1, z2, blen, boff = struct.unpack_from('<8i', b, o + i * VB_SZ)
            self.vbuffers.append(dict(index=bi, layout=li, vsize=vsz, vcount=vcount,
                                      blen=blen, boff=boff))
        o += nvb * VB_SZ
        self.layouts = []
        for i in range(nlay):
            mc, z1, z2, mo = struct.unpack_from('<4i', b, o + i * LAYOUT_SZ)
            mem = [struct.unpack_from('<5i', b, mo + k * 0x14) for k in range(mc)]
            self.layouts.append([dict(unk=m[0], off=m[1], type=m[2], sem=m[3], idx=m[4])
                                 for m in mem])
        o += nlay * LAYOUT_SZ
        self.tex_off = o
        self.textures = []
        for i in range(ntex):
            po, to = struct.unpack_from('<ii', b, o + i * TEX_SZ)
            self.textures.append((_u16(b, to), _u16(b, po)))

    # -------------------------------------------------------------- geometry
    def indices(self, fs):
        fs = self.facesets[fs] if isinstance(fs, int) else fs
        o = self.data_off + fs['ioff']
        if fs['isz'] == 16:
            return list(struct.unpack_from('<%dH' % fs['icount'], self.b, o))
        assert fs['isz'] == 32, fs['isz']
        return list(struct.unpack_from('<%dI' % fs['icount'], self.b, o))

    def triangles(self, fs, include_degenerate=False):
        """-> list of (a, b, c) in the winding the GPU sees (front = clockwise in D3D)."""
        fs = self.facesets[fs] if isinstance(fs, int) else fs
        ix = self.indices(fs)
        out = []
        if not fs['strip']:
            for k in range(0, len(ix) - 2, 3):
                out.append((ix[k], ix[k + 1], ix[k + 2]))
            return out
        restart = 0xFFFF if fs['isz'] == 16 else 0xFFFFFFFF
        flip = False
        for k in range(len(ix) - 2):
            a, b_, c = ix[k], ix[k + 1], ix[k + 2]
            if a == restart or b_ == restart or c == restart:
                flip = False
                continue
            if include_degenerate or (a != b_ and b_ != c and a != c):
                out.append((a, b_, c) if not flip else (b_, a, c))
            flip = not flip
        return out

    def _member(self, vb, sem, idx=0):
        for m in self.layouts[vb['layout']]:
            if m['sem'] == sem and m['idx'] == idx:
                return m
        return None

    def positions(self, mesh):
        mesh = self.meshes[mesh] if isinstance(mesh, int) else mesh
        for vbi in mesh['vbuffers']:
            vb = self.vbuffers[vbi]
            m = self._member(vb, SEM_POS)
            if m is None:
                continue
            assert m['type'] in (0x02, 0x03), hex(m['type'])
            base = self.data_off + vb['boff'] + m['off']
            return [struct.unpack_from('<3f', self.b, base + k * vb['vsize'])
                    for k in range(vb['vcount'])]
        raise LookupError('no position member')

    def normals(self, mesh):
        """Normals as floats in [-1,1]; None when the layout has no decodable normal."""
        mesh = self.meshes[mesh] if isinstance(mesh, int) else mesh
        for vbi in mesh['vbuffers']:
            vb = self.vbuffers[vbi]
            m = self._member(vb, SEM_NORMAL)
            if m is None:
                continue
            base = self.data_off + vb['boff'] + m['off']
            out = []
            for k in range(vb['vcount']):
                o = base + k * vb['vsize']
                t = m['type']
                if t == 0x02:
                    out.append(struct.unpack_from('<3f', self.b, o))
                elif t == 0x03:
                    out.append(struct.unpack_from('<3f', self.b, o))
                elif t in (0x10, 0x11, 0x13, 0x2F):
                    x, y, z, w = self.b[o:o + 4]
                    out.append(((x - 127) / 127, (y - 127) / 127, (z - 127) / 127))
                elif t == 0x12:
                    x, y, z, w = struct.unpack_from('<4b', self.b, o)
                    out.append((x / 127, y / 127, z / 127))
                elif t == 0x1A:
                    x, y, z, w = struct.unpack_from('<4h', self.b, o)
                    out.append((x / 32767, y / 32767, z / 32767))
                else:
                    return None
            return out
        return None

    def mesh_lod0_facesets(self, mesh):
        mesh = self.meshes[mesh] if isinstance(mesh, int) else mesh
        return [self.facesets[i] for i in mesh['facesets']
                if not self.facesets[i]['flags'] & (FS_LOD1 | FS_LOD2 | FS_MBLUR)]


# ------------------------------------------------------------------ patches
def patch_cull(data, faceset_ids, value=0):
    """Set the CullBackfaces byte of the given face sets in place (offsets untouched)."""
    b = bytearray(data)
    fl = Flver(data)
    for i in faceset_ids:
        b[fl.facesets[i]['hdr'] + 5] = value
    return bytes(b)
