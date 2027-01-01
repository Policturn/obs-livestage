using System.IO;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace LiveReader;

internal sealed class VoiceProblem(string message, bool skip = false, bool uncertain = false) : Exception(message)
{
    public bool Skip { get; } = skip;
    public bool Uncertain { get; } = uncertain;
}

internal static class VoiceKey
{
    private static readonly string PathName = Path.Combine(Path.GetDirectoryName(Preferences.FileName)!, "stella.key");
    public static bool Present => File.Exists(PathName);
    private static bool Valid(string value) => Regex.IsMatch(value, @"\Ask-[a-zA-Z0-9_-]{16,220}\z");

    public static void Set(string key)
    {
        if (!Valid(key)) throw new VoiceProblem("请填写完整的 DeepSeek API Key。");
        var bytes = Encoding.ASCII.GetBytes(key);
        try
        {
            var encoded = ProtectedData.Protect(bytes, null, DataProtectionScope.CurrentUser);
            var dir = Directory.CreateDirectory(Path.GetDirectoryName(PathName)!);
            string tmp = Path.Combine(dir.FullName, Path.GetRandomFileName());
            try
            {
                using (var f = new FileStream(tmp, FileMode.CreateNew, FileAccess.Write, FileShare.None)) f.Write(encoded);
                File.Move(tmp, PathName, true);
            }
            finally { if (File.Exists(tmp)) File.Delete(tmp); }
        }
        finally { CryptographicOperations.ZeroMemory(bytes); }
    }

    public static string Get()
    {
        try
        {
            if (new FileInfo(PathName).Length > 4096) throw new InvalidDataException();
            var bytes = ProtectedData.Unprotect(File.ReadAllBytes(PathName), null, DataProtectionScope.CurrentUser);
            try
            {
                var key = Encoding.ASCII.GetString(bytes);
                if (Valid(key)) return key;
            }
            finally { CryptographicOperations.ZeroMemory(bytes); }
        }
        catch (Exception e) when (e is IOException or CryptographicException or UnauthorizedAccessException) { }
        throw new VoiceProblem("无法读取 DeepSeek 密钥，请重新设置。");
    }

    public static void Clear() => File.Delete(PathName);
}

internal static class Stella
{
    public const string Id = "deepseek:stella";
    private static readonly HttpClient Client = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false, UseCookies = false, UseProxy = false,
        ConnectTimeout = TimeSpan.FromSeconds(8), PooledConnectionLifetime = TimeSpan.FromMinutes(5)
    }) { Timeout = Timeout.InfiniteTimeSpan };

    public static Task<byte[]> Render(string text, CancellationToken cancel)
        => Fetch(Client, VoiceKey.Get(), text, cancel);

    internal static async Task<byte[]> Fetch(HttpClient client, string key, string text, CancellationToken cancel)
    {
        cancel.ThrowIfCancellationRequested();
        using var request = new HttpRequestMessage(HttpMethod.Post, "https://api.deepseek.com/v1/tools/tts");
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", key);
        request.Content = JsonContent.Create(new { text, voice_id = "stella", format = "pcm", filter_markdown = false });
        // Send a fixed-length body even to gateways without chunked request support.
        await request.Content.LoadIntoBufferAsync().ConfigureAwait(false);
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancel);
        timeout.CancelAfter(TimeSpan.FromSeconds(25));
        var token = timeout.Token;
        try
        {
            using var res = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, token).ConfigureAwait(false);
            if ((int)res.StatusCode != 200)
                throw (int)res.StatusCode switch
                {
                    400 => new VoiceProblem("这条消息无法合成，已跳过。", true),
                    401 or 403 => new VoiceProblem("DeepSeek 密钥无效或未获授权，请检查密钥。"),
                    402 => new VoiceProblem("DeepSeek 余额不足，请检查余额或换用本机音色。"),
                    429 => new VoiceProblem("DeepSeek 请求受限，请稍后再开启。"),
                    _ => new VoiceProblem("DeepSeek 服务暂不可用，请稍后再开启。")
                };
            const int limit = 24000 * 2 * 90;
            if (res.Content.Headers.ContentType?.MediaType != "audio/pcm" || res.Content.Headers.ContentLength > limit)
                throw new VoiceProblem("返回的音频格式异常，已停播。", uncertain:true);
            using var audio = new MemoryStream();
            using var stream = await res.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
            byte[] buf = new byte[16384];
            int count;
            while ((count = await stream.ReadAsync(buf, token).ConfigureAwait(false)) != 0)
            {
                if (audio.Length + count > limit) throw new VoiceProblem("返回音频过长，已停播。", uncertain:true);
                audio.Write(buf, 0, count);
            }
            if (audio.Length < 480 || audio.Length % 2 != 0 ||
                res.Content.Headers.ContentLength is long length && length != audio.Length)
                throw new VoiceProblem("返回音频不完整，已停播。", uncertain:true);
            cancel.ThrowIfCancellationRequested();
            return audio.ToArray();
        }
        catch (OperationCanceledException) when (!cancel.IsCancellationRequested)
        { throw new VoiceProblem("DeepSeek 合成超时，已停播。", uncertain:true); }
        catch (Exception e) when (e is HttpRequestException or IOException)
        {
            cancel.ThrowIfCancellationRequested();
            throw new VoiceProblem("无法接收 DeepSeek 音频，请检查网络。", uncertain:true);
        }
    }
}
