using Microsoft.Win32;
using System.Collections.ObjectModel;
using System.Windows;
using System.Windows.Controls;

namespace BmsTool.Windows;

public partial class MacQrLabelsWindow : Window
{
    private readonly ObservableCollection<string> _labels;
    private readonly Func<CancellationToken, Task<string>> _readMac;
    private CancellationTokenSource? _capture;
    private bool _exporting;
    private bool _closed;

    internal MacQrLabelsWindow(ObservableCollection<string> labels, Func<CancellationToken, Task<string>> readMac)
    {
        _labels = labels;
        _readMac = readMac;
        InitializeComponent();
        MacList.ItemsSource = labels;
        MacList.SelectedIndex = labels.Count - 1;
        StatusText.Text = $"已采集 {labels.Count} 块。";
        UpdateButtons();
    }

    protected override void OnClosed(EventArgs e)
    {
        _closed = true;
        _capture?.Cancel();
        base.OnClosed(e);
    }

    private async void Read_Click(object sender, RoutedEventArgs e)
    {
        using var capture = new CancellationTokenSource();
        _capture = capture;
        UpdateButtons();
        StatusText.Text = "正在读取当前 D008 的 MAC…";
        try
        {
            string mac = await _readMac(capture.Token);
            capture.Token.ThrowIfCancellationRequested();
            bool duplicate = _labels.Contains(mac);
            if (!duplicate) _labels.Add(mac);
            MacList.SelectedItem = mac;
            MacList.ScrollIntoView(mac);
            StatusText.Text = duplicate
                ? $"已采集过 {mac}，本批次共 {_labels.Count} 块。"
                : $"已加入 {mac}，本批次共 {_labels.Count} 块。";
        }
        catch (Exception ex)
        {
            if (!_closed)
                StatusText.Text = ex is OperationCanceledException
                    ? "连接已改变，请重新读取。"
                    : $"读取失败：{ex.Message}";
        }
        finally
        {
            _capture = null;
            if (!_closed) UpdateButtons();
        }
    }

    private void MacList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        string? mac = MacList.SelectedItem as string;
        QrPreview.Source = mac is null ? null : D008MacQrLabel.CreateImage(mac);
        PreviewMac.Text = mac ?? "请选择 MAC";
        UpdateButtons();
    }

    private async void ExportSelected_Click(object sender, RoutedEventArgs e)
    {
        if (MacList.SelectedItem is string mac)
            await ExportAsync(new[] { mac });
    }

    private async void ExportAll_Click(object sender, RoutedEventArgs e) =>
        await ExportAsync(_labels.ToArray());

    private async Task ExportAsync(string[] labels)
    {
        var dialog = new OpenFolderDialog { Title = "选择二维码 PNG 保存目录" };
        if (dialog.ShowDialog(this) != true)
            return;
        string folder = dialog.FolderName;

        _exporting = true;
        UpdateButtons();
        StatusText.Text = $"正在导出 {labels.Length} 张二维码…";
        int saved = 0, skipped = 0;
        string? current = null;
        try
        {
            await Task.Run(() =>
            {
                foreach (string mac in labels)
                {
                    current = mac;
                    if (D008MacQrLabel.Export(folder, mac)) saved++;
                    else skipped++;
                }
            });
            if (!_closed)
                StatusText.Text = $"已保存 {saved} 张，跳过同名文件 {skipped} 张。目录 {folder}";
        }
        catch (Exception ex)
        {
            if (!_closed)
                StatusText.Text = $"导出在 {current} 处停止，已保存 {saved} 张，跳过 {skipped} 张。{ex.Message}";
        }
        finally
        {
            _exporting = false;
            if (!_closed) UpdateButtons();
        }
    }

    private void Clear_Click(object sender, RoutedEventArgs e)
    {
        if (MessageBox.Show(this, "清空当前采集列表？", Title, MessageBoxButton.YesNo,
                MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes)
            return;
        _labels.Clear();
        StatusText.Text = "已清空批次。";
    }

    private void UpdateButtons()
    {
        bool idle = _capture is null && !_exporting;
        ReadButton.IsEnabled = idle;
        ExportSelectedButton.IsEnabled = idle && MacList.SelectedItem is string;
        ExportAllButton.IsEnabled = ClearButton.IsEnabled = idle && _labels.Count > 0;
    }
}
