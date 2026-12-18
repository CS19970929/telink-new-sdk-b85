using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Threading;
using Microsoft.Win32;

namespace BmsTool.Windows;

public sealed class BatteryIdentityHistoryRow
{
    public string Time { get; set; } = string.Empty;
    public string Mac { get; set; } = string.Empty;
    public string Sn { get; set; } = string.Empty;
    public string Result { get; set; } = string.Empty;
    public string Message { get; set; } = string.Empty;
}

public partial class MainWindow
{
    private enum BatteryIdentityStep
    {
        WaitingForMac,
        Connecting,
        ReadingCurrentSn,
        WaitingForSn,
        Writing
    }

    private TabItem? _batteryIdentityTab;
    private TextBox? _identityMacBox;
    private TextBox? _identitySnBox;
    private TextBlock? _identityStepText;
    private TextBlock? _identityStatusText;
    private TextBlock? _identityDeviceText;
    private TextBlock? _identityHistoryStatusText;
    private CheckBox? _identityAutoWriteCheckBox;
    private Button? _identityWriteButton;
    private Button? _identityUseCurrentButton;
    private TextBox? _identitySearchBox;
    private DataGrid? _identityHistoryGrid;
    private DispatcherTimer? _identityMacTimer;
    private DispatcherTimer? _identitySnTimer;
    private BatteryIdentityStep _identityStep = BatteryIdentityStep.WaitingForMac;
    private bool _identityConnecting;
    private bool _identityReadingCurrentSn;
    private bool _identityWriting;
    private bool _identityTextInternal;
    private string _identityExpectedMac = string.Empty;
    private string _identityCurrentMac = string.Empty;
    private string _identityCurrentSn = string.Empty;
    private bool _identityCurrentSnKnown;
    private DeviceIdentity? _identityLastIdentity;
    private string? _identityLastBuildDisplay;
    private readonly BatteryIdentityStore _batteryIdentityStore = new();

    private void InitializeBatteryIdentityUi()
    {
        var root = new StackPanel { Margin = new Thickness(16) };
        root.Children.Add(new TextBlock
        {
            Text = "扫码流程：① 扫描电池蓝牙二维码自动连接 → ② 扫描电池身份条码，首次写入且数据库查重通过后自动写入 SN。SN 区分大小写，本软件预留 50 字节；当前 BMS 固件 SN 字段最多写入 32 字节，超过时会拒绝写入并提示，等待固件升级后再开放。",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 10)
        });

        _identityStepText = new TextBlock
        {
            FontSize = 16,
            FontWeight = FontWeights.Bold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 10)
        };
        root.Children.Add(_identityStepText);

        var flowGroup = new GroupBox
        {
            Header = "电池身份写入",
            Margin = new Thickness(0, 0, 0, 12),
            Style = TryFindResource("CustomerGroupBox") as Style
        };
        var flowPanel = new StackPanel { Margin = new Thickness(12) };
        flowGroup.Content = flowPanel;

        var macRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 6) };
        macRow.Children.Add(new TextBlock
        {
            Text = "蓝牙 MAC：",
            Width = 90,
            VerticalAlignment = VerticalAlignment.Center
        });
        _identityMacBox = new TextBox
        {
            Width = 380,
            Height = 32,
            FontSize = 16,
            MaxLength = 32,
            ToolTip = "第 1 步：扫描电池蓝牙二维码，或手动输入 6 组十六进制 MAC。"
        };
        _identityMacBox.TextChanged += IdentityMacBox_TextChanged;
        _identityMacBox.KeyDown += IdentityMacBox_KeyDown;
        macRow.Children.Add(_identityMacBox);
        flowPanel.Children.Add(macRow);

        var snRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 6) };
        snRow.Children.Add(new TextBlock
        {
            Text = "电池 SN：",
            Width = 90,
            VerticalAlignment = VerticalAlignment.Center
        });
        _identitySnBox = new TextBox
        {
            Width = 380,
            Height = 32,
            FontSize = 16,
            MaxLength = BatteryIdentityRules.MaxApplicationSnBytes,
            ToolTip = "第 2 步：扫描电池身份条码。建议扫码枪发送 Enter 后缀。"
        };
        _identitySnBox.TextChanged += IdentitySnBox_TextChanged;
        _identitySnBox.KeyDown += IdentitySnBox_KeyDown;
        snRow.Children.Add(_identitySnBox);
        flowPanel.Children.Add(snRow);

        _identityAutoWriteCheckBox = new CheckBox
        {
            Content = "扫描 SN 后自动写入（仅设备当前无有效 SN 且数据库唯一时自动执行）",
            IsChecked = true,
            Margin = new Thickness(0, 4, 0, 6)
        };
        flowPanel.Children.Add(_identityAutoWriteCheckBox);

        var buttons = new WrapPanel { Margin = new Thickness(0, 2, 0, 4) };
        _identityWriteButton = new Button
        {
            Content = "立即写入 SN",
            Margin = new Thickness(0, 0, 8, 6),
            Padding = new Thickness(12, 5, 12, 5),
            Style = TryFindResource("CustomerButton") as Style
        };
        _identityWriteButton.Click += async (_, _) => await WriteIdentitySnFromUiAsync(automatic: false);
        buttons.Children.Add(_identityWriteButton);
        _identityUseCurrentButton = new Button
        {
            Content = "读取当前设备 SN",
            Margin = new Thickness(0, 0, 8, 6),
            Padding = new Thickness(12, 5, 12, 5),
            Style = TryFindResource("CustomerButton") as Style
        };
        _identityUseCurrentButton.Click += async (_, _) => await UseCurrentBleDeviceForIdentityAsync();
        buttons.Children.Add(_identityUseCurrentButton);
        flowPanel.Children.Add(buttons);

        _identityStatusText = new TextBlock
        {
            Text = "等待扫描蓝牙 MAC 二维码。",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 6, 0, 4)
        };
        flowPanel.Children.Add(_identityStatusText);
        _identityDeviceText = new TextBlock
        {
            Text = "尚未连接设备。",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 4, 0, 0)
        };
        flowPanel.Children.Add(_identityDeviceText);
        root.Children.Add(flowGroup);

        var historyGroup = new GroupBox
        {
            Header = "电池身份记录",
            Margin = new Thickness(0, 0, 0, 12),
            Style = TryFindResource("CustomerGroupBox") as Style
        };
        var historyPanel = new StackPanel { Margin = new Thickness(12) };
        historyGroup.Content = historyPanel;
        var searchRow = new WrapPanel { Margin = new Thickness(0, 0, 0, 6) };
        searchRow.Children.Add(new TextBlock
        {
            Text = "搜索：",
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 6, 0)
        });
        _identitySearchBox = new TextBox
        {
            Width = 260,
            Height = 30,
            Margin = new Thickness(0, 0, 8, 6),
            ToolTip = "按 MAC、SN、结果或说明搜索电池身份记录。"
        };
        _identitySearchBox.TextChanged += (_, _) => RefreshBatteryIdentityHistory();
        searchRow.Children.Add(_identitySearchBox);
        var exportRecords = new Button
        {
            Content = "导出电池台账 CSV",
            Margin = new Thickness(0, 0, 8, 6),
            Padding = new Thickness(10, 4, 10, 4),
            Style = TryFindResource("CustomerButton") as Style
        };
        exportRecords.Click += (_, _) => ExportBatteryIdentityCsv(events: false);
        searchRow.Children.Add(exportRecords);
        var exportEvents = new Button
        {
            Content = "导出历史事件 CSV",
            Margin = new Thickness(0, 0, 8, 6),
            Padding = new Thickness(10, 4, 10, 4),
            Style = TryFindResource("CustomerButton") as Style
        };
        exportEvents.Click += (_, _) => ExportBatteryIdentityCsv(events: true);
        searchRow.Children.Add(exportEvents);
        var adminButton = new Button
        {
            Content = "管理员清空身份库",
            Margin = new Thickness(0, 0, 0, 6),
            Padding = new Thickness(10, 4, 10, 4),
            Style = TryFindResource("CustomerButton") as Style
        };
        adminButton.Click += async (_, _) => await ClearBatteryIdentityDatabaseAsync();
        searchRow.Children.Add(adminButton);
        historyPanel.Children.Add(searchRow);
        _identityHistoryStatusText = new TextBlock
        {
            Text = "身份记录：0 条",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 6)
        };
        historyPanel.Children.Add(_identityHistoryStatusText);
        _identityHistoryGrid = new DataGrid
        {
            AutoGenerateColumns = false,
            IsReadOnly = true,
            CanUserAddRows = false,
            CanUserDeleteRows = false,
            CanUserReorderColumns = false,
            HeadersVisibility = DataGridHeadersVisibility.Column,
            SelectionMode = DataGridSelectionMode.Single,
            Height = 220,
            Margin = new Thickness(0, 0, 0, 4)
        };
        _identityHistoryGrid.Columns.Add(new DataGridTextColumn
        {
            Header = "时间",
            Binding = new Binding(nameof(BatteryIdentityHistoryRow.Time)),
            Width = 135
        });
        _identityHistoryGrid.Columns.Add(new DataGridTextColumn
        {
            Header = "MAC",
            Binding = new Binding(nameof(BatteryIdentityHistoryRow.Mac)),
            Width = 130
        });
        _identityHistoryGrid.Columns.Add(new DataGridTextColumn
        {
            Header = "SN",
            Binding = new Binding(nameof(BatteryIdentityHistoryRow.Sn)),
            Width = 160
        });
        _identityHistoryGrid.Columns.Add(new DataGridTextColumn
        {
            Header = "结果",
            Binding = new Binding(nameof(BatteryIdentityHistoryRow.Result)),
            Width = 80
        });
        _identityHistoryGrid.Columns.Add(new DataGridTextColumn
        {
            Header = "说明",
            Binding = new Binding(nameof(BatteryIdentityHistoryRow.Message)),
            Width = 260
        });
        historyPanel.Children.Add(_identityHistoryGrid);
        root.Children.Add(historyGroup);

        var scroll = new ScrollViewer
        {
            Content = root,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto
        };
        _batteryIdentityTab = new TabItem { Header = "电池身份", Content = scroll };
        MainTabs.Items.Insert(1, _batteryIdentityTab);
        MainTabs.SelectionChanged += BatteryIdentityTab_SelectionChanged;
        _identityMacTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(300) };
        _identityMacTimer.Tick += (_, _) =>
        {
            _identityMacTimer!.Stop();
            TryBeginIdentityMacConnection();
        };
        _identitySnTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(800) };
        _identitySnTimer.Tick += async (_, _) =>
        {
            _identitySnTimer!.Stop();
            if (_identityAutoWriteCheckBox?.IsChecked == true)
                await WriteIdentitySnFromUiAsync(automatic: true);
        };
        Closed += (_, _) =>
        {
            _identityMacTimer?.Stop();
            _identitySnTimer?.Stop();
        };
        UpdateBatteryIdentityStepUi();
        RefreshBatteryIdentityHistory();
        RefreshBatteryIdentityDeviceInfo();
        FocusBatteryIdentityActiveInput();
    }

    private void BatteryIdentityTab_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!ReferenceEquals(e.OriginalSource, MainTabs)) return;
        if (MainTabs.SelectedItem is not TabItem tab || !ReferenceEquals(tab, _batteryIdentityTab)) return;
        if (_identityStep is BatteryIdentityStep.WaitingForSn or BatteryIdentityStep.ReadingCurrentSn &&
            (_bms is null || _bmsTransport?.IsConnected != true))
        {
            _identityStep = BatteryIdentityStep.WaitingForMac;
            UpdateBatteryIdentityStepUi();
        }
        RefreshBatteryIdentityDeviceInfo();
        RefreshBatteryIdentityHistory();
        FocusBatteryIdentityActiveInput();
    }

    private void RouteBatteryIdentityScannerText(string text)
    {
        if (string.IsNullOrEmpty(text)) return;
        TextBox? target = _identityStep switch
        {
            BatteryIdentityStep.WaitingForMac => _identityMacBox,
            BatteryIdentityStep.WaitingForSn => _identitySnBox,
            _ => null
        };
        if (target is null) return;
        target.Focus();
        SetIdentityBoxText(target, string.Empty);
        target.AppendText(text);
        target.CaretIndex = target.Text.Length;
    }

    private async Task UseCurrentBleDeviceForIdentityAsync()
    {
        if (_identityStep is BatteryIdentityStep.Connecting or BatteryIdentityStep.Writing or
            BatteryIdentityStep.ReadingCurrentSn)
            return;
        var client = _bms;
        if (client is null || _bmsTransport?.IsConnected != true || _connectedAddress is not ulong address)
        {
            SetIdentityStatus("当前没有已连接的蓝牙 BMS，请先扫描蓝牙 MAC。");
            _identityStep = BatteryIdentityStep.WaitingForMac;
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            return;
        }
        _identityCurrentMac = BleAddress.Format(address);
        _identityCurrentSnKnown = false;
        _identityStep = BatteryIdentityStep.ReadingCurrentSn;
        UpdateBatteryIdentityStepUi();
        await RefreshBatteryIdentityCurrentSnAsync(transitionToSnStep: true);
    }

    private void IdentityMacBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_identityTextInternal) return;
        _identityMacTimer?.Stop();
        if (_identityStep != BatteryIdentityStep.WaitingForMac) return;
        if (_identityMacBox is null) return;
        string text = BatteryIdentityRules.NormalizeScannedText(_identityMacBox.Text);
        if (BleAddress.TryParse(text, out _))
            _identityMacTimer?.Start();
    }

    private void IdentityMacBox_KeyDown(object sender, KeyEventArgs e)
    {
        bool enter = e.Key == Key.Enter;
        bool tabSuffix = e.Key == Key.Tab &&
            BleAddress.TryParse(_identityMacBox?.Text ?? string.Empty, out _);
        if (!enter && !tabSuffix) return;
        e.Handled = true;
        _identityMacTimer?.Stop();
        TryBeginIdentityMacConnection();
    }

    private void TryBeginIdentityMacConnection()
    {
        if (_identityStep != BatteryIdentityStep.WaitingForMac || _identityConnecting) return;
        if (_identityMacBox is null) return;
        string text = BatteryIdentityRules.NormalizeScannedText(_identityMacBox.Text);
        if (text.Length == 0) return;
        if (!BleAddress.TryParse(text, out ulong address))
        {
            SetIdentityStatus("MAC 地址格式无效，请输入或扫描 6 组十六进制地址，例如 A4:C1:38:00:30:CF。");
            _identityMacBox.Focus();
            _identityMacBox.SelectAll();
            return;
        }
        if (_otaRunning || _manualConnectionInProgress || IsOwcMode || IsSerialConnectionMode || IsCanMode)
        {
            SetIdentityStatus("设备正忙或当前不是蓝牙模式，请稍后再扫描 MAC。");
            return;
        }
        _identityExpectedMac = BleAddress.Format(address);
        _identityConnecting = true;
        _identityStep = BatteryIdentityStep.Connecting;
        SetIdentityBoxText(_identityMacBox, _identityExpectedMac);
        SetIdentityStatus($"正在连接 {_identityExpectedMac}，请稍候…");
        UpdateBatteryIdentityStepUi();
        AppendLog($"IDENTITY_MAC_CONNECT address={_identityExpectedMac}", "IDENTITY");
        ConnectBleAddress(address);
    }

    private void OnBatteryIdentityConnectionCompleted()
    {
        if (!_identityConnecting) return;
        _identityConnecting = false;
        bool connected = _bms is not null && _bmsTransport?.IsConnected == true &&
            _connectedAddress is ulong address &&
            string.Equals(BleAddress.Format(address), _identityExpectedMac, StringComparison.OrdinalIgnoreCase);
        if (!connected)
        {
            _identityStep = BatteryIdentityStep.WaitingForMac;
            SetIdentityStatus("蓝牙连接失败，请检查 BMS 是否广播后重新扫描蓝牙 MAC。");
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            return;
        }
        _identityCurrentMac = _identityExpectedMac;
        _identityCurrentSnKnown = false;
        _identityCurrentSn = string.Empty;
        _identityStep = BatteryIdentityStep.ReadingCurrentSn;
        SetIdentityStatus("已连接，正在读取当前 BMS SN…");
        UpdateBatteryIdentityStepUi();
        _ = RefreshBatteryIdentityCurrentSnAsync(transitionToSnStep: true);
    }

    private async Task RefreshBatteryIdentityCurrentSnAsync(bool transitionToSnStep)
    {
        if (_identityReadingCurrentSn) return;
        var client = _bms;
        if (client is null || _bmsTransport?.IsConnected != true)
        {
            _identityStep = BatteryIdentityStep.WaitingForMac;
            SetIdentityStatus("设备已断开，请重新扫描蓝牙 MAC。");
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            return;
        }
        if (_parameterBusy || _diagBusy || _otaRunning || _eventLogReadInProgress ||
            _shBusy || ShFactoryBusy() || _autoReconnectRunning || _identityWriting)
        {
            if (transitionToSnStep)
            {
                _identityStep = BatteryIdentityStep.WaitingForSn;
                SetIdentityStatus("设备正忙，未能读取当前 SN；写入前会重新核对当前 SN。");
                UpdateBatteryIdentityStepUi();
                FocusBatteryIdentityActiveInput();
            }
            return;
        }
        _identityReadingCurrentSn = true;
        long generation = _connectionGeneration;
        _parameterBusy = true;
        _diagBusy = true;
        _eventLogReadInProgress = true;
        _pollTimer.Stop();
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(_connectionLifetime.Token);
        timeout.CancelAfter(TimeSpan.FromSeconds(15));
        try
        {
            await WaitForCommunicationIdleAsync();
            EnsureCurrentConnection(client, generation);
            string sn = await BatteryIdentityProtocol.ReadSnAsync(client, timeout.Token);
            if (generation != _connectionGeneration || !ReferenceEquals(client, _bms)) return;
            _identityCurrentSn = sn;
            _identityCurrentSnKnown = true;
            if (transitionToSnStep) _identityStep = BatteryIdentityStep.WaitingForSn;
            SetIdentityStatus($"已连接。当前 BMS SN：{(sn.Length == 0 ? "（空）" : sn)}；请扫描电池身份条码。");
            RefreshBatteryIdentityDeviceInfo();
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
        }
        catch (Exception) when (generation != _connectionGeneration) { }
        catch (NotSupportedException ex)
        {
            _identityCurrentSnKnown = false;
            _identityStep = BatteryIdentityStep.WaitingForMac;
            SetIdentityStatus(ex.Message);
            RefreshBatteryIdentityDeviceInfo();
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            AppendLog($"IDENTITY_READ_UNSUPPORTED {ex.Message}", "IDENTITY");
        }
        catch (Exception ex)
        {
            if (transitionToSnStep) _identityStep = BatteryIdentityStep.WaitingForSn;
            SetIdentityStatus($"读取当前 SN 失败：{ex.Message}；写入前会重新核对。");
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            AppendLog($"IDENTITY_READ_FAILED {ex.GetType().Name}: {ex.Message}", "IDENTITY");
        }
        finally
        {
            _parameterBusy = false;
            _diagBusy = false;
            _eventLogReadInProgress = false;
            _identityReadingCurrentSn = false;
            if (generation == _connectionGeneration) StartAutomaticRefresh();
        }
    }

    private void IdentitySnBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_identityTextInternal) return;
        _identitySnTimer?.Stop();
        if (_identityStep != BatteryIdentityStep.WaitingForSn) return;
        if (_identityAutoWriteCheckBox?.IsChecked != true) return;
        if (_identitySnBox is null) return;
        string text = BatteryIdentityRules.NormalizeScannedText(_identitySnBox.Text);
        if (text.Length > 0) _identitySnTimer?.Start();
    }

    private void IdentitySnBox_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key is not (Key.Enter or Key.Tab)) return;
        e.Handled = true;
        _identitySnTimer?.Stop();
        if (_identityAutoWriteCheckBox?.IsChecked == true)
            _ = WriteIdentitySnFromUiAsync(automatic: true);
        else
            SetIdentityStatus("已扫描 SN；自动写入已关闭，请确认后点击“立即写入 SN”。");
    }

    private async Task WriteIdentitySnFromUiAsync(bool automatic)
    {
        if (_identityStep != BatteryIdentityStep.WaitingForSn || _identityWriting ||
            _identityReadingCurrentSn)
        {
            if (_identityStep is BatteryIdentityStep.Connecting or BatteryIdentityStep.ReadingCurrentSn)
                SetIdentityStatus("正在连接或读取当前 SN，请稍候。");
            return;
        }
        _identitySnTimer?.Stop();
        string sn = BatteryIdentityRules.NormalizeScannedText(_identitySnBox?.Text);
        if (!BatteryIdentityRules.TryValidateSn(sn, out sn, out string validationError))
        {
            SetIdentityStatus(validationError);
            _identitySnBox?.Focus();
            _identitySnBox?.SelectAll();
            return;
        }
        var client = _bms;
        if (client is null || _bmsTransport?.IsConnected != true || _connectedAddress is not ulong activeAddress)
        {
            _identityStep = BatteryIdentityStep.WaitingForMac;
            SetIdentityStatus("设备未连接，请重新扫描蓝牙 MAC。");
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            return;
        }
        string mac = BleAddress.Format(activeAddress);
        if (_identityCurrentMac.Length > 0 &&
            !string.Equals(_identityCurrentMac, mac, StringComparison.OrdinalIgnoreCase))
        {
            _identityStep = BatteryIdentityStep.WaitingForMac;
            SetIdentityStatus("当前连接已改变，请重新扫描蓝牙 MAC。");
            UpdateBatteryIdentityStepUi();
            FocusBatteryIdentityActiveInput();
            return;
        }
        if (_parameterBusy || _diagBusy || _otaRunning || _eventLogReadInProgress ||
            _shBusy || ShFactoryBusy() || _autoReconnectRunning)
        {
            SetIdentityStatus("设备正忙，请等待当前操作完成后再写入 SN。");
            return;
        }
        if (automatic && BleAddress.TryParse(sn, out _))
        {
            MessageBoxResult macLike = MessageBox.Show(this,
                $"扫描内容“{sn}”看起来是蓝牙 MAC 地址。\n\n请确认这是要写入的电池 SN，必须点击“是”才会继续。",
                "确认 SN", MessageBoxButton.YesNo, MessageBoxImage.Warning);
            if (macLike != MessageBoxResult.Yes)
            {
                SetIdentityStatus("已取消：输入内容看起来像蓝牙 MAC，未写入。");
                _identitySnBox?.Focus();
                _identitySnBox?.SelectAll();
                return;
            }
        }
        _identityWriting = true;
        _identityStep = BatteryIdentityStep.Writing;
        SetIdentityStatus("正在核对设备、查重并写入 SN…");
        UpdateBatteryIdentityStepUi();
        long generation = _connectionGeneration;
        bool reserved = false;
        string oldSn = string.Empty;
        bool overwrite = false;
        _parameterBusy = true;
        _diagBusy = true;
        _eventLogReadInProgress = true;
        _pollTimer.Stop();
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(_connectionLifetime.Token);
        timeout.CancelAfter(TimeSpan.FromSeconds(75));
        try
        {
            await WaitForCommunicationIdleAsync();
            EnsureCurrentConnection(client, generation);
            string currentSn = await BatteryIdentityProtocol.ReadSnAsync(client, timeout.Token);
            if (generation != _connectionGeneration || !ReferenceEquals(client, _bms)) return;
            _identityCurrentSn = currentSn;
            _identityCurrentSnKnown = true;
            BatteryIdentityLookup lookup = _batteryIdentityStore.Lookup(mac, sn);
            if (lookup.SameSn is not null &&
                !string.Equals(lookup.SameSn.Mac, mac, StringComparison.OrdinalIgnoreCase))
            {
                RecordIdentityEvent(mac, string.Empty, string.Empty, "重复拒绝", sn,
                    $"SN 已绑定到其他电池（MAC {lookup.SameSn.Mac}），严格禁止重复写入。");
                ShowIdentityBlocked(
                    $"SN “{sn}” 已被其他电池使用，严格禁止重复写入。\n\n已绑定 MAC：{lookup.SameSn.Mac}\n请核对电池条码；本次未发送任何写入。");
                ResetBatteryIdentityForNextMac($"SN 重复，已拒绝：{sn}；请重新扫描下一台蓝牙 MAC。");
                return;
            }
            if (sn.Length > BatteryIdentityRules.CurrentDeviceSnBytes)
            {
                string capacityMessage =
                    $"SN 长度为 {sn.Length} 字节，当前 BMS 固件 SN 字段最多 {BatteryIdentityRules.CurrentDeviceSnBytes} 字节，本次未写入。等待 BMS 固件升级支持 50 字节后再写入超过 32 字节的 SN。";
                SetIdentityStatus(capacityMessage);
                RecordIdentityEvent(mac, string.Empty, oldSn, "未写入", sn, capacityMessage);
                ResetBatteryIdentityForNextMac(capacityMessage);
                return;
            }
            bool deviceSnPlaceholder = BatteryIdentityRules.IsPlaceholderSn(currentSn, mac);
            bool sameAsDevice = string.Equals(currentSn, sn, StringComparison.Ordinal);
            BatteryIdentityRecord? sameMacRecord = lookup.SameMac;
            bool sameMacDifferentSn = sameMacRecord is not null &&
                !string.IsNullOrEmpty(sameMacRecord.Sn) &&
                !string.Equals(sameMacRecord.Sn, sn, StringComparison.Ordinal);
            bool sameSnPending = lookup.SameSn is not null &&
                string.Equals(lookup.SameSn.Mac, mac, StringComparison.OrdinalIgnoreCase) &&
                !string.Equals(lookup.SameSn.Status, "written", StringComparison.OrdinalIgnoreCase);
            bool sameSnWrittenButDeviceMismatch = lookup.SameSn is not null &&
                string.Equals(lookup.SameSn.Mac, mac, StringComparison.OrdinalIgnoreCase) &&
                string.Equals(lookup.SameSn.Status, "written", StringComparison.OrdinalIgnoreCase);
            if (sameSnPending && !sameAsDevice)
            {
                // Do not silently overwrite an uncertain prior result; require admin confirmation below.
                overwrite = true;
            }
            if (sameSnWrittenButDeviceMismatch && !sameAsDevice)
            {
                // Local history says this SN was written, but the device does not currently report it.
                // Do not silently repeat a Flash write; administrator confirmation is required.
                overwrite = true;
            }
            if (sameAsDevice)
            {
                _batteryIdentityStore.Update(db =>
                {
                    UpsertIdentityRecord(db, mac, sn, currentSn, "written", "设备 SN 已与该 SN 一致；未重复写入");
                    db.Events.Add(new BatteryIdentityEvent
                    {
                        TimestampUtc = DateTimeOffset.UtcNow,
                        Mac = mac,
                        Sn = sn,
                        OldSn = currentSn,
                        Result = "已存在",
                        Hardware = _identityLastIdentity?.Hardware ?? string.Empty,
                        Software = _identityLastIdentity?.Software ?? string.Empty,
                        BuildId = _identityLastBuildDisplay ?? string.Empty,
                        Message = "设备当前 SN 已是该值；未发送写入。"
                    });
                    return 0;
                });
                MessageBox.Show(this,
                    $"该电池当前 SN 已经是“{sn}”。\n本次未重复写入，记录已保留。",
                    "电池身份", MessageBoxButton.OK, MessageBoxImage.Information);
                ResetBatteryIdentityForNextMac($"该电池已经是 SN：{sn}；无需重复写入。请扫描下一台 MAC。");
                return;
            }
            bool isOverwrite = !deviceSnPlaceholder || sameMacDifferentSn || overwrite;
            if (isOverwrite)
            {
                string oldDescription = string.IsNullOrEmpty(currentSn) ? "（空）" : currentSn;
                if (!await VerifyAdminPasswordAsync(
                        $"将覆盖电池 SN，需要管理员确认：\nMAC：{mac}\n旧 SN：{oldDescription}\n新 SN：{sn}\n\n请输入管理员密码。"))
                {
                    ResetBatteryIdentityForNextMac("未通过管理员确认，SN 未写入。");
                    return;
                }
                overwrite = true;
            }
            oldSn = currentSn;
            // Reserve this SN in the local identity store before writing to the BMS.
            _batteryIdentityStore.Update(db =>
            {
                BatteryIdentityRecord? duplicate = db.Batteries.FirstOrDefault(x =>
                    string.Equals(x.Sn, sn, StringComparison.Ordinal) &&
                    !string.Equals(x.Mac, mac, StringComparison.OrdinalIgnoreCase));
                if (duplicate is not null)
                    throw new IOException($"SN 已被其他电池占用：{duplicate.Mac}");
                UpsertIdentityRecord(db, mac, sn, currentSn, "writing", "正在写入 BMS SN");
                db.Events.Add(new BatteryIdentityEvent
                {
                    TimestampUtc = DateTimeOffset.UtcNow,
                    Mac = mac,
                    Sn = sn,
                    OldSn = currentSn,
                    Result = "写入中",
                    Hardware = _identityLastIdentity?.Hardware ?? string.Empty,
                    Software = _identityLastIdentity?.Software ?? string.Empty,
                    BuildId = _identityLastBuildDisplay ?? string.Empty,
                    Message = overwrite ? "管理员确认覆盖；开始写入。" : "开始首次写入。"
                });
                return 0;
            });
            reserved = true;
            if (client.IsC073 || client.UsesC060Protocol)
                await client.WriteC060IdentityAsync(0xFFF0, sn, timeout.Token);
            else
                await client.WriteD008SerialAsync(sn, timeout.Token);
            timeout.Token.ThrowIfCancellationRequested();
            string readback = await BatteryIdentityProtocol.ReadSnAsync(client, timeout.Token);
            if (!string.Equals(readback, sn, StringComparison.Ordinal))
                throw new IOException($"SN 读回不一致：期望“{sn}”，设备报告“{readback}”。");
            _identityCurrentSn = readback;
            _identityCurrentSnKnown = true;
            _batteryIdentityStore.Update(db =>
            {
                UpsertIdentityRecord(db, mac, sn, readback, "written", "写入并读回确认");
                db.Events.Add(new BatteryIdentityEvent
                {
                    TimestampUtc = DateTimeOffset.UtcNow,
                    Mac = mac,
                    Sn = sn,
                    OldSn = oldSn,
                    Result = "成功",
                    Hardware = _identityLastIdentity?.Hardware ?? string.Empty,
                    Software = _identityLastIdentity?.Software ?? string.Empty,
                    BuildId = _identityLastBuildDisplay ?? string.Empty,
                    Message = "SN 已写入并读回一致。"
                });
                return 0;
            });
            await RefreshIdentityCoreAsync(timeout.Token, includeOptionalViews: false);
            if (generation == _connectionGeneration)
            {
                DeviceSerialBox.Text = sn;
                DeviceSerialStatusText.Text = "电池身份写入并读回确认：" + sn;
            }
            RefreshBatteryIdentityDeviceInfo();
            RefreshBatteryIdentityHistory();
            ResetBatteryIdentityForNextMac(
                $"写入成功并读回确认：{sn}。请扫描下一台电池蓝牙 MAC。");
            AppendLog($"IDENTITY_WRITE_OK mac={mac}; sn={sn}; old={oldSn}", "IDENTITY");
        }
        catch (Exception ex) when (generation != _connectionGeneration)
        {
            if (reserved)
                MarkIdentityWritePending(mac, sn, ex.Message);
        }
        catch (Exception ex)
        {
            if (reserved)
                MarkIdentityWritePending(mac, sn, ex.Message);
            string message = reserved
                ? $"SN 写入失败或结果待确认：{ex.Message}\n\n请勿盲目重复写入；重新扫描该电池 MAC 核对当前设备 SN。如需重试，需要管理员确认。"
                : $"SN 未写入：{ex.Message}\n\n本次未修改电池 SN。";
            SetIdentityStatus(message.Replace("\n\n", " "));
            if (reserved)
                RecordIdentityEvent(mac, string.Empty, oldSn, "结果待确认", sn, ex.Message);
            else
                RecordIdentityEvent(mac, string.Empty, oldSn, "失败", sn, ex.Message);
            ShowIdentityBlocked(message);
            ResetBatteryIdentityForNextMac(reserved
                ? $"SN 写入结果待确认：{sn}。请重新扫描 MAC 并核对当前 SN。"
                : $"SN 写入失败：{sn}。请检查设备后重试。");
            AppendLog($"IDENTITY_WRITE_FAILED mac={mac}; sn={sn}; {ex.GetType().Name}: {ex.Message}", "IDENTITY");
        }
        finally
        {
            _parameterBusy = false;
            _diagBusy = false;
            _eventLogReadInProgress = false;
            _identityWriting = false;
            if (generation == _connectionGeneration) StartAutomaticRefresh();
            if (_identityStep == BatteryIdentityStep.Writing)
            {
                _identityStep = BatteryIdentityStep.WaitingForMac;
                UpdateBatteryIdentityStepUi();
                FocusBatteryIdentityActiveInput();
            }
        }
    }

    private void MarkIdentityWritePending(string mac, string sn, string message)
    {
        try
        {
            _batteryIdentityStore.Update(db =>
            {
                UpsertIdentityRecord(db, mac, sn, _identityCurrentSn, "pending",
                    "写入结果待确认：" + message);
                return 0;
            });
        }
        catch (Exception ex)
        {
            AppendLog($"IDENTITY_MARK_PENDING_FAILED {ex.GetType().Name}: {ex.Message}", "IDENTITY");
        }
    }

    private void UpsertIdentityRecord(
        BatteryIdentityDatabase db, string mac, string sn, string oldSn, string status, string message)
    {
        BatteryIdentityRecord? record = db.Batteries.FirstOrDefault(x =>
            string.Equals(x.Mac, mac, StringComparison.OrdinalIgnoreCase));
        if (record is null)
        {
            record = new BatteryIdentityRecord { Mac = mac };
            db.Batteries.Add(record);
        }
        record.Sn = sn;
        record.Status = status;
        record.BluetoothName = _identityLastIdentity?.BluetoothName ?? record.BluetoothName;
        record.Hardware = _identityLastIdentity?.Hardware ?? record.Hardware;
        record.Software = _identityLastIdentity?.Software ?? record.Software;
        record.BuildId = _identityLastBuildDisplay ?? record.BuildId;
        record.LastMessage = message;
        record.UpdatedUtc = DateTimeOffset.UtcNow;
    }

    private void RecordIdentityEvent(string mac, string claimedMac, string oldSn, string result,
        string sn, string message)
    {
        try
        {
            _batteryIdentityStore.Update(db =>
            {
                db.Events.Add(new BatteryIdentityEvent
                {
                    TimestampUtc = DateTimeOffset.UtcNow,
                    Mac = mac,
                    Sn = sn,
                    OldSn = oldSn,
                    Result = result,
                    Hardware = _identityLastIdentity?.Hardware ?? string.Empty,
                    Software = _identityLastIdentity?.Software ?? string.Empty,
                    BuildId = _identityLastBuildDisplay ?? string.Empty,
                    Message = message
                });
                return 0;
            });
            RefreshBatteryIdentityHistory();
        }
        catch (Exception ex)
        {
            AppendLog($"IDENTITY_EVENT_FAILED {ex.GetType().Name}: {ex.Message}", "IDENTITY");
        }
    }

    private async Task<bool> VerifyAdminPasswordAsync(string reason)
    {
        var passwordBox = new PasswordBox
        {
            Margin = new Thickness(16, 6, 16, 10),
            MinWidth = 260
        };
        var panel = new StackPanel();
        panel.Children.Add(new TextBlock
        {
            Text = reason,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(16, 14, 16, 0),
            MaxWidth = 360
        });
        panel.Children.Add(passwordBox);
        var confirm = new Button
        {
            Content = "确认",
            IsDefault = true,
            Margin = new Thickness(16, 0, 16, 8),
            Padding = new Thickness(16, 5, 16, 5)
        };
        var cancel = new Button
        {
            Content = "取消",
            IsCancel = true,
            Margin = new Thickness(16, 0, 16, 12),
            Padding = new Thickness(16, 5, 16, 5)
        };
        panel.Children.Add(confirm);
        panel.Children.Add(cancel);
        var dialog = new Window
        {
            Title = "管理员验证",
            Content = panel,
            Owner = this,
            SizeToContent = SizeToContent.WidthAndHeight,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false
        };
        confirm.Click += (_, _) => dialog.DialogResult = true;
        dialog.Loaded += (_, _) => passwordBox.Focus();
        if (dialog.ShowDialog() != true)
        {
            passwordBox.Clear();
            return false;
        }
        bool authorized = BmsServiceAccess.PasswordValid(passwordBox.Password);
        passwordBox.Clear();
        if (!authorized)
        {
            MessageBox.Show(this, "管理员密码错误，本次操作未执行。", "管理员验证",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }
        await Task.CompletedTask;
        return true;
    }

    private async Task ClearBatteryIdentityDatabaseAsync()
    {
        if (!await VerifyAdminPasswordAsync(
                "清空本地电池身份库需要管理员密码。\n清空后所有 MAC/SN 绑定和历史事件都会删除；建议先导出 CSV。"))
            return;
        if (MessageBox.Show(this,
                "确定清空本地电池身份库？此操作会删除全部 MAC/SN 绑定与历史事件，且不可恢复。",
                "清空身份库", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes)
            return;
        try
        {
            _batteryIdentityStore.Update(db =>
            {
                db.Batteries.Clear();
                db.Events.Clear();
                return 0;
            });
            RefreshBatteryIdentityHistory();
            SetIdentityStatus("本地电池身份库已清空。");
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "清空身份库失败：" + ex.Message, "操作失败",
                MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void RefreshBatteryIdentityHistory()
    {
        if (_identityHistoryGrid is null || _identityHistoryStatusText is null) return;
        try
        {
            BatteryIdentityDatabase database = _batteryIdentityStore.Load();
            string search = (_identitySearchBox?.Text ?? string.Empty).Trim();
            int count = database.Batteries.Count;
            List<BatteryIdentityEvent> events = database.Events
                .Where(x => search.Length == 0 ||
                    x.Mac.Contains(search, StringComparison.OrdinalIgnoreCase) ||
                    x.Sn.Contains(search, StringComparison.OrdinalIgnoreCase) ||
                    x.Result.Contains(search, StringComparison.OrdinalIgnoreCase) ||
                    x.Message.Contains(search, StringComparison.OrdinalIgnoreCase))
                .OrderByDescending(x => x.TimestampUtc)
                .Take(1000)
                .ToList();
            _identityHistoryGrid.ItemsSource = events.Select(x => new BatteryIdentityHistoryRow
            {
                Time = x.TimestampUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss"),
                Mac = x.Mac,
                Sn = x.Sn,
                Result = x.Result,
                Message = x.Message
            }).ToList();
            _identityHistoryStatusText.Text =
                $"当前绑定电池：{count} 台；历史事件：{database.Events.Count} 条；当前显示：{events.Count} 条。";
        }
        catch (Exception ex)
        {
            _identityHistoryStatusText.Text = "身份库读取失败：" + ex.Message;
            _identityHistoryGrid.ItemsSource = Array.Empty<BatteryIdentityHistoryRow>();
            AppendLog($"IDENTITY_STORE_LOAD_FAILED {ex.GetType().Name}: {ex.Message}", "IDENTITY");
        }
    }

    private void RefreshBatteryIdentityDeviceInfo()
    {
        if (_identityDeviceText is null) return;
        DeviceIdentity? identity = _identityLastIdentity;
        if (identity is null && _identityCurrentMac.Length == 0)
        {
            _identityDeviceText.Text = "尚未连接设备。";
            return;
        }
        string mac = _identityCurrentMac;
        if (mac.Length == 0) mac = identity?.Mac ?? string.Empty;
        string name = identity?.BluetoothName ?? string.Empty;
        string currentSn = _identityCurrentSnKnown
            ? (_identityCurrentSn.Length == 0 ? "（空）" : _identityCurrentSn)
            : "尚未读取";
        _identityDeviceText.Text =
            $"当前设备：{name}\n" +
            $"MAC：{mac}\n" +
            $"当前 BMS SN：{currentSn}\n" +
            $"硬件：{identity?.Hardware ?? "未知"} · 软件：{identity?.Software ?? "未知"}\n" +
            $"Build ID：{_identityLastBuildDisplay ?? "不可用"}";
    }

    private void UpdateBatteryIdentityFromIdentity(DeviceIdentity identity, string? buildDisplay)
    {
        _identityLastIdentity = identity;
        _identityLastBuildDisplay = buildDisplay;
        if (_identityCurrentMac.Length == 0) _identityCurrentMac = identity.Mac;
        if (!_identityCurrentSnKnown) _identityCurrentSn = identity.Serial;
        RefreshBatteryIdentityDeviceInfo();
    }

    private void SetIdentityStatus(string text)
    {
        if (_identityStatusText is not null) _identityStatusText.Text = text;
    }

    private void UpdateBatteryIdentityStepUi()
    {
        if (_identityStepText is null) return;
        _identityStepText.Text = _identityStep switch
        {
            BatteryIdentityStep.WaitingForMac => "第 1 步：请扫描电池蓝牙二维码（等待 MAC）",
            BatteryIdentityStep.Connecting => "正在连接 BMS，请稍候…",
            BatteryIdentityStep.ReadingCurrentSn => "已连接，正在读取当前 BMS SN…",
            BatteryIdentityStep.WaitingForSn => "第 2 步：请扫描电池身份条码（等待 SN）",
            BatteryIdentityStep.Writing => "正在查重、写入并读回确认 SN…",
            _ => string.Empty
        };
        if (_identityMacBox is not null)
            _identityMacBox.IsEnabled = _identityStep == BatteryIdentityStep.WaitingForMac;
        if (_identitySnBox is not null)
            _identitySnBox.IsEnabled = _identityStep == BatteryIdentityStep.WaitingForSn;
        if (_identityWriteButton is not null)
            _identityWriteButton.IsEnabled = _identityStep == BatteryIdentityStep.WaitingForSn;
        if (_identityUseCurrentButton is not null)
            _identityUseCurrentButton.IsEnabled = _identityStep is BatteryIdentityStep.WaitingForMac or
                BatteryIdentityStep.WaitingForSn;
    }

    private void ResetBatteryIdentityForNextMac(string status)
    {
        _identityStep = BatteryIdentityStep.WaitingForMac;
        _identityConnecting = false;
        _identityMacTimer?.Stop();
        _identitySnTimer?.Stop();
        if (_identityMacBox is not null) SetIdentityBoxText(_identityMacBox, string.Empty);
        if (_identitySnBox is not null) SetIdentityBoxText(_identitySnBox, string.Empty);
        SetIdentityStatus(status);
        UpdateBatteryIdentityStepUi();
        RefreshBatteryIdentityDeviceInfo();
        RefreshBatteryIdentityHistory();
        FocusBatteryIdentityActiveInput();
    }

    private void FocusBatteryIdentityActiveInput()
    {
        if (_batteryIdentityTab is null || !ReferenceEquals(MainTabs.SelectedItem, _batteryIdentityTab))
            return;
        TextBox? target = _identityStep switch
        {
            BatteryIdentityStep.WaitingForMac => _identityMacBox,
            BatteryIdentityStep.WaitingForSn => _identitySnBox,
            _ => null
        };
        if (target is not null && target.IsEnabled) target.Focus();
    }

    private void SetIdentityBoxText(TextBox box, string text)
    {
        _identityTextInternal = true;
        try { box.Text = text; }
        finally { _identityTextInternal = false; }
    }

    private void FocusIdentitySnBox()
    {
        _identitySnBox?.Focus();
        _identitySnBox?.SelectAll();
    }

    private void ExportBatteryIdentityCsv(bool events)
    {
        try
        {
            BatteryIdentityDatabase database = _batteryIdentityStore.Load();
            var dialog = new SaveFileDialog
            {
                Filter = "CSV 文件 (*.csv)|*.csv",
                FileName = events
                    ? $"battery-identity-events-{DateTime.Now:yyyyMMdd-HHmmss}.csv"
                    : $"battery-identity-records-{DateTime.Now:yyyyMMdd-HHmmss}.csv"
            };
            if (dialog.ShowDialog(this) != true) return;
            var csv = new StringBuilder();
            if (events)
            {
                csv.AppendLine("时间,MAC,SN,旧SN,结果,硬件,软件,Build ID,说明");
                foreach (var item in database.Events.OrderByDescending(x => x.TimestampUtc))
                    csv.AppendLine(string.Join(",",
                        Csv(item.TimestampUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss")),
                        Csv(item.Mac), Csv(item.Sn), Csv(item.OldSn), Csv(item.Result),
                        Csv(item.Hardware), Csv(item.Software), Csv(item.BuildId), Csv(item.Message)));
            }
            else
            {
                csv.AppendLine("MAC,SN,蓝牙名称,硬件,软件,Build ID,状态,最后说明,更新时间");
                foreach (var item in database.Batteries.OrderByDescending(x => x.UpdatedUtc))
                    csv.AppendLine(string.Join(",",
                        Csv(item.Mac), Csv(item.Sn), Csv(item.BluetoothName), Csv(item.Hardware),
                        Csv(item.Software), Csv(item.BuildId), Csv(item.Status), Csv(item.LastMessage),
                        Csv(item.UpdatedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss"))));
            }
            File.WriteAllText(dialog.FileName, csv.ToString(), new UTF8Encoding(true));
            SetIdentityStatus("已导出：" + dialog.FileName);
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "导出 CSV 失败：" + ex.Message, "导出失败",
                MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private static string Csv(string? value)
    {
        string text = value ?? string.Empty;
        return "\"" + text.Replace("\"", "\"\"") + "\"";
    }

    private void ShowIdentityBlocked(string message)
    {
        MessageBox.Show(this, message, "电池身份写入", MessageBoxButton.OK, MessageBoxImage.Warning);
    }
}
