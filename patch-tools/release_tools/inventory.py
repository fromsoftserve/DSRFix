"""Inventory every file in the DSR game root that differs from the vanilla Steam install.

Vanilla rule: a file is vanilla iff its mtime falls inside the Steam install window
(2026-11-18 02:21:00 .. 02:23:00 local). Steam writes every depot file in that window and
no mod tool here preserves a vanilla mtime on modified content (rc4_install's copy2 keeps
RC4 mtimes, which are outside the window). Everything else is a candidate.

Candidates are then split into SHIP / EXCLUDE (junk, backups, logs, unpacked folders,
tool projects). Output: inventory.json next to --out.
"""
import argparse, json, os, re, sys, time, datetime

GAME = r"D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED"
WIN_LO = datetime.datetime(2026, 11, 18, 2, 21, 0).timestamp()
WIN_HI = datetime.datetime(2026, 11, 18, 2, 23, 0).timestamp()
# 2026-11-26 the game folder was re-installed by Steam: a second vanilla window (13:59:15..14:00:59 observed)
WINDOWS = [(WIN_LO, WIN_HI), (datetime.datetime(2026, 11, 26, 13, 59, 0).timestamp(), datetime.datetime(2026, 11, 26, 14, 1, 0).timestamp())]

# top-level dirs that are not game content
SKIP_TOP = {"dlaa-native", "dsrr shader mod", "reremastered mod", "dsrr_backup", "dsrfix mod", "_dsrfix_readme"}
SKIP_TOP_PREFIX = ("_dsrfix_backup",)  # dated backups of replaced files

EXCLUDE_RULES = [
    (re.compile(r"-(tpfbhd|tpf-dcx|objbnd-dcx|partsbnd-dcx|chrbnd-dcx|chrtpfbhd|flver-dcx|ffxbnd-dcx|msgbnd-dcx|[a-z]+bnd(-dcx)?)/", re.I), "witchy unpacked folder"),
    (re.compile(r"\.(bak|orig|old|prev)(\.dcx)?$|\.bak[_.]|\.pre_[^/]*$| - copy|\(\d\)\.", re.I), "backup copy"),
    # dated / tagged backups: x.dll.bak-20261129-0334, x.dll.old_diag, dsr_maps.pre-splitgate.bak/...
    (re.compile(r"\.(bak|old)[-_]|\.bak/", re.I), "backup copy"),
    (re.compile(r"\.(log|csv|tmp|xml)$", re.I), "log/dump/xml"),
    (re.compile(r"^(dsr_rc\.ini\.bak_pre_stats)$", re.I), "backup copy"),
    # retired with the DLAA / Streamline removal (dsr_dlaa.dll -> dsrfix.dll); left in old installs, never shipped
    (re.compile(r"^(dsr_dlaa\.(dll|ini)|sl\.[a-z]+\.dll|nvngx_dlss\.dll)$", re.I), "retired DLAA/Streamline file"),
]


def classify(rel):
    for rx, why in EXCLUDE_RULES:
        if rx.search(rel):
            return why
    low = rel.lower()
    # loose uncompressed twins the game never reads when a .dcx exists
    if not low.endswith(".dcx") and os.path.exists(os.path.join(GAME, rel + ".dcx")) and not low.endswith((".tpfbdt", ".tpfbhd", ".chrtpfbdt", ".chrtpfbhd")):
        return "loose twin of .dcx (not loaded)"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    ship, excl, vanilla_n = [], [], 0
    for root, dirs, files in os.walk(GAME):
        relroot = os.path.relpath(root, GAME).replace("\\", "/")
        if relroot == ".":
            dirs[:] = [d for d in dirs if d.lower() not in SKIP_TOP and not d.lower().startswith(SKIP_TOP_PREFIX)]
            relroot = ""
        for f in files:
            p = os.path.join(root, f)
            rel = (relroot + "/" + f) if relroot else f
            st = os.stat(p)
            if any(lo <= st.st_mtime <= hi for lo, hi in WINDOWS):
                vanilla_n += 1
                continue
            rec = {"path": rel, "size": st.st_size,
                   "mtime": datetime.datetime.fromtimestamp(st.st_mtime).isoformat(timespec="seconds")}
            why = classify(rel)
            if why:
                rec["why"] = why
                excl.append(rec)
            else:
                ship.append(rec)
    out = {"generated": time.strftime("%Y-%m-%d %H:%M:%S"), "vanilla_files": vanilla_n,
           "ship": sorted(ship, key=lambda r: r["path"]), "exclude": sorted(excl, key=lambda r: r["path"])}
    with open(a.out, "w", encoding="utf-8") as fh:
        json.dump(out, fh, indent=1)
    gb = lambda L: sum(r["size"] for r in L) / 1e9
    print(f"vanilla {vanilla_n}  ship {len(ship)} ({gb(ship):.2f} GB)  exclude {len(excl)} ({gb(excl):.2f} GB)")
    by = {}
    for r in ship:
        k = r["path"].split("/")[0] if "/" in r["path"] else "(root)"
        n, s = by.get(k, (0, 0)); by[k] = (n + 1, s + r["size"])
    for k, (n, s) in sorted(by.items()):
        print(f"  ship {k:10s} {n:5d} {s/1e6:9.1f} MB")
    ex = {}
    for r in excl:
        n, s = ex.get(r["why"], (0, 0)); ex[r["why"]] = (n + 1, s + r["size"])
    for k, (n, s) in ex.items():
        print(f"  excl {k:34s} {n:5d} {s/1e6:9.1f} MB")


if __name__ == "__main__":
    main()
