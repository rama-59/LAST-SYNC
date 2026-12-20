'use strict';
(() => {
  let socket=null,term=null;
  const allowed=()=>state.session?.role==='terminal' && state.session.terminal_enabled;
  const connected=()=>socket?.readyState===WebSocket.OPEN;
  function permissions() {
    $('terminal-open').disabled=!allowed() || !!socket;
    for(const name of ['terminal-close','terminal-ctrl-c','terminal-ctrl-d','terminal-tab','terminal-input']) $(name).disabled=!connected();
    $('terminal-line').querySelector('button').disabled=!connected();
    $('terminal-location').textContent=state.session ? `実行ホスト: ${state.session.bot_host} / 初期ディレクトリ: ${state.session.terminal_directory || '未設定'}。${allowed()?'信頼された管理者の OS ユーザー権限で動作します。':'ターミナル専用キーでのログインと、Linux ホスト側での有効化が必要です。'}` : '';
  }
  function send(message) {if(connected())socket.send(JSON.stringify(message));}
  function resize() {if(term){const width=$('terminal-screen').clientWidth;const cols=Math.min(240,Math.max(20,Math.floor((width-20)/8.5)));term.resize(cols,24);send({type:'resize',cols,rows:24});}}
  function disconnect(clear=false) {if(socket){socket.close();socket=null;}if(clear && term){term.dispose();term=null;$('terminal-screen').replaceChildren();}$('terminal-input').value='';permissions();}
  $('terminal-open').addEventListener('click',()=>{
    if(!allowed()||socket)return;
    if(!confirm(`${state.session.bot_host} 上の実際のシェルを開きます。\n同じ OS ユーザーのファイル・プロセスにアクセスできる管理者権限です。\n接続先と権限を確認しましたか？`))return;
    if(term)term.dispose();$('terminal-screen').replaceChildren();
    term=new Terminal({cols:90,rows:24,fontSize:14,scrollback:500,allowProposedApi:false,linkHandler:{activate:()=>{}},theme:{background:'#102232',foreground:'#d9e7ef'}});
    term.open($('terminal-screen'));resize();
    const endpoint=new URL('/api/terminal',location.href);endpoint.protocol=location.protocol==='https:'?'wss:':'ws:';
    const ws=new WebSocket(endpoint,['hk-terminal-v1',state.session.csrf]);socket=ws;
    $('terminal-status').textContent='PTY に接続しています…';permissions();
    ws.addEventListener('open',()=>{if(socket!==ws)return;permissions();resize();term.focus();});
    ws.addEventListener('message',event=>{
      if(socket!==ws)return;
      try{const message=JSON.parse(event.data);if(message.type==='output'){const bytes=Uint8Array.from(atob(message.data),char=>char.charCodeAt(0));term.write(bytes);}else if(message.type==='ready'){$('terminal-status').textContent=`接続済み: ${message.host} / 終了期限 ${new Date(message.deadline).toLocaleTimeString('ja-JP')}`;}else if(message.type==='error'){$('terminal-status').textContent=message.data;}}catch{$('terminal-status').textContent='応答形式を確認できません。終了します。';disconnect();}
    });
    ws.addEventListener('close',()=>{if(socket===ws){socket=null;$('terminal-status').textContent='セッションは終了しました。自動再接続しません。';permissions();}});
    ws.addEventListener('error',()=>{$('terminal-status').textContent='接続失敗。権限、HTTPS / VPN、ホスト側の PTY を確認してください。';});
    term.onData(data=>send({type:'input',data}));
  });
  $('terminal-close').addEventListener('click',()=>{disconnect();$('terminal-status').textContent='セッションを終了しました。';});
  $('terminal-ctrl-c').addEventListener('click',()=>send({type:'input',data:'\u0003'}));
  $('terminal-ctrl-d').addEventListener('click',()=>send({type:'input',data:'\u0004'}));
  $('terminal-tab').addEventListener('click',()=>send({type:'input',data:'\t'}));
  $('terminal-line').addEventListener('submit',event=>{event.preventDefault();const value=$('terminal-input').value;$('terminal-input').value='';send({type:'input',data:value+'\r'});});
  window.addEventListener('resize',resize);
  window.addEventListener('hk-session',permissions);
  window.addEventListener('hk-logout',()=>disconnect(true));
  window.addEventListener('beforeunload',()=>disconnect());
  document.querySelector('[data-tab="terminal"]').addEventListener('click',resize);
  permissions();
})();
