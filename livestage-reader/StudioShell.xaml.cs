using Microsoft.Win32;
using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;

namespace LiveReader;

public partial class StudioShell : UserControl
{
    private readonly DispatcherTimer dismissal=new(){Interval=TimeSpan.FromSeconds(5)};
    private bool ready,record,dm,sub,streaming,autoRecord,executing;
    private string deleteId="",normalHint="",lastTemplates="",lastRooms="";
    internal Func<string,object,Task<JsonElement>>? Invocation
    {
        get=>Inputs.InvokeAsync;
        set=>Inputs.InvokeAsync=value;
    }
    private sealed record TemplateRow(string Id,string Name,string Detail,string Status,bool Removable,Visibility Action,
        string Directory,bool Exportable);
    private string? lastExport;
    private sealed record RoomRow(string Name,string Uses,string Status,string Tint);

    public StudioShell()
    {
        InitializeComponent();
        dismissal.Tick+=(_,_)=>{
            dismissal.Stop();
            Feedback.Foreground=Brushes.SlateGray;
            Feedback.Text=normalHint;
            CopyPrompt.Content="复制提示词";
        };
        Navigate(0);
        SetActions();
    }

    internal void Navigate(int index)
    {
        RadioButton[] nav={HomeNav,VoiceNav,TemplatesNav,InputsNav};
        nav[index].IsChecked=true;
    }

    private void ChangePage(object sender,RoutedEventArgs e)
    {
        if(sender is not RadioButton tab) return;
        TitleText.Text=tab.Content.ToString();
        Home.Visibility=tab==HomeNav ? Visibility.Visible:Visibility.Collapsed;
        Library.Visibility=tab==TemplatesNav ? Visibility.Visible:Visibility.Collapsed;
        Inputs.Visibility=tab==InputsNav ? Visibility.Visible:Visibility.Collapsed;
        ReaderSlot.Visibility=tab==VoiceNav ? Visibility.Visible:Visibility.Collapsed;
        if(tab!=TemplatesNav) Removal.Visibility=Visibility.Collapsed;
    }

    private void OpenInputs(object sender,RoutedEventArgs e)=>Navigate(3);
    private void VoicePage(object sender,RoutedEventArgs e)=>Navigate(1);

    internal void Notify(string text,bool fail=false)
    {
        Feedback.Text=text;
        Feedback.Foreground=fail?Brushes.Firebrick:Brushes.SeaGreen;
        dismissal.Stop();
        dismissal.Start();
    }

    private void SetActions()
    {
        Record.IsEnabled=Auto.IsEnabled=Add.IsEnabled=TestChat.IsEnabled=TestSub.IsEnabled=ready&&!executing;
        Mark.IsEnabled=ready&&!executing&&record;
    }

    internal void Apply(JsonElement snapshot)
    {
        streaming=snapshot.GetProperty("streaming").GetBoolean();
        var service=snapshot.GetProperty("server");
        bool listening=service.GetProperty("listening").GetBoolean();
        ObsState.Text=streaming?"OBS 直播中":listening?"OBS 已连接":"本地服务不可用";
        Light.Fill=listening?Brushes.SeaGreen:Brushes.DarkOrange;
        normalHint=snapshot.GetProperty("truncated").GetBoolean()?"列表过长，部分项目未显示。请在 OBS 停靠窗口查看。":
            "关闭窗口后助手继续运行。可从 OBS 的 Livestage 面板重新打开，按 Esc 停止朗读。";
        if(!dismissal.IsEnabled) Feedback.Text=normalHint;
        var journal=snapshot.GetProperty("journal");
        record=journal.GetProperty("enabled").GetBoolean();
        Record.Content=record?"停止记录":"开始记录";
        Auto.IsChecked=autoRecord=journal.GetProperty("auto").GetBoolean();
        JournalCount.Text=record ? $"{journal.GetProperty("count").GetInt64():N0} 条已记录":"尚未记录";
        JournalNote.Text=journal.GetProperty("failed").GetBoolean() ? "写入失败，请检查记录目录。":
            journal.GetProperty("recording").GetBoolean()?
            (journal.GetProperty("paused").GetBoolean()?"录制暂停  ":"录制中  ")+journal.GetProperty("timecode").GetString():
            record?"已按接收时间记录互动":"记录昵称、原文和剪辑时间点";
        var tests=snapshot.GetProperty("tests");
        dm=tests.GetProperty("danmaku").GetBoolean();
        sub=tests.GetProperty("caption").GetBoolean();
        TestChat.Content=dm?"停止测试弹幕":"测试弹幕";
        TestSub.Content=sub?"停止测试字幕":"测试字幕";
        TestHint.Text=dm||sub?"测试画面正在显示，不会触发播报。":"模拟内容会出现在 OBS 画面上，不触发播报。";
        TestHint.Foreground=dm||sub||streaming?Brushes.DarkGoldenrod:Brushes.SlateGray;
        var rooms=snapshot.GetProperty("rooms");
        if(lastRooms!=rooms.GetRawText())
        {
            lastRooms=rooms.GetRawText();
            int connected=0;
            var rows=rooms.EnumerateArray().Select(r=>{
                var status=r.GetProperty("state").GetString();
                bool ok=status=="connected";
                if(ok) connected++;
                string label=status switch {"connected"=>"已连接","connecting"=>"连接中","idle"=>"未绑定",_=>"已断开"};
                return new RoomRow((r.GetProperty("name").GetString()??"")+(r.GetProperty("simulated").GetBoolean()?"  ·  模拟":""),
                    $"{r.GetProperty("uses").GetInt32()} 个来源",label,ok?"#148164":"#687990");
            }).ToArray();
            Rooms.ItemsSource=rows;
            RoomsInfo.Text=$"{connected} / {rows.Length} 已连接";
            NoRooms.Visibility=rows.Length==0?Visibility.Visible:Visibility.Collapsed;
        }
        var templates=snapshot.GetProperty("templates");
        string revision=streaming+templates.GetRawText();
        if(lastTemplates!=revision)
        {
            lastTemplates=revision;
            Templates.ItemsSource=templates.EnumerateArray().Select(t=>{
                int uses=t.GetProperty("uses").GetInt32();
                bool builtin=t.GetProperty("builtin").GetBoolean();
                var path=t.GetProperty("path").GetString()??"";
                bool available=t.GetProperty("available").GetBoolean();
                var label=!available?"请检查模板文件":path.Length==0?"路径已隐藏":uses>0?$"{uses} 个来源正在使用":"未使用";
                return new TemplateRow(t.GetProperty("id").GetString()!,t.GetProperty("name").GetString()!,
                    builtin?"内置模板":path,label,!streaming && uses==0 && !builtin,builtin?Visibility.Collapsed:Visibility.Visible,
                    path,available && path.Length!=0);
            }).ToArray();
        }
        Inputs.RefreshState(snapshot);
        ready=true;
        SetActions();
    }

    private async Task Perform(string op,object args,string message)
    {
        if(executing || Invocation==null) return;
        executing=true;
        SetActions();
        try { await Invocation(op,args); Notify(message); }
        catch(Exception e){Notify(e.Message,true);}
        finally { executing=false; Auto.IsChecked=autoRecord; SetActions(); }
    }

    private async void Import(object sender,RoutedEventArgs e)
    {
        var dialog=new OpenFolderDialog {Title="选择含 index.html 的模板文件夹",Multiselect=false};
        if(dialog.ShowDialog(Window.GetWindow(this))!=true) return;
        Navigate(2);
        await Perform("templates.import",new{path=dialog.FolderName},"已导入模板，可在 OBS 模板源中选用。");
    }

    private async void ExportTemplate(object sender,RoutedEventArgs e)
    {
        if(!Templates.IsEnabled || sender is not Button { DataContext: TemplateRow { Exportable:true } row }) return;
        var dialog=new OpenFolderDialog { Title="选择保存 Agent 制作包的本地文件夹",Multiselect=false };
        if(dialog.ShowDialog(Window.GetWindow(this))!=true) return;
        var destination=dialog.FolderName;
        Templates.IsEnabled=false;
        Removal.Visibility=ExportResult.Visibility=Visibility.Collapsed;
        Notify("正在检查模板引用并生成本地 ZIP…");
        try
        {
            lastExport=await Task.Run(()=>TemplateExport.Write(row.Directory,destination));
            ExportTitle.Text=$"已导出「{row.Name}」";
            ExportName.Text=Path.GetFileName(lastExport);
            ExportName.ToolTip=lastExport;
            CopyPrompt.Content="复制提示词";
            ExportResult.Visibility=Visibility.Visible;
            Notify("已保存到本机。核对 ZIP 后，连同提示词和改版要求一起交给 Agent。");
        }
        catch(InvalidDataException ex) { Notify(ex.Message,true); }
        catch(FileNotFoundException) { Notify("找不到模板入口或引用的资源，请核对文件和相对路径。",true); }
        catch(DirectoryNotFoundException) { Notify("找不到模板或保存目录，请检查文件夹位置。",true); }
        catch(Exception) { Notify("导出失败，请检查模板文件、保存位置和写入权限。",true); }
        finally { Templates.IsEnabled=true; }
    }

    private void CopyExportPrompt(object sender,RoutedEventArgs e)
    {
        try
        {
            Clipboard.SetText(TemplateExport.Prompt);
            CopyPrompt.Content="已复制";
            Notify("已复制提示词，粘贴后补充所需的尺寸、风格和内容。");
        }
        catch(Exception)
        {
            CopyPrompt.Content="复制提示词";
            Notify("剪贴板不可用，请从 ZIP 中的「给 Agent.txt」手动复制。",true);
        }
    }

    private void ShowExport(object sender,RoutedEventArgs e)
    {
        if(lastExport==null) return;
        try
        {
            var folder=Path.GetDirectoryName(lastExport)!;
            TemplateExport.CheckFolder(folder);
            Process.Start(new ProcessStartInfo(folder){UseShellExecute=true})?.Dispose();
        }
        catch(Exception) { Notify("无法打开保存目录，请检查目录是否仍存在。",true); }
    }

    private void DismissExport(object sender,RoutedEventArgs e)=>ExportResult.Visibility=Visibility.Collapsed;

    private void ConfirmRemoval(object sender,RoutedEventArgs e)
    {
        if(((Button)sender).DataContext is not TemplateRow row || !row.Removable) return;
        ExportResult.Visibility=Visibility.Collapsed;
        deleteId=row.Id;
        Removal.Visibility=Visibility.Visible;
        RemoveLabel.Text=$"移除「{row.Name}」的登记？原文件将保留。";
    }

    private void CancelRemoval(object sender,RoutedEventArgs e)=>Removal.Visibility=Visibility.Collapsed;

    private async void Act(object sender,RoutedEventArgs e)
    {
        string op=((FrameworkElement)sender).Tag?.ToString()??"";
        switch(op)
        {
            case "journal.mark": await Perform(op,new{note="手动打点"},"已记录剪辑标记。"); break;
            case "journal.open": await Perform(op,new{},"已打开记录目录。"); break;
            case "journal.set": await Perform(op,new{enabled=!record},record?"记录已停止。":"已开启本地弹幕记录。"); break;
            case "auto": await Perform("journal.set",new{auto=Auto.IsChecked==true},"自动记录设置已保存。"); break;
            case "caption": case "danmaku":
                bool enable=!(op=="caption"?sub:dm);
                await Perform("tests.set",new{kind=op,on=enable},enable?"已开启画面测试。":"测试已关闭。");
                break;
            case "templates.remove":
                Removal.Visibility=Visibility.Collapsed;
                await Perform(op,new{id=deleteId},"已移除模板登记。");
                break;
        }
    }
}
