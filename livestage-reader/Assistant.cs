using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Threading;

namespace LiveReader;

public partial class MainWindow
{
    internal StudioShell? Assistant {get; private set;}
    private bool panelSynced, refreshingPanel;
    private int requestSeq;
    private readonly Dictionary<int,TaskCompletionSource<JsonElement>> requests = new();
    private readonly DispatcherTimer panelTimer = new(){Interval=TimeSpan.FromSeconds(2)};

    internal void AttachAssistant()
    {
        if(Assistant!=null) return;
        online=true;
        Title="Livestage  ·  直播助手";
        Width=1160; Height=796; MinWidth=1030; MinHeight=650;
        ShowActivated=false;
        ReaderBody.Margin=new Thickness(0);
        ReaderHeader.Visibility=InputCard.Visibility=Visibility.Collapsed;
        ReaderBody.RowDefinitions[0].Height=new GridLength(0);
        Surface.Children.Remove(ReaderBody);
        var shell=Assistant=new StudioShell();
        Surface.Children.Add(shell);
        shell.ReaderSlot.Content=ReaderBody;
        shell.Follow.IsChecked=prefs.ShowWithObs;
        shell.Follow.Click+=(_,_)=>{ prefs.ShowWithObs=shell.Follow.IsChecked==true; Save(); };
        shell.Pin.Click+=(_,_)=>Topmost=shell.Pin.IsChecked==true;
        shell.Invocation=PanelCall;
        shell.Inputs.KeyAvailable=()=>HasKey;
        shell.Inputs.StoreSharedKey=key=>{
            if(inspecting || closing) throw new InvalidOperationException("预览模式下不能修改密钥。");
            if(Cloud && (armed || playing!=null)) throw new InvalidOperationException("请先停止海星播报或试听。");
            if(key==null) VoiceKey.Clear(); else VoiceKey.Set(key);
            notice=null;
            Draw();
        };
        shell.Billing.Click+=ShowUsage;
        shell.Details.Click+=ShowUsage;
        shell.Speak.Click+=(_,_)=>{if(Toggle.IsEnabled) ToggleClick(Toggle,new RoutedEventArgs());};
        shell.TryVoice.Click+=(_,_)=>{if(Preview.IsEnabled) PreviewClick(Preview,new RoutedEventArgs());};
        shell.UseMelo.Click+=(_,_)=>{
            int i=Array.IndexOf(voiceNames,NeuralVoice.Id);
            if(i>=0 && !armed && playing==null) Voices.SelectedIndex=i;
        };
        shell.SkipOne.Click+=(_,_)=>{ if(Skip.IsEnabled) CancelCurrent("已跳过"); };
        panelTimer.Tick+=(_,_)=>_=RefreshPanel();
        void VisibilityChanged()
        {
            panelTimer.IsEnabled=!closing && IsVisible && WindowState!=WindowState.Minimized;
            if(panelTimer.IsEnabled) _=RefreshPanel();
            Report();
        }
        IsVisibleChanged+=(_,_)=>VisibilityChanged();
        StateChanged+=(_,_)=>VisibilityChanged();
        Draw();
    }

    private void OpenAssistant(int page,bool activate)
    {
        Assistant?.Navigate(page);
        if(!IsVisible) Show();
        if(WindowState==WindowState.Minimized) WindowState=WindowState.Normal;
        if(activate) Activate();
    }

    private void UpdateAssistant()
    {
        var shell=Assistant;
        if(shell==null) return;
        shell.Engine.Text=Voices.SelectedItem as string ?? "请先选择音色";
        shell.ReaderState.Text=rendering ? "正在合成" : PlayHeading.Text;
        shell.Speak.Content=ToggleLabel.Text;
        shell.Speak.IsEnabled=Toggle.IsEnabled;
        shell.Speak.Background=Toggle.Background;
        shell.TryVoice.Content=Preview.Content;
        shell.TryVoice.IsEnabled=Preview.IsEnabled;
        shell.SkipOne.IsEnabled=Skip.IsEnabled;
        shell.UseMelo.Visibility=voiceNames.Contains(NeuralVoice.Id) && prefs.Voice!=NeuralVoice.Id
            && !armed && playing==null ? Visibility.Visible:Visibility.Collapsed;
        shell.ReaderNote.Text=notice ?? (Cloud && !HasKey ? "请在数据接入中设置 DeepSeek 密钥。" :
            !Toggle.IsEnabled && !armed && playing==null ? "请检查输出设备、音量和音色。" :
            (Cloud ? "在线按字计费" : "本机离线 · 免费") + (armed ? $"    等待 {queue.Pending} 条" : ""));
        shell.ChatCount.Text=PlayedTotal.Text;
        shell.Spoken.Text=LetterTotal.Text;
        shell.Cost.Text=CostTotal.Text;
    }

    private async Task RefreshPanel()
    {
        if(refreshingPanel || closing || reply==null) return;
        refreshingPanel=true;
        try { await PanelCall("snapshot",new{}); }
        catch(Exception ex) { if(!closing) Assistant?.Notify(ex.Message,true); }
        finally { refreshingPanel=false; }
    }

    private async Task<JsonElement> PanelCall(string op,object args)
    {
        if(closing || reply==null || requests.Count>=8) throw new InvalidOperationException("OBS 暂时无法响应，请稍后重试。");
        int seq=++requestSeq;
        var tcs=new TaskCompletionSource<JsonElement>(TaskCreationOptions.RunContinuationsAsynchronously);
        requests[seq]=tcs;
        try
        {
            reply.WriteLine(JsonSerializer.Serialize(new {panelOp=op,seq,args}));
            var result=await tcs.Task.WaitAsync(TimeSpan.FromSeconds(6));
            if(op!="audio.list")
            {
                Assistant!.Apply(result);
                if(!panelSynced) {panelSynced=true; Report();}
            }
            return result;
        }
        catch(TimeoutException) { throw new InvalidOperationException("OBS 响应超时，请先核对操作结果。"); }
        catch(IOException) { throw new InvalidOperationException("已断开与 OBS 的连接。"); }
        finally { requests.Remove(seq); }
    }

    private void PanelResult(JsonElement response)
    {
        if(!response.TryGetProperty("seq",out var index) || !index.TryGetInt32(out int seq) ||
           !requests.TryGetValue(seq,out var pending)) return;
        if(response.TryGetProperty("data",out var data)) pending.TrySetResult(data);
        else pending.TrySetException(new InvalidOperationException(InputPackets.Value(response,"failure")));
    }

    private void StopPanel()
    {
        panelTimer.Stop();
        foreach(var tcs in requests.Values)
            tcs.TrySetException(new InvalidOperationException("OBS 已退出。"));
    }
}
