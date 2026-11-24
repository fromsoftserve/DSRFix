"""Silver Knight set brightness back up (2026-11-23, user: "the albedo needs to go back up, it's too dark").

The player set (parts _9560) is the 2048 PTDE port at PTDE brightness; chr_albedo_fix.py copied it into the Silver
Knight enemy (c2410). This keeps that picture but gains each albedo per channel to the brightness of the vanilla DSR
(QLOC) textures, read from chr_albedo_fix/backup/chr/c2410 (the pre-fix enemy). Applied to every *_9560* parts file,
WP_A_0212 and c2410, so player and enemy still match. Spec / normal maps untouched.

    py -3 sk_bright.py build      writes sk_staged/ + prints the report
    py -3 sk_bright.py install    game closed; backs up live files to sk_backup/ once
    py -3 sk_bright.py restore    puts sk_backup/ back
"""
import sys, os, glob, shutil, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import chr_albedo_fix as C  # noqa: E402

STAGED, BACKUP = os.path.join(HERE, 'sk_staged'), os.path.join(HERE, 'sk_backup')
CHR, PARTS = os.path.join(C.ROOT, 'chr'), os.path.join(C.ROOT, 'parts')


def build():
    if os.path.exists(STAGED):
        shutil.rmtree(STAGED)
    tmp = tempfile.mkdtemp()
    qloc = C.chr_textures(os.path.join(C.BACKUP, 'chr', 'c2410.chrbnd.dcx'))
    rep = {}
    for t, src in C.SK_SRC.items():
        dds = C.parts_textures(os.path.join(PARTS, src + '.partsbnd.dcx'))[t]
        rep[t] = C.scale_to(dds, qloc['c2410_' + t], t, tmp)
    # female legs: own texture (parts only), same target as the male legs
    lgf = 'LG_F_9560_LG_M_9560'
    lgf_dds = C.parts_textures(os.path.join(PARTS, 'LG_F_9560.partsbnd.dcx'))[lgf]
    lgf_new = C.scale_to(lgf_dds, qloc['c2410_LG_M_9560'], lgf, tmp)
    staged, done = {}, []
    for p in sorted(glob.glob(os.path.join(PARTS, '*_9560*.partsbnd.dcx')) + [os.path.join(PARTS, 'WP_A_0212.partsbnd.dcx')]):
        names = set(C.parts_textures(p))
        out, d = C.parts_rebuild(p, dict(rep, **{lgf: lgf_new}))
        staged.update(out); done += [(os.path.basename(p), n) for n in d]
        left = sorted(n for n in names if not n.endswith(('_n', '_s', '_N', '_S')) and n not in rep and n != lgf)
        if left:
            print('  not covered in %s: %s' % (os.path.basename(p), left))
    out, d = C.chr_rebuild(os.path.join(CHR, 'c2410.chrbnd.dcx'), {'c2410_' + t: v for t, v in rep.items()})
    assert len(d) == len(rep), d
    staged.update(out)
    for p, b in sorted(staged.items()):
        dst = os.path.join(STAGED, os.path.relpath(p, C.ROOT))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, 'wb').write(b)
    chk = C.chr_textures(os.path.join(STAGED, 'chr', 'c2410.chrbnd.dcx'))
    assert all(chk['c2410_' + t] == v for t, v in rep.items())
    print('\n'.join(C.REPORT))
    print('parts replaced:', ', '.join('%s:%s' % x for x in done))
    print('staged %d files' % len(staged))


def files():
    for d, _, fs in os.walk(STAGED):
        for f in fs:
            yield os.path.relpath(os.path.join(d, f), STAGED)


def install():
    assert not C.game_running(), 'close the game first'
    for rel in files():
        live, bak = os.path.join(C.ROOT, rel), os.path.join(BACKUP, rel)
        if not os.path.exists(bak):
            os.makedirs(os.path.dirname(bak), exist_ok=True)
            shutil.copy2(live, bak)
        shutil.copyfile(os.path.join(STAGED, rel), live)
        assert C.md5(open(live, 'rb').read()) == C.md5(open(os.path.join(STAGED, rel), 'rb').read())
        print('installed', rel, C.md5(open(live, 'rb').read()))


def restore():
    assert not C.game_running(), 'close the game first'
    for rel in [os.path.relpath(os.path.join(d, f), BACKUP) for d, _, fs in os.walk(BACKUP) for f in fs]:
        shutil.copyfile(os.path.join(BACKUP, rel), os.path.join(C.ROOT, rel))
        print('restored', rel)


if __name__ == '__main__':
    {'build': build, 'install': install, 'restore': restore}[sys.argv[1]]()
