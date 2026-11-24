"""Per-model foliage sway speed: put a slow copy of a wind MTD into an UNUSED vanilla MTD slot
and repoint one flver at it.

Wind sway lives in the FRPG_Wind_* vertex shaders. The phase is
    dot(windDir.xz, pos.xz) * 0.1 + time * g_WindSpeed + uv1.y / 1024 * g_WindPhaseScale
and the amplitude is uv1.x / 1024 * g_WindStrength (vertical part scaled by g_WindVerticality).
Every M_2Foliage / M_3Ivy MTD ships the same values (speed 0.3, strength 0.1, vert 0.4,
phase 0.5), so editing the MTD globally slows every bush and ivy patch in the game.

History: v1 (2026-11-23) added a NEW name (M_2FolSlow...) to MtdPatch.mtdbnd and CRASHED the
game on loading Firelink (AV in DarkSoulsRemastered.exe+0x22a9b2). Every vanilla MtdPatch
name also exists in Mtd.mtdbnd, so MtdPatch is likely override-only and new names are never
registered. v2 adds no names: it overwrites the data of SLOT_MTD, a vanilla Mtd.mtdbnd entry
that no file in the game references (scanned all 8364 archives), with the slowed clone.
The slot name is shorter than the source, so the flver string is rewritten in place
(null-terminated, rest of the old slot zero-filled).

Mtd.mtdbnd is owned by patch_mtd.py, which calls `apply_mtd()` as its last step, so rebuilds
keep this. Standalone:

    py -3 foliage_sway.py --dry-run
    py -3 foliage_sway.py --speed 0.15            # rewrites build/Mtd.mtdbnd.dcx + build flver
    py -3 foliage_sway.py --speed 0.15 --install  # also installs both (backs up live first)

Undo: copy foliage_sway_backup_2026-11-23/{mtd,map} back into the game.
"""
import argparse, os, re, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import souls_io as S

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.normpath(os.path.join(HERE, '..', '..'))
MOD = os.path.normpath(os.path.join(HERE, '..'))

FLVER = 'map/m10_02_00_00/m7012B2A10.flver.dcx'
SRC_MTD = 'M_2Foliage[DSB][L]_Edge.mtd'
SLOT_MTD = 'M_3Ivy[DSB][L].mtd'      # vanilla name, referenced by nothing in the game
BACKUP = os.path.join(MOD, 'foliage_sway_backup_2026-11-23')
PARAMS = ('g_WindSpeed', 'g_WindStrength', 'g_WindVerticality', 'g_WindPhaseScale')
DEFAULT = dict(g_WindSpeed=0.15)   # what patch_mtd.py applies


def mtd_float(b, name):
    m = re.search(re.escape(name.encode()) + rb'.{1,8}?float.{6,40}?\xca...\x01\x00\x00\x00', b, re.S)
    assert m, name
    return m.end(), struct.unpack_from('<f', b, m.end())[0]


def apply_mtd(d, want=DEFAULT, log=print):
    """d: decompressed Mtd.mtdbnd. Returns it with SLOT_MTD's data = slowed copy of SRC_MTD."""
    ents = S.bnd3_read(d)
    assert S.bnd3_rebuild(d, {}) == d, 'BND3 rebuild is not byte-identical'
    idx = {e['name'].split(S.SEP)[-1]: i for i, e in enumerate(ents)}
    src = ents[idx[SRC_MTD]]['data']
    clone = bytearray(src)
    for p in PARAMS:
        off, old = mtd_float(clone, p)
        new = want.get(p)
        new = old if new is None else new
        log('  %-18s %.3f -> %.3f' % (p, old, new))
        struct.pack_into('<f', clone, off, new)
    clone = bytes(clone)
    si = idx[SLOT_MTD]
    out = S.bnd3_rebuild(d, {si: clone})
    chk = S.bnd3_read(out)
    assert len(chk) == len(ents)
    for i, (a, b) in enumerate(zip(ents, chk)):
        assert a['name'] == b['name'] and a['id'] == b['id']
        assert b['data'] == (clone if i == si else a['data']), a['name']
    log('  %s <- slowed copy of %s' % (SLOT_MTD, SRC_MTD))
    return out


def repoint_flver(fd):
    old_s = SRC_MTD.encode('utf-16le')
    new_s = SLOT_MTD.encode('utf-16le')
    assert len(new_s) <= len(old_s)
    new_s = new_s + b'\0' * (len(old_s) - len(new_s))   # null-terminate, zero the rest
    hits = fd.count(old_s + b'\0\0')
    assert hits >= 1, 'flver does not use %s' % SRC_MTD
    return fd.replace(old_s + b'\0\0', new_s + b'\0\0'), hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--speed', type=float, default=DEFAULT['g_WindSpeed'], help='vanilla 0.3')
    ap.add_argument('--strength', type=float, help='g_WindStrength (vanilla 0.1)')
    ap.add_argument('--vert', type=float, help='g_WindVerticality (vanilla 0.4)')
    ap.add_argument('--phase', type=float, help='g_WindPhaseScale (vanilla 0.5)')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--install', action='store_true')
    a = ap.parse_args()
    want = dict(zip(PARAMS, (a.speed, a.strength, a.vert, a.phase)))

    # Mtd.mtdbnd: start from patch_mtd's build (== live install), re-apply the slot
    bpath = os.path.join(HERE, 'build', 'Mtd.mtdbnd.dcx')
    hdr, d = S.dcx_read(open(bpath, 'rb').read())
    mtd_out = S.dcx_write(hdr, apply_mtd(d, want))

    fsrc = os.path.join(BACKUP, FLVER) if os.path.exists(os.path.join(BACKUP, FLVER)) \
        else os.path.join(GAME, FLVER)
    fh, fd = S.dcx_read(open(fsrc, 'rb').read())
    fd2, hits = repoint_flver(fd)
    assert len(fd2) == len(fd)
    print('  flver: %d material path(s) -> %s (%s)' % (hits, SLOT_MTD, os.path.relpath(fsrc, GAME)))
    flv_out = S.dcx_write(fh, fd2)
    if a.dry_run:
        return
    os.makedirs(os.path.dirname(os.path.join(HERE, 'build', FLVER)), exist_ok=True)
    open(bpath, 'wb').write(mtd_out)
    open(os.path.join(HERE, 'build', FLVER), 'wb').write(flv_out)
    print('  wrote build/Mtd.mtdbnd.dcx, build/' + FLVER)
    if a.install:
        for rel in ('mtd/Mtd.mtdbnd.dcx', FLVER):
            b = os.path.join(BACKUP, rel)
            if not os.path.exists(b):
                os.makedirs(os.path.dirname(b), exist_ok=True)
                shutil.copy2(os.path.join(GAME, rel), b)
        open(os.path.join(GAME, 'mtd', 'Mtd.mtdbnd.dcx'), 'wb').write(mtd_out)
        open(os.path.join(GAME, FLVER), 'wb').write(flv_out)
        print('  INSTALLED (backup: %s)' % os.path.relpath(BACKUP, MOD))


if __name__ == '__main__':
    main()
