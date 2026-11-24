using System.Diagnostics;
using System.Security.Cryptography;
using Microsoft.Win32;

namespace DsrrSetup;

public static class ExitCodes
{
    public const int Ok = 0;
    public const int Failed = 1;          // failed, changes rolled back
    public const int BadArgs = 2;
    public const int InvalidGameDir = 3;  // folder missing or exe not found
    public const int GameRunning = 4;
    public const int AccessDenied = 5;    // not writable without elevation
    public const int NoSpace = 6;
    public const int NoReceipt = 7;       // uninstall: nothing installed
    public const int PayloadInvalid = 8;  // manifest/payload missing or damaged
    public const int Cancelled = 9;       // user cancelled, changes rolled back
    public const int RollbackIncomplete = 10; // failure AND rollback could not undo everything (see log)
}

public sealed class InstallException : Exception
{
    public int Code { get; }
    public InstallException(int code, string msg, Exception? inner = null) : base(msg, inner) { Code = code; }
}

public readonly record struct ProgressInfo(long Done, long Total, string Status);

public sealed class GameCheck
{
    public bool DirExists, ExeExists, HashKnown, ReceiptFound;
    public string? ExeSha256;
    public Receipt? Receipt;
    public string? Error;
}

public sealed class InstallResult
{
    public bool RebootRequired;
    public Receipt? Receipt;
}

public sealed class InstallEngine
{
    public const string BackupRoot = "dsrr_backup";
    public const string LogFileName = "dsrr_install.log";
    public const string GameProcess = "DarkSoulsRemastered";
    const long SpaceMargin = 256L << 20;
    const int BufSize = 4 << 20;

    readonly Logger _log;
    public InstallEngine(Logger log) { _log = log; }

    // ---------------------------------------------------------------- checks

    public static GameCheck CheckGameDir(string dir, Manifest? m, bool hashExe)
    {
        var g = new GameCheck();
        try
        {
            g.DirExists = Directory.Exists(dir);
            if (!g.DirExists) { g.Error = "Folder does not exist."; return g; }
            var exeName = m?.Game.Exe ?? "DarkSoulsRemastered.exe";
            var exe = Path.Combine(dir, exeName);
            g.ExeExists = File.Exists(exe);
            if (!g.ExeExists) g.Error = $"{exeName} was not found in this folder.";
            else if (hashExe)
            {
                g.ExeSha256 = Sha256File(exe, null, CancellationToken.None);
                g.HashKnown = m != null && m.Game.KnownExeSha256.Any(h => h.Equals(g.ExeSha256, StringComparison.OrdinalIgnoreCase));
            }
            try { g.Receipt = Receipt.TryLoad(dir); } catch { g.Receipt = null; }
            g.ReceiptFound = g.Receipt != null;
        }
        catch (Exception ex) { g.Error = ex.Message; }
        return g;
    }

    /// <summary>
    /// True if a DarkSoulsRemastered process is running from <paramref name="gameDir"/>. A copy running from a different
    /// folder is ignored; if a process's path cannot be read it is assumed to be this game.
    /// </summary>
    public static bool IsGameRunning(string? gameDir = null)
    {
        Process[] procs;
        try { procs = Process.GetProcessesByName(GameProcess); }
        catch { return false; }
        bool running = false;
        foreach (var p in procs)
        {
            using (p)
            {
                if (running) continue;
                if (gameDir == null) { running = true; continue; }
                string? path = null;
                try { path = p.MainModule?.FileName; } catch { }
                if (path == null) { running = true; continue; }
                var dir = Path.GetFullPath(Path.GetDirectoryName(path) ?? "").TrimEnd('\\');
                if (dir.Equals(Path.GetFullPath(gameDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) running = true;
            }
        }
        return running;
    }

    /// <summary>Returns null when writable, otherwise an error. accessDenied tells whether elevation could help.</summary>
    public static string? TestWritable(string dir, out bool accessDenied)
    {
        accessDenied = false;
        var probe = Path.Combine(dir, $"dsrr_write_test_{Guid.NewGuid():N}.tmp");
        try
        {
            File.WriteAllText(probe, "x");
            File.Delete(probe);
            return null;
        }
        catch (UnauthorizedAccessException ex) { accessDenied = true; return ex.Message; }
        catch (Exception ex) { return ex.Message; }
    }

    public static long? FreeSpace(string dir)
    {
        try
        {
            var root = Path.GetPathRoot(Path.GetFullPath(dir));
            if (string.IsNullOrEmpty(root)) return null;
            return new DriveInfo(root).AvailableFreeSpace;
        }
        catch { return null; }
    }

    /// <summary>Bytes needed on the game drive: payload + vanilla files that will be newly backed up + margin.</summary>
    public static long RequiredSpace(Manifest.Component c, string gameDir, Receipt? old)
    {
        var owned = OwnedPaths(old);
        long need = 0;
        foreach (var f in c.Files)
        {
            need += f.Size;
            if (!owned.Contains(f.Path))
            {
                var dest = GamePath(gameDir, f.Path);
                try { if (File.Exists(dest)) need += new FileInfo(dest).Length; } catch { }
            }
        }
        return need + SpaceMargin;
    }

    public static int CountNewBackups(Manifest.Component c, string gameDir, Receipt? old)
    {
        var owned = OwnedPaths(old);
        return c.Files.Count(f => !owned.Contains(f.Path) && File.Exists(GamePath(gameDir, f.Path)));
    }

    static HashSet<string> OwnedPaths(Receipt? r)
    {
        var s = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (r == null) return s;
        foreach (var b in r.BackedUp) s.Add(b.Path);
        foreach (var c in r.Created) s.Add(c);
        foreach (var f in r.Files) s.Add(f.Path);
        return s;
    }

    public static string GamePath(string gameDir, string rel)
    {
        var full = Path.GetFullPath(Path.Combine(gameDir, rel.Replace('/', Path.DirectorySeparatorChar)));
        var root = Path.GetFullPath(gameDir).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        if (!full.StartsWith(root, StringComparison.OrdinalIgnoreCase))
            throw new InstallException(ExitCodes.PayloadInvalid, $"path escapes the game folder: {rel}");
        return full;
    }

    /// <summary>Checks the payload folder against the manifest (existence + size). Hashes are verified after copying.</summary>
    public void ValidatePayload(Manifest m, Manifest.Component c, string payloadDir)
    {
        var missing = new List<string>();
        foreach (var f in c.Files)
        {
            var src = Path.Combine(payloadDir, "files", f.Path.Replace('/', '\\'));
            if (!File.Exists(src)) { missing.Add($"{f.Path} (missing)"); continue; }
            var len = new FileInfo(src).Length;
            if (len != f.Size) missing.Add($"{f.Path} (size {len}, manifest says {f.Size})");
        }
        if (missing.Count > 0)
            throw new InstallException(ExitCodes.PayloadInvalid,
                "The installer payload is incomplete or damaged:\n  " + string.Join("\n  ", missing.Take(20)) +
                (missing.Count > 20 ? $"\n  ... and {missing.Count - 20} more" : ""));
    }

    // ---------------------------------------------------------------- install

    sealed class JEntry
    {
        public string Path = "";
        public string? Tmp;            // temp file next to dest, delete on rollback
        public bool Placed;            // we put a file at dest
        public string? NewBackup;      // vanilla copy made in this run (restore on rollback if Placed)
        public string? RollbackMoved;  // previous (modded) file moved aside; move back on rollback
    }

    public InstallResult Install(Manifest m, string componentId, string payloadDir, string gameDir,
                                 IProgress<ProgressInfo>? progress, CancellationToken ct, bool requireKnownExe = false)
    {
        gameDir = Path.GetFullPath(gameDir);
        payloadDir = Path.GetFullPath(payloadDir);
        var comp = m.Components.FirstOrDefault(c => c.Id.Equals(componentId, StringComparison.OrdinalIgnoreCase))
                   ?? throw new InstallException(ExitCodes.BadArgs, $"Unknown component '{componentId}'. Available: {string.Join(", ", m.Components.Select(c => c.Id))}");
        if (!comp.Available) throw new InstallException(ExitCodes.BadArgs, $"Component '{comp.Id}' is not available yet.");

        _log.Info($"=== Install {m.ModName} {m.Version}, component '{comp.Id}' ({comp.Files.Count} files, {Fmt(comp.TotalSize)}) ===");
        _log.Info($"Game folder: {gameDir}");
        _log.Info($"Payload: {payloadDir}");

        // --- preflight (no changes yet)
        var gc = CheckGameDir(gameDir, m, hashExe: true);
        if (!gc.ExeExists) throw new InstallException(ExitCodes.InvalidGameDir, gc.Error ?? "Game executable not found.");
        if (gc.HashKnown) _log.Info($"Game exe sha256 {gc.ExeSha256} (known build)");
        else
        {
            _log.Warn($"Game exe sha256 {gc.ExeSha256} is not in knownExeSha256 - the mod was built for a different game build.");
            if (requireKnownExe) throw new InstallException(ExitCodes.InvalidGameDir, "Unknown game executable version.");
        }
        if (IsGameRunning(gameDir)) throw new InstallException(ExitCodes.GameRunning, "Dark Souls Remastered is running. Close the game and try again.");
        ValidatePayload(m, comp, payloadDir);
        foreach (var r in m.Redist)
            if (!IsRedistInstalled(r) && !File.Exists(Path.Combine(payloadDir, r.File.Replace('/', '\\'))))
                throw new InstallException(ExitCodes.PayloadInvalid, $"Redistributable missing from payload: {r.File}");
        var werr = TestWritable(gameDir, out bool denied);
        if (werr != null)
            throw new InstallException(denied ? ExitCodes.AccessDenied : ExitCodes.Failed, $"Cannot write to the game folder: {werr}");

        var old = gc.Receipt;
        if (old != null) _log.Info($"Existing install found: {old.ModName} {old.Version} component '{old.Component}' - updating in place, keeping its vanilla backups.");

        long need = RequiredSpace(comp, gameDir, old);
        var free = FreeSpace(gameDir);
        if (free.HasValue)
        {
            _log.Info($"Free space {Fmt(free.Value)}, required {Fmt(need)}");
            if (free.Value < need) throw new InstallException(ExitCodes.NoSpace, $"Not enough free space: {Fmt(need)} required, {Fmt(free.Value)} available.");
        }

        // --- plan
        var oldBacked = (old?.BackedUp ?? new()).GroupBy(b => b.Path, StringComparer.OrdinalIgnoreCase).ToDictionary(g => g.Key, g => g.First(), StringComparer.OrdinalIgnoreCase);
        var oldCreated = new HashSet<string>(old?.Created ?? new(), StringComparer.OrdinalIgnoreCase);
        var newPaths = new HashSet<string>(comp.Files.Select(f => f.Path), StringComparer.OrdinalIgnoreCase);
        var stale = OwnedPaths(old).Where(p => !newPaths.Contains(p)).OrderBy(p => p, StringComparer.OrdinalIgnoreCase).ToList();

        string ts = DateTime.Now.ToString("yyyyMMdd-HHmmss");
        string backupRel = $"{BackupRoot}/{ts}";
        for (int n = 2; Directory.Exists(GamePath(gameDir, backupRel)); n++) backupRel = $"{BackupRoot}/{ts}-{n}";
        string rollbackRel = $"{BackupRoot}/.rollback-{ts}-{Guid.NewGuid().ToString("N")[..8]}";

        var receipt = new Receipt
        {
            ModName = m.ModName, Version = m.Version, Component = comp.Id,
            InstalledAt = DateTime.Now.ToString("yyyy-MM-ddTHH:mm:ssK"),
            SetupVersion = typeof(InstallEngine).Assembly.GetName().Version?.ToString() ?? "",
            BackupDirs = new List<string>(old?.BackupDirs ?? new()),
            CreatedDirs = new List<string>(old?.CreatedDirs ?? new()),
        };

        long total = comp.TotalSize * 2; // copy + verify
        foreach (var f in comp.Files)
            if (!oldBacked.ContainsKey(f.Path) && !oldCreated.Contains(f.Path))
            {
                var d = GamePath(gameDir, f.Path);
                if (File.Exists(d)) total += new FileInfo(d).Length;
            }
        long done = 0;
        var throttle = Stopwatch.StartNew();
        void Report(string status, bool force = false)
        {
            if (progress == null) return;
            if (!force && throttle.ElapsedMilliseconds < 50) return;
            throttle.Restart();
            progress.Report(new ProgressInfo(Math.Min(done, total), Math.Max(total, 1), status));
        }
        void AddBytes(long n, string status) { done += n; Report(status); }

        var journal = new List<JEntry>();
        var createdDirsThisRun = new List<string>();
        bool madeBackupDir = false;
        bool reboot = false;

        try
        {
            // --- files
            int idx = 0;
            foreach (var f in comp.Files)
            {
                ct.ThrowIfCancellationRequested();
                idx++;
                string status = $"Installing {f.Path} ({idx}/{comp.Files.Count})";
                Report(status, force: true);
                var src = Path.Combine(payloadDir, "files", f.Path.Replace('/', '\\'));
                var dest = GamePath(gameDir, f.Path);
                var e = new JEntry { Path = f.Path };
                journal.Add(e);

                EnsureDir(gameDir, Path.GetDirectoryName(dest)!, createdDirsThisRun);
                bool exists = File.Exists(dest);

                if (oldBacked.TryGetValue(f.Path, out var ob))
                {
                    receipt.BackedUp.Add(ob); // keep the ORIGINAL vanilla reference, do not back up the modded file
                    if (!File.Exists(GamePath(gameDir, ob.Backup))) _log.Warn($"Vanilla backup referenced by the old receipt is missing: {ob.Backup}");
                }
                else if (oldCreated.Contains(f.Path)) receipt.Created.Add(f.Path);
                else if (exists)
                {
                    var bRel = $"{backupRel}/{f.Path}";
                    var bFull = GamePath(gameDir, bRel);
                    Directory.CreateDirectory(Path.GetDirectoryName(bFull)!);
                    madeBackupDir = true;
                    e.NewBackup = bFull;
                    var bsha = CopyStream(dest, bFull, true, n => AddBytes(n, $"Backing up {f.Path}"), ct);
                    File.SetLastWriteTimeUtc(bFull, File.GetLastWriteTimeUtc(dest));
                    receipt.BackedUp.Add(new Receipt.BackupRec { Path = f.Path, Backup = bRel, Sha256 = bsha!, Size = new FileInfo(bFull).Length });
                    _log.Info($"Backed up {f.Path} -> {bRel}");
                }
                else receipt.Created.Add(f.Path);

                // copy to a temp file beside the target, verify, then swap in
                var tmp = dest + ".dsrr_tmp";
                e.Tmp = tmp;
                CopyStream(src, tmp, false, n => AddBytes(n, status), ct);
                var got = Sha256File(tmp, n => AddBytes(n, $"Verifying {f.Path}"), ct);
                if (!got.Equals(f.Sha256, StringComparison.OrdinalIgnoreCase))
                    throw new InstallException(ExitCodes.PayloadInvalid, $"Checksum mismatch for {f.Path}: expected {f.Sha256}, got {got}. The payload is damaged.");

                if (exists && e.NewBackup == null)
                {
                    // file belongs to a previous install of the mod: move it aside so a rollback can return to that state
                    var rb = GamePath(gameDir, $"{rollbackRel}/{f.Path}");
                    Directory.CreateDirectory(Path.GetDirectoryName(rb)!);
                    File.Move(dest, rb, overwrite: true);
                    e.RollbackMoved = rb;
                }
                try { File.Move(tmp, dest, overwrite: true); }
                catch (UnauthorizedAccessException ex) when (File.Exists(dest) && File.GetAttributes(dest).HasFlag(FileAttributes.ReadOnly))
                {
                    throw new InstallException(ExitCodes.Failed, $"{f.Path} is read-only and cannot be replaced.", ex);
                }
                e.Placed = true; e.Tmp = null;
                receipt.Files.Add(new Receipt.FileRec { Path = f.Path, Size = f.Size, Sha256 = f.Sha256, Kind = f.Kind });
                _log.Info($"Installed {f.Path} ({Fmt(f.Size)}, sha256 ok){(exists ? "" : " [new]")}");
            }

            // --- files owned by the previous install that the new component no longer ships
            foreach (var p in stale)
            {
                ct.ThrowIfCancellationRequested();
                var dest = GamePath(gameDir, p);
                var e = new JEntry { Path = p };
                journal.Add(e);
                if (File.Exists(dest))
                {
                    var rb = GamePath(gameDir, $"{rollbackRel}/{p}");
                    Directory.CreateDirectory(Path.GetDirectoryName(rb)!);
                    File.Move(dest, rb, overwrite: true);
                    e.RollbackMoved = rb;
                }
                if (oldBacked.TryGetValue(p, out var ob))
                {
                    var bFull = GamePath(gameDir, ob.Backup);
                    if (File.Exists(bFull)) { File.Copy(bFull, dest, overwrite: true); e.Placed = true; _log.Info($"Restored vanilla {p} (no longer part of the mod)"); }
                    else _log.Warn($"Vanilla backup missing for {p}: {ob.Backup}");
                }
                else _log.Info($"Removed {p} (no longer part of the mod)");
            }

            // --- redistributables
            foreach (var r in m.Redist)
            {
                ct.ThrowIfCancellationRequested();
                Report($"Checking {r.Id}", force: true);
                if (IsRedistInstalled(r))
                {
                    _log.Info($"Redist {r.Id}: already installed, skipped");
                    receipt.Redist.Add(new Receipt.RedistRec { Id = r.Id, Action = "skipped" });
                    continue;
                }
                var exe = Path.Combine(payloadDir, r.File.Replace('/', '\\'));
                Report($"Installing {r.Id} (this can take a minute)", force: true);
                _log.Info($"Redist {r.Id}: running {r.File} {r.Args}");
                int code = RunRedist(exe, r.Args);
                _log.Info($"Redist {r.Id}: exit code {code}");
                if (code == 3010) reboot = true;
                if (code != 0 && code != 1638 && code != 3010)
                    throw new InstallException(ExitCodes.Failed, $"{r.Id} installer failed with exit code {code}.");
                receipt.Redist.Add(new Receipt.RedistRec { Id = r.Id, Action = code == 1638 ? "newer-present" : "installed", ExitCode = code });
            }

            // --- commit
            foreach (var d in createdDirsThisRun) if (!receipt.CreatedDirs.Contains(d, StringComparer.OrdinalIgnoreCase)) receipt.CreatedDirs.Add(d);
            if (madeBackupDir) receipt.BackupDirs.Add(backupRel);
            ct.ThrowIfCancellationRequested();
            receipt.Save(gameDir);
            _log.Info($"Receipt written: {Receipt.PathFor(gameDir)}");
        }
        catch (Exception ex)
        {
            bool cancelled = ex is OperationCanceledException;
            _log.Error(cancelled ? "Cancelled by user - rolling back." : $"Install failed: {ex.Message} - rolling back.");
            Report("Rolling back changes...", force: true);
            bool clean = Rollback(gameDir, journal, createdDirsThisRun, backupRel, rollbackRel);
            if (!clean)
                throw new InstallException(ExitCodes.RollbackIncomplete, $"{(cancelled ? "Cancelled" : ex.Message)}\nRollback could not undo every change - see the log.", ex);
            if (cancelled) throw new InstallException(ExitCodes.Cancelled, "Installation cancelled. No changes were left behind.", ex);
            if (ex is InstallException ie) throw new InstallException(ie.Code, ie.Message + "\nAll changes were rolled back.", ex);
            if (ex is UnauthorizedAccessException)
                throw new InstallException(ExitCodes.AccessDenied, $"Access denied: {ex.Message}\nAll changes were rolled back.", ex);
            throw new InstallException(ExitCodes.Failed, ex.Message + "\nAll changes were rolled back.", ex);
        }

        // --- post-commit cleanup (failures here are harmless)
        TryDeleteDir(GamePath(gameDir, rollbackRel));
        foreach (var p in stale)
            if (oldBacked.TryGetValue(p, out var ob)) TryDeleteFile(GamePath(gameDir, ob.Backup));
        foreach (var bd in receipt.BackupDirs.ToList())
        {
            var full = GamePath(gameDir, bd);
            DeleteEmptyDirs(full);
            if (!Directory.Exists(full)) receipt.BackupDirs.Remove(bd);
        }
        try { receipt.Save(gameDir); } catch { }
        done = total; Report("Done", force: true);
        _log.Info($"=== Install complete ({receipt.Files.Count} files, {receipt.BackedUp.Count} vanilla backups, {receipt.Created.Count} new files){(reboot ? ", reboot required" : "")} ===");
        return new InstallResult { RebootRequired = reboot, Receipt = receipt };
    }

    bool Rollback(string gameDir, List<JEntry> journal, List<string> createdDirs, string backupRel, string rollbackRel)
    {
        bool ok = true;
        for (int i = journal.Count - 1; i >= 0; i--)
        {
            var e = journal[i];
            try
            {
                var dest = GamePath(gameDir, e.Path);
                if (e.Tmp != null) TryDeleteFile(e.Tmp);
                if (e.Placed)
                {
                    ForceDelete(dest);
                    if (e.NewBackup != null) { File.Copy(e.NewBackup, dest, overwrite: true); _log.Info($"Rollback: restored {e.Path} from backup"); }
                    else if (e.RollbackMoved == null) _log.Info($"Rollback: deleted {e.Path}");
                }
                if (e.RollbackMoved != null) { File.Move(e.RollbackMoved, dest, overwrite: true); _log.Info($"Rollback: restored previous {e.Path}"); }
            }
            catch (Exception ex) { ok = false; _log.Error($"Rollback of {e.Path} failed: {ex.Message}"); }
        }
        foreach (var d in createdDirs.OrderByDescending(x => x.Length))
        {
            var full = GamePath(gameDir, d);
            try { if (Directory.Exists(full) && !Directory.EnumerateFileSystemEntries(full).Any()) Directory.Delete(full); } catch { }
        }
        if (ok)
        {
            TryDeleteDir(GamePath(gameDir, backupRel));
            TryDeleteDir(GamePath(gameDir, rollbackRel));
        }
        else _log.Error($"Rollback incomplete. Original files are kept in {backupRel} and {rollbackRel}.");
        var root = GamePath(gameDir, BackupRoot);
        try { if (Directory.Exists(root) && !Directory.EnumerateFileSystemEntries(root).Any()) Directory.Delete(root); } catch { }
        _log.Info(ok ? "Rollback complete - game folder is back to its previous state." : "Rollback finished with errors.");
        return ok;
    }

    // ---------------------------------------------------------------- uninstall

    public void Uninstall(string gameDir, IProgress<ProgressInfo>? progress, CancellationToken ct)
    {
        gameDir = Path.GetFullPath(gameDir);
        _log.Info($"=== Uninstall from {gameDir} ===");
        if (!Directory.Exists(gameDir)) throw new InstallException(ExitCodes.InvalidGameDir, "Game folder does not exist.");
        Receipt? r;
        try { r = Receipt.TryLoad(gameDir); }
        catch (Exception ex) { throw new InstallException(ExitCodes.NoReceipt, $"The install receipt is unreadable: {ex.Message}"); }
        if (r == null) throw new InstallException(ExitCodes.NoReceipt, $"No installation found ({Receipt.FileName} is missing).");
        if (IsGameRunning(gameDir)) throw new InstallException(ExitCodes.GameRunning, "Dark Souls Remastered is running. Close the game and try again.");
        var werr = TestWritable(gameDir, out bool denied);
        if (werr != null) throw new InstallException(denied ? ExitCodes.AccessDenied : ExitCodes.Failed, $"Cannot write to the game folder: {werr}");
        _log.Info($"Receipt: {r.ModName} {r.Version}, component '{r.Component}', {r.BackedUp.Count} backups, {r.Created.Count} created files");

        int fails = 0, n = 0, total = r.BackedUp.Count + r.Created.Count;
        void Report(string s) => progress?.Report(new ProgressInfo(n, Math.Max(total, 1), s));

        foreach (var b in r.BackedUp)
        {
            ct.ThrowIfCancellationRequested();
            n++; Report($"Restoring {b.Path}");
            try
            {
                var src = GamePath(gameDir, b.Backup);
                var dest = GamePath(gameDir, b.Path);
                if (!File.Exists(src)) { fails++; _log.Error($"Backup missing for {b.Path}: {b.Backup}"); continue; }
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                var tmp = dest + ".dsrr_tmp";
                var sha = CopyStream(src, tmp, true, null, ct);
                if (!string.IsNullOrEmpty(b.Sha256) && !sha!.Equals(b.Sha256, StringComparison.OrdinalIgnoreCase))
                {
                    TryDeleteFile(tmp); fails++;
                    _log.Error($"Backup of {b.Path} is corrupt (sha256 {sha}, expected {b.Sha256}) - left the current file in place.");
                    continue;
                }
                File.SetLastWriteTimeUtc(tmp, File.GetLastWriteTimeUtc(src));
                if (File.Exists(dest)) ClearReadOnly(dest);
                File.Move(tmp, dest, overwrite: true);
                _log.Info($"Restored {b.Path}");
            }
            catch (OperationCanceledException) { throw; }
            catch (Exception ex) { fails++; _log.Error($"Restore of {b.Path} failed: {ex.Message}"); }
        }
        foreach (var c in r.Created)
        {
            ct.ThrowIfCancellationRequested();
            n++; Report($"Removing {c}");
            try
            {
                var dest = GamePath(gameDir, c);
                if (File.Exists(dest)) { ForceDelete(dest); _log.Info($"Deleted {c}"); }
                TryDeleteFile(dest + ".dsrr_tmp");
            }
            catch (Exception ex) { fails++; _log.Error($"Delete of {c} failed: {ex.Message}"); }
        }
        foreach (var d in r.CreatedDirs.OrderByDescending(x => x.Length))
        {
            try { var full = GamePath(gameDir, d); if (Directory.Exists(full) && !Directory.EnumerateFileSystemEntries(full).Any()) Directory.Delete(full); } catch { }
        }
        if (fails > 0)
            throw new InstallException(ExitCodes.Failed, $"Uninstall finished with {fails} error(s). The receipt and backups were kept so you can retry - see the log.");

        foreach (var bd in r.BackupDirs) TryDeleteDir(GamePath(gameDir, bd));
        foreach (var b in r.BackedUp) TryDeleteFile(GamePath(gameDir, b.Backup));
        var root = GamePath(gameDir, BackupRoot);
        DeleteEmptyDirs(root);
        File.Delete(Receipt.PathFor(gameDir));
        Report("Done");
        _log.Info("=== Uninstall complete - original files restored ===");
    }

    // ---------------------------------------------------------------- redist

    public static bool IsRedistInstalled(Manifest.RedistEntry r)
    {
        var d = r.Detect;
        if (d == null || string.IsNullOrWhiteSpace(d.Registry)) return false;
        var path = d.Registry.Replace('/', '\\');
        int cut = path.IndexOf('\\');
        if (cut < 0) return false;
        var hiveName = path[..cut].ToUpperInvariant();
        var sub = path[(cut + 1)..];
        RegistryHive? hive = hiveName switch
        {
            "HKLM" or "HKEY_LOCAL_MACHINE" => RegistryHive.LocalMachine,
            "HKCU" or "HKEY_CURRENT_USER" => RegistryHive.CurrentUser,
            _ => null
        };
        if (hive == null) return false;
        foreach (var view in new[] { RegistryView.Registry64, RegistryView.Registry32 })
        {
            try
            {
                using var bk = RegistryKey.OpenBaseKey(hive.Value, view);
                using var k = bk.OpenSubKey(sub);
                if (k == null) continue;
                var v = k.GetValue(string.IsNullOrEmpty(d.Value) ? "Installed" : d.Value);
                if (v == null || Convert.ToInt64(v) == 0) continue;
                if (d.MinBld > 0)
                {
                    var bld = k.GetValue("Bld");
                    if (bld == null || Convert.ToInt64(bld) < d.MinBld) continue;
                }
                return true;
            }
            catch { }
        }
        return false;
    }

    static int RunRedist(string exe, string args)
    {
        var psi = new ProcessStartInfo(exe, args)
        {
            UseShellExecute = true, // lets the redist raise its own UAC prompt if it needs one
            WindowStyle = ProcessWindowStyle.Hidden,
            WorkingDirectory = Path.GetDirectoryName(exe)!,
        };
        using var p = Process.Start(psi) ?? throw new InstallException(ExitCodes.Failed, $"Could not start {exe}");
        p.WaitForExit();
        return p.ExitCode;
    }

    // ---------------------------------------------------------------- io helpers

    void EnsureDir(string gameDir, string dir, List<string> created)
    {
        var root = Path.GetFullPath(gameDir).TrimEnd('\\');
        var stack = new Stack<string>();
        var d = Path.GetFullPath(dir).TrimEnd('\\');
        while (d.Length > root.Length && !Directory.Exists(d)) { stack.Push(d); d = Path.GetDirectoryName(d)!; }
        while (stack.Count > 0)
        {
            var c = stack.Pop();
            Directory.CreateDirectory(c);
            created.Add(Path.GetRelativePath(root, c).Replace('\\', '/'));
        }
    }

    /// <summary>Streams src to dst with progress callbacks (bytes). Optionally returns the sha256 of the copied bytes.</summary>
    static string? CopyStream(string src, string dst, bool hash, Action<long>? onBytes, CancellationToken ct)
    {
        using var ih = hash ? IncrementalHash.CreateHash(HashAlgorithmName.SHA256) : null;
        var buf = new byte[BufSize];
        try
        {
            using (var i = new FileStream(src, FileMode.Open, FileAccess.Read, FileShare.Read, 1, FileOptions.SequentialScan))
            using (var o = new FileStream(dst, FileMode.Create, FileAccess.Write, FileShare.None, 1, FileOptions.SequentialScan))
            {
                try { o.SetLength(i.Length); } catch { }
                int r;
                while ((r = i.Read(buf, 0, buf.Length)) > 0)
                {
                    ct.ThrowIfCancellationRequested();
                    o.Write(buf, 0, r);
                    ih?.AppendData(buf, 0, r);
                    onBytes?.Invoke(r);
                }
                o.SetLength(o.Position);
                o.Flush(flushToDisk: true);
            }
        }
        catch
        {
            TryDeleteFile(dst);
            throw;
        }
        return ih == null ? null : Convert.ToHexString(ih.GetHashAndReset()).ToLowerInvariant();
    }

    public static string Sha256File(string path, Action<long>? onBytes, CancellationToken ct)
    {
        using var ih = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var buf = new byte[BufSize];
        using var i = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1, FileOptions.SequentialScan);
        int r;
        while ((r = i.Read(buf, 0, buf.Length)) > 0)
        {
            ct.ThrowIfCancellationRequested();
            ih.AppendData(buf, 0, r);
            onBytes?.Invoke(r);
        }
        return Convert.ToHexString(ih.GetHashAndReset()).ToLowerInvariant();
    }

    static void ClearReadOnly(string p)
    {
        var a = File.GetAttributes(p);
        if (a.HasFlag(FileAttributes.ReadOnly)) File.SetAttributes(p, a & ~FileAttributes.ReadOnly);
    }

    static void ForceDelete(string p)
    {
        if (!File.Exists(p)) return;
        ClearReadOnly(p);
        File.Delete(p);
    }

    static void TryDeleteFile(string p) { try { ForceDelete(p); } catch { } }

    static void TryDeleteDir(string p)
    {
        try
        {
            if (!Directory.Exists(p)) return;
            foreach (var f in Directory.EnumerateFiles(p, "*", SearchOption.AllDirectories)) TryDeleteFile(f);
            Directory.Delete(p, recursive: true);
        }
        catch { }
    }

    static void DeleteEmptyDirs(string p)
    {
        try
        {
            if (!Directory.Exists(p)) return;
            foreach (var d in Directory.GetDirectories(p)) DeleteEmptyDirs(d);
            if (!Directory.EnumerateFileSystemEntries(p).Any()) Directory.Delete(p);
        }
        catch { }
    }

    public static string Fmt(long b)
    {
        string[] u = { "B", "KB", "MB", "GB", "TB" };
        double v = b; int i = 0;
        while (v >= 1024 && i < u.Length - 1) { v /= 1024; i++; }
        return i == 0 ? $"{b} B" : $"{v:0.##} {u[i]}";
    }
}
