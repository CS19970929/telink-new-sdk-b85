using System.IO;
using System.Text;
using System.Text.Json;

namespace BmsTool.Windows;

public static class BatteryIdentityRules
{
    public const int MaxApplicationSnBytes = 50;
    public const int CurrentDeviceSnBytes = 32;

    public static string NormalizeScannedText(string? text) =>
        (text ?? string.Empty).TrimEnd('\r', '\n', '\0');

    public static bool TryValidateSn(string? text, out string sn, out string error)
    {
        sn = NormalizeScannedText(text);
        error = string.Empty;
        if (sn.Length == 0) { error = "SN 不能为空。"; return false; }
        if (sn.Length > MaxApplicationSnBytes)
        {
            error = $"SN 超过 {MaxApplicationSnBytes} 字节。";
            return false;
        }
        if (sn.Any(ch => ch < 32 || ch > 126))
        {
            error = "SN 只能包含可打印 ASCII 字符；大小写按原样保留。";
            return false;
        }
        return true;
    }

    public static bool IsPlaceholderSn(string? currentSn, string? mac)
    {
        string current = (currentSn ?? string.Empty).Trim();
        if (current.Length == 0 || current.Equals("未知", StringComparison.Ordinal)) return true;
        string currentHex = new string(current.Where(Uri.IsHexDigit).ToArray());
        string macHex = new string((mac ?? string.Empty).Where(Uri.IsHexDigit).ToArray());
        return currentHex.Length == 12 && macHex.Length == 12 &&
            string.Equals(currentHex, macHex, StringComparison.OrdinalIgnoreCase);
    }
}

public sealed class BatteryIdentityRecord
{
    public string Mac { get; set; } = string.Empty;
    public string Sn { get; set; } = string.Empty;
    public string BluetoothName { get; set; } = string.Empty;
    public string Hardware { get; set; } = string.Empty;
    public string Software { get; set; } = string.Empty;
    public string BuildId { get; set; } = string.Empty;
    public string Status { get; set; } = "written";
    public string LastMessage { get; set; } = string.Empty;
    public DateTimeOffset UpdatedUtc { get; set; } = DateTimeOffset.UtcNow;
}

public sealed class BatteryIdentityEvent
{
    public DateTimeOffset TimestampUtc { get; set; } = DateTimeOffset.UtcNow;
    public string Mac { get; set; } = string.Empty;
    public string OldSn { get; set; } = string.Empty;
    public string Sn { get; set; } = string.Empty;
    public string Result { get; set; } = string.Empty;
    public string Hardware { get; set; } = string.Empty;
    public string Software { get; set; } = string.Empty;
    public string BuildId { get; set; } = string.Empty;
    public string Message { get; set; } = string.Empty;
}

public sealed class BatteryIdentityDatabase
{
    public int Schema { get; set; } = 1;
    public List<BatteryIdentityRecord> Batteries { get; set; } = new();
    public List<BatteryIdentityEvent> Events { get; set; } = new();
}

public sealed record BatteryIdentityLookup(
    BatteryIdentityRecord? SameSn,
    BatteryIdentityRecord? SameMac);

public sealed class BatteryIdentityStore
{
    public const int CurrentSchema = 1;
    private const string MutexName = @"Local\BmsTool.BatteryIdentity";
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true
    };

    private readonly string _path;

    public BatteryIdentityStore(string? path = null)
    {
        _path = string.IsNullOrWhiteSpace(path)
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "BmsTool", "battery-identity.json")
            : Path.GetFullPath(path);
    }

    public string FilePath => _path;

    public BatteryIdentityDatabase Load()
    {
        using var guard = Acquire();
        return LoadCore();
    }

    public T Update<T>(Func<BatteryIdentityDatabase, T> action)
    {
        using var guard = Acquire();
        BatteryIdentityDatabase database = LoadCore();
        T result = action(database);
        SaveCore(database);
        return result;
    }

    public BatteryIdentityLookup Lookup(string? mac, string? sn)
    {
        BatteryIdentityDatabase database = Load();
        string macText = (mac ?? string.Empty).Trim();
        string snText = (sn ?? string.Empty).TrimEnd('\r', '\n', '\0');
        return new BatteryIdentityLookup(
            database.Batteries.FirstOrDefault(x => string.Equals(x.Sn, snText, StringComparison.Ordinal)),
            database.Batteries.FirstOrDefault(x => string.Equals(x.Mac, macText, StringComparison.OrdinalIgnoreCase)));
    }

    private BatteryIdentityDatabase LoadCore()
    {
        if (!File.Exists(_path)) return new BatteryIdentityDatabase();
        try
        {
            string json = File.ReadAllText(_path, Encoding.UTF8);
            BatteryIdentityDatabase? database =
                JsonSerializer.Deserialize<BatteryIdentityDatabase>(json, JsonOptions);
            if (database is null)
                throw new InvalidDataException("电池身份库内容为空。");
            if (database.Schema != CurrentSchema)
                throw new InvalidDataException($"不支持的电池身份库版本：{database.Schema}。");
            database.Batteries ??= new();
            database.Events ??= new();
            return database;
        }
        catch (JsonException ex)
        {
            throw new InvalidDataException(
                $"电池身份库文件损坏：{_path}。请备份该文件后再处理，程序不会自动覆盖。", ex);
        }
    }

    private void SaveCore(BatteryIdentityDatabase database)
    {
        string? directory = Path.GetDirectoryName(_path);
        if (!string.IsNullOrEmpty(directory)) Directory.CreateDirectory(directory);
        string temp = _path + ".tmp";
        File.WriteAllText(temp, JsonSerializer.Serialize(database, JsonOptions), new UTF8Encoding(false));
        if (File.Exists(_path))
        {
            try { File.Copy(_path, _path + ".bak", overwrite: true); }
            catch (IOException) { /* 备份失败不覆盖主保存流程 */ }
        }
        File.Move(temp, _path, overwrite: true);
    }

    private static MutexGuard Acquire()
    {
        var mutex = new Mutex(false, MutexName);
        bool owned = false;
        try
        {
            try { owned = mutex.WaitOne(TimeSpan.FromSeconds(10)); }
            catch (AbandonedMutexException) { owned = true; }
            if (!owned) throw new IOException("电池身份库正被另一个程序占用，请稍后再试。");
            return new MutexGuard(mutex);
        }
        catch
        {
            if (owned) mutex.ReleaseMutex();
            mutex.Dispose();
            throw;
        }
    }

    private sealed class MutexGuard : IDisposable
    {
        private Mutex? _mutex;
        public MutexGuard(Mutex mutex) => _mutex = mutex;
        public void Dispose()
        {
            Mutex? mutex = Interlocked.Exchange(ref _mutex, null);
            if (mutex is null) return;
            try { mutex.ReleaseMutex(); } finally { mutex.Dispose(); }
        }
    }
}

public static class BatteryIdentityProtocol
{
    public static async Task<string> ReadSnAsync(BmsClient client, CancellationToken ct = default)
    {
        if (client.IsC073 || client.UsesC060Protocol)
        {
            ushort[] words = await client.ReadRegistersAsync(BmsRegisters.Serial, 16, ct);
            return BmsClient.DecodeIdentityText(words);
        }
        ushort[] header = await client.ReadRegistersAsync(D008Parameters.Base, 2, ct);
        if (header.Length < 2 || header[0] != D008Parameters.Magic ||
            !D008Parameters.SupportsProtocol(header[1]))
            throw new NotSupportedException(
                "当前设备未声明可确认的 SN 读写协议（需要 D008、C060、C077 或 C073 身份协议）；未执行写入。");
        ushort[] serialWords = await client.ReadRegistersAsync(0x2E30, 16, ct);
        return D008Parameters.Serial(serialWords);
    }
}
