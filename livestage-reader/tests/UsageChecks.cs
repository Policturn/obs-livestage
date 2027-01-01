using System.IO;
using LiveReader;

internal static class UsageChecks
{
    static void Expect(bool condition, string name)
    {
        if (!condition) throw new Exception("Usage: " + name);
    }

    static void Totals(UsageTotals t, string name, long played = 0, long letters = 0,
        long cloudCount = 0, long units = 0, decimal cost = 0m, long uncertain = 0)
    {
        var actual = (t.Played, t.Letters, t.CloudCount, t.Units, t.Cost, t.Uncertain);
        var expected = (played, letters, cloudCount, units, cost, uncertain);
        Expect(actual == expected, $"{name} expected {expected}, got {actual}");
    }

    static void Play(UsageBook book, string kind, string text, bool cloud)
    {
        var entry = book.Begin(kind, text, cloud);
        if (cloud) book.Synthesized(entry);
        book.Finish(entry, true);
    }

    static void Groups()
    {
        var book = new UsageBook(null);
        Expect(book.Current.Price == 1.5m && book.History.Count == 0, "initial state");
        Play(book, "DM", "好🙂", false);
        Totals(book.Current.Chat, "local chat", 1, 2);
        Play(book, "SUPER_CHAT", "𠮷，A😀", true);
        Play(book, "GIFT", "礼物", false);
        Play(book, "GUARD", "舰", true);
        Play(book, "PREVIEW", "!", true);
        Totals(book.Current.Chat, "chat and paid chat", 2, 6, 1, 5, 0.00075m);
        Totals(book.Current.Interaction, "gift and guard", 2, 3, 1, 2, 0.00030m);
        Totals(book.Current.Preview, "preview", 1, 1, 1, 1, 0.00015m);
        Expect(book.Current.Cost == 0.00120m, "sum without rounding short phrases");
    }

    static void Interruptions()
    {
        var book = new UsageBook(null);
        book.Finish(book.Begin("DM", "本地取消", false), false);
        book.Finish(book.Begin("DM", "请求被拒", true), false);
        Totals(book.Current.Chat, "no synthesized audio");
        book.Finish(book.Begin("DM", "网络超时", true), false, uncertain: true);
        Totals(book.Current.Chat, "unknown billing outcome", uncertain: 1);

        var entry = book.Begin("DM", "好", true);
        Expect(!book.NewSession(), "session locked during synthesis");
        Expect(!book.SetPrice(3m), "price locked during synthesis");
        book.Synthesized(entry);
        Expect(!book.NewSession() && !book.SetPrice(3m), "locked during playback");
        book.Finish(entry, false);
        Totals(book.Current.Chat, "billed but interrupted", 0, 0, 1, 2, 0.00030m, 1);
        Expect(book.Current.Price == 1.5m && book.History.Count == 0, "failed changes had no effect");
    }

    static void Persistence()
    {
        string dir = Directory.CreateTempSubdirectory("livestage-reader-usage-").FullName;
        try
        {
            const string marker = "PrivateChatText";
            void CheckPrivacy()
            {
                foreach (string path in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories))
                    Expect(!File.ReadAllText(path).Contains(marker, StringComparison.Ordinal), "stored message text");
            }

            var book = new UsageBook(dir);
            var entry = book.Begin("DM", marker, true);
            CheckPrivacy();
            book.Synthesized(entry);
            book.Finish(entry, true);
            Expect(book.SetPrice(2m), "change price");
            Play(book, "DM", "猫", true);
            decimal mixedCost = marker.Length * 0.00015m + 2 * 0.00020m;
            book = new UsageBook(dir);
            Totals(book.Current.Chat, "restored mixed prices", 2, marker.Length + 1, 2, marker.Length + 2, mixedCost);
            Expect(book.Current.Price == 2m && book.Current.Cost == mixedCost, "restored current price");
            Expect(book.NewSession(), "archive first session");
            Totals(book.Current.Chat, "reset chat");
            Expect(book.Current.Price == 2m && book.Current.Cost == 0m, "carry price into new session");
            Play(book, "GIFT", "花", true);
            Expect(book.NewSession(), "archive second session");
            Play(book, "PREVIEW", "A", false);

            book = new UsageBook(dir);
            Expect(book.History.Count == 2 && book.History[1].Cost == mixedCost, "archived sessions");
            Totals(book.History[0].Interaction, "latest archived first", 1, 1, 1, 2, 0.00040m);
            Totals(book.History[1].Chat, "preserved original costs", 2, marker.Length + 1, 2, marker.Length + 2, mixedCost);
            Totals(book.Current.Interaction, "reset interactions");
            Totals(book.Current.Preview, "restored active preview", 1, 1);
            CheckPrivacy();
        }
        finally { Directory.Delete(dir, true); }
    }

    static void Streaming()
    {
        var book = new UsageBook(null);
        long boundary = DateTimeOffset.Now.ToUnixTimeMilliseconds()-1000;
        book.StreamStarted(boundary);
        Expect(book.History.Count==0, "no empty archives");
        var entry = book.Begin("DM","开播前",true);
        book.Current.Started = DateTimeOffset.FromUnixTimeMilliseconds(boundary-1000);
        book.StreamStarted(boundary);
        book.Synthesized(entry);
        Expect(book.History.Count==0, "no split inside one phrase");
        book.Finish(entry,true);
        Expect(book.History.Count==1 && !book.Current.HasUsage, "split after pending play");
        Totals(book.History[0].Chat, "previous session cost",1,3,1,6,0.0009m);
        Play(book,"DM","直播中",true);
        book.StreamStarted(boundary);
        Expect(book.History.Count==1 && book.Current.HasUsage, "keep same stream across reader restarts");
        book.Current.Started = DateTimeOffset.FromUnixTimeMilliseconds(boundary-10);
        book.StreamStarted(boundary);
        Expect(book.History.Count==2 && !book.Current.HasUsage, "split immediately when idle");
    }

    internal static void Run()
    {
        Groups();
        Interruptions();
        Persistence();
        Streaming();
        Console.WriteLine("费用分组、取消、改价、场次和本地存储检查通过");
    }
}
