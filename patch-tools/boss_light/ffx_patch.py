"""Boss light FFX patch (2026-11-28). Usage: python ffx_patch.py <vanilla CommonEffects.ffxbnd.dcx> <out>

Sets the light radius of f0090006.ffx (bonfire firelight, light only, no textures) in place, to RADIUS. The game
builds its clustered light lists from the FFX radius, so this is the only way to give the boss lights (SpEffectVfx
243 -> FFX 90006, see boss_light_patch.py) a real long reach: DSRfix (rc_voxel.cpp PlaceBossLights) then shrinks the
buffer radius per light, which only drops cluster entries and never cuts the light off. Bonfires use the same FFX:
DSRfix puts every such light it does not treat as a boss light back to the vanilla R 5, w 0.2.

f0090006.ffx: light radius f32 at 0x374 (the only 5.0 in the file; light block pattern ... 1.0, 0, 0, R, 0, 0, 0, 1.0).
LOADED FILE: with DSRfix [Bonfire] PTDEBonfire=1 the game reads sfx/FRPG_SfxBnd_CommonEffects_ptdebonfire.ffxbnd.dcx
(bonfire.cpp redirects CreateFile), so patch THAT file too (same layout). The R15 and clone tests that 'failed' had
patched only the plain CommonEffects file.
Dead end (probably only because of the redirect, untested since): adding a cloned FFX (new id, other radius) as a new bnd entry, at bnd id 200084 or as
ffx id 1331 after the last ffx: SpEffectVfx pointing to it never spawned a light in game.
"""
import struct, sys
sys.path[:0] = [r'D:/DSRFix google neon test/patch-tools/metal_roughness_patch']
import souls_io as so

SRC = 90006
RADIUS = 15.0  # must match kBossFfxRadius in rc_voxel.cpp


def main(src, dst):
    raw = open(src, 'rb').read()
    hdr, d = so.dcx_read(raw)
    ents = so.bnd3_read(d)
    e = next(e for e in ents if e['name'].endswith('f%07d.ffx' % SRC))
    b = d[e['_o']:e['_o'] + 24]
    flags, size, off = struct.unpack_from('<III', b, 0)
    assert size == len(e['data']) and d[off:off + size] == e['data']
    assert struct.unpack_from('<I', d, off + 0x38)[0] == SRC and struct.unpack_from('<f', d, off + 0x374)[0] == 5.0
    out = bytearray(d)
    struct.pack_into('<f', out, off + 0x374, RADIUS)
    out = bytes(out)
    assert sum(x != y for x, y in zip(out, d)) <= 4 and len(out) == len(d)
    res = so.dcx_write(hdr, out)
    assert so.dcx_read(res)[1] == out
    open(dst, 'wb').write(res)
    print('f%07d.ffx radius 5.0 ->' % SRC, RADIUS, '; wrote', dst, len(res))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
