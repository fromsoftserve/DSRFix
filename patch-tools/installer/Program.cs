using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace DsrrSetup;

/// <summary>
/// Command line:
///   Setup.exe                                   wizard
///   Setup.exe /uninstall [/target="dir"]        wizard, uninstall mode
///   Setup.exe /silent /component=full /target="dir"   headless install
///   Setup.exe /silent /uninstall /target="dir"        headless uninstall
///   Setup.exe /detect                           print detected Steam libraries / game folders, change nothing
///   /payload="dir"                              use another payload folder (default: payload\ next to Setup.exe)
/// Silent mode never prompts or elevates and REQUIRES /target (no auto-detection).
/// </summary>
public sealed class Options
{
    public bool Silent, Uninstall, Detect, Help;
    public string? Component, Target, Payload;
    public List<string> Unknown = new();

    public static Options Parse(string[] args)
    {
        var o = new Options();
        foreach (var raw in args)
        {
            var a = raw.Trim();
            if (a.Length == 0) continue;
            if (a[0] == '-' ) a = "/" + a.TrimStart('-');
            string key = a, val = "";
            int eq = a.IndexOfAny(new[] { '=', ':' }, 1);
            if (eq > 0) { key = a[..eq]; val = a[(eq + 1)..].Trim().Trim('"'); }
            switch (key.ToLowerInvariant())
            {
                case "/silent": case "/s": case "/quiet": o.Silent = true; break;
                case "/uninstall": case "/u": o.Uninstall = true; break;
                case "/detect": o.Detect = true; break;
                case "/component": o.Component = val; break;
                case "/target": case "/dir": o.Target = val; break;
                case "/payload": o.Payload = val; break;
                case "/?": case "/help": case "/h": o.Help = true; break;
                default: o.Unknown.Add(raw); break;
            }
        }
        return o;
    }

    public string PayloadDir => !string.IsNullOrEmpty(Payload)
        ? Path.GetFullPath(Payload)
        : Path.Combine(AppContext.BaseDirectory, "payload");

    /// <summary>Arguments for an elevated relaunch of the wizard.</summary>
    public string RelaunchArgs(string? target, bool uninstall)
    {
        var parts = new List<string>();
        if (uninstall) parts.Add("/uninstall");
        if (!string.IsNullOrEmpty(Payload)) parts.Add($"\"/payload={PayloadDir}\"");
        if (!string.IsNullOrEmpty(target)) parts.Add($"\"/target={target.TrimEnd('\\')}\"");
        if (!string.IsNullOrEmpty(Component)) parts.Add($"/component={Component}");
        return string.Join(' ', parts);
    }
}

static class Program
{
    [DllImport("kernel32.dll")] static extern bool AttachConsole(int pid);

    public const string HelpText =
        "DSRR Setup\n" +
        "  Setup.exe                                        run the wizard\n" +
        "  Setup.exe /uninstall [/target=\"dir\"]             wizard, uninstall\n" +
        "  Setup.exe /silent /component=full /target=\"dir\"  headless install\n" +
        "  Setup.exe /silent /uninstall /target=\"dir\"       headless uninstall\n" +
        "  Setup.exe /detect                                print detected game folders\n" +
        "  /payload=\"dir\"                                   alternative payload folder\n" +
        "Exit codes: 0 ok, 1 failed (rolled back), 2 bad args, 3 invalid game folder, 4 game running,\n" +
        "            5 access denied, 6 not enough space, 7 nothing installed, 8 payload invalid,\n" +
        "            9 cancelled, 10 rollback incomplete";

    [STAThread]
    static int Main(string[] args)
    {
        var o = Options.Parse(args);

        if (o.Silent || o.Detect || o.Help)
        {
            AttachConsole(-1);
            if (o.Help) { Console.WriteLine(HelpText); return ExitCodes.Ok; }
            if (o.Detect) return RunDetect();
            return RunSilent(o);
        }

        Application.SetHighDpiMode(HighDpiMode.SystemAware);
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);

        Manifest? m = null;
        string? manifestError = null;
        var mp = Path.Combine(o.PayloadDir, "manifest.json");
        try { m = Manifest.Load(mp); }
        catch (Exception ex) { manifestError = File.Exists(mp) ? $"manifest.json is invalid: {ex.Message}" : $"Payload not found: {mp}"; }

        if (m == null && !o.Uninstall)
        {
            // Still allow uninstall from the wizard when the payload is missing.
            var res = MessageBox.Show(
                $"{manifestError}\n\nThe payload folder must be next to Setup.exe.\n\nDo you want to uninstall an existing installation instead?",
                "DSRR Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Error);
            if (res != DialogResult.Yes) return ExitCodes.PayloadInvalid;
            o.Uninstall = true;
        }

        var form = new WizardForm(o, m);
        Application.Run(form);
        return form.ResultCode;
    }

    static int RunDetect()
    {
        Console.WriteLine("Steam roots:");
        var roots = SteamLocator.FindSteamRoots();
        foreach (var r in roots) Console.WriteLine("  " + r);
        Console.WriteLine("Libraries:");
        foreach (var l in SteamLocator.FindLibraries(roots)) Console.WriteLine("  " + l);
        Console.WriteLine("Dark Souls Remastered folders:");
        foreach (var g in SteamLocator.FindGameDirs())
        {
            var hasExe = File.Exists(Path.Combine(g, "DarkSoulsRemastered.exe"));
            var hasReceipt = File.Exists(Receipt.PathFor(g));
            Console.WriteLine($"  {g}  exe={(hasExe ? "yes" : "no")} receipt={(hasReceipt ? "yes" : "no")}");
        }
        return ExitCodes.Ok;
    }

    static int RunSilent(Options o)
    {
        var log = new Logger { EchoToConsole = true };
        if (o.Unknown.Count > 0) { log.Error("Unknown arguments: " + string.Join(' ', o.Unknown)); Console.WriteLine(HelpText); return ExitCodes.BadArgs; }
        if (string.IsNullOrWhiteSpace(o.Target)) { log.Error("/silent requires /target=\"<game folder>\" (no auto-detection in silent mode)."); return ExitCodes.BadArgs; }
        string target;
        try { target = Path.GetFullPath(o.Target); }
        catch (Exception ex) { log.Error($"Bad /target: {ex.Message}"); return ExitCodes.BadArgs; }
        if (!Directory.Exists(target)) { log.Error($"Target folder does not exist: {target}"); return ExitCodes.InvalidGameDir; }
        log.SetFile(Path.Combine(target, InstallEngine.LogFileName));
        log.Info($"DSRR Setup {typeof(Program).Assembly.GetName().Version} silent {(o.Uninstall ? "uninstall" : "install")} - args: {string.Join(' ', Environment.GetCommandLineArgs().Skip(1))}");

        var engine = new InstallEngine(log);
        try
        {
            if (o.Uninstall)
            {
                engine.Uninstall(target, null, CancellationToken.None);
                return ExitCodes.Ok;
            }
            var mp = Path.Combine(o.PayloadDir, "manifest.json");
            if (!File.Exists(mp)) { log.Error($"Payload not found: {mp}"); return ExitCodes.PayloadInvalid; }
            Manifest m;
            try { m = Manifest.Load(mp); }
            catch (Exception ex) { log.Error($"manifest.json is invalid: {ex.Message}"); return ExitCodes.PayloadInvalid; }
            var comp = string.IsNullOrEmpty(o.Component) ? m.Components.FirstOrDefault(c => c.Available)?.Id ?? "" : o.Component;
            var res = engine.Install(m, comp, o.PayloadDir, target, null, CancellationToken.None);
            if (res.RebootRequired) log.Warn("A reboot is required to finish installing the redistributables.");
            return ExitCodes.Ok;
        }
        catch (InstallException ex)
        {
            log.Error($"{ex.Message} (exit code {ex.Code})");
            return ex.Code;
        }
        catch (Exception ex)
        {
            log.Error($"Unexpected error: {ex}");
            return ExitCodes.Failed;
        }
    }

    /// <summary>Relaunches the wizard elevated. Returns false if the user declined UAC.</summary>
    public static bool RelaunchElevated(string args)
    {
        try
        {
            var exe = Environment.ProcessPath ?? Application.ExecutablePath;
            Process.Start(new ProcessStartInfo(exe, args) { UseShellExecute = true, Verb = "runas", WorkingDirectory = AppContext.BaseDirectory });
            return true;
        }
        catch (Win32Exception) { return false; } // 1223 = user cancelled UAC
    }
}
