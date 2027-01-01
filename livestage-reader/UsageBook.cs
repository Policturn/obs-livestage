using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace LiveReader;

// Only numeric totals, rates and timestamps are persisted. No chat, voice, credential or room identifiers.
internal sealed class UsageTotals
{
    public long Played { get; set; }
    public long Letters { get; set; }
    public long CloudCount { get; set; }
    public long Units { get; set; }
    public long Uncertain { get; set; }
    public decimal Cost { get; set; }
}

internal sealed class UsageSession
{
    public DateTimeOffset Started { get; set; } = DateTimeOffset.Now;
    public DateTimeOffset? Ended { get; set; }
    public decimal Price { get; set; } = 1.5m;
    public UsageTotals Chat { get; set; } = new();
    public UsageTotals Interaction { get; set; } = new();
    public UsageTotals Preview { get; set; } = new();
    [JsonIgnore] public decimal Cost => Chat.Cost + Interaction.Cost + Preview.Cost;
    [JsonIgnore] public long Uncertain => Chat.Uncertain + Interaction.Uncertain + Preview.Uncertain;
    [JsonIgnore] public long Units => Chat.Units + Interaction.Units + Preview.Units;
    [JsonIgnore] public bool HasUsage => Units + Uncertain + Chat.Played + Interaction.Played + Preview.Played != 0;
}

internal sealed class UsageEntry(UsageTotals totals, bool cloud, int letters, int units)
{
    public UsageTotals Totals { get; } = totals;
    public bool Cloud { get; } = cloud;
    public int Letters { get; } = letters;
    public int Units { get; } = units;
    public bool Counted { get; set; }
}

internal sealed class UsageBook
{
    private readonly string? path;
    private readonly bool locked;
    private readonly List<UsageSession> history = new();
    private UsageEntry? pending;
    private long deferredStart;
    public UsageSession Current { get; private set; } = new();
    public IReadOnlyList<UsageSession> History => history;
    public string Warning { get; private set; } = "";

    public UsageBook(string? directory)
    {
        if (directory==null) return;
        path=Path.Combine(directory,"usage-v1.json");
        if (!File.Exists(path)) return;
        try
        {
            if (new FileInfo(path).Length>2_000_000) throw new InvalidDataException();
            var sessions=JsonSerializer.Deserialize<List<UsageSession>>(File.ReadAllBytes(path));
            if(sessions is not { Count: >=1 and <= 501 } || sessions[0].Ended!=null ||
               sessions.Any(s=>s==null || s.Price is <0.01m or >100m ||
                    new[]{s.Chat,s.Interaction,s.Preview}.Any(t=>t==null || t.Cost is <0 or >1_000_000_000 ||
                        new[]{t.Played,t.Letters,t.CloudCount,t.Units,t.Uncertain}.Any(n=>n<0 || n>1_000_000_000_000))))
                throw new InvalidDataException();
            Current=sessions[0];
            history.AddRange(sessions.Skip(1));
        }
        catch { locked=true; Warning="统计文件无法读取，暂时仅在内存中统计。"; }
    }

    private static bool Han(int n) => n is 0x3007 or >=0x3400 and <=0x4DBF or >=0x4E00 and <=0x9FFF
        or >=0xF900 and <=0xFAFF or >=0x20000 and <=0x2EE5F or >=0x2F800 and <=0x2FA1F
        or >=0x30000 and <=0x3347F;

    public UsageEntry Begin(string kind,string text,bool cloud)
    {
        if (pending!=null) throw new InvalidOperationException("已有播报正在处理。");
        var group=kind switch { "PREVIEW" => Current.Preview, "DM" or "SUPER_CHAT" => Current.Chat, _ => Current.Interaction };
        if(!Current.HasUsage) Current.Started=DateTimeOffset.Now;
        int letters=0,units=0;
        foreach(var r in text.EnumerateRunes()) { letters++; units+=Han(r.Value)?2:1; }
        return pending=new UsageEntry(group,cloud,letters,units);
    }

    public void Synthesized(UsageEntry entry)
    {
        if (entry!=pending || !entry.Cloud || entry.Counted) return;
        entry.Counted=true;
        entry.Totals.CloudCount++;
        entry.Totals.Units+=entry.Units;
        entry.Totals.Cost+=entry.Units * Current.Price / 10000m;
        Save();
    }

    public void Finish(UsageEntry entry, bool played, bool uncertain=false)
    {
        if (entry!=pending) return;
        pending=null;
        if (played)
        {
            entry.Totals.Played++;
            entry.Totals.Letters+=entry.Letters;
        }
        else if (entry.Cloud && uncertain && !entry.Counted) entry.Totals.Uncertain++;
        if(played || uncertain) Save();
        if(deferredStart>0) StreamStarted(deferredStart);
    }

    // Finish any in-flight phrase at the price and in the session it began in.
    // A restarted child sees the same stream timestamp and must keep that session.
    public void StreamStarted(long unixMs)
    {
        deferredStart = pending == null ? 0 : unixMs;
        if(pending == null && Current.HasUsage && Current.Started.ToUnixTimeMilliseconds() < unixMs)
            NewSession();
    }

    public bool NewSession()
    {
        if(pending!=null || locked || !Current.HasUsage) return false;
        var old=Current;
        old.Ended=DateTimeOffset.Now;
        history.Insert(0,old);
        Current=new UsageSession { Price=old.Price };
        if(Save())
        {
            if(history.Count>500) history.RemoveRange(500,history.Count-500);
            return true;
        }
        history.RemoveAt(0);
        old.Ended=null; Current=old;
        return false;
    }

    public bool SetPrice(decimal yuanPer10k)
    {
        if(pending!=null || locked || yuanPer10k is <0.01m or >100m) return false;
        decimal old=Current.Price;
        Current.Price=yuanPer10k;
        if(Save()) return true;
        Current.Price=old;
        return false;
    }

    private bool Save()
    {
        if (locked) return false;
        if (path==null) return true;
        try
        {
            string dir=Path.GetDirectoryName(path)!;
            Directory.CreateDirectory(dir);
            string tmp=Path.Combine(dir,Path.GetRandomFileName());
            try
            {
                using(var f=new FileStream(tmp,FileMode.CreateNew,FileAccess.Write,FileShare.None))
                    JsonSerializer.Serialize(f, history.Take(500).Prepend(Current));
                File.Move(tmp,path,true);
            }
            finally { if(File.Exists(tmp)) File.Delete(tmp); }
            Warning="";
            return true;
        }
        catch { Warning="统计保存失败，本场最新数据暂存内存。"; return false; }
    }
}
