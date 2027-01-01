using LiveReader;
using System.Collections.ObjectModel;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

internal static class Rendering
{
    internal static void Capture(int? port)
    {
        var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
        int started=0, stopped=0;
        async Task DryRun(string text, CancellationToken ct)
        {
            started++;
            if (text.Contains("试听")) return;
            try { await Task.Delay(Timeout.Infinite,ct); }
            catch (OperationCanceledException) { stopped++; throw; }
        }
        var w = new MainWindow(DryRun);
        var grid = (FrameworkElement)w.Content;
        void CaptureFrame(string file,int width,int height)
        {
            var size = new Size(width,height);
            grid.Measure(size);
            grid.Arrange(new Rect(size));
            grid.UpdateLayout();
            var bmp=new RenderTargetBitmap(width,height,96,96,PixelFormats.Pbgra32);
            bmp.Render(grid);
            var png=new PngBitmapEncoder();
            png.Frames.Add(BitmapFrame.Create(bmp));
            using var output=File.Create(Path.Combine(".work",file+".png"));
            png.Save(output);
        }

        static void Click(Button b)
        {
            if(!b.IsEnabled) throw new Exception("disabled "+b.Name);
            b.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
        }

        static async Task Wait(Func<bool> ready,string name)
        {
            for(int i=0;i<240;i++) { if (ready()) return; await Task.Delay(25); }
            throw new Exception("timeout "+name);
        }

        Exception? failure=null;
        async void Run()
        {
            try
            {
                CaptureFrame("idle",982,684);
                w.Voices.SelectedIndex=0;
                if(w.Preview.IsEnabled || w.RateLine.Visibility!=Visibility.Collapsed ||
                    w.KeyToggle.Visibility!=Visibility.Visible) throw new Exception("cloud missing key");
                CaptureFrame("cloud-key",982,684);
                w.Voices.SelectedIndex=1;
                var book = new UsageBook(null);
                void Play(string kind, string text, bool cloud)
                {
                    var entry = book.Begin(kind,text,cloud);
                    if(cloud) book.Synthesized(entry);
                    book.Finish(entry,true);
                }
                for(int i=0;i<600;i++) Play("DM","晚上好，今天的直播好有意思！",i<550);
                Play("GIFT","谢谢小花送来的礼物",true);
                Play("PREVIEW","这是一条试听",false);
                var usage = new UsageWindow(book,()=>{});
                grid=(FrameworkElement)usage.Content;
                CaptureFrame("usage",780,656);
                Click(usage.EditButton);
                if(usage.EditPanel.Visibility != Visibility.Visible) throw new Exception("price edit");
                Button ActionButton(Panel panel,string name) => panel.Children.OfType<Button>().Single(b=>(string)b.Content==name);
                usage.PriceInput.Text="3.00";
                Click(ActionButton(usage.EditPanel,"应用单价"));
                if(book.Current.Price!=3m) throw new Exception("price apply");
                Click(usage.SessionAction);
                Click(ActionButton((Panel)usage.CancelSession.Parent,"确认开始"));
                if(book.Current.HasUsage || book.History.Count!=1) throw new Exception("session split");
                usage.Sessions.SelectedIndex=1;
                if(usage.EditButton.Visibility!=Visibility.Collapsed) throw new Exception("history editable");
                Click(usage.SessionAction);
                if(usage.Sessions.SelectedIndex!=0) throw new Exception("history return");
                usage.Close();
                var host=new MainWindow(DryRun,true);
                host.AttachAssistant();
                grid=(FrameworkElement)host.Content;
                var shell=host.Assistant!;
                var snapshot=System.Text.Json.JsonSerializer.SerializeToElement(new {
                    streaming=false, server=new{listening=true,port=17321}, truncated=false,
                    tests=new{danmaku=false,caption=false},
                    rooms=new[]{new{id="A",name="主直播间",state="connected",uses=2,simulated=true},
                        new{id="B",name="联动直播间",state="idle",uses=0,simulated=true}},
                    speech=new{enabled=false,source="",has_key=false,threshold=400,legacy_version=0},
                    journal=new{enabled=true,count=213,recording=true,paused=false,timecode="00:36:15.732",auto=true,failed=false},
                    templates=new[]{new{id="desk",name="直播信息栏",builtin=true,path=@"D:\Templates\live-desk",uses=2,available=true},
                        new{id="ticker",name="底部字幕",builtin=true,path=@"D:\Templates\subtitle-bar",uses=1,available=true},
                        new{id="show",name="自定义弹幕",builtin=false,path=@"D:\Templates\Chat",uses=0,available=true}}
                });
                var ops=new List<string>();
                shell.Invocation=(op,args)=>{ops.Add(op);return Task.FromResult(snapshot);};
                shell.Apply(snapshot);
                host.Voices.SelectedIndex=1;
                if(!shell.Speak.IsEnabled || shell.Engine.Text!="Melo · 本地高清中文") throw new Exception("Melo selector");
                CaptureFrame("assistant",1144,757);
                Click(shell.TestChat);Click(shell.TestSub);Click(shell.Mark);Click(shell.Record);
                if(!ops.SequenceEqual(new[]{"tests.set","tests.set","journal.mark","journal.set"})) throw new Exception("assistant actions");
                shell.Navigate(1);
                CaptureFrame("assistant-reader",1014,611);
                shell.Navigate(2);
                CaptureFrame("assistant-library",1014,611);
                shell.Navigate(3);
                CaptureFrame("assistant-inputs",1014,611);
                if(!host.Title.Contains("直播助手")) throw new Exception("incorrect assistant title");
                var inputs=shell.Inputs;
                bool mockPresent=false;
                inputs.StoreSharedKey=x=>mockPresent=x!=null;
                inputs.KeyAvailable=()=>mockPresent;
                inputs.FocusVoiceKey();
                inputs.SharedInput.Password="test-placeholder";
                Click(inputs.SaveShared);
                if(!mockPresent || inputs.SharedInput.Password.Length!=0) throw new Exception("shared key control");
                bool sent=false;
                shell.Invocation=(op,args)=>{
                    if(op=="audio.list") return Task.FromResult(System.Text.Json.JsonSerializer.SerializeToElement(new{sources=new[]{"麦克风"}}));
                    var arg=System.Text.Json.JsonSerializer.SerializeToElement(args);
                    sent=op=="speech.save" && arg.GetProperty("shared_key").GetBoolean() &&
                        arg.GetProperty("key").GetString()=="" && arg.GetProperty("enabled").GetBoolean();
                    return Task.FromResult(snapshot);
                };
                Click(inputs.Expand);
                inputs.Audio.SelectedValue="麦克风";
                Click(inputs.ToggleAsr);
                if(!sent) throw new Exception("shared key in speech.save");
                inputs.RefreshState(System.Text.Json.JsonSerializer.SerializeToElement(new {
                    speech=new{enabled=true,muted=true,shared_key=true,has_separate_key=false,has_key=true,
                        source="麦克风",threshold=300,legacy_version=0}
                }));
                if(!inputs.AsrStatus.Text.Contains("静音")) throw new Exception("mute UI");
                CaptureFrame("assistant-keys",1144,760);
                Click(inputs.Expand);
                Click(shell.Inputs.Add);
                CaptureFrame("assistant-edit",1014,611);
                grid=(FrameworkElement)w.Content;
                if(port == null) return;
                if(port is < 1024 or > 65535) throw new InvalidDataException();
                if (w.Toggle.IsEnabled || started!=0) throw new Exception("unsafe startup");
                Click(w.Preview);
                if (started!=1) throw new Exception("preview");
                w.Link.Password=$"http://127.0.0.1:{port}/livestage-mock/room/101?Code=DEMO_A&Mid=101&Timestamp=1&CodeSign=fixture-A";
                Click(w.Connect);
                var history=(ObservableCollection<ReadingLine>)w.Recent.ItemsSource;
                await Wait(()=>w.Toggle.IsEnabled,"connect");
                Console.WriteLine("UI:silent");
                await Wait(()=>history.Count==1,"silent message");
                if(started!=1 || history[0].State!="未开启") throw new Exception("read before armed");
                Click(w.Toggle);
                Console.WriteLine("UI:batch");
                await Wait(()=>history.Count==5 && started==2 && w.Skip.IsEnabled && w.Clear.IsEnabled,"armed");
                if(!w.Now.Text.Contains("醒目留言")) throw new Exception("priority");
                CaptureFrame("demo",982,684);
                CaptureFrame("small",838,535);
                Console.WriteLine("UI:withdraw");
                await Wait(()=>stopped==1 && started==3 && history.Any(l=>l.State=="已撤回"),"withdrawal");
                Click(w.Skip);
                await Wait(()=>stopped==2 && started==4 && w.Clear.IsEnabled,"skip");
                Click(w.Clear);
                if(w.Clear.IsEnabled || history.Count(x=>x.State=="已清空")!=1) throw new Exception("clear");
                Click(w.Toggle);
                await Wait(()=>stopped==3 && !w.Skip.IsEnabled && w.ToggleLabel.Text=="开启播报","stop");
                Click(w.Connect);
                await Wait(()=>w.Connect.IsEnabled && w.Link.IsEnabled,"disconnect");
                if(started!=4) throw new Exception("extra playback");
                Console.WriteLine("已验证静音启动、试听、连接、启播、插队、撤回、跳过、清空、停播与断开");
            }
            catch(Exception ex){failure=ex;}
            finally { w.Close(); app.Shutdown(); }
        }
        app.Dispatcher.BeginInvoke(DispatcherPriority.Normal,(Action)Run);
        app.Run();
        if(failure!=null) throw new Exception("UI checks",failure);
    }
}
