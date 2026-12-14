using BmsTool.Android;

static class Test
{
    static int checks;
    static void Check(bool ok, string why) { if (!ok) throw new Exception(why); checks++; }

    public static void Main()
    {
        string directory = Path.Combine(Path.GetTempPath(), "bms-quick-history-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(directory);
        try
        {
            string path = Path.Combine(directory, "quick_ota_history.jsonl");
            Check(QuickOtaHistory.Load(path).Count == 0, "missing history file is empty");

            var first = new QuickOtaRecord
            {
                Timestamp = new DateTimeOffset(2026, 12, 14, 10, 0, 0, TimeSpan.FromHours(8)),
                Mac = "A4:C1:38:00:30:CF",
                Name = "BT_BMS-A1",
                FirmwareFile = "BMS_APP.bin",
                FirmwareSha256 = "ABCDEF",
                FirmwareType = "TelinkStrictBin",
                BeforeSerial = "SN-1",
                AfterSerial = "SN-2",
                BeforeSoftware = "1.0",
                AfterSoftware = "1.1",
                BeforeBuildId = "11111111",
                AfterBuildId = "22222222",
                Result = "成功",
                Message = "OTA_SUCCESS",
                DurationSeconds = 61.5
            };
            var second = new QuickOtaRecord
            {
                Timestamp = new DateTimeOffset(2026, 12, 14, 10, 5, 0, TimeSpan.FromHours(8)),
                Mac = "A4:C1:38:00:30:D0",
                FirmwareFile = "C060.d016",
                FirmwareType = "YMODEM",
                FirmwareVersion = "00020001",
                Result = "结果待确认",
                OutcomeUncertain = true,
                Message = "含逗号,和\"引号\"\n以及换行",
                DurationSeconds = 92
            };
            QuickOtaHistory.Append(path, first);
            QuickOtaHistory.Append(path, second);

            IReadOnlyList<QuickOtaRecord> all = QuickOtaHistory.Load(path);
            Check(all.Count == 2, "two records round-trip");
            Check(all[0].Mac == first.Mac && all[0].AfterSerial == "SN-2", "first record fields preserved");
            Check(all[1].FirmwareVersion == "00020001" && all[1].OutcomeUncertain, "second record fields preserved");
            IReadOnlyList<QuickOtaRecord> last = QuickOtaHistory.Load(path, 1);
            Check(last.Count == 1 && last[0].Mac == second.Mac, "maxRows returns the latest record");

            string csv = QuickOtaHistory.ToCsv(all);
            Check(csv.Contains("time,mac,name,firmware_file"), "CSV header");
            Check(csv.Contains("\"A4:C1:38:00:30:D0\""), "CSV MAC field");
            Check(csv.Contains("\"含逗号,和\"\"引号\"\"\n以及换行\""), "CSV quote and newline escaping");
            Check(csv.Contains("\"结果待确认\"") && csv.Contains("\"true\""), "CSV result and uncertain flag");

            File.AppendAllText(path, "not-json\n", System.Text.Encoding.UTF8);
            Check(QuickOtaHistory.Load(path).Count == 2, "malformed line does not hide valid records");
            Console.WriteLine($"PASS quick OTA history: {checks} checks; JSONL persistence and CSV export");
        }
        finally
        {
            try { Directory.Delete(directory, true); } catch { }
        }
    }
}
