using System.IO;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using ZXing;
using ZXing.QrCode;

namespace BmsTool.Windows;

internal static class D008MacQrLabel
{
    private static readonly TimeSpan ReadTimeout = TimeSpan.FromSeconds(2);
    private const int ImageSize = 580;

    public static async Task<string> ReadAsync(BmsClient client, ulong? connectedAddress, CancellationToken ct)
    {
        ulong address = await ReadMacAsync(client, ct);
        ushort[] words = await client.ReadRegistersAsync(BmsRegisters.Hardware, 16, ct, ReadTimeout);
        string hardware = BmsClient.DecodeIdentityText(words);
        if (!hardware.Equals("HS-D008", StringComparison.OrdinalIgnoreCase) &&
            !hardware.StartsWith("HS-D008-", StringComparison.OrdinalIgnoreCase))
            throw new IOException("当前板子的硬件身份不是 D008，未采集。");

        // 换板时串口可能保持打开，前后核对可拒绝跨两块板的读回。
        if (address != await ReadMacAsync(client, ct))
            throw new IOException("两次 MAC 读回不一致，请确认接好同一块板再读取。");
        if (connectedAddress.HasValue && address != connectedAddress.Value)
            throw new IOException("板子返回的 MAC 与当前蓝牙连接地址不一致，未采集。");

        return BmsBleTransport.FormatBluetoothAddress(address);
    }

    private static async Task<ulong> ReadMacAsync(BmsClient client, CancellationToken ct)
    {
        ushort[] words = await client.ReadRegistersAsync(BmsRegisters.Mac, 3, ct, ReadTimeout);
        ulong address = ((ulong)words[0] << 32) | ((ulong)words[1] << 16) | words[2];
        if (address is 0 or 0xFFFFFFFFFFFFUL)
            throw new IOException("板子未返回有效的蓝牙 MAC，未采集。");
        return address;
    }

    public static BitmapSource CreateImage(string mac)
    {
        var matrix = new QRCodeWriter().encode(mac, BarcodeFormat.QR_CODE, ImageSize, ImageSize);
        var pixels = new byte[matrix.Width * matrix.Height];
        for (int y = 0; y < matrix.Height; y++)
            for (int x = 0; x < matrix.Width; x++)
                pixels[y * matrix.Width + x] = matrix[x, y] ? (byte)0 : (byte)255;
        var image = BitmapSource.Create(matrix.Width, matrix.Height, 300, 300, PixelFormats.Gray8, null, pixels, matrix.Width);
        image.Freeze();
        return image;
    }

    public static bool Export(string folder, string mac)
    {
        string destination = Path.Combine(folder, mac.Replace(':', '-') + ".png");
        if (File.Exists(destination))
            return false;

        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(CreateImage(mac)));
        string temporary = Path.Combine(folder, Path.GetRandomFileName());
        var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write);
        try
        {
            using (stream)
                encoder.Save(stream);
            File.Move(temporary, destination);
            return true;
        }
        catch (IOException) when (File.Exists(destination))
        {
            return false;
        }
        finally
        {
            File.Delete(temporary);
        }
    }
}
