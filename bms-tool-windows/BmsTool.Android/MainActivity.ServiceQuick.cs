using Android.Content;
using Android.Graphics;
using Android.Views;
using Android.Widget;
using BmsTool.Windows;
using System.Text;
using Path = System.IO.Path;

namespace BmsTool.Android;

public sealed partial class MainActivity
{
    private const int ServiceQuickQrRequest = 1009;
    private const int QuickOtaPage = 9, QuickScanPage = 10;

    private enum QuickStage { Idle, Preparing, Confirm, Upgrading, Success, Failed }

    private QuickStage _quickStage;
    private string? _quickMac, _quickName;
    private DeviceIdentity? _quickBefore, _quickAfter;
    private uint? _quickAfterBuildId;
    private ServiceDeviceSnapshot? _quickSnapshot;
    private string _quickIdentifyWarning = "", _quickResultMessage = "";
    private FirmwareImage? _quickActiveImage;
    private DateTimeOffset _quickStartedAt;
    private CancellationTokenSource? _quickCts, _quickScanCts;
    private TextView? _quickFirmwareCardView, _quickFirmwareStatusView, _quickPageFirmwareView;
    private TextView? _quickInfoView, _quickMessageView, _quickProgressDetail, _quickScanStatus;
    private ProgressBar? _quickProgressBar;
    private LinearLayout? _quickScanResults;
    private Button? _quickPrimaryButton, _quickSecondaryButton;

    private View BuildQuickMaintenanceCard()
    {
        var card = Card();
        card.AddView(Label("快捷维护", 18, Ink, true));
        card.AddView(Note("售后快捷版 · 每次扫码或选择一台设备后确认升级，免服务密码"));
        _quickFirmwareCardView = DataBlock("尚未选择固件");
        card.AddView(_quickFirmwareCardView);
        _quickFirmwareStatusView = Note("请选择 BIN 或 YMODEM 升级包（自动预检）");
        card.AddView(_quickFirmwareStatusView);
        card.AddView(ActionButton("选择 / 更换固件", PickFirmware, false));
        var quickQrButton = ActionButton("扫码连接并升级", StartServiceQuickQrAsync, false);
        StyleSelection(quickQrButton, true);
        card.AddView(quickQrButton);
        var quickScanButton = ActionButton("扫描附近设备并升级", StartServiceQuickScanAsync, false);
        card.AddView(quickScanButton);
        card.AddView(Note("识别到目标后先显示设备与固件确认页；升级期间请保持供电和蓝牙连接。"));
        RefreshQuickFirmwareUi();
        return card;
    }

    private void RefreshQuickFirmwareUi()
    {
        if (_quickFirmwareCardView is null || _quickFirmwareStatusView is null) return;
        if (TryGetServiceFirmware(out FirmwareImage? image, out string error) && image is not null)
        {
            _quickFirmwareCardView.Text = ServiceFirmwareDescription(image);
            _quickFirmwareStatusView.Text = "✓ 固件预检通过，可用于升级";
            _quickFirmwareStatusView.SetTextColor(Color.ParseColor(Accent));
            if (_quickPageFirmwareView is not null)
                _quickPageFirmwareView.Text = ServiceFirmwareDescription(image) + "\n✓ 固件预检通过";
        }
        else
        {
            _quickFirmwareCardView.Text = string.IsNullOrWhiteSpace(_firmwarePath)
                ? "尚未选择固件" : Path.GetFileName(_firmwarePath);
            _quickFirmwareStatusView.Text = error;
            _quickFirmwareStatusView.SetTextColor(Color.ParseColor("#A33625"));
            if (_quickPageFirmwareView is not null)
                _quickPageFirmwareView.Text = error;
        }
    }

    private Task StartServiceQuickQrAsync()
    {
        if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return Task.CompletedTask;
        if (!TryGetServiceFirmware(out _, out string error)) { SetStatus(error, true); return Task.CompletedTask; }
        StartServiceQrScan(ServiceQuickQrRequest);
        return Task.CompletedTask;
    }

    private async Task StartServiceQuickScanAsync()
    {
        if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return;
        if (!TryGetServiceFirmware(out _, out string error)) { SetStatus(error, true); return; }
        if (!EnsureBluetoothForService()) return;
        ShowPage(QuickScanPage);
        await RunQuickScanAsync();
    }

    private View BuildServiceQuickOtaPage()
    {
        var page = Page();
        page.AddView(SectionTitle("快捷升级"));
        _quickInfoView = DataBlock("请从首页扫码或选择设备");
        _quickInfoView.SetTextIsSelectable(true);
        page.AddView(_quickInfoView);
        _quickPageFirmwareView = DataBlock("尚未选择固件");
        page.AddView(_quickPageFirmwareView);
        _quickMessageView = Note("确认后将升级这一台设备。");
        page.AddView(_quickMessageView);
        _quickProgressBar = new ProgressBar(this, null, global::Android.Resource.Attribute.ProgressBarStyleHorizontal) { Max = 100 };
        _quickProgressBar.Visibility = ViewStates.Gone;
        page.AddView(_quickProgressBar);
        _quickProgressDetail = Note("");
        _quickProgressDetail.Visibility = ViewStates.Gone;
        page.AddView(_quickProgressDetail);
        var actions = Row();
        _quickPrimaryButton = MobileButton("开始升级");
        StyleSelection(_quickPrimaryButton, true);
        _quickPrimaryButton.Click += async (_, _) =>
        {
            try
            {
                if (_quickStage == QuickStage.Confirm) await StartQuickOtaAsync();
                else if (_quickStage is QuickStage.Success or QuickStage.Failed) await StartServiceQuickQrAsync();
            }
            catch (Exception ex) { SetStatus("升级操作失败：" + ex.Message, true); AppendLog(ex.ToString()); }
        };
        _quickSecondaryButton = MobileButton("取消");
        _quickSecondaryButton.Click += (_, _) =>
        {
            if (_quickStage is QuickStage.Preparing or QuickStage.Upgrading)
            {
                _quickCts?.Cancel();
                SetStatus("正在取消当前操作…");
            }
            else
            {
                _quickStage = QuickStage.Idle;
                ShowPage(BatteryPage);
            }
        };
        AddEqual(actions, _quickPrimaryButton);
        AddEqual(actions, _quickSecondaryButton);
        page.AddView(actions);
        return Wrap(page);
    }

    private View BuildServiceQuickScanPage()
    {
        var page = Page();
        page.AddView(ActionButton("‹ 返回首页", () =>
        {
            _quickScanCts?.Cancel();
            ShowPage(BatteryPage);
            return Task.CompletedTask;
        }, false));
        page.AddView(SectionTitle("选择附近设备"));
        page.AddView(Note("只列出 BT_ / BT- 设备；点击一台设备后进入升级确认，不自动选择第一台。"));
        _quickScanStatus = DataBlock("尚未扫描");
        page.AddView(_quickScanStatus);
        _quickScanResults = new LinearLayout(this) { Orientation = Orientation.Vertical };
        page.AddView(_quickScanResults);
        page.AddView(ActionButton("重新扫描", RunQuickScanAsync, false));
        return Wrap(page);
    }

    private async Task RunQuickScanAsync()
    {
        if (_uiBusy) return;
        if (!TryGetServiceFirmware(out _, out string error))
        {
            if (_quickScanStatus is not null) _quickScanStatus!.Text = error;
            return;
        }
        if (!EnsureBluetoothForService()) return;
        _quickScanCts?.Cancel();
        _quickScanCts?.Dispose();
        _quickScanCts = new CancellationTokenSource();
        CancellationToken token = _quickScanCts.Token;
        var seen = new Dictionary<string, AndroidScanDevice>(StringComparer.OrdinalIgnoreCase);
        RunOnUiThread(() =>
        {
            _quickScanResults?.RemoveAllViews();
            if (_quickScanStatus is not null) _quickScanStatus!.Text = "正在扫描附近 BT_ / BT- 设备…";
        });
        try
        {
            await AndroidBleScanner.ScanAsync(this, TimeSpan.FromSeconds(7), device => RunOnUiThread(() =>
            {
                seen[device.Mac] = device;
                RenderQuickScanResults(seen.Values.OrderByDescending(item => item.Rssi));
            }), token);
            RunOnUiThread(() =>
            {
                if (_quickScanStatus is not null)
                    _quickScanStatus!.Text = seen.Count == 0
                        ? "未发现 BT_ / BT- 设备；请确认设备未被其他手机或电脑连接"
                        : $"扫描完成，共 {seen.Count} 台设备；点击设备进入升级确认";
            });
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            RunOnUiThread(() => { if (_quickScanStatus is not null) _quickScanStatus!.Text = "扫描失败：" + ex.Message; });
        }
    }

    private void RenderQuickScanResults(IEnumerable<AndroidScanDevice> devices)
    {
        if (_quickScanResults is null) return;
        _quickScanResults.RemoveAllViews();
        foreach (AndroidScanDevice device in devices)
        {
            var button = MobileButton($"{device.Name}\n{device.Mac}  ·  信号 {device.Rssi} dBm");
            button.Click += async (_, _) =>
            {
                if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return;
                _quickScanCts?.Cancel();
                await BeginQuickConfirmAsync(device.Mac, device.Name);
            };
            _quickScanResults.AddView(button);
        }
    }

    private async Task HandleServiceQuickQrResultAsync(Intent? data)
    {
        if (!BluetoothMacCode.TryParse(data?.GetStringExtra(QrScanActivity.MacExtra), out string mac))
        {
            SetStatus("扫码内容不是有效蓝牙 MAC 地址", true);
            return;
        }
        AppendLog("QUICK_QR_TARGET mac=" + mac);
        await BeginQuickConfirmAsync(mac, string.Empty);
    }

    private async Task BeginQuickConfirmAsync(string mac, string name)
    {
        if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return;
        if (!BluetoothMacCode.TryParse(mac, out string normalized))
        {
            SetStatus("目标不是有效的蓝牙 MAC 地址", true);
            return;
        }
        if (!TryGetServiceFirmware(out FirmwareImage? image, out string error) || image is null)
        {
            SetStatus(error, true);
            return;
        }
        if (_mobileCalibrationSession is not null)
        {
            SetStatus("请先完成或取消电流校准。", true);
            return;
        }
        _quickMac = normalized;
        _quickName = name;
        _quickActiveImage = image;
        _quickBefore = null;
        _quickAfter = null;
        _quickAfterBuildId = null;
        _quickSnapshot = null;
        _quickIdentifyWarning = string.Empty;
        _quickResultMessage = string.Empty;
        _quickStage = QuickStage.Preparing;
        _selectedMac = normalized;
        AppendLog($"QUICK_OTA_TARGET mac={normalized} file={image.FileName}");
        ShowPage(QuickOtaPage);
        RefreshQuickOtaUi();

        var cts = new CancellationTokenSource();
        _quickCts = cts;
        SetBusy(true);
        bool gate = false;
        try
        {
            await _operationGate.WaitAsync(cts.Token);
            gate = true;
            await DisposeConnectionCoreAsync();
            _selectedMac = normalized;
            using var identifyCts = CancellationTokenSource.CreateLinkedTokenSource(cts.Token);
            identifyCts.CancelAfter(TimeSpan.FromSeconds(20));
            bool connected = false;
            try
            {
                await using var transport = new AndroidBmsBleTransport(this, normalized);
                transport.ConnectionProgress += message => AppendLog("QUICK_IDENTIFY " + message);
                await transport.ConnectAsync(identifyCts.Token);
                connected = true;
                await using var client = new BmsClient(transport);
                client.Log += message => AppendLog("QUICK_IDENTIFY " + message);
                await client.ProbeAsync(identifyCts.Token);
                DeviceIdentity identity = await client.ReadIdentityAsync(normalized, name, identifyCts.Token);
                _quickBefore = identity;
                uint? buildId = null;
                try { buildId = await client.TryReadFirmwareBuildIdAsync(identifyCts.Token); }
                catch (Exception ex) when (ex is IOException or TimeoutException or InvalidDataException or BmsModbusException)
                { AppendLog("QUICK_BUILD_ID " + ex.Message); }
                BatterySnapshot? battery = null;
                string? batteryError = null;
                try { battery = await client.ReadBatteryAsync(identifyCts.Token); }
                catch (Exception ex) when (ex is IOException or TimeoutException or InvalidDataException or BmsModbusException)
                { batteryError = ex.Message; }
                _quickSnapshot = new ServiceDeviceSnapshot(normalized, identity, battery, buildId, batteryError);
            }
            catch (OperationCanceledException) when (cts.IsCancellationRequested) { throw; }
            catch (Exception ex) when (connected && (ex is IOException or TimeoutException or InvalidDataException or BmsModbusException or OperationCanceledException))
            {
                _quickIdentifyWarning = "APP 信息未读取（可能处于 Boot 或设备无响应）：" + ex.Message;
            }
            _quickStage = QuickStage.Confirm;
        }
        catch (OperationCanceledException)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "已取消读取设备信息。";
        }
        catch (Exception ex)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "连接或读取设备信息失败：" + ex.Message;
        }
        finally
        {
            if (gate) _operationGate.Release();
            if (ReferenceEquals(_quickCts, cts)) _quickCts = null;
            cts.Dispose();
            SetBusy(false);
            RunOnUiThread(RefreshQuickOtaUi);
        }
    }

    private string QuickIdentityText()
    {
        var builder = new StringBuilder();
        builder.AppendLine($"目标设备  {(string.IsNullOrWhiteSpace(_quickName) ? "—" : _quickName)}");
        builder.AppendLine($"MAC  {_quickMac ?? "—"}");
        if (_quickBefore is { } before)
        {
            builder.AppendLine($"序列号  {before.Serial}");
            builder.AppendLine($"硬件/软件  {before.Hardware} / {before.Software}");
        }
        if (_quickSnapshot?.BuildId is uint buildId) builder.AppendLine($"Build ID  {buildId:x8}");
        if (_quickSnapshot?.Battery is { } battery)
            builder.AppendLine($"实时  SOC {battery.SocPercent}% · 总压 {battery.PackVoltageDisplay} · {battery.WorkState}");
        if (!string.IsNullOrWhiteSpace(_quickIdentifyWarning))
            builder.AppendLine("注意  " + _quickIdentifyWarning);
        return builder.ToString().TrimEnd();
    }

    private void RefreshQuickOtaUi()
    {
        RefreshQuickFirmwareUi();
        if (_quickPrimaryButton is null || _quickSecondaryButton is null) return;
        bool hasInfo = _quickInfoView is not null;
        _quickPrimaryButton.Visibility = ViewStates.Visible;
        _quickSecondaryButton.Visibility = ViewStates.Visible;
        _quickPrimaryButton.Enabled = false;
        _quickPrimaryButton.Alpha = 0.4f;
        _quickSecondaryButton.Enabled = true;
        _quickSecondaryButton.Alpha = 1f;
        if (_quickProgressBar is not null) _quickProgressBar.Visibility = ViewStates.Gone;
        if (_quickProgressDetail is not null) _quickProgressDetail.Visibility = ViewStates.Gone;
        string info = QuickIdentityText();
        string message = string.Empty;
        switch (_quickStage)
        {
            case QuickStage.Idle:
                if (hasInfo) _quickInfoView!.Text = "请从首页扫码或选择设备";
                _quickPrimaryButton.Visibility = ViewStates.Gone;
                _quickSecondaryButton.Visibility = ViewStates.Gone;
                message = "请从首页开始快捷升级。";
                break;
            case QuickStage.Preparing:
                if (hasInfo) _quickInfoView!.Text = info + "\n正在读取设备信息…";
                _quickPrimaryButton.Visibility = ViewStates.Gone;
                _quickSecondaryButton.Text = "取消";
                message = "正在连接并读取设备信息，请稍候。";
                break;
            case QuickStage.Confirm:
                if (hasInfo) _quickInfoView!.Text = info;
                _quickPrimaryButton.Text = "开始升级";
                _quickPrimaryButton.Enabled = true;
                _quickPrimaryButton.Alpha = 1f;
                _quickSecondaryButton.Text = "取消";
                message = "请核对目标设备与固件。升级期间保持 BMS 供电和手机蓝牙开启；确认后开始写入。";
                break;
            case QuickStage.Upgrading:
                if (hasInfo) _quickInfoView!.Text = info;
                _quickPrimaryButton.Visibility = ViewStates.Gone;
                _quickSecondaryButton.Text = "取消升级";
                if (_quickProgressBar is not null) _quickProgressBar.Visibility = ViewStates.Visible;
                if (_quickProgressDetail is not null) _quickProgressDetail.Visibility = ViewStates.Visible;
                message = "正在升级，请勿断电、关闭蓝牙或离开设备附近。";
                break;
            case QuickStage.Success:
                if (hasInfo)
                {
                    var text = new StringBuilder(info);
                    if (_quickBefore is { } before && _quickAfter is { } after)
                    {
                        text.AppendLine();
                        text.AppendLine($"序列号  {before.Serial} → {after.Serial}");
                        text.AppendLine($"软件  {before.Software} → {after.Software}");
                    }
                    else if (_quickAfter is { } onlyAfter)
                    {
                        text.AppendLine();
                        text.AppendLine($"序列号  {onlyAfter.Serial}");
                        text.AppendLine($"软件  {onlyAfter.Software}");
                    }
                    if (_quickAfterBuildId is uint buildId) text.AppendLine($"升级后 Build ID  {buildId:x8}");
                    _quickInfoView!.Text = text.ToString().TrimEnd();
                }
                _quickPrimaryButton.Text = "继续扫码下一台";
                _quickPrimaryButton.Enabled = true;
                _quickPrimaryButton.Alpha = 1f;
                _quickSecondaryButton.Text = "返回首页";
                if (_quickProgressBar is not null)
                {
                    _quickProgressBar.Visibility = ViewStates.Visible;
                    _quickProgressBar.Progress = 100;
                }
                message = string.IsNullOrWhiteSpace(_quickResultMessage) ? "升级成功，已完成回读确认。" : _quickResultMessage;
                break;
            case QuickStage.Failed:
                if (hasInfo) _quickInfoView!.Text = info;
                _quickPrimaryButton.Text = "重新扫码";
                _quickPrimaryButton.Enabled = true;
                _quickPrimaryButton.Alpha = 1f;
                _quickSecondaryButton.Text = "返回首页";
                message = (string.IsNullOrWhiteSpace(_quickResultMessage) ? "升级未完成。" : _quickResultMessage)
                    + "\n如已开始写入但结果不确定，请先重新连接核对设备，不要盲目重复写入。";
                break;
        }
        if (_quickMessageView is not null) _quickMessageView.Text = message;
    }

    private async Task StartQuickOtaAsync()
    {
        if (_uiBusy || _quickStage != QuickStage.Confirm || _quickActiveImage is null ||
            string.IsNullOrWhiteSpace(_quickMac)) return;
        FirmwareImage image = _quickActiveImage;
        string mac = _quickMac!;
        _quickStage = QuickStage.Upgrading;
        _quickResultMessage = string.Empty;
        _quickStartedAt = DateTimeOffset.Now;
        if (_quickProgressBar is not null) _quickProgressBar.Progress = 0;
        if (_quickProgressDetail is not null) _quickProgressDetail.Text = "准备升级…";
        var cts = new CancellationTokenSource(ServiceOtaRunner.OperationTimeout(image));
        _quickCts = cts;
        RefreshQuickOtaUi();
        SetBusy(true);
        RunOnUiThread(() => Window?.AddFlags(WindowManagerFlags.KeepScreenOn));
        bool gate = false;
        try
        {
            await _operationGate.WaitAsync(cts.Token);
            gate = true;
            await DisposeConnectionCoreAsync();
            var runner = new ServiceOtaRunner(this,
                message => AppendLog("QUICK_OTA " + message),
                progress => RunOnUiThread(() => UpdateQuickProgress(progress)));
            ServiceOtaOutcome outcome = await runner.UpgradeAsync(mac, image, string.Empty, cts.Token);
            _quickAfter = outcome.After;
            _quickAfterBuildId = outcome.AfterBuildId;
            if (outcome.Success)
            {
                _quickStage = QuickStage.Success;
                _quickResultMessage = outcome.Message;
                SetStatus($"升级成功 · {mac}");
                AppendLog($"QUICK_OTA_SUCCESS mac={mac} file={image.FileName} serial='{outcome.After?.Serial}'");
            }
            else
            {
                _quickStage = QuickStage.Failed;
                _quickResultMessage = outcome.Message;
                SetStatus($"升级未完成 · {mac}", true);
                AppendLog($"QUICK_OTA_FAIL mac={mac} state={outcome.State} message={outcome.Message}");
            }
        }
        catch (OperationCanceledException)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "升级已取消；如已开始写入，结果待确认，请重新连接核对。";
            SetStatus("升级已取消 · " + mac, true);
        }
        catch (Exception ex)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "升级失败：" + ex.Message;
            SetStatus("升级失败 · " + mac, true);
            AppendLog("QUICK_OTA_EXCEPTION " + ex);
        }
        finally
        {
            if (gate) _operationGate.Release();
            if (ReferenceEquals(_quickCts, cts)) _quickCts = null;
            cts.Dispose();
            RunOnUiThread(() => Window?.ClearFlags(WindowManagerFlags.KeepScreenOn));
            SetBusy(false);
            RunOnUiThread(RefreshQuickOtaUi);
        }
    }

    private void UpdateQuickProgress(ServiceOtaProgress progress)
    {
        if (_quickProgressBar is not null)
            _quickProgressBar.Progress = (int)Math.Clamp(progress.Percent, 0, 100);
        if (_quickProgressDetail is not null)
        {
            string rate = progress.BytesPerSecond > 0 ? $" · {progress.BytesPerSecond:F0} B/s" : string.Empty;
            _quickProgressDetail.Text =
                $"{progress.Stage} · {progress.Percent:F1}%{rate}\n{progress.SentBytes:N0}/{progress.TotalBytes:N0} 字节 · 用时 {(DateTimeOffset.Now - _quickStartedAt).TotalSeconds:F0} 秒";
        }
    }
}
