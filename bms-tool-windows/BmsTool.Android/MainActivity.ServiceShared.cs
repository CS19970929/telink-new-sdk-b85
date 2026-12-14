using Android.Content;
using BmsTool.Windows;
using System.Security.Cryptography;
using System.Text;

namespace BmsTool.Android;

public sealed partial class MainActivity
{
    private const string ServiceOtaPreferences = "service-ota";
    private FirmwareImage? _serviceFirmwareImage;
    private string? _serviceFirmwarePath;
    private DateTime _serviceFirmwareWriteUtc;

    private static string ServiceFirmwarePreferenceKey =>
        AppEdition.IsServiceBatch ? "batch_firmware" : "quick_firmware";

    private void InitializeServiceFeatures()
    {
        if (!AppEdition.IsService) return;
        try
        {
            ISharedPreferences? preferences = GetSharedPreferences(ServiceOtaPreferences, FileCreationMode.Private);
            string? fileName = preferences?.GetString(ServiceFirmwarePreferenceKey, null);
            if (string.IsNullOrWhiteSpace(fileName) || !AndroidFirmwareInbox.IsValidFileName(fileName)) return;
            string path = Path.Combine(FirmwareInboxDirectory(), fileName);
            if (!File.Exists(path))
            {
                preferences?.Edit()?.Remove(ServiceFirmwarePreferenceKey)?.Apply();
                return;
            }
            SelectFirmware(path);
        }
        catch (Exception ex)
        {
            AppendLog("SERVICE_FIRMWARE_RESTORE_FAIL " + ex.Message);
        }
    }

    private void OnServiceFirmwareChanged()
    {
        _serviceFirmwareImage = null;
        _serviceFirmwarePath = null;
        RefreshQuickFirmwareUi();
        RefreshBatchFirmwareUi();
    }

    private void RememberServiceFirmware(string path)
    {
        if (!AppEdition.IsService) return;
        try
        {
            string directory = Path.GetFullPath(FirmwareInboxDirectory());
            string fullPath = Path.GetFullPath(path);
            if (!string.Equals(Path.GetDirectoryName(fullPath), directory, StringComparison.OrdinalIgnoreCase)) return;
            GetSharedPreferences(ServiceOtaPreferences, FileCreationMode.Private)?
                .Edit()?.PutString(ServiceFirmwarePreferenceKey, Path.GetFileName(fullPath))?.Apply();
        }
        catch (Exception ex)
        {
            AppendLog("SERVICE_FIRMWARE_REMEMBER_FAIL " + ex.Message);
        }
    }

    private bool TryGetServiceFirmware(out FirmwareImage? image, out string error)
    {
        image = null;
        error = string.Empty;
        if (string.IsNullOrWhiteSpace(_firmwarePath))
        {
            error = "请先选择并校验固件。";
            return false;
        }
        try
        {
            string fullPath = Path.GetFullPath(_firmwarePath);
            DateTime writeUtc = File.GetLastWriteTimeUtc(fullPath);
            if (_serviceFirmwareImage is null ||
                !string.Equals(_serviceFirmwarePath, fullPath, StringComparison.OrdinalIgnoreCase) ||
                _serviceFirmwareWriteUtc != writeUtc)
            {
                _serviceFirmwareImage = FirmwareImage.LoadForBluetoothUpgrade(fullPath);
                _serviceFirmwarePath = fullPath;
                _serviceFirmwareWriteUtc = writeUtc;
            }
            image = _serviceFirmwareImage;
            return true;
        }
        catch (Exception ex)
        {
            _serviceFirmwareImage = null;
            error = "固件预检失败：" + ex.Message;
            return false;
        }
    }

    private static string ServiceFirmwareDescription(FirmwareImage image)
    {
        string sha = Convert.ToHexString(SHA256.HashData(image.Bytes));
        string shortSha = sha.Length > 16 ? sha[..16] + "…" : sha;
        string kind = image.IsSerialPackage
            ? $"YMODEM 升级包 · 版本 {image.Package!.Version:X8} · 板号 {image.Package.BoardId:X8}"
            : "Telink 严格 BIN（标记与 CRC 已预检）";
        return $"{image.FileName}\n{image.ImageSize:N0} 字节 · SHA-256 {shortSha}\n{kind}";
    }

    private string ServiceOutputDirectory()
    {
        string directory = GetExternalFilesDir(global::Android.OS.Environment.DirectoryDocuments)?.AbsolutePath
            ?? GetExternalFilesDir(null)?.AbsolutePath ?? FilesDir!.AbsolutePath;
        Directory.CreateDirectory(directory);
        return directory;
    }

    private bool EnsureBluetoothForService()
    {
        if (HasBluetoothPermissions()) return true;
        RequestBluetoothPermissions();
        SetStatus("请允许蓝牙权限后再次点击", true);
        return false;
    }

    private void StartServiceQrScan(int requestCode)
    {
        if (_uiBusy) return;
        if (!EnsureBluetoothForService()) return;
        StartActivityForResult(new Intent(this, typeof(QrScanActivity)), requestCode);
    }

    private void OnServiceFirmwarePickerCanceled()
    {
        if (AppEdition.IsServiceQuick) OnQuickFirmwarePickerCanceled();
    }

    private void CancelServiceOperations()
    {
        try { _quickCts?.Cancel(); } catch (ObjectDisposedException) { }
        try { _quickScanCts?.Cancel(); } catch (ObjectDisposedException) { }
        try { _batchRunCts?.Cancel(); } catch (ObjectDisposedException) { }
    }
}
