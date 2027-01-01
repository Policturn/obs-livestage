using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace LiveReader;

public partial class UsageWindow : Window
{
    private sealed record Choice(UsageSession Session, string Label);
    private sealed record Row(string Kind, string Played, string Letters, string Cloud, string Units,
                              string Amount, bool Header = false, bool Total = false);

    private readonly UsageBook book;
    private readonly Action changed;
    private readonly DispatcherTimer ticker = new() { Interval = TimeSpan.FromSeconds(1) };
    private UsageSession? current;
    private bool refreshing;

    internal UsageWindow(UsageBook book, Action changed)
    {
        this.book = book;
        this.changed = changed;
        InitializeComponent();
        ticker.Tick += (_, _) => RefreshUsage();
        IsVisibleChanged += (_, _) =>
        {
            ticker.IsEnabled = IsVisible;
            if (IsVisible) RefreshUsage();
        };
        Closed += (_, _) => ticker.Stop();
        RefreshUsage();
    }

    private static string Count(long n) => n.ToString("N0", CultureInfo.InvariantCulture);
    private static string Money(decimal n) => "¥" + n.ToString("#,0.00000###", CultureInfo.InvariantCulture);
    private static string Price(decimal n) => n.ToString("0.00##########################", CultureInfo.InvariantCulture);
    private static Row Group(string kind, UsageTotals t) =>
        new(kind, Count(t.Played), Count(t.Letters), Count(t.CloudCount), Count(t.Units), Money(t.Cost));

    private void RefreshUsage()
    {
        // Keep the selected history item and any price being typed intact on timer ticks.
        if (current != book.Current)
        {
            var previous = Sessions.SelectedIndex > 0 ? (Sessions.SelectedItem as Choice)?.Session : null;
            current = book.Current;
            var choices = book.History.Select(s => new Choice(s, $"历史场次  ·  {s.Started.LocalDateTime:yyyy-MM-dd HH:mm:ss}"))
                .Prepend(new Choice(current, "当前场次  ·  实时更新")).ToArray();
            refreshing = true;
            Sessions.ItemsSource = choices;
            Sessions.SelectedIndex = Math.Max(0, Array.FindIndex(choices, c => c.Session == previous));
            refreshing = false;
            ResetEdits();
        }
        if (Sessions.SelectedItem is not Choice choice) return;
        var session = choice.Session;
        bool live = session == current;
        SaveWarning.Text = book.Warning;
        SessionAction.Content = live ? "开始新场次" : "返回当前场次";
        SessionAction.IsEnabled = !live || (session.HasUsage && ConfirmPanel.Visibility != Visibility.Visible);
        SessionAction.ToolTip = live && !session.HasUsage ? "本场还没有用量，无需重开。" : null;
        EditButton.Visibility = live ? Visibility.Visible : Visibility.Collapsed;
        PriceLabel.Text = live ? "云端单价" : "场末单价";
        PriceValue.Text = $"¥{Price(session.Price)} / 万字符";
        PriceHint.Text = live
            ? "修改单价只影响之后的云端合成，已产生的费用保持不变。"
            : "按每次合成时的单价累计，场末单价仅供参考。";

        var start = session.Started.LocalDateTime;
        Period.Text = session.Ended is { } end
            ? $"{start:yyyy-MM-dd HH:mm:ss} 至 " + (start.Date == end.LocalDateTime.Date
                ? $"{end.LocalDateTime:HH:mm:ss}" : $"{end.LocalDateTime:yyyy-MM-dd HH:mm:ss}")
            : session.HasUsage ? $"{start:yyyy-MM-dd HH:mm:ss} 开始" : "本场暂无记录";
        Amount.Text = Money(session.Cost);
        Uncertain.Text = $"用量未确定 {Count(session.Uncertain)} 次" + (session.Uncertain > 0 ? "，未计入预估费用" : "");
        Uncertain.Foreground = session.Uncertain > 0 ? Brushes.SaddleBrown : (Brush)FindResource("Sub");

        var chat = session.Chat;
        var interaction = session.Interaction;
        var preview = session.Preview;
        Row[] rows =
        [
            new("播报类型", "完整播报", "播报字数", "云端合成", "计费字符", "预估费用", Header: true),
            Group("弹幕（含 SC）", chat),
            Group("礼物与上舰", interaction),
            Group("试听", preview),
            new("本场合计", Count(chat.Played + interaction.Played + preview.Played),
                Count(chat.Letters + interaction.Letters + preview.Letters),
                Count(chat.CloudCount + interaction.CloudCount + preview.CloudCount),
                Count(session.Units), Money(session.Cost), Total: true)
        ];
        if (Rows.ItemsSource is not Row[] old || !old.SequenceEqual(rows))
            Rows.ItemsSource = rows;
    }

    private void SelectSession(object sender, SelectionChangedEventArgs e)
    {
        if (refreshing || Sessions.SelectedIndex < 0) return;
        ResetEdits();
        RefreshUsage();
    }

    private void ResetEdits()
    {
        ConfirmPanel.Visibility = EditPanel.Visibility = Visibility.Collapsed;
        PriceSummary.Visibility = Visibility.Visible;
        SessionError.Text = PriceError.Text = "";
    }

    private void CancelClick(object sender, RoutedEventArgs e)
    {
        bool editing = EditPanel.Visibility == Visibility.Visible;
        ResetEdits();
        RefreshUsage();
        (editing ? EditButton : SessionAction).Focus();
    }

    protected override void OnKeyDown(KeyEventArgs e)
    {
        base.OnKeyDown(e);
        if (e.Key != Key.Escape || e.Handled || Sessions.IsDropDownOpen) return;
        if (EditPanel.Visibility == Visibility.Visible || ConfirmPanel.Visibility == Visibility.Visible)
        {
            CancelClick(this, e);
            e.Handled = true;
        }
    }

    private void SessionClick(object sender, RoutedEventArgs e)
    {
        if (Sessions.SelectedIndex > 0)
        {
            Sessions.SelectedIndex = 0;
            return;
        }
        ResetEdits();
        ConfirmText.Text = "将当前场次归入历史，新场次的播报和费用从零开始。" +
            (book.History.Count >= 500 ? "仅保留最近 500 场历史，最早的一场将被移除。" : "");
        ConfirmPanel.Visibility = Visibility.Visible;
        SessionAction.IsEnabled = false;
        CancelSession.Focus();
    }

    private void ConfirmSession(object sender, RoutedEventArgs e)
    {
        if (current != book.Current) { RefreshUsage(); return; }
        if (!book.NewSession())
        {
            RefreshUsage();
            SessionError.Text = book.Warning.Length > 0 ? "未能保存，仍在统计当前场次。" : "请等当前播报结束后再开始新场次。";
            return;
        }
        RefreshUsage();
        changed();
    }

    private void EditClick(object sender, RoutedEventArgs e)
    {
        ResetEdits();
        SessionAction.IsEnabled = book.Current.HasUsage;
        PriceSummary.Visibility = Visibility.Collapsed;
        EditPanel.Visibility = Visibility.Visible;
        PriceInput.Text = Price(book.Current.Price);
        PriceInput.Focus();
        PriceInput.SelectAll();
    }

    private void PriceKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Enter) return;
        e.Handled = true;
        ApplyClick(sender, e);
    }

    private void ApplyClick(object sender, RoutedEventArgs e)
    {
        if (current != book.Current) { RefreshUsage(); return; }
        if (!decimal.TryParse(PriceInput.Text.Trim(), NumberStyles.AllowDecimalPoint,
                CultureInfo.InvariantCulture, out var price) || price is < 0.01m or > 100m)
        {
            PriceError.Text = "请输入 0.01 到 100 之间的单价，例如 1.50。";
            PriceInput.Focus();
            PriceInput.SelectAll();
            return;
        }
        if (!book.SetPrice(price))
        {
            RefreshUsage();
            PriceError.Text = book.Warning.Length > 0 ? "单价保存失败，原单价仍然有效。" : "请等当前播报结束后再修改单价。";
            return;
        }
        ResetEdits();
        RefreshUsage();
        EditButton.Focus();
        changed();
    }
}
