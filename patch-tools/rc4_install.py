"""Install Dark Souls Re-Remastered RC4 content into the DSR game folder.

Skips mtd/, param/ and the parts archives owned by metal_roughness_patch (PTDE spec masks,
listed in original/parts_manifest.json). Every game file that gets overwritten is
backed up to rc4_backup/<relpath> first; files that did not exist are listed in
rc4_backup/_new_files.json so `--uninstall` can remove them.

    py -3 rc4_install.py              # install
    py -3 rc4_install.py --uninstall  # restore backups, delete added files
"""
import argparse, hashlib, json, os, shutil

SRC = r'D:\download\Dark Souls Re-Remastered RC4 02062026'
GAME = r'D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED'
HERE = os.path.dirname(os.path.abspath(__file__))
BACKUP = os.path.join(HERE, 'rc4_backup')
MANIFEST = os.path.join(HERE, 'metal_roughness_patch', 'original', 'parts_manifest.json')
SKIP_TOP = {'mtd', 'param'}


def md5(p):
    h = hashlib.md5()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 22), b''):
            h.update(b)
    return h.hexdigest()


def install():
    owned = set(json.load(open(MANIFEST)))
    new_list_path = os.path.join(BACKUP, '_new_files.json')
    new_files = json.load(open(new_list_path)) if os.path.exists(new_list_path) else []
    n = {'copied': 0, 'new': 0, 'same': 0, 'skipped': 0}
    for root, _, files in os.walk(SRC):
        for f in files:
            src = os.path.join(root, f)
            rel = os.path.relpath(src, SRC)
            top = rel.split(os.sep)[0].lower()
            if top in SKIP_TOP or (top == 'parts' and f in owned):
                n['skipped'] += 1
                continue
            dst = os.path.join(GAME, rel)
            if os.path.exists(dst):
                if os.path.getsize(dst) == os.path.getsize(src) and md5(dst) == md5(src):
                    n['same'] += 1
                    continue
                bak = os.path.join(BACKUP, rel)
                if not os.path.exists(bak):  # keep the first (pre-RC4) copy only
                    os.makedirs(os.path.dirname(bak), exist_ok=True)
                    shutil.copy2(dst, bak)
                n['copied'] += 1
            else:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if rel not in new_files:
                    new_files.append(rel)
                n['new'] += 1
            shutil.copy2(src, dst)
        os.makedirs(BACKUP, exist_ok=True)
        json.dump(new_files, open(new_list_path, 'w'), indent=0)
    print(n)


def uninstall():
    new_list_path = os.path.join(BACKUP, '_new_files.json')
    for rel in json.load(open(new_list_path)) if os.path.exists(new_list_path) else []:
        p = os.path.join(GAME, rel)
        if os.path.exists(p):
            os.remove(p)
    k = 0
    for root, _, files in os.walk(BACKUP):
        for f in files:
            if f == '_new_files.json':
                continue
            rel = os.path.relpath(os.path.join(root, f), BACKUP)
            shutil.copy2(os.path.join(root, f), os.path.join(GAME, rel))
            k += 1
    print('restored', k)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--uninstall', action='store_true')
    a = ap.parse_args()
    uninstall() if a.uninstall else install()
