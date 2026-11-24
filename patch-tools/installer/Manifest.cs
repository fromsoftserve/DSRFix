using System.Text.Json;
using System.Text.Json.Serialization;

namespace DsrrSetup;

public sealed class Manifest
{
    [JsonPropertyName("schema")] public int Schema { get; set; }
    [JsonPropertyName("modName")] public string ModName { get; set; } = "DSRR Shader Mod";
    [JsonPropertyName("version")] public string Version { get; set; } = "0.0.0";
    [JsonPropertyName("steamAppId")] public int SteamAppId { get; set; } = 570940;
    [JsonPropertyName("game")] public GameInfo Game { get; set; } = new();
    [JsonPropertyName("components")] public List<Component> Components { get; set; } = new();
    [JsonPropertyName("redist")] public List<RedistEntry> Redist { get; set; } = new();

    public sealed class GameInfo
    {
        [JsonPropertyName("exe")] public string Exe { get; set; } = "DarkSoulsRemastered.exe";
        [JsonPropertyName("knownExeSha256")] public List<string> KnownExeSha256 { get; set; } = new();
    }

    public sealed class Component
    {
        [JsonPropertyName("id")] public string Id { get; set; } = "";
        [JsonPropertyName("name")] public string Name { get; set; } = "";
        [JsonPropertyName("description")] public string Description { get; set; } = "";
        [JsonPropertyName("available")] public bool Available { get; set; } = true; // absent = available
        [JsonPropertyName("files")] public List<FileEntry> Files { get; set; } = new();

        [JsonIgnore] public long TotalSize => Files.Sum(f => f.Size);
    }

    public sealed class FileEntry
    {
        [JsonPropertyName("path")] public string Path { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
        [JsonPropertyName("kind")] public string Kind { get; set; } = "";
    }

    public sealed class RedistEntry
    {
        [JsonPropertyName("id")] public string Id { get; set; } = "";
        [JsonPropertyName("file")] public string File { get; set; } = "";
        [JsonPropertyName("args")] public string Args { get; set; } = "";
        [JsonPropertyName("detect")] public RedistDetect? Detect { get; set; }
    }

    public sealed class RedistDetect
    {
        [JsonPropertyName("registry")] public string Registry { get; set; } = "";
        [JsonPropertyName("value")] public string Value { get; set; } = "Installed";
        [JsonPropertyName("minBld")] public long MinBld { get; set; }
    }

    public static Manifest Load(string path)
    {
        var opts = new JsonSerializerOptions
        {
            PropertyNameCaseInsensitive = true,
            ReadCommentHandling = JsonCommentHandling.Skip,
            AllowTrailingCommas = true,
            NumberHandling = JsonNumberHandling.AllowReadingFromString,
        };
        var m = JsonSerializer.Deserialize<Manifest>(File.ReadAllText(path), opts)
                ?? throw new InvalidDataException("manifest.json is empty");
        m.Components ??= new();
        m.Redist ??= new();
        m.Game ??= new();
        m.Game.KnownExeSha256 ??= new();
        if (m.Components.Count == 0) throw new InvalidDataException("manifest.json has no components");
        foreach (var c in m.Components)
        {
            c.Files ??= new();
            if (string.IsNullOrWhiteSpace(c.Id)) throw new InvalidDataException("component without id");
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var f in c.Files)
            {
                f.Path = NormalizeRelPath(f.Path);
                if (!seen.Add(f.Path)) throw new InvalidDataException($"duplicate path in component {c.Id}: {f.Path}");
                if (string.IsNullOrWhiteSpace(f.Sha256) || f.Sha256.Length != 64)
                    throw new InvalidDataException($"bad sha256 for {f.Path}");
                f.Sha256 = f.Sha256.ToLowerInvariant();
            }
        }
        foreach (var r in m.Redist) r.File = NormalizeRelPath(r.File);
        return m;
    }

    /// <summary>Forward-slash relative path; rejects rooted paths, drive letters and "..".</summary>
    public static string NormalizeRelPath(string p)
    {
        if (string.IsNullOrWhiteSpace(p)) throw new InvalidDataException("empty path in manifest");
        var s = p.Replace('\\', '/').Trim();
        while (s.StartsWith("./")) s = s[2..];
        if (s.StartsWith('/') || s.Contains(':'))
            throw new InvalidDataException($"absolute path not allowed in manifest: {p}");
        var parts = s.Split('/', StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length == 0 || parts.Any(x => x == ".." || x == "."))
            throw new InvalidDataException($"illegal path in manifest: {p}");
        if (parts.Any(x => x.IndexOfAny(System.IO.Path.GetInvalidFileNameChars()) >= 0))
            throw new InvalidDataException($"illegal characters in manifest path: {p}");
        return string.Join('/', parts);
    }
}
