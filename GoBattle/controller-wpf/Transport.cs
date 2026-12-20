using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.Win32.SafeHandles;

namespace GoBattleControl;
internal record ApiReply(int Status, JsonElement Body)
{
    public bool Ok => Status is >=200 and <300;
    public string Summary => string.Join(" · ", new[]{Body.TryGetProperty("status",out _) ? Body.Text("status") : "", Body.TryGetProperty("error",out _) ? Body.Text("error") : ""}.Where(s=>s.Length>0)) is {Length:>0} summary ? summary : $"HTTP {Status}";
}
internal sealed class AdminApi : IDisposable
{
    readonly HttpClient client;
    public AdminApi(int localPort, string token, HttpMessageHandler? handler = null)
    {
        if(localPort is <1 or >65535 || !Json.Hex(token,64))throw new ArgumentException("接続情報が不正です。");
        client = new HttpClient(handler ?? new SocketsHttpHandler { UseProxy=false, AllowAutoRedirect=false, ConnectTimeout=TimeSpan.FromSeconds(4) });
        client.BaseAddress=new Uri($"http://127.0.0.1:{localPort}");
        client.Timeout=TimeSpan.FromSeconds(6);
        client.DefaultRequestHeaders.Host="127.0.0.1:42816";
        client.DefaultRequestHeaders.Authorization=new AuthenticationHeaderValue("Bearer",token);
    }
    public async Task<ApiReply> Request(string path, CancellationToken ct, object? body=null, string vm="",string match="")
    {
        if(!path.StartsWith("/v1/",StringComparison.Ordinal)||path.Contains('\r')||path.Contains('\n'))throw new ArgumentException("APIパスが不正です。");
        foreach(var id in new[]{vm,match})if(id.Length>0&&!Regex.IsMatch(id,"^[A-Za-z0-9_-]{1,64}$"))throw new ArgumentException("対象IDが不正です。");
        using var request=new HttpRequestMessage(body==null?HttpMethod.Get:HttpMethod.Post,path);
        if(vm.Length>0)request.Headers.Add("X-HK-VM",vm);
        if(match.Length>0)request.Headers.Add("X-HK-Match",match);
        if(body!=null){request.Content=new StringContent(JsonSerializer.Serialize(body),Encoding.UTF8);request.Content.Headers.ContentType=new MediaTypeHeaderValue("application/json");}
        using var timeout=CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeout.CancelAfter(TimeSpan.FromSeconds(6));
        using var response=await client.SendAsync(request,HttpCompletionOption.ResponseHeadersRead,timeout.Token);
        await using var stream=await response.Content.ReadAsStreamAsync(timeout.Token);
        using var bytes=new MemoryStream();var buffer=new byte[4096];
        int n;while((n=await stream.ReadAsync(buffer,timeout.Token))>0){if(bytes.Length+n>262144)throw new FormatException("応答が256KiBを超えました。");await bytes.WriteAsync(buffer.AsMemory(0,n),timeout.Token);}
        // Older hosts may use net/http's plain-text 404 for the optional maps API.
        if(response.StatusCode==HttpStatusCode.NotFound && (path=="/v1/maps" || path.StartsWith("/v1/map-requests/",StringComparison.Ordinal)))
        {
            using var missing=JsonDocument.Parse("{\"error\":\"map endpoint or request not found\"}");
            return new(404,missing.RootElement.Clone());
        }
        using var doc=JsonDocument.Parse(bytes.ToArray(),new JsonDocumentOptions{MaxDepth=24});
        if(doc.RootElement.ValueKind!=JsonValueKind.Object)throw new FormatException("JSON応答が不正です。");
        return new((int)response.StatusCode,doc.RootElement.Clone());
    }
    public void Dispose(){client.DefaultRequestHeaders.Authorization=null;client.Dispose();}
}
internal sealed class OwnedSsh : IDisposable
{
    Process? process;
    readonly SafeFileHandle job;
    public int Port {get; private set;}
    public bool Alive => process is {HasExited:false};
    public OwnedSsh()
    {
        job=CreateJobObject(IntPtr.Zero,null);
        if(job.IsInvalid)throw new IOException("SSHの安全なプロセス管理を初期化できません。");
        var limits=new JobLimits { BasicLimitInformation=new BasicLimits{LimitFlags=0x2000} };
        if(!SetInformationJobObject(job,9,ref limits,(uint)Marshal.SizeOf<JobLimits>())){job.Dispose();throw new IOException("SSH終了保証を設定できません。");}
    }
    public static void Validate(string host,string key,string known)
    {
        if(!Regex.IsMatch(host,"^[a-zA-Z0-9_][a-zA-Z0-9_.-]*@[a-zA-Z0-9][a-zA-Z0-9_.-]*$"))throw new ArgumentException("SSH接続先は user@host 形式で入力してください。");
        foreach(var file in new[]{key,known})if(!File.Exists(file)||file.Contains('\n')||file.Contains('\r'))throw new ArgumentException("秘密鍵・検証済みknown_hostsのファイルを指定してください。");
    }
    Process Start(string host,string key,string known,IEnumerable<string> extra)
    {
        Validate(host,key,known);
        var ssh=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows),"System32","OpenSSH","ssh.exe");
        if(!File.Exists(ssh))throw new IOException("Windows OpenSSH Client が見つかりません。");
        var info=new ProcessStartInfo(ssh){UseShellExecute=false,CreateNoWindow=true,WindowStyle=ProcessWindowStyle.Hidden,RedirectStandardInput=true,RedirectStandardOutput=true,RedirectStandardError=true};
        foreach(var name in new[]{"HK_LOBBY_ADMIN_TOKEN","HK_BATTLE_ADMIN_TOKEN","HK_BATTLE_ADMIN_ENDPOINT","HK_BATTLE_ADMIN_HTTP_HOST","HK_CONTROLLER_REMOTE_TARGET"})info.Environment.Remove(name);
        foreach(var a in new[]{"-F","NUL","-T","-o","BatchMode=yes","-o","IdentitiesOnly=yes","-o","StrictHostKeyChecking=yes","-o","GlobalKnownHostsFile=NUL","-o","UserKnownHostsFile="+Path.GetFullPath(known),"-o","ConnectTimeout=10","-o","ServerAliveInterval=5","-o","ServerAliveCountMax=2","-i",Path.GetFullPath(key)})info.ArgumentList.Add(a);
        foreach(var a in extra)info.ArgumentList.Add(a);
        info.ArgumentList.Add(host);
        // Remote command is an invariant, never constructed from UI text.
        if(!extra.Contains("-N"))info.ArgumentList.Add("sudo -S -p '' cat /etc/hk-lobby-player/admin-token");
        var p=Process.Start(info)??throw new IOException("SSHを開始できません。");
        if(!AssignProcessToJobObject(job,p.Handle)){try{p.Kill(true);}catch{}p.Dispose();throw new IOException("SSHの所有権を確保できません。");}
        process=p;return p;
    }
    static async Task<string> ReadBounded(StreamReader reader,int maximum,CancellationToken ct)
    {
        var b=new char[512];var s=new StringBuilder();int n;
        while((n=await reader.ReadAsync(b.AsMemory(),ct))>0){if(s.Length+n>maximum)throw new IOException("SSH応答が上限を超えました。");s.Append(b,0,n);}
        Array.Clear(b);return s.ToString();
    }
    public async Task<string> ReadToken(string host,string key,string known,SecureString password,CancellationToken ct)
    {
        using var deadline=CancellationTokenSource.CreateLinkedTokenSource(ct);deadline.CancelAfter(TimeSpan.FromSeconds(25));
        var p=Start(host,key,known,Array.Empty<string>());
        using var registration=deadline.Token.Register(()=>{try{if(!p.HasExited)p.Kill(true);}catch{}});
        var output=ReadBounded(p.StandardOutput,256,deadline.Token);var errors=ReadBounded(p.StandardError,8192,deadline.Token);
        IntPtr ptr=IntPtr.Zero;char[]? chars=null;
        try
        {
            ptr=Marshal.SecureStringToGlobalAllocUnicode(password);chars=new char[password.Length];Marshal.Copy(ptr,chars,0,chars.Length);
            await p.StandardInput.WriteLineAsync(chars.AsMemory(),deadline.Token);await p.StandardInput.FlushAsync(deadline.Token);p.StandardInput.Close();
            Array.Clear(chars);Marshal.ZeroFreeGlobalAllocUnicode(ptr);ptr=IntPtr.Zero;
            await p.WaitForExitAsync(deadline.Token);var token=(await output).Trim();var error=await errors;
            if(p.ExitCode!=0)throw new IOException(error.Contains("Host key verification failed")||error.Contains("REMOTE HOST IDENTIFICATION")?"SSHホスト鍵の検証に失敗しました。検証を省略せずknown_hostsを確認してください。":error.Contains("Permission denied (publickey")?"SSH鍵認証が拒否されました。":error.Contains("incorrect password")||error.Contains("Sorry, try again")?"Ubuntuのsudoパスワードが正しくありません。":"SSH / sudo 認証に失敗しました。接続先・権限・パスワードを確認してください。");
            if(!Json.Hex(token,64))throw new IOException("管理トークンの形式が不正です。内容は保存・表示していません。");
            return token;
        }
        finally
        {
            if(chars!=null)Array.Clear(chars);if(ptr!=IntPtr.Zero)Marshal.ZeroFreeGlobalAllocUnicode(ptr);
            try{if(!p.HasExited)p.Kill(true);}catch{}try{await Task.WhenAll(output,errors);}catch{}p.Dispose();process=null;
        }
    }
    public async Task StartTunnel(string host,string key,string known,CancellationToken ct)
    {
        var probe=new TcpListener(IPAddress.Loopback,0);probe.Start();Port=((IPEndPoint)probe.LocalEndpoint).Port;probe.Stop();
        var p=Start(host,key,known,new[]{"-N","-o","ExitOnForwardFailure=yes","-L",$"127.0.0.1:{Port}:127.0.0.1:42816"});
        p.StandardInput.Close();
        // Drain without retaining diagnostic output or secrets. Disposal kills only our job.
        _=Drain(p.StandardError);_=Drain(p.StandardOutput);
        using var deadline=CancellationTokenSource.CreateLinkedTokenSource(ct);deadline.CancelAfter(TimeSpan.FromSeconds(15));
        while(true)
        {
            deadline.Token.ThrowIfCancellationRequested();
            if(p.HasExited)throw new IOException("SSH転送を開始できません。鍵・ホスト検証・転送権限を確認してください。");
            using var socket=new TcpClient();
            try{await socket.ConnectAsync(IPAddress.Loopback,Port,deadline.Token);if(p.HasExited)throw new IOException("SSHが切断されました。");return;}catch(SocketException){}
            await Task.Delay(150,deadline.Token);
        }
    }
    static async Task Drain(StreamReader reader){try{var b=new char[1024];while(await reader.ReadAsync(b)>0){}Array.Clear(b);}catch{}}
    public void Dispose(){job.Dispose();try{if(process is {HasExited:false})process.Kill(true);}catch{}process?.Dispose();process=null;}
    internal static void OwnershipSelfTest()
    {
        Process StartProbe()
        {
            var info=new ProcessStartInfo(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows),"System32","ping.exe")){UseShellExecute=false,CreateNoWindow=true,WindowStyle=ProcessWindowStyle.Hidden,RedirectStandardOutput=true,RedirectStandardError=true};
            foreach(var a in new[]{"-n","30","127.0.0.1"})info.ArgumentList.Add(a);
            return Process.Start(info)??throw new IOException("Probe failed");
        }
        using var owned=StartProbe();using var independent=StartProbe();
        try
        {
            using(var owner=new OwnedSsh())
            {
                if(!AssignProcessToJobObject(owner.job,owned.Handle))throw new IOException("Job assignment test failed");
                if(owned.HasExited||independent.HasExited)throw new IOException("Probe exited early");
            }
            if(!owned.WaitForExit(3000)||independent.HasExited)throw new IOException("Owned job lifecycle test failed");
        }
        finally
        {
            foreach(var p in new[]{owned,independent})try{if(!p.HasExited){p.Kill(true);p.WaitForExit(3000);}}catch{}
        }
    }
    [StructLayout(LayoutKind.Sequential)]struct BasicLimits{public long PerProcessUserTimeLimit,PerJobUserTimeLimit;public uint LimitFlags;public UIntPtr MinimumWorkingSetSize,MaximumWorkingSetSize;public uint ActiveProcessLimit;public UIntPtr Affinity;public uint PriorityClass,SchedulingClass;}
    [StructLayout(LayoutKind.Sequential)]struct IoCounters{public ulong ReadOperationCount,WriteOperationCount,OtherOperationCount,ReadTransferCount,WriteTransferCount,OtherTransferCount;}
    [StructLayout(LayoutKind.Sequential)]struct JobLimits{public BasicLimits BasicLimitInformation;public IoCounters IoInfo;public UIntPtr ProcessMemoryLimit,JobMemoryLimit,PeakProcessMemoryUsed,PeakJobMemoryUsed;}
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode,SetLastError=true)]static extern SafeFileHandle CreateJobObject(IntPtr attributes,string? name);
    [DllImport("kernel32.dll",SetLastError=true)]static extern bool SetInformationJobObject(SafeFileHandle job,int info,ref JobLimits limits,uint size);
    [DllImport("kernel32.dll",SetLastError=true)]static extern bool AssignProcessToJobObject(SafeFileHandle job,IntPtr process);
}
