using System.Buffers.Binary;
using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace LiveReader;

// A single, low-priority local synthesizer shared by all rooms. Text is sent only
// over private process pipes, never command-line arguments, HTTP or temporary files.
internal sealed class NeuralVoice
{
    public const string Id = "sherpa:melo-zh-en:v1";
    private static readonly string Shared = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "LivestageReader", "voices", "melo-v1");
    internal static bool Available => Complete(Shared);
    internal static bool Complete(string dir) =>
        new[] { "VoiceWorker.exe", "onnxruntime.dll", "sherpa-onnx-c-api.dll", "melo/model.onnx",
            "melo/lexicon.txt", "melo/tokens.txt", "melo/number.fst", "melo/date.fst" }
            .All(f=>File.Exists(Path.Combine(dir,f)));

    private readonly object gate = new();
    private readonly string directory;
    private Process? process;
    private Timer? idle;
    private long generation;

    public NeuralVoice(string? folder=null) { directory=folder??Shared; }

    private Process Connect()
    {
        lock(gate)
        {
            ++generation;
            idle?.Dispose(); idle=null;
            if(process is {HasExited:false}) return process;
            process?.Dispose(); process=null;
            if(!Complete(directory)) throw new VoiceProblem("Melo 语音包不完整，请重新安装本地声音或选择其他音色。");
            var info=new ProcessStartInfo(Path.Combine(directory,"VoiceWorker.exe"))
            {
                UseShellExecute=false, CreateNoWindow=true, WorkingDirectory=directory,
                RedirectStandardInput=true, RedirectStandardOutput=true, RedirectStandardError=true
            };
            info.ArgumentList.Add("melo");
            info.Environment["OMP_NUM_THREADS"]="2";
            info.Environment["OMP_WAIT_POLICY"]="PASSIVE";
            var child=Process.Start(info) ?? throw new IOException();
            process=child;
            child.BeginErrorReadLine(); // drain without logging native diagnostics or text
            try { child.PriorityClass=ProcessPriorityClass.BelowNormal; } catch {}
            return child;
        }
    }

    public void Release() { lock(gate) Stop(); }
    // Process creation is quick. Loading ONNX takes place inside the worker,
    // without blocking the window or synthesizing a billable/sample phrase.
    public void Warm()
    {
        lock(gate)
        {
            try { Connect(); ScheduleRelease(); }
            catch { Stop(); }
        }
    }
    private void ScheduleRelease()
    {
        long epoch=generation;
        idle=new Timer(_=>{ lock(gate) if(generation==epoch) Stop(); },null,90000,Timeout.Infinite);
    }
    private void Stop()
    {
        ++generation;
        idle?.Dispose(); idle=null;
        var child=process; process=null;
        if(child==null) return;
        try { if(!child.HasExited) child.Kill(); } catch {}
        child.Dispose();
    }

    public async Task<byte[]> RenderAsync(string text, int rate, CancellationToken ct)
    {
        ct.ThrowIfCancellationRequested();
        using var timeout=CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeout.CancelAfter(TimeSpan.FromSeconds(Math.Clamp(10+text.Length/7,16,48)));
        try
        {
            var child=Connect();
            var token=timeout.Token;
            using var interrupt=token.Register(()=>{
                lock(gate) if(process==child) { try { child.Kill(); } catch {} }
            });
            var message=JsonSerializer.SerializeToUtf8Bytes(new{text,rate});
            var input=child.StandardInput.BaseStream;
            await input.WriteAsync(message,token).ConfigureAwait(false);
            await input.WriteAsync(new byte[]{10},token).ConfigureAwait(false);
            await input.FlushAsync(token).ConfigureAwait(false);
            var output=child.StandardOutput.BaseStream;
            var size=new byte[4];
            await output.ReadExactlyAsync(size,token).ConfigureAwait(false);
            int n=BinaryPrimitives.ReadInt32LittleEndian(size);
            if(n<0 || n>48000*90 || n%2!=0) throw new InvalidDataException();
            var pcm=new byte[n];
            await output.ReadExactlyAsync(pcm,token).ConfigureAwait(false);
            token.ThrowIfCancellationRequested();
            lock(gate)
            {
                if(process==child)
                {
                    ScheduleRelease();
                }
            }
            if(n==0) throw new VoiceProblem("这句没有可朗读的文字，已跳过。",true);
            return pcm;
        }
        catch(VoiceProblem) { throw; }
        catch
        {
            Release();
            ct.ThrowIfCancellationRequested();
            throw new VoiceProblem(timeout.IsCancellationRequested ? "本机合成超时，已停止播报。请缩短弹幕或切换音色。" :
                "本机语音启动或合成失败，已停播。请检查语音包后重新试听。");
        }
    }
}
