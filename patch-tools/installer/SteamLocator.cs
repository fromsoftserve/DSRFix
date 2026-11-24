using Microsoft.Win32;

namespace DsrrSetup;

/// <summary>Finds Steam installs of Dark Souls Remastered (app 570940) across all Steam libraries.</summary>
public static class SteamLocator
{
    public static List<string> FindSteamRoots()
    {
        var roots = new List<string>();
        void Add(string? p)
        {
            if (string.IsNullOrWhiteSpace(p)) return;
            try
            {
                var full = Path.GetFullPath(p.Replace('/', '\\'));
                if (Directory.Exists(full) && !roots.Contains(full, StringComparer.OrdinalIgnoreCase)) roots.Add(full);
            }
            catch { }
        }
        try { using var k = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam"); Add(k?.GetValue("SteamPath") as string); } catch { }
        try
        {
            using var b = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64);
            using var k = b.OpenSubKey(@"SOFTWARE\WOW6432Node\Valve\Steam"); Add(k?.GetValue("InstallPath") as string);
        }
        catch { }
        try
        {
            using var b = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry32);
            using var k = b.OpenSubKey(@"SOFTWARE\Valve\Steam"); Add(k?.GetValue("InstallPath") as string);
        }
        catch { }
        return roots;
    }

    public static List<string> FindLibraries(IEnumerable<string> steamRoots)
    {
        var libs = new List<string>();
        void Add(string p)
        {
            try
            {
                var full = Path.GetFullPath(p.Replace('/', '\\'));
                if (Directory.Exists(full) && !libs.Contains(full, StringComparer.OrdinalIgnoreCase)) libs.Add(full);
            }
            catch { }
        }
        foreach (var root in steamRoots)
        {
            Add(root);
            foreach (var vdf in new[] { Path.Combine(root, "steamapps", "libraryfolders.vdf"), Path.Combine(root, "config", "libraryfolders.vdf") })
            {
                if (!File.Exists(vdf)) continue;
                try { foreach (var p in ParseLibraryFolders(File.ReadAllText(vdf))) Add(p); } catch { }
            }
        }
        return libs;
    }

    /// <summary>Returns game folders (containing the exe or at least the install dir) for app 570940.</summary>
    public static List<string> FindGameDirs(int appId = 570940, string exeName = "DarkSoulsRemastered.exe")
    {
        var found = new List<string>();
        foreach (var lib in FindLibraries(FindSteamRoots()))
        {
            var steamapps = Path.Combine(lib, "steamapps");
            string installDir = "DARK SOULS REMASTERED";
            var acf = Path.Combine(steamapps, $"appmanifest_{appId}.acf");
            bool hasAcf = File.Exists(acf);
            if (hasAcf)
            {
                try
                {
                    var kv = VdfFlatten(File.ReadAllText(acf));
                    var d = kv.FirstOrDefault(x => x.Key.Equals("installdir", StringComparison.OrdinalIgnoreCase)).Value;
                    if (!string.IsNullOrWhiteSpace(d)) installDir = d;
                }
                catch { }
            }
            var dir = Path.Combine(steamapps, "common", installDir);
            if (Directory.Exists(dir) && (hasAcf || File.Exists(Path.Combine(dir, exeName))))
                if (!found.Contains(dir, StringComparer.OrdinalIgnoreCase)) found.Add(dir);
        }
        // Folders that actually contain the exe first.
        return found.OrderByDescending(d => File.Exists(Path.Combine(d, exeName))).ToList();
    }

    /// <summary>Supports both the new format ("0" { "path" "D:\\Lib" ... }) and the old one ("1" "D:\\Lib").</summary>
    public static List<string> ParseLibraryFolders(string text)
    {
        var res = new List<string>();
        var tokens = Tokenize(text);
        int depth = 0;
        for (int i = 0; i < tokens.Count; i++)
        {
            var t = tokens[i];
            if (t.Brace == '{') { depth++; continue; }
            if (t.Brace == '}') { depth--; continue; }
            if (i + 1 < tokens.Count && tokens[i + 1].Brace == 0)
            {
                var key = t.Text; var val = tokens[i + 1].Text;
                if (key.Equals("path", StringComparison.OrdinalIgnoreCase)) res.Add(val);
                else if (depth == 1 && key.All(char.IsDigit) && (val.Contains(":\\") || val.Contains(":/") || val.StartsWith("\\\\"))) res.Add(val);
                i++;
            }
        }
        return res;
    }

    public static List<KeyValuePair<string, string>> VdfFlatten(string text)
    {
        var res = new List<KeyValuePair<string, string>>();
        var tokens = Tokenize(text);
        for (int i = 0; i + 1 < tokens.Count; i++)
        {
            if (tokens[i].Brace == 0 && tokens[i + 1].Brace == 0)
            {
                res.Add(new(tokens[i].Text, tokens[i + 1].Text)); i++;
            }
        }
        return res;
    }

    record struct Tok(string Text, char Brace);

    static List<Tok> Tokenize(string s)
    {
        var list = new List<Tok>();
        int i = 0;
        while (i < s.Length)
        {
            char c = s[i];
            if (char.IsWhiteSpace(c)) { i++; continue; }
            if (c == '/' && i + 1 < s.Length && s[i + 1] == '/') { while (i < s.Length && s[i] != '\n') i++; continue; }
            if (c == '{' || c == '}') { list.Add(new Tok("", c)); i++; continue; }
            if (c == '"')
            {
                i++;
                var sb = new System.Text.StringBuilder();
                while (i < s.Length && s[i] != '"')
                {
                    if (s[i] == '\\' && i + 1 < s.Length)
                    {
                        char n = s[i + 1];
                        sb.Append(n switch { 'n' => '\n', 't' => '\t', _ => n });
                        i += 2; continue;
                    }
                    sb.Append(s[i]); i++;
                }
                i++;
                list.Add(new Tok(sb.ToString(), (char)0));
                continue;
            }
            // unquoted token
            int st = i;
            while (i < s.Length && !char.IsWhiteSpace(s[i]) && s[i] != '{' && s[i] != '}' && s[i] != '"') i++;
            list.Add(new Tok(s[st..i], (char)0));
        }
        return list;
    }
}
