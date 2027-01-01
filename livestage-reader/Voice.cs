using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace LiveReader;

// SAPI5 automation. Only managed data crosses apartments. The player owns one STA and
// finishes purging a cancelled utterance before starting the next one.
internal sealed class LocalVoice : IDisposable
{
    private const int SpeakAsyncFlag = 1; // SVSFlagsAsync
    private const int AsyncPlainText = SpeakAsyncFlag | 16; // SVSFIsNotXML
    private const int PcmFormat = 26; // SAFT24kHz16BitMono
    private const int Purge = 2;
    private const int CreateForWrite = 3;
    private readonly CancellationTokenSource stopping = new();
    private readonly BlockingCollection<Request> pending = new();
    private readonly Thread worker;
    private readonly object gate = new();
    private bool disposed;

    private sealed record Request(string Text, string Voice, string Output, int Rate, int Volume,
        CancellationToken Token, string? WavPath, TaskCompletionSource Completion, byte[]? Pcm);

    public LocalVoice()
    {
        worker = new Thread(Run) { IsBackground = true, Name = "Livestage SAPI" };
        worker.SetApartmentState(ApartmentState.STA);
        worker.Start();
    }

    public static IReadOnlyList<string> Voices() => Names(false);
    public static IReadOnlyList<string> Outputs() => Names(true);

    private static string[] Names(bool output)
    {
        try
        {
            using var objects = new ComScope();
            var speaker = objects.Create("SAPI.SpVoice");
            return Choices(objects, speaker, output).Select(x => x.Name).ToArray();
        }
        catch (Exception ex)
        {
            throw new InvalidOperationException(output ? "无法列出 Windows 播放设备。" : "无法列出 Windows 本地语音。", ex);
        }
    }

    private sealed record Choice(string Name, string Id, int Order, object Token, string? Model = null);

    private static List<Choice> Choices(ComScope objects, object speaker, bool output, string? requestedVoice = null)
    {
        dynamic voice = speaker;
        dynamic tokens = objects.Keep(output ? voice.GetAudioOutputs("", "") : voice.GetVoices("", ""));
        var result = new List<Choice>();
        int count = tokens.Count;
        for (int i = 0; i < count; ++i)
        {
            dynamic token = objects.Keep(tokens.Item(i));
            string id = token.Id;
            string name = token.GetDescription(0);
            if (string.IsNullOrWhiteSpace(name)) continue;
            string key = id + " " + name;
            int order = output ? 0 :
                key.Contains("HuiHui", StringComparison.OrdinalIgnoreCase) || key.Contains("慧慧") ? 0 :
                key.Contains("zh-", StringComparison.OrdinalIgnoreCase) || key.Contains("中文") ? 1 : 2;
            result.Add(new Choice(name, id, order, (object)token));
        }

        // Two identical headsets can have the same display name. Don't silently
        // redirect speech to whichever device Windows happens to list first.
        var duplicates = result.GroupBy(x => x.Name).Where(g => g.Count() > 1).Select(g => g.Key).ToHashSet();
        for (int i = 0; i < result.Count; ++i)
        {
            var entry = result[i];
            if (!duplicates.Contains(entry.Name)) continue;
            string suffix = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(entry.Id)), 0, 4);
            result[i] = entry with { Name = $"{entry.Name} · {suffix}" };
        }
        // Keep the default and existing SAPI selections independent of OneCore.
        if (!output && (requestedVoice == null || !result.Any(x => requestedVoice == "" || x.Name == requestedVoice)))
            AddMandarinVoices(objects, result);
        return result.OrderBy(x => x.Order).ToList();
    }

    private const string OneCore = @"HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Speech_OneCore\Voices";

    private static void AddMandarinVoices(ComScope objects, List<Choice> result)
    {
        dynamic tokens;
        int count;
        try
        {
            dynamic category = objects.Create("SAPI.SpObjectTokenCategory");
            category.SetId(OneCore, false); // Open only. Never register voices or modify Windows settings.
            tokens = objects.Keep(category.EnumerateTokens("Language=804", ""));
            count = tokens.Count;
        }
        catch (COMException) { return; }

        string folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows),
            @"Speech_OneCore\Engines\TTS\zh-CN");
        for (int i = 0; i < count; i++)
        {
            try
            {
                dynamic token = objects.Keep(tokens.Item(i));
                string id = token.Id;
                string? speaker = Path.GetFileName(id) switch
                {
                    "MSTTS_V110_zhCN_KangkangM" => "Kangkang",
                    "MSTTS_V110_zhCN_YaoyaoM" => "Yaoyao",
                    "MSTTS_V110_zhCN_HuihuiM" when result.All(x => x.Order != 0) => "Huihui",
                    _ => null
                };
                if (speaker == null) continue;
                string name = token.GetDescription(0);
                if (string.IsNullOrWhiteSpace(name) || result.Any(x => x.Name == name)) continue;
                string model = Path.Combine(folder, "M2052" + speaker);
                if (!File.Exists(model + ".apm") || !File.Exists(model + ".ini")) continue;
                dynamic data = objects.Keep(token.DataKey);
                string registered = data.GetStringValue("VoicePath");
                if (!string.Equals(registered, model, StringComparison.OrdinalIgnoreCase))
                {
                    // Some Windows installations point both Kangkang and Yaoyao at Yaoyao.
                    // Overlay only this known alias on a new, in-memory SAPI token.
                    if (speaker != "Kangkang" || !string.Equals(registered, Path.Combine(folder, "M2052Yaoyao"),
                            StringComparison.OrdinalIgnoreCase)) continue;
                    var corrected = objects.Create("SAPI.SpObjectToken");
                    ((ISpObjectTokenInit)corrected).InitFromDataKey(OneCore, id, new ModelKey((ISpDataKey)token, model));
                    token = corrected;
                }
                result.Add(new Choice(name, id, speaker == "Huihui" ? 0 : 1, (object)token, model));
            }
            catch (Exception ex) when (ex is COMException or InvalidCastException)
            {
                // An incomplete optional voice must not prevent other voices from loading.
            }
        }
    }

    // sapi.h: ISpObjectTokenInit adds InitFromDataKey after the 12 ISpDataKey and
    // 10 ISpObjectToken slots. Retain the original token's attributes and engine.
    [ComImport, Guid("B8AAB0CF-346F-49D8-9499-C8B03F161D51"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface ISpObjectTokenInit
    {
        void _VtblGap1_22();
        void InitFromDataKey([MarshalAs(UnmanagedType.LPWStr)] string category,
            [MarshalAs(UnmanagedType.LPWStr)] string id, ISpDataKey data);
    }

    [ComImport, Guid("14056581-E16C-11D2-BB90-00C04F8EE6C0"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface ISpDataKey
    {
        [PreserveSig] int SetData(IntPtr name, uint size, IntPtr data);
        [PreserveSig] int GetData(IntPtr name, IntPtr size, IntPtr data);
        [PreserveSig] int SetStringValue(IntPtr name, IntPtr value);
        [PreserveSig] int GetStringValue([MarshalAs(UnmanagedType.LPWStr)] string? name,
            [MarshalAs(UnmanagedType.LPWStr)] out string? value);
        [PreserveSig] int SetDWORD(IntPtr name, uint value);
        [PreserveSig] int GetDWORD(IntPtr name, IntPtr value);
        [PreserveSig] int OpenKey(IntPtr name, IntPtr key);
        [PreserveSig] int CreateKey(IntPtr name, IntPtr key);
        [PreserveSig] int DeleteKey(IntPtr name);
        [PreserveSig] int DeleteValue(IntPtr name);
        [PreserveSig] int EnumKeys(uint index, IntPtr name);
        [PreserveSig] int EnumValues(uint index, IntPtr name);
    }

    [ComVisible(true), ClassInterface(ClassInterfaceType.None)]
    private sealed class ModelKey(ISpDataKey original, string model) : ISpDataKey
    {
        private const int AccessDenied = unchecked((int)0x80070005);
        public int SetData(IntPtr name, uint size, IntPtr data) => AccessDenied;
        public int GetData(IntPtr name, IntPtr size, IntPtr data) => original.GetData(name, size, data);
        public int SetStringValue(IntPtr name, IntPtr value) => AccessDenied;
        public int GetStringValue(string? name, out string? value)
        {
            if (!string.Equals(name, "VoicePath", StringComparison.OrdinalIgnoreCase))
                return original.GetStringValue(name, out value);
            value = model;
            return 0;
        }
        public int SetDWORD(IntPtr name, uint value) => AccessDenied;
        public int GetDWORD(IntPtr name, IntPtr value) => original.GetDWORD(name, value);
        public int OpenKey(IntPtr name, IntPtr key) => original.OpenKey(name, key);
        public int CreateKey(IntPtr name, IntPtr key) => AccessDenied;
        public int DeleteKey(IntPtr name) => AccessDenied;
        public int DeleteValue(IntPtr name) => AccessDenied;
        public int EnumKeys(uint index, IntPtr name) => original.EnumKeys(index, name);
        public int EnumValues(uint index, IntPtr name) => original.EnumValues(index, name);
    }

    public Task SpeakAsync(string text, string voice, string output, int rate, int volume,
        CancellationToken ct, string? wavPath = null)
    {
        if (ct.IsCancellationRequested) return Task.FromCanceled(ct);
        if (string.IsNullOrWhiteSpace(text)) return Task.CompletedTask;
        return Enqueue(text, voice, output, rate, volume, ct, wavPath, null);
    }

    public Task PlayPcmAsync(byte[] pcm, string output, int volume, CancellationToken ct, string? wavPath = null)
    {
        if (ct.IsCancellationRequested) return Task.FromCanceled(ct);
        ArgumentNullException.ThrowIfNull(pcm);
        if (pcm.Length == 0 || pcm.Length % sizeof(short) != 0)
            throw new ArgumentException("需要完整的 24 kHz 单声道 16 位 PCM 数据。", nameof(pcm));
        // Take ownership of a copy so the caller can reuse the original buffer immediately.
        return Enqueue("", "", output, 0, volume, ct, wavPath, (byte[])pcm.Clone());
    }

    private Task Enqueue(string text, string voice, string output, int rate, int volume,
        CancellationToken ct, string? wavPath, byte[]? pcm)
    {
        var completion = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (gate)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            pending.Add(new Request(text, voice, output, Math.Clamp(rate, -10, 10), Math.Clamp(volume, 0, 100),
                ct, wavPath, completion, pcm));
        }
        return completion.Task;
    }

    private void Run()
    {
        try
        {
            foreach (var request in pending.GetConsumingEnumerable())
            {
                using var linked = CancellationTokenSource.CreateLinkedTokenSource(request.Token, stopping.Token);
                try
                {
                    linked.Token.ThrowIfCancellationRequested();
                    Play(request, linked.Token);
                    request.Completion.TrySetResult();
                }
                catch (OperationCanceledException) when (linked.IsCancellationRequested)
                {
                    request.Completion.TrySetCanceled(linked.Token);
                }
                catch (Exception ex)
                {
                    var error = request.WavPath != null ? "本地语音写入 WAV 失败。" : "本地播报失败，请检查音色和播放设备。";
                    request.Completion.TrySetException(ex as InvalidOperationException ?? new InvalidOperationException(error, ex));
                }
            }
        }
        finally
        {
            pending.Dispose();
            stopping.Dispose();
        }
    }

    private static void Play(Request request, CancellationToken ct)
    {
        if (request.Pcm is { } pcm)
        {
            // SpeakStream may ignore SpVoice.Volume. Apply gain exactly once, including WAV export.
            if (request.Volume != 100)
            {
                for (int i = 0; i < pcm.Length; i += sizeof(short))
                {
                    if ((i & 0xffff) == 0) ct.ThrowIfCancellationRequested();
                    var sample = pcm.AsSpan(i, sizeof(short));
                    int value = BinaryPrimitives.ReadInt16LittleEndian(sample);
                    BinaryPrimitives.WriteInt16LittleEndian(sample, (short)(value * request.Volume / 100));
                }
            }
        }

        using var objects = new ComScope();
        var instance = objects.Create("SAPI.SpVoice");
        dynamic speaker = instance;
        if (request.Pcm != null)
        {
            dynamic stream = objects.Create("SAPI.SpMemoryStream");
            dynamic format = objects.Create("SAPI.SpAudioFormat");
            format.Type = PcmFormat;
            stream.Format = format;
            stream.SetData((object)request.Pcm);
            stream.Seek(0, 0);
            speaker.Volume = (short)100;
            if (request.WavPath != null)
            {
                // Exercise the real SAPI PCM path in the silent test, routing it exclusively to disk.
                dynamic file = objects.Create("SAPI.SpFileStream");
                file.Format = format;
                file.Open(LocalPath(request.WavPath), CreateForWrite, false);
                try
                {
                    speaker.AudioOutputStream = file;
                    Speak(instance, "", ct, (object)stream);
                }
                finally { file.Close(); }
                return;
            }
            SelectOutput(objects, instance, request.Output);
            Speak(instance, "", ct, (object)stream);
            return;
        }

        var voices = Choices(objects, instance, false, request.Voice);
        var selected = string.IsNullOrEmpty(request.Voice) ? voices.FirstOrDefault() :
            voices.FirstOrDefault(x => x.Name == request.Voice);
        if (selected == null) throw new InvalidOperationException("所选音色不可用，请检查 Windows 本地语音。");
        speaker.Voice = selected.Token;
        if (selected.Model != null)
        {
            dynamic assigned = objects.Keep(speaker.Voice);
            dynamic data = objects.Keep(assigned.DataKey);
            if (!string.Equals((string)assigned.Id, selected.Id, StringComparison.OrdinalIgnoreCase) ||
                !string.Equals((string)data.GetStringValue("VoicePath"), selected.Model, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("所选普通话音色未能载入，请重新选择。");
        }
        speaker.Rate = request.Rate;
        speaker.Volume = (short)request.Volume;
        ct.ThrowIfCancellationRequested();

        if (request.WavPath != null)
        {
            // Never enter the device path on a failed file open or assignment.
            var path = LocalPath(request.WavPath);
            dynamic file = objects.Create("SAPI.SpFileStream");
            file.Open(path, CreateForWrite, false);
            try
            {
                speaker.AudioOutputStream = file;
                Speak(instance, request.Text, ct);
            }
            finally { file.Close(); }
            return;
        }

        SelectOutput(objects, instance, request.Output);
        Speak(instance, request.Text, ct);
    }

    private static string LocalPath(string wavPath)
    {
        var path = Path.GetFullPath(wavPath);
        if (path.StartsWith(@"\\", StringComparison.Ordinal))
            throw new InvalidOperationException("请指定本地 WAV 文件。");
        return path;
    }


    private static void SelectOutput(ComScope objects, object instance, string output)
    {
        if (!string.IsNullOrEmpty(output))
        {
            dynamic speaker = instance;
            var target = Choices(objects, instance, true).FirstOrDefault(x => x.Name == output);
            if (target == null) throw new InvalidOperationException("所选播放设备已断开，请重新选择。");
            speaker.AudioOutput = target.Token;
            dynamic assigned = objects.Keep(speaker.AudioOutput);
            if (!string.Equals((string)assigned.Id, target.Id, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("未能切换到所选播放设备，已停止播报。");
        }
    }

    private static void Speak(object instance, string text, CancellationToken ct, object? pcmStream = null)
    {
        dynamic speaker = instance;
        ct.ThrowIfCancellationRequested();
        try
        {
            // The text is untrusted live chat. Never let SAPI autodetect XML.
            if (pcmStream == null) speaker.Speak(text, AsyncPlainText);
            else speaker.SpeakStream(pcmStream, SpeakAsyncFlag);
            long deadline = Environment.TickCount64 + 180_000;
            while (!(bool)speaker.WaitUntilDone(20))
            {
                ct.ThrowIfCancellationRequested();
                if (Environment.TickCount64 >= deadline)
                    throw new InvalidOperationException("本地语音合成超时。");
            }
            ct.ThrowIfCancellationRequested();
        }
        catch
        {
            try
            {
                speaker.Speak("", AsyncPlainText | Purge);
                speaker.WaitUntilDone(200);
            }
            catch (COMException) { }
            throw;
        }
    }

    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            stopping.Cancel();
            pending.CompleteAdding();
        }
        worker.Join(1000);
    }

    // Every COM reference is acquired and released on its original thread.
    private sealed class ComScope : IDisposable
    {
        private readonly Stack<object> owned = new();
        public object Keep(object value) { owned.Push(value); return value; }
        public object Create(string name) => Keep(Activator.CreateInstance(Type.GetTypeFromProgID(name, true)!)!);
        public void Dispose()
        {
            while (owned.TryPop(out var item))
                if (Marshal.IsComObject(item)) Marshal.ReleaseComObject(item);
        }
    }
}
