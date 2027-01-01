using System.IO;
using System.Text;
using LiveReader;

internal static class Checks
{
    static int passed;
    static void Expect(bool condition, string name)
    {
        if (!condition) throw new Exception(name);
        passed++;
    }

    static void QueueTests()
    {
        var p = new Preferences { Limit = 3, Block = "不读，keyword" };
        var q = new ReadingQueue();
        var dm = new Incoming("A","DM","小花","你好");
        void Send(Incoming e) => q.Receive(e,p,true,0);
        q.Receive(dm, p, false, 0);
        Expect(q.Pending == 0 && q.History.Single().State == "未开启", "mute");
        foreach (string text in new [] {"https://abc.cn","ｗｗｗ.site.org","这条不读","keyWord", "🍎",new string('你',70)})
            Send(dm with {Text=text});
        Send(dm with { IsAnchor=true });
        Send(dm with { Kind="GIFT" });
        Expect(q.Pending == 0, "filter");
        Send(dm);
        Send(dm with { User="小鱼" });
        Expect(q.Pending == 2, "same words, different viewers");
        Send(dm with { Id="id" });
        Send(dm with { Id="id" });
        Expect(q.Pending == 3 && q.Received == 12, "identifier");
        var paid = dm with { Kind="SUPER_CHAT", Id="s1" };
        Send(paid);
        Send(paid with { Room="B" });
        Send(paid with { Simulated=true });
        Expect(q.Pending == 3 && q.History.Count(i => i.State=="队满")==3, "priority capacity");
        Send(paid with { Kind="SUPER_CHAT_DEL" });
        Expect(q.Pending == 2 && q.Take(p, 1)?.Source.Room == "B", "per-room removal");
        Send(paid with { Room="B", Kind="SUPER_CHAT_DEL" });
        Expect(q.Current?.State == "已撤回", "stop current");
        q.Complete("已播");
        Expect(q.Played == 0 && q.Take(p, 2)?.Source.Simulated==true, "simulated isolation");
        q.Complete("已播");
        Send(dm);
        Expect(q.Played==1 && q.Take(p, 21000)==null, "expiry");
        Send(dm);
        p.Names=true;
        Expect(q.Take(p, 3)?.Spoken=="小花说，你好", "read options at playback");
        q.Reset();
        for (int i=0;i<1000;i++) Send(dm);
        Expect(q.Pending==3 && q.History.Count==80 && q.Received==1000, "bounded burst");
        q.ClearPending();
        Expect(q.Pending==0, "clear");
        var rows = new List<Incoming>();
        InputPackets.Local("""{"type":"danmaku","test":true,"data":{"cmd":"DM","msg":"忽略"}}"""u8.ToArray(), rows.Add);
        InputPackets.Local("""{"type":"danmaku","provider":{"roomId":"101","simulated":true},"data":{"cmd":"DM","msg":"你好","uname":"小鱼"}}"""u8.ToArray(), rows.Add);
        Expect(rows.Single() == new Incoming("101","DM","小鱼","你好",Simulated:true), "local events");
        foreach (var link in new[] {"http://localhost:18081","ws://127.0.0.1:1234/bridge","https://bad.example/link",
            "http://127.0.0.1:18081/livestage-mock/room/101?Code=A&Mid=202&Timestamp=1&CodeSign=xxx"})
        {
            try { ChatInput.Validate(link); throw new Exception("invalid URL accepted"); }
            catch (ArgumentException) { passed++; }
        }
        Expect(ChatInput.Validate("ws://127.0.0.1:17321/events").Contains("本机"),"local url");
        Expect(ChatInput.Validate("https://blc.huixinghao.cn/room/open-live?Code=A&Mid=202&Timestamp=1&CodeSign=xxx").Contains("直连"),"parse only");
    }

    static async Task Fixture(int port, string tmp)
    {
        if (port < 1024 || port > 65535) throw new Exception();
        string link = $"http://127.0.0.1:{port}/livestage-mock/room/101?Code=DEMO_A&Mid=101&Timestamp=1&CodeSign=fixture-A";
        var p = new Preferences { Gifts=true, Members=true };
        var path = Path.Combine(tmp, "settings.json");
        p.Remember(link);
        p.Save(path);
        Expect(!File.ReadAllText(path).Contains("DEMO_A") && Preferences.Load(path).Recall()==link, "protected settings");
        p.Remember("");
        p.Save(path);
        Expect(Preferences.Load(path).Recall()=="", "forget");
        int online=0;
        var q = new ReadingQueue();
        using var timeout = new CancellationTokenSource(24000);
        var events = new List<Incoming>();
        await ChatInput.RunAsync(link, s => {
            Console.WriteLine(s);
            if (s.StartsWith("已连接")) online++;
        }, x => {
            events.Add(x);
            q.Receive(x,p,true,Environment.TickCount64);
            if (x.Text=="重连成功") timeout.Cancel();
        }, timeout.Token);
        Expect(online==2 && events.Count==26 && events.All(e => e.Room=="101" && e.Simulated),"reconnect and decode");
        Expect(events.GroupBy(e=>e.Kind).Count()==5, "types");
        Expect(q.Pending <= p.Limit && q.History.Count(r=>r.State=="已撤回")==5, "withdrawals");
        string text = events.Last().Text;
        using var speech = new LocalVoice();
        var choices = LocalVoice.Voices();
        Expect(choices.Count>0, "SAPI");
        Console.WriteLine("离线合成 " + choices[0]);
        string wav = Path.Combine(tmp, "synthesis.wav");
        await speech.SpeakAsync(text, choices[0], "", 1, 70, CancellationToken.None, wav).WaitAsync(TimeSpan.FromSeconds(10));
        var bytes=File.ReadAllBytes(wav);
        int start=bytes.AsSpan().IndexOf("data"u8);
        Expect(bytes.Length>4000 && bytes.AsSpan(0,4).SequenceEqual("RIFF"u8) && start>0 && bytes.Skip(start+8).Distinct().Count()>30, "nonempty pcm");
        Console.WriteLine($"WAV {bytes.Length} bytes");
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        try { await speech.SpeakAsync("取消",choices[0],"",1,70,cancelled.Token,wav); throw new Exception("cancel failed"); }
        catch (OperationCanceledException) { passed++; }
    }

    private static async Task ReadOnlyFeed(int port)
    {
        if(port is < 1024 or > 65535) throw new ArgumentOutOfRangeException();
        using var cts = new CancellationTokenSource(6000);
        var rows = new List<Incoming>();
        await ChatInput.RunAsync($"ws://127.0.0.1:{port}/events", _=>{}, row=>{
            rows.Add(row);
            if (row.Room == "202") cts.Cancel();
        }, cts.Token);
        Expect(rows.Count==2 && rows[0].Room=="101" && rows[1].Room=="202" &&
            rows[0].Text=="甲" && rows[1].Text=="乙","loopback subscription");
        Console.WriteLine("本机订阅模拟握手、多房间、测试消息过滤通过");
    }

    [STAThread]
    static void Main(string[] args)
    {
        QueueTests();
        UsageChecks.Run();
        if(args is ["--export-builtins",string templateDir,string output]) {
            ExportChecks.Builtins(templateDir,output); return;
        }
        if(args.Contains("--export")) { ExportChecks.Run(); return; }
        if(args.Contains("--melo")) { NeuralChecks.Run(args.Contains("--shared")).GetAwaiter().GetResult(); return; }
        if(args.Contains("--voices")) { VoiceChecks.Run(args.Contains("--samples")); return; }
        if(args.Contains("--pcm") || args.Contains("--install-stella")) { CloudChecks.Run(args.Contains("--install-stella")).GetAwaiter().GetResult(); return; }
        if (args.Contains("--render")) { Rendering.Capture(null); return; }
        if (args.Contains("--ui")) { Rendering.Capture(int.Parse(args[1])); return; }
        if (args.Contains("--feed")) { ReadOnlyFeed(int.Parse(args[1])).GetAwaiter().GetResult(); return; }
        string tmp = Directory.CreateTempSubdirectory("livestage-reader-").FullName;
        try { if (args.Length>0) Fixture(int.Parse(args[0]),tmp).GetAwaiter().GetResult(); }
        finally { Directory.Delete(tmp,true); }
        Console.WriteLine($"通过 {passed} 项检查");
    }
}
