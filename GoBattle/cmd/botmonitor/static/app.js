"use strict";
const el = id => document.getElementById(id);
const presets = {
  private: "tcp://127.0.0.1:28181",
  local: "tcp://127.0.0.1:28081",
  dev: "tcp://127.0.0.1:28082",
  lan: "tls://203.0.113.22:8081",
  remote: "tls://203.0.113.22:8081",
  custom: ""
};
const labels = {
  pending: "起動待ち", connecting: "接続中", idle: "ロビー内", queued: "マッチ待機",
  preparing: "試合準備", assigned: "UDP入場中", loading: "開始待ち", playing: "対戦中",
  finished: "試合終了", elapsed: "時間終了", stopped: "停止済み", error: "失敗"
};
let report, busy = false, online = false, actionError = "";

function presetChanged() {
  const name = el("preset").value;
  el("lobby").value = presets[name];
  el("lobby").readOnly = ["private","local","dev"].includes(name);
  el("lanField").hidden = name !== "lan";
  updateHint();
}
function updateHint() {
  const mode = Number(el("mode").value);
  const size = mode === 5 ? 100 : mode * 2;
  const count = Number(el("count").value);
  const extra = count % size;
  const notes = ["1試合 " + size + " 人"];
  if (count > size) notes.push("複数の試合に分かれます");
  if (extra) notes.push("他に参加者がいない場合、残り " + extra + " 体は待機");
  el("hint").textContent = notes.join(" · ");
  el("explain").textContent = {
    private:"このPCに専用ロビーを起動。最大4試合同時、BOTの自動補充なし。",
    local:"ローカル管理用ロビーを先に起動してください。",
    dev:"StartTestLobby.bat の中継が必要です。既存のプレイヤーと同じ待機列に参加します。",
    lan:"TLS証明書はロビーURLで検証し、通信はLAN内IPに接続します。",
    remote:"公開ロビーの実際の待機列に参加します。接続先とBOT数を確認してください。",
    custom:"外部は tls://host:port、同一PCは tcp://127.0.0.1:port を指定します。"
  }[el("preset").value];
}

function settings() {
  return {
    Count: Number(el("count").value), Mode: Number(el("mode").value),
    Lobby: el("lobby").value.trim(), Private: el("preset").value === "private",
    LAN: el("preset").value === "lan" ? el("lan").value.trim() : "",
    Manual: el("manual").value === "1", Seconds: Number(el("seconds").value),
    WaitSeconds: Number(el("wait").value), RampMS: Number(el("ramp").value)
  };
}
function restore(s) {
  let preset = "custom";
  if (s.Private) preset = "private";
  else if (s.LAN) preset = "lan";
  else if (s.Lobby === presets.local) preset = "local";
  else if (s.Lobby === presets.dev) preset = "dev";
  else if (s.Lobby === presets.remote) preset = "remote";
  el("preset").value = preset;
  presetChanged();
  el("lobby").value = s.Lobby;
  if (s.LAN) el("lan").value = s.LAN;
  el("count").value = s.Count;
  el("mode").value = s.Mode;
  el("manual").value = s.Manual ? "1" : "0";
  el("seconds").value = s.Seconds;
  el("wait").value = s.WaitSeconds;
  el("ramp").value = s.RampMS;
  updateHint();
}
function controls() {
  const running = Boolean(report?.Running);
  const stopping = Boolean(report?.Stopping);
  el("fields").disabled = running || busy;
  el("start").hidden = running;
  el("start").disabled = !online || busy;
  el("stop").hidden = !running;
  el("stop").disabled = busy || stopping || !online;
  el("stop").textContent = stopping ? "停止処理中…" : "全 BOT を停止";
  el("ready").hidden = !running || !report.Manual || stopping;
  el("ready").disabled = busy || !online;
  el("save").disabled = !report?.Run;
  const message = actionError || report?.Error || "";
  el("message").textContent = message;
  el("message").hidden = !message;
}

function groupOf(state) {
  if (["error","stalled"].includes(state)) return "errors";
  if (["elapsed","stopped","finished"].includes(state)) return "ended";
  if (["loading","playing"].includes(state)) return "active";
  if (state === "queued") return "queued";
  if (state === "idle") return "idle";
  return "pending";
}

function render() {
  controls();
  if (!report) return;
  const rows = report.Rows;
  const counts = {idle:0,queued:0,active:0,errors:0,ended:0,pending:0};
  const filter = el("filter").value;
  const query = el("search").value.toLowerCase().trim();
  const fragment = document.createDocumentFragment();
  const matches = new Set();
  for (const r of rows) {
    if (r.Match) matches.add(r.Match);
    const stale = ["playing","loading"].includes(r.State) && r.Stalled;
    const group = groupOf(stale ? "stalled" : r.State);
    counts[group]++;
    if (filter && group !== filter) continue;
    if (!(r.Name+" "+r.Match).toLowerCase().includes(query)) continue;
    const line = document.createElement("tr");
    const present = r.AgeMS >= 0;
    const values = [r.Name, stale ? "受信停滞" : labels[r.State], r.Match || "—", r.ID || "—",
      present ? r.HP : "—",present ? r.Kills : "—",present ? r.AgeMS : "—",r.Snapshots,
      r.Commands,r.Ack,(r.Bytes / 1000).toFixed(1),r.Invalid + " / " + r.DeltaErrors];
    for (const value of values) line.insertCell().textContent = value;
    line.cells[1].dataset.group = group;
    line.cells[2].title = r.Match;
    if (r.Invalid || r.DeltaErrors) line.cells[11].className = "alert";
    fragment.append(line);
    if (r.Error) {
      const detail = document.createElement("tr");
      const cell = detail.insertCell();
      cell.colSpan = values.length;
      cell.className = "detail";
      cell.textContent = r.Error;
      fragment.append(detail);
    }
  }
  el("total").textContent = rows.length;
  for (const id of ["idle","queued","active","ended","errors"]) el(id).textContent = counts[id];
  el("empty").hidden = fragment.childElementCount !== 0;
  el("empty").textContent = rows.length ? "該当するBOTはありません。" : "BOT を起動すると、ここに接続状況が表示されます。";
  el("clients").replaceChildren(fragment);
  if (!report.Run) return;
  const end = report.Running ? Date.now() : Date.parse(report.Ended);
  const seconds = Math.max(0,Math.floor((end - Date.parse(report.Started))/1000));
  const pad = n => String(n).padStart(2,"0");
  el("elapsed").textContent = pad(Math.floor(seconds/60))+":"+pad(seconds%60);
  const s = report.Settings;
  const mode = s.Mode === 5 ? "BR 100" : "TDM " + s.Mode + " vs " + s.Mode;
  const status = !report.Running ? "実行終了" : report.Stopping ? "停止中" : report.Manual ? "手動開始待ち" : "実行中";
  el("target").textContent = [status,mode,s.Lobby,matches.size+" 試合","接続・準備中 "+counts.pending+" 体"].join("  /  ");
}

// 直前の状態取得が完了してから次を送る。遅い応答で新しい実行を上書きしない。
let requestNumber = 0;
async function refresh() {
  const number = ++requestNumber;
  try {
    const res = await fetch("/status",{signal:AbortSignal.timeout(4000)});
    if (!res.ok) throw new Error("status");
    const next = await res.json();
    if (number !== requestNumber) return;
    if (next.Run && next.Run !== report?.Run) {
      restore(next.Settings);
      el("filter").value = "";
      el("search").value = "";
    }
    report = next;
    online = true;
    el("clock").textContent = new Date().toLocaleTimeString("ja-JP");
    render();
  } catch {
    if (number !== requestNumber) return;
    online = false;
    controls();
  }
  el("link").textContent = online ? "モニター接続中" : "更新停止・再接続中";
  el("link").parentElement.classList.toggle("off",!online);
}
async function poll() {
  if (!busy) await refresh();
  setTimeout(poll, report?.Running ? 500 : 1500);
}
async function action(name) {
  if (busy || !online) return;
  const body = {Run:report.Run};
  if (name === "start") {
    body.Settings = settings();
    const s = body.Settings;
    if (el("preset").value === "lan" && !s.LAN) {
      actionError = "LAN内の接続先IPを指定してください";
      controls();
      return;
    }
    if (!s.Private && !confirm(s.Lobby + (s.LAN ? " ("+s.LAN+")" : "") + " に "+s.Count+" 体を接続しますか？\n"+el("mode").selectedOptions[0].textContent)) return;
  }
  busy = true;
  ++requestNumber;
  actionError = "";
  controls();
  try {
    const res = await fetch("/"+name,{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body),signal:AbortSignal.timeout(6000)});
    if (!res.ok) actionError = await res.text();
  } catch {
    actionError = "操作結果を受信できませんでした。接続状態を確認してください。";
  } finally {
    await refresh();
    busy = false;
    controls();
  }
}
el("config").onsubmit = e => {e.preventDefault();action("start");};
el("stop").onclick = () => action("stop");
el("ready").onclick = () => action("ready");
el("preset").onchange = presetChanged;
el("count").oninput = updateHint;
el("mode").onchange = updateHint;
for (const b of document.querySelectorAll("[data-count]")) {
  b.onclick = () => {el("count").value = b.dataset.count;updateHint();};
}
el("search").oninput = render;
el("filter").onchange = render;
el("save").onclick = () => {
  const a = document.createElement("a");
  a.href = URL.createObjectURL(new Blob([JSON.stringify(report,null,2)],{type:"application/json"}));
  a.download = "HK-Bots-"+Date.now()+".json";
  a.click();
  setTimeout(()=>URL.revokeObjectURL(a.href),1000);
};
presetChanged();
controls();
poll();
