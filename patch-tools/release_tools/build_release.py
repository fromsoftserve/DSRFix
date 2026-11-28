"""Build the drop-in release zip straight from the live game root (no staging copy).

  py release_tools/build_release.py --inventory release/inventory.json --version 1.0.0

Zip layout (extract into the DARK SOULS REMASTERED folder):
  <game-relative paths ...>
  _DSRR_README_and_Redist/README.md, manifest.json, vc_redist.x64.exe

Release ini overrides (debug logging only; see RELEASE_INI below) are applied in memory; the
live inis are never touched. Every file is sha256-hashed while it is written.
"""
import argparse, configparser, hashlib, io, json, os, re, sys, time, zipfile

GAME = r"D:\SteamLibrary\steamapps\common\DARK SOULS REMASTERED"
MOD = os.path.join(GAME, "dsrr shader mod")  # old tool folder (rc4_backup lookups only; may no longer exist)
OUT = "D:/download"  # zips + manifests are written here (on D:, outside the game root)
VCREDIST = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\v143\vc_redist.x64.exe"
EXTRA = "_DSRFix_README"

# file -> [(section, key, value)]  debug/log-only keys (checked in dlaa-native/.wt_ptdespec, live DLL e1b6bf3c)
RELEASE_INI = {
    "dsr_tonemap.ini": [("Tonemap", "Recon", "0")],          # read-only "[tonemap]" log line every second
    "dsr_pointshadow.ini": [("PointShadow", "LogEvery", "0"), ("PointShadow", "MaxDistance", "0")],  # LogEvery: stats + cube readback stall; MaxDistance 0: cube point-light shadows off (Enabled stays 1 for two-sided sun casters)
    "dsr_vol.ini": [("Vol", "PeriodFrames", "0")],            # periodic recon burst dump every 1800 frames
    # diagnostics/tracers forced off in every release, whatever the live dev config is
    "dsr_frametime.ini": [("FrameTime", "Enabled", "0"), ("FrameTime", "Overlay", "0"), ("FrameTime", "SummaryEvery", "0")],
    "dsr_foliage.ini": [("Foliage", "Recon", "0")],           # per-piece draw logging (sway itself only needs saved pieces)
    "dsr_reflect.ini": [("Reflect", "Recon", "0")],           # water capture dumps + Shift+F12 thread
    "dsr_prof.ini": [("Prof", "Enabled", "0"), ("Prof", "Stats", "0")],
    "dsr_rc.ini": [("RC", "Diagnostics", "0"), ("AO", "ProbeReports", "0"), ("Shadows", "LogBinds", "0")],
    "dsr_taa.ini": [("TAA", "Debug", "0")],
    "dsr_rc_trace.ini": [("RCTrace", "LightCensus", "0")],  # light-buffer dump every 3 s
}

STORE_EXT = (".dcx", ".dll", ".exe")  # already compressed (DCX = zlib/kraken) or not worth it


def set_ini_key(text, section, key, value):
    """Set key in [section] keeping comments, order and line endings."""
    nl = "\r\n" if "\r\n" in text else "\n"
    lines = text.splitlines(True)  # each line keeps its own ending (files can be mixed)
    if lines and not lines[-1].endswith(("\n", "\r")):
        lines[-1] += nl
    body = lambda l: l.rstrip("\r\n")
    cur, sec_start, sec_end, done = None, None, None, False
    for i, ln in enumerate(lines):
        m = re.match(r"[﻿\s]*\[([^\]]+)\]", body(ln))
        if m:
            if cur is not None and cur.lower() == section.lower() and sec_end is None:
                sec_end = i
            cur = m.group(1)
            if cur.lower() == section.lower() and sec_start is None:
                sec_start = i
            continue
        if cur is not None and cur.lower() == section.lower():
            if re.match(r"\s*" + re.escape(key) + r"\s*=", body(ln), re.I):
                lines[i] = f"{key}={value}" + ln[len(body(ln)):]
                done = True
    if not done:
        if sec_start is None:
            lines += [nl, f"[{section}]{nl}"]
            sec_end = None
        j = len(lines) if sec_end is None else sec_end
        while j > 0 and body(lines[j - 1]).strip() == "":
            j -= 1
        lines.insert(j, f"{key}={value}{nl}")
    return "".join(lines)


CORE_DIRS = ("dsr_maps/", "shader/", "mtd/")


def is_core(rel):
    return "/" not in rel or rel.lower().startswith(CORE_DIRS)


def vanilla_known(rel):
    for base in (os.path.join(MOD, "rc4_backup"), os.path.join(MOD, "metal_roughness_patch", "original")):
        if os.path.exists(os.path.join(base, rel)):
            return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--inventory", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--readme", required=True)
    ap.add_argument("--part", choices=["full", "core", "assets"], default="full",
                    help="core = the mod's own files (root DLLs/inis, dsr_maps, shader, mtd); assets = everything else")
    ap.add_argument("--name", default="DSRFix")
    ap.add_argument("--store", action="store_true", help="no compression for any entry (ZIP_STORED, level 0)")
    ap.add_argument("--out", default=OUT)
    a = ap.parse_args()
    inv = json.load(open(a.inventory, encoding="utf-8"))
    new_files = set()
    nf = os.path.join(MOD, "rc4_backup", "_new_files.json")
    if os.path.exists(nf):
        d = json.load(open(nf, encoding="utf-8"))
        items = d if isinstance(d, list) else d.get("files", d.get("new", []))
        new_files = {str(x).replace("\\", "/").lower() for x in items}

    if a.part != "full":
        inv["ship"] = [r for r in inv["ship"] if is_core(r["path"]) == (a.part == "core")]
    suffix = "" if a.part == "full" else f"-{a.part}"
    os.makedirs(a.out, exist_ok=True)
    out_zip = os.path.join(a.out, f"{a.name}-{a.version}{suffix}.zip")
    tmp = out_zip + ".part"
    entries, t0, done_bytes = [], time.time(), 0
    total = sum(r["size"] for r in inv["ship"])
    meta_ct = zipfile.ZIP_STORED if a.store else zipfile.ZIP_DEFLATED
    with zipfile.ZipFile(tmp, "w", allowZip64=True) as z:
        for n, r in enumerate(inv["ship"]):
            rel = r["path"]
            src = os.path.join(GAME, rel.replace("/", os.sep))
            ct = zipfile.ZIP_STORED if a.store or rel.lower().endswith(STORE_EXT) else zipfile.ZIP_DEFLATED
            h = hashlib.sha256()
            edited = rel in RELEASE_INI
            if edited:
                raw = open(src, "rb").read()
                text = raw.decode("utf-8")
                for sec, key, val in RELEASE_INI[rel]:
                    text = set_ini_key(text, sec, key, val)
                data = text.encode("utf-8")
                h.update(data)
                z.writestr(zipfile.ZipInfo(rel, time.localtime(os.stat(src).st_mtime)[:6]), data, compress_type=ct)
                size = len(data)
                live_sha = hashlib.sha256(raw).hexdigest()
            else:
                zi = zipfile.ZipInfo.from_file(src, rel)
                zi.compress_type = ct
                size = 0
                with open(src, "rb") as fi, z.open(zi, "w", force_zip64=True) as fo:
                    while True:
                        b = fi.read(8 << 20)
                        if not b:
                            break
                        h.update(b); fo.write(b); size += len(b)
                live_sha = None
            low = rel.lower()
            if "/" not in rel or low.startswith(("dsr_maps/",)) or "ptdebonfire" in low:
                action = "add (mod file)"
            elif low in new_files:
                action = "add (Re-Remastered file)"
            elif vanilla_known(rel):
                action = "overwrite vanilla"
            else:
                action = "overwrite or add"
            e = {"path": rel, "size": size, "sha256": h.hexdigest(), "action": action}
            if edited:
                e["release_edit"] = [f"[{s}] {k}={v}" for s, k, v in RELEASE_INI[rel]]
                e["live_sha256"] = live_sha
            entries.append(e)
            done_bytes += r["size"]
            if n % 200 == 0:
                el = time.time() - t0
                print(f"{n}/{len(inv['ship'])}  {done_bytes/1e9:.2f}/{total/1e9:.2f} GB  {el:.0f}s", flush=True)
        manifest = {
            "modName": "DSRFix by FSS", "version": a.version, "part": a.part,
            "built": time.strftime("%Y-%m-%d %H:%M:%S"), "steamAppId": 570940,
            "gameExeSha256": hashlib.sha256(open(os.path.join(GAME, "DarkSoulsRemastered.exe"), "rb").read()).hexdigest(),
            "dsrfix.dll_md5": hashlib.md5(open(os.path.join(GAME, "dsrfix.dll"), "rb").read()).hexdigest(),
            "fileCount": len(entries), "totalBytes": sum(e["size"] for e in entries),
            "files": entries,
        }
        z.writestr(f"{EXTRA}/manifest{suffix}.json", json.dumps(manifest, indent=1), compress_type=meta_ct)
        z.write(a.readme, f"{EXTRA}/README.md", compress_type=meta_ct)
        if a.part != "assets":
            z.write(VCREDIST, f"{EXTRA}/vc_redist.x64.exe", compress_type=zipfile.ZIP_STORED)
    os.replace(tmp, out_zip)
    with open(os.path.join(a.out, f"{a.name}-{a.version}{suffix}.manifest.json"), "w", encoding="utf-8") as fh:
        json.dump(manifest, fh, indent=1)
    print(f"wrote {out_zip}  {os.path.getsize(out_zip)/1e9:.2f} GB  {len(entries)} files  {time.time()-t0:.0f}s")


if __name__ == "__main__":
    main()
