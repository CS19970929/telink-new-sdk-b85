using Android.App;
using Android.Content;
using Android.Graphics;
using Android.Views;
using Android.Widget;
using BmsTool.Windows;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Path = System.IO.Path;

namespace BmsTool.Android;

public sealed partial class MainActivity
{
    private const int ServiceBatchQrAddRequest = 1010;
    private const int ServiceBatchQrInspectRequest = 1011;
    private const int BatchHomePage = 0, BatchDevicePage = 1, BatchRecordsPage = 2;

    private enum BatchRunState { Idle, Running, Paused, Completed, Stopped }
    private enum BatchItemStatus { Waiting, Running, Success, Failed, Uncertain, Cancelled }

    private sealed class ServiceBatchTarget
    {
        public string Mac { get; init; } = string.Empty;
        public string Name { get; set; } = string.Empty;
        public int Rssi { get; set; }
    }

    private sealed class ServiceBatchItem
    {
        public ServiceBatchTarget Target { get; init; } = new();
        public BatchItemStatus Status { get; set; } = BatchItemStatus.Waiting;
        public string Message { get; set; } = "等待";
        public double Percent { get; set; }
        public double DurationSeconds { get; set; }
        public DateTimeOffset StartedAt { get; set; }
        public DateTimeOffset FinishedAt { get; set; }
        public DeviceIdentity? After { get; set; }
        public uint? AfterBuildId { get; set; }
        public uint? Version { get; set; }
        public uint? Board { get; set; }
    }

    private static readonly JsonSerializerOptions BatchReportJsonOptions = new() { WriteIndented = true };

    private readonly List<ServiceBatchTarget> _batchTargets = new();
    private readonly List<ServiceBatchItem> _batchItems = new();
    private BatchRunState _batchState;
    private bool _batchStarting;
    private volatile bool _batchPauseRequested, _batchStopRequested;
    private CancellationTokenSource? _batchRunCts;
    private ServiceBatchItem? _batchCurrentItem;
    private FirmwareImage? _batchActiveImage;
    private ServiceBatchReport? _batchLastReport;
    private string? _batchLastReportPath;

    private LinearLayout? _batchSetupPanel, _batchProgressPanel, _batchTargetsContainer, _batchItemsContainer;
    private LinearLayout? _batchRecordsContainer;
    private TextView? _batchFirmwareView, _batchTargetSummary, _batchResultSummary, _batchCurrentView;
    private TextView? _batchProgressDetail, _batchReportStatus, _batchInspectInfo, _batchInspectEvents;
    private ProgressBar? _batchProgressBar;
    private Button? _batchStartButton, _batchPauseButton, _batchStopButton, _batchRetryButton;
    private Button? _batchExportButton, _batchNewButton;
    private string? _batchInspectMac, _batchInspectName;
    private ServiceDeviceSnapshot? _batchInspectSnapshot;

    private void BuildServiceBatchUi()
    {
        var root = new LinearLayout(this) { Orientation = Orientation.Vertical };
        root.SetBackgroundColor(Color.ParseColor(Canvas));
        root.SetOnApplyWindowInsetsListener(new MobileInsetsListener());
        var header = new LinearLayout(this) { Orientation = Orientation.Vertical };
        header.SetPadding(Dp(20), Dp(12), Dp(20), Dp(10));
        header.SetBackgroundColor(Color.White);
        _pageTitle = Label("批量升级", 23, Ink, true);
        header.AddView(_pageTitle);
        _connectionView = Label("售后批量版 · 测试中 · 免服务密码", 12, Muted);
        _connectionView.SetPadding(0, Dp(4), 0, 0);
        _connectionView.Click += (_, _) =>
        {
            if (_batchState is not (BatchRunState.Running or BatchRunState.Paused)) ShowPage(BatchDevicePage);
        };
        header.AddView(_connectionView);
        root.AddView(header);
        _statusView = Label("选择一次固件，添加设备后按顺序批量升级", 12, Muted);
        _statusView.SetPadding(Dp(20), Dp(7), Dp(20), Dp(7));
        _statusView.SetMaxLines(2);
        root.AddView(_statusView);

        var host = new FrameLayout(this);
        host.AddView(BuildServiceBatchHomePage());
        host.AddView(BuildServiceBatchDevicePage());
        host.AddView(BuildServiceBatchRecordsPage());
        root.AddView(host, new LinearLayout.LayoutParams(-1, 0, 1));

        var nav = Row();
        nav.SetBackgroundColor(Color.White);
        nav.SetPadding(Dp(8), Dp(6), Dp(8), Dp(6));
        int[] destinations = { BatchHomePage, BatchDevicePage, BatchRecordsPage };
        string[] names = { "批量升级", "设备", "记录" };
        for (int i = 0; i < names.Length; i++)
        {
            int destination = destinations[i];
            _navDestinations.Add(destination);
            var button = MobileButton(names[i]);
            button.Click += (_, _) =>
            {
                if ((_batchState is BatchRunState.Running or BatchRunState.Paused) && destination != BatchHomePage) return;
                ShowPage(destination);
                if (destination == BatchRecordsPage) RefreshBatchRecords();
            };
            _navButtons.Add(button);
            nav.AddView(button, new LinearLayout.LayoutParams(0, Dp(50), 1));
        }
        root.AddView(nav);
        SetContentView(root);
        if (OperatingSystem.IsAndroidVersionAtLeast(30))
        {
            int appearance = (int)(WindowInsetsControllerAppearance.LightStatusBars | WindowInsetsControllerAppearance.LightNavigationBars);
            Window?.InsetsController?.SetSystemBarsAppearance(appearance, appearance);
        }
        else
        {
#pragma warning disable CA1422
            if (Window is not null)
                Window.DecorView.SystemUiFlags = SystemUiFlags.LightStatusBar |
                    (OperatingSystem.IsAndroidVersionAtLeast(26) ? SystemUiFlags.LightNavigationBar : 0);
#pragma warning restore CA1422
        }
        root.RequestApplyInsets();
        RenderBatchTargets();
        RefreshBatchUiState();
        ShowPage(BatchHomePage);
    }

    private View BuildServiceBatchHomePage()
    {
        var page = Page();
        _batchSetupPanel = new LinearLayout(this) { Orientation = Orientation.Vertical };
        _batchSetupPanel.AddView(SectionTitle("① 固件"));
        _batchFirmwareView = DataBlock("尚未选择固件");
        _batchSetupPanel.AddView(_batchFirmwareView);
        var firmwareActions = Row();
        AddEqual(firmwareActions, ActionButton("选择 / 更换固件", PickFirmware, false));
        AddEqual(firmwareActions, ActionButton("从收件箱选择", ShowBatchFirmwareInboxAsync, false));
        _batchSetupPanel.AddView(firmwareActions);

        _batchSetupPanel.AddView(SectionTitle("② 目标设备"));
        _batchTargetSummary = Note("已选 0 台");
        _batchTargetSummary.SetTextColor(Color.ParseColor(Accent));
        _batchSetupPanel.AddView(_batchTargetSummary);
        var targetActions = Row();
        AddEqual(targetActions, ActionButton("扫描并添加", ShowBatchScanDialogAsync, false));
        AddEqual(targetActions, ActionButton("扫码添加", StartBatchQrAddAsync, false));
        _batchSetupPanel.AddView(targetActions);
        _batchSetupPanel.AddView(ActionButton("清空目标", () =>
        {
            if (_batchState != BatchRunState.Idle) return Task.CompletedTask;
            _batchTargets.Clear();
            RenderBatchTargets();
            return Task.CompletedTask;
        }, false));
        _batchTargetsContainer = new LinearLayout(this) { Orientation = Orientation.Vertical };
        _batchSetupPanel.AddView(_batchTargetsContainer);
        _batchStartButton = ActionButton("开始批量升级", StartBatchAsync, false);
        StyleSelection(_batchStartButton, true);
        _batchSetupPanel.AddView(_batchStartButton);
        _batchSetupPanel.AddView(Note("按上面的顺序逐台升级；一次只连接一台，升级期间保持 BMS 供电和手机蓝牙开启。"));
        page.AddView(_batchSetupPanel);

        _batchProgressPanel = new LinearLayout(this) { Orientation = Orientation.Vertical };
        _batchResultSummary = DataBlock("尚未开始");
        _batchProgressPanel.AddView(_batchResultSummary);
        _batchCurrentView = DataBlock("等待开始");
        _batchProgressPanel.AddView(_batchCurrentView);
        _batchProgressBar = new ProgressBar(this, null, global::Android.Resource.Attribute.ProgressBarStyleHorizontal) { Max = 100 };
        _batchProgressPanel.AddView(_batchProgressBar);
        _batchProgressDetail = Note("");
        _batchProgressPanel.AddView(_batchProgressDetail);
        var runActions = Row();
        _batchPauseButton = ActionButton("暂停", PauseBatchAsync, false);
        _batchStopButton = ActionButton("停止", StopBatchAsync, false);
        AddEqual(runActions, _batchPauseButton);
        AddEqual(runActions, _batchStopButton);
        _batchProgressPanel.AddView(runActions);
        _batchProgressPanel.AddView(SectionTitle("逐台结果"));
        _batchItemsContainer = new LinearLayout(this) { Orientation = Orientation.Vertical };
        _batchProgressPanel.AddView(_batchItemsContainer);
        var resultActions = Row();
        _batchRetryButton = ActionButton("重试失败设备", RetryFailedBatchAsync, false);
        _batchExportButton = ActionButton("导出报告", ExportBatchReportAsync, false);
        AddEqual(resultActions, _batchRetryButton);
        AddEqual(resultActions, _batchExportButton);
        _batchProgressPanel.AddView(resultActions);
        _batchNewButton = ActionButton("新建批次", NewBatchAsync, false);
        _batchProgressPanel.AddView(_batchNewButton);
        _batchReportStatus = Note("");
        _batchProgressPanel.AddView(_batchReportStatus);
        _batchProgressPanel.Visibility = ViewStates.Gone;
        page.AddView(_batchProgressPanel);
        return Wrap(page);
    }

    private View BuildServiceBatchDevicePage()
    {
        var page = Page();
        page.AddView(SectionTitle("查看设备"));
        page.AddView(Note("用于升级前后核对设备身份和事件；批量升级进行中不能同时连接其他设备。"));
        var actions = Row();
        AddEqual(actions, ActionButton("扫码查看设备", StartBatchInspectQrAsync, false));
        AddEqual(actions, ActionButton("扫描附近设备", StartBatchInspectScanAsync, false));
        page.AddView(actions);
        _batchInspectInfo = DataBlock("尚未选择设备");
        _batchInspectInfo.SetTextIsSelectable(true);
        page.AddView(_batchInspectInfo);
        page.AddView(ActionButton("加入批量升级列表", AddInspectedDeviceToBatchAsync, false));
        page.AddView(ActionButton("读取设备事件", ReadBatchDeviceEventsAsync, false));
        _batchInspectEvents = DataBlock("尚未读取设备事件");
        _batchInspectEvents.SetTextIsSelectable(true);
        page.AddView(_batchInspectEvents);
        return Wrap(page);
    }

    private View BuildServiceBatchRecordsPage()
    {
        var page = Page();
        page.AddView(SectionTitle("批量升级记录"));
        page.AddView(Note("每次批量完成会自动保存 JSON 和 CSV 报告到 App 的 Documents 目录；点击记录可查看逐台结果。"));
        page.AddView(ActionButton("刷新记录", () => { RefreshBatchRecords(); return Task.CompletedTask; }, false));
        _batchRecordsContainer = new LinearLayout(this) { Orientation = Orientation.Vertical };
        page.AddView(_batchRecordsContainer);
        return Wrap(page);
    }

    private void RefreshBatchFirmwareUi()
    {
        if (_batchFirmwareView is null) return;
        if (TryGetServiceFirmware(out FirmwareImage? image, out string error) && image is not null)
        {
            _batchFirmwareView.Text = ServiceFirmwareDescription(image) + "\n✓ 固件预检通过";
        }
        else
        {
            _batchFirmwareView.Text = (string.IsNullOrWhiteSpace(_firmwarePath)
                ? "尚未选择固件" : Path.GetFileName(_firmwarePath)) + "\n" + error;
        }
        RefreshBatchUiState();
    }

    private bool AddBatchTarget(string mac, string name, int rssi = 0)
    {
        if (!BluetoothMacCode.TryParse(mac, out string normalized)) return false;
        ServiceBatchTarget? existing = _batchTargets.FirstOrDefault(
            item => string.Equals(item.Mac, normalized, StringComparison.OrdinalIgnoreCase));
        if (existing is not null)
        {
            if (!string.IsNullOrWhiteSpace(name)) existing.Name = name;
            if (rssi != 0) existing.Rssi = rssi;
            return false;
        }
        _batchTargets.Add(new ServiceBatchTarget { Mac = normalized, Name = name, Rssi = rssi });
        RenderBatchTargets();
        AppendLog($"BATCH_TARGET_ADD {normalized} name='{name}'");
        return true;
    }

    private void RenderBatchTargets()
    {
        if (_batchTargetsContainer is null || _batchTargetSummary is null) return;
        _batchTargetsContainer.RemoveAllViews();
        _batchTargetSummary.Text = $"已选 {_batchTargets.Count} 台（按下列顺序升级）";
        if (_batchTargets.Count == 0)
            _batchTargetsContainer.AddView(Note("尚未添加设备。扫描并勾选附近的 BT_ / BT- 设备，或扫描设备上的 MAC 二维码。"));
        for (int i = 0; i < _batchTargets.Count; i++)
        {
            ServiceBatchTarget target = _batchTargets[i];
            var row = Row();
            var label = Label($"{i + 1}. {(string.IsNullOrWhiteSpace(target.Name) ? "扫码设备" : target.Name)}\n{target.Mac}" +
                (target.Rssi != 0 ? $" · 信号 {target.Rssi} dBm" : string.Empty), 13, Ink);
            label.SetPadding(0, Dp(8), Dp(8), Dp(8));
            label.LayoutParameters = new LinearLayout.LayoutParams(0, -2, 1);
            row.AddView(label);
            var remove = MobileButton("移除");
            remove.Click += (_, _) =>
            {
                if (_batchState != BatchRunState.Idle || _uiBusy) return;
                _batchTargets.Remove(target);
                RenderBatchTargets();
            };
            row.AddView(remove, new LinearLayout.LayoutParams(Dp(70), -2));
            _batchTargetsContainer.AddView(row);
        }
        RefreshBatchUiState();
    }

    private Task ShowBatchFirmwareInboxAsync()
    {
        if (_batchState != BatchRunState.Idle) return Task.CompletedTask;
        try
        {
            FileInfo[] files = new DirectoryInfo(FirmwareInboxDirectory()).EnumerateFiles()
                .Where(file => !file.Name.StartsWith(".", StringComparison.Ordinal))
                .OrderByDescending(file => file.LastWriteTimeUtc).Take(20).ToArray();
            if (files.Length == 0) { SetStatus("固件收件箱为空，请先选择固件", true); return Task.CompletedTask; }
            string[] items = files.Select(file =>
            {
                try
                {
                    FirmwareImage image = FirmwareImage.LoadForBluetoothUpgrade(file.FullName);
                    return $"{file.Name}\n{image.ImageSize:N0} 字节 · {image.FileName}";
                }
                catch (Exception ex) { return $"{file.Name}\n预检不通过 · {ex.Message}"; }
            }).ToArray();
            var builder = new AlertDialog.Builder(this);
            builder.SetTitle("从收件箱选择固件");
            builder.SetItems(items, (_, args) =>
            {
                FileInfo file = files[args.Which];
                SelectFirmware(file.FullName);
                SetStatus("已选择固件：" + file.Name);
            });
            builder.SetNegativeButton("取消", (_, _) => { });
            var dialog = builder.Create();
            if (dialog is null) { SetStatus("无法打开固件选择框", true); return Task.CompletedTask; }
            dialog.Show();
        }
        catch (Exception ex) { SetStatus("读取固件收件箱失败：" + ex.Message, true); }
        return Task.CompletedTask;
    }

    private async Task ShowBatchScanDialogAsync()
    {
        if (_batchState != BatchRunState.Idle || _uiBusy) return;
        if (!EnsureBluetoothForService()) return;
        var seen = new Dictionary<string, AndroidScanDevice>(StringComparer.OrdinalIgnoreCase);
        var selected = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var list = new LinearLayout(this) { Orientation = Orientation.Vertical };
        list.SetPadding(Dp(16), Dp(8), Dp(16), Dp(8));
        var scroll = new ScrollView(this) { FillViewport = true };
        scroll.AddView(list);
        var cts = new CancellationTokenSource();
        void Render()
        {
            if (cts.IsCancellationRequested) return;
            list.RemoveAllViews();
            if (seen.Count == 0)
            {
                list.AddView(Note("正在扫描附近 BT_ / BT- 设备…"));
                return;
            }
            foreach (AndroidScanDevice device in seen.Values.OrderByDescending(item => item.Rssi))
            {
                var checkbox = new CheckBox(this)
                {
                    Text = $"{device.Name}\n{device.Mac} · 信号 {device.Rssi} dBm"
                };
                checkbox.Checked = selected.Contains(device.Mac);
                string mac = device.Mac;
                checkbox.CheckedChange += (_, args) =>
                {
                    if (args.IsChecked) selected.Add(mac); else selected.Remove(mac);
                };
                list.AddView(checkbox);
            }
        }
        var builder = new AlertDialog.Builder(this);
        builder.SetTitle("选择要升级的设备");
        builder.SetView(scroll);
        builder.SetPositiveButton("加入已选", (_, _) => { });
        builder.SetNegativeButton("取消", (_, _) => { });
        var dialog = builder.Create();
        if (dialog is null) { cts.Dispose(); return; }
        dialog.Show();
        Render();
        dialog.GetButton((int)DialogButtonType.Positive)!.Click += (_, _) =>
        {
            int added = 0;
            foreach (string mac in selected)
            {
                if (seen.TryGetValue(mac, out AndroidScanDevice? device) &&
                    AddBatchTarget(device.Mac, device.Name, device.Rssi)) added++;
            }
            SetStatus(added == 0 ? "未加入新设备" : $"已添加 {added} 台设备");
            dialog.Dismiss();
        };
        dialog.DismissEvent += (_, _) =>
        {
            try { cts.Cancel(); } catch (ObjectDisposedException) { }
        };
        try
        {
            await AndroidBleScanner.ScanAsync(this, TimeSpan.FromSeconds(7), device => RunOnUiThread(() =>
            {
                seen[device.Mac] = device;
                Render();
            }), cts.Token);
            RunOnUiThread(Render);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { RunOnUiThread(() => SetStatus("扫描失败：" + ex.Message, true)); }
    }

    private async Task<AndroidScanDevice?> PickSingleBatchDeviceAsync()
    {
        if (!EnsureBluetoothForService()) return null;
        var seen = new Dictionary<string, AndroidScanDevice>(StringComparer.OrdinalIgnoreCase);
        var completion = new TaskCompletionSource<AndroidScanDevice?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var list = new LinearLayout(this) { Orientation = Orientation.Vertical };
        list.SetPadding(Dp(16), Dp(8), Dp(16), Dp(8));
        var scroll = new ScrollView(this) { FillViewport = true };
        scroll.AddView(list);
        var cts = new CancellationTokenSource();
        var builder = new AlertDialog.Builder(this);
        builder.SetTitle("选择要查看的设备");
        builder.SetView(scroll);
        builder.SetNegativeButton("取消", (_, _) => { });
        var dialog = builder.Create();
        if (dialog is null) { cts.Dispose(); return null; }
        void Render()
        {
            if (cts.IsCancellationRequested) return;
            list.RemoveAllViews();
            if (seen.Count == 0)
            {
                list.AddView(Note("正在扫描附近 BT_ / BT- 设备…"));
                return;
            }
            foreach (AndroidScanDevice device in seen.Values.OrderByDescending(item => item.Rssi))
            {
                var button = MobileButton($"{device.Name}\n{device.Mac} · 信号 {device.Rssi} dBm");
                AndroidScanDevice captured = device;
                button.Click += (_, _) =>
                {
                    completion.TrySetResult(captured);
                    dialog.Dismiss();
                };
                list.AddView(button);
            }
        }
        dialog.DismissEvent += (_, _) =>
        {
            try { cts.Cancel(); } catch (ObjectDisposedException) { }
            completion.TrySetResult(null);
        };
        dialog.Show();
        Render();
        try
        {
            await AndroidBleScanner.ScanAsync(this, TimeSpan.FromSeconds(7), device => RunOnUiThread(() =>
            {
                seen[device.Mac] = device;
                Render();
            }), cts.Token);
            RunOnUiThread(Render);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { RunOnUiThread(() => SetStatus("扫描失败：" + ex.Message, true)); }
        return await completion.Task;
    }

    private Task StartBatchQrAddAsync()
    {
        if (_batchState != BatchRunState.Idle || _uiBusy) return Task.CompletedTask;
        StartServiceQrScan(ServiceBatchQrAddRequest);
        return Task.CompletedTask;
    }

    private async Task HandleBatchQrAddResultAsync(Intent? data)
    {
        if (_batchState != BatchRunState.Idle || _uiBusy) return;
        if (!BluetoothMacCode.TryParse(data?.GetStringExtra(QrScanActivity.MacExtra), out string mac))
        {
            SetStatus("扫码内容不是有效蓝牙 MAC 地址", true);
            return;
        }
        if (AddBatchTarget(mac, string.Empty) || _batchTargets.Any(item => item.Mac == mac))
            SetStatus("目标设备已在批量列表中：" + mac);
        else SetStatus("无法添加目标设备", true);
        await Task.CompletedTask;
    }

    private Task StartBatchInspectQrAsync()
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused || _uiBusy) return Task.CompletedTask;
        StartServiceQrScan(ServiceBatchQrInspectRequest);
        return Task.CompletedTask;
    }

    private async Task HandleBatchQrInspectResultAsync(Intent? data)
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused || _uiBusy) return;
        if (!BluetoothMacCode.TryParse(data?.GetStringExtra(QrScanActivity.MacExtra), out string mac))
        {
            SetStatus("扫码内容不是有效蓝牙 MAC 地址", true);
            return;
        }
        await InspectBatchDeviceAsync(mac, string.Empty);
    }

    private async Task StartBatchInspectScanAsync()
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused || _uiBusy) return;
        AndroidScanDevice? device = await PickSingleBatchDeviceAsync();
        if (device is not null) await InspectBatchDeviceAsync(device.Mac, device.Name);
    }

    private async Task InspectBatchDeviceAsync(string mac, string name)
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused) { SetStatus("批量升级进行中，不能同时读取其他设备", true); return; }
        if (!BluetoothMacCode.TryParse(mac, out string normalized)) { SetStatus("目标不是有效的蓝牙 MAC 地址", true); return; }
        SetBusy(true);
        try
        {
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(40));
            var runner = new ServiceOtaRunner(this, message => AppendLog("BATCH_INSPECT " + message), null);
            ServiceDeviceSnapshot snapshot = await runner.ReadDeviceAsync(normalized, cts.Token);
            _batchInspectMac = normalized;
            _batchInspectName = name;
            _batchInspectSnapshot = snapshot;
            RunOnUiThread(RenderBatchInspectInfo);
            SetStatus("设备信息读取完成：" + normalized);
        }
        catch (Exception ex)
        {
            SetStatus("读取设备信息失败：" + ex.Message, true);
            AppendLog("BATCH_INSPECT_FAIL " + ex);
        }
        finally { SetBusy(false); RunOnUiThread(RefreshBatchUiState); }
    }

    private void RenderBatchInspectInfo()
    {
        if (_batchInspectInfo is null || _batchInspectMac is null || _batchInspectSnapshot is null) return;
        var builder = new StringBuilder();
        builder.AppendLine($"目标设备  {(string.IsNullOrWhiteSpace(_batchInspectName) ? "—" : _batchInspectName)}");
        builder.AppendLine($"MAC  {_batchInspectMac}");
        DeviceIdentity identity = _batchInspectSnapshot.Identity;
        builder.AppendLine($"序列号  {identity.Serial}");
        builder.AppendLine($"蓝牙名  {identity.BluetoothName}");
        builder.AppendLine($"硬件/软件  {identity.Hardware} / {identity.Software}");
        if (_batchInspectSnapshot.BuildId is uint buildId) builder.AppendLine($"Build ID  {buildId:x8}");
        if (_batchInspectSnapshot.Battery is { } battery)
        {
            builder.AppendLine($"SOC {battery.SocPercent}% · 总压 {battery.PackVoltageDisplay} · {battery.WorkState}");
            if (battery.CurrentValid) builder.AppendLine($"电流 {battery.CurrentA:+0.0;-0.0;0.0} A · 剩余容量 {battery.CapacityNowAh:F1} Ah");
            builder.AppendLine($"温度 {battery.MaxTempC:F1} ℃ · 有效单体 {battery.ValidCellCount}");
        }
        else if (!string.IsNullOrWhiteSpace(_batchInspectSnapshot.BatteryError))
        {
            builder.AppendLine("实时数据未读取：" + _batchInspectSnapshot.BatteryError);
        }
        _batchInspectInfo.Text = builder.ToString().TrimEnd();
    }

    private Task AddInspectedDeviceToBatchAsync()
    {
        if (_batchInspectMac is null)
        {
            SetStatus("请先扫码或扫描查看一台设备", true);
            return Task.CompletedTask;
        }
        if (_batchState != BatchRunState.Idle)
        {
            SetStatus("当前批次尚未结束，请新建批次后再添加", true);
            return Task.CompletedTask;
        }
        bool added = AddBatchTarget(_batchInspectMac, _batchInspectName ?? string.Empty);
        ShowPage(BatchHomePage);
        SetStatus(added ? "已加入批量升级列表：" + _batchInspectMac : "设备已在批量列表中", !added);
        return Task.CompletedTask;
    }

    private async Task ReadBatchDeviceEventsAsync()
    {
        if (_batchInspectMac is null) { SetStatus("请先扫码或扫描查看一台设备", true); return; }
        if (_batchState is BatchRunState.Running or BatchRunState.Paused) { SetStatus("批量升级进行中，不能同时读取其他设备", true); return; }
        SetBusy(true);
        try
        {
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(30));
            await using var transport = new AndroidBmsBleTransport(this, _batchInspectMac);
            transport.ConnectionProgress += message => AppendLog("BATCH_EVENTS " + message);
            await transport.ConnectAsync(cts.Token);
            await using var client = new BmsClient(transport);
            client.Log += message => AppendLog("BATCH_EVENTS " + message);
            await client.ProbeAsync(cts.Token);
            ushort[] words = await client.ReadRegistersAsync(0xC008, 100, cts.Token);
            var lines = new List<string>();
            for (int i = 0; i < words.Length; i++)
            {
                byte id = (byte)(words[i] >> 8), interval = (byte)words[i];
                if (id == 0) continue;
                lines.Add($"#{i + 1}  {EventName(id)}  ·  {EventInterval(interval)}");
            }
            RunOnUiThread(() =>
            {
                if (_batchInspectEvents is not null)
                    _batchInspectEvents.Text = lines.Count == 0 ? "无有效事件" : string.Join("\n", lines);
            });
            SetStatus($"设备事件读取完成，有效 {lines.Count}/100");
        }
        catch (Exception ex)
        {
            SetStatus("读取设备事件失败：" + ex.Message, true);
            AppendLog("BATCH_EVENTS_FAIL " + ex);
        }
        finally { SetBusy(false); RunOnUiThread(RefreshBatchUiState); }
    }

    private async Task StartBatchAsync()
    {
        if (_batchState != BatchRunState.Idle || _uiBusy || _batchStarting) return;
        _batchStarting = true;
        RunOnUiThread(RefreshBatchUiState);
        try
        {
            if (!TryGetServiceFirmware(out FirmwareImage? image, out string error) || image is null)
            {
                SetStatus(error, true);
                return;
            }
            if (_batchTargets.Count == 0) { SetStatus("请先扫描或扫码添加至少一台设备", true); return; }
            if (_mobileCalibrationSession is not null) { SetStatus("请先完成或取消电流校准。", true); return; }
            string list = string.Join("\n", _batchTargets.Select((target, index) =>
                $"{index + 1}. {(string.IsNullOrWhiteSpace(target.Name) ? "扫码设备" : target.Name)}  {target.Mac}"));
            string sha = Convert.ToHexString(SHA256.HashData(image.Bytes));
            string detail = $"固件 {image.FileName}\n{image.ImageSize:N0} 字节 · SHA-256 {sha}\n\n" +
                $"将按以下顺序升级 {_batchTargets.Count} 台设备：\n{list}\n\n" +
                "请保持每台 BMS 供电和手机蓝牙开启。每台写入前仍会执行身份/固件适用性核对。是否开始？";
            if (!await ConfirmAsync("开始批量升级", detail)) return;
            await ExecuteBatchAsync(image);
        }
        finally
        {
            _batchStarting = false;
            RunOnUiThread(RefreshBatchUiState);
        }
    }

    private async Task ExecuteBatchAsync(FirmwareImage image)
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused) return;
        try { await DisposeConnectionCoreAsync(); }
        catch (Exception ex) { AppendLog("BATCH_RELEASE " + ex.Message); }
        RunOnUiThread(() =>
        {
            if (_connectionView is not null) _connectionView.Text = "售后批量版 · 测试中 · 免服务密码";
        });
        _batchItems.Clear();
        foreach (ServiceBatchTarget target in _batchTargets)
            _batchItems.Add(new ServiceBatchItem { Target = target });
        _batchActiveImage = image;
        _batchPauseRequested = false;
        _batchStopRequested = false;
        _batchState = BatchRunState.Running;
        _batchCurrentItem = null;
        _batchLastReportPath = null;
        var runCts = new CancellationTokenSource();
        _batchRunCts = runCts;
        DateTimeOffset startedAt = DateTimeOffset.Now;
        RunOnUiThread(() => Window?.AddFlags(WindowManagerFlags.KeepScreenOn));
        AppendLog($"BATCH_START file={image.FileName} sha256={Convert.ToHexString(SHA256.HashData(image.Bytes))} targets={_batchItems.Count}");
        RunOnUiThread(RefreshBatchUiState);
        try
        {
            for (int index = 0; index < _batchItems.Count; index++)
            {
                ServiceBatchItem item = _batchItems[index];
                if (runCts.IsCancellationRequested || _batchStopRequested)
                {
                    MarkRemainingBatchItemsStopped(index);
                    break;
                }
                while (_batchPauseRequested && !_batchStopRequested && !runCts.IsCancellationRequested)
                {
                    _batchState = BatchRunState.Paused;
                    RunOnUiThread(RefreshBatchUiState);
                    try { await Task.Delay(200, runCts.Token); }
                    catch (OperationCanceledException) { break; }
                }
                if (runCts.IsCancellationRequested || _batchStopRequested)
                {
                    MarkRemainingBatchItemsStopped(index);
                    break;
                }
                _batchState = BatchRunState.Running;
                await RunBatchItemAsync(item, image, runCts);
            }
        }
        finally
        {
            _batchState = _batchStopRequested || runCts.IsCancellationRequested
                ? BatchRunState.Stopped : BatchRunState.Completed;
            if (ReferenceEquals(_batchRunCts, runCts)) _batchRunCts = null;
            runCts.Dispose();
            _batchPauseRequested = false;
            _batchCurrentItem = null;
            RunOnUiThread(() => Window?.ClearFlags(WindowManagerFlags.KeepScreenOn));
            try
            {
                ServiceBatchReport report = BuildBatchReport(startedAt, image);
                _batchLastReport = report;
                SaveBatchReport(report, out string jsonPath, out string csvPath);
                _batchLastReportPath = jsonPath;
                AppendLog($"BATCH_REPORT json='{jsonPath}' csv='{csvPath}'");
            }
            catch (Exception ex)
            {
                AppendLog("BATCH_REPORT_FAIL " + ex);
                SetStatus("批量结果报告保存失败：" + ex.Message, true);
            }
            RunOnUiThread(() => { RefreshBatchUiState(); RefreshBatchRecords(); });
        }
    }

    private void MarkRemainingBatchItemsStopped(int startIndex)
    {
        for (int i = startIndex; i < _batchItems.Count; i++)
        {
            if (_batchItems[i].Status == BatchItemStatus.Waiting)
            {
                _batchItems[i].Status = BatchItemStatus.Cancelled;
                _batchItems[i].Message = "用户停止，未执行";
                _batchItems[i].FinishedAt = DateTimeOffset.Now;
            }
        }
        RunOnUiThread(RefreshBatchUiState);
    }

    private async Task RunBatchItemAsync(ServiceBatchItem item, FirmwareImage image, CancellationTokenSource runCts)
    {
        if (runCts.IsCancellationRequested || _batchStopRequested)
        {
            item.Status = BatchItemStatus.Cancelled;
            item.Message = "用户停止，未执行";
            return;
        }
        item.Status = BatchItemStatus.Running;
        item.Percent = 0;
        item.Message = "连接并预检设备…";
        item.StartedAt = DateTimeOffset.Now;
        _batchCurrentItem = item;
        RunOnUiThread(RefreshBatchUiState);
        using var itemCts = CancellationTokenSource.CreateLinkedTokenSource(runCts.Token);
        itemCts.CancelAfter(ServiceOtaRunner.OperationTimeout(image));
        var watch = Stopwatch.StartNew();
        try
        {
            var runner = new ServiceOtaRunner(this,
                message => AppendLog("BATCH " + message),
                progress => RunOnUiThread(() => UpdateBatchItemProgress(item, progress)));
            ServiceOtaOutcome outcome = await runner.UpgradeAsync(item.Target.Mac, image, string.Empty, itemCts.Token);
            item.After = outcome.After;
            item.AfterBuildId = outcome.AfterBuildId;
            item.Version = outcome.VerifiedVersion;
            item.Board = outcome.VerifiedBoard;
            item.Message = outcome.Message;
            item.Status = outcome.State switch
            {
                ServiceOtaState.Success => BatchItemStatus.Success,
                ServiceOtaState.FailedUncertain => BatchItemStatus.Uncertain,
                _ => BatchItemStatus.Failed
            };
        }
        catch (OperationCanceledException)
        {
            item.Status = runCts.IsCancellationRequested ? BatchItemStatus.Cancelled : BatchItemStatus.Uncertain;
            item.Message = "升级已取消或超时；若写入已开始，结果待确认，请重新连接核对。";
        }
        catch (Exception ex)
        {
            item.Status = BatchItemStatus.Uncertain;
            item.Message = ex.Message;
        }
        item.DurationSeconds = watch.Elapsed.TotalSeconds;
        item.FinishedAt = DateTimeOffset.Now;
        AppendLog($"BATCH_ITEM mac={item.Target.Mac} status={item.Status} seconds={item.DurationSeconds:F1} message={item.Message}");
        RunOnUiThread(RefreshBatchUiState);
    }

    private void UpdateBatchItemProgress(ServiceBatchItem item, ServiceOtaProgress progress)
    {
        item.Percent = progress.Percent;
        if (!ReferenceEquals(item, _batchCurrentItem)) return;
        if (_batchProgressBar is not null)
            _batchProgressBar.Progress = (int)Math.Clamp(progress.Percent, 0, 100);
        if (_batchProgressDetail is not null)
        {
            string rate = progress.BytesPerSecond > 0 ? $" · {progress.BytesPerSecond:F0} B/s" : string.Empty;
            double elapsed = Math.Max(0, (DateTimeOffset.Now - item.StartedAt).TotalSeconds);
            _batchProgressDetail.Text =
                $"{progress.Stage} · {progress.Percent:F1}%{rate}\n{progress.SentBytes:N0}/{progress.TotalBytes:N0} 字节 · 已用时 {elapsed:F0} 秒";
        }
    }

    private Task PauseBatchAsync()
    {
        if (_batchState == BatchRunState.Paused)
        {
            _batchPauseRequested = false;
            _batchState = BatchRunState.Running;
            SetStatus("继续批量升级");
        }
        else if (_batchState == BatchRunState.Running)
        {
            _batchPauseRequested = true;
            SetStatus("将在当前设备完成后暂停");
        }
        RefreshBatchUiState();
        return Task.CompletedTask;
    }

    private Task StopBatchAsync()
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused)
        {
            _batchStopRequested = true;
            _batchPauseRequested = false;
            try { _batchRunCts?.Cancel(); } catch (ObjectDisposedException) { }
            SetStatus("正在停止批量升级；当前正在写入的设备结果可能需要重新连接核对");
        }
        RefreshBatchUiState();
        return Task.CompletedTask;
    }

    private async Task RetryFailedBatchAsync()
    {
        if (_batchState is not (BatchRunState.Completed or BatchRunState.Stopped) || _uiBusy || _batchStarting) return;
        _batchStarting = true;
        RunOnUiThread(RefreshBatchUiState);
        try
        {
        List<ServiceBatchItem> failed = _batchItems
            .Where(item => item.Status is BatchItemStatus.Failed or BatchItemStatus.Uncertain)
            .ToList();
        if (failed.Count == 0) { SetStatus("没有需要重试的失败设备"); return; }
        if (!TryGetServiceFirmware(out FirmwareImage? image, out string error) || image is null)
        {
            SetStatus(error, true);
            return;
        }
        bool uncertain = failed.Any(item => item.Status == BatchItemStatus.Uncertain);
        string list = string.Join("\n", failed.Select((item, index) =>
            $"{index + 1}. {item.Target.Mac}  {StatusText(item.Status)}"));
        string detail = $"将只重试以下 {failed.Count} 台设备：\n{list}\n\n固件 {image.FileName}" +
            (uncertain ? "\n\n其中包含写入结果未确认的设备：请先确认设备已重新上电/可连接，App 会重新连接并执行身份与固件核对；不要在状态不明时反复写入。" : string.Empty) +
            "\n\n是否开始重试？";
        if (!await ConfirmAsync("重试失败设备", detail)) return;
        RunOnUiThread(() =>
        {
            _batchTargets.Clear();
            foreach (ServiceBatchItem item in failed)
                _batchTargets.Add(new ServiceBatchTarget { Mac = item.Target.Mac, Name = item.Target.Name, Rssi = item.Target.Rssi });
            RenderBatchTargets();
        });
        await ExecuteBatchAsync(image);
        }
        finally
        {
            _batchStarting = false;
            RunOnUiThread(RefreshBatchUiState);
        }
    }

    private Task ExportBatchReportAsync()
    {
        if (_batchLastReport is null)
        {
            SetStatus("暂无可导出的批量结果", true);
            return Task.CompletedTask;
        }
        try
        {
            SaveBatchReport(_batchLastReport, out string jsonPath, out string csvPath);
            _batchLastReportPath = jsonPath;
            SetStatus("报告已保存：\n" + jsonPath + "\n" + csvPath);
            RefreshBatchUiState();
        }
        catch (Exception ex) { SetStatus("导出报告失败：" + ex.Message, true); }
        return Task.CompletedTask;
    }

    private Task NewBatchAsync()
    {
        if (_batchState is BatchRunState.Running or BatchRunState.Paused) return Task.CompletedTask;
        _batchTargets.Clear();
        _batchItems.Clear();
        _batchState = BatchRunState.Idle;
        _batchCurrentItem = null;
        _batchLastReport = null;
        _batchLastReportPath = null;
        RenderBatchTargets();
        RefreshBatchUiState();
        SetStatus("已新建批次，请选择固件并添加设备");
        return Task.CompletedTask;
    }

    private void RefreshBatchUiState()
    {
        if (_batchSetupPanel is null || _batchProgressPanel is null) return;
        bool idle = _batchState == BatchRunState.Idle;
        bool running = _batchState is BatchRunState.Running or BatchRunState.Paused;
        _batchSetupPanel.Visibility = idle ? ViewStates.Visible : ViewStates.Gone;
        _batchProgressPanel.Visibility = idle ? ViewStates.Gone : ViewStates.Visible;
        if (TryGetServiceFirmware(out FirmwareImage? image, out string error) && image is not null)
        {
            if (_batchFirmwareView is not null && idle)
                _batchFirmwareView.Text = ServiceFirmwareDescription(image) + "\n✓ 固件预检通过";
        }
        else if (idle && _batchFirmwareView is not null)
        {
            _batchFirmwareView.Text = (string.IsNullOrWhiteSpace(_firmwarePath)
                ? "尚未选择固件" : Path.GetFileName(_firmwarePath)) + "\n" + error;
        }
        bool firmwareOk = image is not null;
        if (_batchStartButton is not null)
        {
            _batchStartButton.Enabled = idle && !_uiBusy && !_batchStarting && firmwareOk && _batchTargets.Count > 0;
            _batchStartButton.Alpha = _batchStartButton.Enabled ? 1f : 0.4f;
        }
        if (_batchPauseButton is not null)
        {
            _batchPauseButton.Visibility = running ? ViewStates.Visible : ViewStates.Gone;
            _batchPauseButton.Text = _batchState == BatchRunState.Paused ? "继续"
                : _batchPauseRequested ? "暂停中…" : "暂停";
            _batchPauseButton.Enabled = running;
            _batchPauseButton.Alpha = running ? 1f : 0.4f;
        }
        if (_batchStopButton is not null)
        {
            _batchStopButton.Visibility = running ? ViewStates.Visible : ViewStates.Gone;
            _batchStopButton.Enabled = running;
            _batchStopButton.Alpha = running ? 1f : 0.4f;
        }
        bool finished = _batchState is BatchRunState.Completed or BatchRunState.Stopped;
        if (_batchRetryButton is not null)
        {
            _batchRetryButton.Visibility = finished ? ViewStates.Visible : ViewStates.Gone;
            bool retryable = finished && !_uiBusy && !_batchStarting &&
                _batchItems.Any(item => item.Status is BatchItemStatus.Failed or BatchItemStatus.Uncertain);
            _batchRetryButton.Enabled = retryable;
            _batchRetryButton.Alpha = retryable ? 1f : 0.4f;
        }
        if (_batchExportButton is not null)
        {
            _batchExportButton.Visibility = finished ? ViewStates.Visible : ViewStates.Gone;
            _batchExportButton.Enabled = finished && _batchLastReport is not null;
            _batchExportButton.Alpha = _batchExportButton.Enabled ? 1f : 0.4f;
        }
        if (_batchNewButton is not null)
        {
            _batchNewButton.Visibility = finished ? ViewStates.Visible : ViewStates.Gone;
            _batchNewButton.Enabled = finished && !_batchStarting;
            _batchNewButton.Alpha = finished ? 1f : 0.4f;
        }
        for (int i = 0; i < _navButtons.Count; i++)
        {
            bool allow = !running || _navDestinations[i] == BatchHomePage;
            _navButtons[i].Enabled = allow;
            _navButtons[i].Alpha = allow ? 1f : 0.4f;
        }
        if (_connectionView is not null)
        {
            _connectionView.Enabled = !running;
            _connectionView.Alpha = running ? 0.4f : 1f;
        }
        if (!idle) UpdateBatchResultText();
    }

    private void UpdateBatchResultText()
    {
        int success = _batchItems.Count(item => item.Status == BatchItemStatus.Success);
        int failed = _batchItems.Count(item => item.Status == BatchItemStatus.Failed);
        int uncertain = _batchItems.Count(item => item.Status == BatchItemStatus.Uncertain);
        int stopped = _batchItems.Count(item => item.Status == BatchItemStatus.Cancelled);
        int done = success + failed + uncertain + stopped;
        string state = _batchState switch
        {
            BatchRunState.Running => "批量升级中",
            BatchRunState.Paused => "已暂停",
            BatchRunState.Completed => "批量升级完成",
            BatchRunState.Stopped => "批量升级已停止",
            _ => "尚未开始"
        };
        string firmware = _batchActiveImage is not null ? _batchActiveImage.FileName : "—";
        if (_batchResultSummary is not null)
        {
            _batchResultSummary.Text =
                $"{state} · 已完成 {done}/{_batchItems.Count}\n" +
                $"成功 {success} · 失败 {failed} · 结果待确认 {uncertain} · 停止/未执行 {stopped}\n" +
                $"固件 {firmware}";
        }
        if (_batchCurrentView is not null)
        {
            if (_batchState == BatchRunState.Paused)
                _batchCurrentView.Text = "已暂停：当前设备完成后等待，点击“继续”恢复队列。";
            else if (_batchCurrentItem is { } current && _batchState == BatchRunState.Running)
                _batchCurrentView.Text = $"当前设备：{current.Target.Mac}\n{(string.IsNullOrWhiteSpace(current.Target.Name) ? string.Empty : current.Target.Name + " · ")}{current.Message}";
            else if (_batchState == BatchRunState.Completed)
                _batchCurrentView.Text = "全部设备处理完成。失败/结果待确认的设备可点击“重试失败设备”或重新扫码核对。";
            else if (_batchState == BatchRunState.Stopped)
                _batchCurrentView.Text = "批量升级已停止；正在写入或已开始写入的设备请重新连接核对后再决定是否重试。";
            else
                _batchCurrentView.Text = "等待开始";
        }
        if (_batchProgressBar is not null)
        {
            if (_batchState == BatchRunState.Completed) _batchProgressBar.Progress = 100;
            else if (_batchCurrentItem is { } current) _batchProgressBar.Progress = (int)Math.Clamp(current.Percent, 0, 100);
            else if (_batchState is BatchRunState.Stopped or BatchRunState.Paused) _batchProgressBar.Progress = 0;
        }
        if (_batchProgressDetail is not null)
        {
            _batchProgressDetail.Text = _batchCurrentItem is { } current && _batchState == BatchRunState.Running
                ? $"{current.Message} · {current.Percent:F1}%"
                : _batchState == BatchRunState.Completed ? "报告已生成，可导出。" : "请保持 App 在前台并保持屏幕常亮。";
        }
        if (_batchReportStatus is not null)
            _batchReportStatus.Text = string.IsNullOrWhiteSpace(_batchLastReportPath)
                ? "" : "最近报告：" + _batchLastReportPath;
        if (_batchItemsContainer is not null)
        {
            _batchItemsContainer.RemoveAllViews();
            foreach (ServiceBatchItem item in _batchItems)
            {
                var builder = new StringBuilder();
                builder.AppendLine($"{StatusText(item.Status)} · {item.Target.Mac}" +
                    (string.IsNullOrWhiteSpace(item.Target.Name) ? string.Empty : " · " + item.Target.Name));
                builder.AppendLine($"{item.Message} · {item.DurationSeconds:F1} 秒");
                if (item.After is { } identity)
                    builder.AppendLine($"序列号 {identity.Serial} · 软件 {identity.Software}");
                if (item.Version is uint version)
                    builder.AppendLine($"固件版本 {version:X8}");
                var block = DataBlock(builder.ToString().TrimEnd());
                block.SetTextColor(Color.ParseColor(item.Status switch
                {
                    BatchItemStatus.Success => Accent,
                    BatchItemStatus.Failed or BatchItemStatus.Uncertain => "#A33625",
                    _ => Ink
                }));
                _batchItemsContainer.AddView(block);
            }
        }
    }

    private static string StatusText(BatchItemStatus status) => status switch
    {
        BatchItemStatus.Waiting => "等待",
        BatchItemStatus.Running => "进行中",
        BatchItemStatus.Success => "成功",
        BatchItemStatus.Failed => "失败",
        BatchItemStatus.Uncertain => "结果待确认",
        BatchItemStatus.Cancelled => "已停止/未执行",
        _ => status.ToString()
    };

    private ServiceBatchReport BuildBatchReport(DateTimeOffset startedAt, FirmwareImage image)
    {
        var report = new ServiceBatchReport
        {
            StartedAt = startedAt,
            FinishedAt = DateTimeOffset.Now,
            FirmwareFile = image.FileName,
            FirmwareSize = image.ImageSize,
            FirmwareSha256 = Convert.ToHexString(SHA256.HashData(image.Bytes)),
            FirmwareKind = image.IsSerialPackage ? "YMODEM" : "TelinkStrictBin",
            FirmwareVersion = image.IsSerialPackage ? image.Package!.Version.ToString("X8") : null
        };
        foreach (ServiceBatchItem item in _batchItems)
        {
            report.Devices.Add(new ServiceBatchDeviceReport
            {
                Mac = item.Target.Mac,
                Name = item.Target.Name,
                Result = StatusText(item.Status),
                OutcomeUncertain = item.Status == BatchItemStatus.Uncertain,
                Message = item.Message,
                DurationSeconds = Math.Round(item.DurationSeconds, 1),
                StartedAt = item.StartedAt,
                FinishedAt = item.FinishedAt,
                Serial = item.After?.Serial,
                Software = item.After?.Software,
                Version = item.Version?.ToString("X8"),
                Board = item.Board?.ToString("X8")
            });
        }
        return report;
    }

    private void SaveBatchReport(ServiceBatchReport report, out string jsonPath, out string csvPath)
    {
        string directory = ServiceOutputDirectory();
        string stamp = DateTimeOffset.Now.ToString("yyyyMMdd_HHmmss_fff");
        jsonPath = Path.Combine(directory, $"batch_ota_{stamp}.json");
        csvPath = Path.Combine(directory, $"batch_ota_{stamp}.csv");
        report.FinishedAt = DateTimeOffset.Now;
        File.WriteAllText(jsonPath, JsonSerializer.Serialize(report, BatchReportJsonOptions), new UTF8Encoding(false));
        var csv = new StringBuilder();
        csv.AppendLine("mac,name,result,outcome_uncertain,duration_seconds,serial,software,version,board,message");
        foreach (ServiceBatchDeviceReport device in report.Devices)
        {
            csv.AppendLine(string.Join(",",
                Csv(device.Mac), Csv(device.Name), Csv(device.Result), device.OutcomeUncertain ? "true" : "false",
                device.DurationSeconds.ToString(System.Globalization.CultureInfo.InvariantCulture),
                Csv(device.Serial), Csv(device.Software), Csv(device.Version), Csv(device.Board), Csv(device.Message)));
        }
        File.WriteAllText(csvPath, csv.ToString(), new UTF8Encoding(false));
    }

    private static string Csv(string? value) => "\"" + (value ?? string.Empty).Replace("\"", "\"\"") + "\"";

    private void RefreshBatchRecords()
    {
        if (_batchRecordsContainer is null) return;
        _batchRecordsContainer.RemoveAllViews();
        try
        {
            FileInfo[] files = new DirectoryInfo(ServiceOutputDirectory())
                .EnumerateFiles("batch_ota_*.json")
                .OrderByDescending(file => file.LastWriteTimeUtc).Take(30).ToArray();
            if (files.Length == 0)
            {
                _batchRecordsContainer.AddView(Note("暂无批量升级记录。"));
                return;
            }
            foreach (FileInfo file in files)
            {
                ServiceBatchReport? report = null;
                try
                {
                    report = JsonSerializer.Deserialize<ServiceBatchReport>(
                        File.ReadAllText(file.FullName, Encoding.UTF8), BatchReportJsonOptions);
                }
                catch (Exception ex) { AppendLog("BATCH_RECORD_READ_FAIL " + file.Name + " " + ex.Message); }
                string summary = report is null
                    ? file.Name
                    : $"{report.StartedAt.ToLocalTime():MM-dd HH:mm} · {report.FirmwareFile}\n" +
                      $"成功 {report.Devices.Count(device => device.Result == "成功")} · 失败 {report.Devices.Count(device => device.Result == "失败")} · " +
                      $"待确认 {report.Devices.Count(device => device.OutcomeUncertain)}";
                var button = MobileButton(summary);
                ServiceBatchReport? captured = report;
                string path = file.FullName;
                button.Click += (_, _) =>
                {
                    if (captured is null)
                    {
                        SetStatus("无法读取报告：" + path, true);
                        return;
                    }
                    var detail = new StringBuilder();
                    detail.AppendLine($"固件 {captured.FirmwareFile} · {captured.FirmwareSize:N0} 字节");
                    detail.AppendLine($"SHA-256 {captured.FirmwareSha256}");
                    detail.AppendLine($"开始 {captured.StartedAt.ToLocalTime():yyyy-MM-dd HH:mm:ss} · 结束 {captured.FinishedAt.ToLocalTime():HH:mm:ss}");
                    foreach (ServiceBatchDeviceReport device in captured.Devices)
                    {
                        detail.AppendLine();
                        detail.AppendLine($"{device.Mac} · {device.Result}" +
                            (string.IsNullOrWhiteSpace(device.Name) ? string.Empty : " · " + device.Name));
                        if (!string.IsNullOrWhiteSpace(device.Serial)) detail.AppendLine($"序列号 {device.Serial}");
                        if (!string.IsNullOrWhiteSpace(device.Software)) detail.AppendLine($"软件 {device.Software}");
                        if (!string.IsNullOrWhiteSpace(device.Version)) detail.AppendLine($"版本 {device.Version}");
                        detail.AppendLine(device.Message);
                    }
                    var builder = new AlertDialog.Builder(this);
                    builder.SetTitle("批量升级报告");
                    builder.SetMessage(detail.ToString());
                    builder.SetPositiveButton("关闭", (_, _) => { });
                    var dialog = builder.Create();
                    if (dialog is not null) dialog.Show();
                };
                _batchRecordsContainer.AddView(button);
            }
        }
        catch (Exception ex)
        {
            _batchRecordsContainer.AddView(Note("读取记录失败：" + ex.Message));
        }
    }
}

public sealed class ServiceBatchReport
{
    public int Schema { get; set; } = 1;
    public DateTimeOffset StartedAt { get; set; }
    public DateTimeOffset FinishedAt { get; set; }
    public string FirmwareFile { get; set; } = string.Empty;
    public long FirmwareSize { get; set; }
    public string FirmwareSha256 { get; set; } = string.Empty;
    public string FirmwareKind { get; set; } = string.Empty;
    public string? FirmwareVersion { get; set; }
    public List<ServiceBatchDeviceReport> Devices { get; set; } = new();
}

public sealed class ServiceBatchDeviceReport
{
    public string Mac { get; set; } = string.Empty;
    public string Name { get; set; } = string.Empty;
    public string Result { get; set; } = string.Empty;
    public bool OutcomeUncertain { get; set; }
    public string Message { get; set; } = string.Empty;
    public double DurationSeconds { get; set; }
    public DateTimeOffset StartedAt { get; set; }
    public DateTimeOffset FinishedAt { get; set; }
    public string? Serial { get; set; }
    public string? Software { get; set; }
    public string? Version { get; set; }
    public string? Board { get; set; }
}
