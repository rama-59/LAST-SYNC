using System.Text.Json;
using System.Text.RegularExpressions;
using System.Globalization;
using System.Text;

namespace GoBattleControl;

internal static class Json
{
    public static bool Hex(string s, int n) => s.Length == n && s.All(c => "0123456789abcdef".Contains(c));
    public static string Text(this JsonElement e, string key, int max = 256)
    {
        var s = e.GetProperty(key).GetString() ?? throw new FormatException("文字列がありません。");
        if (Encoding.UTF8.GetByteCount(s) > max) throw new FormatException("文字列が長すぎます。");
        return new string(s.Select(c => char.IsControl(c) ? ' ' : c).ToArray());
    }
    public static long Number(this JsonElement e, string key, long max = 9007199254740991)
    {
        var n = e.GetProperty(key).GetInt64();
        if (n < 0 || n > max) throw new FormatException("数値の範囲が不正です。");
        return n;
    }
    public static JsonElement[] Rows(this JsonElement e, string key, int max)
    {
        var list = e.GetProperty(key).EnumerateArray().ToArray();
        if (list.Length > max) throw new FormatException("件数が上限を超えています。");
        return list;
    }
    public static string Id(this JsonElement e, string key, bool empty = false)
    {
        var s = e.Text(key, 64);
        if (!(empty && s.Length == 0) && !Regex.IsMatch(s, "^[a-zA-Z0-9_-]{1,64}$")) throw new FormatException("識別子が不正です。");
        return s;
    }
}
internal record Settings(int Snapshot, int Interpolation, double Correction, int Rewind, int Warning)
{
    public bool Valid => Snapshot is >= 1 and <= 60 && Interpolation is >= 0 and <= 1000 && double.IsFinite(Correction) && Correction is >= 0 and <= 10 && Rewind is >= 0 and <= 500 && Warning is >= 0 and <= 1000;
    public object Payload => new { snapshot_interval_ticks = Snapshot, remote_interpolation_delay_ms = Interpolation, remote_correction_speed = Correction, max_rewind_ms = Rewind, rewind_warning_tolerance_ms = Warning };
    public static Settings Parse(JsonElement e)
    {
        var s = new Settings((int)e.Number("snapshot_interval_ticks",60), (int)e.Number("remote_interpolation_delay_ms",1000), e.GetProperty("remote_correction_speed").GetDouble(), (int)e.Number("max_rewind_ms",500), (int)e.Number("rewind_warning_tolerance_ms",1000));
        if (!s.Valid) throw new FormatException("設定値が範囲外です。");
        return s;
    }
}
internal record State(string Instance, long Revision, long NetworkRevision, long Tick, Settings Settings, long Clients, string Mode, string Udp, string Map)
{
    public static State Parse(JsonElement e)
    {
        var s = new State(e.Text("instance_id",32),e.Number("revision"),e.Number("network_revision",uint.MaxValue),e.Number("applied_tick",uint.MaxValue),Settings.Parse(e.GetProperty("settings")),e.Number("connected_clients",100),e.Text("mode"),e.Text("udp",128),e.Text("map_fingerprint",16));
        if (!Json.Hex(s.Instance,32) || s.Revision == 0 || !Json.Hex(s.Map,16) || s.Mode is not ("standalone" or "lobby-managed")) throw new FormatException("状態の形式が不正です。");
        return s;
    }
}
internal record ServerRow(string VM, string Match, string Power, string Phase, long Players, long Port, string Error)
{
    public static ServerRow Parse(JsonElement e) => new(e.Id("vm_id"),e.Id("match_id",true),e.Text("power_state"),e.Text("match_phase"),e.Number("players",1000000),e.Number("public_port",65535),e.Text("last_error"));
}
internal record PlayerRow(string VM, string Match, string Player, string Name, string Phase)
{
    public static PlayerRow Parse(JsonElement e) => new(e.Id("vm_id",true),e.Id("match_id",true),e.Id("player_id"),e.Text("name"),e.Text("phase"));
}
internal record MatchRow(string VM, string Match, string Phase, long Players)
{
    public static MatchRow Parse(JsonElement e) => new(e.Id("vm_id",true),e.Id("match_id"),e.Text("phase"),e.Number("players",1000000));
}
internal record ClientRow(string VM, long Client, string Player, string Name, string Address, string Source, long ConnectedMs, long LastReceiveMs, string Rtt, string Jitter, string RttAgeMs, bool Confirmed)
{
    public double? RttValue => double.TryParse(Rtt,NumberStyles.Float,CultureInfo.InvariantCulture,out var n)?n:null;
    public double? JitterValue => double.TryParse(Jitter,NumberStyles.Float,CultureInfo.InvariantCulture,out var n)?n:null;
    public long? RttAgeMsValue => long.TryParse(RttAgeMs,out var n)?n:null;
    public static ClientRow Parse(JsonElement e, bool addresses)
    {
        static string Ping(JsonElement e, string key) { var p=e.GetProperty(key); if(p.ValueKind==JsonValueKind.Null)return "未測定"; var v=p.GetDouble();if(!double.IsFinite(v)||v<0||v>5000)throw new FormatException("RTT不正");return v.ToString("F1",CultureInfo.InvariantCulture); }
        var hasRtt=e.GetProperty("rtt_ms").ValueKind!=JsonValueKind.Null;
        if((e.GetProperty("rtt_jitter_ms").ValueKind!=JsonValueKind.Null)!=hasRtt||(e.GetProperty("rtt_age_ms").ValueKind!=JsonValueKind.Null)!=hasRtt)throw new FormatException("部分的なRTT応答");
        var address=e.Text("address",128);
        return new(e.TryGetProperty("vm_id",out _) ? e.Id("vm_id",true) : "",e.Number("client_id",uint.MaxValue),e.Text("player_id",64),e.Text("name",64),addresses ? address : "非表示", e.Text("address_source",32),e.Number("connected_ms"),e.Number("last_receive_ms"),Ping(e,"rtt_ms"),Ping(e,"rtt_jitter_ms"),hasRtt?e.Number("rtt_age_ms").ToString(CultureInfo.InvariantCulture):"未測定",e.GetProperty("confirmed").GetBoolean());
    }
}
internal record ChatRow(string ID, string Player, string Name, string Text, string Time);
internal record ChatPage(ChatRow[] Rows, string Cursor, bool More, long Bytes, long Maximum)
{
    public static ChatPage Parse(JsonElement e)
    {
        var rows=e.Rows("messages",32).Select(x=>new ChatRow(x.Text("message_id",32),x.Text("player_id",64),x.Text("name",64),x.Text("text",512),DateTimeOffset.FromUnixTimeSeconds(x.Number("unix_seconds",4102444800)).ToOffset(TimeSpan.FromHours(9)).ToString("yyyy-MM-dd HH:mm:ss 'JST'",CultureInfo.InvariantCulture))).ToArray();
        var cursor=e.Text("next_after",32);var size=e.Number("bytes");var maximum=e.Number("maximum_bytes");
        if ((cursor.Length>0 && !Json.Hex(cursor,32)) || rows.Any(x=>!Json.Hex(x.ID,32)) || maximum==0 || size>maximum)throw new FormatException("チャット形式不正");
        return new(rows,cursor,e.GetProperty("has_more").GetBoolean(),size,maximum);
    }
}
internal sealed record Pending(string ID, bool Settings, string VM, string Match, string Instance = "")
{
    // A missing/mismatched response never resolves an uncertain request. POST is never retried.
    public bool IsTerminal(ApiReply r)
    {
        if (!r.Body.TryGetProperty("request_id",out var id) || id.GetString()!=ID) return false;
        if (Settings && (!r.Body.TryGetProperty("state",out var state) || State.Parse(state).Instance != Instance)) return false;
        if (r.Body.TryGetProperty("status",out var s))
            return Settings ? s.GetString() is "applied" or "unchanged" or "rejected" or "failed" : s.GetString() is "applied" or "rejected" or "failed";
        return Settings && r.Status>=400 && r.Body.TryGetProperty("error",out _);
    }
}
