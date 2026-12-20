'use strict';
(() => {
  const tab = document.querySelector('[data-tab="activity"]');
  const player = $('activity-player'), kind = $('activity-kind'), search = $('activity-search');
  const list = $('activity-list'), status = $('activity-status'), pause = $('activity-pause');
  const labels = {
    connect:'ロビー接続', disconnect:'ロビー切断', handoff:'試合移行時のロビー切断', ready:'マッチング参加', cancel:'参加取消',
    join:'試合入場', left:'試合退出', join_failed:'入場失敗', start:'試合開始', end:'試合終了',
    stopped:'試合中止', kill:'キル', death:'死亡', ring_death:'リングで死亡', forfeit:'離脱による脱落',
    respawn:'復活', lobby_chat:'ロビーチャット', battle_chat:'試合チャット'
  };
  for (const [id, title] of Object.entries(labels)) kind.add(new Option(title, id));
  let rows = [], epoch = '', paused = false, busy = false, gap = false, generation = 0, timer;
  const clock = new Intl.DateTimeFormat('ja-JP', {hour:'2-digit',minute:'2-digit',second:'2-digit',hourCycle:'h23'});
  const who = (name, id) => id ? (name || '匿名') + ' #' + id : '試合全体';

  // 同名でも接続IDで選び分け、履歴から消えた選択を勝手に全員へ戻さない。
  function clients() {
    const selected = player.value, options = new Map();
    const selectedName = player.selectedOptions[0]?.text;
    for (const e of rows) if (e.player) options.set(e.player, who(e.name, e.player));
    if (selected && !options.has(selected)) options.set(selected, selectedName);
    if (player.options.length === options.size + 1 && [...options].every(([id,name], i) => {
      const opt = player.options[i+1];
      return id === opt.value && name === opt.text;
    })) return;
    player.replaceChildren(new Option('すべての接続',''));
    for (const [id, name] of options) player.add(new Option(name,id));
    player.value = selected;
  }

  // 投稿や表示名はHTMLとして解釈しない。最新100件から必要な分だけ追加する。
  function render(limit = 100) {
    const q = search.value.trim().toLowerCase();
    const matches = rows.filter(e => (!player.value || e.player === player.value) &&
      (!kind.value || e.kind === kind.value) &&
      (!q || [who(e.name,e.player),e.match,e.text,e.otherName,e.other,labels[e.kind]].join(' ').toLowerCase().includes(q)));
    $('activity-count').textContent = matches.length + ' 件 / 全 ' + rows.length + ' 件';
    const fragment = document.createDocumentFragment();
    for (const e of matches.slice(-limit).reverse()) {
      const row = document.createElement('div');
      row.className = 'activity-row';
      row.dataset.kind = e.kind;
      const detail = e.other ? (e.kind === 'kill' ? '相手 ' : 'キルした人 ') + who(e.other_name,e.other) : e.text;
      for (const [tag, value] of [['time',clock.format(e.at)],['strong',labels[e.kind]],['bdi',who(e.name,e.player)],['bdi',detail],['small',e.match]]) {
        if (!value) continue;
        const item = document.createElement(tag);
        item.textContent = value;
        if (tag === 'time') item.title = new Date(e.at).toLocaleString();
        row.append(item);
      }
      fragment.append(row);
    }
    if (!matches.length) fragment.append(rows.length ? '条件に一致するログはありません。' : 'イベントを待っています。');
    if (matches.length > limit) {
      const more = document.createElement('button');
      more.textContent = '古いログをさらに表示';
      more.onclick = () => {setPause(true); render(limit + 100);};
      fragment.append(more);
    }
    list.replaceChildren(fragment);
  }

  // タブを開いた管理者だけが差分を読む。再ログイン前の応答は破棄する。
  async function refresh() {
    clearTimeout(timer);
    if (busy || paused || document.hidden || $('activity').hidden || state.session?.role !== 'operator') return;
    const g = generation;
    busy = true;
    let delay = 1000;
    try {
      const data = await api('/api/activity/' + (rows.at(-1)?.seq || 0));
      if (generation !== g || paused) return;
      if (epoch && epoch !== data.epoch) {
        rows = []; gap = false; player.value = ''; clients(); render();
        status.textContent = 'ロビー再起動後の履歴を取得中';
        epoch = data.epoch; delay = 100; return;
      }
      epoch = data.epoch;
      if (data.gap) {rows = []; gap = true;}
      if (data.events.length) {
        rows = rows.concat(data.events).slice(-2048);
        clients(); render();
      }
      status.textContent = (data.more ? '履歴を取得中' : 'ライブ · 約1秒ごとに更新') + (gap ? ' · 保持上限を超えた区間があります' : '');
      if (data.more) delay = 250;
    } catch {
      if (generation === g && !paused) status.textContent = '取得できません。再接続しています。';
      delay = 3000;
    } finally {
      if (generation === g) {busy = false; timer = setTimeout(refresh, delay);}
    }
  }

  function setPause(value) {
    paused = value;
    pause.textContent = paused ? '再開' : '一時停止';
    status.textContent = paused ? '一時停止中' : '取得中';
    if (!paused) {list.scrollTop = 0; render(); refresh();}
  }
  function reset() {
    player.value = kind.value = search.value = '';
    list.scrollTop = 0;
    render();
  }
  pause.onclick = () => setPause(!paused);
  $('activity-reset').onclick = reset;
  for (const field of [player,kind,search]) field.addEventListener('input', () => {list.scrollTop = 0; render();});
  list.addEventListener('scroll', () => {if (list.scrollTop > 20 && !paused) setPause(true);});
  tab.addEventListener('click', refresh);
  document.addEventListener('visibilitychange', refresh);
  window.addEventListener('hk-session', () => {
    tab.hidden = state.session?.role !== 'operator';
    if (tab.hidden && !$('activity').hidden) document.querySelector('[data-tab="overview"]').click();
    if (!tab.hidden) {reset(); refresh();}
  });
  window.addEventListener('hk-logout', () => {
    generation++; clearTimeout(timer); busy = paused = gap = false; rows = []; epoch = '';
    tab.hidden = true; pause.textContent = '一時停止'; status.textContent = '';
    reset(); clients();
    if (!$('activity').hidden) document.querySelector('[data-tab="overview"]').click();
  });
})();
