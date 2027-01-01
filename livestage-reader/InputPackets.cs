using System;
using System.Buffers.Binary;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Threading;

namespace LiveReader;

internal static class InputPackets
{
    static JsonElement Get(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value) ? value : default;

    public static string Value(JsonElement item, string name) => Value(Get(item, name));
    static string Value(JsonElement field) => field.ValueKind switch {
        JsonValueKind.String => field.GetString() ?? "",
        JsonValueKind.Number => field.GetRawText(),
        _ => ""
    };
    public static string Room(JsonElement item, string name)
    {
        var value = Value(item, name);
        return Regex.IsMatch(value, @"\A[0-9]{1,20}\z") ? value : "";
    }

    public static byte[] Packet(int op, JsonElement auth)
    {
        var data = Encoding.UTF8.GetBytes(auth.ValueKind == JsonValueKind.String
            ? auth.GetString() ?? "" : auth.GetRawText());
        byte[] packet = new byte[16 + data.Length];
        BinaryPrimitives.WriteInt32BigEndian(packet, packet.Length);
        BinaryPrimitives.WriteUInt16BigEndian(packet.AsSpan(4), 16);
        BinaryPrimitives.WriteUInt16BigEndian(packet.AsSpan(6), 1);
        BinaryPrimitives.WriteInt32BigEndian(packet.AsSpan(8), op);
        BinaryPrimitives.WriteInt32BigEndian(packet.AsSpan(12), 1);
        data.CopyTo(packet, 16);
        return packet;
    }

    // One limit across *all* compressed sub-packets, not one budget per packet.
    static ReadOnlyMemory<byte> Inflate(ReadOnlyMemory<byte> body, int version, ref int budget, CancellationToken ct)
    {
        using var source = new MemoryStream(body.ToArray(), false);
        using Stream stream = version == 2 ? new ZLibStream(source, CompressionMode.Decompress)
                                            : new BrotliStream(source, CompressionMode.Decompress);
        using var decoded = new MemoryStream();
        byte[] buffer = new byte[8192];
        int n;
        while ((n = stream.Read(buffer)) != 0)
        {
            ct.ThrowIfCancellationRequested();
            if ((budget -= n) < 0) throw new InvalidDataException();
            decoded.Write(buffer, 0, n);
        }
        return decoded.GetBuffer().AsMemory(0, (int)decoded.Length);
    }

    public static bool Binary(ReadOnlyMemory<byte> data, bool ready, string room, string owner, bool simulated,
        Action<Incoming> receive, CancellationToken ct)
    {
        int remaining = 4096, budget = 8 * 1024 * 1024;
        void Decode(ReadOnlyMemory<byte> packets, bool nested)
        {
            while (packets.Length >= 16)
            {
                ct.ThrowIfCancellationRequested();
                if (--remaining < 0) throw new InvalidDataException();
                int size = BinaryPrimitives.ReadInt32BigEndian(packets.Span);
                int header = BinaryPrimitives.ReadUInt16BigEndian(packets.Span[4..]);
                int version = BinaryPrimitives.ReadUInt16BigEndian(packets.Span[6..]);
                int op = BinaryPrimitives.ReadInt32BigEndian(packets.Span[8..]);
                if (size < 16 || size > packets.Length) break;
                var packet = packets[..size];
                packets = packets[size..];
                if (header < 16 || size < header || version > 3) continue;
                var payload = packet[header..];
                if (op == 8 && !ready && !nested)
                {
                    if (version >= 2) payload = Inflate(payload, version, ref budget, ct);
                    using var ack = JsonDocument.Parse(payload);
                    if (Value(ack.RootElement, "code") != "0") throw new InvalidDataException();
                    ready = true;
                }
                if (!ready || op != 5 || payload.IsEmpty) continue;
                if (version >= 2)
                {
                    if (nested) continue;
                    try { payload = Inflate(payload, version, ref budget, ct); }
                    catch (Exception e) when (budget >= 0 && (e is InvalidDataException or InvalidOperationException))
                    {
                        // Failed stream, valid outer size. Keep decoding its siblings.
                        continue;
                    }
                    if (payload.Length >= 16 && payload.Span[0] == 0)
                    {
                        Decode(payload, true);
                        continue;
                    }
                }
                try
                {
                    using var doc = JsonDocument.Parse(payload);
                    var ev = doc.RootElement;
                    var command = Value(ev, "cmd").Split(':', 2)[0];
                    const string prefix = "LIVE_OPEN_PLATFORM_";
                    if (!command.StartsWith(prefix, StringComparison.Ordinal)) continue;
                    var item = Get(ev, "data");
                    var key = room.Length > 0 ? room : Room(item, "room_id");
                    if (key.Length == 0) key = "direct";
                    Normalize(item, command[prefix.Length..], key, owner, simulated, false, receive);
                }
                catch (Exception e) when (e is JsonException or InvalidOperationException)
                {
                    // An isolated malformed JSON object must not drop later messages.
                }
            }
        }
        Decode(data, false);
        return ready;
    }

    public static void Local(ReadOnlyMemory<byte> data, Action<Incoming> receive)
    {
        try
        {
            using var doc = JsonDocument.Parse(data);
            var ev = doc.RootElement;
            if (Value(ev, "type") != "danmaku" || Get(ev, "test").ValueKind == JsonValueKind.True) return;
            var provider = Get(ev, "provider");
            string room = Room(provider, "roomId");
            if (room.Length == 0)
            {
                string id = Value(provider, "id");
                room = Regex.IsMatch(id, @"\A[a-zA-Z0-9_-]{1,96}\z") ? id : "local";
            }
            var item = Get(ev, "data");
            Normalize(item, Value(item, "cmd"), room, "", Get(provider, "simulated").ValueKind == JsonValueKind.True,
                true, receive);
        }
        catch (Exception e) when (e is JsonException or InvalidOperationException) { }
    }

    static string MessageId(JsonElement field)
    {
        var id = Value(field);
        return id != "0" && Regex.IsMatch(id, @"\A[a-zA-Z0-9_.:-]{1,128}\z") ? id : "";
    }

    static string Text(JsonElement obj, string key, int max)
    {
        var value = Get(obj, key);
        var text = value.ValueKind == JsonValueKind.String ? value.GetString()?.Trim() : null;
        return text is { Length: > 0 } && text.Length <= max ? text : "";
    }

    static void Normalize(JsonElement data, string cmd, string room, string owner, bool simulated, bool local,
        Action<Incoming> receive)
    {
        if (data.ValueKind != JsonValueKind.Object) return;
        var person = cmd == "GUARD" && !local ? Get(data, "user_info") : data;
        string user = Text(person, "uname", 128);
        bool anchor = local ? Get(data, "isAnchor").ValueKind == JsonValueKind.True
                            : owner.Length > 0 && owner == Value(person, "open_id");
        var sc = local ? Get(data, "sc") : data;
        string id = MessageId(Get(data, "msg_id"));
        string text;
        switch (cmd)
        {
            case "SUPER_CHAT_DEL":
                var ids = Get(sc, local ? "msg_ids" : "message_ids");
                if (ids.ValueKind != JsonValueKind.Array) return;
                int count = 0;
                foreach (var field in ids.EnumerateArray())
                {
                    if (++count > 1024) break;
                    string deleted = MessageId(field);
                    if (deleted.Length > 0) receive(new Incoming(room, cmd, "", "", deleted, false, simulated));
                }
                return;
            case "DM":
                text = Text(data, "msg", 4096);
                break;
            case "SUPER_CHAT":
                text = Text(sc, "message", 4096);
                id = MessageId(Get(sc, "msg_id"));
                break;
            case "SEND_GIFT":
            case "GIFT":
                cmd = "GIFT";
                var gift = local ? Get(data, "gift") : data;
                var name = Text(gift, local ? "name" : "gift_name", 128);
                if (name.Length == 0) return;
                if (!int.TryParse(Value(gift, local ? "num" : "gift_num"), NumberStyles.None,
                    CultureInfo.InvariantCulture, out int amount) || amount is < 1 or > 1000000) amount = 1;
                text = $"送出 {amount} 个{name}";
                break;
            case "GUARD":
                text = Value(data, "guard_level") switch {
                    "1" => "开通了总督", "2" => "开通了提督", "3" => "开通了舰长", _ => "开通了大航海"
                };
                break;
            default:
                return;
        }
        if (text.Length > 0) receive(new Incoming(room, cmd, user, text, id, anchor, simulated));
    }
}
