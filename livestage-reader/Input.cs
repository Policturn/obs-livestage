using System;
using System.IO;
using System.Collections.Generic;
using System.Net;
using System.Net.Http;
using System.Net.Http.Json;
using System.Net.WebSockets;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace LiveReader;

// Only exact local endpoints are accepted. A broken test link never falls through
// to the public API. The supplied browser URL itself is never opened or logged.
internal static class ChatInput
{
    private sealed record Endpoint(string Label, string Api, object? Login, Uri? Feed, bool Mock);
    private sealed class InvalidLink : Exception { }

    private static Endpoint Parse(string input)
    {
        static ArgumentException Invalid() => new("请粘贴完整的星幻弹幕姬链接、本机模拟房间链接或 Livestage 订阅地址。");
        var raw = input?.Trim() ?? "";
        if (raw.Length is 0 or > 16384 || raw.Contains('#') || raw.Contains('\\') ||
            Regex.IsMatch(raw, @"[\s\x00-\x1F]") || !Uri.TryCreate(raw, UriKind.Absolute, out var u))
            throw Invalid();
        if (u.Port >= 1024 && raw == $"ws://127.0.0.1:{u.Port}/events")
            return new("本机 Livestage", "", null, u, false);

        var args = new Dictionary<string,string>(StringComparer.Ordinal);
        foreach (var part in u.Query.TrimStart('?').Split('&'))
        {
            var kv = part.Split('=', 2);
            var name = WebUtility.UrlDecode(kv[0]);
            if (name is not ("Code" or "Mid" or "Timestamp" or "CodeSign")) continue;
            if (kv.Length != 2 || !args.TryAdd(name, WebUtility.UrlDecode(kv[1]))) throw Invalid();
            if (string.IsNullOrWhiteSpace(args[name]) || Regex.IsMatch(args[name], @"[\x00-\x1f]"))
                throw Invalid();
        }
        if (args.Count != 4) throw Invalid();
        var login = new { code = args["Code"], mid = args["Mid"], timestamp = args["Timestamp"], sign = args["CodeSign"] };
        var mock = $"http://127.0.0.1:{u.Port}/livestage-mock";
        if (u.Port >= 1024 && Regex.IsMatch(login.mid, @"\A[0-9]{1,20}\z") &&
            raw.StartsWith($"{mock}/room/{login.mid}?", StringComparison.Ordinal))
            return new($"模拟房间 {login.mid}", mock, login, null, true);
        if (Regex.IsMatch(raw, @"\Ahttps?://blc\.huixinghao\.cn/room/open-live/?\?", RegexOptions.IgnoreCase))
            return new("弹幕姬直连", "https://blc-api.huixinghao.cn", login, null, false);
        throw Invalid();
    }

    public static string Validate(string input) => Parse(input).Label;

    public static async Task RunAsync(string input, Action<string> status, Action<Incoming> receive, CancellationToken ct)
    {
        var endpoint = Parse(input);
        using var handler = new SocketsHttpHandler {
            AllowAutoRedirect = false, UseCookies = false, UseProxy = false,
            ConnectTimeout = TimeSpan.FromSeconds(12)
        };
        using var http = new HttpClient(handler, false) {
            Timeout = TimeSpan.FromSeconds(15), MaxResponseContentBufferSize = 256 * 1024
        };
        using var handshake = new HttpMessageInvoker(handler, false);
        int delay = 2;
        void Connected(string label)
        {
            delay = 2;
            status("已连接 · " + label);
        }
        while (!ct.IsCancellationRequested)
        {
            status("正在连接 · " + endpoint.Label);
            var error = endpoint.Feed != null ? "本机订阅未连接" : "连接中断";
            try
            {
                if (endpoint.Feed != null)
                    await Subscribe(endpoint.Feed, handshake, Connected, receive, ct).ConfigureAwait(false);
                else
                    await Direct(endpoint, http, handshake, Connected, receive, ct).ConfigureAwait(false);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested) { return; }
            catch (InvalidLink) { error = "链接无效或已过期"; delay = 60; }
            catch (InvalidDataException) { error = "弹幕服务响应无效"; }
            catch (OperationCanceledException) { error = "连接超时"; }
            catch (Exception e) when (e is WebSocketException or HttpRequestException or IOException or JsonException) { }
            if (ct.IsCancellationRequested) return;
            status($"{error}，{delay} 秒后重试");
            try { await Task.Delay(TimeSpan.FromSeconds(delay), ct).ConfigureAwait(false); }
            catch (OperationCanceledException) { return; }
            delay = Math.Min(60, delay * 2);
        }
    }

    static async Task Connect(ClientWebSocket ws, Uri uri, HttpMessageInvoker handshake, CancellationToken ct)
    {
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(ct);
        deadline.CancelAfter(TimeSpan.FromSeconds(15));
        await ws.ConnectAsync(uri, handshake, deadline.Token).ConfigureAwait(false);
    }

    static async Task<ReadOnlyMemory<byte>> ReadMessage(ClientWebSocket ws, WebSocketMessageType type,
        byte[] buffer, CancellationToken ct)
    {
        using var data = new MemoryStream();
        while (true)
        {
            var result = await ws.ReceiveAsync(buffer.AsMemory(), ct).ConfigureAwait(false);
            if (result.MessageType != type) throw new IOException();
            if (data.Length + result.Count > 8 * 1024 * 1024) throw new InvalidDataException();
            data.Write(buffer, 0, result.Count);
            if (result.EndOfMessage) return data.GetBuffer().AsMemory(0, (int)data.Length);
        }
    }

    // No control API, no OBS settings and no bridge token are needed.
    static async Task Subscribe(Uri feed, HttpMessageInvoker handshake, Action<string> connected,
        Action<Incoming> receive, CancellationToken ct)
    {
        using var ws = new ClientWebSocket();
        await Connect(ws, feed, handshake, ct).ConfigureAwait(false);
        var buffer = new byte[16 * 1024];
        using (var deadline = CancellationTokenSource.CreateLinkedTokenSource(ct))
        {
            deadline.CancelAfter(TimeSpan.FromSeconds(10));
            var first = await ReadMessage(ws, WebSocketMessageType.Text, buffer, deadline.Token).ConfigureAwait(false);
            using var hello = JsonDocument.Parse(first);
            if (InputPackets.Value(hello.RootElement, "type") != "hello") throw new InvalidDataException();
        }
        connected("本机 Livestage");
        while (!ct.IsCancellationRequested)
        {
            var data = await ReadMessage(ws, WebSocketMessageType.Text, buffer, ct).ConfigureAwait(false);
            InputPackets.Local(data, receive);
        }
    }

    static Uri Server(Endpoint endpoint, JsonElement info)
    {
        string url = "";
        if (info.TryGetProperty("host_server_url_list", out var hosts) &&
            hosts.ValueKind == JsonValueKind.Array && hosts.GetArrayLength() > 0 &&
            hosts[0].ValueKind == JsonValueKind.String)
            url = hosts[0].GetString() ?? "";
        if (endpoint.Mock)
        {
            var prefix = $"ws://127.0.0.1:{new Uri(endpoint.Api).Port}/ws/";
            if (!url.StartsWith(prefix, StringComparison.Ordinal) ||
                !Regex.IsMatch(url[prefix.Length..], @"\A[a-zA-Z0-9_-]{1,256}\z")) throw new InvalidDataException();
        }
        else
        {
            if (url == "") url = "wss://broadcastlv.chat.bilibili.com:443/sub";
            if (!Regex.IsMatch(url, @"\Awss://(?:[a-zA-Z0-9-]+\.)+bilibili\.com(?::443)?/sub/?\z"))
                throw new InvalidDataException();
        }
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri)) throw new InvalidDataException();
        return uri;
    }

    static async Task Direct(Endpoint endpoint, HttpClient http, HttpMessageInvoker handshake, Action<string> connected,
        Action<Incoming> receive, CancellationToken ct)
    {
        using var response = await http.PostAsJsonAsync(endpoint.Api + "/start", endpoint.Login, ct).ConfigureAwait(false);
        response.EnsureSuccessStatusCode();
        using var doc = JsonDocument.Parse(await response.Content.ReadAsByteArrayAsync(ct).ConfigureAwait(false));
        var info = doc.RootElement;
        var code = InputPackets.Value(info, "code");
        if (code is "-3" or "-401") throw new InvalidLink();
        string game = InputPackets.Value(info, "game_id");
        if (code != "0" || game.Length is 0 or > 256) throw new InvalidDataException();
        try
        {
            if (!info.TryGetProperty("auth_body", out var auth) || auth.ValueKind is not (JsonValueKind.Object or JsonValueKind.String))
                throw new InvalidDataException();
            info.TryGetProperty("anchor_info", out var anchor);
            string room = InputPackets.Room(anchor, "room_id");
            string owner = InputPackets.Value(anchor, "open_id");
            using var ws = new ClientWebSocket();
            await Connect(ws, Server(endpoint, info), handshake, ct).ConfigureAwait(false);
            var buffer = new byte[16 * 1024];
            using var life = CancellationTokenSource.CreateLinkedTokenSource(ct);
            life.CancelAfter(TimeSpan.FromSeconds(20));
            await ws.SendAsync(InputPackets.Packet(7, auth).AsMemory(), WebSocketMessageType.Binary, true, life.Token)
                .ConfigureAwait(false);
            bool ready = false;
            Task? heartbeat = null;
            try
            {
                while (!life.IsCancellationRequested)
                {
                    var data = await ReadMessage(ws, WebSocketMessageType.Binary, buffer, life.Token).ConfigureAwait(false);
                    bool previous = ready;
                    ready = InputPackets.Binary(data, ready, room, owner, endpoint.Mock, receive, life.Token);
                    if (!ready) continue;
                    life.CancelAfter(TimeSpan.FromSeconds(90));
                    if (!previous)
                    {
                        connected(endpoint.Mock ? endpoint.Label : room.Length > 0 ? "直播间 " + room : endpoint.Label);
                        heartbeat = Beat(ws, InputPackets.Packet(2, auth), life);
                    }
                }
            }
            finally
            {
                life.Cancel();
                if (heartbeat != null) await heartbeat.ConfigureAwait(false);
            }
        }
        finally
        {
            // Release just this session even if the user's token was cancelled.
            using var close = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            try
            {
                using var result = await http.PostAsJsonAsync(endpoint.Api + "/close",
                    new { game_id = game }, close.Token).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is HttpRequestException or OperationCanceledException or IOException) { }
        }
    }

    static async Task Beat(ClientWebSocket ws, byte[] content, CancellationTokenSource life)
    {
        using var ticker = new PeriodicTimer(TimeSpan.FromSeconds(30));
        try
        {
            while (await ticker.WaitForNextTickAsync(life.Token).ConfigureAwait(false))
                await ws.SendAsync(content.AsMemory(), WebSocketMessageType.Binary, true, life.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (life.IsCancellationRequested) { }
        catch (Exception e) when (e is WebSocketException or IOException or InvalidOperationException)
        {
            life.Cancel();
        }
    }
}
