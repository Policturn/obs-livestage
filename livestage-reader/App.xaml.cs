using System.Windows;

namespace LiveReader;

public partial class App : Application
{
    private Mutex? _only;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        bool hosted = e.Args is ["--obs-pipe"] or ["--obs-pipe-test"];
        bool dry = e.Args is ["--obs-pipe-test"];
        if(hosted && (!Console.IsInputRedirected || !Console.IsOutputRedirected)) { Shutdown(24); return; }
        _only = new Mutex(true, dry ? @"Local\LivestageReader-dry" : @"Local\LivestageReader-v1", out bool first);
        if (!first)
        {
            _only.Dispose();
            _only = null;
            if(hosted) { Shutdown(23); return; }
            MessageBox.Show("弹幕播报已在运行。请从 OBS 的 Livestage 面板打开「播报设置」，或从任务栏打开独立版。", "Livestage", MessageBoxButton.OK, MessageBoxImage.Information);
            Shutdown();
            return;
        }
        if(hosted)
        {
            ShutdownMode = ShutdownMode.OnExplicitShutdown;
            var child = new MainWindow(dry ? (_,ct) => Task.Delay(12,ct) : null, true);
            MainWindow = child;
            child.RunHosted();
            return;
        }
        bool resume = e.Args is ["--resume-stella"];
        var reader = new MainWindow();
        MainWindow = reader;
        if (resume)
        {
            reader.ShowActivated = false;
            reader.WindowState = WindowState.Minimized;
        }
        reader.Show();
        if (resume) reader.ResumeStella();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        _only?.ReleaseMutex();
        _only?.Dispose();
        base.OnExit(e);
    }
}
