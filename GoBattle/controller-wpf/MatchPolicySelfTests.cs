using System.Text.Json;
namespace GoBattleControl;
internal sealed partial class MainWindow
{
 internal static void MatchPolicyUiSelfTest() {
  var w=new MainWindow();
  void Check(bool b,string s){if(!b)throw new Exception("Match policy: "+s);}
  JsonElement Parse(string s)=>MapSelfTests.Parse(s);
  try {
   var state=new MatchPolicyState(new string('a',32),1,new(100,2,60,30,10));
   w.AcceptMatchPolicy(state);w.matchPolicyInputs[0].Text="50";w.AcceptMatchPolicy(state with {Revision=2});
   Check(w.matchPolicyDirty&&w.matchPolicyBase!.Revision==1&&w.MatchPolicyDraft().Capacity==50,"poll retains draft/base");
   w.LoadMatchPolicyDraft();Check(!w.matchPolicyDirty&&w.matchPolicyBase!.Revision==2&&w.MatchPolicyDraft().Capacity==100,"explicit reload");
   w.matchPolicyRequestID=new string('b',32);w.matchPolicyRequestInstance=state.Instance;w.matchPolicyRequestHost="user@original";
   w.ResolveMatchPolicy(new(404,Parse("{\"error\":\"unknown\"}")),false);Check(w.HasMatchPolicyPending,"lookup404");
   w.ResolveMatchPolicy(new(503,Parse("{\"error\":\"uncertain\"}")),true);Check(w.HasMatchPolicyPending&&w.HasAnyPending,"503 and exit warning predicate");
   w.Disconnect(false);Check(w.HasMatchPolicyPending&&!w.matchPolicyCurrent&&w.matchPolicyBase==null,"disconnect keeps uncertainty");
   bool rejected=false;try{w.ValidateMatchPolicyTarget("user@other");}catch(ArgumentException){rejected=true;}Check(rejected,"different host rejected");w.ValidateMatchPolicyTarget("user@original");
   string result=JsonSerializer.Serialize(new{request_id=w.matchPolicyRequestID,status="applied",state=new{instance_id=new string('f',32),revision=2,policy=state.Policy.Payload}});
   w.ResolveMatchPolicy(new(200,Parse(result)),false);Check(w.HasMatchPolicyPending,"wrong instance rejected");
   result=JsonSerializer.Serialize(new{request_id=new string('c',32),status="applied",state=new{instance_id=state.Instance,revision=2,policy=state.Policy.Payload}});
   w.ResolveMatchPolicy(new(200,Parse(result)),false);Check(w.HasMatchPolicyPending,"wrong ID rejected");
   w.ResolveMatchPolicy(new(409,Parse("{\"error\":\"conflict\"}")),true);Check(!w.HasMatchPolicyPending,"direct rejection clears");
  } finally {w.matchPolicyRequestID=null;w.Close();}
 }
}
