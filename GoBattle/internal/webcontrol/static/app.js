'use strict';
const $ = id => document.getElementById(id);
const state = {session:null, servers:[], roster:null, network:null, nextnetwork:null, aoi:null, maps:null, policy:null, dirty:new Set(), pending:null, refreshing:false, epoch:0};
const phases = {waiting:'開始待ち', preparing:'準備中', running:'試合中', idle:'待機', completed:'完了', stopped:'停止済', stopping:'停止中', failed:'失敗'};
const phase = value => phases[value] || value || '—';
const error = message => { $('error').textContent = message || ''; };
const id = () => Array.from(crypto.getRandomValues(new Uint8Array(16)), x=>x.toString(16).padStart(2,'0')).join('');
const target = () => state.servers.find(row=>`${row.vm_id}/${row.match_id}` === $('target').value);
const isLocalSlot = row => /^local-\d+$/.test(row.vm_id);
const fleetRoleLabel = name => ({tdm:'チームデスマッチ', br:'バトルロワイヤル', royale:'バトルロワイヤル', any:'共用'})[name] || name || '共用';
let serverLayout;
function scope(row=target()) { return row ? {'X-HK-VM':row.vm_id,'X-HK-Match':row.match_id} : {}; }
async function api(path, body, headers={}) {
  const options = {method:body === undefined ? 'GET':'POST', credentials:'same-origin',cache:'no-store',headers:{...headers}};
  if (body !== undefined) { options.headers['Content-Type']='application/json'; options.headers['X-CSRF-Token']=state.session?.csrf || ''; options.body=JSON.stringify(body); }
  const response = await fetch(path, {...options,signal:AbortSignal.timeout(9000)});
  const data = await response.json();
  if (!response.ok) { const e = new Error(data.error || `HTTP ${response.status}`); e.code=response.status; e.data=data; if (e.code===401 && path!=='/auth/login') showLogin(); throw e; }
  return data;
}
function showLogin() { state.epoch++; state.session=null; $('login').hidden=false; $('app').hidden=true; $('logout').hidden=true; $('connection').textContent='未接続';window.dispatchEvent(new Event('hk-logout')); }
function setPending(value) {
  state.pending=value;
  try { if(value) sessionStorage.setItem('hk-pending',JSON.stringify(value)); else sessionStorage.removeItem('hk-pending'); } catch { /* memory remains authoritative for this page */ }
  renderPermissions();
}
function renderPermissions() {
  const operator = state.session?.role==='operator';
  $('pending').hidden=!state.pending;
  $('pending-text').textContent=state.pending ? `${state.pending.title} / 要求 ID ${state.pending.id} / ${state.pending.label}` : '';
  $('target').disabled=!!state.pending;
  $('map-queue').disabled=!!state.pending || !state.maps;
  for(const button of document.querySelectorAll('[data-write]')) button.disabled=!operator || !!state.pending;
  for(const form of ['network','nextnetwork','aoi','maps','policy']) {
    for(const element of $(`${form}-form`).elements) {
      if(element.type==='submit') element.disabled=!operator || !!state.pending || !state[form];
      else element.disabled=!operator || !!state.pending || !state[form];
    }
  }
  $('cancel-match').disabled=!operator || !!state.pending || !target()?.match_id || !state.roster;
  const botMode=Number($('bot-mode').value);
  const botCapacity=botMode===5?100:botMode*2;
  $('bot-count').max=Math.min(state.session?.max_bots || 100,botMode?botCapacity:100);
  for(const element of $('bots-form').elements) element.disabled=!operator || !!state.pending || !state.session?.bot_lobby;
  $('bots-form').querySelector('button').disabled=!operator || !!state.pending || !state.session?.bot_lobby || (botMode===0 && !target()?.admission_open);
  $('bot-help').textContent=botMode
    ? `同じ形式を選んだ人と一緒に${botCapacity}人揃うと試合が始まります。自分1人ならBotを${botCapacity-1}人追加します。待機は最大180秒です。`
    : '上部で開始待ちの試合を選択してください。選んだ試合の空き枠へ参加します。';
  $('capture-start').disabled=!operator || !!state.pending || !target()?.match_id;
}
function cell(row, text) { const td=document.createElement('td'); td.textContent=String(text ?? '—'); row.append(td); return td; }
function small(parent,text) { const node=document.createElement('small');node.textContent=text;parent.append(node); }
function clearChildren(node) { node.replaceChildren(); }

// 稼働一覧の vm_id は操作用の枠ID。所属VMはロビーの構成が変わるまで再利用する。
async function readServerLayout(rows, instance) {
  const remote = rows.filter(row => !isLocalSlot(row));
  if (remote.length && instance && serverLayout?.instance === instance &&
      remote.every(row => serverLayout.hosts.has(row.vm_id))) return serverLayout;
  const hosts = new Map();
  if (remote.length) {
    try {
      const fleet = await api('/api/fleet');
      for (const slot of fleet.slots) hosts.set(slot.slot, {vm:slot.vm, role:slot.role});
    } catch {
      // 旧ロビーや一時的な取得失敗でも、枠の状態と試合の操作は利用できる。
    }
  }
  return {instance, hosts};
}

function slotLabel(row) {
  return row.public_port ? `UDP ${row.public_port}` : `枠 ${row.vm_id}`;
}

function matchLabel(record) {
  const row = state.servers.find(server => server.vm_id === record.vm_id);
  if (!row) return `枠 ${record.vm_id} / 試合 ${record.match_id}`;
  const host = row.host?.vm || (isLocalSlot(row) ? 'ローカル' : '所属VM未取得');
  return `${host} / ${slotLabel(row)} / 試合 ${record.match_id}`;
}

function renderServers(rows) {
  const groups = new Map();
  for (const row of rows) {
    const group = row.host?.vm ?? (isLocalSlot(row) ? 'ローカルプロセス' : '所属VM未取得');
    if (!groups.has(group)) groups.set(group, []);
    groups.get(group).push(row);
  }
  const vmCount = new Set(rows.filter(row => row.host).map(row => row.host.vm)).size;
  const total = `対戦サーバー 計${rows.length}枠（1枠につき1試合）`;
  $('server-summary').textContent = groups.has('所属VM未取得') ? `対戦用VM 台数未取得 · ${total}` :
    `対戦用VM ${vmCount}台 · ${total}`;
  const list = $('servers');
  const sections = new Map(Array.from(list.children, section => [section.dataset.group, section]));
  for (const [name, section] of sections) {
    if (!groups.has(name)) section.remove();
  }
  for (const [name, slots] of groups) {
    let section = sections.get(name);
    if (!section) {
      section = $('server-group').content.firstElementChild.cloneNode(true);
      section.dataset.group = name;
      list.append(section);
    }
    const host = slots[0].host;
    section.querySelector('strong').textContent = host ? `VM ${name}（${fleetRoleLabel(host.role)}）` : name;
    const used = slots.filter(row => row.match_id).length;
    const errors = slots.filter(row => row.last_error).length;
    section.querySelector('span').textContent = `対戦サーバー ${slots.length}枠 · 使用中 ${used}枠` + (errors ? ` · エラー ${errors}枠` : '');
    const body = section.querySelector('tbody');
    body.replaceChildren();
    for (const row of slots) {
      const tr = body.insertRow();
      const slot = cell(tr, slotLabel(row));
      if (row.power_state && row.power_state !== 'unknown') {
        small(slot, `${isLocalSlot(row) ? 'プロセス' : 'VM電源'}（保存済み） ${row.power_state}`);
      }
      const match = cell(tr, row.match_id ? phase(row.match_phase) : '試合なし');
      if (row.match_id) small(match, row.match_id);
      cell(tr, row.match_id ? `${row.players} / ${row.capacity || '—'}` : '—');
      cell(tr, row.last_error || (row.admission_open ? '参加受付中' : '—'));
    }
  }
}

window.addEventListener('hk-logout', () => {
  serverLayout = null;
  state.servers = [];
  $('servers').replaceChildren();
  $('server-summary').textContent = '';
  $('updated').textContent = '';
});
async function connect() {
  state.session=await api('/api/session');
  $('login').hidden=true; $('app').hidden=false; $('logout').hidden=false;
  $('label').textContent=state.session.label;
  $('role').textContent=state.session.role==='operator'?'管理操作 · 1時間で再ログイン':state.session.role==='terminal'?'ホストシェル権限（管理者のみ） · 管理画面は閲覧':'閲覧のみ · 1時間で再ログイン';
  $('connection').textContent='認証済み';
  $('bot-count').max=state.session.max_bots;
  $('bot-count').value=Math.min(Number($('bot-count').value),state.session.max_bots);
  $('bot-location').textContent=`実行場所: ${state.session.bot_host}（Web サービスのマシン）。接続先: ${state.session.bot_lobby || '未設定 / Bot 無効'}。1回の上限: ${state.session.max_bots} 人。`;
  try { const p=JSON.parse(sessionStorage.getItem('hk-pending')); if(p && /^[0-9a-f]{32}$/.test(p.id) && ['settings','network-policy','maps','match-policy','kick','match/cancel','bots','captures'].includes(p.kind)) state.pending=p; } catch { /* no pending record */ }
  renderPermissions();window.dispatchEvent(new Event('hk-session')); await refresh();
}
$('login-form').addEventListener('submit',async e=>{
  e.preventDefault();error(''); const token=$('token').value;$('token').value='';
  try { await api('/auth/login',{token});await connect(); } catch(e) {error(e.message);}
});
$('logout').addEventListener('click',async()=>{try{await api('/auth/logout',{});showLogin();}catch(e){error(e.message);}});
for(const button of document.querySelectorAll('[data-tab]')) button.addEventListener('click',()=>{
  for(const pane of document.querySelectorAll('.pane')) pane.hidden=pane.id!==button.dataset.tab;
  for(const tab of document.querySelectorAll('[data-tab]')) tab.setAttribute('aria-selected',String(tab===button));
});
$('target').addEventListener('change',()=>{
  if(state.dirty.has('network') && !confirm('未適用の通信設定を破棄して対象を切り替えますか？')) { $('target').value=state.selected || '';return; }
  state.epoch++;state.selected=$('target').value;state.network=null;$('active-aoi').textContent='';state.dirty.delete('network');
  $('network-meta').textContent='対象を変更しました。実値を取得してください。';$('clients').replaceChildren();renderPermissions();refresh();
});
async function refresh() {
  if(!state.session || state.refreshing)return;
  state.refreshing=true;const epoch=state.epoch;
  try {
    const results=await Promise.allSettled(['/api/overview','/api/servers','/api/roster'].map(path=>api(path)));
    if(epoch!==state.epoch)return;
    const failed=results.some(r=>r.status==='rejected');
    $('notice').classList.toggle('stale',failed);
    $('notice').textContent=failed?'一部を取得できません。表示値が古い可能性があります。旧 API では機能が使えない場合があります。':'管理 API に接続済み。各項目は取得時点の値です。';
    if(results[0].status==='fulfilled') { $('lobby-count').textContent=results[0].value.lobby_clients;$('match-count').textContent=results[0].value.active_matches; }
    state.roster=results[2].status==='fulfilled'?results[2].value:null;
    if(results[1].status==='fulfilled') {
      const rows = results[1].value.servers;
      const layout = await readServerLayout(rows, state.roster?.lobby_instance_id);
      if (epoch !== state.epoch) return;
      serverLayout = layout;
      const chosen=$('target').value;
      state.servers=rows.map(row => ({...row, host:layout.hosts.get(row.vm_id)}));
      renderServers(state.servers);
      clearChildren($('target'));
      const placeholder=document.createElement('option');placeholder.value='';placeholder.textContent='稼働試合を選択';$('target').append(placeholder);
      for(const row of state.servers) {
        if(row.match_id) { const option=document.createElement('option');option.value=`${row.vm_id}/${row.match_id}`;option.textContent=`${matchLabel(row)} · ${phase(row.match_phase)} · ${row.players}人`; $('target').append(option); }
      }
      $('target').value=chosen;
      if(state.pending?.scope) $('target').value=`${state.pending.scope.vm_id}/${state.pending.scope.match_id}`;
      if(chosen && !$('target').value) {state.network=null;$('active-aoi').textContent='';$('network-meta').textContent='選択した試合は終了・変更されました。表示中の編集値は適用できません。';}
      $('updated').textContent=`最終更新 ${new Date().toLocaleTimeString('ja-JP')}`;
    } else { state.servers=[]; }
    const live=state.servers.filter(s=>s.match_id && s.network_policy_revision);
    $('aoi-live').textContent=live.map(s=>'稼働中 '+s.match_id+' ／ 通信設定 revision '+s.network_policy_revision).join(' ・ ');
    const row=target();$('player-count').textContent=row?`${row.players} / ${row.capacity||'—'}`:'—';
    renderPermissions();
    if(row) await refreshClients(row,epoch);else{$('clients').replaceChildren();$('monitor-info').textContent='稼働試合を選択してください。';}
    await Promise.allSettled([refreshBots(),refreshCaptures()]);
  } catch(e){error(e.message);} finally {state.refreshing=false;}
}
async function refreshClients(row,epoch) {
  try {
    const data=await api('/api/clients',undefined,scope(row));if(epoch!==state.epoch || target()?.match_id!==row.match_id)return;
    if(data.match_id!==row.match_id)throw new Error('応答の試合が一致しません。再取得してください。');
    $('monitor-info').textContent=`${phase(data.match.phase)} · 接続 ${data.clients.length} 人 · protocol ${data.protocol_version} · 取得 ${new Date().toLocaleTimeString('ja-JP')}`;
    clearChildren($('clients'));
    for(const client of data.clients) {
      const tr=document.createElement('tr');small(cell(tr,client.name),`player ${client.player_id} / client ${client.client_id}`);
      cell(tr,client.rtt_ms==null?'未計測':`${client.rtt_ms.toFixed(1)} / ${(client.rtt_jitter_ms||0).toFixed(1)} ms`);
      cell(tr,`${client.last_receive_ms} ms`);cell(tr,client.confirmed?'済':'待機');
      const td=cell(tr,'');const button=document.createElement('button');button.textContent='キック…';button.className='danger';button.disabled=state.session.role!=='operator'||!!state.pending||!state.roster;
      button.addEventListener('click',()=>kick(row,client));td.append(button);$('clients').append(tr);
    }
  } catch(e) { if(epoch===state.epoch) { $('monitor-info').textContent=`参加者の取得失敗（古い表示）: ${e.message}`;$('clients').replaceChildren(); } }
}
function fillForm(form,values) { for(const [key,value] of Object.entries(values))if(form.elements[key])form.elements[key].value=value; }
function values(form) { return Object.fromEntries([...new FormData(form)].map(([key,value])=>[key,Number(value)])); }
function markDirty(name) { state.dirty.add(name); }
for(const name of ['network','nextnetwork','maps','policy']) $(`${name}-form`).addEventListener('input',()=>markDirty(name));
async function loadNetwork() {
  const row=target();if(!row)throw new Error('稼働試合を選択してください。');const epoch=state.epoch;
  const data=await api('/api/state',undefined,scope(row));if(epoch!==state.epoch)return;
  state.network={...data,target:row};state.dirty.delete('network');fillForm($('network-form'),data.settings);
  $('active-aoi').textContent=data.aoi ? 'この試合の AOI ／ 円形 '+data.aoi.nearEnter+' / '+data.aoi.nearExit+' m、前方 '+(!data.aoi.coneEnterDeg?'扇形なし':data.aoi.farEnter===-1?'距離無制限':data.aoi.farEnter+' / '+data.aoi.farExit+' m')+'、角度 '+data.aoi.coneEnterDeg+' / '+data.aoi.coneExitDeg+'°、保持 '+data.aoi.lingerTicks+' tick、最大 '+data.aoi.maxOthers+' 人' : '';
  $('network-meta').textContent=`revision ${data.revision} / network ${data.network_revision} / 適用 tick ${data.applied_tick} / 接続 ${data.connected_clients}人 / マップ ${data.map_fingerprint}`;renderPermissions();
}
async function loadNextNetwork() {
  const data=await api('/api/network-policy');state.nextnetwork=data;state.dirty.delete('nextnetwork');
  fillForm($('nextnetwork-form'),data.settings || {snapshot_interval_ticks:3,remote_interpolation_delay_ms:100,remote_correction_speed:2.5,max_rewind_ms:250,rewind_warning_tolerance_ms:100});
  $('nextnetwork-meta').textContent=data.settings ? `保存済み revision ${data.revision} / 新規予約から反映。現在の試合への適用ではありません。` : '未保存。worker の既存起動設定を継続します。入力欄は編集用の初期値で、実機の値を取得したものではありません。';
  renderPermissions();
}
const mapQueues = [[1,'1対1'],[2,'2対2'],[3,'3対3'],[4,'4対4'],[5,'バトルロワイヤル（100人）'],[0,'従来のReady（形式指定なし）']];
let mapQueue=1;
function showMapQueue(mode) {
  const data=state.maps;
  mapQueue=mode;
  $('map-queue').value=String(mode);
  const policy=mode===0 ? data.policy : data.by_mode[mode];
  const options=$('map-options');
  const legend=document.createElement('legend');
  legend.textContent=mode===0?'全マップ':'この人数で使えるマップ';
  options.replaceChildren(legend);
  $('map-mode').value=policy.mode;
  const names=[];
  for(const entry of data.catalog) {
    if(mode!==0 && !entry.modes?.includes(mode))continue;
    const label=document.createElement('label');
    label.className='check';
    const input=document.createElement('input');
    input.type=policy.mode==='fixed'?'radio':'checkbox';
    input.name='map-choice';input.value=entry.id;input.checked=policy.maps.includes(entry.id);
    if(input.checked)names.push(entry.label);
    label.append(input,document.createTextNode(entry.label));options.append(label);
  }
  $('maps-meta').textContent='保存済み · '+(policy.mode==='fixed'?'固定':'ランダム')+' · '+names.join('、');
  state.dirty.delete('maps');renderPermissions();
}
async function loadMaps() {
  const session=state.session;
  const data=await api('/api/maps');
  if(session!==state.session)return;
  state.maps=data;
  const available=mapQueues.filter(([m])=>m===0 || data.by_mode?.[m]);
  $('map-queue').replaceChildren(...available.map(([m,label])=>new Option(label,String(m))));
  showMapQueue(available.some(([m])=>m===mapQueue)?mapQueue:available[0][0]);
}
$('map-queue').addEventListener('change',()=>{
  if(state.dirty.has('maps') && !confirm('未保存の変更を破棄して対戦形式を切り替えますか？')) {
    $('map-queue').value=String(mapQueue);return;
  }
  showMapQueue(Number($('map-queue').value));
});
$('map-mode').addEventListener('change',()=>{
  const fixed=$('map-mode').value==='fixed';
  const choices=[...$('map-options').querySelectorAll('input')];
  const first=choices.find(n=>n.checked);
  for(const choice of choices){
    if(fixed)choice.checked=choice===first;
    choice.type=fixed?'radio':'checkbox';
  }
});
document.querySelector('[data-tab="maps"]').addEventListener('click',()=>{
  if(!state.pending && !state.dirty.has('maps'))$('load-maps').click();
});
async function loadPolicy() {
  const data=await api('/api/match-policy');state.policy=data;state.dirty.delete('policy');fillForm($('policy-form'),data.policy);$('policy-meta').textContent=`revision ${data.revision} / 次試合から適用`;renderPermissions();
}
for(const [name,fn] of [['network',loadNetwork],['nextnetwork',loadNextNetwork],['maps',loadMaps],['policy',loadPolicy]]) $(`load-${name}`).addEventListener('click',async()=>{if(state.pending)return;if(state.dirty.has(name)&&!confirm('未適用の編集を破棄して実値を取得しますか？'))return;try{await fn();error('');}catch(e){state[name]=null;$(`${name}-meta`).textContent=`利用不可 / 取得失敗: ${e.message}`;renderPermissions();}});

async function mutate(kind,body,title,row) {
  if(state.pending)throw new Error('先に操作結果を確認してください。');
  const pending={id:body.capture_id || body.request_id,kind,title,group:body.aoi?'aoi':undefined,label:state.session.label,scope:row?{vm_id:row.vm_id,match_id:row.match_id}:null,botMode:body.mode || 0};
  setPending(pending);error('');
  try {
    const data=await api(kind==='bots'?'/api/bots/start':kind==='captures'?'/api/captures/start':`/api/${kind}`,body,scope(row));
    finishResult(data,pending);
  } catch(e) {
    if(e.data?.request_id===pending.id && e.data.status && e.data.status!=='pending') finishResult(e.data,pending);
    else if(kind==='maps' && e.code===409 && e.data?.error==='map policy changed; refresh'){
      setPending(null);error('別の操作でマップ設定が変わりました。保存済みの設定を再読込してください。');
    }
    else if(pending.group==='aoi' && e.code===409 && e.data?.error==='network policy changed; refresh'){setPending(null);error('別の画面で設定が更新されました。入力を確認し、保存値を読み込み直してください。');}
    else if([400,401,403,404,415].includes(e.code) || kind==='captures' && e.code===409){setPending(null);error(`要求は拒否されました: ${e.message}`);}
    else error(`結果の確認が必要です: ${e.message}`);
  }
  refresh();
}
function finishResult(data,pending) {
  if(pending.kind==='captures') {
    if(data.request?.capture_id!==pending.id || !['starting','running','saved','interrupted'].includes(data.collection_status))throw new Error('計測の応答を確認できません。同じ ID で結果を確認してください。');
    setPending(null);$('notice').textContent=`通信計測: ${data.collection_status} / ${pending.id}`;refreshCaptures();return;
  }
  if(data.request_id!==pending.id)throw new Error('要求 ID が一致しません。結果を確認してください。');
  if(data.status==='pending') {error('操作は処理中です。同じ要求 ID で確認してください。');return;}
  if(pending.kind==='bots' && (!data.phase || (data.mode || 0)!==(pending.botMode || 0) ||
      (pending.botMode ? data.match_id!=='' || data.vm_id!=='' : data.match_id!==pending.scope?.match_id || data.vm_id!==pending.scope?.vm_id)))
    throw new Error('Bot の応答対象が一致しません。');
  if(pending.kind!=='bots' && !['applied','saved','unchanged','completed','rejected','failed'].includes(data.status))throw new Error('応答を確認できません。同じ要求 ID で確認してください。');
  setPending(null);
  const resultPhase=pending.kind==='bots' && data.phase==='running'?'実行中':phase(data.phase||data.status);
  error(data.error || '');$('notice').textContent=`${pending.title}: ${resultPhase}`;
  if(pending.kind==='network-policy') $('notice').textContent='次試合用として保存しました。稼働中の試合の値は変更していません。';
  if(pending.group==='aoi' && data.state?.aoi){showAoi(data.state);$('notice').textContent='AOI を保存しました。新しく予約する試合に適用されます。';return;}
  const key={'settings':'network','maps':'maps','match-policy':'policy','network-policy':'nextnetwork'}[pending.kind];if(key){state[key]=null;state.dirty.delete(key);$(`${key}-meta`).textContent='要求結果を確認しました。実値を再取得して確認してください。';}renderPermissions();
}
$('network-form').addEventListener('submit',async e=>{e.preventDefault();const current=state.network;if(!current)return;const settings=values(e.target);if(!confirm(`${matchLabel(current.target)}\n通信設定を変更します。\n${JSON.stringify(settings,null,2)}`))return;await mutate('settings',{request_id:id(),instance_id:current.instance_id,expected_revision:current.revision,settings},'通信設定',current.target);});
$('nextnetwork-form').addEventListener('submit',async e=>{e.preventDefault();const current=state.nextnetwork;if(!current)return;const settings=values(e.target);if(!confirm(`ホスト共通の次試合の通信設定を保存します。\n新規予約から反映し、稼働中の試合は変更しません。\n${JSON.stringify(settings,null,2)}`))return;await mutate('network-policy',{request_id:id(),instance_id:current.instance_id,expected_revision:current.revision,settings},'次試合の通信設定を保存');});
$('maps-form').addEventListener('submit',async e=>{
  e.preventDefault();
  const current=state.maps;
  if(!current || state.pending)return;
  const selected=[...$('map-options').querySelectorAll('input:checked')];
  const policy={mode:$('map-mode').value,maps:selected.map(n=>n.value)};
  if(!selected.length || policy.mode==='fixed' && selected.length!==1){
    error('固定は1枚、ランダムは1枚以上を選択してください。');return;
  }
  const label=$('map-queue').selectedOptions[0].textContent;
  const names=selected.map(n=>n.parentElement.textContent).join('、');
  if(!confirm(label+' の次試合から「'+names+'」を'+(policy.mode==='fixed'?'固定で使いますか？':'候補にして抽選しますか？')))return;
  await mutate('maps',{request_id:id(),instance_id:current.instance_id,expected_revision:current.revision,game_mode:mapQueue,policy},label+' のマップ設定');
  if(!state.pending && !state.maps && state.session)$('load-maps').click();
});
$('policy-form').addEventListener('submit',async e=>{e.preventDefault();const current=state.policy;if(!current)return;const policy=values(e.target);if(policy.threshold>policy.capacity||policy.load_seconds>policy.wait_seconds){error('Ready人数は上限以下、読込待機は開始待機以下にしてください。');return;}if(!confirm(`ホスト全体の次試合条件を変更しますか？\n${JSON.stringify(policy,null,2)}`))return;await mutate('match-policy',{request_id:id(),instance_id:current.instance_id,expected_revision:current.revision,policy},'次試合条件');});
async function kick(row,client) {
  if(!state.roster)return;if(!confirm(`${matchLabel(row)}\n${client.name} (player ${client.player_id}) をキックしますか？`))return;
  await mutate('kick',{request_id:id(),lobby_instance_id:state.roster.lobby_instance_id,vm_id:row.vm_id,match_id:row.match_id,player_id:client.player_id,reason:'Web operator kick'},'キック',row);
}
$('cancel-match').addEventListener('click',async()=>{const row=target();if(!row||!state.roster)return;if(!confirm(`${matchLabel(row)}\n参加枠 ${row.players} 人の試合を中止しますか？`))return;await mutate('match/cancel',{request_id:id(),lobby_instance_id:state.roster.lobby_instance_id,vm_id:row.vm_id,match_id:row.match_id,player_id:'',reason:'Web operator cancel'},'試合中止',row);});
const botModeLabel=mode=>mode===5?'バトルロワイヤル 100人':`チームデスマッチ ${mode}対${mode}`;
$('bot-mode').addEventListener('change',()=>{
  const mode=Number($('bot-mode').value);
  if(mode) {
    $('bot-count').value=Math.min(state.session?.max_bots || 100,mode===5?99:mode*2-1);
    $('bot-seconds').value=mode===5?900:360;
  }
  renderPermissions();
});
$('bots-form').addEventListener('submit',async e=>{
  e.preventDefault();
  const mode=Number($('bot-mode').value);
  const row=mode?null:target();
  if(!mode && !row)return;
  const count=Number($('bot-count').value),seconds=Number($('bot-seconds').value);
  const destination=mode?botModeLabel(mode):matchLabel(row);
  if(!confirm(`実行場所: ${state.session.bot_host}\n接続先: ${state.session.bot_lobby}\n対象: ${destination}\nBot ${count} 人 / 参加後${seconds} 秒で開始しますか？`))return;
  await mutate('bots',{request_id:id(),mode,match_id:row?.match_id || '',vm_id:row?.vm_id || '',count,seconds},'Bot 開始',row);
});
async function refreshBots() {
  const data=await api('/api/bots');clearChildren($('bot-runs'));
  if(!data.runs.length){$('bot-runs').textContent='この Web サービスからの実行はありません。';return;}
  for(const run of data.runs) {
    const destination=run.mode?botModeLabel(run.mode):matchLabel(run);
    const runPhase=run.phase==='running'?'実行中':phase(run.phase);
    const div=document.createElement('div');div.className='run';const p=document.createElement('p');p.textContent=`${runPhase} · ${run.count} 人 · ${run.seconds} 秒 · ${destination}`;div.append(p);small(div,`ID ${run.request_id} / 自動終了上限 ${new Date(run.deadline).toLocaleTimeString('ja-JP')}`);
    if(['running','stopping'].includes(run.phase)){const button=document.createElement('button');button.textContent='この Bot 実行を停止';button.disabled=state.session.role!=='operator'||run.phase==='stopping';button.addEventListener('click',async()=>{try{await api('/api/bots/stop',{request_id:run.request_id});await refreshBots();}catch(e){error(`停止結果を再確認してください: ${e.message}`);}});div.append(button);}else small(div,`参加成功 ${run.joined} / 失敗 ${run.failed} ${run.error || ''}`);
    $('bot-runs').append(div);
  }
}
$('lookup').addEventListener('click',async()=>{
  const p=state.pending;if(!p)return;if(p.label!==state.session.label){error('操作時と接続先の表示名が異なります。元の接続先で確認してください。');return;}
  const prefixes={'settings':'requests','maps':'map-requests','match-policy':'match-policy-requests','network-policy':'network-policy-requests','kick':'operations','match/cancel':'operations'};
  try {let data;if(p.kind==='bots'){data=(await api('/api/bots')).runs.find(run=>run.request_id===p.id);if(!data)throw new Error('実行履歴がありません。プロセス再起動前の実行状態は復元できません。');}else if(p.kind==='captures')data=await api(`/api/captures/${p.id}`);else data=await api(`/api/${prefixes[p.kind]}/${p.id}`,undefined,scope(p.scope));finishResult(data,p);}catch(e){if(e.data?.request_id===p.id && e.data.status)finishResult(e.data,p);else error(`結果を確認できません: ${e.message}`);}
});
$('release').addEventListener('click',()=>{if(confirm('実値・実行状態を確認しましたか？\n解除はサーバー側の操作取消ではありません。'))setPending(null);});
$('refresh').addEventListener('click',refresh);
$('refresh-bots').addEventListener('click',()=>refreshBots().catch(e=>error(e.message)));
window.addEventListener('beforeunload',event=>{if(state.pending||state.dirty.size){event.preventDefault();event.returnValue='';}});
setInterval(()=>{if(!document.hidden)refresh();},5000);
connect().catch(e=>{showLogin();if(e.code!==401)error(e.message);});
