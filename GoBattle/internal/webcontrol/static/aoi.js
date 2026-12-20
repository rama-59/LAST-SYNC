'use strict';

// 保存前の入力と、ロビーが採用した保存値を分けて表示する。
const defaultAoi = {nearEnter:60, nearExit:70, farEnter:-1, farExit:-1, coneEnterDeg:120, coneExitDeg:150, lingerTicks:120, maxOthers:32};
const aoiForm = $('aoi-form');
let aoiLoading = false;

function readAoi() {
  return Object.fromEntries(Object.keys(defaultAoi).map(k => [k, aoiForm.elements[k].valueAsNumber]));
}

function aoiError(v) {
  if (Object.values(v).some(n => !Number.isFinite(n))) return '8 項目すべてに数値を入力してください。';
  const unlimited = v.farEnter === -1 && v.farExit === -1;
  if (Math.min(v.nearEnter,v.nearExit)<0 || (!unlimited && Math.min(v.farEnter,v.farExit)<0)) return '距離は0以上、前方無制限は追加・退出ともに -1 を指定してください。';
  if (v.nearEnter>v.nearExit || v.farEnter>v.farExit) return '退出距離は対応する追加距離以上にしてください。';
  if (!unlimited && (v.nearEnter>v.farEnter || v.nearExit>v.farExit)) return '扇形の距離は対応する円形の半径以上にしてください。';
  if (!(v.coneEnterDeg===0 && v.coneExitDeg===0) && !(0<v.coneEnterDeg && v.coneEnterDeg<=v.coneExitDeg && v.coneExitDeg<=360)) return '角度は 0 < 追加角 ≤ 退出角 ≤ 360° にしてください。円形のみの場合は両方 0° です。';
  if (!Number.isInteger(v.lingerTicks) || v.lingerTicks<0 || v.lingerTicks>4294967295) return '保持時間は 0〜4294967295 の整数 tick です。';
  if (!Number.isInteger(v.maxOthers) || v.maxOthers<1 || v.maxOthers>32) return '人数は 1〜32 の整数です。';
  return '';
}

// 円と扇形を合成した外周を上から描く。距離の縮尺は退出半径に合わせる。
function drawAoi() {
  const options=readAoi(), yaw=Number($('aoi-yaw').value), invalid=aoiError(options);
  $('aoi-yaw-value').textContent=yaw+'°';
  $('aoi-validation').textContent=state.aoi ? invalid : '';
  const canvas=$('aoi-diagram'), c=canvas.getContext('2d');
  if (!c) return;
  const size=canvas.width, mid=size/2, edge=mid-32;
  c.clearRect(0,0,size,size);
  if (invalid) { $('aoi-preview-meta').textContent=''; return; }
  const unlimited=options.coneExitDeg>0 && options.farExit===-1;
  const max=Math.max(1,unlimited ? options.nearExit*2 : options.coneExitDeg ? options.farExit : options.nearExit);
  const angle=(yaw-90)*Math.PI/180;
  c.save(); c.translate(mid,mid);
  c.lineWidth=1; c.strokeStyle='#d1dde3';
  c.beginPath(); c.moveTo(-edge,0); c.lineTo(edge,0); c.moveTo(0,-edge); c.lineTo(0,edge); c.stroke();
  function outline(near,far,deg,enter) {
    const r=near/max*edge, f=far/max*edge, half=deg*Math.PI/360;
    c.beginPath();
    if (!deg || r===f || deg===360) {
      c.arc(0,0,deg===360 ? f : r,0,2*Math.PI);
    } else {
      c.arc(0,0,f,angle-half,angle+half);
      c.arc(0,0,r,angle+half,angle-half+2*Math.PI);
      c.closePath();
    }
    c.fillStyle=enter?'rgba(0,109,119,.20)':'rgba(77,105,150,.10)';
    c.fill(); c.strokeStyle=enter?'#006d77':'#49658d'; c.lineWidth=2.5; c.setLineDash(enter?[]:[6,6]); c.stroke();
  }
  outline(options.nearExit,unlimited?max:options.farExit,options.coneExitDeg,false);
  outline(options.nearEnter,unlimited?max:options.farEnter,options.coneEnterDeg,true);
  c.setLineDash([]); c.fillStyle='#162e43'; c.font='14px system-ui'; c.textAlign='center';
  c.fillText('+Z',0,-edge-6); c.fillText('+X',edge+12,5);
  c.rotate(angle); c.beginPath(); c.moveTo(12,0); c.lineTo(-6,-6); c.lineTo(-6,6); c.closePath(); c.fill(); c.restore();
  const circular=!options.coneEnterDeg || (options.farEnter===options.nearEnter && options.farExit===options.nearExit);
  $('aoi-preview-meta').textContent='範囲外保持 '+(circular?0:options.lingerTicks/60).toLocaleString('ja-JP',{maximumFractionDigits:3})+' 秒 ／ 最大 '+options.maxOthers+' 人';
  if (unlimited) $('aoi-preview-meta').textContent+=' ／ 前方は図の外まで距離無制限';
  canvas.setAttribute('aria-label','視線 '+yaw+' 度。追加半径 '+options.nearEnter+' m、前方 '+(unlimited?'無制限':(options.coneEnterDeg?options.farEnter:options.nearEnter)+' m')+'、開き角 '+options.coneEnterDeg+' 度。');
}

// 画面が表示している revision を編集の基準にする。別の通信設定の更新はここで上書きしない。
function showAoi(data) {
  state.aoi=data; state.dirty.delete('aoi');
  fillForm(aoiForm,data.aoi||defaultAoi);
  $('aoi-meta').textContent=data.aoi ? '保存済み revision '+data.revision+' ／ 新しく予約する試合に適用' : 'AOI 未保存 ／ 入力欄は GoBattle の既定値';
  renderPermissions(); drawAoi();
}
async function loadAoi() {
  if (state.pending || aoiLoading) return;
  if (state.dirty.has('aoi') && !confirm('入力中の AOI を破棄して保存値を読み込みますか？')) return;
  const session=state.session;
  aoiLoading=true; state.aoi=null; renderPermissions();
  try {
    const data=await api('/api/network-policy');
    if (session===state.session) { showAoi(data); error(''); }
  } catch(e) { if(session===state.session) $('aoi-meta').textContent='取得失敗 ／ '+e.message; }
  finally { aoiLoading=false; }
}
$('load-aoi').addEventListener('click',loadAoi);
document.querySelector('[data-tab="nextnetwork"]').addEventListener('click',()=>{if(!state.aoi)loadAoi();});
window.addEventListener('hk-logout',()=>{state.aoi=null; state.dirty.delete('aoi'); aoiForm.reset(); $('aoi-meta').textContent='未取得'; drawAoi();});
// 直接リンクはログイン後も該当する編集欄を開く。
function openAoiLink() {
  if (!state.session || location.hash !== '#aoi') return;
  document.querySelector('[data-tab="nextnetwork"]').click();
  $('aoi-heading').scrollIntoView({block:'start'});
}
window.addEventListener('hashchange',openAoiLink);
window.addEventListener('hk-session',()=>{
  if(location.hash==='#aoi')openAoiLink();
  else if(!$('nextnetwork').hidden && !state.aoi)loadAoi();
});
aoiForm.addEventListener('input',()=>{markDirty('aoi');drawAoi();});
$('aoi-yaw').addEventListener('input',drawAoi);
aoiForm.addEventListener('submit',async e=>{
  e.preventDefault();
  if(!state.aoi || state.session?.role!=='operator' || state.pending) return;
  const aoi=readAoi(), invalid=aoiError(aoi);
  if(invalid){$('aoi-validation').textContent=invalid;return;}
  if(!confirm('新しく予約する試合にこの AOI を使いますか？\n円形 '+aoi.nearEnter+' / '+aoi.nearExit+' m、前方 '+(!aoi.coneEnterDeg?'扇形なし':aoi.farEnter===-1?'距離無制限':aoi.farEnter+' / '+aoi.farExit+' m')+'\n開き角 '+aoi.coneEnterDeg+' / '+aoi.coneExitDeg+'°、保持 '+aoi.lingerTicks+' tick、上限 '+aoi.maxOthers+' 人'))return;
  await mutate('network-policy',{request_id:id(),instance_id:state.aoi.instance_id,expected_revision:state.aoi.revision,aoi},'次試合の AOI');
});
