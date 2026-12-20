'use strict';
let captureSelected='';
const capturePhases={starting:'開始確認中',running:'計測中',saved:'保存済み',interrupted:'中断・部分記録'};
async function refreshCaptures() {
  try {
    const data=await api('/api/captures');
    if(!state.session)return;
    clearChildren($('capture-list'));
    $('capture-status').textContent=`保存枠 ${data.captures.length} / 32 · ${new Date().toLocaleTimeString('ja-JP')} に取得。中断の記録は最終取得時点の部分データです。`;
    for(const rec of data.captures) {
      const div=document.createElement('article');div.className='run';
      const p=document.createElement('p');p.textContent=`${capturePhases[rec.collection_status] || rec.collection_status} · ${matchLabel(rec)}`;div.append(p);
      small(div,`ID ${rec.capture_id} · 上限 ${rec.duration_seconds} 秒 / ${rec.max_events} 件${rec.collection_error?' · '+rec.collection_error:''}`);
      small(div,`UDP 受信 ${rec.rx?.udp_bytes ?? '—'} B / ${rec.rx?.packets ?? '—'} packets · 送信 ${rec.tx?.udp_bytes ?? '—'} B / ${rec.tx?.packets ?? '—'} packets`);
      small(div,`IP/UDP 推定 受信 ${rec.rx?.ip_udp_estimated_bytes ?? '—'} B / 送信 ${rec.tx?.ip_udp_estimated_bytes ?? '—'} B · 送信エラー ${rec.send_errors ?? 0} · 省略した情報 ${rec.dropped_events ?? 0} 件`);
      const actions=document.createElement('div');actions.className='actions';
      const view=document.createElement('button');view.textContent='種類・パケット情報';view.addEventListener('click',()=>loadCapture(rec.capture_id));actions.append(view);
      if(['starting','running'].includes(rec.collection_status)) {
        const stop=document.createElement('button');stop.textContent='計測を停止して保存';stop.disabled=state.session.role!=='operator';
        stop.addEventListener('click',async()=>{stop.disabled=true;try{await api('/api/captures/stop',{capture_id:rec.capture_id});await refreshCaptures();}catch(e){error(`停止状態を再取得してください: ${e.message}`);}});actions.append(stop);
      }
      if(rec.downloadable)for(const format of ['json','csv']) {
        const link=document.createElement('a');link.className='download';link.href=`/api/captures/${rec.capture_id}/download/${format}`;link.download=`traffic-${rec.capture_id}.${format}`;link.textContent=`${format.toUpperCase()} 保存`;actions.append(link);
      }
      div.append(actions);$('capture-list').append(div);
    }
    if(captureSelected)await loadCapture(captureSelected);
  } catch(e) {$('capture-status').textContent=`計測一覧を取得できません（表示は古い可能性があります）: ${e.message}`;}
}
async function loadCapture(captureID) {
  try {
    const rec=await api(`/api/captures/${captureID}`);captureSelected=captureID;
    $('capture-detail').hidden=false;$('capture-detail-meta').textContent=`${captureID} · ${capturePhases[rec.collection_status]} · ${rec.report?.elapsed_ms ?? 0} ms · ${rec.report?.reason || rec.collection_error || '取得待ち'} · 開始 ${rec.report?.started_at || '—'}`;
    clearChildren($('capture-types'));clearChildren($('capture-packets'));
    for(const item of rec.report?.by_type || []) {const tr=document.createElement('tr');cell(tr,item.direction);cell(tr,item.type===256?'不明 / 短いデータ':item.type);cell(tr,item.packets);cell(tr,item.udp_bytes);$('capture-types').append(tr);}
    for(const item of rec.report?.events || []) {const tr=document.createElement('tr');cell(tr,item.at_ms);cell(tr,`${item.direction} / ${item.type}`);cell(tr,item.bytes);cell(tr,`${item.valid_header?'形式一致':'形式不正'} / ${item.reliable_ack}`);cell(tr,item.outcome);$('capture-packets').append(tr);}
  } catch(e) {error(e.message);}
}
$('capture-form').addEventListener('submit',async e=>{
  e.preventDefault();const row=target();if(!row)return;
  const duration_seconds=Number($('capture-seconds').value),max_events=Number($('capture-events').value);
  if(!confirm(`${matchLabel(row)}\n最大 ${duration_seconds} 秒・先頭 ${max_events} 件の通信情報を計測しますか？\n本文や IP は保存しません。`))return;
  await mutate('captures',{capture_id:id(),vm_id:row.vm_id,match_id:row.match_id,duration_seconds,max_events},'通信計測の開始',row);
});
$('refresh-captures').addEventListener('click',refreshCaptures);
window.addEventListener('hk-logout',()=>{captureSelected='';$('capture-list').replaceChildren();$('capture-detail').hidden=true;});
