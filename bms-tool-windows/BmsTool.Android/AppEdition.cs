namespace BmsTool.Android;

internal static class AppEdition
{
#if BMS_INTERNAL_APP
    public static bool IsInternal { get; } = true;
    public const string DisplayName = "BMS Tool 测试版";
#elif BMS_SERVICE_QUICK_APP
    public static bool IsInternal { get; } = false;
    public static bool IsServiceQuick { get; } = true;
    public const string DisplayName = "BMS 售后快捷版";
#elif BMS_SERVICE_BATCH_APP
    public static bool IsInternal { get; } = false;
    public static bool IsServiceBatch { get; } = true;
    public const string DisplayName = "BMS 售后批量版";
#else
    public static bool IsInternal { get; } = false;
    public const string DisplayName = "BMS Battery";
#endif

#if BMS_SERVICE_QUICK_APP
    public static bool IsServiceBatch { get; } = false;
#elif BMS_SERVICE_BATCH_APP
    public static bool IsServiceQuick { get; } = false;
#else
    public static bool IsServiceQuick { get; } = false;
    public static bool IsServiceBatch { get; } = false;
#endif

    public static bool IsService => IsServiceQuick || IsServiceBatch;
}
