'use strict';

(() => {
  const time = ms => new Date(ms).toLocaleTimeString('ja-JP', {hour12:false});
  const percent = n => n == null ? '未計測' : n.toFixed(1) + '%';
  const memory = n => n == null ? '未計測' : (n / 1048576).toFixed(1) + ' MiB';
  const mode = row => row.mode === 5 ? 'バトロワ' : row.mode > 0 ? row.mode + 'v' + row.mode : fleetRoleLabel(row.role);
  const create = (tag,text) => { const node=document.createElement(tag); node.textContent=text; return node; };
  const cards = new Map();
  let data, selectedTime, loading = false, generation = 0;

  function groupSlots(slots) {
    const groups=new Map();
    for (const slot of slots) {
      if (!groups.has(slot.vm)) groups.set(slot.vm,[]);
      groups.get(slot.vm).push(slot);
    }
    return groups;
  }

  function vmCard(name) {
    const node=create('article','');
    node.className='fleet-vm';
    const heading=create('h3',name), guest=create('p',''), list=create('ul','');
    const form=create('form',''), label=create('label','同時試合の上限 ');
    const input=document.createElement('input');
    input.type='number'; input.step='1'; input.min='0'; input.required=true;
    const save=create('button','上限を保存'); save.type='submit';
    label.append(input); form.append(label,save); node.append(heading,guest,list,form);
    const view={node,heading,guest,list,form,input,save,limit:null,editing:false,submitting:false};
    input.addEventListener('input',()=>{view.editing=true;});
    form.addEventListener('submit',async e=>{
      e.preventDefault();
      if (view.submitting || state.session?.role!=='operator' || !form.reportValidity()) return;
      const limit=input.valueAsNumber;
      view.submitting=true; input.disabled=true; save.disabled=true;
      try {
        await api('/api/fleet/limit',{vm:name,limit,expected_limit:view.limit});
        error('');
      } catch (e) { error('上限の保存結果を再取得します。'+e.message); }
      finally {
        view.submitting=false; view.editing=false;
        await refreshFleet();
      }
    });
    $('fleet-vms').append(node);
    return view;
  }

  function drawVMs() {
    const groups=groupSlots(data.slots);
    const scope=$('fleet-scope');
    for (const option of Array.from(scope.options)) if (option.value && !groups.has(option.value)) option.remove();
    for (const name of groups.keys()) {
      if (!Array.from(scope.options).some(option=>option.value===name)) scope.add(new Option(name,name));
    }
    for (const [name,c] of cards) {
      if (!groups.has(name)) { c.node.remove(); cards.delete(name); }
    }
    for (const [name,slots] of groups) {
      if (!cards.has(name)) cards.set(name,vmCard(name));
      const c=cards.get(name), running=slots.filter(s=>s.match);
      const limit=slots[0].limit;
      c.heading.textContent=`VM ${name}（${fleetRoleLabel(slots[0].role)}）· 対戦サーバー ${slots.length}枠 · 使用中 ${running.length}枠 · 同時試合の上限 ${limit}`;
      if (!c.editing && !c.submitting) { c.input.value=limit; c.limit=limit; }
      c.input.max=slots.length;
      c.form.hidden=!slots[0].role;
      c.input.disabled=c.save.disabled=c.submitting || state.session?.role!=='operator';
      c.list.replaceChildren();
      let guest=null;
      for (const r of running) {
        const reading=data.readings?.[r.match], load=reading?.process_load;
        if (!guest && load?.guest_total_bytes) guest=load;
        const elapsed=r.start ? Math.max(0,Math.floor((Date.now()-r.start)/1000))+'秒' : '取得中';
        const phase=reading?.connected_clients==null?'状態取得中':reading.playing?'対戦中':'開始待ち';
        c.list.append(create('li',mode(r)+' · '+phase+' · '+r.match+' · UDP '+r.port+' · 枠確保から'+elapsed+
          ' · 接続 '+(reading?.connected_clients??'未計測')+' · CPU '+percent(load?.cpu_pct)+' · RSS '+memory(load?.rss_bytes)));
      }
      c.guest.textContent=guest ? 'ゲスト全体 CPU '+percent(guest.guest_cpu_pct)+' · 使用メモリ '+memory(guest.guest_used_bytes)+' / '+memory(guest.guest_total_bytes)
                              : 'ゲスト全体の CPU・メモリは未計測';
    }
  }

  function drawTimeline() {
    const samples=data.samples, slider=$('fleet-time');
    if (!samples.length) {
      slider.disabled=true; $('fleet-selected').textContent='計測待ち';
      $('fleet-total').textContent=''; $('fleet-timeline').replaceChildren(); return;
    }
    slider.disabled=false;
    const first=samples[0].at, last=samples[samples.length-1].at;
    const index=selectedTime==null ? samples.length-1 : Math.max(0,samples.findLastIndex(s=>s.at<=selectedTime));
    slider.max=samples.length-1; slider.value=index;
    const s=samples[index];
    $('fleet-selected').textContent=time(s.at)+(selectedTime==null?'（ライブ）':'');
    const cpu=s.cpu_count || s.matches===0 ? percent(s.cpu_pct) : '未計測';
    const rss=s.rss_count || s.matches===0 ? memory(s.rss_bytes) : '未計測';
    $('fleet-total').textContent='全'+s.matches+'試合 · 接続 '+(s.responded || !s.matches?s.players:'未計測')+
      '人（応答 '+s.responded+'/'+s.matches+'） · CPU合計 '+cpu+'（'+s.cpu_count+'/'+s.matches+'試合） · RSS合計 '+rss+'（'+s.rss_count+'/'+s.matches+'試合）'+
      ($('fleet-scope').value?' · ゲスト全体 CPU '+percent(s.guest_cpu_pct)+' / 使用メモリ '+memory(s.guest_used_bytes):'');
    $('fleet-span-window').textContent=time(first)+' ～ '+time(last)+' · 直近30分を5秒ごとに記録（ロビー再起動でリセット、終了履歴は最新256試合）。合計は計測できた戦闘プロセス分。CPUは1コアで100%、RSSは共有ページを重複して含みます。';
    const lines=$('fleet-timeline'); lines.replaceChildren();
    const spans=new Map();
    const vm=$('fleet-scope').value;
    for (const r of [...data.finished,...data.slots]) if ((!vm || r.vm===vm) && r.match && r.start && (!r.end || r.end>=first)) spans.set(r.match,r);
    for (const [vm,rows] of groupSlots([...spans.values()].sort((a,b)=>a.vm.localeCompare(b.vm)||a.start-b.start))) {
      lines.append(create('h3',vm));
      for (const r of rows) {
        const end=r.end || last, on=r.start<=s.at && (!r.end || s.at<r.end);
        const row=create('div',''),label=create('span',mode(r)+' · '+r.match);
        row.className='fleet-line';
        const track=create('div',''),bar=create('span',''),cursor=create('i','');
        track.className='fleet-track'; bar.className=on?'at-time':'';
        const windowMS=Math.max(1,last-first), pos=(t)=>Math.max(0,Math.min(100,(t-first)*100/windowMS));
        bar.style.left=pos(r.start)+'%'; bar.style.width=Math.max(0,pos(end)-pos(r.start))+'%';
        cursor.style.left=pos(s.at)+'%'; track.append(bar,cursor);
        const seconds=Math.max(0,Math.round((end-r.start)/1000));
        const period=time(r.start)+' ～ '+(r.end?time(r.end):'稼働中')+' · '+seconds+'秒';
        row.append(label,track,create('small',period)); lines.append(row);
      }
    }
    if (!spans.size) lines.append(create('p','この時間帯に割り当てられた試合はありません。'));
  }

  async function refreshFleet() {
    if (loading || !state.session || $('fleet').hidden || document.hidden) return;
    loading=true;
    const session=generation, scope=$('fleet-scope').value;
    try {
      const next=await api(scope?'/api/fleet/history/'+encodeURIComponent(scope):'/api/fleet');
      if (generation!==session || !state.session || $('fleet-scope').value!==scope) return;
      data=next; drawVMs(); drawTimeline();
      const latest=data.samples.at(-1);
      $('fleet-status').textContent=latest?'最終計測 '+time(latest.at):'サーバーの初回計測を待っています。';
    } catch(e) {
      if (generation===session) $('fleet-status').textContent='取得失敗。表示は最終取得時点の値です。 '+e.message;
    } finally {
      loading=false;
      if(state.session && scope!==$('fleet-scope').value) refreshFleet();
    }
  }

  $('fleet-time').addEventListener('input',()=>{selectedTime=data.samples[Number($('fleet-time').value)].at; drawTimeline();});
  $('fleet-live').addEventListener('click',()=>{selectedTime=null; if(data) drawTimeline();});
  $('fleet-scope').addEventListener('change',()=>{data=null; $('fleet-time').disabled=true; $('fleet-total').textContent='取得中'; $('fleet-timeline').replaceChildren(); refreshFleet();});
  document.querySelector('[data-tab="fleet"]').addEventListener('click',refreshFleet);
  window.addEventListener('hk-session',refreshFleet);
  window.addEventListener('hk-logout',()=>{
    generation++; selectedTime=null; data=null; cards.clear();
    $('fleet-scope').replaceChildren(new Option('すべてのVM',''));
    for(const id of ['fleet-vms','fleet-timeline','fleet-total','fleet-status','fleet-selected','fleet-span-window']) $(id).replaceChildren();
    $('fleet-time').disabled=true;
  });
  setInterval(refreshFleet,5000);
})();
