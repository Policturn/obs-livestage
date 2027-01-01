using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace LiveReader;

// No connection state, message history or plaintext input URL in this file.
internal sealed class Preferences
{
    public string Voice { get; set; } = "";
    public bool ShowWithObs { get; set; } = true;
    public string Output { get; set; } = "";
    public int Rate { get; set; } = 1;
    public int Volume { get; set; } = 60;
    public bool Chat { get; set; } = true;
    public bool Paid { get; set; } = true;
    public bool Gifts { get; set; }
    public bool Members { get; set; }
    public bool Names { get; set; }
    public bool SkipAnchor { get; set; } = true;
    public string Block { get; set; } = "";
    public int Length { get; set; } = 60;
    public int Limit { get; set; } = 6;
    public bool UseLocal { get; set; }
    public int Port { get; set; } = 17321;
    public string Saved { get; set; } = "";

    public void Remember(string link)
    {
        Saved = link.Length == 0 ? "" : Convert.ToBase64String(ProtectedData.Protect(
            Encoding.UTF8.GetBytes(link), null, DataProtectionScope.CurrentUser));
    }

    public string Recall() => string.IsNullOrEmpty(Saved) ? "" : Encoding.UTF8.GetString(ProtectedData.Unprotect(
        Convert.FromBase64String(Saved), null, DataProtectionScope.CurrentUser));

    internal static readonly string FileName = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "LivestageReader", "preferences.json");

    public static Preferences Load(string path)
    {
        if (!File.Exists(path)) return new();
        if (new FileInfo(path).Length > 128 * 1024) throw new InvalidDataException();
        var p = JsonSerializer.Deserialize<Preferences>(File.ReadAllBytes(path)) ?? throw new InvalidDataException();
        if (p.Voice is null || p.Output is null || p.Block is null || p.Saved is null) throw new InvalidDataException();
        p.Volume = Math.Clamp(p.Volume, 0, 100);
        p.Rate = Math.Clamp(p.Rate, -10, 10);
        p.Length = Math.Clamp(p.Length, 10, 150);
        p.Limit = Math.Clamp(p.Limit, 1, 20);
        if (p.Port is < 1024 or > 65535) p.Port = 17321;
        return p;
    }

    public void Save(string path)
    {
        var dir = Path.GetDirectoryName(path)!;
        Directory.CreateDirectory(dir);
        var tmp = Path.Combine(dir, Path.GetRandomFileName());
        try
        {
            using (var output = new FileStream(tmp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                JsonSerializer.Serialize(output, this);
            File.Move(tmp, path, true);
        }
        finally { if (File.Exists(tmp)) File.Delete(tmp); }
    }
}
