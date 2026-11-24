using System.Text;

namespace DsrrSetup;

/// <summary>Thread-safe log. Buffers in memory until a target file is set, then appends to it.</summary>
public sealed class Logger
{
    readonly object _lock = new();
    readonly StringBuilder _pending = new();
    string? _file;
    public bool EchoToConsole { get; set; }
    public event Action<string>? Line;

    public string? FilePath => _file;

    public void SetFile(string path)
    {
        lock (_lock)
        {
            _file = path;
            try
            {
                File.AppendAllText(path, _pending.ToString());
                _pending.Clear();
            }
            catch { /* keep buffering if the folder is not writable */ _file = null; }
        }
    }

    public void Info(string msg) => Write("INFO ", msg);
    public void Warn(string msg) => Write("WARN ", msg);
    public void Error(string msg) => Write("ERROR", msg);

    void Write(string level, string msg)
    {
        var line = $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} {level} {msg}";
        lock (_lock)
        {
            if (_file != null)
            {
                try { File.AppendAllText(_file, line + Environment.NewLine); }
                catch { _pending.AppendLine(line); }
            }
            else _pending.AppendLine(line);
        }
        if (EchoToConsole) { try { Console.WriteLine(line); } catch { } }
        Line?.Invoke(line);
    }
}
