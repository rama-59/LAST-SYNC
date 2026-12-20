// 複数 VM の設定検証とワーカーの割り当てを担当するファイル。

package lobby

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"os"
	"sort"
	"sync"
	"time"
)

// LoadVMConfigsは旧単一オブジェクトと配列を同じ厳格JSON規則で読み込む。
func LoadVMConfigs(path string) ([]VMConfig, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, errors.New("cannot open VM pool configuration")
	}
	defer f.Close()
	// 上限より一バイト多く読み、設定ファイルが大きすぎる場合を判別する。
	data, err := io.ReadAll(io.LimitReader(f, 65537))
	if err != nil || len(data) > 65536 {
		return nil, errors.New("VM pool configuration size")
	}
	data = bytes.TrimSpace(data)
	configs := []VMConfig{}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	// 旧形式の単一設定も配列にそろえて、共通の検証へ渡す。
	if len(data) > 0 && data[0] == '[' {
		err = decoder.Decode(&configs)
	} else {
		var one VMConfig
		err = decoder.Decode(&one)
		configs = append(configs, one)
	}
	if err != nil || decoder.Decode(new(any)) != io.EOF {
		return nil, errors.New("invalid VM pool JSON")
	}
	if err = validateVMPool(configs); err != nil {
		return nil, err
	}
	return configs, nil
}

// validateVMPoolは1〜9台の一意なルーム/ゲスト/公開ポート/UUIDだけを受け付ける。
func validateVMPool(configs []VMConfig) error {
	if len(configs) < 1 || len(configs) > 9 {
		return errors.New("VM pool requires 1..9 slots")
	}
	return validateFleetSlots(configs)
}

// vmPoolNode はプール内の VM 1台。
type vmPoolNode struct {
	started   time.Time
	mode      byte
	cfg       VMConfig   // VM の設定。
	provider  Provider   // この VM のプロバイダー。
	busy      bool       // 試合に貸し出し中なら true。
	matchID   string     // 担当中の試合ID。
	lease     *poolLease // 貸し出し中の利用権。
	cooldown  time.Time  // 起動失敗後、この時刻まで割り当てを控える。
	lastError string     // 最後に起きたエラー。
}

// VMPoolはVMごとの既存provider/power managerを所有し、番号順の予約だけを一元管理する。
type VMPool struct {
	limits                map[string]int
	limitsPath            string
	history               []FleetSlot
	dedicated             bool
	mu                    sync.Mutex         // 以下を保護する。
	nodes                 []vmPoolNode       // プール内の VM。
	events                chan Event         // 各 VM の通知をまとめてロビーへ渡すチャネル。
	changed               chan struct{}      // VM が空いたことを待機中の Acquire へ知らせる。
	ctx                   context.Context    // プール全体の寿命を表す context。
	cancel                context.CancelFunc // ctx を取り消す。
	closed                bool               // Close 済みなら true。
	wg, fanWG             sync.WaitGroup     // wg: 割り当て・解放処理の終了待ち、fanWG: 通知の中継 goroutine の終了待ち。
	once                  sync.Once          // Close を一度だけ行うためのもの。
	closeErr              error              // Close の結果。
	now                   func() time.Time   // 現在時刻を返す関数（テストで差し替える）。
	bootTimeout, cooldown time.Duration      // bootTimeout: VM 起動の期限、cooldown: 起動失敗後に割り当てを控える時間。
}

// NewVMPoolは設定検証と所有構造の生成だけを行う。VM接続・起動はAcquireまで行わない。
func NewVMPool(configs []VMConfig) (*VMPool, error) {
	if err := validateVMPool(configs); err != nil {
		return nil, err
	}
	nodes := []vmPoolNode{}
	for _, cfg := range configs {
		provider, err := NewVMProvider(cfg)
		if err != nil {
			// 構築失敗時はまだVM利用権がない。power.Closeによる実機停止は呼ばない。
			for _, node := range nodes {
				p := node.provider.(*VMProvider)
				p.process.Close()
				p.client.CloseIdleConnections()
			}
			return nil, err
		}
		nodes = append(nodes, vmPoolNode{cfg: cfg, provider: provider})
	}
	return newVMPool(nodes), nil
}

// newVMPoolはモックproviderも同じ予約処理で検証できる内部構築点。
func newVMPool(nodes []vmPoolNode) *VMPool {
	sort.SliceStable(nodes, func(i, j int) bool { return nodes[i].cfg.PublicPort < nodes[j].cfg.PublicPort })
	ctx, cancel := context.WithCancel(context.Background())
	p := &VMPool{nodes: nodes, events: make(chan Event, 256), changed: make(chan struct{}), ctx: ctx, cancel: cancel, now: time.Now, bootTimeout: 90 * time.Second, cooldown: 5 * time.Minute}
	p.limits = defaultFleetLimits(nodes)
	for _, node := range nodes {
		if node.cfg.VMID != "" {
			p.dedicated = true
		}
	}
	for _, node := range nodes {
		events := node.provider.Events()
		p.fanWG.Add(1)
		go func() {
			defer p.fanWG.Done()
			for {
				select {
				case <-p.ctx.Done():
					return
				case event, ok := <-events:
					if !ok {
						return
					}
					select {
					case p.events <- event:
					case <-p.ctx.Done():
						return
					}
				}
			}
		}()
	}
	return p
}

// notifyLockedは予約状況の変化をすべての待機Acquireへ通知する。
func (p *VMPool) notifyLocked() { close(p.changed); p.changed = make(chan struct{}) }

// EventsはVMをまたいでも元のmatch_idを保持するイベントを返す。
func (p *VMPool) Events() <-chan Event { return p.events }

// Acquireは予約を不可分に行い、起動/SSH/READYを各VM最大90秒で待つ。失敗VMは5分除外する。
func (p *VMPool) Acquire(ctx context.Context, spec Spec) (Worker, error) {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return nil, errors.New("VM pool closed")
	}
	p.wg.Add(1)
	p.mu.Unlock()
	defer p.wg.Done()
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	stop := context.AfterFunc(p.ctx, cancel)
	defer stop()
	for {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		p.mu.Lock()
		index, busy := p.nextSlotLocked(spec.Mode)
		if index >= 0 {
			node := &p.nodes[index]
			node.busy = true
			node.matchID = spec.MatchID
			node.mode = spec.Mode
			node.started = p.now()
		}
		changed := p.changed
		p.mu.Unlock()
		if index < 0 {
			if !busy {
				return nil, errors.New("all VM slots unavailable or cooling down")
			}
			select {
			case <-ctx.Done():
				return nil, ctx.Err()
			case <-changed:
				continue
			}
		}
		var worker Worker
		var err error
		if provider, ok := p.nodes[index].provider.(interface {
			acquireWithBootTimeout(context.Context, Spec, time.Duration) (Worker, error)
		}); ok {
			// VM自身が停止用slotを管理する場合、起動期限の開始もその所有者へ委譲する。
			worker, err = provider.acquireWithBootTimeout(ctx, spec, p.bootTimeout)
		} else {
			attempt, finish := context.WithTimeout(ctx, p.bootTimeout)
			worker, err = p.nodes[index].provider.Acquire(attempt, spec)
			finish()
		}
		if err == nil && ctx.Err() != nil {
			cleanup, done := context.WithTimeout(context.Background(), 3*time.Second)
			p.nodes[index].provider.Release(cleanup, worker)
			done()
			err = ctx.Err()
		}
		p.mu.Lock()
		node := &p.nodes[index]
		if err != nil {
			node.busy = false
			node.matchID = ""
			if !errors.Is(ctx.Err(), context.Canceled) {
				if !errors.Is(err, errVMSlotWait) {
					node.cooldown = p.now().Add(p.cooldown)
					node.lastError = "start or READY failed"
				}
			}
			p.notifyLocked()
			p.mu.Unlock()
			continue
		}
		lease := &poolLease{Worker: worker, owner: p, index: index, matchID: spec.MatchID}
		node.lease = lease
		node.lastError = ""
		p.mu.Unlock()
		return lease, nil
	}
}

// Releaseは同じ利用権を一度だけRESETし、失敗は該当VMだけの除外状態にする。
func (p *VMPool) Release(ctx context.Context, worker Worker) error {
	lease, ok := worker.(*poolLease)
	if !ok || lease.owner != p {
		return errors.New("foreign pool lease")
	}
	// 返却は呼出元期限が切れても放棄せず、先行する期限付き管理操作の終了後にRESET/破棄まで進める。
	lease.mu.Lock()
	defer lease.mu.Unlock()
	p.mu.Lock()
	if p.closed || p.nodes[lease.index].lease != lease {
		p.mu.Unlock()
		return errors.New("stale pool lease")
	}
	p.wg.Add(1)
	p.mu.Unlock()
	defer p.wg.Done()
	err := p.nodes[lease.index].provider.Release(ctx, lease.Worker)
	p.mu.Lock()
	node := &p.nodes[lease.index]
	p.finishHistoryLocked(lease.index)
	node.lease = nil
	node.matchID = ""
	node.busy = false
	if err != nil {
		node.cooldown = p.now().Add(p.cooldown)
		node.lastError = "worker RESET failed"
	}
	p.notifyLocked()
	p.mu.Unlock()
	return err
}

// Closeは取得を取消してから各VMを独立に閉じ、失敗を集約する。
func (p *VMPool) Close() error {
	p.once.Do(func() {
		p.mu.Lock()
		p.closed = true
		p.cancel()
		p.notifyLocked()
		p.mu.Unlock()
		p.wg.Wait()
		// Closeが先行して外部Releaseを止めた場合は、ここが残る利用権の回収責任を引き取る。
		var closing sync.WaitGroup
		results := make(chan error, len(p.nodes))
		for i := range p.nodes {
			index := i
			closing.Add(1)
			go func() {
				defer closing.Done()
				node := &p.nodes[index]
				var releaseErr error
				if lease := node.lease; lease != nil {
					lease.mu.Lock()
					ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
					releaseErr = node.provider.Release(ctx, lease.Worker)
					cancel()
					p.mu.Lock()
					p.finishHistoryLocked(index)
					node.lease = nil
					node.busy = false
					node.matchID = ""
					p.mu.Unlock()
					lease.mu.Unlock()
				}
				results <- errors.Join(releaseErr, node.provider.Close())
			}()
		}
		closing.Wait()
		close(results)
		for err := range results {
			p.closeErr = errors.Join(p.closeErr, err)
		}
		p.fanWG.Wait()
		close(p.events)
	})
	return p.closeErr
}

// poolLease はプール内の VM 1台の試合ごとの利用権。
type poolLease struct {
	Worker               // 実際のワーカー。
	owner   *VMPool      // 利用権を発行したプール。
	index   int          // プール内の VM の番号。
	matchID string       // 利用している試合ID。
	mu      contextMutex // 管理操作と解放を直列化する。
}

// VMIDは設定順と独立した固定ルームIDを管理者向け識別子として返す。
func (l *poolLease) VMID() string { return l.owner.nodes[l.index].cfg.RoomID }

// currentは解放済みの利用権を新しい試合へ転用させない。
func (l *poolLease) current() bool {
	l.owner.mu.Lock()
	defer l.owner.mu.Unlock()
	return !l.owner.closed && l.owner.nodes[l.index].lease == l
}

// Admitは利用権とRESETを直列化してから入場券を発行する。
func (l *poolLease) Admit(ctx context.Context, id, token string, initial bool) error {
	if !l.mu.LockContext(ctx) {
		return ctx.Err()
	}
	defer l.mu.Unlock()
	if !l.current() {
		return errors.New("stale pool lease")
	}
	return l.Worker.Admit(ctx, id, token, initial)
}

// Revokeは同じ試合の利用権だけを失効させる。
func (l *poolLease) Revoke(ctx context.Context, id string) error {
	if !l.mu.LockContext(ctx) {
		return ctx.Err()
	}
	defer l.mu.Unlock()
	if !l.current() {
		return errors.New("stale pool lease")
	}
	return l.Worker.Revoke(ctx, id)
}

// Adminは呼出元が保持する試合IDで管理操作を固定する。
func (l *poolLease) Admin(ctx context.Context, method, path string, body []byte) (int, []byte, error) {
	return l.AdminForMatch(ctx, l.matchID, method, path, body)
}

// AdminForMatchは配信/監視/設定変更を同じVMと試合に固定し、解放と競合させない。
func (l *poolLease) AdminForMatch(ctx context.Context, matchID, method, path string, body []byte) (int, []byte, error) {
	if !l.mu.LockContext(ctx) {
		return 504, nil, ctx.Err()
	}
	defer l.mu.Unlock()
	if matchID != l.matchID || !l.current() {
		return 409, nil, errors.New("stale pool target")
	}
	if scoped, ok := l.Worker.(interface {
		AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
	}); ok {
		return scoped.AdminForMatch(ctx, matchID, method, path, body)
	}
	return forwardVMWorkerAdmin(ctx, l.Worker, method, path, body)
}
