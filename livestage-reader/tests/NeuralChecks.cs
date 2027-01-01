using LiveReader;
using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;

internal static class NeuralChecks
{
    internal static async Task Run(bool shared)
    {
        var engine=new NeuralVoice(shared?null:Path.GetFullPath(".work/neural-assets"));
        using var output=new LocalVoice();
        string folder=Directory.CreateDirectory(".work/voice-samples").FullName;
        try
        {
            var samples=new[]{
                ("Melo","大家好，欢迎来到直播间。这是一条弹幕。"),
                ("Melo-chat","晚上好呀！主播今天几点下播？记得喝口水，休息一下。"),
                ("Melo-mix","这条弹幕是测试，OBS 的声音清楚吗？六六六！")
            };
            var clock=Stopwatch.StartNew();
            engine.Warm();
            foreach(var (name,text) in samples)
            {
                byte[] pcm=await engine.RenderAsync(text,1,CancellationToken.None);
                var ms=clock.ElapsedMilliseconds;
                if(pcm.Length<24000 || pcm.Length%2!=0 || pcm.All(b=>b==0)) throw new Exception("invalid PCM");
                string file=Path.Combine(folder,name+".wav");
                await output.PlayPcmAsync(pcm,"",100,CancellationToken.None,file);
                Console.WriteLine($"{name} {ms}ms -> {pcm.Length/48000.0:F2}s");
                clock.Restart();
            }
            using var cancel=new CancellationTokenSource(35);
            try { await engine.RenderAsync(samples[1].Item2,0,cancel.Token);throw new Exception("expected cancellation"); }
            catch(OperationCanceledException) {}
            var next=await engine.RenderAsync("收到",0,CancellationToken.None);
            if(next.Length<5000) throw new Exception("recovery");
            Console.WriteLine("Offline voice worker cancelled and restarted successfully.");
        }
        finally {engine.Release();}
    }
}
