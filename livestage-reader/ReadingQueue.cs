using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;

namespace LiveReader;

internal sealed record Incoming(string Room, string Kind, string User, string Text, string Id = "",
    bool IsAnchor = false, bool Simulated = false);

internal sealed class ReadingLine(Incoming source, string spoken, long arrived) : INotifyPropertyChanged
{
    public Incoming Source { get; } = source;
    public string Spoken { get; set; } = spoken;
    public long Arrived { get; } = arrived;
    public string Stamp { get; } = DateTime.Now.ToString("HH:mm:ss");
    public string Category => Source.Kind switch
    {
        "SUPER_CHAT" => "醒目", "GIFT" => "礼物", "GUARD" => "上舰", "PREVIEW" => "试听", _ => "弹幕"
    };
    public string Who => Source.User.Length == 0 ? "观众" : Source.User;
    public string Origin => (Source.Simulated ? "模拟 · " : "") + Source.Room;
    public string Body => Source.Text;
    public int Priority => Source.Kind == "SUPER_CHAT" ? 2 : Source.Kind == "GUARD" ? 1 : 0;
    public string State { get; private set; } = "等待";
    public event PropertyChangedEventHandler? PropertyChanged;
    public void Set(string state)
    {
        State = state;
        PropertyChanged?.Invoke(this, new(nameof(State)));
    }
}

// Called from a single dispatcher. The player owns cancellation and completion.
// A matching withdrawal changes active.State immediately, including during synthesis.
internal sealed class ReadingQueue
{
    private readonly List<ReadingLine> _pending = new();
    private readonly Dictionary<(string Room, string Kind, string Id, bool Mock), long> _seen = new();
    private static readonly Regex Unsafe = new(
        @"(?i)(?:[a-z]{2,12}://|www\.|(?:[a-z0-9-]+\.)+(?:com|cn|net|org|tv|xyz|top|vip|io|link|me|cc|live)\b|sk-[a-z0-9_-]{16,}|(?:token|codesign|api[_ -]?key|authorization)\s*[:=]|[\d]{11,})",
        RegexOptions.CultureInvariant | RegexOptions.NonBacktracking);
    public ObservableCollection<ReadingLine> History { get; } = new();
    public int Pending => _pending.Count;
    public int Received { get; private set; }
    public int Played { get; private set; }
    public ReadingLine? Current { get; private set; }

    private static string Clean(string text, int limit)
    {
        var sb = new StringBuilder();
        foreach (var r in text.EnumerateRunes())
        {
            if (sb.Length >= limit) break;
            var category = Rune.GetUnicodeCategory(r);
            if (category is UnicodeCategory.Format or UnicodeCategory.PrivateUse or UnicodeCategory.OtherNotAssigned)
                continue;
            if (Rune.IsControl(r) || Rune.IsWhiteSpace(r))
            {
                if (sb.Length != 0 && sb[^1] != ' ') sb.Append(' ');
            }
            else sb.Append(r.ToString());
        }
        return sb.ToString().Trim().Normalize(NormalizationForm.FormKC);
    }

    private static string? Filter(Incoming e, Preferences p)
    {
        bool allowed = e.Kind switch
        {
            "DM" => p.Chat, "SUPER_CHAT" => p.Paid, "GIFT" => p.Gifts, "GUARD" => p.Members, _ => false
        };
        if (!allowed) return "未选";
        if (e.IsAnchor && p.SkipAnchor) return "主播";
        if (!e.Text.EnumerateRunes().Any(Rune.IsLetterOrDigit)) return "空内容";
        if (new StringInfo(e.Text).LengthInTextElements > p.Length) return "过长";
        if (Unsafe.IsMatch(e.Text) || (p.Names && Unsafe.IsMatch(e.User))) return "已过滤";
        foreach (var word in p.Block.Split([',','，',';','；','、','\n'], StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            var needle = Clean(word, 256);
            if (needle.Length > 0 && (e.Text.Contains(needle, StringComparison.OrdinalIgnoreCase)
                || e.User.Contains(needle, StringComparison.OrdinalIgnoreCase))) return "已屏蔽";
        }
        return null;
    }

    private static string Say(Incoming e, Preferences p)
    {
        var name = p.Names ? string.Concat(e.User.EnumerateRunes().Take(16).Select(c => c.ToString())) : "";
        return e.Kind switch
        {
            "SUPER_CHAT" => "醒目留言，" + (name.Length == 0 ? "" : name + "说，") + e.Text,
            "GIFT" or "GUARD" => "感谢" + (name.Length == 0 ? "观众" : name) + "，" + e.Text,
            _ => (name.Length == 0 ? "" : name + "说，") + e.Text
        };
    }

    // Only deduplicate reliable identifiers. Never merge two viewers saying the same thing.
    public void Receive(Incoming raw, Preferences p, bool armed, long now)
    {
        var e = raw with { Text = Clean(raw.Text, 1024), User = Clean(raw.User, 128) };
        if (e.Id.Length > 0)
        {
            if (_seen.Count >= 2048)
                foreach (var pair in _seen.OrderBy(k => k.Value).Take(256).ToArray()) _seen.Remove(pair.Key);
            var key = (e.Room, e.Kind == "SUPER_CHAT_DEL" ? "SUPER_CHAT" : e.Kind, e.Id, e.Simulated);
            if (e.Kind == "SUPER_CHAT_DEL")
            {
                _seen[key] = now;
                bool Match(ReadingLine l) => l.Source.Room == e.Room && l.Source.Kind == "SUPER_CHAT" &&
                    l.Source.Id == e.Id && l.Source.Simulated == e.Simulated;
                foreach (var l in History.Where(Match)) l.Set("已撤回");
                _pending.RemoveAll(l => Match(l));
                if (Current is { } current && Match(current)) current.Set("已撤回");
                return;
            }
            if (_seen.TryGetValue(key, out long previous) && now - previous < 120000) return;
            _seen[key] = now;
        }
        if (e.Kind == "SUPER_CHAT_DEL") return;
        Received++;
        var reason = Filter(e, p);
        var item = new ReadingLine(e, reason == null ? Say(e, p) : "", now);
        History.Insert(0, item);
        if (History.Count > 80) History.RemoveAt(History.Count - 1);
        if (reason != null || !armed)
        {
            item.Set(reason ?? "未开启");
            return;
        }
        Expire(now);
        var index = _pending.FindIndex(x => item.Priority > x.Priority);
        _pending.Insert(index < 0 ? _pending.Count : index, item);
        Trim(p.Limit);
    }

    public void Trim(int limit)
    {
        while (_pending.Count > limit)
        {
            var low = _pending[^1].Priority;
            int i = _pending.FindIndex(l => l.Priority == low);
            _pending[i].Set("队满");
            _pending.RemoveAt(i);
        }
    }

    private void Expire(long now)
    {
        _pending.RemoveAll(l =>
        {
            if (now - l.Arrived < (l.Priority > 0 ? 60000 : 20000)) return false;
            l.Set("已过期");
            return true;
        });
    }

    public ReadingLine? Take(Preferences p, long now)
    {
        if (Current != null) return null;
        Expire(now);
        while (_pending.Count > 0)
        {
            var item = _pending[0];
            _pending.RemoveAt(0);
            var reason = Filter(item.Source, p);
            if (reason != null) { item.Set(reason); continue; }
            item.Spoken = Say(item.Source, p);
            item.Set("播报中");
            return Current = item;
        }
        return null;
    }

    public void Complete(string state)
    {
        if (Current is not { } current) return;
        if (current.State == "播报中")
        {
            current.Set(state);
            if (state == "已播") Played++;
        }
        Current = null;
    }

    public void ClearPending()
    {
        foreach (var l in _pending) l.Set("已清空");
        _pending.Clear();
    }

    public void Reset()
    {
        Complete("已停止");
        ClearPending();
        History.Clear();
        _seen.Clear();
        Received = Played = 0;
    }
}
