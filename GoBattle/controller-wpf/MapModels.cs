using System.Text.Json;

namespace GoBattleControl;

internal record MapEntry(string ID, string Label)
{
    public string Display => $"{Label} ({ID})";
}
internal record MapPolicy(string Mode, string[] Maps)
{
    public object Payload => new { mode = Mode, maps = Maps };
    public bool Valid(MapEntry[] catalog) => Mode is "fixed" or "random" &&
        Maps.Length is >= 1 and <= 32 && (Mode != "fixed" || Maps.Length == 1) &&
        Maps.Distinct(StringComparer.Ordinal).Count() == Maps.Length &&
        Maps.All(id => catalog.Any(m => m.ID == id));
    public static MapPolicy Parse(JsonElement e, MapEntry[] catalog)
    {
        var maps = e.Rows("maps", 32).Select(x => x.GetString() ?? throw new FormatException("マップIDがありません。")).ToArray();
        var p = new MapPolicy(e.Text("mode", 16), maps);
        if (!p.Valid(catalog)) throw new FormatException("マップ選択が不正です。");
        return p;
    }
}
internal record MapState(string Instance, long Revision, MapEntry[] Catalog, MapPolicy Policy)
{
    public static MapState Parse(JsonElement e)
    {
        var instance = e.Text("instance_id", 32);
        var revision = e.Number("revision");
        var catalog = e.Rows("catalog", 32).Select(x => new MapEntry(x.Id("id"), x.Text("label", 96))).ToArray();
        if (!Json.Hex(instance, 32) || revision < 1 || catalog.Length == 0 ||
            catalog.Select(x => x.ID).Distinct(StringComparer.Ordinal).Count() != catalog.Length ||
            catalog.Any(x => string.IsNullOrWhiteSpace(x.Label)))
            throw new FormatException("マップ一覧の形式が不正です。");
        return new(instance, revision, catalog, MapPolicy.Parse(e.GetProperty("policy"), catalog));
    }
}
internal record MapPending(string ID, string Host, string Instance)
{
    public bool IsTerminal(ApiReply reply)
    {
        if (!reply.Body.TryGetProperty("request_id", out var id) || id.GetString() != ID ||
            !reply.Body.TryGetProperty("state", out var state) || MapState.Parse(state).Instance != Instance) return false;
        if (reply.Ok && reply.Body.TryGetProperty("status", out var status))
            return status.GetString() is "applied" or "unchanged";
        return reply.Status is 400 or 409 && reply.Body.TryGetProperty("error", out _);
    }
}
