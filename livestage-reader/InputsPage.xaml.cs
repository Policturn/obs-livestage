using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace LiveReader;

public partial class InputsPage : UserControl
{
    internal Func<string, object, Task<JsonElement>>? InvokeAsync { get; set; }
    internal Func<bool>? KeyAvailable { get; set; }
    internal Action<string?>? StoreSharedKey { get; set; }

    private sealed record Room(string Id, string Name, string State, int Uses, bool Mock, bool Live)
    {
        public Visibility Simulated => Mock ? Visibility.Visible : Visibility.Collapsed;
        public string Description => State switch
        {
            "connecting" => "连接中", "connected" => "已连接", "disconnected" => "连接中断", _ => "未接入"
        };
        public string Color => State switch
        {
            "connected" => "#16A075", "connecting" => "#397AEA", "disconnected" => "#D0811B", _ => "#99A5BA"
        };
        public string Usage => Uses + " 个";
        public bool CanReconnect => Uses > 0 && State != "connecting";
        public bool CanRemove => !Live && Uses == 0;
        public string RemoveHint => Live ? "直播中不能移除链接" :
            Uses > 0 ? "请先在来源中取消勾选此直播间" : "移除这条直播间链接";
    }
    private sealed record Speech(bool Enabled, bool HasKey, string Source, int Threshold, ulong Version, bool Shared, bool Separate);
    private sealed record AudioItem(string Name, string Title)
    {
        public override string ToString() => Title;
    }
    private Room[] rooms = [];
    private Room? editing;
    private bool hasRooms, removing, syncing, dirty, fetching;
    private Speech? current, baseline;
    private string[] audioNames = [];
    private string SelectedAudio => Audio.SelectedValue as string ?? "";

    public InputsPage()
    {
        InitializeComponent();
        Audio.SelectionChanged += (_, _) => MarkDirty();
        Threshold.TextChanged += (_, _) => MarkDirty();
        SharedInput.PasswordChanged += (_,_) => {
            using var secret=SharedInput.SecurePassword;
            SharedHint.Visibility=secret.Length==0?Visibility.Visible:Visibility.Collapsed;
        };
        SpeechKey.PasswordChanged += (_, _) =>
        {
            using var secret = SpeechKey.SecurePassword;
            KeyHint.Visibility = secret.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
            MarkDirty();
        };
    }

    internal void RefreshState(JsonElement snapshot)
    {
        if (snapshot.ValueKind != JsonValueKind.Object) return;
        if (snapshot.TryGetProperty("rooms",out var array) && array.ValueKind == JsonValueKind.Array)
        {
            var live = snapshot.TryGetProperty("streaming",out var status) && status.ValueKind == JsonValueKind.True;
            var next = array.EnumerateArray().Select(r => new Room(
                r.GetProperty("id").GetString()!,r.GetProperty("name").GetString()!,
                r.GetProperty("state").GetString()!,r.GetProperty("uses").GetInt32(),
                r.GetProperty("simulated").GetBoolean(),live)).ToArray();
            if (!rooms.SequenceEqual(next))
            {
                rooms = next;
                Rooms.ItemsSource = rooms;
            }
            bool empty = rooms.Length == 0;
            TableHead.Visibility = empty ? Visibility.Collapsed : Visibility.Visible;
            Empty.Visibility = empty ? Visibility.Visible : Visibility.Collapsed;
            Summary.Text = $"已连接 {rooms.Count(r => r.State == "connected")} / {rooms.Length}" +
                (snapshot.TryGetProperty("truncated",out var cut) && cut.ValueKind == JsonValueKind.True
                    ? "  ·  部分配置未显示" : "");
            if (!hasRooms) hasRooms = RoomSection.IsEnabled = true;
        }
        if (!snapshot.TryGetProperty("speech",out var speech) || speech.ValueKind != JsonValueKind.Object) return;
        var saved = new Speech(speech.GetProperty("enabled").GetBoolean(),speech.GetProperty("has_key").GetBoolean(),
            speech.GetProperty("source").GetString() ?? "",speech.GetProperty("threshold").GetInt32(),
            speech.TryGetProperty("legacy_version",out var version) ? version.GetUInt64() : 0,
            speech.TryGetProperty("shared_key",out var shared) && shared.GetBoolean(),
            speech.TryGetProperty("has_separate_key",out var own) ? own.GetBoolean() : speech.GetProperty("has_key").GetBoolean());
        bool muted=saved.Enabled && speech.TryGetProperty("muted",out var silent) && silent.GetBoolean();
        AsrStatus.Text = (muted ? "音源已静音 · 识别暂停" : saved.Enabled ? "已启用" : "已暂停") +
            (saved.Shared || !saved.Separate ? "  ·  共用 DeepSeek 密钥" : "  ·  独立密钥");
        AsrStatus.Foreground = muted ? Brushes.DarkGoldenrod : saved.Enabled ? Brushes.SeaGreen : Brushes.SlateGray;
        DisplayShared();
        if (saved == current) return;
        current = saved;
        Expand.IsEnabled = true;
        ToggleAsr.Content = saved.Enabled ? "暂停识别" : "保存并启用";
        SaveAsr.Content = saved.Enabled ? "保存并继续" : "保存设置";
        RemoveKey.IsEnabled = saved.Separate;
        KeyHint.Text = saved.Separate ? "已有独立密钥，留空保留" : "单独用于语音识别的 API Key";
        if (!dirty) LoadSpeech();
        else UpdateDraft();
    }

    private void DisplayShared()
    {
        bool present=KeyAvailable?.Invoke()==true;
        SharedStatus.Text=present?"已加密保存":"未设置";
        SharedStatus.Foreground=present?Brushes.SeaGreen:Brushes.SlateGray;
        DeleteShared.IsEnabled=present;
        ManageKey.Content=SharedEditor.Visibility==Visibility.Visible?"收起":present?"管理密钥":"设置密钥";
    }

    internal void FocusVoiceKey()
    {
        SharedEditor.Visibility=Visibility.Visible;
        DisplayShared();
        DeepSeekSection.UpdateLayout();
        DeepSeekSection.BringIntoView();
        SharedInput.Focus();
    }

    private void HideEditor()
    {
        SharedInput.Clear();
        DeleteNotice.Visibility=SharedEditor.Visibility=Visibility.Collapsed;
        DisplayShared();
    }
    private void ExpandKey(object sender,RoutedEventArgs e)
    {
        if(SharedEditor.Visibility==Visibility.Visible) HideEditor(); else FocusVoiceKey();
    }
    private void AskCommonRemoval(object sender,RoutedEventArgs e)=>DeleteNotice.Visibility=Visibility.Visible;
    private void KeepCommon(object sender,RoutedEventArgs e)=>DeleteNotice.Visibility=Visibility.Collapsed;
    private void RemoveCommon(object sender,RoutedEventArgs e)=>SaveCommonKey(true);
    private void SaveCommon(object sender,RoutedEventArgs e)=>SaveCommonKey(false);
    private void SaveCommonKey(bool remove)
    {
        if(current==null || StoreSharedKey==null) { Notice(SharedNotice,"请等待 OBS 连接。",true); return; }
        if(current.Enabled && current.Shared)
        {
            Notice(SharedNotice,"请先暂停使用共享密钥的语音识别。",true);
            return;
        }
        try
        {
            StoreSharedKey(remove ? null : SharedInput.Password.Trim());
            HideEditor();
            Notice(SharedNotice, remove?"已移除共享密钥。":"密钥已保存。启用语音识别或海星播报后才会使用。");
        }
        catch(Exception ex) when(ex is VoiceProblem or InvalidOperationException) { Notice(SharedNotice,ex.Message,true); }
        catch { Notice(SharedNotice,"无法更改共享密钥，请检查本机文件权限。",true); }
    }

    private void ChooseKeyMode(object sender,RoutedEventArgs e)
    {
        SeparateEditor.Visibility=SeparateKey.IsChecked==true?Visibility.Visible:Visibility.Collapsed;
        if(SeparateKey.IsChecked!=true) SpeechKey.Clear();
        ConfirmClear(false);
        MarkDirty();
    }

    private static void Notice(TextBlock label, string message, bool error = false)
    {
        label.Foreground = error ? Brushes.Firebrick : Brushes.SeaGreen;
        label.Text = message;
    }

    private async Task<bool> Send(string op, object args, FrameworkElement area, TextBlock notice, string success)
    {
        if (!area.IsEnabled) return false;
        area.IsEnabled = false;
        notice.Text = "";
        try
        {
            var run = InvokeAsync ?? throw new InvalidOperationException("正在等待 OBS 连接。");
            await run(op,args);
            Notice(notice,success);
            return true;
        }
        catch (InvalidOperationException e) { Notice(notice,e.Message,true); }
        catch (Exception) { Notice(notice,"未能确认操作结果，请先在 OBS 核对状态。",true); }
        finally { area.IsEnabled = true; }
        return false;
    }

    private void AddRoom(object sender, RoutedEventArgs e) => BeginEdit(null,false);
    private void EditRoom(object sender, RoutedEventArgs e) => BeginEdit((Room)((Button)sender).DataContext,false);
    private void AskRemove(object sender, RoutedEventArgs e) => BeginEdit((Room)((Button)sender).DataContext,true);
    private void BeginEdit(Room? room, bool delete)
    {
        editing = room;
        removing = delete;
        EditorTitle.Text = delete ? "确认移除「" + room!.Name + "」？" : room == null ? "添加直播间" : "编辑直播间";
        RoomName.Text = room?.Name ?? "";
        RoomLink.Clear();
        LinkCaption.Text = room == null ? "弹幕姬完整链接" : "替换弹幕姬链接（留空保留）";
        SubmitRoom.Content = delete ? "确认移除" : room == null ? "保存直播间" : "保存修改";
        RoomFields.Visibility = delete ? Visibility.Collapsed : Visibility.Visible;
        EditorHint.Text = delete ? "此操作将删除已保存的链接。" : "备注会提供给模板，请勿填入链接或密钥。";
        EditNotice.Text = RoomNotice.Text = "";
        RoomList.IsEnabled = Add.IsEnabled = false;
        Editor.Visibility = Visibility.Visible;
        PageScroll.ScrollToTop();
        if (!delete) RoomName.Focus();
    }
    private void CloseEditor()
    {
        RoomLink.Clear();
        RoomName.Clear();
        editing = null;
        Editor.Visibility = Visibility.Collapsed;
        RoomList.IsEnabled = Add.IsEnabled = true;
    }
    private void CancelRoom(object sender, RoutedEventArgs e) => CloseEditor();

    private async void SaveRoom(object sender, RoutedEventArgs e)
    {
        string id = editing?.Id ?? "";
        if (editing != null && !rooms.Any(r => r.Id == id && r.Name == editing.Name))
        {
            Notice(EditNotice,"直播间已变化，请取消后重新选择。",true);
            return;
        }
        if (removing)
        {
            if (await Send("rooms.remove",new { id },RoomSection,EditNotice,"")) {
                CloseEditor();
                Notice(RoomNotice,"已移除直播间。");
            }
            return;
        }
        string name = RoomName.Text.Trim();
        if (name.Length == 0 || Encoding.UTF8.GetByteCount(name) > 128 || name.IndexOfAny(['?','&','=']) >= 0 ||
            name.Contains("://") || name.StartsWith("sk-",StringComparison.OrdinalIgnoreCase))
        {
            Notice(EditNotice,"请填写简短备注，不要填写链接、密钥、问号、& 或等号。",true);
            RoomName.Focus();
            return;
        }
        string link = RoomLink.Password.Trim();
        if ((editing == null && link.Length == 0) || Encoding.UTF8.GetByteCount(link) > 16384)
        {
            Notice(EditNotice,"请粘贴有效的弹幕姬完整链接。",true);
            RoomLink.Focus();
            return;
        }
        if (await Send("rooms.save",new { id, name, link },RoomSection,EditNotice,""))
        {
            CloseEditor();
            Notice(RoomNotice,id == "" ? "已添加。请在 OBS 模板来源中勾选这个直播间。" : "直播间已更新。");
        }
    }

    private async void ReconnectRoom(object sender, RoutedEventArgs e)
    {
        if (((Button)sender).DataContext is Room room)
            await Send("rooms.reconnect",new { id = room.Id },RoomSection,RoomNotice,"已请求重新连接「" + room.Name + "」。");
    }

    private async void ToggleOptions(object sender, RoutedEventArgs e)
    {
        bool open = AsrPanel.Visibility != Visibility.Visible;
        AsrPanel.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
        Expand.Content = open ? "收起设置" : "展开设置";
        if (!open) { ConfirmClear(false); return; }
        AsrPanel.UpdateLayout();
        AsrPanel.BringIntoView();
        await LoadAudio();
    }

    private void SelectAudio(string name)
    {
        var choices = new List<AudioItem>{new("", "选择 OBS 音频源…")};
        choices.AddRange(audioNames.Select(n => new AudioItem(n,n)));
        if (name.Length != 0 && !audioNames.Contains(name)) choices.Add(new(name,name + "（未找到）"));
        Audio.ItemsSource = choices;
        Audio.SelectedValue = name;
    }
    private async void RefreshAudioClick(object sender, RoutedEventArgs e) => await LoadAudio();
    private async Task LoadAudio()
    {
        if (fetching || InvokeAsync == null) return;
        fetching = true;
        RefreshAudio.IsEnabled = false;
        try
        {
            var result = await InvokeAsync("audio.list",new {});
            audioNames = result.GetProperty("sources").EnumerateArray().Select(s => s.GetString()!)
                .Where(n => !string.IsNullOrEmpty(n)).Distinct().ToArray();
            syncing = true;
            SelectAudio(SelectedAudio);
            if (result.TryGetProperty("truncated",out var cut) && cut.ValueKind == JsonValueKind.True)
                Notice(AsrNotice,"音频源过多，仅显示了部分来源。",true);
            else AsrNotice.Text = "";
        }
        catch (InvalidOperationException e) { Notice(AsrNotice,e.Message,true); }
        catch (Exception) { Notice(AsrNotice,"无法读取 OBS 音频源，请稍后刷新。",true); }
        finally { syncing = fetching = false; RefreshAudio.IsEnabled = true; }
    }

    private void LoadSpeech()
    {
        if (current == null) return;
        syncing = true;
        baseline = current;
        Threshold.Text = current.Threshold.ToString(CultureInfo.InvariantCulture);
        SelectAudio(current.Source);
        SeparateKey.IsChecked=!current.Shared && current.Separate;
        SeparateEditor.Visibility=SeparateKey.IsChecked==true?Visibility.Visible:Visibility.Collapsed;
        SpeechKey.Clear();
        ConfirmClear(false);
        syncing = dirty = false;
        UpdateDraft();
    }
    private void MarkDirty()
    {
        if (syncing || current == null) return;
        dirty = true;
        UpdateDraft();
    }
    private void UpdateDraft()
    {
        Reset.Visibility = dirty ? Visibility.Visible : Visibility.Collapsed;
        DraftNote.Text = !dirty ? "" : baseline != current ? "OBS 的设置已更改，请先放弃修改并核对。" : "有尚未保存的修改";
    }
    private void ResetSpeech(object sender, RoutedEventArgs e) { LoadSpeech(); AsrNotice.Text = ""; }
    private void AskClear(object sender, RoutedEventArgs e) => ConfirmClear(true);
    private void KeepKey(object sender, RoutedEventArgs e) => ConfirmClear(false);
    private void ConfirmClear(bool confirm)
    {
        ClearPrompt.Visibility = confirm ? Visibility.Visible : Visibility.Collapsed;
        SpeechActions.Visibility = confirm ? Visibility.Collapsed : Visibility.Visible;
    }
    private async void ClearSpeech(object sender, RoutedEventArgs e) => await ApplySpeech(false,true);
    private async void ToggleSpeech(object sender, RoutedEventArgs e) => await ApplySpeech(true,false);
    private async void SaveSpeech(object sender, RoutedEventArgs e) => await ApplySpeech(false,false);
    private async Task ApplySpeech(bool toggle, bool clear)
    {
        if (current is not Speech saved) return;
        bool pause = toggle && saved.Enabled;
        bool enabled = !clear && !pause && (toggle || saved.Enabled);
        bool shared = pause ? saved.Shared : clear ? false : SeparateKey.IsChecked!=true;
        string key = "";
        string source = saved.Source;
        int threshold = saved.Threshold;
        if (!clear && !pause)
        {
            if (baseline != saved) { Notice(AsrNotice,"OBS 中的配置已变化，请先放弃修改并核对。",true); return; }
            source = SelectedAudio;
            key = shared ? "" : SpeechKey.Password.Trim();
            if (!int.TryParse(Threshold.Text.Trim(),NumberStyles.None,CultureInfo.InvariantCulture,out threshold) || threshold > 8000)
            { Notice(AsrNotice,"静音阈值应为 0 至 8000 的整数。",true); return; }
            if (enabled && (!audioNames.Contains(source) || source == ""))
            { Notice(AsrNotice,"请刷新并选择可用的 OBS 音频源。",true); return; }
            if (enabled && (shared ? KeyAvailable?.Invoke()!=true : !saved.Separate && key==""))
            {
                if(shared) { FocusVoiceKey(); Notice(SharedNotice,"请先保存共享密钥，然后再启用识别。",true); }
                else Notice(AsrNotice,"请先填写独立密钥或取消勾选以共用上方密钥。",true);
                return;
            }
            if (key.Contains('\n') || key.Contains('\r') || Encoding.UTF8.GetByteCount(key) > 1024)
            { Notice(AsrNotice,"请检查密钥的格式和长度。",true); return; }
        }
        var args = new { enabled, key, source, threshold, shared_key=shared, clear_key = clear, legacy_version = saved.Version };
        string message = clear ? "已停用识别并移除密钥。" : pause ? "已暂停识别。" :
            enabled ? "设置已保存，语音识别已启用。" : "设置已保存。";
        if (!await Send("speech.save",args,AsrPanel,AsrNotice,message)) return;
        if (pause && dirty) { baseline = current; UpdateDraft(); }
        else LoadSpeech();
    }
}
