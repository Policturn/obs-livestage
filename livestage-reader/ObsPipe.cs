using System.IO;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using System.Windows;
using System.Windows.Threading;

namespace LiveReader;

public partial class MainWindow
{
    private readonly bool hosted;
    private StreamWriter? reply;
    private bool dirty;
    private string? pipeError;

    internal void RunHosted()
    {
        InputCard.Visibility=Visibility.Collapsed;
        Status.Text="OBS · 已接入插件事件";
        online=true;
        if (inspecting) Voices.SelectedIndex=0;
        incoming=Channel.CreateBounded<(Incoming,long,long)>(new BoundedChannelOptions(256)
        {
            SingleWriter=true,SingleReader=true,FullMode=BoundedChannelFullMode.DropOldest
        }, _=>Interlocked.Increment(ref dropped));
        reply=new StreamWriter(Console.OpenStandardOutput(),new UTF8Encoding(false)){AutoFlush=true,NewLine="\n"};
        ticker.Tick+=(_,_)=>{if(dirty) FlushState();};
        ticker.Start();
        AttachAssistant();
        Draw();
        FlushState();
        _=Task.Run(Pump);
    }

    private async Task Pump()
    {
        try
        {
            using var reader=new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(false));
            while (await reader.ReadLineAsync() is string line)
            {
                if(line.Length==0 || line.Length>131072) continue;
                using var data=JsonDocument.Parse(line);
                var root=data.RootElement;
                if(InputPackets.Value(root,"op")=="panel.result")
                {
                    var response=root.Clone();
                    await Dispatcher.InvokeAsync(()=>PanelResult(response));
                    continue;
                }
                if(root.TryGetProperty("type",out _))
                {
                    InputPackets.Local(Encoding.UTF8.GetBytes(line), e=>{
                        if(!e.Simulated || inspecting)
                            incoming!.Writer.TryWrite((e,Environment.TickCount64,Interlocked.Read(ref epoch)));
                    });
                    continue;
                }
                string op=InputPackets.Value(root,"op"), value=InputPackets.Value(root,"value");
                if(op=="quit") break;
                await Dispatcher.InvokeAsync(()=>Control(op,value),DispatcherPriority.Normal);
            }
        }
        catch (Exception ex) when(ex is IOException or InvalidOperationException or JsonException or TaskCanceledException) {}
        finally { await Dispatcher.InvokeAsync(EndHosted); }
    }

    private void Control(string command, string value)
    {
        if(closing) return;
        pipeError=null;
        switch(command)
        {
            case "stream":
                if(long.TryParse(value, out var started) && started > 0) usage.StreamStarted(started);
                break;
            case "start":
                if(!armed) ToggleClick(Toggle,new RoutedEventArgs());
                if(!armed) pipeError = Cloud && !HasKey ? "请先设置海星密钥。" : "请检查音色、音量、输出设备及播报规则。";
                break;
            case "stop": Disable();break;
            case "clear": ClearClick(Clear,new RoutedEventArgs());break;
            case "skip": CancelCurrent("已跳过");break;
            case "new": if(!usage.NewSession()) pipeError="请先结束当前朗读，并确认本场已有统计。"; break;
            case "preview":
                if(Preview.IsEnabled) PreviewClick(Preview,new RoutedEventArgs());
                else pipeError="请先停播并检查音色和输出设备。";
                break;
            case "voice":
                int index=Array.IndexOf(voiceNames,value);
                if(index<0) pipeError="找不到所选音色。";
                else if(armed || playing!=null) pipeError="停播后可以切换音色。";
                else { Voices.SelectedIndex=index; Save(); }
                break;
            case "launch":
                if(!inspecting && prefs.ShowWithObs) OpenAssistant(0,false);
                else _=RefreshPanel();
                break;
            case "panel" when !inspecting:
            case "settings" when !inspecting:
                OpenAssistant(command=="settings"?1:0,true);
                break;
            case "usage" when !inspecting: ShowUsage(null,null);break;
        }
        Draw();
        FlushState();
    }

    private void Report() => dirty=true;

    // Never return spoken text, nicknames, links, keys or device names to the OBS process.
    private void FlushState()
    {
        if(closing || reply==null) return;
        dirty=false;
        string? problem=pipeError ?? (usage.Warning.Length>0 ? usage.Warning : notice);
        if (problem==null && Cloud && !HasKey) problem="请在直播助手的数据接入中填写密钥。";
        if (problem==null && (Voices.SelectedIndex<0 || Outputs.SelectedIndex<0 || prefs.Volume==0))
            problem="请检查音色、音量和输出设备。";
        var s=usage.Current;
        try
        {
            reply.WriteLine(JsonSerializer.Serialize(new {
                armed, dryRun=inspecting, playing=playing!=null, previewing, rendering, ready=true,
                panelSynced, watch=IsVisible && WindowState!=WindowState.Minimized && !inspecting,
                voice=prefs.Voice, cloud=Cloud, voices=voiceNames.Select(v=>new {id=v,name=ShortName(v)}),
                pending=queue.Pending, received=queue.Received, dropped, completed=queue.Played,
                played=s.Chat.Played, letters=s.Chat.Letters, units=s.Units, cost=s.Cost, uncertain=s.Uncertain,
                price=s.Price, message=problem??""
            }));
        }
        catch(IOException) { EndHosted(); }
    }

    private async void EndHosted()
    {
        if(closing) return;
        closing=true;
        ticker.Stop();
        StopPanel();
        Disable();
        neural.Release();
        if(saveTimer.IsEnabled) Save();
        details?.Close();
        if(sound!=null) await Task.WhenAny(sound,Task.Delay(500));
        speaker?.Dispose();
        Application.Current.Shutdown();
    }
}
