using Android.Content;
using BmsTool.Windows;
using System.Diagnostics;

namespace BmsTool.Android;

internal sealed record ServiceOtaProgress(
    string Stage, double Percent, int SentBytes, int TotalBytes, double BytesPerSecond);

internal enum ServiceOtaState { Success, FailedBeforeWrite, FailedUncertain }

internal sealed record ServiceOtaOutcome(
    ServiceOtaState State,
    string Message,
    DeviceIdentity? After,
    uint? AfterBuildId,
    uint? VerifiedVersion,
    uint? VerifiedBoard,
    int ImageSize)
{
    public bool Success => State == ServiceOtaState.Success;
}

internal sealed record ServiceDeviceSnapshot(
    string Mac, DeviceIdentity Identity, BatterySnapshot? Battery, uint? BuildId, string? BatteryError);

/// <summary>
/// One-device upgrade flow shared by the after-sales editions. It keeps the
/// existing Android OTA contracts: strict Telink BIN / self-describing YMODEM
/// routing, explicit target MAC, OTA_SUCCESS plus identity read-back, and no
/// silent retry after an uncertain write.
/// </summary>
internal sealed class ServiceOtaRunner
{
    private readonly Context _context;
    private readonly Action<string>? _log;
    private readonly Action<ServiceOtaProgress>? _progress;

    public ServiceOtaRunner(Context context, Action<string>? log, Action<ServiceOtaProgress>? progress)
    {
        _context = context.ApplicationContext ?? context;
        _log = log;
        _progress = progress;
    }

    public static TimeSpan OperationTimeout(FirmwareImage image) => image.IsSerialPackage
        ? TimeSpan.FromSeconds(Math.Clamp(90 + image.ImageSize / 200d, 360, 86400))
        : TimeSpan.FromMinutes(6);

    private void Log(string mac, string message) => _log?.Invoke($"[{mac}] {message}");

    private void Report(string stage, double percent, int sent, int total, double rate) =>
        _progress?.Invoke(new ServiceOtaProgress(stage, percent, sent, total, rate));

    public async Task<ServiceDeviceSnapshot> ReadDeviceAsync(string mac, CancellationToken ct)
    {
        await using var transport = new AndroidBmsBleTransport(_context, mac);
        transport.ConnectionProgress += message => Log(mac, message);
        await transport.ConnectAsync(ct);
        await using var client = new BmsClient(transport);
        client.Log += message => Log(mac, message);
        await client.ProbeAsync(ct);
        DeviceIdentity identity = await client.ReadIdentityAsync(mac, string.Empty, ct);
        BatterySnapshot? battery = null;
        uint? buildId = null;
        string? batteryError = null;
        try { battery = await client.ReadBatteryAsync(ct); }
        catch (Exception ex) when (ex is IOException or TimeoutException or InvalidDataException or BmsModbusException)
        {
            batteryError = ex.Message;
        }
        try { buildId = await client.TryReadFirmwareBuildIdAsync(ct); }
        catch (Exception ex) when (ex is IOException or TimeoutException or InvalidDataException or BmsModbusException)
        {
            Log(mac, "BUILD_ID unavailable: " + ex.Message);
        }
        return new ServiceDeviceSnapshot(mac, identity, battery, buildId, batteryError);
    }

    public async Task<ServiceOtaOutcome> UpgradeAsync(
        string mac, FirmwareImage image, string expectedSerial, CancellationToken ct)
    {
        bool writeStarted = false;
        try
        {
            if (image.IsSerialPackage)
                return await UpgradeSerialAsync(mac, image, expectedSerial, ct, () => writeStarted = true);
            return await UpgradeTelinkAsync(mac, image, expectedSerial, ct, () => writeStarted = true);
        }
        catch (OperationCanceledException)
        {
            string message = writeStarted
                ? "升级已取消或超时；若写入已开始，结果待确认，请重新连接核对，不要盲目重复写入。"
                : "升级已取消或超时，尚未确认写入。";
            Log(mac, "OTA_CANCELLED " + message);
            return new ServiceOtaOutcome(
                writeStarted ? ServiceOtaState.FailedUncertain : ServiceOtaState.FailedBeforeWrite,
                message, null, null, null, null, image.ImageSize);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            string message = ex.Message;
            Log(mac, "OTA_FAIL " + ex.GetType().Name + " " + message);
            return new ServiceOtaOutcome(
                writeStarted ? ServiceOtaState.FailedUncertain : ServiceOtaState.FailedBeforeWrite,
                message, null, null, null, null, image.ImageSize);
        }
    }

    private async Task<ServiceOtaOutcome> UpgradeTelinkAsync(
        string mac, FirmwareImage image, string expectedSerial, CancellationToken ct, Action markWriteStarted)
    {
        Report("连接设备", 0, 0, image.ImageSize, 0);
        await using var transport = new AndroidOtaBleTransport(_context, mac);
        transport.Log += message => Log(mac, message);
        await transport.ConnectAsync(ct);
        var ota = new TelinkOtaClient(transport);
        ota.Log += message => Log(mac, message);
        ota.Progress += progress => Report(
            "传输固件", progress.Percent, progress.SentBytes, progress.TotalBytes, progress.BytesPerSecond);
        markWriteStarted();
        bool otaResult = await ota.UpgradeAsync(image, OtaTransferMode.LegacyFast, ct);
        if (!otaResult) throw new IOException("设备未返回 OTA_SUCCESS。");
        DeviceIdentity after = await ReadIdentityAfterOtaAsync(mac, ct);
        if (!string.IsNullOrWhiteSpace(expectedSerial) &&
            !string.Equals(after.Serial, expectedSerial, StringComparison.Ordinal))
            throw new IOException($"OTA 已返回成功，但 Serial 回读不匹配：expected={expectedSerial}, actual={after.Serial}。");
        Log(mac, $"TEST_RESULT OTA_OK serial='{after.Serial}' file={image.FileName} bytes={image.ImageSize}");
        return new ServiceOtaOutcome(
            ServiceOtaState.Success, "升级成功 · OTA_SUCCESS 与身份回读已确认",
            after, null, null, null, image.ImageSize);
    }

    private async Task<ServiceOtaOutcome> UpgradeSerialAsync(
        string mac, FirmwareImage image, string expectedSerial, CancellationToken ct, Action markWriteStarted)
    {
        SerialFirmwarePackage package = image.Package
            ?? throw new InvalidDataException("需要带身份和 CRC 的 YMODEM 升级包。");
        Report("连接并识别 YMODEM 能力", 0, 0, image.ImageSize, 0);
        await using var transport = new AndroidBmsBleTransport(_context, mac);
        transport.ConnectionProgress += message => Log(mac, message);
        await transport.ConnectAsync(ct);
        SerialUpgradeDevice device = await UpgradeDetection.WaitForYmodemAsync(transport, ct, package);
        UpgradeDetection.CheckImage(device, image);
        Log(mac, $"YMODEM preflight board={device.Board:X8} address={device.Address:X8} capacity={device.Capacity} mode={device.Mode}");
        var sender = new SerialYmodemClient(transport, chunkForBle: true);
        sender.Log += message => Log(mac, message);
        var watch = Stopwatch.StartNew();
        sender.Progress += progress =>
        {
            double rate = watch.Elapsed.TotalSeconds > 0 ? progress.SentBytes / watch.Elapsed.TotalSeconds : 0;
            Report(progress.Stage, progress.Percent, progress.SentBytes, progress.TotalBytes, rate);
        };
        markWriteStarted();
        await sender.UpgradeAsync(image, device, ct);
        SerialUpgradeReadback verified = sender.Verified
            ?? throw new IOException("未获得 APP 确认，不能判定升级成功。");
        if (!string.IsNullOrWhiteSpace(expectedSerial) &&
            !string.Equals(verified.Identity?.Serial, expectedSerial, StringComparison.Ordinal))
            throw new IOException("YMODEM 已确认包版本与 CRC，但额外 SN 核对未通过，请重新连接核对设备身份。");
        Log(mac, $"TEST_RESULT YMODEM_OK board={verified.Board:X8} version={verified.Version:X8} bytes={verified.PayloadLength} crc32={verified.PayloadCrc:X8}");
        return new ServiceOtaOutcome(
            ServiceOtaState.Success,
            $"升级成功 · 版本 {verified.Version:X8} · 长度 {verified.PayloadLength} · CRC {verified.PayloadCrc:X8}",
            verified.Identity, verified.BuildId, verified.Version, verified.Board, image.ImageSize);
    }

    private async Task<DeviceIdentity> ReadIdentityAfterOtaAsync(string mac, CancellationToken ct)
    {
        Exception? last = null;
        for (int attempt = 1; attempt <= 8; attempt++)
        {
            Log(mac, $"POST_OTA_RECONNECT attempt={attempt}/8");
            using var attemptCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            attemptCts.CancelAfter(TimeSpan.FromSeconds(15));
            try
            {
                await using var transport = new AndroidBmsBleTransport(_context, mac);
                transport.ConnectionProgress += message => Log(mac, message);
                await transport.ConnectAsync(attemptCts.Token);
                await using var client = new BmsClient(transport);
                client.Log += message => Log(mac, message);
                await client.ProbeAsync(attemptCts.Token);
                return await client.ReadIdentityAsync(mac, string.Empty, attemptCts.Token);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                throw;
            }
            catch (Exception ex)
            {
                last = ex;
                if (attempt >= 8) break;
                await Task.Delay(TimeSpan.FromSeconds(2), ct);
            }
        }
        throw new IOException("OTA 后设备未能重新连接并读取身份。", last);
    }
}
