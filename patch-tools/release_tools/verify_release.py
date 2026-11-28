"""Verify the release zip against the live game root.

1. zip CRC test of every entry
2. fresh inventory == manifest file list, and each live file's sha256 == manifest (live_sha256 for edited inis)
3. mtime-rule cross-check: every file classified vanilla that also has a pre-mod copy in rc4_backup/ or
   metal_roughness_patch/original/ must be byte-identical to it
"""
import hashlib, json, os, subprocess, sys, zipfile

GAME = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
MOD = os.path.join(GAME, "dsrr shader mod")  # rc4_backup lookups only
TOOLS = os.path.dirname(os.path.abspath(__file__))
OUT = "D:/download"
zips = sys.argv[1:]  # one full zip, or the core + assets zips (verified together as one build)
fail = 0


def sha(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(8 << 20), b""):
            h.update(b)
    return h.hexdigest()


man, names = {"files": []}, set()
for zp in zips:
    with zipfile.ZipFile(zp) as z:
        bad = z.testzip()
        print("1. testzip", os.path.basename(zp), "OK" if bad is None else f"BAD {bad}")
        fail += bad is not None
        mname = [n for n in z.namelist() if n.split("/")[-1].startswith("manifest") and n.endswith(".json")][0]
        part = json.loads(z.read(mname))["files"]
        dup = {e["path"] for e in part} & {e["path"] for e in man["files"]}
        if dup:
            print("   DUPLICATE across parts:", sorted(dup)[:10]); fail += len(dup)
        man["files"] += part
        names |= set(z.namelist())

inv_p = os.path.join(OUT, "inventory.verify.json")
subprocess.run([sys.executable, os.path.join(TOOLS, "inventory.py"), "--out", inv_p], check=True)
inv = json.load(open(inv_p, encoding="utf-8"))
mpaths = {e["path"]: e for e in man["files"]}
ipaths = {r["path"] for r in inv["ship"]}
miss = ipaths - set(mpaths); extra = set(mpaths) - ipaths
print(f"2. live candidates {len(ipaths)}, manifest {len(mpaths)}, not in zip {len(miss)}, gone from live {len(extra)}")
for p in sorted(miss)[:20]: print("   NOT IN ZIP", p)
for p in sorted(extra)[:20]: print("   GONE", p)
fail += len(miss) + len(extra)
nz = [p for p in mpaths if p not in names]
fail += len(nz)
if nz: print("   manifest entries missing from zip:", nz[:10])
changed = []
for p, e in mpaths.items():
    lp = os.path.join(GAME, p)
    if os.path.exists(lp) and sha(lp) != e.get("live_sha256", e["sha256"]):
        changed.append(p)
print(f"   live sha mismatches: {len(changed)}", changed[:20])
fail += len(changed)

# 3. mtime rule cross-check
import datetime
lo = datetime.datetime(2026, 11, 18, 2, 21, 0).timestamp(); hi = datetime.datetime(2026, 11, 18, 2, 23, 0).timestamp()
bases = [os.path.join(MOD, "rc4_backup"), os.path.join(MOD, "metal_roughness_patch", "original")]
checked = mism = 0
for base in bases:
    for root, _, files in os.walk(base):
        for f in files:
            bp = os.path.join(root, f)
            rel = os.path.relpath(bp, base)
            lp = os.path.join(GAME, rel)
            if not os.path.isfile(lp):
                continue
            st = os.stat(lp)
            if not (lo <= st.st_mtime <= hi):
                continue
            checked += 1
            if st.st_size != os.path.getsize(bp) or sha(lp) != sha(bp):
                mism += 1
                print("   VANILLA-BY-MTIME BUT DIFFERS from", os.path.basename(base), rel)
print(f"3. mtime rule: {checked} vanilla-classified files compared to pre-mod copies, {mism} differ")
print("RESULT:", "PASS" if fail == 0 else f"FAIL ({fail})", "| mtime-rule mismatches:", mism)
