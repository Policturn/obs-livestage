using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Shell;

namespace LiveReader;

// Keep the caption in Window.Content, above the replaceable assistant/reader surface.
// WindowChrome handles native dragging, double-click, the system menu and resizing.
public partial class WindowFrame : UserControl
{
    private Window? host;

    public WindowFrame()
    {
        InitializeComponent();
        Loaded += (_, _) =>
        {
            if (host != null || Window.GetWindow(this) is not Window window) return;
            host = window;
            window.StateChanged += FitWorkArea;
            window.LocationChanged += FitWorkArea;
            window.SizeChanged += FitWorkArea;
            window.DpiChanged += FitWorkArea;
            FitWorkArea(window, EventArgs.Empty);
        };
        Unloaded += (_, _) =>
        {
            if (host == null) return;
            host.StateChanged -= FitWorkArea;
            host.LocationChanged -= FitWorkArea;
            host.SizeChanged -= FitWorkArea;
            host.DpiChanged -= FitWorkArea;
            host = null;
        };
    }

    private void Minimize(object sender, RoutedEventArgs e) => SystemCommands.MinimizeWindow(Window.GetWindow(this));

    private void ToggleSize(object sender, RoutedEventArgs e)
    {
        var window = Window.GetWindow(this);
        if (window.WindowState == WindowState.Maximized) SystemCommands.RestoreWindow(window);
        else SystemCommands.MaximizeWindow(window);
    }

    // MainWindow.Closing hides the OBS-hosted reader and shuts down the standalone reader.
    private void CloseWindow(object sender, RoutedEventArgs e) => Window.GetWindow(this).Close();

    private void FitWorkArea(object? sender, EventArgs e)
    {
        if (host == null || host.WindowState == WindowState.Minimized || Parent is not DockPanel frame) return;
        var inset = new Thickness();
        if (host.WindowState == WindowState.Maximized)
        {
            // Windows can maximize the invisible sizing border beyond the monitor's work
            // area. Only inset the actual overhang, including on a secondary monitor.
            var hwnd = new WindowInteropHelper(host).Handle;
            var monitor = new MonitorInfo { Size = Marshal.SizeOf<MonitorInfo>() };
            if (!GetWindowRect(hwnd, out var rect) ||
                !GetMonitorInfo(MonitorFromWindow(hwnd, MonitorDefaultToNearest), ref monitor)) return;
            var dpi = VisualTreeHelper.GetDpi(host);
            var work = monitor.Work;
            inset = new Thickness(Math.Max(0, work.Left - rect.Left) / dpi.DpiScaleX,
                                  Math.Max(0, work.Top - rect.Top) / dpi.DpiScaleY,
                                  Math.Max(0, rect.Right - work.Right) / dpi.DpiScaleX,
                                  Math.Max(0, rect.Bottom - work.Bottom) / dpi.DpiScaleY);
        }
        if (inset == frame.Margin) return;
        frame.Margin = inset;
        var chrome = WindowChrome.GetWindowChrome(host);
        if (chrome is { IsFrozen: false })
            chrome.CaptionHeight = Caption.Height + inset.Top - chrome.ResizeBorderThickness.Top;
    }

    private const uint MonitorDefaultToNearest = 2;

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeRect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MonitorInfo { public int Size; public NativeRect Bounds, Work; public uint Flags; }

    [DllImport("user32.dll")]
    private static extern nint MonitorFromWindow(nint hwnd, uint flags);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool GetMonitorInfo(nint monitor, ref MonitorInfo info);

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(nint hwnd, out NativeRect rect);
}
