using System.Globalization;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
namespace GoBattleControl;

internal record MatchPolicy(int Capacity, int Threshold, int WaitSeconds, int ExtensionSeconds, int LoadSeconds)
{
 public bool Valid => Capacity is >=1 and <=100 && Threshold >=1 && Threshold <= Capacity && WaitSeconds is >=1 and <=3600 && ExtensionSeconds is >=0 and <=3600 && LoadSeconds >=0 && LoadSeconds <=WaitSeconds;
 public object Payload => new { capacity=Capacity, threshold=Threshold, wait_seconds=WaitSeconds, extension_seconds=ExtensionSeconds, load_seconds=LoadSeconds };
 public static MatchPolicy Parse(JsonElement e) {
  var p=new MatchPolicy((int)e.Number("capacity",100),(int)e.Number("threshold",100),(int)e.Number("wait_seconds",3600),(int)e.Number("extension_seconds",3600),(int)e.Number("load_seconds",3600));
  if(!p.Valid) throw new FormatException("Invalid match policy"); return p;
 }
}
internal record MatchPolicyState(string Instance, long Revision, MatchPolicy Policy)
{
 public static MatchPolicyState Parse(JsonElement e) {
  var s=new MatchPolicyState(e.Text("instance_id",32),e.Number("revision"),MatchPolicy.Parse(e.GetProperty("policy")));
  if(!Json.Hex(s.Instance,32)||s.Revision<1)throw new FormatException("Invalid match policy revision");return s;
 }
}
internal sealed partial class MainWindow
{
 readonly TextBlock matchPolicyStatus=Label("Not loaded"),matchPolicyOperation=Label("No pending operation");
 readonly TextBox[] matchPolicyInputs=Enumerable.Range(0,5).Select(_=>new TextBox { Width=160,HorizontalAlignment=HorizontalAlignment.Left }).ToArray();
 MatchPolicyState? matchPolicyActual,matchPolicyBase;
 string? matchPolicyRequestID,matchPolicyRequestInstance,matchPolicyRequestHost;
 bool matchPolicyDirty,matchPolicyLoading,matchPolicyCurrent;
 Button? matchPolicyApply,matchPolicyReload,matchPolicyAbandon;
 void BuildMatchPolicyTab(TabControl tabs) {
  var panel=Panel();Tab(tabs,"次回試合の人数・待機",panel);
  panel.Children.Add(Heading("次回作成する試合の設定"));
  panel.Children.Add(Label("ホスト全体に保存します。既に予約・進行中の試合には反映しません。最大100人は接続上限で、性能保証ではありません。"));
  panel.Children.Add(matchPolicyStatus);panel.Children.Add(matchPolicyOperation);
  var labels=new[]{"参加上限 (1..100人)","開始に必要な人数 (1..参加上限)","基本待機 (1..3600秒)","延長待機 (0..3600秒)","ロード猶予 (0..基本待機秒)"};
  for(int i=0;i<labels.Length;i++){Field(panel,labels[i],matchPolicyInputs[i]);matchPolicyInputs[i].TextChanged+=(_,_)=>{if(!matchPolicyLoading)matchPolicyDirty=true;UpdateEnabled();};}
  matchPolicyApply=Button("人数・待機設定を確認して適用",ApplyMatchPolicy);
  matchPolicyReload=Button("人数・待機の編集を破棄",()=>{LoadMatchPolicyDraft();return Task.CompletedTask;});
  matchPolicyAbandon=Button("人数設定の未確認結果を手動解除",async()=>{
   if(MessageBox.Show(this,"結果は不明のままです。追跡を解除して実値を再取得しますか？","未確認結果",MessageBoxButton.YesNo)!=MessageBoxResult.Yes)return;
   matchPolicyRequestID=null;matchPolicyDirty=false;await RefreshMatchPolicy(lifetime!.Token);
  });panel.Children.Add(Row(matchPolicyApply,matchPolicyReload,matchPolicyAbandon));
 }
 bool HasMatchPolicyPending => matchPolicyRequestID != null;
 bool HasAnyPending => pending!=null || mapPending!=null || HasMatchPolicyPending;
 void ValidateMatchPolicyTarget(string target) { if(HasMatchPolicyPending && target!=matchPolicyRequestHost) throw new ArgumentException("人数設定の結果が未確認です。同じ接続先へ再接続してください。"); }
 MatchPolicy MatchPolicyDraft() {
  var n=matchPolicyInputs.Select(x=>int.TryParse(x.Text,NumberStyles.None,CultureInfo.InvariantCulture,out var v)?v:-1).ToArray();
  return new(n[0],n[1],n[2],n[3],n[4]);
 }
 void UpdateMatchPolicyEnabled() {
  bool free=!busy&&api!=null&&authenticated&&pending==null&&mapPending==null&&!HasMatchPolicyPending;
  if(matchPolicyApply!=null)matchPolicyApply.IsEnabled=free&&matchPolicyCurrent&&matchPolicyDirty&&MatchPolicyDraft().Valid;
  if(matchPolicyReload!=null)matchPolicyReload.IsEnabled=free&&matchPolicyCurrent;
  if(matchPolicyAbandon!=null)matchPolicyAbandon.IsEnabled=!busy&&api!=null&&HasMatchPolicyPending;
  foreach(var input in matchPolicyInputs)input.IsEnabled=free&&matchPolicyCurrent;
 }
 void LoadMatchPolicyDraft() {
  if(matchPolicyActual==null||HasMatchPolicyPending)return;
  matchPolicyBase=matchPolicyActual;var p=matchPolicyActual.Policy;
  var n=new[]{p.Capacity,p.Threshold,p.WaitSeconds,p.ExtensionSeconds,p.LoadSeconds};
  matchPolicyLoading=true;try{for(int i=0;i<n.Length;i++)matchPolicyInputs[i].Text=n[i].ToString(CultureInfo.InvariantCulture);matchPolicyDirty=false;}finally{matchPolicyLoading=false;}
  UpdateEnabled();
 }
 void DisconnectMatchPolicy(){matchPolicyCurrent=false;matchPolicyActual=matchPolicyBase=null;matchPolicyDirty=false;matchPolicyStatus.Text="未接続";}
 void AcceptMatchPolicy(MatchPolicyState s){matchPolicyActual=s;matchPolicyCurrent=true;matchPolicyStatus.Text=$"実値: 上限{s.Policy.Capacity}人 / 開始{s.Policy.Threshold}人 / 待機{s.Policy.WaitSeconds}秒 / 延長{s.Policy.ExtensionSeconds}秒 / 猶予{s.Policy.LoadSeconds}秒 / revision {s.Revision}";if(!matchPolicyDirty&&!HasMatchPolicyPending)LoadMatchPolicyDraft();}
 async Task RefreshMatchPolicy(CancellationToken ct){
  matchPolicyCurrent=false;
  if(HasMatchPolicyPending){try{var reply=await api!.Request("/v1/match-policy-requests/"+matchPolicyRequestID,ct);ct.ThrowIfCancellationRequested();ResolveMatchPolicy(reply,false);}catch(Exception)when(!ct.IsCancellationRequested){matchPolicyOperation.Text="結果未確認。同じIDで照会します。再送しません。";}}
  await Section(async()=>{var r=await api!.Request("/v1/match-policy",ct);ct.ThrowIfCancellationRequested();if(r.Status is 404 or 503){matchPolicyStatus.Text="人数設定APIが未設定、または利用できません。";return;}if(r.Status is 401 or 403)authenticated=false;if(!r.Ok)throw new System.IO.IOException($"HTTP {r.Status}: {r.Summary}");AcceptMatchPolicy(MatchPolicyState.Parse(r.Body));},matchPolicyStatus,ct);
 }
 async Task ApplyMatchPolicy(){
  if(!authenticated||ssh is not {Alive:true}||!matchPolicyCurrent||pending!=null||mapPending!=null||HasMatchPolicyPending)throw new ArgumentException("最新の設定を取得し、未確認の結果を解決してください。");
  var original=matchPolicyBase;var desired=MatchPolicyDraft();
  if(original==null||matchPolicyActual==null||original.Instance!=matchPolicyActual.Instance||original.Revision!=matchPolicyActual.Revision||!desired.Valid)throw new ArgumentException("設定が変更されたか、値が範囲外です。編集を破棄して再読込してください。");
  if(MessageBox.Show(this,$"ホスト: {host.Text.Trim()}\n新規試合のみ: 上限{desired.Capacity}人 / 開始{desired.Threshold}人\n待機{desired.WaitSeconds}秒 / 延長{desired.ExtensionSeconds}秒 / 猶予{desired.LoadSeconds}秒\nrevision {original.Revision}\n保存して適用しますか？","人数設定の確認",MessageBoxButton.YesNo,MessageBoxImage.Question)!=MessageBoxResult.Yes)return;
  matchPolicyRequestID=Guid.NewGuid().ToString("N");matchPolicyRequestInstance=original.Instance;matchPolicyRequestHost=host.Text.Trim();matchPolicyCurrent=false;
  try{var r=await api!.Request("/v1/match-policy",lifetime!.Token,new{request_id=matchPolicyRequestID,instance_id=original.Instance,expected_revision=original.Revision,policy=desired.Payload});lifetime.Token.ThrowIfCancellationRequested();ResolveMatchPolicy(r,true);}
  catch(Exception){matchPolicyOperation.Text="結果未確認。同じIDで照会します。再送しません。";}
 }
 void ResolveMatchPolicy(ApiReply r,bool posted){
  if(!HasMatchPolicyPending)return;
  if(r.Ok&&r.Body.TryGetProperty("request_id",out var id)&&id.GetString()==matchPolicyRequestID&&r.Body.TryGetProperty("status",out var status)&&status.GetString() is "applied" or "unchanged"){
   var state=MatchPolicyState.Parse(r.Body.GetProperty("state"));if(state.Instance!=matchPolicyRequestInstance)return;
   matchPolicyRequestID=null;matchPolicyDirty=false;matchPolicyOperation.Text="保存しました。次回作成する試合から適用します。";AcceptMatchPolicy(state);return;
  }
  if(posted&&r.Status is 400 or 409&&r.Body.TryGetProperty("error",out _)){matchPolicyRequestID=null;matchPolicyOperation.Text="適用前に拒否: "+r.Summary;return;}
  matchPolicyOperation.Text="結果未確認: "+r.Summary+" / ID: "+matchPolicyRequestID;
 }
}
