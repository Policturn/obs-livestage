using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using LiveReader;

// Opt-in integration check for a Windows installation with all three Mandarin voices.
internal static class VoiceChecks
{
    internal static void Run(bool samples = false)
    {
        string[] expected =
        [
            "Microsoft Huihui Desktop - Chinese (Simplified)",
            "Microsoft Kangkang - Chinese (Simplified, PRC)",
            "Microsoft Yaoyao - Chinese (Simplified, PRC)"
        ];
        var names = LocalVoice.Voices();
        if (names.FirstOrDefault() != expected[0] || expected.Any(name => names.Count(n => n == name) != 1))
            throw new Exception("需要 Windows 中文语音慧慧、康康、瑶瑶，默认音色为慧慧。当前列表为 " + string.Join(" / ", names));

        using var speaker = new LocalVoice();
        var hashes = new HashSet<string>();
        foreach (string name in expected)
        {
            var path = Path.Combine(Path.GetTempPath(), Guid.NewGuid() + ".wav");
            try
            {
                var clock = Stopwatch.StartNew();
                speaker.SpeakAsync("大家好，欢迎来到直播间。这是一条弹幕。", name, "", 0, 80,
                    CancellationToken.None, path).WaitAsync(TimeSpan.FromSeconds(15)).GetAwaiter().GetResult();
                clock.Stop();
                var wav = File.ReadAllBytes(path);
                int start = wav.AsSpan().IndexOf("data"u8);
                if (!wav.AsSpan().StartsWith("RIFF"u8) || start < 12 || start + 8 > wav.Length)
                    throw new Exception($"WAV 格式错误 {name}");
                int length = BitConverter.ToInt32(wav, start + 4);
                if (length < 4000 || length > wav.Length - start - 8 ||
                    wav.Skip(start + 8).Take(length).Distinct().Take(32).Count() < 32)
                    throw new Exception($"语音数据为空或异常 {name}");
                // On some Windows builds the two OneCore registrations use the same Yaoyao model.
                var hash = Convert.ToHexString(SHA256.HashData(wav.AsSpan(start + 8, length)));
                if (!hashes.Add(hash)) throw new Exception($"两个音色输出完全相同 {name}");
                if (samples)
                {
                    var directory = Directory.CreateDirectory(Path.Combine(".work","voice-samples"));
                    File.WriteAllBytes(Path.Combine(directory.FullName,name.Split(' ')[1]+".wav"), wav);
                }
                Console.WriteLine($"{name}  {length} bytes  {clock.ElapsedMilliseconds} ms");
            }
            finally { File.Delete(path); }
        }
    }
}
