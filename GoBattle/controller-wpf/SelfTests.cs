using System.Net.Sockets;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Text.Json;

namespace GoBattleControl;
internal static class SelfTests
{
    const string Instance="0123456789abcdef0123456789abcdef";
    const string StateJson="""{"instance_id":"0123456789abcdef0123456789abcdef","revision":1,"network_revision":1,"applied_tick":17,"settings":{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100},"connected_clients":2,"mode":"standalone","udp":"127.0.0.1:27015","map_fingerprint":"0123456789abcdef"}""";
    static JsonElement Parse(string s)=>JsonDocument.Parse(s).RootElement.Clone();
    static void Check(bool b,string message){if(!b)throw new Exception(message);}
    static void Reject(Action action){try{action();}catch{ return;}throw new Exception("Expected rejection");}
    public static int Run(string[] args)
    {
        var report=new List<string>();int code=0;
        try
        {
            Reject(()=>MainWindow.ValidateAuthenticationInput(false,0));MainWindow.ValidateAuthenticationInput(true,0);MainWindow.ValidateAuthenticationInput(false,1);
            var preferred=Path.Combine("profile",".ssh","id_ed25519_hkserver");var fallback=Path.Combine("profile",".ssh","id_ed25519");
            Check(LaunchOptions.DefaultKey("profile",p=>p==preferred)==preferred,"prefer existing server identity");
            Check(LaunchOptions.DefaultKey("profile",_=>false)==fallback,"standard identity fallback without creating a key");
            report.Add("PASS: existing server identity preference and standard identity fallback");
            var options=LaunchOptions.Parse(new[]{"--host","test@example.com","--key","C:\\key file","--known-hosts","C:\\known_hosts"});Check(options.Host=="test@example.com"&&options.Key=="C:\\key file","launch values");Check(LaunchOptions.Parse(new[]{"--help"}).Help,"launch help");foreach(var a in new[]{new[]{"--token","secret"},new[]{"--password","secret"},new[]{"--host"},new[]{"--key","a","--key","b"},new[]{"--unknown"}})Reject(()=>LaunchOptions.Parse(a));report.Add("PASS: nonsecret launch arguments, help, duplicate/missing/unknown and secret-argument rejection");
            var summary=new ApiReply(500,Parse("""{"status":"failed","error":"match canceled; reset failed"}""")).Summary;Check(summary.Contains("failed")&&summary.Contains("reset failed"),"status plus error");
            var s=State.Parse(Parse(StateJson));Check(s.Settings.Valid,"defaults");
            Check(!new Settings(0,100,2.5,250,100).Valid,"range");Check(!new Settings(3,100,double.NaN,250,100).Valid,"NaN");
            Reject(()=>State.Parse(Parse("{}")));Reject(()=>State.Parse(Parse(StateJson.Replace("\"revision\":1","\"revision\":0"))));report.Add("PASS: strict state/settings validation");
            var id=new string('a',32);var p=new Pending(id,true,"vm","match",Instance);
            ApiReply Reply(int code,string body)=>new(code,Parse(body));
            Check(!p.IsTerminal(Reply(404,"{\"error\":\"unknown\"}")),"404 preserved");
            var good=$"{{\"request_id\":\"{id}\",\"status\":\"applied\",\"state\":{StateJson}}}";
            Check(p.IsTerminal(Reply(200,good)),"applied");Check(!p.IsTerminal(Reply(200,good.Replace(Instance,new string('f',32)))),"instance mismatch");Check(!p.IsTerminal(Reply(200,good.Replace(id,new string('b',32)))),"id mismatch");
            foreach(var status in new[]{400,409,503}){var r=$"{{\"request_id\":\"{id}\",\"error\":\"conflict\",\"state\":{StateJson}}}";Check(p.IsTerminal(Reply(status,r)),"recorded rejection");Check(!p.IsTerminal(Reply(status,r.Replace(Instance,new string('f',32)))),"rejection instance mismatch");}
            var op=new Pending(id,false,"vm","match");Check(!op.IsTerminal(Reply(202,$"{{\"request_id\":\"{id}\",\"status\":\"pending\"}}")),"pending");Check(op.IsTerminal(Reply(200,$"{{\"request_id\":\"{id}\",\"status\":\"applied\"}}")),"operation");report.Add("PASS: outcome identity, pending/404, recorded rejection, mismatched instance");
            var chat=ChatPage.Parse(Parse($"{{\"messages\":[{{\"message_id\":\"{id}\",\"player_id\":\"1\",\"name\":\"test\",\"text\":\"%s\\ntext\",\"unix_seconds\":0}}],\"next_after\":\"{id}\",\"has_more\":false,\"bytes\":100,\"maximum_bytes\":200}}"));Check(chat.Rows[0].Time=="1970-01-01 09:00:00 JST"&&!chat.Rows[0].Text.Contains('\n'),"chat format");Reject(()=>ChatPage.Parse(Parse("{}")));report.Add("PASS: bounded chat, literal/control sanitizing, JST");
            var nullRtt=Parse("""{"client_id":1,"player_id":"p1","name":"test","address":"127.0.0.1:1","address_source":"direct","connected_ms":1,"last_receive_ms":1,"rtt_ms":null,"rtt_jitter_ms":null,"rtt_age_ms":null,"confirmed":false}""");Check(ClientRow.Parse(nullRtt,false).RttAgeMs=="未測定","null RTT");Reject(()=>ClientRow.Parse(Parse(nullRtt.GetRawText().Replace("\"rtt_jitter_ms\":null","\"rtt_jitter_ms\":5")),false));report.Add("PASS: unmeasured RTT and rejection of partial RTT");
            using var mock=new MockHandler();using var api=new AdminApi(54321,new string('a',64),mock);
            var reply=api.Request("/v1/settings",default,new{test=1},"vm-1","match-1").GetAwaiter().GetResult();Check(reply.Ok&&mock.Checked,"transport");
            mock.Large=true;Reject(()=>api.Request("/v1/state",default).GetAwaiter().GetResult());
            using var canceled=new CancellationTokenSource();canceled.Cancel();Reject(()=>api.Request("/v1/state",canceled.Token).GetAwaiter().GetResult());
            Reject(()=>new AdminApi(0,new string('a',64)));Reject(()=>new AdminApi(54321,"bad"));Reject(()=>api.Request("/v1/state",default,null,"bad\r\nHeader","").GetAwaiter().GetResult());report.Add("PASS: loopback, Host override, exact Content-Type, auth, target headers, 256KiB cap, cancellation");
            Reject(()=>OwnedSsh.Validate("-bad@host","missing","missing"));report.Add("PASS: SSH target/path validation");
            OwnedSsh.OwnershipSelfTest();report.Add("PASS: Windows kill-on-close job owns only its assigned process; independent process survives");
            Check(new MatchPolicy(100,2,60,30,10).Valid,"100-player policy"); Check(!new MatchPolicy(101,2,60,30,10).Valid,"101 rejected"); Check(!new MatchPolicy(10,11,60,30,10).Valid,"threshold rejected"); Check(!new MatchPolicy(100,2,60,30,61).Valid,"load bound");
            MainWindow.MatchPolicyUiSelfTest();report.Add("PASS: match-policy draft/reload, 404/503 uncertainty, wrong identity, disconnect/host/exit protection");
            MapSelfTests.Run(); MainWindow.MapsUiSelfTest(); report.Add("PASS: map policy bounds, catalog IDs, random/fixed validation, host-wide transport, dirty draft, request identity, uncertain lookup/503/disconnect, explicit reload/rejection");
            MainWindow.UiSelfTest();report.Add("PASS: WPF initial state, auth mode clearing, edit revision retention, explicit reload, interruption/repeated cancel");
            RealTransport().GetAwaiter().GetResult();report.Add("PASS: real TCP HTTP Host, exact Content-Type, target headers, bearer, redirects not followed, timeout cancellation");
        }
        catch(Exception e){report.Add("FAIL: "+e.Message);code=1;}
        var at=Array.IndexOf(args,"--report");if(at>=0&&at+1<args.Length)File.WriteAllLines(args[at+1],report);
        return code;
    }
    static async Task RealTransport()
    {
        var listener=new TcpListener(IPAddress.Loopback,0);listener.Start();
        var port=((IPEndPoint)listener.LocalEndpoint).Port;
        try
        {
            using var api=new AdminApi(port,new string('a',64));
            var server=Task.Run(async()=>
            {
                using var client=await listener.AcceptTcpClientAsync();using var stream=client.GetStream();
                using var reader=new StreamReader(stream,Encoding.ASCII,false,1024,true);
                var lines=new List<string>();string? line;
                while(!string.IsNullOrEmpty(line=await reader.ReadLineAsync()))lines.Add(line);
                Check(lines[0]=="POST /v1/settings HTTP/1.1","real request path");
                Check(lines.Contains("Host: 127.0.0.1:42816"),"real Host");Check(lines.Contains("Content-Type: application/json"),"real content type");
                Check(lines.Contains("X-HK-VM: vm-1")&&lines.Contains("X-HK-Match: match-1"),"real target");
                Check(lines.Contains("Authorization: Bearer "+new string('a',64)),"real bearer");
                var response=Encoding.ASCII.GetBytes("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/secret\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}");await stream.WriteAsync(response);
            });
            var r=await api.Request("/v1/settings",default,new{test=1},"vm-1","match-1");await server;Check(r.Status==302,"redirect disabled");
            var silent=Task.Run(async()=>{using var c=await listener.AcceptTcpClientAsync();await Task.Delay(400);});
            using var cancel=new CancellationTokenSource(100);try{await api.Request("/v1/state",cancel.Token);throw new Exception("Cancellation was ignored");}catch(OperationCanceledException){}await silent;
        }
        finally{listener.Stop();}
    }
    sealed class MockHandler:HttpMessageHandler
    {
        public bool Checked,Large;
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request,CancellationToken ct)
        {
            ct.ThrowIfCancellationRequested();Check(request.RequestUri!.Host=="127.0.0.1"&&request.RequestUri.Port==54321,"loopback");Check(request.Headers.Host=="127.0.0.1:42816","Host");Check(request.Headers.Authorization?.Scheme=="Bearer","auth");
            if(request.Method==HttpMethod.Post){Check(request.Content?.Headers.ContentType?.ToString()=="application/json","exact Content-Type");Check(request.Headers.GetValues("X-HK-VM").Single()=="vm-1","VM");Check(request.Headers.GetValues("X-HK-Match").Single()=="match-1","match");Checked=true;}
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK){Content=new StringContent(Large?new string('x',262145):"{}",Encoding.UTF8,"application/json")});
        }
    }
}
