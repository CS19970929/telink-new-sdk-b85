using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Threading;
namespace BmsTool.Windows;

public partial class MainWindow
{
    private readonly LatestConnectionOperation _connectionOperations = new();
    private readonly DispatcherTimer _bleListTimer = new() { Interval = TimeSpan.FromSeconds(1) };
    private CancellationTokenSource? _manualConnectCts;
    private bool _manualConnectionInProgress, _connectionDesired, _bleWindowClosed, _bleScanRunning;
    private long _bleScanGeneration;
    private int _bleRefreshQueued;
    private string? _bleScanProblem;
    private DispatcherTimer? _manualMacAutoConnectTimer;
    private bool _manualMacTextInternal;
    private string? _lastManualMacAutoConnect;
    private ulong? _lastSelectedBleAddress;

    private void InitializeBleDiscoveryUi()
    {
        var view = System.Windows.Data.CollectionViewSource.GetDefaultView(_devices);
        view.GroupDescriptions.Add(new System.Windows.Data.PropertyGroupDescription(nameof(DiscoveredDevice.Category)));
        DeviceList.SelectionChanged += DeviceList_SelectionChanged;
        BleMacAddressBox.TextChanged += BleMacAddressBox_TextChanged;
        PreviewTextInput += Window_PreviewTextInput;
        _manualMacAutoConnectTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(300) };
        _manualMacAutoConnectTimer.Tick += (_, _) =>
        {
            _manualMacAutoConnectTimer?.Stop();
            TryAutoConnectManualMac();
        };
        _bleListTimer.Tick += (_, _) => RefreshBleDeviceList();
        Loaded += (_, _) =>
        {
            _bleListTimer.Start();
            Dispatcher.BeginInvoke(() =>
            {
                if (!_bleWindowClosed && ConnectionModeBox.SelectedIndex == 0 &&
                    BleMacAddressBox is not null && BleMacAddressBox.IsEnabled)
                    BleMacAddressBox.Focus();
            }, DispatcherPriority.Input);
        };
        Closed += (_, _) =>
        {
            _bleWindowClosed = true; _bleListTimer.Stop(); ++_bleScanGeneration;
            _manualMacAutoConnectTimer?.Stop();
            _watcher?.Dispose(); _manualConnectCts?.Cancel(); _connectionOperations.Cancel();
        };
        InitializeBatteryIdentityUi();
    }
    private void StartBleDiscovery()
    {
        if (_manualConnectionInProgress || _connectionOperations.IsBusy)
        {
            BleDiscoveryStatusText.Text = "连接操作尚未结束，请先取消或等待完成。"; return;
        }
        _manualMacAutoConnectTimer?.Stop();
        long generation = ++_bleScanGeneration;
        _watcher?.Dispose();
        _bleScanProblem = null; _bleScanRunning = true;
        var scanner = new BmsBleScanner(_ => { }, msg => AppendLog(msg, "SCAN"));
        _watcher = scanner;
        scanner.DevicesChanged += () => QueueBleRefresh(generation);
        scanner.ScanFailed += message => Dispatcher.BeginInvoke(() =>
        {
            if (generation != _bleScanGeneration || _bleWindowClosed) return;
            _bleScanProblem = message; RefreshBleDeviceList();
        });
        scanner.Start();
        RefreshBleDeviceList();
    }
    private void StopBleDiscovery()
    {
        ++_bleScanGeneration; _bleScanRunning = false;
        _watcher?.Stop();
        RefreshBleDeviceList();
    }
    private void QueueBleRefresh(long generation)
    {
        if (_bleWindowClosed || Interlocked.Exchange(ref _bleRefreshQueued, 1) != 0) return;
        Dispatcher.BeginInvoke(() =>
        {
            Interlocked.Exchange(ref _bleRefreshQueued, 0);
            if (generation == _bleScanGeneration && !_bleWindowClosed) RefreshBleDeviceList();
        });
    }
    private void RefreshBleDeviceList()
    {
        if (_bleWindowClosed || !IsInitialized || BleDiscoveryStatusText is null) return;
        bool serial = IsSerialConnectionMode || IsCanMode || IsOwcMode;
        BleDiscoveryStatusText.Visibility = serial ? Visibility.Collapsed : Visibility.Visible;
        BleManualMacPanel.Visibility = BleDiscoveryStatusText.Visibility;
#if BMS_FACTORY_APP
        ShowHistoryDevicesBox.Visibility = BleDiscoveryStatusText.Visibility;
#endif
        if (serial) return;
        ScanButton.IsEnabled = !_bleScanRunning && !_manualConnectionInProgress &&
            !_connectionOperations.IsBusy && !_otaRunning;
        StopScanButton.IsEnabled = _bleScanRunning;
#if BMS_FACTORY_APP
        var all = _watcher?.Snapshot(true) ?? Array.Empty<DiscoveredDevice>();
        var visible = all.Where(d => d.IsNearby || ShowHistoryDevicesBox.IsChecked == true).ToList();
#else
        var visible = _watcher?.Snapshot().ToList() ?? new List<DiscoveredDevice>();
#endif
        int nearbyCount = visible.Count(d => d.IsNearby);
        if (_connectionMode == ConnectionMode.Ble && _connectedAddress is ulong active && _bmsTransport?.IsConnected == true)
        {
            visible.RemoveAll(d => d.Address == active);
            visible.Insert(0, new(active, _connectedName, 0) { Source = BleDiscoverySource.Connected, LastSeenUtc = null, LastSeenTimestamp = null });
        }
        // An IAP target may stop advertising while the monitoring connection fails.
        // Keep the user's exact selection visible for a direct upgrade or retry.
        var selected = DeviceList.SelectedItem as DiscoveredDevice;
        if (selected is not null && !visible.Any(d => d.Address == selected.Address))
            visible.Insert(0, selected with
            {
                Source = BleDiscoverySource.Selected,
                Rssi = 0,
                LastSeenUtc = null,
                LastSeenTimestamp = null
            });
        foreach (var item in _devices.ToArray())
            if (!visible.Any(d => d.Address == item.Address)) { _devices.Remove(item); _deviceMap.Remove(item.Address); }
        foreach (var item in visible)
        {
            if (!_deviceMap.TryGetValue(item.Address, out var current) || current != item)
                UpsertDevice(item);
        }
        if (selected is not null && _deviceMap.TryGetValue(selected.Address, out var restored))
            DeviceList.SelectedItem = restored;
#if BMS_FACTORY_APP
        int nearby = all.Count(d => d.IsNearby);
        int history = all.Count - nearby;
        string state = _bleScanRunning && _watcher?.IsDiscoveryAvailable == true
            ? (_watcher.IsBroadcastAvailable ? "正在搜索附近设备" : "正在通过系统广播更新搜索（原始广播接口不可用）")
            : _bleScanProblem ?? "搜索已停止";
        BleDiscoveryStatusText.Text = $"{state}\n最近12秒确认发现：{nearby}台；历史记录：{history}台。历史记录不代表在线。\n也可直接输入 MAC 地址连接，无需先搜索。";
        BleDiscoveryStatusText.ToolTip = BleDiscoveryStatusText.Text;
#else
        BleDiscoveryStatusText.Text = _bleScanProblem is not null ? _bleScanProblem :
            _bleScanRunning && _watcher is not null
                ? $"正在搜索附近蓝牙设备，最近 12 秒发现 {nearbyCount} 台。\n可在列表中明确选择后点击“连接”，或直接输入 MAC 地址连接。"
                : _watcher is null
                    ? "尚未搜索附近设备。可点击“搜索”，或直接输入 MAC 地址连接。"
                    : $"搜索已停止，最近 12 秒发现 {nearbyCount} 台（约 12 秒后过期）。\n可重新搜索，或直接输入 MAC 地址连接。";
        BleDiscoveryStatusText.ToolTip = BleDiscoveryStatusText.Text;
#endif
    }
#if BMS_FACTORY_APP
    private void ShowHistoryDevices_Changed(object sender, RoutedEventArgs e) => RefreshBleDeviceList();
#endif

    private void DeviceList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsInitialized || BleMacAddressBox is null) return;
        if (DeviceList.SelectedItem is not DiscoveredDevice device)
        {
            _lastSelectedBleAddress = null;
            return;
        }
        // Background RSSI refreshes replace the selected object with the same
        // MAC. Only a genuinely different selection should refill the box or
        // cancel an auto-connect the user prepared by editing the MAC.
        if (_lastSelectedBleAddress == device.Address) return;
        _lastSelectedBleAddress = device.Address;
        if (BleMacAddressBox.IsKeyboardFocusWithin) return;
        _manualMacAutoConnectTimer?.Stop();
        _lastManualMacAutoConnect = null;
        SetManualMacBoxText(BleAddress.Format(device.Address));
    }

    private void SetManualMacBoxText(string text)
    {
        _manualMacTextInternal = true;
        try { BleMacAddressBox.Text = text; }
        finally { _manualMacTextInternal = false; }
    }

    private void BleMacAddressBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (!IsInitialized || _manualMacTextInternal || _manualMacAutoConnectTimer is null) return;
        _manualMacAutoConnectTimer.Stop();
        _lastManualMacAutoConnect = null;
        if (BleAddress.TryParse(BleMacAddressBox.Text, out _))
            _manualMacAutoConnectTimer.Start();
    }

    private void TryAutoConnectManualMac()
    {
        if (_manualConnectionInProgress || _otaRunning || _connectionOperations.IsBusy) return;
        if (IsOwcMode || IsSerialConnectionMode || IsCanMode) return;
        if (!BleAddress.TryParse(BleMacAddressBox.Text, out ulong address)) return;
        string formatted = BleAddress.Format(address);
        if (string.Equals(_lastManualMacAutoConnect, formatted, StringComparison.OrdinalIgnoreCase)) return;
        AppendLog($"MAC_AUTO_CONNECT address={formatted}", "CONNECT");
        ConnectByManualMac();
    }

    private void BleMacAddressBox_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Enter &&
            !(e.Key == Key.Tab && BleAddress.TryParse(BleMacAddressBox.Text, out _))) return;
        e.Handled = true;
        ConnectByManualMac();
    }

    private void Window_PreviewTextInput(object sender, TextCompositionEventArgs e)
    {
        if (_bleWindowClosed || _otaRunning ||
            IsOwcMode || IsSerialConnectionMode || IsCanMode) return;
        if (MainTabs is null) return;
        if (Keyboard.FocusedElement is DependencyObject focused && IsEditableKeyboardTarget(focused)) return;
        if (string.IsNullOrEmpty(e.Text)) return;
        if (ReferenceEquals(MainTabs.SelectedItem, _batteryIdentityTab))
        {
            RouteBatteryIdentityScannerText(e.Text);
            e.Handled = true;
            return;
        }
        if (!ReferenceEquals(MainTabs.SelectedItem, RealtimeTab)) return;
        AppendScannerMacText(e.Text);
        e.Handled = true;
    }

    private void AppendScannerMacText(string text)
    {
        BleMacAddressBox.Focus();
        if (!string.IsNullOrEmpty(BleMacAddressBox.Text)) SetManualMacBoxText(string.Empty);
        BleMacAddressBox.AppendText(text);
        BleMacAddressBox.CaretIndex = BleMacAddressBox.Text.Length;
    }

    private static bool IsEditableKeyboardTarget(DependencyObject focused) =>
        focused is TextBoxBase or PasswordBox ||
        focused is ComboBox { IsEditable: true };

    private void BleMacConnectButton_Click(object sender, RoutedEventArgs e) => ConnectByManualMac();

    private void ConnectByManualMac()
    {
        _manualMacAutoConnectTimer?.Stop();
        if (IsOwcMode || IsSerialConnectionMode || IsCanMode)
        {
            ConnectionText.Text = "请先选择蓝牙通信方式，再输入 MAC 地址连接。";
            return;
        }
        if (_otaRunning || _manualConnectionInProgress) return;
        string text = BleMacAddressBox.Text?.Trim() ?? string.Empty;
        if (string.IsNullOrWhiteSpace(text)) return;
        if (!BleAddress.TryParse(text, out ulong address))
        {
            _lastManualMacAutoConnect = null;
            ConnectionText.ToolTip = null;
            ConnectionText.Text = "MAC 地址格式无效。请输入 6 组十六进制地址，例如 A4:C1:38:00:30:CF。";
            BleMacAddressBox.Focus();
            BleMacAddressBox.SelectAll();
            return;
        }
        string formatted = BleAddress.Format(address);
        SetManualMacBoxText(formatted);
        _lastManualMacAutoConnect = formatted;
        ConnectBleAddress(address);
        PrepareManualMacInputForNextScan();
    }

    private void ConnectBleAddress(ulong address)
    {
        string formatted = BleAddress.Format(address);
        DiscoveredDevice? known = _watcher?.Snapshot(true).FirstOrDefault(d => d.Address == address)
            ?? _devices.FirstOrDefault(d => d.Address == address);
        string name = known is not null && !string.IsNullOrWhiteSpace(known.Name) ? known.Name : formatted;
        var target = new DiscoveredDevice(address, name, known?.Rssi ?? 0)
        {
            Source = BleDiscoverySource.Selected,
            LastSeenUtc = null,
            LastSeenTimestamp = null
        };
        UpsertDevice(target);
        DeviceList.SelectedItem = target;
        AppendLog($"MAC_DIRECT_CONNECT address={formatted}; name='{name}'", "CONNECT");
        // Reuse the edition-specific explicit-selection connection flow.
        ConnectButton_Click(this, new RoutedEventArgs());
    }

    private void PrepareManualMacInputForNextScan()
    {
        if (_bleWindowClosed || IsOwcMode || IsSerialConnectionMode || IsCanMode) return;
        _manualMacAutoConnectTimer?.Stop();
        _lastManualMacAutoConnect = null;
        SetManualMacBoxText(string.Empty);
        if (BleMacAddressBox.IsEnabled) BleMacAddressBox.Focus();
    }

    private void CompleteManualBleConnectionUi()
    {
        OnBatteryIdentityConnectionCompleted();
        if (_bleWindowClosed || IsOwcMode || IsSerialConnectionMode || IsCanMode) return;
        if (MainTabs is null || !ReferenceEquals(MainTabs.SelectedItem, RealtimeTab)) return;
        bool hasNextScan = BleAddress.TryParse(BleMacAddressBox.Text, out _);
        if (!hasNextScan)
        {
            _manualMacAutoConnectTimer?.Stop();
            _lastManualMacAutoConnect = null;
            SetManualMacBoxText(string.Empty);
        }
        if (BleMacAddressBox.IsEnabled && !BleMacAddressBox.IsKeyboardFocusWithin)
            BleMacAddressBox.Focus();
        if (hasNextScan) TryAutoConnectManualMac();
    }
    private async void CancelConnection_Click(object sender, RoutedEventArgs e)
    {
        CancelConnectionButton.IsEnabled = false;
        _connectionDesired = false; _pollTimer.Stop();
        _manualConnectCts?.Cancel(); _connectionOperations.Cancel();
        ConnectionText.ToolTip = null;
        ConnectionText.Text = IsCanMode || IsSerialConnectionMode
            ? "正在取消连接，等待串口操作退出…"
            : "正在取消连接，等待 Windows 蓝牙查询结束…";
        try
        {
            await DisposeBmsAsync();
            _connectedAddress = null; _connectedSerialPort = null;
            ConnectionText.Text = "连接已取消";
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { if (!_bleWindowClosed) ShowError("取消连接失败", ex); }
        RefreshBleDeviceList();
    }
    private async Task<bool> ConnectBmsInternalAsync(ulong address, CancellationToken ct = default, bool allowIapOnly = false)
    {
        _connectionDesired = true;
        CancelConnectionButton.IsEnabled = true;
        try { return await _connectionOperations.RunAsync(token => ConnectBmsOnceAsync(address, token, allowIapOnly), ct); }
        finally { if (!_manualConnectionInProgress && !_connectionOperations.IsBusy) CancelConnectionButton.IsEnabled = false; }
    }
    private Task ConnectSerialInternalAsync(string portName, int baudRate, CancellationToken ct = default)
    {
        _connectionDesired = true;
        return _connectionOperations.RunAsync(async token => { await ConnectSerialOnceAsync(portName, baudRate, token); return true; }, ct);
    }
    private Task DisposeBmsAsync()
    {
        _connectionDesired = false; _manualConnectCts?.Cancel();
        return _connectionOperations.RunAsync(async _ => { await DisposeBmsCoreAsync(); return true; });
    }
}
