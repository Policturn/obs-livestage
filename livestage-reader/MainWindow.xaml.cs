using System.ComponentModel;
using System.Threading.Channels;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace LiveReader;

public partial class MainWindow : Window
{
    private const string Sample = "你好，这是弹幕播报试听。今天的声音听得清楚吗？";
    private const string DefaultOutput = "系统默认播放设备";
    private readonly Preferences prefs = new();
    private readonly UsageBook usage;
    private UsageWindow? details;
    private readonly ReadingQueue queue = new();
    private readonly LocalVoice? speaker;
    private readonly NeuralVoice neural = new();
    private string[] voiceNames = [];
    private readonly DispatcherTimer ticker = new() { Interval = TimeSpan.FromMilliseconds(90) };
    private readonly DispatcherTimer saveTimer = new() { Interval = TimeSpan.FromMilliseconds(600) };
    private readonly bool inspecting;
    private readonly Func<string, CancellationToken, Task>? testSink;
    private bool initialized, armed, online, closing, stopping, canSave = true;
    private bool previewing;
    private bool ResumePending, rendering;
    private bool Cloud => prefs.Voice == Stella.Id;
    private bool HasKey => inspecting ? hosted : VoiceKey.Present;
    private int dropped;
    private string? notice;
    private CancellationTokenSource? session, playing;
    private Task? running, sound;
    private Channel<(Incoming Event, long Arrived, long Epoch)>? incoming;
    private long epoch;
    private string cancelState = "已跳过";
    private static readonly Brush Muted = ColorBrush("#9BA8BA");
    private static readonly Brush Ok = ColorBrush("#199673");
    private static readonly Brush Alert = ColorBrush("#CD424B");
    private static readonly Brush Warm = ColorBrush("#CD8C24");
    private static readonly Geometry Play = Geometry.Parse("M1,0 L12,6 1,12 Z");
    private static readonly Geometry Stop = Geometry.Parse("M0,0 H12 V12 H0 Z");

    public MainWindow() : this(null) { }
    // UI tests supply an inert sink, skip user preferences and only accept local mock URLs.
    internal MainWindow(Func<string, CancellationToken, Task>? sink, bool obs=false)
    {
        hosted = obs;
        testSink = sink;
        inspecting = sink != null;
        usage = new UsageBook(inspecting ? null : System.IO.Path.GetDirectoryName(Preferences.FileName));
        InitializeComponent();
        if (!inspecting)
        {
            speaker = new LocalVoice();
            try { prefs = Preferences.Load(Preferences.FileName); }
            catch { canSave = false; Warn("设置文件无法读取，本次不覆盖原设置。"); }
        }
        Recent.ItemsSource = queue.History;
        Mode.SelectedIndex = prefs.UseLocal ? 1 : 0;
        Port.Text = prefs.Port.ToString();
        try { if (!hosted) { Link.Password = prefs.Recall(); Remember.IsChecked = Link.Password.Length > 0; } }
        catch { Warn("上次保存的链接无法解密，请重新粘贴。"); }
        try { voiceNames = inspecting ? ["Microsoft Huihui Desktop - Chinese (Simplified)"] : LocalVoice.Voices().ToArray(); }
        catch { Warn("无法列出 Windows 本地语音。"); }
        if (inspecting ? hosted : NeuralVoice.Available) voiceNames = [NeuralVoice.Id, .. voiceNames];
        var localCount = voiceNames.Length;
        voiceNames = [Stella.Id, .. voiceNames];
        Voices.ItemsSource = voiceNames.Select(ShortName).ToArray();
        Voices.SelectedIndex = prefs.Voice == "" ? (localCount > 0 ? 1 : -1) : Array.IndexOf(voiceNames, prefs.Voice);
        if (Voices.SelectedIndex < 0) Warn("找不到原来的音色，请重新选择。");
        SetOutputs(prefs.Output);
        Voices.ToolTip = Voices.SelectedItem;
        Rate.Value = prefs.Rate; Volume.Value = prefs.Volume;
        Chat.IsChecked = prefs.Chat; Paid.IsChecked = prefs.Paid; Gifts.IsChecked = prefs.Gifts;
        Members.IsChecked = prefs.Members; Names.IsChecked = prefs.Names; SkipAnchor.IsChecked = prefs.SkipAnchor;
        Block.Text = prefs.Block;
        LengthBox.ItemsSource = new[]{ 10, 20, 30, 40, 60, 80, 100, 120, 150, prefs.Length }.Distinct().Order().ToArray();
        LimitBox.ItemsSource = new[]{ 1, 2, 3, 4, 5, 6, 8, 10, 15, 20, prefs.Limit }.Distinct().Order().ToArray();
        LengthBox.SelectedItem = prefs.Length; LimitBox.SelectedItem = prefs.Limit;
        initialized = true;
        ReadControls();
        Mode.SelectionChanged += (_,_) => { SetMode(); Changed(); };
        SetMode();
        Remember.Unchecked += (_,_) => Forget();
        Pinned.Click += (_,_) => Topmost = Pinned.IsChecked == true;
        Port.TextChanged += (_,_) => Changed();
        Block.TextChanged += (_,_) => Changed();
        Rate.ValueChanged += (_,_) => Changed();
        Volume.ValueChanged += (_,_) => Changed();
        Outputs.DropDownOpened += (_,_) => SetOutputs(prefs.Output);
        foreach (var box in new[] { Voices, Outputs, LengthBox, LimitBox })
            box.SelectionChanged += (_,_) => Changed();
        foreach (var box in new[] { Chat, Paid, Gifts, Members, Names, SkipAnchor })
            box.Click += (_,_) => Changed();
        PreviewKeyDown += (_,e) => {
            if (e.Key == Key.Escape && (armed || playing != null || ResumePending))
            {
                Disable(); e.Handled = true;
            }
        };
        ticker.Tick += (_,_) => Drain();
        saveTimer.Tick += (_,_) => Save();
        Closing += CloseWindow;
        Draw();
    }

    private static string ShortName(string s) => s switch
    {
        "Microsoft Kangkang - Chinese (Simplified, PRC)" => "康康 · 普通话",
        "Microsoft Yaoyao - Chinese (Simplified, PRC)" => "瑶瑶 · 普通话",
        Stella.Id => "海星 · DeepSeek 女声",
        NeuralVoice.Id => "Melo · 本地高清中文",
        "Microsoft Huihui Desktop - Chinese (Simplified)" => "慧慧 · 普通话",
        "Microsoft Zira Desktop - English (United States)" => "Zira · 美式英语",
        "Microsoft David Desktop - English (United States)" => "David · 美式英语",
        _ => s
    };

    private static Brush ColorBrush(string hex)
    {
        var brush = (SolidColorBrush)new BrushConverter().ConvertFromString(hex)!;
        brush.Freeze();
        return brush;
    }

    private void SetOutputs(string selected)
    {
        var names = new List<string> { DefaultOutput };
        try { if (!inspecting) names.AddRange(LocalVoice.Outputs()); }
        catch { Warn("无法列出播放设备，请检查 Windows 音频设置。"); }
        var ready = initialized;
        initialized = false;
        Outputs.ItemsSource = names;
        Outputs.SelectedIndex = selected == "" ? 0 : names.IndexOf(selected);
        Outputs.ToolTip = Outputs.SelectedItem;
        initialized = ready;
        if (Outputs.SelectedIndex < 0) { Warn("原播放设备已断开，请重新选择输出。"); Disable(); }
        if (ready) Draw();
    }

    private void SetMode()
    {
        ConnectionHint.Foreground = (Brush)FindResource("Sub");
        var local = Mode.SelectedIndex == 1;
        PortRow.Visibility = local ? Visibility.Visible : Visibility.Collapsed;
        Link.Visibility = Remember.Visibility = local ? Visibility.Collapsed : Visibility.Visible;
        Hint.Visibility = local || Link.Password.Length > 0 ? Visibility.Collapsed : Visibility.Visible;
        ConnectionHint.Text = local
            ? "只读订阅本机 Livestage 已接入的所有房间，忽略面板测试和模拟房间。"
            : "直接连接星幻弹幕姬，无需启动 OBS。若插件已连接同一直播间，请改用「本机 Livestage」。";
    }

    private void Warn(string message)
    {
        Footer.Foreground = Alert;
        Footer.Text = message;
    }

    private void Forget()
    {
        if (prefs.Saved == "") return;
        prefs.Remember("");
        Save();
    }

    private void LinkChanged(object sender, RoutedEventArgs e)
    {
        if (!initialized) return;
        Forget();
        SetMode();
    }

    private void ReadControls()
    {
        prefs.UseLocal = Mode.SelectedIndex == 1;
        if (int.TryParse(Port.Text, out int port) && port is >= 1024 and <= 65535) prefs.Port = port;
        if (Voices.SelectedIndex >= 0) prefs.Voice = voiceNames[Voices.SelectedIndex];
        if (Outputs.SelectedItem is string output) prefs.Output = Outputs.SelectedIndex == 0 ? "" : output;
        Voices.ToolTip = prefs.Voice; Outputs.ToolTip = Outputs.SelectedItem;
        prefs.Rate = (int)Rate.Value; prefs.Volume = (int)Volume.Value;
        Speed.Text = prefs.Rate.ToString("+0;-0;0"); Level.Text = prefs.Volume + "%";
        prefs.Names = Names.IsChecked == true; prefs.SkipAnchor = SkipAnchor.IsChecked == true;
        prefs.Chat = Chat.IsChecked == true; prefs.Paid = Paid.IsChecked == true;
        prefs.Gifts = Gifts.IsChecked == true; prefs.Members = Members.IsChecked == true;
        prefs.Block = Block.Text;
        BlockHint.Visibility = prefs.Block.Length > 0 ? Visibility.Collapsed : Visibility.Visible;
        prefs.Length = (int)LengthBox.SelectedItem;
        prefs.Limit = (int)LimitBox.SelectedItem;
    }

    private void Changed()
    {
        if (!initialized) return;
        string before = prefs.Output;
        string oldVoice = prefs.Voice;
        ReadControls();
        if (oldVoice != prefs.Voice)
        {
            if(oldVoice==NeuralVoice.Id) neural.Release();
            KeyPanel.Visibility = !hosted && Cloud && !HasKey ? Visibility.Visible : Visibility.Collapsed;
            KeyInput.Clear();
            notice = null;
        }
        if (before != prefs.Output || oldVoice != prefs.Voice || prefs.Volume == 0) Disable();
        queue.Trim(prefs.Limit);
        Draw();
        if (inspecting) return;
        saveTimer.Stop(); saveTimer.Start();
    }

    private void Save()
    {
        saveTimer.Stop();
        if (inspecting || !canSave) return;
        try { prefs.Save(Preferences.FileName); }
        catch { Warn("设置写入失败，链接的保存或清除可能没有生效。"); }
    }

    private void EditKey(object sender, RoutedEventArgs e)
    {
        if(hosted && Assistant != null)
        {
            Assistant.Navigate(3);
            Assistant.Inputs.FocusVoiceKey();
            return;
        }
        KeyInput.Clear();
        KeyPanel.Visibility = KeyPanel.IsVisible ? Visibility.Collapsed : Visibility.Visible;
        if (KeyPanel.IsVisible) KeyInput.Focus();
        Draw();
    }

    private void UpdateKey(object sender, RoutedEventArgs e)
    {
        if (inspecting || armed || playing != null) return;
        try
        {
            VoiceKey.Set(KeyInput.Password.Trim());
            notice = "已加密保存 DeepSeek 密钥。";
            KeyPanel.Visibility = Visibility.Collapsed;
        }
        catch (VoiceProblem ex) { notice = ex.Message; }
        catch { notice = "密钥保存失败，请检查本地目录权限。"; }
        finally { KeyInput.Clear(); Draw(); }
    }

    private void ClearKey(object sender, RoutedEventArgs e)
    {
        if (inspecting || armed || playing != null) return;
        KeyInput.Clear();
        try { VoiceKey.Clear(); notice = "已清除本机保存的 DeepSeek 密钥。"; }
        catch { notice = "密钥清除失败，请检查本地目录权限。"; }
        Draw();
    }

    // Invoked only for an explicit upgrade hand-off. Normal launches stay disconnected.
    internal void ResumeStella()
    {
        if (inspecting || !canSave || !HasKey || Outputs.SelectedIndex < 0 || prefs.Volume == 0 ||
            (!prefs.UseLocal && Link.Password.Length == 0)) return;
        Voices.SelectedIndex = Array.IndexOf(voiceNames, Stella.Id);
        Save();
        ResumePending = true;
        ConnectClick(Connect, new RoutedEventArgs());
        if (session == null) ResumePending = false;
        Draw();
    }

    private void ConnectClick(object sender, RoutedEventArgs args)
    {
        if (hosted) return;
        if (session != null)
        {
            Disconnect();
            return;
        }
        string input = prefs.UseLocal ? $"ws://127.0.0.1:{Port.Text.Trim()}/events" : Link.Password.Trim();
        if (inspecting && !input.StartsWith("http://127.0.0.1:", StringComparison.Ordinal)) return;
        try
        {
            if (!prefs.UseLocal && input.StartsWith("ws:", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("本机订阅请在左侧选择「本机 Livestage」。");
            ChatInput.Validate(input);
        }
        catch (ArgumentException ex)
        {
            ConnectionHint.Foreground = Alert;
            ConnectionHint.Text = prefs.UseLocal ? "请填写 1024 到 65535 之间的本机端口。" : ex.Message;
            return;
        }
        ConnectionHint.Foreground = (Brush)FindResource("Sub");
        SetMode();
        queue.Reset();
        notice = null;
        dropped = 0;
        session = new();
        incoming = Channel.CreateBounded<(Incoming, long, long)>(new BoundedChannelOptions(256) {
            SingleWriter = true, SingleReader = true, FullMode = BoundedChannelFullMode.DropOldest
        }, _ => Interlocked.Increment(ref dropped));
        running = Listen(input, session, incoming.Writer, prefs.UseLocal);
        ticker.Start();
        Draw();
    }

    private async Task Listen(string input, CancellationTokenSource source, ChannelWriter<(Incoming,long,long)> writer, bool local)
    {
        var token = source.Token;
        bool remembered = false;
        Status.Text = "正在连接";
        string final = "未连接";
        try
        {
            await Task.Run(() => ChatInput.RunAsync(input, state => {
                Dispatcher.InvokeAsync(() => {
                    if (session != source || token.IsCancellationRequested) return;
                    bool ready = state.StartsWith("已连接", StringComparison.Ordinal);
                    if (online && !ready)
                    {
                        Interlocked.Increment(ref epoch);
                        queue.ClearPending();
                        if (!previewing) CancelCurrent("已断开");
                    }
                    online = ready;
                    Status.Text = state;
                    if (ready && ResumePending && Cloud)
                    {
                        ResumePending = false;
                        ToggleClick(Toggle, new RoutedEventArgs());
                    }
                    if (online && !remembered && !local && Remember.IsChecked == true)
                    {
                        remembered = true;
                        try { prefs.Remember(input); Save(); }
                        catch { Warn("无法加密链接，已跳过保存。"); }
                    }
                    Draw();
                });
            }, ev => {
                if (!(local && ev.Simulated))
                    writer.TryWrite((ev, Environment.TickCount64, Interlocked.Read(ref epoch)));
            }, token));
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch { final = "连接失败，请检查输入后重试"; }
        finally
        {
            source.Dispose();
            session = null;
            online = stopping = false;
            incoming = null;
            ticker.Stop();
            Status.Text = final;
            Disable();
        }
    }

    private void Disconnect()
    {
        stopping = true;
        online = false;
        Status.Text = "正在断开";
        Disable();
        ticker.Stop();
        session?.Cancel();
        Draw();
    }

    private void Drain()
    {
        if (incoming == null || !online) return;
        bool changed = false;
        for (int i = 0; i < 64 && incoming.Reader.TryRead(out var item); i++)
        {
            queue.Receive(item.Event, prefs, armed && item.Epoch == epoch, item.Arrived);
            changed = true;
        }
        if (queue.Current?.State == "已撤回") CancelCurrent("已撤回");
        if (changed) Draw();
        Next();
    }

    private void Next()
    {
        if (armed && online && playing == null && !closing && queue.Pending != 0)
        {
            var next = queue.Take(prefs, Environment.TickCount64);
            if (next != null) sound = Read(next.Spoken, false);
            else Draw();
        }
    }

    private async Task Read(string text, bool preview)
    {
        if (playing != null) return;
        bool onlineVoice = Cloud;
        var entry = usage.Begin(preview ? "PREVIEW" : queue.Current!.Source.Kind, text, onlineVoice);
        bool uncertain = false;
        var source = playing = new CancellationTokenSource();
        previewing = preview;
        cancelState = "已跳过";
        notice = null;
        Draw();
        string result = "已播";
        try
        {
            if (testSink != null)
            {
                if (onlineVoice) usage.Synthesized(entry);
                await testSink(text, source.Token);
            }
            else if (onlineVoice)
            {
                rendering = true;
                Draw();
                uncertain = true;
                byte[] pcm = await Stella.Render(text, source.Token);
                usage.Synthesized(entry);
                uncertain = false;
                source.Token.ThrowIfCancellationRequested();
                rendering = false;
                Draw();
                await speaker!.PlayPcmAsync(pcm, prefs.Output, prefs.Volume, source.Token);
            }
            else if (prefs.Voice == NeuralVoice.Id)
            {
                rendering=true;
                Draw();
                var pcm = await neural.RenderAsync(text, prefs.Rate, source.Token);
                source.Token.ThrowIfCancellationRequested();
                rendering=false;
                Draw();
                await speaker!.PlayPcmAsync(pcm, prefs.Output, prefs.Volume, source.Token);
            }
            else await speaker!.SpeakAsync(text, prefs.Voice, prefs.Output, prefs.Rate, prefs.Volume, source.Token);
            if (source.IsCancellationRequested) result = cancelState;
        }
        catch (Exception) when (source.IsCancellationRequested) { result = cancelState; }
        catch (VoiceProblem ex)
        {
            uncertain = ex.Uncertain;
            result = ex.Skip ? "已跳过" : "失败";
            notice = ex.Message;
            if (!ex.Skip) { armed = false; queue.ClearPending(); }
        }
        catch
        {
            result = "失败";
            notice = "播报失败，已停播。请检查音色和输出设备，再点试听。";
            armed = false;
            queue.ClearPending();
        }
        finally
        {
            bool played = result == "已播" && (preview || queue.Current?.State=="播报中");
            usage.Finish(entry, played, uncertain);
            if (!preview) queue.Complete(result);
            playing = null;
            rendering = false;
            source.Dispose();
            previewing = false;
            Draw();
        }
    }

    private void ToggleClick(object sender, RoutedEventArgs e)
    {
        if (armed) { Disable(); return; }
        if (!online || previewing || playing != null || Voices.SelectedIndex < 0 || Outputs.SelectedIndex < 0 ||
            prefs.Volume == 0 || (Cloud && !HasKey)) return;
        if (!prefs.Chat && !prefs.Paid && !prefs.Gifts && !prefs.Members)
        { notice = "请在右侧至少勾选一种要播报的互动。"; Draw(); return; }
        notice = null;
        Interlocked.Increment(ref epoch);
        armed = true;
        if(!inspecting && prefs.Voice==NeuralVoice.Id) neural.Warm();
        Draw();
    }

    private void PreviewClick(object sender, RoutedEventArgs e)
    {
        if (previewing) CancelCurrent("已停止");
        else if (!armed && playing == null) sound = Read(Sample, true);
    }

    private void CancelCurrent(string state)
    {
        cancelState = state;
        playing?.Cancel();
    }

    private void SkipClick(object sender, RoutedEventArgs e) => CancelCurrent("已跳过");
    private void ClearClick(object sender, RoutedEventArgs e)
    {
        Interlocked.Increment(ref epoch);
        queue.ClearPending();
        Draw();
    }

    private void Disable()
    {
        ResumePending = false;
        armed = false;
        Interlocked.Increment(ref epoch);
        queue.ClearPending();
        CancelCurrent("已停止");
        Draw();
    }

    private void ShowUsage(object? sender, RoutedEventArgs? e)
    {
        if (details == null)
        {
            details = new UsageWindow(usage, Draw);
            details.Closed += (_,_) => details=null;
        }
        details.Show();
        if (details.WindowState == WindowState.Minimized) details.WindowState = WindowState.Normal;
        details.Activate();
    }

    private void Draw()
    {
        if (!initialized) return;
        bool busy = session != null;
        bool hasKey = HasKey;
        bool ready = Voices.SelectedIndex >= 0 && Outputs.SelectedIndex >= 0 && prefs.Volume > 0 && (!Cloud || hasKey);
        KeyToggle.Visibility = Cloud ? Visibility.Visible : Visibility.Collapsed;
        KeyToggle.IsEnabled = SaveKey.IsEnabled = !armed && !ResumePending && playing == null;
        ForgetKey.IsEnabled = SaveKey.IsEnabled && hasKey;
        KeyInfo.Text = hasKey ? "已加密保存" : "未设置";
        RateLine.Visibility = Cloud ? Visibility.Collapsed : Visibility.Visible;
        VoiceNote.Text = Cloud
            ? "海星在线合成，语速固定。试听及待播文字" + (prefs.Names ? "（含昵称）" : "") + "会发送给 DeepSeek 并按字符计费。"
            : prefs.Voice==NeuralVoice.Id ? "本机神经语音 · 离线免费。首次合成需要加载模型，闲置后自动释放。"
            : "试听会出声，请先检查耳机和桌面采集设置。";
        Mode.IsEnabled = Link.IsEnabled = Port.IsEnabled = Remember.IsEnabled = !busy;
        Dot.Fill = online ? Ok : busy ? Warm : Muted;
        Connect.Content = busy ? "断开" : "连接";
        Connect.IsEnabled = !stopping && !closing;
        Connect.Background = busy ? (Brush)FindResource("Sub") : (Brush)FindResource("Blue");
        Toggle.IsEnabled = armed || (online && ready && playing == null);
        Toggle.Background = armed ? Alert : (Brush)FindResource("Blue");
        ToggleLabel.Text = armed ? "立即停播" : "开启播报";
        PlayIcon.Data = armed ? Stop : Play;
        Skip.IsEnabled = playing != null && !previewing;
        Clear.IsEnabled = queue.Pending > 0;
        Preview.Content = previewing ? "停止试听" : "试听";
        Preview.IsEnabled = previewing || (!armed && ready && playing == null);
        PlayHeading.Text = previewing ? "正在试听" : armed ? (queue.Current == null ? "播报已开启" : "正在播报") : "播报已关闭";
        if (rendering) PlayHeading.Text = "海星正在合成";
        if (!hosted) Title = "弹幕播报 · " + (Cloud ? "海星" : "本机") + " · " + (online ? "已连接" : busy ? "连接中" : "未连接") +
            " · " + (armed ? "已启播" : ResumePending ? "等待启播" : "已停播") + $" · 收到 {queue.Received} 已播 {queue.Played}" +
            (queue.History.FirstOrDefault()?.State == "失败" ? " · 播报失败" : "");
        PlayHeading.Foreground = armed || previewing ? (Brush)FindResource("Blue") : Foreground;
        Now.Text = previewing ? Sample : queue.Current?.Spoken ?? notice ??
            (Cloud && !hasKey ? "请点击右侧「密钥」，保存 DeepSeek API Key。" :
            !ready ? (prefs.Volume == 0 ? "音量为零，请先调高音量。" : "请选择可用的音色和输出设备。") :
            ResumePending ? "正在恢复连接。连接成功后会自动启播，按 Esc 可取消。" :
            armed ? (online ? "正在等待下一条符合规则的弹幕…" : "正在重连，连接恢复后将继续播报。") :
            online ? "已连接。开启播报后，只朗读新收到的互动。" :
            "连接后开启播报，或先试听所选音色。");
        Count.Text = $"等待 {queue.Pending} 条";
        Totals.Text = $"本次收到 {queue.Received}   ·   已播互动 {queue.Played}" + (dropped > 0 ? $"   ·   过载丢弃 {dropped}" : "");
        PlayedTotal.Text = $"{usage.Current.Chat.Played:N0} 条";
        LetterTotal.Text = $"{usage.Current.Chat.Letters:N0} 字";
        CostTotal.Text = $"¥{usage.Current.Cost:0.00###}";
        if (usage.Warning.Length!=0) Warn(usage.Warning);
        if(hosted) { UpdateAssistant(); Report(); }
        Empty.Visibility = queue.History.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        EmptyLabel.Text = online ? "等待直播间的第一条弹幕" : "连接后在这里查看弹幕";
    }

    private async void CloseWindow(object? sender, CancelEventArgs e)
    {
        if (hosted && !closing) { e.Cancel=true; Hide(); return; }
        if (hosted) return;
        if (closing) { e.Cancel = true; return; }
        closing = true;
        neural.Release();
        details?.Close();
        Save();
        if (session == null && playing == null) { speaker?.Dispose(); return; }
        e.Cancel = true;
        IsEnabled = false;
        Disconnect();
        await Task.Yield();
        var jobs = Task.WhenAll(running ?? Task.CompletedTask, sound ?? Task.CompletedTask);
        await Task.WhenAny(jobs, Task.Delay(3300));
        speaker?.Dispose();
        Closing -= CloseWindow;
        Close();
    }

}
