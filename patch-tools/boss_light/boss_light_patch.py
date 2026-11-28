"""Boss hero-light experiment: adds resident light SpEffects to boss NpcParam rows.
usage: python boss_light_patch.py <GameParam.parambnd.dcx in> <out>   (in may be the vanilla backup)"""
import sys, struct
sys.path[:0] = [r'D:/DSRFix google neon test/patch-tools/metal_roughness_patch',
                r'D:/DSRFix google neon test/patch-tools/drawparam_compare']
import souls_io as so, paramlib as pl
M = {'SpEffectParam': 'SpEffect', 'SpEffectVfxParam': 'SpEffectVfx'}
_ob = pl.bank_of; pl.bank_of = lambda f: M.get(_ob(f), _ob(f))

def param_add_rows(d, new):
    """new: list of (id, rowbytes, namebytes). Appends rows at the end of the table;
    existing data/name blocks are kept verbatim and relocated."""
    so_, ds = struct.unpack_from('<IH', d, 0)
    cnt = struct.unpack_from('<H', d, 0xA)[0]
    t = [struct.unpack_from('<III', d, 0x30 + 12 * i) for i in range(cnt)]
    rsz = t[1][1] - t[0][1]
    data = d[ds:so_]; names = d[so_:]
    k = len(new); dshift = 12 * k; nshift = dshift + rsz * k
    ndata = bytearray(data); nnames = bytearray(names); tab = bytearray()
    for rid, do, no in t:
        tab += struct.pack('<III', rid, do + dshift, no + nshift)
    for rid, rb, nb in new:
        assert len(rb) == rsz
        tab += struct.pack('<III', rid, ds + dshift + len(ndata), so_ + nshift + len(nnames))
        ndata += rb; nnames += nb + b'\0'
    # data block must stay contiguous before the names: rows appended after old data,
    # so old name offsets shift by the new rows' data too (already in nshift)
    h = bytearray(d[:0x30])
    struct.pack_into('<IH', h, 0, so_ + nshift, ds + dshift)
    struct.pack_into('<H', h, 0xA, cnt + k)
    out = bytes(h) + bytes(tab) + bytes(ndata) + bytes(nnames)
    assert len(out) == len(d) + nshift + sum(len(n) + 1 for _, _, n in new)
    return out

def rowmap(d, bank):
    cnt = struct.unpack_from('<H', d, 0xA)[0]
    return {struct.unpack_from('<I', d, 0x30 + 12 * i)[0]: struct.unpack_from('<I', d, 0x34 + 12 * i)[0] for i in range(cnt)}

def patch(raw):
    hdr, bnd = so.dcx_read(raw)
    ents = so.bnd3_read(bnd)
    idx = {e['name'].split(so.SEP)[-1]: i for i, e in enumerate(ents)}
    # gate: no-op rebuilds are byte-identical
    assert param_add_rows(ents[idx['SpEffectParam.param']]['data'], []) == ents[idx['SpEffectParam.param']]['data']
    assert so.bnd3_rebuild(bnd, {}) == bnd
    rep = {}
    # --- SpEffectVfx 243: clone 34 (resident NPC sfx), midst = f0090006 bonfire firelight on dummy 220
    vd = ents[idx['SpEffectVfxParam.param']]['data']; vm = rowmap(vd, 'SpEffectVfx')
    vrow = bytearray(vd[vm[34]:vm[34] + 64])
    pl.write_fields(vrow, 0, 'SpEffectVfx', 'dsr', {'midstSfxId': 90006, 'midstDmyId': 220})
    vrow2 = bytearray(vrow)  # 244: same, FFX 90096 = 90006 clone with R 5.5 (ffx_patch.py; Smough's DSRfix tag)
    pl.write_fields(vrow2, 0, 'SpEffectVfx', 'dsr', {'midstSfxId': 90096})
    rep[idx['SpEffectVfxParam.param']] = param_add_rows(vd, [(243, bytes(vrow), 'BossLight_FFX90006'.encode()),
                                                             (244, bytes(vrow2), 'BossLight_FFX90096'.encode())])
    # --- SpEffect 99000 (Smough): clone 620 Cast Light, infinite.  99001 (Ornstein): clone 5001 -> vfx 243
    sd = ents[idx['SpEffectParam.param']]['data']; sm = rowmap(sd, 'SpEffect')
    a = bytearray(sd[sm[620]:sm[620] + 368]); pl.write_fields(a, 0, 'SpEffect', 'dsr', {'effectEndurance': -1.0})
    b = bytearray(sd[sm[5001]:sm[5001] + 368]); pl.write_fields(b, 0, 'SpEffect', 'dsr', {'stateInfo': 243})
    c = bytearray(b); pl.write_fields(c, 0, 'SpEffect', 'dsr', {'stateInfo': 244})  # 99002 (Smough) -> vfx 244
    rep[idx['SpEffectParam.param']] = param_add_rows(sd, [(99000, bytes(a), b'BossLight_CastLight'), (99001, bytes(b), b'BossLight_FFX'),
                                                          (99002, bytes(c), b'BossLight_FFX_R55')])
    # --- NpcParam spEffectID2
    nd = bytearray(ents[idx['NpcParam.param']]['data']); nm = rowmap(nd, 'NpcParam')
    # Live 2026-11-28: all bosses -> 99001 (FFX 90006; 99002/90096 do not exist in the _ptdebonfire ffxbnd). 223000 = Stray Demon (c2231).
    for rid, sid in ((236000, 99001), (236001, 99001), (527000, 99001), (527100, 99001), (223000, 99001)):  # 2026-11-28: Cast Light (99000) gave NPCs no light
        pl.write_fields(nd, nm[rid], 'NpcParam', 'dsr', {'spEffectID2': sid})
    rep[idx['NpcParam.param']] = bytes(nd)
    return so.dcx_write(hdr, so.bnd3_rebuild(bnd, rep)), rep, idx

if __name__ == '__main__':
    raw = open(sys.argv[1], 'rb').read()
    out, rep, idx = patch(raw)
    open(sys.argv[2], 'wb').write(out)
    print('wrote', sys.argv[2], len(out))
