using System.IO;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;

namespace LmsClient.Wpf;

internal static class LmsTcpApi
{
    internal static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        WriteIndented = false
    };

    // Универсальная отправка одного JSON-запроса и чтение одной JSON-строки ответа.
    internal static async Task<string> SendAsync(string host, int port, string jsonLine, CancellationToken ct = default)
    {
        using var client = new TcpClient();
        await client.ConnectAsync(host, port, ct).ConfigureAwait(false);
        client.NoDelay = true;
        await using var stream = client.GetStream();
        var bytes = Encoding.UTF8.GetBytes(jsonLine + "\n");
        await stream.WriteAsync(bytes, ct).ConfigureAwait(false);
        await stream.FlushAsync(ct).ConfigureAwait(false);

        using var reader = new StreamReader(stream, Encoding.UTF8, leaveOpen: false);
        var line = await reader.ReadLineAsync(ct).ConfigureAwait(false);
        return line ?? "";
    }
}
