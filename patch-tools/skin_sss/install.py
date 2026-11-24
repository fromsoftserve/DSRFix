"""Skin SSS install: baked thickness maps + skin-patched fpo bundle + skin DLL.

  py -3 install.py            build skin_sss/build/{Common_Body.tpf,FaceGen.fgbnd} and verify them
  py -3 install.py --install  back up the four live files (once, to skin_sss/backup) and install
  py -3 install.py --restore  put the backups back

Maps come from bake.py (skin_sss/build/*_t.dds). The fpo bundle is skin_patch.py's output on the live bundle;
the DLL is the skin-sss branch build. --install refuses if the game is running or a live file is not the
version the payload was built against.
"""
import hashlib, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import souls_io as S  # noqa: E402

GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
BUILD = os.path.join(HERE, 'build')
BACKUP = os.path.join(HERE, 'backup')

BODY_MAPS = {n: n + '.dds' for n in ['BD_M_body_t', 'BD_F_body_t', 'FC_M_face_t', 'FC_F_face_t']}
FACE_MAPS = {'FG_face_gen_t': 'FG_face_gen_t.dds', 'FG_face_t': 'FG_face_t.dds'}

# live path, expected pre-install md5 (prefix), payload path
FILES = [
    (os.path.join(GAME, 'parts', 'Common_Body.tpf'), '74b2120a', os.path.join(BUILD, 'Common_Body.tpf')),
    (os.path.join(GAME, 'facegen', 'FaceGen.fgbnd'), '7ff4c5a1', os.path.join(BUILD, 'FaceGen.fgbnd')),
    (os.path.join(GAME, 'shader', 'FRPG_FlverPBL_fpo_DX11.shaderbnd.dcx'), ('a5046971', 'b9d89567', 'a76aba53'),  # pre-skin base, or an earlier skin / wetness install
     # skin_patch.py (fpo_skin.dcx) then wet_patch.py (scene wetness) on top
     os.path.join(HERE, '..', 'metal_roughness_patch', 'build', 'skin', 'fpo_skin_wet.dcx')),
    (os.path.join(GAME, 'dsr_dlaa.dll'), ('4f02006a', '841e0750', 'c85aa6a6'),
     os.path.join(GAME, 'dlaa-native', '.wt_skin', 'bin', 'Release', 'dsr_dlaa.dll')),
]


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def src(live):
    b = os.path.join(BACKUP, os.path.basename(live))
    return b if os.path.exists(b) else live


def swap_tpf(b, maps):
    ents = {t['name']: t for t in S.tpf_read(b)}
    rep = {}
    for name, fn in maps.items():
        dds = open(os.path.join(BUILD, fn), 'rb').read()
        old = ents[name]['dds']
        assert len(dds) == len(old) and dds[:128] == old[:128], (name, len(dds), len(old))
        rep[name] = (ents[name]['format'], dds)
    out = S.tpf_rebuild(b, rep)
    new = {t['name']: t for t in S.tpf_read(out)}
    for n, t in ents.items():
        want = rep[n][1] if n in rep else t['dds']
        assert new[n]['dds'] == want and new[n]['format'] == t['format'], n
    return out


def build():
    body = open(src(FILES[0][0]), 'rb').read()
    out = swap_tpf(body, BODY_MAPS)
    assert len(out) == len(body)
    open(FILES[0][2], 'wb').write(out)

    fg = open(src(FILES[1][0]), 'rb').read()
    assert fg[:4] == b'BND3'
    ents = S.bnd3_read(fg)
    k = next(i for i, e in enumerate(ents) if e['name'].lower().endswith('facegen.tpf'))
    tpf = swap_tpf(ents[k]['data'], FACE_MAPS)
    out = S.bnd3_rebuild(fg, {k: tpf})
    chk = S.bnd3_read(out)
    assert len(chk) == len(ents)
    for i, (a, c) in enumerate(zip(ents, chk)):
        assert c['name'] == a['name'] and c['id'] == a['id'] and c['data'] == (tpf if i == k else a['data']), a['name']
    assert len(out) == len(fg)
    open(FILES[1][2], 'wb').write(out)
    for live, want, pay in FILES:
        print('  %-40s live %s  payload %s' % (os.path.basename(live), md5(live)[:8], md5(pay)[:8]))


def game_running():
    r = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq DarkSoulsRemastered.exe'], capture_output=True, text=True)
    return 'DarkSoulsRemastered.exe' in r.stdout


def install():
    assert not game_running(), 'close the game first'
    os.makedirs(BACKUP, exist_ok=True)
    for live, want, pay in FILES:  # live must be the pre-install version or already this payload
        m = md5(live)
        assert m.startswith(tuple(want) if isinstance(want, tuple) else want) or m == md5(pay), \
            '%s is %s: neither the base %s nor this payload; rebuild against it' % (live, m[:8], want)
    for live, want, pay in FILES:
        bak = os.path.join(BACKUP, os.path.basename(live))
        if not os.path.exists(bak) and md5(live).startswith(want if isinstance(want, str) else want[0]):
            shutil.copy2(live, bak)
            print('backed up', os.path.basename(live), md5(bak)[:8])
    for live, want, pay in FILES:
        shutil.copy2(pay, live)
        assert md5(live) == md5(pay)
        print('installed', os.path.basename(live), md5(live)[:8])


def restore():
    assert not game_running(), 'close the game first'
    for live, want, pay in FILES:  # only roll back files that are still this payload (unless --force)
        bak = os.path.join(BACKUP, os.path.basename(live))
        if md5(live) != md5(pay) and '--force' not in sys.argv:
            print('SKIPPED', os.path.basename(live), md5(live)[:8], '(changed since install; --force to restore anyway)')
            continue
        shutil.copy2(bak, live)
        print('restored', os.path.basename(live), md5(live)[:8])


if __name__ == '__main__':
    if '--restore' in sys.argv:
        restore()
    else:
        build()
        if '--install' in sys.argv:
            install()
