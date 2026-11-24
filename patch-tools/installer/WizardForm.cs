namespace DsrrSetup;

/// <summary>Plain fixed-size wizard: Welcome -> Install option -> Game location -> Summary -> Progress -> Finish.</summary>
public sealed class WizardForm : Form
{
    enum Page { Welcome, Option, Location, Summary, Progress, Finish }

    readonly Options _opt;
    readonly Manifest? _m;
    readonly Logger _log = new();
    public int ResultCode { get; private set; } = ExitCodes.Cancelled;

    // state
    Page _page = Page.Welcome;
    bool _uninstallMode;
    string? _componentId;
    string _gameDir = "";
    GameCheck? _check;
    CancellationTokenSource? _cts;
    bool _busy;
    InstallException? _failure;
    InstallResult? _result;

    // chrome
    readonly Label _title = new() { AutoSize = false, Font = new Font("Segoe UI", 12f, FontStyle.Bold), Location = new Point(16, 10), Size = new Size(600, 26) };
    readonly Label _subtitle = new() { AutoSize = false, Location = new Point(18, 38), Size = new Size(600, 20), ForeColor = SystemColors.GrayText };
    readonly Panel _content = new() { Location = new Point(0, 70), Size = new Size(624, 300) };
    readonly Button _back = new() { Text = "< Back", Size = new Size(88, 28) };
    readonly Button _next = new() { Text = "Next >", Size = new Size(88, 28) };
    readonly Button _cancel = new() { Text = "Cancel", Size = new Size(88, 28) };

    // pages
    readonly Panel[] _pages = new Panel[6];
    // welcome
    readonly Label _welcomeText = new() { AutoSize = false, Location = new Point(24, 8), Size = new Size(570, 150) };
    readonly Label _existingText = new() { AutoSize = false, Location = new Point(24, 170), Size = new Size(570, 60), ForeColor = Color.DarkGoldenrod };
    readonly Button _uninstallBtn = new() { Text = "Uninstall...", Size = new Size(110, 28), Location = new Point(24, 236), Visible = false };
    // option
    readonly List<RadioButton> _radios = new();
    // location
    readonly ComboBox _dirBox = new() { Location = new Point(24, 30), Size = new Size(470, 24), DropDownStyle = ComboBoxStyle.DropDown };
    readonly Button _browse = new() { Text = "Browse...", Location = new Point(502, 29), Size = new Size(92, 26) };
    readonly Label _dirStatus = new() { AutoSize = false, Location = new Point(24, 66), Size = new Size(570, 220) };
    // summary
    readonly TextBox _summary = new() { Location = new Point(24, 8), Size = new Size(570, 276), Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical, BackColor = SystemColors.Window, Font = new Font("Consolas", 9f) };
    // progress
    readonly Label _progStatus = new() { AutoSize = false, Location = new Point(24, 8), Size = new Size(570, 20) };
    readonly ProgressBar _bar = new() { Location = new Point(24, 32), Size = new Size(570, 22), Minimum = 0, Maximum = 1000 };
    readonly Label _progBytes = new() { AutoSize = false, Location = new Point(24, 58), Size = new Size(570, 18), ForeColor = SystemColors.GrayText };
    readonly ListBox _logList = new() { Location = new Point(24, 82), Size = new Size(570, 204), HorizontalScrollbar = true, Font = new Font("Consolas", 8.25f), IntegralHeight = false };
    // finish
    readonly Label _finishText = new() { AutoSize = false, Location = new Point(24, 8), Size = new Size(570, 200) };
    readonly LinkLabel _logLink = new() { AutoSize = false, Location = new Point(24, 212), Size = new Size(570, 36) };
    readonly Button _elevateBtn = new() { Text = "Retry as administrator", Size = new Size(170, 28), Location = new Point(24, 254), Visible = false };

    public WizardForm(Options opt, Manifest? m)
    {
        _opt = opt; _m = m;
        _uninstallMode = opt.Uninstall;
        Text = m != null ? $"{m.ModName} {m.Version} Setup" : "DSRR Setup";
        Font = new Font("Segoe UI", 9f);
        AutoScaleDimensions = new SizeF(96f, 96f);
        AutoScaleMode = AutoScaleMode.Dpi;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false; MinimizeBox = true;
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(624, 441);
        try { Icon = Icon.ExtractAssociatedIcon(Environment.ProcessPath ?? Application.ExecutablePath); } catch { }

        var header = new Panel { Location = new Point(0, 0), Size = new Size(624, 64), BackColor = SystemColors.Window };
        header.Controls.Add(_title); header.Controls.Add(_subtitle);
        var sep1 = new Label { BorderStyle = BorderStyle.Fixed3D, Location = new Point(0, 64), Size = new Size(624, 2) };
        var sep2 = new Label { BorderStyle = BorderStyle.Fixed3D, Location = new Point(0, 386), Size = new Size(624, 2) };
        _back.Location = new Point(332, 400); _next.Location = new Point(422, 400); _cancel.Location = new Point(522, 400);
        Controls.AddRange(new Control[] { header, sep1, _content, sep2, _back, _next, _cancel });

        for (int i = 0; i < _pages.Length; i++) { _pages[i] = new Panel { Dock = DockStyle.Fill, Visible = false }; _content.Controls.Add(_pages[i]); }
        BuildWelcome(); BuildOption(); BuildLocation(); BuildSummary(); BuildProgress(); BuildFinish();

        _back.Click += (_, _) => GoBack();
        _next.Click += (_, _) => GoNext();
        _cancel.Click += (_, _) => DoCancel();
        AcceptButton = _next;
        FormClosing += OnClosing;
        _log.Line += OnLogLine;

        // initial game dir: /target wins, then auto-detection
        var detected = new List<string>();
        try { detected = SteamLocator.FindGameDirs(m?.SteamAppId ?? 570940, m?.Game.Exe ?? "DarkSoulsRemastered.exe"); } catch { }
        if (!string.IsNullOrEmpty(opt.Target)) { try { detected.Insert(0, Path.GetFullPath(opt.Target)); } catch { } }
        foreach (var d in detected.Distinct(StringComparer.OrdinalIgnoreCase)) _dirBox.Items.Add(d);
        if (_dirBox.Items.Count > 0) _dirBox.SelectedIndex = 0;
        _gameDir = _dirBox.Text;

        if (!string.IsNullOrEmpty(opt.Component))
            foreach (var r in _radios) if ((string)r.Tag! == opt.Component && r.Enabled) r.Checked = true;

        RefreshWelcome();
        ShowPage(Page.Welcome);
        if (_uninstallMode) Shown += (_, _) => BeginInvoke(StartUninstallFlow);
    }

    // ------------------------------------------------------------- page builders

    void BuildWelcome()
    {
        var p = _pages[(int)Page.Welcome];
        p.Controls.AddRange(new Control[] { _welcomeText, _existingText, _uninstallBtn });
        _uninstallBtn.Click += (_, _) => StartUninstallFlow();
    }

    void RefreshWelcome()
    {
        if (_m != null)
            _welcomeText.Text =
                $"This wizard installs {_m.ModName} version {_m.Version} into your Dark Souls Remastered folder.\n\n" +
                "Every game file that gets replaced is backed up first (to dsrr_backup inside the game folder), " +
                "so the mod can be uninstalled cleanly at any time by running Setup.exe again.\n\n" +
                "Close the game before continuing. Click Next to continue.";
        else
            _welcomeText.Text = "The installer payload was not found, so only uninstalling is possible.";

        Receipt? r = null; string? where = null;
        foreach (var item in _dirBox.Items)
        {
            var d = item.ToString()!;
            try { r = Receipt.TryLoad(d); } catch { r = null; }
            if (r != null) { where = d; break; }
        }
        if (r != null)
        {
            _existingText.Text = $"An existing installation was found:\n{r.ModName} {r.Version} ({r.Component}) in {where}\n" +
                                 "Installing again updates it in place; Uninstall restores the original game files.";
            _uninstallBtn.Visible = true;
            _uninstallBtn.Tag = where;
        }
        else { _existingText.Text = ""; _uninstallBtn.Visible = false; }
    }

    void BuildOption()
    {
        var p = _pages[(int)Page.Option];
        var lbl = new Label { Text = "Choose what to install:", Location = new Point(24, 8), AutoSize = true };
        p.Controls.Add(lbl);
        int y = 36;
        if (_m == null) return;
        foreach (var c in _m.Components)
        {
            var rb = new RadioButton
            {
                Text = c.Name + (c.Available || c.Name.Contains("coming soon", StringComparison.OrdinalIgnoreCase) ? "" : "  (coming soon)"),
                Tag = c.Id, Enabled = c.Available, AutoSize = false,
                Location = new Point(28, y), Size = new Size(560, 22), Font = new Font(Font, FontStyle.Bold),
            };
            rb.CheckedChanged += (_, _) => { if (rb.Checked) _componentId = c.Id; UpdateButtons(); };
            p.Controls.Add(rb); _radios.Add(rb);
            y += 22;
            var info = c.Available ? $"{c.Description}  [{c.Files.Count} files, {InstallEngine.Fmt(c.TotalSize)}]" : c.Description;
            var d = new Label { Text = info, Location = new Point(46, y), Size = new Size(540, 36), ForeColor = c.Available ? SystemColors.ControlText : SystemColors.GrayText };
            p.Controls.Add(d);
            y += 44;
        }
        var first = _radios.FirstOrDefault(r => r.Enabled && (string)r.Tag! == "full") ?? _radios.FirstOrDefault(r => r.Enabled);
        if (first != null) first.Checked = true;
    }

    void BuildLocation()
    {
        var p = _pages[(int)Page.Location];
        p.Controls.Add(new Label { Text = "Dark Souls Remastered folder (the one containing DarkSoulsRemastered.exe):", Location = new Point(24, 8), AutoSize = true });
        p.Controls.AddRange(new Control[] { _dirBox, _browse, _dirStatus });
        _dirBox.TextChanged += (_, _) => { _gameDir = _dirBox.Text.Trim().Trim('"'); _check = null; QuickValidate(); };
        _browse.Click += (_, _) =>
        {
            using var fb = new FolderBrowserDialog { Description = "Select the Dark Souls Remastered folder", UseDescriptionForTitle = true, ShowNewFolderButton = false };
            if (Directory.Exists(_gameDir)) fb.InitialDirectory = _gameDir;
            if (fb.ShowDialog(this) == DialogResult.OK) _dirBox.Text = fb.SelectedPath;
        };
    }

    bool QuickValidate()
    {
        if (_page != Page.Location) { UpdateButtons(); return false; }
        bool ok = false;
        string s;
        if (string.IsNullOrWhiteSpace(_gameDir)) s = "No Dark Souls Remastered installation was detected. Click Browse to select the game folder.";
        else
        {
            var exeName = _m?.Game.Exe ?? "DarkSoulsRemastered.exe";
            string full;
            try { full = Path.GetFullPath(_gameDir); } catch { full = ""; }
            if (full.Length == 0 || !Directory.Exists(full)) s = "This folder does not exist.";
            else if (!File.Exists(Path.Combine(full, exeName))) s = $"{exeName} was not found in this folder. Select the game's install folder.";
            else
            {
                ok = true;
                s = $"Found {exeName}.";
                Receipt? r = null; try { r = Receipt.TryLoad(full); } catch { }
                if (r != null) s += $"\nThe mod ({r.Version}, {r.Component}) is already installed here - it will be updated in place; the original vanilla backups are kept.";
                var comp = SelectedComponent();
                if (comp != null)
                {
                    var need = InstallEngine.RequiredSpace(comp, full, r);
                    var free = InstallEngine.FreeSpace(full);
                    s += $"\nSpace required: {InstallEngine.Fmt(need)}" + (free.HasValue ? $", available: {InstallEngine.Fmt(free.Value)}" : "");
                    if (free.HasValue && free.Value < need) { ok = false; s += "\nNot enough free space on this drive."; }
                }
            }
        }
        _dirStatus.ForeColor = ok ? SystemColors.ControlText : Color.Firebrick;
        _dirStatus.Text = s;
        UpdateButtons(ok);
        return ok;
    }

    void BuildSummary() => _pages[(int)Page.Summary].Controls.Add(_summary);

    void BuildProgress() => _pages[(int)Page.Progress].Controls.AddRange(new Control[] { _progStatus, _bar, _progBytes, _logList });

    void BuildFinish()
    {
        var p = _pages[(int)Page.Finish];
        p.Controls.AddRange(new Control[] { _finishText, _logLink, _elevateBtn });
        _logLink.LinkClicked += (_, _) =>
        {
            var f = _log.FilePath;
            if (f != null && File.Exists(f))
                try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("notepad.exe", $"\"{f}\"") { UseShellExecute = true }); } catch { }
        };
        _elevateBtn.Click += (_, _) => Elevate();
    }

    Manifest.Component? SelectedComponent() =>
        _m?.Components.FirstOrDefault(c => c.Id == _componentId && c.Available);

    // ------------------------------------------------------------- navigation

    void ShowPage(Page p)
    {
        _page = p;
        for (int i = 0; i < _pages.Length; i++) _pages[i].Visible = i == (int)p;
        string verb = _uninstallMode ? "Uninstall" : "Install";
        (_title.Text, _subtitle.Text) = p switch
        {
            Page.Welcome => ($"Welcome", _m != null ? $"{_m.ModName} {_m.Version}" : "DSRR Setup"),
            Page.Option => ("Install option", "Choose which version of the mod to install."),
            Page.Location => ("Game location", "Where is Dark Souls Remastered installed?"),
            Page.Summary => ($"Ready to {verb.ToLowerInvariant()}", $"Review the settings, then click {verb}."),
            Page.Progress => (_uninstallMode ? "Uninstalling" : "Installing", "Please wait..."),
            Page.Finish => (_failure == null ? (_uninstallMode ? "Uninstall complete" : "Installation complete") : (_uninstallMode ? "Uninstall failed" : "Installation failed"), ""),
            _ => ("", "")
        };
        if (p == Page.Location) QuickValidate();
        UpdateButtons();
    }

    void UpdateButtons(bool? locationOk = null)
    {
        _back.Visible = _page is not (Page.Progress or Page.Finish);
        _back.Enabled = _page != Page.Welcome && !(_uninstallMode && _page == Page.Summary && _opt.Uninstall);
        _cancel.Visible = _page != Page.Finish;
        _cancel.Enabled = _page != Page.Progress || (!_uninstallMode && _busy);
        _next.Text = _page switch
        {
            Page.Summary => _uninstallMode ? "Uninstall" : "Install",
            Page.Finish => "Finish",
            _ => "Next >"
        };
        _next.Enabled = _page switch
        {
            Page.Welcome => _m != null && _m.Components.Any(c => c.Available),
            Page.Option => SelectedComponent() != null,
            Page.Location => locationOk ?? (_dirStatus.ForeColor != Color.Firebrick && !string.IsNullOrWhiteSpace(_gameDir)),
            Page.Progress => false,
            _ => true
        };
    }

    void GoBack()
    {
        if (_busy) return;
        if (_uninstallMode && _page == Page.Summary) { _uninstallMode = false; ShowPage(Page.Welcome); return; }
        if (_page > Page.Welcome && _page <= Page.Summary) ShowPage(_page - 1);
    }

    void GoNext()
    {
        switch (_page)
        {
            case Page.Welcome: ShowPage(Page.Option); break;
            case Page.Option: ShowPage(Page.Location); break;
            case Page.Location: if (FullValidate()) { BuildSummaryText(); ShowPage(Page.Summary); } break;
            case Page.Summary: _ = RunAsync(); break;
            case Page.Finish: Close(); break;
        }
    }

    void DoCancel()
    {
        if (_page == Page.Progress)
        {
            if (_busy && _cts != null && !_uninstallMode &&
                MessageBox.Show(this, "Cancel the installation? Everything done so far will be rolled back.", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes)
            { _cts.Cancel(); _cancel.Enabled = false; _progStatus.Text = "Cancelling..."; }
            return;
        }
        Close();
    }

    void OnClosing(object? s, FormClosingEventArgs e)
    {
        if (_busy) { e.Cancel = true; DoCancel(); return; }
        if (_page != Page.Finish && _page != Page.Welcome && e.CloseReason == CloseReason.UserClosing)
        {
            if (MessageBox.Show(this, "Exit Setup?", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) e.Cancel = true;
        }
    }

    // ------------------------------------------------------------- validation before install

    bool FullValidate()
    {
        string dir;
        try { dir = Path.GetFullPath(_gameDir); } catch { return false; }
        Cursor = Cursors.WaitCursor;
        try { _check = InstallEngine.CheckGameDir(dir, _m, hashExe: true); }
        finally { Cursor = Cursors.Default; }
        if (!_check.ExeExists) { MessageBox.Show(this, _check.Error ?? "Game executable not found.", Text, MessageBoxButtons.OK, MessageBoxIcon.Error); return false; }
        if (!_check.HashKnown)
        {
            var r = MessageBox.Show(this,
                "Your DarkSoulsRemastered.exe does not match the game version this mod was built for.\n" +
                $"(sha256 {_check.ExeSha256})\n\nThe mod may not work correctly with this game version. Continue anyway?",
                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2);
            if (r != DialogResult.Yes) return false;
        }
        if (InstallEngine.IsGameRunning(dir))
        {
            MessageBox.Show(this, "Dark Souls Remastered is running. Close the game, then click Next again.", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return false;
        }
        var comp = SelectedComponent()!;
        var need = InstallEngine.RequiredSpace(comp, dir, _check.Receipt);
        var free = InstallEngine.FreeSpace(dir);
        if (free.HasValue && free.Value < need)
        {
            MessageBox.Show(this, $"Not enough free space on the game drive.\nRequired: {InstallEngine.Fmt(need)}\nAvailable: {InstallEngine.Fmt(free.Value)}", Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
            return false;
        }
        if (!CheckWritable(dir)) return false;
        _gameDir = dir;
        return true;
    }

    bool CheckWritable(string dir)
    {
        var err = InstallEngine.TestWritable(dir, out bool denied);
        if (err == null) return true;
        if (denied)
        {
            var r = MessageBox.Show(this,
                $"Setup cannot write to the game folder:\n{dir}\n\nRestart Setup as administrator?",
                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning);
            if (r == DialogResult.Yes) Elevate(dir);
        }
        else MessageBox.Show(this, $"Setup cannot write to the game folder:\n{err}", Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
        return false;
    }

    void Elevate(string? dir = null)
    {
        dir ??= _gameDir;
        if (Program.RelaunchElevated(_opt.RelaunchArgs(dir, _uninstallMode)))
        {
            ResultCode = ExitCodes.AccessDenied;
            _busy = false; _page = Page.Finish;
            Close();
        }
        else MessageBox.Show(this, "Elevation was cancelled.", Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
    }

    void BuildSummaryText()
    {
        var sb = new System.Text.StringBuilder();
        if (_uninstallMode)
        {
            var r = Receipt.TryLoad(_gameDir);
            sb.AppendLine($"Uninstall from:  {_gameDir}");
            if (r != null)
            {
                sb.AppendLine($"Installed:       {r.ModName} {r.Version} ({r.Component}), {r.InstalledAt}");
                sb.AppendLine($"Files to restore from backup: {r.BackedUp.Count}");
                sb.AppendLine($"Mod files to delete:          {r.Created.Count}");
                sb.AppendLine();
                foreach (var b in r.BackedUp) sb.AppendLine("  restore  " + b.Path);
                foreach (var c in r.Created) sb.AppendLine("  delete   " + c);
            }
        }
        else
        {
            var c = SelectedComponent()!;
            var old = _check?.Receipt;
            sb.AppendLine($"Mod:             {_m!.ModName} {_m.Version}");
            sb.AppendLine($"Option:          {c.Name}");
            sb.AppendLine($"Game folder:     {_gameDir}");
            sb.AppendLine($"Files:           {c.Files.Count} ({InstallEngine.Fmt(c.TotalSize)})");
            sb.AppendLine($"New backups:     {InstallEngine.CountNewBackups(c, _gameDir, old)} game files -> dsrr_backup\\<timestamp>");
            if (old != null) sb.AppendLine($"Existing install {old.Version} ({old.Component}) will be updated; original vanilla backups are kept.");
            if (_m.Redist.Count > 0) sb.AppendLine($"Redistributables: {string.Join(", ", _m.Redist.Select(r => r.Id + (InstallEngine.IsRedistInstalled(r) ? " (already installed)" : "")))}");
            if (_check != null && !_check.HashKnown) sb.AppendLine("WARNING: unknown game executable version.");
            sb.AppendLine($"Log:             {Path.Combine(_gameDir, InstallEngine.LogFileName)}");
            sb.AppendLine();
            foreach (var f in c.Files) sb.AppendLine($"  {f.Path}  ({InstallEngine.Fmt(f.Size)})");
        }
        _summary.Text = sb.ToString().Replace("\n", "\r\n").Replace("\r\r\n", "\r\n");
    }

    // ------------------------------------------------------------- uninstall entry

    void StartUninstallFlow()
    {
        string? dir = _uninstallBtn.Tag as string;
        if (!string.IsNullOrEmpty(_opt.Target)) { try { dir = Path.GetFullPath(_opt.Target); } catch { } }
        if (dir == null || !File.Exists(Receipt.PathFor(dir)))
        {
            using var fb = new FolderBrowserDialog { Description = "Select the Dark Souls Remastered folder the mod is installed in", UseDescriptionForTitle = true, ShowNewFolderButton = false };
            if (fb.ShowDialog(this) != DialogResult.OK) { if (_m == null) { ResultCode = ExitCodes.NoReceipt; Close(); } return; }
            dir = fb.SelectedPath;
            if (!File.Exists(Receipt.PathFor(dir)))
            {
                MessageBox.Show(this, $"No installation of the mod was found in:\n{dir}", Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
                if (_m == null) { ResultCode = ExitCodes.NoReceipt; Close(); }
                return;
            }
        }
        if (InstallEngine.IsGameRunning(dir))
        {
            MessageBox.Show(this, "Dark Souls Remastered is running. Close the game first.", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        if (!CheckWritable(dir)) { _uninstallMode = false; return; }
        _uninstallMode = true;
        _gameDir = dir;
        BuildSummaryText();
        ShowPage(Page.Summary);
    }

    // ------------------------------------------------------------- run

    async Task RunAsync()
    {
        _failure = null; _result = null;
        _logList.Items.Clear();
        _log.SetFile(Path.Combine(_gameDir, InstallEngine.LogFileName));
        _log.Info($"DSRR Setup {typeof(Program).Assembly.GetName().Version} wizard {(_uninstallMode ? "uninstall" : "install")}");
        _cts = new CancellationTokenSource();
        _busy = true;
        ShowPage(Page.Progress);
        var prog = new Progress<ProgressInfo>(pi =>
        {
            _bar.Value = (int)Math.Clamp(pi.Done * 1000 / Math.Max(pi.Total, 1), 0, 1000);
            _progStatus.Text = pi.Status;
            _progBytes.Text = _uninstallMode ? $"{pi.Done} / {pi.Total}" : $"{InstallEngine.Fmt(pi.Done)} / {InstallEngine.Fmt(pi.Total)}";
        });
        var engine = new InstallEngine(_log);
        var dir = _gameDir; var comp = _componentId!; var payload = _opt.PayloadDir; var ct = _cts.Token; bool un = _uninstallMode;
        try
        {
            await Task.Run(() =>
            {
                if (un) engine.Uninstall(dir, prog, ct);
                else _result = engine.Install(_m!, comp, payload, dir, prog, ct);
            });
            ResultCode = ExitCodes.Ok;
        }
        catch (InstallException ex) { _failure = ex; ResultCode = ex.Code; _log.Error($"{ex.Message} (code {ex.Code})"); }
        catch (Exception ex) { _failure = new InstallException(ExitCodes.Failed, ex.Message, ex); ResultCode = ExitCodes.Failed; _log.Error(ex.ToString()); }
        finally { _busy = false; }

        if (_failure == null)
        {
            _bar.Value = 1000;
            _finishText.ForeColor = SystemColors.ControlText;
            _finishText.Text = _uninstallMode
                ? "The mod was removed and the original game files were restored."
                : $"{_m!.ModName} {_m.Version} was installed successfully.\n\nTo remove it later, run Setup.exe again and click Uninstall (or run Setup.exe /uninstall)." +
                  (_result?.RebootRequired == true ? "\n\nA restart of Windows is required to finish installing the Visual C++ runtime." : "");
        }
        else
        {
            _finishText.ForeColor = Color.Firebrick;
            _finishText.Text = _failure.Message;
        }
        _elevateBtn.Visible = _failure?.Code == ExitCodes.AccessDenied;
        _logLink.Text = $"Log file: {_log.FilePath ?? "(could not be written)"}";
        _logLink.LinkArea = new LinkArea(10, Math.Max(0, _logLink.Text.Length - 10));
        ShowPage(Page.Finish);
    }

    void OnLogLine(string line)
    {
        if (IsDisposed) return;
        void Add()
        {
            _logList.Items.Add(line.Length > 24 ? line[24..] : line);
            if (_logList.Items.Count > 2000) _logList.Items.RemoveAt(0);
            _logList.TopIndex = Math.Max(0, _logList.Items.Count - 1);
        }
        try { if (InvokeRequired) BeginInvoke(Add); else Add(); } catch { }
    }
}
