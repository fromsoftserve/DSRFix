using System.Text.Json;
using System.Text.Json.Serialization;

namespace DsrrSetup;

/// <summary>&lt;game&gt;/dsrr_install.json. All paths are game-relative with forward slashes.</summary>
public sealed class Receipt
{
    public const string FileName = "dsrr_install.json";

    [JsonPropertyName("schema")] public int Schema { get; set; } = 1;
    [JsonPropertyName("modName")] public string ModName { get; set; } = "";
    [JsonPropertyName("version")] public string Version { get; set; } = "";
    [JsonPropertyName("component")] public string Component { get; set; } = "";
    [JsonPropertyName("installedAt")] public string InstalledAt { get; set; } = "";
    [JsonPropertyName("setupVersion")] public string SetupVersion { get; set; } = "";
    /// <summary>Backup folders (game-relative) that hold vanilla copies referenced below. Oldest first.</summary>
    [JsonPropertyName("backupDirs")] public List<string> BackupDirs { get; set; } = new();
    /// <summary>Every file the mod put in place, with the sha256 that was verified after copying.</summary>
    [JsonPropertyName("files")] public List<FileRec> Files { get; set; } = new();
    /// <summary>Files that existed before the (first) install; their vanilla copy lives at <c>backup</c>.</summary>
    [JsonPropertyName("backedUp")] public List<BackupRec> BackedUp { get; set; } = new();
    /// <summary>Files that did not exist before the install; uninstall deletes them.</summary>
    [JsonPropertyName("created")] public List<string> Created { get; set; } = new();
    /// <summary>Directories the installer created; uninstall removes them if empty.</summary>
    [JsonPropertyName("createdDirs")] public List<string> CreatedDirs { get; set; } = new();
    [JsonPropertyName("redist")] public List<RedistRec> Redist { get; set; } = new();

    public sealed class FileRec
    {
        [JsonPropertyName("path")] public string Path { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
        [JsonPropertyName("kind")] public string Kind { get; set; } = "";
    }

    public sealed class BackupRec
    {
        [JsonPropertyName("path")] public string Path { get; set; } = "";
        [JsonPropertyName("backup")] public string Backup { get; set; } = "";
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
    }

    public sealed class RedistRec
    {
        [JsonPropertyName("id")] public string Id { get; set; } = "";
        [JsonPropertyName("action")] public string Action { get; set; } = "";
        [JsonPropertyName("exitCode")] public int? ExitCode { get; set; }
    }

    static readonly JsonSerializerOptions Opts = new() { WriteIndented = true, PropertyNameCaseInsensitive = true };

    public static string PathFor(string gameDir) => System.IO.Path.Combine(gameDir, FileName);

    public static Receipt? TryLoad(string gameDir)
    {
        var p = PathFor(gameDir);
        if (!File.Exists(p)) return null;
        var r = JsonSerializer.Deserialize<Receipt>(File.ReadAllText(p), Opts);
        if (r == null) return null;
        r.BackupDirs ??= new(); r.Files ??= new(); r.BackedUp ??= new();
        r.Created ??= new(); r.CreatedDirs ??= new(); r.Redist ??= new();
        // Validate paths coming from disk before we act on them.
        foreach (var f in r.Files) f.Path = Manifest.NormalizeRelPath(f.Path);
        foreach (var b in r.BackedUp) { b.Path = Manifest.NormalizeRelPath(b.Path); b.Backup = Manifest.NormalizeRelPath(b.Backup); }
        r.Created = r.Created.Select(Manifest.NormalizeRelPath).ToList();
        r.CreatedDirs = r.CreatedDirs.Select(Manifest.NormalizeRelPath).ToList();
        r.BackupDirs = r.BackupDirs.Select(Manifest.NormalizeRelPath).ToList();
        return r;
    }

    public void Save(string gameDir)
    {
        var p = PathFor(gameDir);
        var tmp = p + ".tmp";
        File.WriteAllText(tmp, JsonSerializer.Serialize(this, Opts));
        File.Move(tmp, p, overwrite: true);
    }
}
