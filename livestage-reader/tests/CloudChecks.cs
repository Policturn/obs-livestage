using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Text.Json;
using LiveReader;

internal static class CloudChecks
{
    private sealed class Fixture(int code, byte[] audio) : HttpMessageHandler
    {
        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage req, CancellationToken cancel)
        {
            if (req.RequestUri?.AbsoluteUri != "https://api.deepseek.com/v1/tools/tts" ||
                req.Method!=HttpMethod.Post || req.Headers.Authorization?.Parameter!="offline") throw new Exception("endpoint");
            using var doc=JsonDocument.Parse(await req.Content!.ReadAsByteArrayAsync(cancel));
            var json=doc.RootElement;
            if (json.GetProperty("voice_id").GetString()!="stella" || json.GetProperty("format").GetString()!="pcm" ||
                json.GetProperty("text").GetString()!="测试") throw new Exception("request");
            var result=new HttpResponseMessage((HttpStatusCode)code) { Content=new ByteArrayContent(audio) };
            result.Content.Headers.ContentType=new MediaTypeHeaderValue("audio/pcm");
            return result;
        }
    }

    internal static async Task Run(bool configure)
    {
        byte[] bytes;
        if(configure)
        {
            var config=Preferences.Load(Preferences.FileName);
            if(string.IsNullOrEmpty(config.Output) || !LocalVoice.Outputs().Contains(config.Output) ||
                config.Volume==0 || !config.Chat || config.Saved.Length==0 || config.UseLocal) throw new Exception("Check output or current settings.");
            Console.WriteLine("Output available. Enter private input");
            var key=new System.Text.StringBuilder();
            while(key.Length<=224) {
                var stroke=Console.ReadKey(true);
                if(stroke.Key==ConsoleKey.Enter) break;
                key.Append(stroke.KeyChar);
            }
            if(VoiceKey.Present) throw new Exception("Existing key");
            VoiceKey.Set(key.ToString().Trim());
            key.Clear();
            Console.WriteLine("Protected key stored");
            bytes=await Stella.Render("你好，今天的弹幕播报由海星为你朗读。",CancellationToken.None);
        }
        else
        {
            var sample=Enumerable.Range(0,24000).SelectMany(i=>BitConverter.GetBytes((short)(10000*Math.Sin(i*0.14)))).ToArray();
            foreach(int status in new[]{400,401,402,403,429,503,307,200})
            {
                using var http=new HttpClient(new Fixture(status,[1,2,3]));
                try { await Stella.Fetch(http,"offline","测试",CancellationToken.None); throw new Exception("accepted"); }
                catch(VoiceProblem ex) when (ex.Skip==(status==400)) {}
            }
            using var client=new HttpClient(new Fixture(200,sample));
            bytes=await Stella.Fetch(client,"offline","测试",CancellationToken.None);
            if(!sample.SequenceEqual(bytes)) throw new Exception("PCM mismatch");
        }
        string path=Path.Combine(Path.GetTempPath(),Guid.NewGuid()+".wav");
        try
        {
            using var voice=new LocalVoice();
            await voice.PlayPcmAsync(bytes,"",75,CancellationToken.None,path).WaitAsync(TimeSpan.FromSeconds(15));
            var wav=File.ReadAllBytes(path);
            int pos=wav.AsSpan().IndexOf("data"u8);
            int hz=BitConverter.ToInt32(wav,24);
            int count=BitConverter.ToInt32(wav,pos+4);
            Console.WriteLine($"PCM input {bytes.Length} bytes -> SAPI {hz} Hz, {count} bytes");
            if(pos<0 || hz!=24000 || count<bytes.Length*0.95 || count>bytes.Length*1.05 ||
                !wav.Skip(pos+8).Any(b=>b!=0)) throw new Exception("bad stream");
            if(!configure && BitConverter.ToInt16(wav,pos+8+20)!=BitConverter.ToInt16(bytes,20)*75/100)
                throw new Exception("gain");
            Console.WriteLine("PCM + 75% gain + silent SAPI playback confirmed");
        }
        finally { if(File.Exists(path)) File.Delete(path); }
    }
}
