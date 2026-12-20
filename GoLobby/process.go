// ローカルのバトルワーカープロセスの起動、割り当てと解放を担当するファイル。

// C++ワーカーを子プロセスとして管理し、標準入出力の行プロトコルで準備・参加許可・解放を行う。
// コマンドの書き込み完了と、ワーカーが返すACK（処理完了応答）は別々に確認する。
package lobby

import (
	"bufio"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
)

// ProcessConfigは子プロセスの起動条件と通知先。各スロットにはBasePortから連番のUDPポートを割り当てる。
type ProcessConfig struct {
	Executable      string   // ワーカー（バトルサーバー）の実行ファイル。
	Args            []string // 実行ファイルへ渡す引数。
	Directory, Host string   // Directory: 作業ディレクトリ、Host: クライアントへ通知する接続先ホスト。
	BasePort, Count int      // BasePort: 最初のスロットの UDP ポート、Count: スロット数（同時に動かせるワーカー数）。
}

// processSlotは1試合分の利用枠。busyを解除するまでは、同じワーカーを別試合へ渡さない。
type processSlot struct {
	worker *processWorker // このスロットのワーカー（未起動なら nil）。
	busy   bool           // 試合に貸し出し中なら true。
}

// LocalProviderはプロセスの起動・再利用と空き待ちを管理し、ワーカー通知をLobbyへ中継する。
type LocalProvider struct {
	mu      sync.Mutex     // 以下を保護する。
	cfg     ProcessConfig  // 起動設定。
	slots   []processSlot  // ワーカーの利用枠。
	events  chan Event     // ワーカーからの通知をロビーへ渡すチャネル。
	changed chan struct{}  // スロットが空いたことを待機中の Acquire へ知らせる。
	done    chan struct{}  // Close 時に閉じる。
	closed  bool           // Close 済みなら true。
	wg      sync.WaitGroup // ワーカー監視の goroutine の終了待ち。
}

// NewLocalProviderは起動設定とUDPポート範囲を検証して空きスロットを用意する。子プロセスはAcquire時に起動する。
func NewLocalProvider(cfg ProcessConfig) (*LocalProvider, error) {
	if cfg.Executable == "" || !validHost(cfg.Host) || cfg.BasePort < 1 || cfg.Count < 1 || cfg.Count > 65535 || cfg.BasePort > 65535 || cfg.BasePort+cfg.Count-1 > 65535 {
		return nil, errors.New("invalid local provider configuration")
	}
	if strings.ContainsAny(cfg.Executable, `/\`) {
		absolute, err := filepath.Abs(cfg.Executable)
		if err != nil {
			return nil, errors.New("invalid worker executable path")
		}
		cfg.Executable = absolute
	}
	return &LocalProvider{cfg: cfg, slots: make([]processSlot, cfg.Count), events: make(chan Event, 256), changed: make(chan struct{}), done: make(chan struct{})}, nil
}

// Eventsはワーカーから届く試合イベントを読み取り専用チャネルとして公開する。
func (p *LocalProvider) Events() <-chan Event { return p.events }

// notifyLockedは現在待機している全Acquireへ空き状況の変化を知らせ、次回待機用のチャネルへ切り替える。
func (p *LocalProvider) notifyLocked() {
	close(p.changed)
	p.changed = make(chan struct{})
}

// Acquireは空きスロットを予約し、既存プロセスの再利用または起動後、対象試合のREADY応答まで待つ。
func (p *LocalProvider) Acquire(ctx context.Context, s Spec) (Worker, error) {
	if !identifier(s.MatchID) || (s.MapID != "" && !identifier(s.MapID)) {
		return nil, errors.New("invalid match ID")
	}
	if s.AOI != nil && !s.AOI.valid() {
		return nil, errors.New("invalid worker AOI configuration")
	}
	if s.Mode > 5 || (s.Mode != 0 && (s.MapID == "" || s.Capacity != capacityForMode(s.Mode))) {
		return nil, errors.New("invalid worker game mode")
	}
	line := fmt.Sprintf("lobby-prepare %s %d %d %d %d %d", s.MatchID, s.Initial, s.Capacity, s.Wait.Milliseconds(), s.Extension.Milliseconds(), s.Load.Milliseconds())
	if s.MapID != "" {
		line += " " + s.MapID
	}
	if s.Mode != 0 {
		line += " mode=" + strconv.Itoa(int(s.Mode))
	}
	if s.AOI != nil {
		data, err := json.Marshal(s.AOI)
		if err != nil {
			return nil, errors.New("cannot encode worker AOI configuration")
		}
		line += " aoi=" + base64.RawURLEncoding.EncodeToString(data)
	}
	for {
		p.mu.Lock()
		if p.closed {
			p.mu.Unlock()
			return nil, errors.New("provider closed")
		}
		index := -1
		for i := range p.slots {
			if !p.slots[i].busy {
				index = i
				p.slots[i].busy = true
				break
			}
		}
		// 空き確認と同じロック区間で通知先を控え、解放通知が待機開始直前に届いても取りこぼさない。
		changed := p.changed
		p.mu.Unlock()
		if index < 0 {
			select {
			case <-ctx.Done():
				return nil, ctx.Err()
			case <-changed:
				continue
			}
		}
		p.mu.Lock()
		w := p.slots[index].worker
		p.mu.Unlock()
		if w == nil || w.isDead() {
			var err error
			w, err = p.start(index)
			if err != nil {
				p.free(index, nil)
				return nil, errors.New("worker launch failed")
			}
			p.mu.Lock()
			p.slots[index].worker = w
			p.mu.Unlock()
		}
		w.adminLeaseMu.Lock()
		w.mu.Lock()
		w.match = s.MatchID
		w.mu.Unlock()
		err := w.command(ctx, line, "READY "+s.MatchID)
		w.adminLeaseMu.Unlock()
		if err != nil {
			w.kill()
			p.free(index, nil)
			return nil, errors.New("worker prepare failed")
		}
		return w, nil
	}
}

// freeは指定スロットを空きへ戻す。ワーカーを残す場合は次の試合で再利用し、待機中のAcquireを起こす。
func (p *LocalProvider) free(index int, w *processWorker) {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.slots[index] = processSlot{worker: w}
	p.notifyLocked()
}

// ReleaseはRESET応答を受け取ってから再利用を許可する。失敗したプロセスは破棄してスロットを返す。
func (p *LocalProvider) Release(ctx context.Context, worker Worker) error {
	w, ok := worker.(*processWorker)
	if !ok || w.owner != p {
		return errors.New("foreign worker")
	}
	w.adminLeaseMu.Lock()
	defer w.adminLeaseMu.Unlock()
	err := w.command(ctx, "lobby-reset", "RESET")
	if err != nil {
		w.kill()
		p.free(w.index, nil)
	} else {
		w.mu.Lock()
		w.match = ""
		w.mu.Unlock()
		p.free(w.index, w)
	}
	return err
}

// Closeは割り当て待ちを解除して全ワーカーを停止し、標準出力の監視goroutineの終了まで待つ。
func (p *LocalProvider) Close() error {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return nil
	}
	p.closed = true
	close(p.done)
	p.notifyLocked()
	for _, s := range p.slots {
		if s.worker != nil {
			s.worker.kill()
		}
	}
	p.mu.Unlock()
	p.wg.Wait()
	return nil
}

// StopIdleは予約のないワーカーだけを終了する。VM側はAcquireとの同時実行を防ぎ、
// SSHストリームの終了を確認してから電源停止へ進む。
func (p *LocalProvider) StopIdle(ctx context.Context) error {
	p.mu.Lock()
	for _, slot := range p.slots {
		if slot.busy {
			p.mu.Unlock()
			return errors.New("worker is still reserved")
		}
	}
	var workers []*processWorker
	for index, slot := range p.slots {
		if slot.worker != nil {
			workers = append(workers, slot.worker)
			p.slots[index].worker = nil
		}
	}
	p.mu.Unlock()
	for _, worker := range workers {
		_ = worker.stdin.Close()
		select {
		case <-worker.done:
		case <-ctx.Done():
			worker.kill()
			return errors.New("idle worker stream did not close")
		}
	}
	return nil
}

// processWorkerは1子プロセスとACK待ちを所有する。commandMuはコマンド順序、waitMuは応答待ち表を保護する。
type processWorker struct {
	adminLeaseMu contextMutex                     // 管理 API の中継を試合の切り替えと直列化する。
	adminMu      sync.Mutex                       // adminReplies を保護する。
	adminReplies map[string]chan workerAdminReply // 管理要求ID→応答を受け取るチャネル。
	owner        *LocalProvider                   // このワーカーを持つプロバイダー。
	index, port  int                              // index: スロット番号、port: UDP ポート。
	host         string                           // クライアントへ通知する接続先ホスト。
	cmd          *exec.Cmd                        // 子プロセス。
	stdin        io.WriteCloser                   // 子プロセスへのコマンド送信先（標準入力）。
	mu           sync.Mutex                       // match・dead を保護する。
	match        string                           // 担当中の試合ID。
	dead         bool                             // 子プロセスが終了したなら true。
	commandMu    sync.Mutex                       // コマンドの送信順を直列化する。
	waitMu       sync.Mutex                       // waits を保護する。
	waits        map[string]chan struct{}         // 応答待ちのキー→応答時に閉じるチャネル。
	done         chan struct{}                    // 子プロセスの終了時に閉じる。
}

// startはスロット専用ポートを引数へ展開して起動し、標準出力の監視と終了通知を別goroutineで行う。
func (p *LocalProvider) start(index int) (*processWorker, error) {
	args := make([]string, len(p.cfg.Args))
	for i, a := range p.cfg.Args {
		args[i] = strings.ReplaceAll(a, "{port}", strconv.Itoa(p.cfg.BasePort+index))
	}
	cmd := exec.Command(p.cfg.Executable, args...)
	cmd.Dir = p.cfg.Directory
	in, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		in.Close()
		return nil, err
	}
	// 診断出力に秘密値が混ざる可能性があるため、標準エラーは破棄し、標準出力も規定の行だけを解析する。
	cmd.Stderr = io.Discard
	w := &processWorker{owner: p, index: index, host: p.cfg.Host, port: p.cfg.BasePort + index, cmd: cmd, stdin: in, waits: map[string]chan struct{}{}, done: make(chan struct{})}
	if err = cmd.Start(); err != nil {
		in.Close()
		out.Close()
		return nil, err
	}
	p.wg.Add(1)
	go func() {
		defer p.wg.Done()
		scanner := bufio.NewScanner(out)
		scanner.Buffer(make([]byte, 4096), 512*1024)
		for scanner.Scan() {
			w.readLine(scanner.Text())
		}
		// 通知ストリームを失うとREADYやRESETを確認できないため、ワーカーを再利用せず終了する。
		w.kill()
		_ = cmd.Wait()
		w.mu.Lock()
		w.dead = true
		id := w.match
		close(w.done)
		w.mu.Unlock()
		w.emit(Event{MatchID: id, Kind: "DEAD"})
	}()
	return w, nil
}

// Endpointはクライアントへ通知するUDP接続先を返す。VM利用時は内部ゲストIPではなく設定された公開先になる。
func (w *processWorker) Endpoint() (string, int) { return w.host, w.port }

// isDeadは監視goroutineが記録した終了状態を、同じmutexで保護して読み取る。
func (w *processWorker) isDead() bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.dead
}

// killは子プロセスを強制終了し、標準入力を閉じて保留中の書き込みも解除する。
func (w *processWorker) kill() {
	if w.cmd.Process != nil {
		_ = w.cmd.Process.Kill()
	}
	_ = w.stdin.Close()
}

// Admitは参加者ID・秘密トークン・初期参加フラグを送り、同じ試合と参加者のADMIT応答を待つ。
func (w *processWorker) Admit(ctx context.Context, member, token string, initial bool) error {
	if !identifier(member) || !hexToken(token, 32) {
		return errors.New("invalid admission")
	}
	w.mu.Lock()
	id := w.match
	w.mu.Unlock()
	flag := "0"
	if initial {
		flag = "1"
	}
	return w.command(ctx, "lobby-admit "+member+" "+token+" "+flag, "ADMIT "+id+" "+member)
}

// Revokeは参加者の許可を取り消し、同じ試合と参加者のREVOKE応答を待ってから返る。
func (w *processWorker) Revoke(ctx context.Context, member string) error {
	if !identifier(member) {
		return errors.New("invalid member")
	}
	w.mu.Lock()
	id := w.match
	w.mu.Unlock()
	return w.command(ctx, "lobby-revoke "+member, "REVOKE "+id+" "+member)
}

// commandはコマンドを直列化し、送信と対応ACKを期限付きで待つ。ACK待ちは送信前に登録して即時応答の取りこぼしを防ぐ。
func (w *processWorker) command(ctx context.Context, line, ack string) error {
	w.commandMu.Lock()
	defer w.commandMu.Unlock()
	if err := ctx.Err(); err != nil {
		return err
	}
	// 応答が送信直後に戻る場合に備え、書き込みより先にACK待ちを登録する。
	done := make(chan struct{})
	if ack != "" {
		w.waitMu.Lock()
		w.waits[ack] = done
		w.waitMu.Unlock()
		defer func() {
			w.waitMu.Lock()
			delete(w.waits, ack)
			w.waitMu.Unlock()
		}()
	}
	// 子プロセスが読み取りを停止してもロビーロックを保持し続けないよう、書き込みを別goroutineへ分ける。
	written := make(chan error, 1)
	go func() {
		_, err := io.WriteString(w.stdin, line+"\n")
		written <- err
	}()
	select {
	case err := <-written:
		if err != nil {
			return errors.New("worker command failed")
		}
	case <-ctx.Done():
		w.kill()
		return ctx.Err()
	case <-w.done:
		return errors.New("worker exited")
	}
	if ack == "" {
		return nil
	}
	select {
	case <-done:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	case <-w.done:
		return errors.New("worker exited")
	}
}

// acknowledgeは完全一致するACK待ちを一度だけ完了させる。別の試合・参加者や重複応答では待機を解除しない。
func (w *processWorker) acknowledge(key string) {
	w.waitMu.Lock()
	defer w.waitMu.Unlock()
	if ch := w.waits[key]; ch != nil {
		delete(w.waits, key)
		close(ch)
	}
}

// emitは試合イベントをProviderへ渡す。Provider終了時は送信待ちを解除して監視処理を終えられるようにする。
func (w *processWorker) emit(e Event) {
	select {
	case w.owner.events <- e:
	case <-w.owner.done:
	}
}

// readLineはHKLOBBY行の種別と引数を検証し、コマンド応答と非同期の戦闘イベントへ振り分ける。
func (w *processWorker) readLine(line string) {
	if w.readAdminLine(line) {
		return
	}
	f := strings.Fields(line)
	if len(f) < 2 || f[0] != "HKLOBBY" {
		return
	}
	if f[1] == "RESET" && len(f) == 2 {
		w.acknowledge("RESET")
		return
	}
	if len(f) < 3 || !identifier(f[2]) {
		return
	}
	id := f[2]
	switch f[1] {
	case "ACTIVITY":
		w.readActivityLine(f)
	case "READY":
		if len(f) == 3 {
			w.acknowledge("READY " + id)
		}
	case "ADMIT", "REVOKE":
		if len(f) == 4 && identifier(f[3]) {
			w.acknowledge(f[1] + " " + id + " " + f[3])
		}
	case "JOIN":
		if len(f) == 5 && identifier(f[3]) {
			if _, err := strconv.ParseUint(f[4], 10, 32); err == nil {
				w.emit(Event{id, "JOIN", f[3], f[4]})
			}
		}
	case "LEFT":
		if len(f) == 4 && identifier(f[3]) {
			w.emit(Event{id, "LEFT", f[3], ""})
		}
	case "START", "CANCEL":
		if len(f) == 3 {
			w.emit(Event{MatchID: id, Kind: f[1]})
		}
	case "RESULT":
		if len(f) >= 3 {
			w.emit(Event{MatchID: id, Kind: "RESULT", Detail: strings.Join(f[3:], " ")})
		}
	}
}

// identifierは行プロトコルの識別子を1～64文字の英数字・ハイフンに制限し、引数境界の混入を防ぐ。
func identifier(s string) bool {
	if len(s) < 1 || len(s) > 64 {
		return false // 長さが1〜64文字の範囲外。
	}
	for _, r := range s {
		if !(r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' || r == '-') {
			return false // 英数字・ハイフン以外の文字が含まれている。
		}
	}
	return true
}

// hexTokenは秘密トークンが指定文字数の小文字16進表現であることを確認する。
func hexToken(s string, n int) bool {
	if len(s) != n {
		return false // 長さが違う。
	}
	for _, r := range s {
		if !(r >= '0' && r <= '9' || r >= 'a' && r <= 'f') {
			return false // 小文字16進以外の文字が含まれている。
		}
	}
	return true
}
