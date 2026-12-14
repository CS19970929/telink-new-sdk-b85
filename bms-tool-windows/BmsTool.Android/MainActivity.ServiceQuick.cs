using Android.App;
using Android.Content;
using Android.Graphics;
using Android.Views;
using Android.Widget;
using BmsTool.Windows;
using System.Security.Cryptography;
using System.Text;
using Path = System.IO.Path;

namespace BmsTool.Android;

public sealed partial class MainActivity
{
    private const int ServiceQuickQrRequest = 1009;
    private const int QuickOtaPage = 9, QuickScanPage = 10;

    private enum QuickStage { Idle, Preparing, Confirm, Upgrading, Success, Failed }
    private enum QuickFirmwarePendingAction { None, Qr, Scan }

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
    private Button? _quickPrimaryButton, _quickSecondaryButton, _quickScanNextButton;
    private QuickFirmwarePendingAction _quickPendingFirmwareAction;
    private TextView? _quickHistorySummary;
    private LinearLayout? _quickHistoryRows;

    private View BuildQuickMaintenanceCard()
    {
        var card = Card();
        card.AddView(Label("快捷维护", 18, Ink, true));
        card.AddView(Note("售后快捷版 · 每次扫码或选择一台设备后确认升级，免服务密码"));
        _quickFirmwareCardView = DataBlock("尚未选择固件");
        card.AddView(_quickFirmwareCardView);
        _quickFirmwareStatusView = Note("请选择 BIN 或 YMODEM 升级包（自动预检）");
        card.AddView(_quickFirmwareStatusView);
        var firmwareActions = Row();
        AddEqual(firmwareActions, ActionButton("选择 / 更换固件", PickFirmware, false));
        AddEqual(firmwareActions, ActionButton("从收件箱选择", ShowQuickFirmwareInboxAsync, false));
        card.AddView(firmwareActions);
        var quickQrButton = ActionButton("扫码连接并升级", StartServiceQuickQrAsync, false);
        StyleSelection(quickQrButton, true);
        card.AddView(quickQrButton);
        var quickScanButton = ActionButton("扫描附近设备并升级", StartServiceQuickScanAsync, false);
        card.AddView(quickScanButton);
        card.AddView(Note("识别到目标后先显示设备与固件确认页；升级期间请保持 App 在前台、屏幕常亮和蓝牙连接。"));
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
        if (!EnsureQuickFirmwareForAction(QuickFirmwarePendingAction.Qr)) return Task.CompletedTask;
        StartServiceQrScan(ServiceQuickQrRequest);
        return Task.CompletedTask;
    }

    private async Task StartServiceQuickScanAsync()
    {
        if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return;
        if (!EnsureQuickFirmwareForAction(QuickFirmwarePendingAction.Scan)) return;
        if (!EnsureBluetoothForService()) return;
        ShowPage(QuickScanPage);
        await RunQuickScanAsync();
    }

    private bool EnsureQuickFirmwareForAction(QuickFirmwarePendingAction action)
    {
        if (TryGetServiceFirmware(out _, out _)) return true;
        _quickPendingFirmwareAction = action;
        SetStatus("请先选择固件；选择并预检通过后将自动继续");
        PickFirmware();
        return false;
    }

    private void OnQuickFirmwareImported(bool valid)
    {
        if (!valid)
        {
            _quickPendingFirmwareAction = QuickFirmwarePendingAction.None;
            return;
        }
        QuickFirmwarePendingAction action = _quickPendingFirmwareAction;
        _quickPendingFirmwareAction = QuickFirmwarePendingAction.None;
        if (action == QuickFirmwarePendingAction.Qr) _ = StartServiceQuickQrAsync();
        else if (action == QuickFirmwarePendingAction.Scan) _ = StartServiceQuickScanAsync();
    }

    private void OnQuickFirmwarePickerCanceled()
    {
        _quickPendingFirmwareAction = QuickFirmwarePendingAction.None;
        SetStatus("已取消选择固件");
    }

    private Task ShowQuickFirmwareInboxAsync()
    {
        if (_uiBusy || _quickStage is QuickStage.Preparing or QuickStage.Upgrading) return Task.CompletedTask;
        try
        {
            FileInfo[] files = new DirectoryInfo(FirmwareInboxDirectory()).EnumerateFiles()
                .Where(file => !file.Name.StartsWith(".", StringComparison.Ordinal))
                .OrderByDescending(file => file.LastWriteTimeUtc).Take(20).ToArray();
            if (files.Length == 0)
            {
                SetStatus("固件收件箱为空，请先选择固件", true);
                return Task.CompletedTask;
            }
            string[] items = files.Select(file =>
            {
                try
                {
                    FirmwareImage image = FirmwareImage.LoadForBluetoothUpgrade(file.FullName);
                    return $"{file.Name}\n{image.ImageSize:N0} 字节";
                }
                catch (Exception ex) { return $"{file.Name}\n预检不通过 · {ex.Message}"; }
            }).ToArray();
            var builder = new AlertDialog.Builder(this);
            builder.SetTitle("从收件箱选择固件");
            builder.SetItems(items, (_, args) =>
            {
                FileInfo file = files[args.Which];
                SelectFirmware(file.FullName);
                if (!TryGetServiceFirmware(out FirmwareImage? ignoredImage, out string error))
                {
                    SetStatus(error, true);
                    OnQuickFirmwareImported(false);
                    return;
                }
                SetStatus("已选择固件：" + file.Name);
                OnQuickFirmwareImported(true);
            });
            builder.SetNegativeButton("取消", (_, _) => { });
            var dialog = builder.Create();
            if (dialog is null) { SetStatus("无法打开固件选择框", true); return Task.CompletedTask; }
            dialog.Show();
        }
        catch (Exception ex) { SetStatus("读取固件收件箱失败：" + ex.Message, true); }
        return Task.CompletedTask;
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
        _quickScanNextButton = MobileButton("扫描附近设备升级下一台");
        _quickScanNextButton.Click += async (_, _) =>
        {
            try
            {
                if (_quickStage is QuickStage.Success or QuickStage.Failed)
                    await StartServiceQuickScanAsync();
            }
            catch (Exception ex) { SetStatus("扫描操作失败：" + ex.Message, true); AppendLog(ex.ToString()); }
        };
        _quickScanNextButton.Visibility = ViewStates.Gone;
        page.AddView(_quickScanNextButton);
        page.AddView(Note("升级期间请保持 App 在前台、屏幕常亮，并保持 BMS 供电和蓝牙连接。"));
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
        if (_quickScanNextButton is not null)
        {
            _quickScanNextButton.Visibility = ViewStates.Gone;
            _quickScanNextButton.Enabled = false;
            _quickScanNextButton.Alpha = 0.4f;
        }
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
                message = "正在升级，请保持 App 在前台和屏幕常亮，勿断电、关闭蓝牙或离开设备附近。";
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
                if (_quickScanNextButton is not null)
                {
                    _quickScanNextButton.Text = "扫描附近设备升级下一台";
                    _quickScanNextButton.Visibility = ViewStates.Visible;
                    _quickScanNextButton.Enabled = true;
                    _quickScanNextButton.Alpha = 1f;
                }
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
                if (_quickScanNextButton is not null)
                {
                    _quickScanNextButton.Text = "扫描附近设备重试";
                    _quickScanNextButton.Visibility = ViewStates.Visible;
                    _quickScanNextButton.Enabled = true;
                    _quickScanNextButton.Alpha = 1f;
                }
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
        bool otaStarted = false;
        try
        {
            await _operationGate.WaitAsync(cts.Token);
            gate = true;
            await DisposeConnectionCoreAsync();
            var runner = new ServiceOtaRunner(this,
                message => AppendLog("QUICK_OTA " + message),
                progress => RunOnUiThread(() => UpdateQuickProgress(progress)));
            otaStarted = true;
            ServiceOtaOutcome outcome = await runner.UpgradeAsync(mac, image, string.Empty, cts.Token);
            _quickAfter = outcome.After;
            _quickAfterBuildId = outcome.AfterBuildId;
            if (outcome.Success)
            {
                _quickStage = QuickStage.Success;
                _quickResultMessage = outcome.Message;
                SetStatus($"升级成功 · {mac}");
                AppendLog($"QUICK_OTA_SUCCESS mac={mac} file={image.FileName} serial='{outcome.After?.Serial}'");
                RecordQuickOtaAttempt(image, mac, "成功", outcome.Message, false);
            }
            else
            {
                _quickStage = QuickStage.Failed;
                _quickResultMessage = outcome.Message;
                SetStatus($"升级未完成 · {mac}", true);
                AppendLog($"QUICK_OTA_FAIL mac={mac} state={outcome.State} message={outcome.Message}");
                bool uncertain = outcome.State == ServiceOtaState.FailedUncertain;
                RecordQuickOtaAttempt(image, mac, uncertain ? "结果待确认" : "失败", outcome.Message, uncertain);
            }
        }
        catch (OperationCanceledException)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "升级已取消；如已开始写入，结果待确认，请重新连接核对。";
            SetStatus("升级已取消 · " + mac, true);
            RecordQuickOtaAttempt(image, mac, otaStarted ? "结果待确认" : "已取消", _quickResultMessage, otaStarted);
        }
        catch (Exception ex)
        {
            _quickStage = QuickStage.Failed;
            _quickResultMessage = "升级失败：" + ex.Message;
            SetStatus("升级失败 · " + mac, true);
            AppendLog("QUICK_OTA_EXCEPTION " + ex);
            RecordQuickOtaAttempt(image, mac, otaStarted ? "结果待确认" : "失败", _quickResultMessage, otaStarted);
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

    private void BuildQuickOtaRecordsSection(LinearLayout page)
    {
        page.AddView(SectionTitle("升级记录"));
        page.AddView(Note("每次实际升级后自动记录；导出 CSV 保存在 App 的 Documents 目录。"));
        _quickHistorySummary = DataBlock("暂无升级记录");
        page.AddView(_quickHistorySummary);
        page.AddView(ActionButton("导出升级记录 CSV", ExportQuickOtaHistoryAsync, false));
        _quickHistoryRows = new LinearLayout(this) { Orientation = Orientation.Vertical };
        page.AddView(_quickHistoryRows);
        RefreshQuickOtaRecords();
    }

    private string QuickOtaHistoryPath() =>
        Path.Combine(ServiceOutputDirectory(), "quick_ota_history.jsonl");

    private void RecordQuickOtaAttempt(FirmwareImage image, string mac, string result, string message, bool uncertain)
    {
        if (!AppEdition.IsServiceQuick) return;
        try
        {
            string? beforeBuildId = _quickSnapshot?.BuildId is uint before ? before.ToString("x8") : null;
            string? afterBuildId = _quickAfterBuildId is uint after ? after.ToString("x8") : null;
            var record = new QuickOtaRecord
            {
                Timestamp = DateTimeOffset.Now,
                Mac = mac,
                Name = _quickName ?? string.Empty,
                FirmwareFile = image.FileName,
                FirmwareSha256 = Convert.ToHexString(SHA256.HashData(image.Bytes)),
                FirmwareType = image.IsSerialPackage ? "YMODEM" : "TelinkStrictBin",
                FirmwareVersion = image.IsSerialPackage ? image.Package!.Version.ToString("X8") : null,
                BeforeSerial = _quickBefore?.Serial,
                AfterSerial = _quickAfter?.Serial,
                BeforeSoftware = _quickBefore?.Software,
                AfterSoftware = _quickAfter?.Software,
                BeforeBuildId = beforeBuildId,
                AfterBuildId = afterBuildId,
                Result = result,
                OutcomeUncertain = uncertain,
                Message = message,
                DurationSeconds = Math.Round(Math.Max(0, (DateTimeOffset.Now - _quickStartedAt).TotalSeconds), 1)
            };
            QuickOtaHistory.Append(QuickOtaHistoryPath(), record);
            AppendLog($"QUICK_OTA_HISTORY mac={mac} result={result}");
        }
        catch (Exception ex) { AppendLog("QUICK_OTA_HISTORY_FAIL " + ex.Message); }
        RunOnUiThread(RefreshQuickOtaRecords);
    }

    private void RefreshQuickOtaRecords()
    {
        if (_quickHistorySummary is null || _quickHistoryRows is null) return;
        try
        {
            IReadOnlyList<QuickOtaRecord> records = QuickOtaHistory.Load(QuickOtaHistoryPath());
            DateTime today = DateTime.Today;
            int success = records.Count(r => r.Result == "成功" && r.Timestamp.LocalDateTime.Date == today);
            int failed = records.Count(r => r.Result == "失败" && r.Timestamp.LocalDateTime.Date == today);
            int uncertain = records.Count(r => r.Result == "结果待确认" && r.Timestamp.LocalDateTime.Date == today);
            int canceled = records.Count(r => r.Result == "已取消" && r.Timestamp.LocalDateTime.Date == today);
            _quickHistorySummary.Text = records.Count == 0
                ? "暂无升级记录"
                : $"今日：成功 {success} · 失败 {failed} · 结果待确认 {uncertain} · 已取消 {canceled}\n" +
                  $"历史共 {records.Count} 条" + (records.Count > 20 ? "，下方显示最近 20 条" : string.Empty);
            _quickHistoryRows.RemoveAllViews();
            if (records.Count == 0)
                _quickHistoryRows.AddView(Note("尚未进行过快捷升级。"));
            foreach (QuickOtaRecord record in records.OrderByDescending(r => r.Timestamp).Take(20))
            {
                var block = DataBlock(FormatQuickOtaRecord(record));
                block.SetTextColor(Color.ParseColor(record.Result switch
                {
                    "成功" => Accent,
                    "失败" or "结果待确认" => "#A33625",
                    _ => Ink
                }));
                _quickHistoryRows.AddView(block);
            }
        }
        catch (Exception ex)
        {
            _quickHistorySummary.Text = "读取升级记录失败：" + ex.Message;
            _quickHistoryRows.RemoveAllViews();
        }
    }

    private static string FormatQuickOtaRecord(QuickOtaRecord record)
    {
        string OrDash(string? value) => string.IsNullOrWhiteSpace(value) ? "—" : value;
        var builder = new StringBuilder();
        builder.AppendLine($"{record.Timestamp.LocalDateTime:yyyy-MM-dd HH:mm:ss} · {record.Result} · {record.Mac}" +
            (string.IsNullOrWhiteSpace(record.Name) ? string.Empty : " · " + record.Name));
        builder.AppendLine($"SN {OrDash(record.BeforeSerial)} → {OrDash(record.AfterSerial)}");
        builder.AppendLine($"固件 {record.FirmwareFile} · {record.FirmwareType}" +
            (string.IsNullOrWhiteSpace(record.FirmwareVersion) ? string.Empty : " · " + record.FirmwareVersion));
        builder.AppendLine($"软件 {OrDash(record.BeforeSoftware)} → {OrDash(record.AfterSoftware)}" +
            (string.IsNullOrWhiteSpace(record.AfterBuildId) ? string.Empty : " · Build ID " + record.AfterBuildId));
        if (!string.IsNullOrWhiteSpace(record.Message)) builder.AppendLine(record.Message);
        builder.Append($"耗时 {record.DurationSeconds:F1} 秒");
        return builder.ToString();
    }

    private Task ExportQuickOtaHistoryAsync()
    {
        try
        {
            IReadOnlyList<QuickOtaRecord> records = QuickOtaHistory.Load(QuickOtaHistoryPath());
            if (records.Count == 0)
            {
                SetStatus("暂无升级记录可导出", true);
                return Task.CompletedTask;
            }
            string path = Path.Combine(ServiceOutputDirectory(),
                $"quick_ota_history_{DateTimeOffset.Now:yyyyMMdd_HHmmss}.csv");
            File.WriteAllText(path, QuickOtaHistory.ToCsv(records), new UTF8Encoding(true));
            SetStatus("升级记录已导出：" + path);
            AppendLog("QUICK_OTA_HISTORY_EXPORT " + path);
        }
        catch (Exception ex) { SetStatus("导出升级记录失败：" + ex.Message, true); }
        return Task.CompletedTask;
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
