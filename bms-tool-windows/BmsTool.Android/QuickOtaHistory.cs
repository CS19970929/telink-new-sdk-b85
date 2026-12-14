using System.Text;
using System.Text.Json;

namespace BmsTool.Android;

public sealed class QuickOtaRecord
{
    public DateTimeOffset Timestamp { get; set; }
    public string Mac { get; set; } = string.Empty;
    public string Name { get; set; } = string.Empty;
    public string FirmwareFile { get; set; } = string.Empty;
    public string FirmwareSha256 { get; set; } = string.Empty;
    public string FirmwareType { get; set; } = string.Empty;
    public string? FirmwareVersion { get; set; }
    public string? BeforeSerial { get; set; }
    public string? AfterSerial { get; set; }
    public string? BeforeSoftware { get; set; }
    public string? AfterSoftware { get; set; }
    public string? BeforeBuildId { get; set; }
    public string? AfterBuildId { get; set; }
    public string Result { get; set; } = string.Empty;
    public bool OutcomeUncertain { get; set; }
    public string Message { get; set; } = string.Empty;
    public double DurationSeconds { get; set; }
}

public static class QuickOtaHistory
{
    private static readonly JsonSerializerOptions JsonOptions = new() { WriteIndented = false };
    private static readonly object Gate = new();

    public static void Append(string path, QuickOtaRecord record)
    {
        string? directory = Path.GetDirectoryName(path);
        if (!string.IsNullOrEmpty(directory)) Directory.CreateDirectory(directory);
        string line = JsonSerializer.Serialize(record, JsonOptions);
        lock (Gate)
        {
            using var stream = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.None);
            using var writer = new StreamWriter(stream, new UTF8Encoding(false));
            writer.WriteLine(line);
        }
    }

    public static IReadOnlyList<QuickOtaRecord> Load(string path, int maxRows = 0)
    {
        if (!File.Exists(path)) return Array.Empty<QuickOtaRecord>();
        var records = new List<QuickOtaRecord>();
        lock (Gate)
        {
            foreach (string line in File.ReadLines(path))
            {
                if (string.IsNullOrWhiteSpace(line)) continue;
                try
                {
                    QuickOtaRecord? record = JsonSerializer.Deserialize<QuickOtaRecord>(line, JsonOptions);
                    if (record is not null) records.Add(record);
                }
                catch (JsonException) { }
            }
        }
        if (maxRows > 0 && records.Count > maxRows)
            return records.GetRange(records.Count - maxRows, maxRows);
        return records;
    }

    public static string ToCsv(IEnumerable<QuickOtaRecord> records)
    {
        var csv = new StringBuilder();
        csv.AppendLine("time,mac,name,firmware_file,firmware_sha256,firmware_type,firmware_version,before_sn,after_sn,before_software,after_software,before_build_id,after_build_id,result,outcome_uncertain,duration_seconds,message");
        foreach (QuickOtaRecord record in records)
        {
            csv.AppendLine(string.Join(",",
                Csv(record.Timestamp.ToString("O")), Csv(record.Mac), Csv(record.Name),
                Csv(record.FirmwareFile), Csv(record.FirmwareSha256), Csv(record.FirmwareType),
                Csv(record.FirmwareVersion), Csv(record.BeforeSerial), Csv(record.AfterSerial),
                Csv(record.BeforeSoftware), Csv(record.AfterSoftware), Csv(record.BeforeBuildId),
                Csv(record.AfterBuildId), Csv(record.Result),
                Csv(record.OutcomeUncertain ? "true" : "false"),
                Csv(record.DurationSeconds.ToString(System.Globalization.CultureInfo.InvariantCulture)),
                Csv(record.Message)));
        }
        return csv.ToString();
    }

    private static string Csv(string? value) => "\"" + (value ?? string.Empty).Replace("\"", "\"\"") + "\"";
}
