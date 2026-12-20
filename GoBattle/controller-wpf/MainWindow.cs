using System.Net.Http;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Media;
using System.Windows.Threading;
using Microsoft.Win32;

namespace GoBattleControl;
internal static class Program
{
    [STAThread] public static int Main(string[] args)
    {
        if(args.Contains("--self-test"))return SelfTests.Run(args);
        var app=new Application();
        try { var options=LaunchOptions.Parse(args); if(options.Help){MessageBox.Show(LaunchOptions.HelpText,"GoBattle Control · 起動引数",MessageBoxButton.OK,MessageBoxImage.Information);return 0;} app.Run(new MainWindow(options));return 0;}
        catch(ArgumentException){MessageBox.Show("起動引数を確認してください。秘密情報を引数に指定しないでください。\n\n"+LaunchOptions.HelpText,"GoBattle Control · 起動エラー",MessageBoxButton.OK,MessageBoxImage.Warning);return 2;}
    }
}
internal sealed partial class MainWindow : Window
{
    internal const string LanHost="rama0509@127.0.0.1", WanHost="rama0509@203.0.113.22";
    readonly TextBox host=new(){Text=LanHost}, key=new(), known=new();
    readonly PasswordBox password=new(), token=new();
    readonly CheckBox manualToken=new(){Content="詳細: 管理トークンを直接入力（sudoを使わない）"};
    readonly TextBlock connection=Label("未接続 · SSH鍵認証とUbuntuのsudo認証で接続します。"), overview=Label("ホストの概要は接続後に表示されます。"), selection=Label("対象: 自動（単一の試合）"), serverStatus=Label("未取得"), stateStatus=Label("未取得"), monitorStatus=Label("未取得"), rosterStatus=Label("未取得"), chatStatus=Label("未取得"), operationStatus=Label("操作なし"), settingsActual=Label("未取得");
    readonly DataGrid servers=Grid(), clients=Grid(), players=Grid(), matches=Grid(), chats=Grid();
    readonly CheckBox addresses=new(){Content="接続アドレスを表示"}, autoChat=new(){Content="新着を自動更新（3秒）",IsChecked=true};
    readonly TextBox reason=new(){MaxLength=256}, filter=new(){MaxLength=128};
    readonly TextBox[] inputs=Enumerable.Range(0,5).Select(_=>new TextBox{Width=150,HorizontalAlignment=HorizontalAlignment.Left}).ToArray();
    readonly List<Button> actions=[];
    readonly Button connect=new(){Content="接続する"}, disconnect=new(){Content="切断 / 接続をキャンセル"};
    readonly DispatcherTimer timer=new(){Interval=TimeSpan.FromSeconds(3)};
    AdminApi? api;OwnedSsh? ssh;CancellationTokenSource? lifetime;
    bool busy,loadingDraft,dirty,authenticated,stateCurrent,rosterCurrent,serversCurrent,closed,more;
    State? actual,draftBase,replacement;string vm="",match="",lobbyInstance="",cursor="",pendingHost="";
    Pending? pending;List<ChatRow> chatRows=[];DateTime lastRead;
    public MainWindow(LaunchOptions? options = null)
    {
        Title="GoBattle Control · サーバー管理";Width=1210;Height=850;MinWidth=950;MinHeight=670;WindowStartupLocation=WindowStartupLocation.CenterScreen;
        FontFamily=new FontFamily("Yu Gothic UI");FontSize=13;Background=Brush("#F3F6FA");Foreground=Brush("#17263B");
        var buttonStyle=new Style(typeof(Button));buttonStyle.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(15,8,15,8)));buttonStyle.Setters.Add(new Setter(FrameworkElement.MarginProperty,new Thickness(0,4,8,4)));Resources.Add(typeof(Button),buttonStyle);
        var boxStyle=new Style(typeof(TextBox));boxStyle.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(8,6,8,6)));boxStyle.Setters.Add(new Setter(FrameworkElement.MarginProperty,new Thickness(0,3,0,8)));Resources.Add(typeof(TextBox),boxStyle);
        var passStyle=new Style(typeof(PasswordBox));passStyle.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(8,6,8,6)));passStyle.Setters.Add(new Setter(FrameworkElement.MarginProperty,new Thickness(0,3,0,8)));Resources.Add(typeof(PasswordBox),passStyle);
        Theme.Apply(this);connect.Background=Brush("#1766AF");connect.Foreground=Brushes.White;connect.BorderBrush=Brush("#1766AF");connection.Foreground=Brush("#1766AF");connection.FontWeight=FontWeights.SemiBold;
        var root=new DockPanel{Margin=new Thickness(22)};Content=root;
        var header=new StackPanel{Margin=new Thickness(0,0,0,14)};DockPanel.SetDock(header,Dock.Top);root.Children.Add(header);
        header.Children.Add(new TextBlock{Text="GoBattle Control",FontSize=27,FontWeight=FontWeights.Bold});header.Children.Add(Label("SERVER OPERATIONS  /  安全なリモート管理"));header.Children.Add(connection);var resultBanner=Label("");resultBanner.SetBinding(TextBlock.TextProperty,new Binding("Text"){Source=operationStatus});header.Children.Add(resultBanner);
        var footer=Label("サーバーの起動・停止やデプロイは行いません。秘密情報とチャット本文はファイルへ保存しません。");DockPanel.SetDock(footer,Dock.Bottom);root.Children.Add(footer);
        var tabs=new TabControl{Background=Brushes.White,BorderBrush=Brush("#D8E0EA")};root.Children.Add(tabs);
        var auth=Panel();auth.MaxWidth=780;auth.HorizontalAlignment=HorizontalAlignment.Left;Tab(tabs,"接続",auth);
        auth.Children.Add(Heading("Ubuntuへ接続"));auth.Children.Add(Label("既存のSSH秘密鍵と検証済みknown_hostsを使用します。未知・変更されたホスト鍵は拒否します。"));
        Field(auth,"SSH接続先",host);key.Text=LaunchOptions.DefaultKey(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),File.Exists);known.Text=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),".ssh","known_hosts");
        Button lan=new Button{Content="自宅内 / LAN"},wan=new Button{Content="自宅外 / WAN"};
        foreach(var preset in new[]{lan,wan})preset.SetBinding(IsEnabledProperty,new Binding("IsEnabled"){Source=host});
        lan.Click+=(_,_)=>host.Text=LanHost;wan.Click+=(_,_)=>host.Text=WanHost;
        auth.Children.Add(Row(lan,wan));auth.Children.Add(Label("自宅内はLAN、自宅外はWANを選択してください。切替だけでは接続しません。"));
        FileField(auth,"SSH秘密鍵",key);FileField(auth,"検証済み known_hosts",known);
        auth.Children.Add(Label("Ubuntu sudoパスワード（SSHパスワードではありません）"));auth.Children.Add(password);
        auth.Children.Add(Label("認証時のみ sudo で /etc/hk-lobby-player/admin-token を読み取ります。パスワードは保存しません。"));
        auth.Children.Add(manualToken);auth.Children.Add(token);token.IsEnabled=false;
        manualToken.Checked+=(_,_)=>{token.IsEnabled=true;password.IsEnabled=false;password.Clear();};manualToken.Unchecked+=(_,_)=>{token.IsEnabled=false;password.IsEnabled=true;token.Clear();};
        var authButtons=new WrapPanel();authButtons.Children.Add(connect);authButtons.Children.Add(disconnect);auth.Children.Add(authButtons);
        connect.Click+=async(_,_)=>await Connect();disconnect.Click+=(_,_)=>Disconnect(true);
        auth.Children.Add(Label("暗号化された秘密鍵はWindowsのssh-agentで事前に解除してください。接続先・鍵・トークンはこのアプリでは保存しません。"));
        var dashboard=Panel();Tab(tabs,"監視・VM",dashboard);
        dashboard.Children.Add(overview);dashboard.Children.Add(Row(Button("今すぐ更新",async()=>await RefreshCore(lifetime!.Token)),Button("選択したVMを監視",SelectServer),Button("自動選択に戻す",()=>ChangeTarget("",""))));dashboard.Children.Add(selection);dashboard.Children.Add(serverStatus);
        Columns(servers,("VM","VM"),("試合","Match"),("電源（最終確認）","Power"),("フェーズ","Phase"),("人数","Players"),("UDP","Port"),("エラー","Error"));servers.Height=180;dashboard.Children.Add(servers);
        dashboard.Children.Add(Heading("接続クライアント"));dashboard.Children.Add(monitorStatus);dashboard.Children.Add(addresses);
        addresses.Checked+=async(_,_)=>await Refresh();addresses.Unchecked+=async(_,_)=>{clients.ItemsSource=null;await Refresh();};
        Columns(clients,("VM","VM"),("Client","Client"),("Player","Player"),("名前","Name"),("アドレス","Address"),("取得元","Source"),("接続 ms","ConnectedMs"),("受信前 ms","LastReceiveMs"),("RTT ms","Rtt"),("揺らぎ ms","Jitter"),("測定前 ms","RttAgeMs"),("確認済","Confirmed"));clients.Height=260;dashboard.Children.Add(clients);
        var settings=Panel();Tab(tabs,"ネットワーク設定",settings);settings.Children.Add(Heading("編集してから適用"));settings.Children.Add(stateStatus);settings.Children.Add(settingsActual);
        var names=new[]{"スナップショット間隔（tick / 1–60）","補間遅延（ms / 0–1000）","補正速度（0–10）","最大巻き戻し（ms / 0–500）","巻き戻し警告許容（ms / 0–1000）"};
        for(int i=0;i<inputs.Length;i++){Field(settings,names[i],inputs[i]);inputs[i].TextChanged+=(_,_)=>{if(!loadingDraft)dirty=true;UpdateEnabled();};}
        settings.Children.Add(Row(Button("変更を確認して適用",ApplySettings),Button("編集を破棄 / 実値を読み込み",()=>{LoadDraft();return Task.CompletedTask;})));
        settings.Children.Add(Label("編集値は適用まで送信しません。競合時は実値を再取得してください。結果不明の操作は同じIDで照会し、再送しません。"));
        BuildMapsTab(tabs); BuildMatchPolicyTab(tabs);
        var operations=Panel();Tab(tabs,"キック・試合中止",operations);operations.Children.Add(Heading("ホスト管理操作"));operations.Children.Add(rosterStatus);operations.Children.Add(operationStatus);operations.Children.Add(Button("未確認の結果を手動で解除",AbandonPending));
        Field(operations,"理由（任意・UTF-8で最大256バイト）",reason);
        Columns(players,("VM","VM"),("試合","Match"),("Player","Player"),("名前","Name"),("フェーズ","Phase"));players.Height=190;operations.Children.Add(players);operations.Children.Add(Button("選択した接続をキック",()=>Operate(false)));
        Columns(matches,("VM","VM"),("試合","Match"),("フェーズ","Phase"),("人数","Players"));matches.Height=140;operations.Children.Add(matches);operations.Children.Add(Button("選択した試合を中止",()=>Operate(true)));
        var chat=Panel();Tab(tabs,"チャット履歴",chat);chat.Children.Add(Heading("ロビーチャット · 管理者用"));chat.Children.Add(chatStatus);chat.Children.Add(autoChat);Field(chat,"名前 / player_idで絞り込み（保持中の最大200件のみ）",filter);filter.TextChanged+=(_,_)=>FilterChat();
        chat.Children.Add(Row(Button("先頭から",()=>LoadChat(false)),Button("次のページ / 新着",()=>LoadChat(true))));
        Columns(chats,("日時 JST","Time"),("Player","Player"),("名前","Name"),("本文","Text"));chats.Height=390;chats.ClipboardCopyMode=DataGridClipboardCopyMode.None;chat.Children.Add(chats);
        if(options?.Host!=null)host.Text=options.Host;if(options?.Key!=null)key.Text=options.Key;if(options?.KnownHosts!=null)known.Text=options.KnownHosts;
        timer.Tick+=async(_,_)=>{if(api!=null&&!busy)await Refresh();};timer.Start();
        Closing+=(_,e)=>{if(HasAnyPending&&MessageBox.Show(this,"結果未確認の操作があります。終了してもサーバー側の操作は取り消されません。終了しますか？","未確認の操作",MessageBoxButton.YesNo,MessageBoxImage.Warning)!=MessageBoxResult.Yes){e.Cancel=true;return;}closed=true;timer.Stop();Disconnect(false);};
        UpdateEnabled();
    }
    static SolidColorBrush Brush(string s)=>(SolidColorBrush)new BrushConverter().ConvertFromString(s)!;
    static TextBlock Label(string s)=>new(){Text=s,TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,5,0,7)};
    static TextBlock Heading(string s)=>new(){Text=s,FontSize=20,FontWeight=FontWeights.SemiBold,Margin=new Thickness(0,8,0,12)};
    static StackPanel Panel()=>new(){Margin=new Thickness(20)};
    static void Tab(TabControl tabs,string title,StackPanel panel)=>tabs.Items.Add(new TabItem{Header=title,Padding=new Thickness(15,10,15,10),Content=new ScrollViewer{Foreground=Brush("#17263B"),Content=panel,VerticalScrollBarVisibility=ScrollBarVisibility.Auto}});
    static DataGrid Grid()=>new(){AutoGenerateColumns=false,IsReadOnly=true,CanUserAddRows=false,CanUserDeleteRows=false,SelectionMode=DataGridSelectionMode.Single,HeadersVisibility=DataGridHeadersVisibility.Column,RowHeaderWidth=0,GridLinesVisibility=DataGridGridLinesVisibility.Horizontal,AlternatingRowBackground=Brush("#F5F8FC"),BorderBrush=Brush("#D8E0EA"),ClipboardCopyMode=DataGridClipboardCopyMode.None};
    static void Columns(DataGrid grid,params (string title,string property)[] columns){foreach(var c in columns)grid.Columns.Add(new DataGridTextColumn{Header=c.title,Binding=new Binding(c.property),SortMemberPath=c.property is "Rtt" or "Jitter" or "RttAgeMs"?c.property+"Value":c.property,Width=DataGridLength.Auto});}
    static void Field(StackPanel panel,string title,Control field){panel.Children.Add(Label(title));panel.Children.Add(field);}
    void FileField(StackPanel panel,string title,TextBox field){panel.Children.Add(Label(title));var row=new DockPanel();var browse=new Button{Content="参照",Margin=new Thickness(8,0,0,8)};DockPanel.SetDock(browse,Dock.Right);row.Children.Add(browse);row.Children.Add(field);browse.Click+=(_,_)=>{if(busy||api!=null)return;var dialog=new OpenFileDialog{CheckFileExists=true};if(dialog.ShowDialog(this)==true)field.Text=dialog.FileName;};panel.Children.Add(row);}
    static WrapPanel Row(params UIElement[] elements){var p=new WrapPanel();foreach(var e in elements)p.Children.Add(e);return p;}
    Button Button(string text,Func<Task> action){var b=new Button{Content=text};b.Click+=async(_,_)=>await Guard(action);actions.Add(b);return b;}
    async Task Guard(Func<Task> action){if(busy)return;busy=true;UpdateEnabled();try{await action();}catch(OperationCanceledException){if(!closed)connection.Text="処理をキャンセルしました / 応答の待機時間を超えました。";}catch(Exception e){if(!closed)MessageBox.Show(this,SafeError(e),"処理できません",MessageBoxButton.OK,MessageBoxImage.Warning);}finally{busy=false;UpdateEnabled();}}
    static string SafeError(Exception e)=>e is ArgumentException or IOException ? e.Message : e is HttpRequestException ? "管理APIに接続できません。SSH接続とサーバーの状態を確認してください。" : "応答または入力の形式を確認できません。古い値から操作は行いません。";
    void UpdateEnabled(){connect.IsEnabled=!busy&&api==null;disconnect.IsEnabled=api!=null||busy;foreach(var b in actions){var ready=b.Content?.ToString() switch{"変更を確認して適用"=>stateCurrent&&authenticated&&pending==null&&mapPending==null&&!HasMatchPolicyPending&&replacement==null,"選択したVMを監視" or "自動選択に戻す"=>serversCurrent&&!dirty&&pending==null,"選択した接続をキック" or "選択した試合を中止"=>rosterCurrent&&authenticated&&pending==null&&mapPending==null&&!HasMatchPolicyPending,"編集を破棄 / 実値を読み込み"=>actual!=null&&pending==null,"未確認の結果を手動で解除"=>pending!=null,_=>true};b.IsEnabled=!busy&&api!=null&&ready;}foreach(var input in inputs)input.IsEnabled=!busy&&stateCurrent&&pending==null;host.IsEnabled=key.IsEnabled=known.IsEnabled=manualToken.IsEnabled=!busy&&api==null;password.IsEnabled=!busy&&api==null&&manualToken.IsChecked!=true;token.IsEnabled=!busy&&api==null&&manualToken.IsChecked==true;UpdateMapsEnabled(); UpdateMatchPolicyEnabled();}
    internal static void ValidateAuthenticationInput(bool manual,int passwordLength){if(!manual&&passwordLength==0)throw new ArgumentException("Ubuntu sudoパスワードを入力してください。接続は開始していません。");}
    async Task Connect()
    {
        await Guard(async()=>
        {
            using var enteredPassword=password.SecurePassword;ValidateAuthenticationInput(manualToken.IsChecked==true,enteredPassword.Length);
            var targetHost=host.Text.Trim();var identity=key.Text;var hostsFile=known.Text;
            if(pending!=null&&targetHost!=pendingHost)throw new ArgumentException("結果未確認の操作があるため、同じ接続先へ再接続してください。");
            if(mapPending!=null&&targetHost!=mapPending.Host)throw new ArgumentException("マップ設定の結果が未確認です。同じ接続先に再接続してください。");
            ValidateMatchPolicyTarget(targetHost);
            OwnedSsh.Validate(targetHost,identity,hostsFile);
            lifetime?.Dispose();lifetime=new();var ct=lifetime.Token;
            ssh=new OwnedSsh();string credential="";
            try
            {
                connection.Text="認証中… パスワードは保存しません。";
                if(manualToken.IsChecked==true){credential=token.Password;token.Clear();if(!Json.Hex(credential,64))throw new ArgumentException("管理トークンは小文字16進数64文字です。");}
                else{password.Clear();credential=await ssh.ReadToken(targetHost,identity,hostsFile,enteredPassword,ct);}
                ct.ThrowIfCancellationRequested();connection.Text="SSH転送を確立中…";
                await ssh.StartTunnel(targetHost,identity,hostsFile,ct);
                ct.ThrowIfCancellationRequested();api=new AdminApi(ssh.Port,credential);credential="";
                var check=await api.Request("/v1/overview",ct);ct.ThrowIfCancellationRequested();
                if(!check.Ok)throw new IOException(check.Status is 401 or 403?"管理APIの認証が拒否されました。":"SSH接続済みですが管理APIに接続できません。");
                SetOverview(check.Body);authenticated=true;connection.Text=$"接続済み・API認証済み · {host.Text.Trim()} · ローカル転送 {ssh.Port}";
                await RefreshCore(ct);
            }
            catch{Disconnect(false);throw;}
            finally{credential="";password.Clear();token.Clear();}
        });
    }
    void Disconnect(bool notify)
    {
        DisconnectMaps(); DisconnectMatchPolicy();
        lifetime?.Cancel();api?.Dispose();api=null;ssh?.Dispose();ssh=null;authenticated=false;stateCurrent=rosterCurrent=serversCurrent=false;
        actual=null;draftBase=null;replacement=null;dirty=false;clients.ItemsSource=null;players.ItemsSource=null;matches.ItemsSource=null;servers.ItemsSource=null;chatRows.Clear();FilterChat();cursor="";more=false;
        connection.Text="未接続";stateStatus.Text=monitorStatus.Text=rosterStatus.Text=serverStatus.Text=chatStatus.Text="未接続・表示は無効";
        settingsActual.Text="未接続";overview.Text="未接続";password.Clear();token.Clear();
        if(notify&&HasAnyPending)MessageBox.Show(this,"結果未確認の操作は保持しています。同じ接続先へ再接続すると同じIDで照会します。","切断",MessageBoxButton.OK,MessageBoxImage.Information);
        UpdateEnabled();
    }
    void SetOverview(JsonElement e)=>overview.Text=$"ロビー {e.Number("lobby_clients",1000000)} 人   /   稼働中 {e.Number("active_matches",1000000)} / {e.Number("max_matches",1000000)} 試合";
    async Task Refresh(){if(busy)return;await Guard(async()=>{if(api!=null)await RefreshCore(lifetime!.Token);});}
    async Task RefreshCore(CancellationToken ct)
    {
        if(api==null)return;if(ssh is not {Alive:true}){Disconnect(false);connection.Text="SSH切断・再接続してください。古い値からは操作できません。";return;}
        stateCurrent=rosterCurrent=serversCurrent=false;
        await Section(async()=>{var r=await Get("/v1/overview",ct);SetOverview(r);authenticated=true;lastRead=DateTime.Now;connection.Text=$"API認証済み · {host.Text.Trim()} · 最終更新 {lastRead:HH:mm:ss}";},overview,ct);
        await Section(async()=>{var r=await Get("/v1/servers",ct);var rows=r.Rows("servers",256).Select(ServerRow.Parse).ToArray();servers.ItemsSource=rows;serversCurrent=true;serverStatus.Text="VM一覧を更新しました。電源は最終確認時の状態です。";},serverStatus,ct);
        if(pending!=null)await Lookup(ct);
        await RefreshMaps(ct); await RefreshMatchPolicy(ct);
        await Section(async()=>{var r=await Get("/v1/state",ct,true);var s=State.Parse(r);if(actual!=null&&actual.Instance!=s.Instance){replacement=s;stateCurrent=false;stateStatus.Text="サーバーの起動世代が変わりました。「編集を破棄 / 実値を読み込み」で新しい対象を受け入れてください。";return;}actual=s;stateCurrent=true;stateStatus.Text=$"実値更新 {DateTime.Now:HH:mm:ss} · revision {s.Revision} / network {s.NetworkRevision} / tick {s.Tick}";settingsActual.Text=$"{s.Mode} · UDP {s.Udp} · map {s.Map}\n実値: {s.Settings.Snapshot} tick / {s.Settings.Interpolation} ms / {s.Settings.Correction} / {s.Settings.Rewind} ms / {s.Settings.Warning} ms";if(!dirty)LoadDraft();},stateStatus,ct);
        await Section(async()=>{var r=await Get("/v1/clients",ct,true);if(!stateCurrent||r.Text("instance_id",32)!=actual!.Instance)throw new FormatException();var data=r.Rows("clients",100).Select(x=>ClientRow.Parse(x,addresses.IsChecked==true)).ToArray();if(data.Select(x=>x.Client).Distinct().Count()!=data.Length)throw new FormatException("重複クライアント");var m=r.GetProperty("match");monitorStatus.Text=$"{r.Text("match_id",64)} · {m.Text("phase")} · {data.Length}/{m.Number("capacity",100)}人 · 経過 {m.Number("elapsed_ms")/1000}s · 稼働 {r.Number("server_time_ms")/1000}s · protocol {r.Number("protocol_version",65535)} · 更新 {DateTime.Now:HH:mm:ss}";clients.ItemsSource=data;},monitorStatus,ct);
        await Section(async()=>{var r=await Get("/v1/roster",ct);var people=r.Rows("players",256).Select(PlayerRow.Parse).ToArray();var games=r.Rows("matches",256).Select(MatchRow.Parse).ToArray();var id=r.Text("lobby_instance_id",32);if(!Json.Hex(id,32))throw new FormatException();lobbyInstance=id;players.ItemsSource=people.Where(x=>vm.Length==0||x.VM.Length==0||x.VM==vm).ToArray();matches.ItemsSource=games.Where(x=>vm.Length==0||x.VM==vm).ToArray();rosterCurrent=true;rosterStatus.Text="対象一覧を更新しました。"+(r.TryGetProperty("truncated",out var truncated)&&truncated.GetBoolean()?" 先頭256件のみ表示。":"");},rosterStatus,ct);
        if(autoChat.IsChecked==true&&!more)await LoadChat(true);
        UpdateEnabled();
    }
    async Task<JsonElement> Get(string path,CancellationToken ct,bool target=false)
    {
        var r=await api!.Request(path,ct,null,target?vm:"",target?match:"");ct.ThrowIfCancellationRequested();
        if(!r.Ok){if(r.Status is 401 or 403){authenticated=false;connection.Text="API認証失敗・再接続してください。";}throw new IOException($"HTTP {r.Status}: {r.Summary}");}return r.Body;
    }
    async Task Section(Func<Task> action,TextBlock status,CancellationToken ct)
    {
        ct.ThrowIfCancellationRequested();try{await action();ct.ThrowIfCancellationRequested();}catch(OperationCanceledException)when(!ct.IsCancellationRequested){status.Text="応答待機時間超過 / 古い表示";}catch(Exception e)when(!ct.IsCancellationRequested){status.Text="取得失敗 / 古い表示 · "+SafeError(e);}ct.ThrowIfCancellationRequested();
    }
    Task SelectServer(){if(servers.SelectedItem is not ServerRow row)throw new ArgumentException("VMを選択してください。");return ChangeTarget(row.VM,row.Match);}
    async Task ChangeTarget(string nextVm,string nextMatch)
    {
        if(!serversCurrent)throw new ArgumentException("VM一覧を更新してください。");if(pending!=null)throw new ArgumentException("結果照会中は対象を変更できません。");if(dirty)throw new ArgumentException("設定の編集を適用または破棄してから対象を変更してください。");
        vm=nextVm;match=nextMatch;actual=null;replacement=null;stateCurrent=rosterCurrent=false;clients.ItemsSource=null;players.ItemsSource=null;matches.ItemsSource=null;selection.Text=$"対象VM: {(vm.Length==0?"自動（単一の試合）":vm)} / 試合: {match}";await RefreshCore(lifetime!.Token);
    }
    void LoadDraft(){if(replacement!=null){if(pending!=null)throw new ArgumentException("結果照会中です。結果を確認するか、未確認の結果を手動解除してください。");actual=replacement;replacement=null;stateCurrent=true;}if(actual==null)return;draftBase=actual;loadingDraft=true;try{var s=actual.Settings;var values=new[]{s.Snapshot.ToString(),s.Interpolation.ToString(),s.Correction.ToString(CultureInfo.InvariantCulture),s.Rewind.ToString(),s.Warning.ToString()};for(int i=0;i<5;i++)inputs[i].Text=values[i];dirty=false;}finally{loadingDraft=false;}}
    Settings Draft(){var c=CultureInfo.InvariantCulture;var s=new Settings(int.Parse(inputs[0].Text,c),int.Parse(inputs[1].Text,c),double.Parse(inputs[2].Text,c),int.Parse(inputs[3].Text,c),int.Parse(inputs[4].Text,c));if(!s.Valid)throw new ArgumentException("設定値が表示された範囲に収まっていません。");return s;}
    void RequireReady(bool settings){if(!authenticated||ssh is not {Alive:true}||pending!=null||mapPending!=null||!(settings?stateCurrent:rosterCurrent))throw new ArgumentException("対象の最新状態を取得してから操作してください。結果照会中は新しい操作を送信できません。");}
    async Task ApplySettings()
    {
        RequireReady(true);var desired=Draft();var s=draftBase ?? throw new ArgumentException("実値を読み込んでください。");if(s.Instance!=actual!.Instance)throw new ArgumentException("サーバーの起動世代が変わりました。古い編集を破棄し、実値を読み込み直してください。");
        if(s.Revision!=actual.Revision)throw new ArgumentException("編集中に実値のrevisionが変わりました。編集を破棄して実値を読み込み直してください。変更は送信していません。");
        if(MessageBox.Show(this,$"VM: {vm} / 試合: {match}\nrevision: {s.Revision}\n間隔 {desired.Snapshot} / 補間 {desired.Interpolation} / 補正 {desired.Correction} / 巻戻 {desired.Rewind} / 許容 {desired.Warning}\n\nこの設定を適用しますか？","ネットワーク設定を適用",MessageBoxButton.YesNo,MessageBoxImage.Question)!=MessageBoxResult.Yes)return;

        var id=Guid.NewGuid().ToString("N");pending=new(id,true,vm,match,s.Instance);pendingHost=host.Text.Trim();stateCurrent=false;
        await Post("/v1/settings",new{request_id=id,instance_id=s.Instance,expected_revision=s.Revision,settings=desired.Payload});
    }
    async Task Operate(bool cancel)
    {
        RequireReady(false);if(Encoding.UTF8.GetByteCount(reason.Text)>256)throw new ArgumentException("理由はUTF-8で256バイト以下にしてください。");
        var p=players.SelectedItem as PlayerRow;var m=matches.SelectedItem as MatchRow;
        if(cancel?m==null:p==null)throw new ArgumentException("操作対象を選択してください。");
        var targetVm=cancel?m!.VM:p!.VM;var targetMatch=cancel?m!.Match:p!.Match;var player=cancel?"":p!.Player;
        var desc=cancel?$"VM: {targetVm}\n試合: {targetMatch}\n人数: {m!.Players}\n試合を中止し、参加者をロビーへ戻します。":$"VM: {targetVm}\n試合: {targetMatch}\nPlayer: {player} / {p!.Name}\nこの接続を切断します。BANではありません。";
        if(MessageBox.Show(this,desc+"\n理由: "+reason.Text+"\n\n実行しますか？","管理操作の確認",MessageBoxButton.YesNo,MessageBoxImage.Warning)!=MessageBoxResult.Yes)return;
        var id=Guid.NewGuid().ToString("N");pending=new(id,false,targetVm,targetMatch);pendingHost=host.Text.Trim();rosterCurrent=false;
        await Post(cancel?"/v1/match/cancel":"/v1/kick",new{request_id=id,lobby_instance_id=lobbyInstance,vm_id=targetVm,match_id=targetMatch,player_id=player,reason=reason.Text});
    }
    async Task AbandonPending(){if(pending==null)return;if(MessageBox.Show(this,"結果は不明のままです。サーバー側の処理は取り消せません。自動再送せず照会を解除し、実値を再取得しますか？","結果未確認",MessageBoxButton.YesNo,MessageBoxImage.Warning)!=MessageBoxResult.Yes)return;pending=null;dirty=false;operationStatus.Text="未確認の結果を手動解除しました。操作は再送していません。";await RefreshCore(lifetime!.Token);}
    async Task Post(string path,object body)
    {
        var p=pending!;operationStatus.Text=$"送信中 / ID: {p.ID}";
        try{var r=await api!.Request(path,lifetime!.Token,body,p.Settings?p.VM:"",p.Settings?p.Match:"");lifetime.Token.ThrowIfCancellationRequested();Resolve(r,true);}
        catch(Exception){operationStatus.Text=$"結果未確認・再送せず照会します / ID: {p.ID}";}
    }
    async Task Lookup(CancellationToken ct)
    {
        var p=pending!;try{var r=await api!.Request((p.Settings?"/v1/requests/":"/v1/operations/")+p.ID,ct,null,p.Settings?p.VM:"",p.Settings?p.Match:"");ct.ThrowIfCancellationRequested();Resolve(r,false);}catch(Exception)when(!ct.IsCancellationRequested){operationStatus.Text=$"結果未確認・同じIDで照会中: {p.ID}";}
    }
    void Resolve(ApiReply r,bool posted)
    {
        var p=pending!;
        if(p.IsTerminal(r)){operationStatus.Text=$"操作結果: {r.Summary} / ID: {p.ID}"+(r.Body.TryGetProperty("status",out var status)&&status.GetString()=="failed"?"（一部処理済みの可能性があります。再実行せず状態を確認してください。）":"");pending=null;if(p.Settings&&r.Ok){dirty=false;}return;}
        if(posted&&!r.Body.TryGetProperty("request_id",out _)&&(r.Status is >=400 and <500||(!p.Settings&&r.Status==503))){operationStatus.Text="受付前に拒否: "+r.Summary;pending=null;return;}
        operationStatus.Text=$"結果照会中: {r.Summary} / ID: {p.ID}（再送しません）";
    }
    async Task LoadChat(bool append)
    {
        if(api==null)return;var ct=lifetime!.Token;
        await Section(async()=>{var r=await Get("/v1/chat?limit=32&after="+(append?cursor:""),ct);var page=ChatPage.Parse(r);var combined=(append?chatRows:[]).Concat(page.Rows).DistinctBy(x=>x.ID).TakeLast(200).ToList();chatRows=combined;cursor=page.Cursor;more=page.More;FilterChat();chatStatus.Text=$"{(more?"次のページがあります":"最新位置")} · 表示 {chatRows.Count}/200件 · 保存量 {page.Bytes/(double)page.Maximum:P1}"+(page.Bytes>=page.Maximum*.9?" · 容量警告: 保存停止が近いため運用者の退避が必要です。":"");},chatStatus,ct);
    }
    void FilterChat(){var f=filter.Text;chats.ItemsSource=chatRows.Where(x=>x.Name.Contains(f,StringComparison.OrdinalIgnoreCase)||x.Player.Contains(f,StringComparison.OrdinalIgnoreCase)).ToArray();}
    internal static void UiSelfTest()
    {
        static void Assert(bool b,string message){if(!b)throw new Exception(message);}
        var w=new MainWindow();
        try
        {
            Assert(w.host.Text==LanHost&&w.key.Text==LaunchOptions.DefaultKey(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),File.Exists),"LAN and existing identity defaults");
            var authPanel=(StackPanel)((ScrollViewer)((TabItem)((DockPanel)w.Content).Children.OfType<TabControl>().Single().Items[0]).Content).Content;
            var presets=authPanel.Children.OfType<WrapPanel>().SelectMany(p=>p.Children.OfType<Button>()).Where(b=>b.Content?.ToString() is "自宅内 / LAN" or "自宅外 / WAN").ToArray();
            Assert(presets.Length==2,"LAN/WAN presets");
            presets[1].RaiseEvent(new RoutedEventArgs(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));Assert(w.host.Text==WanHost&&w.api==null&&w.ssh==null,"WAN choice does not connect");
            presets[0].RaiseEvent(new RoutedEventArgs(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));Assert(w.host.Text==LanHost,"LAN choice");
            w.busy=true;w.UpdateEnabled();Assert(presets.All(b=>!b.IsEnabled),"presets disabled while connecting");w.busy=false;w.UpdateEnabled();
            Assert(w.connect.IsEnabled&&!w.disconnect.IsEnabled&&w.actions.All(b=>!b.IsEnabled),"initial UI state");
            var tabs=((DockPanel)w.Content).Children.OfType<TabControl>().Single();foreach(TabItem tab in tabs.Items){var content=(ScrollViewer)tab.Content;Assert(((SolidColorBrush)content.Foreground).Color==Color.FromRgb(0x17,0x26,0x3B),"tab header white must not inherit into content");}
            w.password.Password="synthetic";w.manualToken.IsChecked=true;
            Assert(w.password.Password.Length==0&&!w.password.IsEnabled&&w.token.IsEnabled,"auth mode clears password");
            w.token.Password="synthetic";w.manualToken.IsChecked=false;Assert(w.token.Password.Length==0,"auth mode clears token");
            var settings=new Settings(3,100,2.5,250,100);
            w.actual=new State(new string('a',32),1,1,1,settings,0,"standalone","127.0.0.1:1",new string('a',16));w.LoadDraft();w.inputs[0].Text="6";
            w.actual=w.actual with{Revision=2,Settings=settings with{Snapshot=5}};
            Assert(w.dirty&&w.draftBase!.Revision==1&&w.Draft().Snapshot==6,"dirty draft preserves original revision");
            w.LoadDraft();Assert(!w.dirty&&w.draftBase!.Revision==2&&w.Draft().Snapshot==5,"explicit reload accepts current state");
            w.busy=true;w.UpdateEnabled();Assert(!w.connect.IsEnabled&&w.disconnect.IsEnabled,"connect cancellation available");
            w.Disconnect(false);w.busy=false;w.UpdateEnabled();Assert(w.connect.IsEnabled&&w.actual==null&&!w.dirty,"disconnect resets state");
            for(int i=0;i<3;i++){w.manualToken.IsChecked=true;w.manualToken.IsChecked=false;w.Disconnect(false);}Assert(w.token.Password.Length==0&&w.password.Password.Length==0,"repeated auth/cancel remains clean");
        }
        finally{w.Close();}
        var custom=new MainWindow(new LaunchOptions("test@example.com","custom-key","custom-known"));
        try{Assert(custom.host.Text=="test@example.com"&&custom.key.Text=="custom-key"&&custom.known.Text=="custom-known","explicit launch values override defaults");}
        finally{custom.Close();}
    }}
