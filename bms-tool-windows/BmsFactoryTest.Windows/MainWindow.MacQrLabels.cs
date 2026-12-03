using System.Collections.ObjectModel;
using System.Windows;

namespace BmsTool.Windows;

public partial class MainWindow
{
    private readonly ObservableCollection<string> _d008MacLabels = new();
    private MacQrLabelsWindow? _macQrLabelsWindow;

    private void ShowD008MacQrLabels_Click(object sender, RoutedEventArgs e)
    {
        if (_macQrLabelsWindow is not null)
        {
            _macQrLabelsWindow.Activate();
            return;
        }

        var window = new MacQrLabelsWindow(_d008MacLabels, ReadD008MacLabelAsync) { Owner = this };
        window.Closed += (_, _) => _macQrLabelsWindow = null;
        _macQrLabelsWindow = window;
        window.Show();
    }

    private async Task<string> ReadD008MacLabelAsync(CancellationToken ct)
    {
        if (_bms is not { } client || _bmsTransport is not (BmsSerialTransport or BmsBleTransport))
            throw new InvalidOperationException("请在主窗口通过直连串口或蓝牙连接一块 D008。");
        if (_otaRunning || _autoReconnectRunning || _parameterBusy || _currentCalibrationOwner is not null)
            throw new InvalidOperationException("请等待当前设备操作结束，再读取 MAC。");

        long generation = _connectionGeneration;
        ulong? connectedAddress = _bmsTransport is BmsBleTransport ? _connectedAddress : null;
        EnsureCurrentConnection(client, generation);
        using var linked = CancellationTokenSource.CreateLinkedTokenSource(ct, _connectionLifetime.Token);
        string mac = await D008MacQrLabel.ReadAsync(client, connectedAddress, linked.Token);
        EnsureCurrentConnection(client, generation);
        linked.Token.ThrowIfCancellationRequested();
        return mac;
    }
}
