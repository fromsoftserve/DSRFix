"""Install / restore the partsbnd id-300 test (Giant Armor body only; c0000 is not touched).
  py -3 install_parts.py            back up the 2 live partsbnds (once) then copy build_parts/* over them
  py -3 install_parts.py --restore  copy the backups back
Backups: player_cloth/backup_parts/. Game root: DSR_GAME env var, else the Steam install."""
import os, sys, shutil, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.environ.get('DSR_GAME', r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED')
FILES = ['BD_A_2870.partsbnd.dcx', 'BD_A_2870_M.partsbnd.dcx']
BK = os.path.join(HERE, 'backup_parts')
BUILD = os.path.join(HERE, 'build_parts')


def h(p):
    return hashlib.sha1(open(p, 'rb').read()).hexdigest()[:8]


def main():
    restore = '--restore' in sys.argv
    os.makedirs(BK, exist_ok=True)
    for name in FILES:
        live = os.path.join(GAME, 'parts', name)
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
