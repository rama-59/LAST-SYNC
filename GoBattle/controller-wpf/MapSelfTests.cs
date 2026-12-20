using System.Text.Json;
using System.Net;
using System.Net.Http;

namespace GoBattleControl;

internal static class MapSelfTests
{
    internal const string StateJson = """{"instance_id":"0123456789abcdef0123456789abcdef","revision":1,"catalog":[{"id":"arena","label":"アリーナ"},{"id":"bridge","label":"橋"}],"policy":{"mode":"fixed","maps":["arena"]}}""";
    internal static JsonElement Parse(string value) { using var doc = JsonDocument.Parse(value); return doc.RootElement.Clone(); }
    internal static void Check(bool ok, string message) { if (!ok) throw new Exception("Maps: " + message); }
    static void Reject(string json)
    {
        try { MapState.Parse(Parse(json)); } catch { return; }
        throw new Exception("Maps: invalid state accepted");
    }
    public static void Run()
    {
        var state = MapState.Parse(Parse(StateJson)); Check(state.Policy.Valid(state.Catalog), "valid policy");
        foreach (var change in new[] {
            StateJson.Replace("\"revision\":1", "\"revision\":0"),
            StateJson.Replace("\"mode\":\"fixed\"", "\"mode\":\"unknown\""),
            StateJson.Replace("\"maps\":[\"arena\"]", "\"maps\":[]"),
            StateJson.Replace("\"maps\":[\"arena\"]", "\"maps\":[\"test\"]"),
            StateJson.Replace("\"maps\":[\"arena\"]", "\"maps\":[\"arena\",\"bridge\"]"),
            StateJson.Replace("\"id\":\"bridge\"", "\"id\":\"arena\""),
            StateJson.Replace("\"id\":\"bridge\"", "\"id\":\"bad/id\""),
            StateJson.Replace("アリーナ", new string('界', 33)) }) Reject(change);
        Check(new MapPolicy("random", ["arena", "bridge"]).Valid(state.Catalog), "random pool");
        Check(!new MapPolicy("random", ["arena", "arena"]).Valid(state.Catalog), "duplicate pool");
        var p = new MapPending(new string('a', 32), "user@host", state.Instance);
        ApiReply Reply(int code, string json) => new(code, Parse(json));
        var result = $"{{\"request_id\":\"{p.ID}\",\"status\":\"applied\",\"state\":{StateJson}}}";
        Check(p.IsTerminal(Reply(200, result)), "terminal result");
        Check(!p.IsTerminal(Reply(200, result.Replace(p.ID, new string('b', 32)))), "request identity");
        Check(!p.IsTerminal(Reply(200, result.Replace(state.Instance, new string('f', 32)))), "instance identity");
        Check(!p.IsTerminal(Reply(404, "{\"error\":\"unknown\"}")), "unknown remains pending");
        Check(!p.IsTerminal(Reply(503, result)), "503 remains pending");
        using var handler = new MapHandler(); using var api = new AdminApi(54321, new string('a', 64), handler);
        api.Request("/v1/maps", default, new { request_id = p.ID, instance_id = state.Instance, expected_revision = 1, policy = state.Policy.Payload }).GetAwaiter().GetResult();
        api.Request("/v1/map-requests/" + p.ID, default).GetAwaiter().GetResult();
        Check(handler.Posts == 1 && handler.Gets == 1, "one POST plus lookup GET");
        handler.Missing = true;
        Check(api.Request("/v1/maps", default).GetAwaiter().GetResult().Status == 404, "legacy plain-text 404");
    }
    sealed class MapHandler : HttpMessageHandler
    {
        public int Posts, Gets;
        public bool Missing;
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken ct)
        {
            Check(!request.Headers.Contains("X-HK-VM") && !request.Headers.Contains("X-HK-Match"), "host-wide request must omit target headers");
            if (request.Method == HttpMethod.Post) Posts++; else Gets++;
            return Task.FromResult(new HttpResponseMessage(Missing ? HttpStatusCode.NotFound : HttpStatusCode.OK) { Content = new StringContent(Missing ? "404 page not found" : "{}") });
        }
    }
}

internal sealed partial class MainWindow
{
    internal static void MapsUiSelfTest()
    {
        var w = new MainWindow();
        try
        {
            var state = MapState.Parse(MapSelfTests.Parse(MapSelfTests.StateJson));
            w.AcceptMapState(state); w.mapChoices.SelectedItems.Add(state.Catalog[1]); w.mapMode.SelectedIndex = 1;
            w.AcceptMapState(state with { Revision = 2 });
            MapSelfTests.Check(w.mapDirty && w.mapDraftBase!.Revision == 1 && w.MapDraft().Maps.Length == 2, "poll preserves dirty draft and base");
            w.LoadMapDraft(); MapSelfTests.Check(!w.mapDirty && w.mapDraftBase!.Revision == 2 && w.MapDraft().Maps.Length == 1, "explicit reload");
            var pending = new MapPending(new string('a', 32), "user@host", state.Instance); w.mapPending = pending;
            w.ResolveMaps(new(404, MapSelfTests.Parse("{\"error\":\"unknown\"}")), false);
            MapSelfTests.Check(w.mapPending == pending, "lookup 404 retains pending");
            w.ResolveMaps(new(503, MapSelfTests.Parse("{\"error\":\"uncertain\"}")), true);
            MapSelfTests.Check(w.mapPending == pending, "POST 503 retains pending");
            w.Disconnect(false); MapSelfTests.Check(w.mapPending == pending && !w.mapCurrent && w.mapDraftBase == null, "disconnect retains uncertainty");
            w.ResolveMaps(new(409, MapSelfTests.Parse("{\"error\":\"conflict\"}")), true);
            MapSelfTests.Check(w.mapPending == null, "direct 409 resolves rejection");
        }
        finally { w.mapPending = null; w.Close(); }
    }
}
