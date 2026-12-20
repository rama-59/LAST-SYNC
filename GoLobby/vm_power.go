// VM の起動・停止と管理操作の連携を担当するファイル。

// 設定済みVMの電源と試合ごとの利用権を管理する。空き時間の停止と次の割り当てを直列化する。
package lobby

import (
	"context"
	"errors"
	"io"
	"log"
	"os"
	"os/exec"
	"strings"
	"sync"
	"time"
)

// vmPowerは設定済みの既存VMだけを起動・停止する操作窓口。
// VM定義やディスクの削除・強制破棄・新規割り当て、認証情報の変更は行わない。
type vmPower interface {
	start(context.Context) error
	stop(context.Context) error
}

// 枠待ちだけの取消と実際の起動失敗を区別し、正常なVMへ除外期間を付けない。
var errVMSlotWait = errors.New("VM slot wait canceled")

// virshPower は virsh コマンドで VM の電源を操作する。
type virshPower struct{ cfg VMConfig }

// commandはsystem接続のvirshを期限付きで実行する。状態判定に使う出力を英語へ固定し、診断に秘密情報を含めない。
func (v *virshPower) command(ctx context.Context, args ...string) (string, error) {
	cmd := exec.CommandContext(ctx, "virsh", append([]string{"-c", "qemu:///system"}, args...)...)
	cmd.Env = append(os.Environ(), "LC_ALL=C")
	cmd.Stderr = io.Discard
	out, err := cmd.Output()
	if err != nil {
		return "", errors.New("configured VM power operation failed")
	}
	return strings.TrimSpace(string(out)), nil
}

// verifyはルーム名に対応するドメインUUIDを照合し、同名の別VMを操作することを防ぐ。
func (v *virshPower) verify(ctx context.Context) error {
	id, err := v.command(ctx, "domuuid", "hklobby-"+v.cfg.RoomID)
	if err != nil || id != v.cfg.DomainUUID {
		return errors.New("configured VM identity changed or is unavailable")
	}
	return nil
}

// stateはVMの同一性を確認してから現在の電源状態を取得する。
func (v *virshPower) state(ctx context.Context) (string, error) {
	if err := v.verify(ctx); err != nil {
		return "", err
	}
	return v.command(ctx, "domstate", v.cfg.DomainUUID)
}

// startは停止中なら起動し、固定したSSH認証で接続可能になるまで待つ。ゲームの準備完了は後続のREADYで確認する。
func (v *virshPower) start(ctx context.Context) error {
	state, err := v.state(ctx)
	if err != nil {
		return err
	}
	switch state {
	case "shut off":
		if _, err = v.command(ctx, "start", v.cfg.DomainUUID); err != nil {
			return err
		}
	case "running":
	default:
		return errors.New("configured VM is transitioning; allocation deferred")
	}
	// OSの起動完了は固定したホスト鍵を検証するSSH接続で確認する。
	// ゲームの準備完了は、その後のC++ワーカーとのREADY/ADMIT交換で確認する。
	for {
		attempt, cancel := context.WithTimeout(ctx, 5*time.Second)
		cmd := exec.CommandContext(attempt, "ssh", "-F", "/dev/null", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes", "-o", "ConnectTimeout=3", "-o", "IdentitiesOnly=yes", "-o", "UserKnownHostsFile="+v.cfg.KnownHostsFile, "-i", v.cfg.IdentityFile, v.cfg.GuestUser+"@"+v.cfg.GuestHost, "true")
		cmd.Stdout = io.Discard
		cmd.Stderr = io.Discard
		err = cmd.Run()
		cancel()
		if err == nil {
			return nil
		}
		select {
		case <-ctx.Done():
			return errors.New("configured VM did not become SSH-ready")
		case <-time.After(time.Second):
		}
	}
}

// stopは通常のシャットダウンを要求して停止完了を待つ。期限切れでも強制破棄やディスク削除は行わない。
func (v *virshPower) stop(ctx context.Context) error {
	state, err := v.state(ctx)
	if err != nil {
		return err
	}
	if state == "shut off" {
		return nil
	}
	if state != "running" && state != "in shutdown" {
		return errors.New("configured VM cannot safely shut down in its current state")
	}
	if state == "running" {
		if _, err = v.command(ctx, "shutdown", v.cfg.DomainUUID); err != nil {
			return err
		}
	}
	for {
		select {
		case <-ctx.Done():
			return errors.New("VM shutdown timed out; domain and disks retained")
		case <-time.After(time.Second):
		}
		state, err = v.state(ctx)
		if err != nil {
			return err
		}
		if state == "shut off" {
			return nil
		}
	}
}

// vmLeaseは試合ごとの利用権。C++プロセスを再利用しても、利用権の実体は毎回作り直す。
// AcquireからReleaseまでと電源停止中は同じslotを保持し、遅延停止と次の割り当ての競合を防ぐ。
type vmLease struct {
	Worker                  // 実際のワーカー。
	matchID string          // 利用している試合ID。
	owner   *vmPowerManager // 利用権を発行した電源管理。
	adminMu contextMutex    // 管理操作と RESET を直列化する。
}

// Admin は現在有効な利用権のときだけワーカーの管理 API へ要求を中継する。
func (lease *vmLease) Admin(ctx context.Context, method, path string, body []byte) (int, []byte, error) {
	// 旧試合の参照から再利用済みworkerを操作しない。RESETとも同じ利用権で直列化する。
	if !lease.adminMu.LockContext(ctx) {
		return 504, nil, ctx.Err()
	}
	defer lease.adminMu.Unlock()
	lease.owner.mu.Lock()
	isCurrent := lease.owner.active == lease
	isClosed := lease.owner.closed
	lease.owner.mu.Unlock()
	if isClosed {
		return 503, nil, errors.New("VM provider closed")
	}
	if !isCurrent {
		return 409, nil, errors.New("stale VM lease")
	}
	return forwardVMWorkerAdmin(ctx, lease.Worker, method, path, body)
}

// AdminForMatchはマップ配信も現在のVM利用権へ限定し、過去の試合からの要求を拒否する。
func (lease *vmLease) AdminForMatch(ctx context.Context, matchID, method, path string, body []byte) (int, []byte, error) {
	if matchID != lease.matchID {
		return 409, nil, errors.New("stale VM match")
	}
	return lease.Admin(ctx, method, path, body)
}

// vmPowerManagerは単一VMの利用と停止を管理する。slotが利用権、muがタイマー・世代・終了状態を保護する。
type vmPowerManager struct {
	used           bool          // 一度でも試合に使われたなら true（未使用の VM はアイドル停止しない）。
	observedState  string        // 最後に確認した電源状態（初期値 unknown）。
	lastError      string        // 最後に起きたエラー。
	provider       *VMProvider   // この VM のプロバイダー。
	control        vmPower       // 電源操作の実装。
	grace          time.Duration // 試合終了から停止までの猶予。
	slot           chan struct{} // 容量1の利用枠。試合利用と電源停止で共有する。
	done           chan struct{} // Close 時に閉じる。
	mu             sync.Mutex    // 以下を保護する。
	active         *vmLease      // 現在有効な利用権（なければ nil）。
	timer          *time.Timer   // アイドル停止のタイマー。
	idleGeneration uint64        // アイドル停止の世代。古いタイマーの発火を無視するのに使う。
	closed         bool          // Close 済みなら true。
	closeOnce      sync.Once     // Close を一度だけ行うためのもの。
	closeErr       error         // Close の結果。
}

// newVMPowerManagerは1つの利用枠を用意する。この枠を試合利用と電源停止で共有し、同時実行を防ぐ。
func newVMPowerManager(p *VMProvider, grace time.Duration, control vmPower) *vmPowerManager {
	m := &vmPowerManager{provider: p, control: control, grace: grace, slot: make(chan struct{}, 1), done: make(chan struct{}), observedState: "unknown"}
	m.slot <- struct{}{}
	return m
}

// acquireは利用枠を確保して古い停止予約を無効化し、管理情報の照合・VM起動・ワーカー準備の順に進める。
func (m *vmPowerManager) acquire(ctx context.Context, spec Spec) (Worker, error) {
	return m.acquireWithBootTimeout(ctx, spec, 90*time.Second)
}

// acquireWithBootTimeout は VM の利用枠を取り、起動期限内にワーカーを確保する。
func (m *vmPowerManager) acquireWithBootTimeout(ctx context.Context, spec Spec, bootTimeout time.Duration) (Worker, error) {
	select {
	case <-ctx.Done():
		return nil, errors.Join(errVMSlotWait, ctx.Err())
	case <-m.done:
		return nil, errors.New("VM provider closed")
	case <-m.slot:
	}
	// 停止待ちは呼出元の期限だけで管理する。起動期限は枠の取得後から数える。
	if err := ctx.Err(); err != nil {
		m.slot <- struct{}{}
		return nil, errors.Join(errVMSlotWait, err)
	}
	m.mu.Lock()
	if m.closed {
		m.mu.Unlock()
		m.slot <- struct{}{}
		return nil, errors.New("VM provider closed")
	}
	if m.timer != nil {
		m.timer.Stop()
		m.timer = nil
	}
	// Timer.Stopでは開始済みコールバックを止められないため、世代も更新して旧停止要求を無効化する。
	m.idleGeneration++
	m.mu.Unlock()
	// 途中で失敗した場合も利用枠を返す。起動だけ成功していた場合に備え、アイドル停止も予約する。
	failed := true
	defer func() {
		if failed {
			m.scheduleIdle()
			m.slot <- struct{}{}
		}
	}()
	// タイマーの無効化待ちの間に呼出元期限が切れても、起動失敗とは区別する。
	if err := ctx.Err(); err != nil {
		return nil, errors.Join(errVMSlotWait, err)
	}
	ctx, cancel := context.WithTimeout(ctx, bootTimeout)
	defer cancel()
	if err := m.provider.CheckRoom(ctx); err != nil {
		return nil, err
	}
	m.mu.Lock()
	m.used = true
	m.mu.Unlock()
	m.setPowerState("starting", "")
	if err := m.control.start(ctx); err != nil {
		m.setPowerState("unknown", "VM start failed")
		return nil, err
	}
	m.setPowerState("running", "")
	w, err := m.provider.process.Acquire(ctx, spec)
	if err != nil {
		return nil, err
	}
	lease := &vmLease{Worker: w, matchID: spec.MatchID, owner: m}
	m.mu.Lock()
	m.active = lease
	m.mu.Unlock()
	failed = false
	log.Printf("[VM] match %s ready on pinned domain", spec.MatchID)
	return lease, nil
}

// releaseは現在の利用権だけを返却可能にし、RESET後に停止猶予を設定する。古い試合からの二重解放は拒否する。
func (m *vmPowerManager) release(ctx context.Context, w Worker) error {
	lease, ok := w.(*vmLease)
	if !ok {
		return errors.New("foreign VM lease")
	}
	lease.adminMu.Lock()
	defer lease.adminMu.Unlock()
	m.mu.Lock()
	if m.active != lease {
		m.mu.Unlock()
		return errors.New("stale or duplicate VM release")
	}
	m.active = nil
	m.mu.Unlock()
	err := m.provider.process.Release(ctx, lease.Worker)
	log.Printf("[VM] match %s released; idle grace %s", lease.matchID, m.grace)
	m.scheduleIdle()
	m.slot <- struct{}{}
	return err
}

// scheduleIdleは停止予約を新しい世代番号で作り直す。開始済みの古いタイマーも、世代照合で無効と判断できる。
func (m *vmPowerManager) scheduleIdle() {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.closed || !m.used {
		return
	}
	if m.timer != nil {
		m.timer.Stop()
	}
	m.idleGeneration++
	generation := m.idleGeneration
	m.timer = time.AfterFunc(m.grace, func() { m.shutdownIdle(generation) })
}

// shutdownIdleは利用枠が空いていて予約世代も一致する場合だけ停止する。枠は電源停止が終わるまで保持する。
func (m *vmPowerManager) shutdownIdle(generation uint64) {
	select {
	case <-m.done:
		return
	case <-m.slot:
	default:
		return
	}
	defer func() { m.slot <- struct{}{} }()
	m.mu.Lock()
	// コールバック開始後に新しい試合と停止猶予が発生していた場合、古いタイマーでは停止しない。
	stale := m.closed || generation != m.idleGeneration
	m.mu.Unlock()
	if stale {
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()
	if err := m.powerOff(ctx); err != nil {
		log.Printf("[VM] idle shutdown failed; resources retained: %v", err)
	}
}

// powerOffは未予約ワーカーのSSH終了を待ち、管理APIの対応関係を再確認してからVMを停止する。
func (m *vmPowerManager) powerOff(ctx context.Context) (result error) {
	m.setPowerState("stopping", "")
	defer func() {
		if result != nil {
			m.setPowerState("unknown", "VM shutdown failed")
		}
	}()
	if err := m.provider.process.StopIdle(ctx); err != nil {
		return err
	}
	// 停止直前にも管理APIの対応関係を照合する。電源操作側ではUUIDも再確認する。
	if err := m.provider.CheckRoom(ctx); err != nil {
		return err
	}
	if err := m.control.stop(ctx); err != nil {
		return err
	}
	log.Print("[VM] pinned domain powered off; definition and disks retained")
	m.setPowerState("stopped", "")
	return nil
}

// setPowerStateは最後に確認した結果だけを記録する。管理画面の読取りで実機へ照会しない。
func (m *vmPowerManager) setPowerState(state, err string) {
	m.mu.Lock()
	m.observedState = state
	m.lastError = err
	m.mu.Unlock()
}

// closeは新規取得とタイマーを止め、利用枠の返却を待って停止する。一連の終了処理は一度だけ実行する。
func (m *vmPowerManager) close() error {
	m.closeOnce.Do(func() {
		m.mu.Lock()
		m.closed = true
		close(m.done)
		if m.timer != nil {
			m.timer.Stop()
		}
		m.mu.Unlock()
		// 呼び出し元のLobby.Closeが試合を解放してからProviderを閉じる順序を前提にする。
		ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
		defer cancel()
		select {
		case <-m.slot:
			m.mu.Lock()
			used := m.used
			m.mu.Unlock()
			if used {
				m.closeErr = m.powerOff(ctx)
			}
			m.slot <- struct{}{}
		case <-ctx.Done():
			m.closeErr = errors.New("active VM lease was not released before close")
		}
		if err := m.provider.process.Close(); m.closeErr == nil {
			m.closeErr = err
		}
	})
	return m.closeErr
}
