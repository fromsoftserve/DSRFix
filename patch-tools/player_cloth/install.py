"""Install / restore the player Giant Armor cloth rig.
  py -3 install.py           back up the 4 live files (once) then copy player_cloth/build/* over them
  py -3 install.py --restore copy the backups back
Backups: player_cloth/backup/ (taken from the live files at first install)."""
import os, sys, shutil, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.dirname(os.path.dirname(HERE))
FILES = {'c0000.anibnd.dcx': 'chr', 'c0000.chrbnd.dcx': 'chr',
         'BD_A_2870.partsbnd.dcx': 'parts', 'BD_A_2870_M.partsbnd.dcx': 'parts'}
BK = os.path.join(HERE, 'backup')
BUILD = os.path.join(HERE, 'build')


def h(p):
    return hashlib.sha1(open(p, 'rb').read()).hexdigest()[:8]


def main():
    restore = '--restore' in sys.argv
    os.makedirs(BK, exist_ok=True)
    for name, sub in FILES.items():
        live = os.path.join(GAME, sub, name)
        bk = os.path.join(BK, name)
        new = os.path.join(BUILD, name)
        if restore:
            shutil.copy2(bk, live)
            print('restored', name, h(live))
            continue
        if not os.path.exists(bk):
            if h(live) == h(new):
                sys.exit('%s: live already equals build and no backup exists; refusing' % name)
            shutil.copy2(live, bk)
            print('backed up', name, h(bk))
        shutil.copy2(new, live)
        print('installed', name, h(live))


if __name__ == '__main__':
    main()
