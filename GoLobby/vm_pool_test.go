// 複数 VM の設定検証とワーカーの割り当てを検証するテスト。

package lobby

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type poolTestProvider struct {
	mu                         sync.Mutex
	events                     chan Event
	fail, releaseFail          bool
	wait                       <-chan struct{}
	closeStarted               chan struct{}
	closeWait                  <-chan struct{}
	acquired, released, closed int
	deadline                   time.Duration
}
type poolTestWorker struct{ testAdminWorker }

func (p *poolTestProvider) Acquire(ctx context.Context, _ Spec) (Worker, error) {
	p.mu.Lock()
	p.acquired++
	fail := p.fail
	deadline, _ := ctx.Deadline()
	p.deadline = time.Until(deadline)
	p.mu.Unlock()
	if p.wait != nil {
		select {
		case <-p.wait:
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}
	if fail {
		return nil, errors.New("synthetic boot failure")
	}
	return &poolTestWorker{}, nil
}
func (p *poolTestProvider) Release(context.Context, Worker) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.released++
	if p.releaseFail {
		return errors.New("synthetic reset failure")
	}
	return nil
}
func (p *poolTestProvider) Events() <-chan Event { return p.events }
func (p *poolTestProvider) Close() error {
	p.mu.Lock()
	p.closed++
	p.mu.Unlock()
	if p.closeStarted != nil {
		p.closeStarted <- struct{}{}
	}
	if p.closeWait != nil {
		<-p.closeWait
	}
	return nil
}
func poolNode(id string, port int) *poolTestProvider {
	return &poolTestProvider{events: make(chan Event, 16)}
}
func nodeConfig(id string, port int, p Provider) vmPoolNode {
	return vmPoolNode{cfg: VMConfig{RoomID: id, PublicPort: port}, provider: p}
}

// TestVMPoolPriorityReservationsAndStaleLeaseは3枠の不可分予約と旧利用権拒否を確認する。
func TestVMPoolPriorityReservationsAndStaleLease(t *testing.T) {
	first, second, third := poolNode("one", 55001), poolNode("two", 55002), poolNode("three", 55003)
	p := newVMPool([]vmPoolNode{nodeConfig("three", 55003, third), nodeConfig("one", 55001, first), nodeConfig("two", 55002, second)})
	defer p.Close()
	a, err := p.Acquire(context.Background(), powerSpec("a"))
	if err != nil || a.(*poolLease).VMID() != "one" {
		t.Fatal("port priority")
	}
	var wg sync.WaitGroup
	out := make(chan Worker, 2)
	for _, id := range []string{"b", "c"} {
		id := id
		wg.Add(1)
		go func() {
			defer wg.Done()
			w, err := p.Acquire(context.Background(), powerSpec(id))
			if err != nil {
				t.Error(err)
			}
			out <- w
		}()
	}
	wg.Wait()
	b, c := <-out, <-out
	if b.(*poolLease).VMID() == c.(*poolLease).VMID() {
		t.Fatal("double allocation")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Millisecond)
	defer cancel()
	if _, err := p.Acquire(ctx, powerSpec("full")); err == nil {
		t.Fatal("fourth allocation")
	}
	if err := p.Release(context.Background(), a); err != nil {
		t.Fatal(err)
	}
	again, err := p.Acquire(context.Background(), powerSpec("again"))
	if err != nil || again.(*poolLease).VMID() != "one" {
		t.Fatal("reuse")
	}
	if err := p.Release(context.Background(), a); err == nil {
		t.Fatal("duplicate release")
	}
	if code, _, _ := a.(*poolLease).Admin(context.Background(), "GET", "/v1/state", nil); code != 409 {
		t.Fatal("stale admin")
	}
	for _, w := range []Worker{b, c, again} {
		if err := p.Release(context.Background(), w); err != nil {
			t.Fatal(err)
		}
	}
	if first.deadline > 90*time.Second || first.deadline < 89*time.Second {
		t.Fatal("boot deadline")
	}
}

// TestVMPoolFailoverCooldownAndTimeoutは起動失敗の隔離、再試行抑制、全滅、期限切れを再現する。
func TestVMPoolFailoverCooldownAndTimeout(t *testing.T) {
	first, second := poolNode("one", 55001), poolNode("two", 55002)
	first.fail = true
	p := newVMPool([]vmPoolNode{nodeConfig("one", 55001, first), nodeConfig("two", 55002, second)})
	defer p.Close()
	now := time.Now()
	p.now = func() time.Time { return now }
	w, err := p.Acquire(context.Background(), powerSpec("fallback"))
	if err != nil || w.(*poolLease).VMID() != "two" {
		t.Fatal("fallback")
	}
	p.Release(context.Background(), w)
	first.fail = false
	second.fail = true
	if _, err := p.Acquire(context.Background(), powerSpec("all-failed")); err == nil {
		t.Fatal("all failed")
	}
	if first.acquired != 1 {
		t.Fatal("cooldown ignored")
	}
	now = now.Add(5*time.Minute + time.Second)
	w, err = p.Acquire(context.Background(), powerSpec("recovered"))
	if err != nil || w.(*poolLease).VMID() != "one" {
		t.Fatal("cooldown expiry")
	}
	p.Release(context.Background(), w)
	first.wait = make(chan struct{})
	p.bootTimeout = 10 * time.Millisecond
	if _, err := p.Acquire(context.Background(), powerSpec("timed-out")); err == nil {
		t.Fatal("boot timeout")
	}
}

// TestVMPoolCloseOwnsLeasesAndParallelShutdownはClose/Release競合でもRESETし、後続VMを前の終了待ちにしない。
func TestVMPoolCloseOwnsLeasesAndParallelShutdown(t *testing.T) {
	gate := make(chan struct{})
	started := make(chan struct{}, 2)
	a, b := poolNode("one", 55001), poolNode("two", 55002)
	for _, provider := range []*poolTestProvider{a, b} {
		provider.closeStarted = started
		provider.closeWait = gate
	}
	p := newVMPool([]vmPoolNode{nodeConfig("one", 55001, a), nodeConfig("two", 55002, b)})
	first, _ := p.Acquire(context.Background(), powerSpec("first"))
	p.Acquire(context.Background(), powerSpec("second"))
	done := make(chan error, 1)
	go func() { done <- p.Close() }()
	for i := 0; i < 2; i++ {
		select {
		case <-started:
		case <-time.After(time.Second):
			close(gate)
			t.Fatal("sequential close")
		}
	}
	if err := p.Release(context.Background(), first); err == nil {
		t.Fatal("closed lease accepted")
	}
	close(gate)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	for _, provider := range []*poolTestProvider{a, b} {
		if provider.released != 1 || provider.closed != 1 {
			t.Fatal("lease cleanup")
		}
	}
}

// TestVMPoolConfigurationCompatibilityは旧単一JSONと配列、重複と許可範囲の拒否を検証する。
func TestVMPoolConfigurationCompatibility(t *testing.T) {
	cfg := VMConfig{RoomID: strings.Repeat("a", 16), GuestHost: "192.168.122.10", PublicPort: 55001}
	path := filepath.Join(t.TempDir(), "vms.json")
	one, _ := json.Marshal(cfg)
	os.WriteFile(path, one, 0600)
	configs, err := LoadVMConfigs(path)
	if err != nil || len(configs) != 1 {
		t.Fatal("legacy JSON")
	}
	next := cfg
	next.RoomID = strings.Repeat("b", 16)
	next.GuestHost = "192.168.122.11"
	next.PublicPort = 55009
	all, _ := json.Marshal([]VMConfig{cfg, next})
	os.WriteFile(path, all, 0600)
	if configs, err = LoadVMConfigs(path); err != nil || len(configs) != 2 {
		t.Fatal("array JSON")
	}
	for _, bad := range []VMConfig{cfg, {RoomID: next.RoomID, GuestHost: cfg.GuestHost, PublicPort: 55003}, {RoomID: next.RoomID, GuestHost: next.GuestHost, PublicPort: 55010}, {RoomID: next.RoomID, GuestHost: next.GuestHost, PublicPort: 55001}} {
		if validateVMPool([]VMConfig{cfg, bad}) == nil {
			t.Fatal("invalid pool")
		}
	}
}

// TestVMPoolPerVMIdlePowerは模擬電源とローカル応答fixtureだけで片方の停止が他方へ波及しないことを確認する。
func TestVMPoolPerVMIdlePower(t *testing.T) {
	first, power1 := powerFixture(t, 20*time.Millisecond)
	first.process.Close()
	first.process = processProvider(t, "delayed-exit")
	power1.stopping = make(chan struct{}, 1)
	power1.proceed = make(chan struct{})
	close(power1.proceed)
	second, power2 := powerFixture(t, time.Hour)
	p := newVMPool([]vmPoolNode{nodeConfig("one", 55001, first), nodeConfig("two", 55002, second)})
	defer p.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	a, err := p.Acquire(ctx, powerSpec("one"))
	if err != nil {
		t.Fatal(err)
	}
	b, err := p.Acquire(ctx, powerSpec("two"))
	if err != nil {
		t.Fatal(err)
	}
	if code, _, err := a.(*poolLease).AdminForMatch(ctx, "one", "GET", "/v1/state", nil); err != nil || code != 200 {
		t.Fatal("VM lease admin forwarding", code, err)
	}
	if code, _, _ := a.(*poolLease).AdminForMatch(ctx, "two", "GET", "/v1/state", nil); code != 409 {
		t.Fatal("cross match admin")
	}
	firstReleaseCtx, firstReleaseCancel := context.WithTimeout(context.Background(), 5*time.Second)
	err = p.Release(firstReleaseCtx, a)
	firstReleaseCancel()
	if err != nil {
		t.Fatal(err)
	}
	// race 版の模擬ワーカーも終了時に待機する。短いポーリング期限ではなく停止開始の通知を待つ。
	stopCtx, stopCancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer stopCancel()
	select {
	case <-power1.stopping:
	case <-stopCtx.Done():
		t.Fatal("idle worker did not exit and power off before deadline")
	}
	_, stops1 := power1.counts()
	_, stops2 := power2.counts()
	if stops1 != 1 || stops2 != 0 {
		t.Fatalf("per-VM power isolation: first stops=%d, second stops=%d", stops1, stops2)
	}
	releaseCtx, releaseCancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer releaseCancel()
	if err = p.Release(releaseCtx, b); err != nil {
		t.Fatal(err)
	}
}

// TestVMPoolResetFailureAndAllFailedLobbyはRESET失敗の波及防止と全VM失敗時のロビー復帰を確認する。
func TestVMPoolResetFailureAndAllFailedLobby(t *testing.T) {
	a, b := poolNode("a", 55001), poolNode("b", 55002)
	a.releaseFail = true
	pool := newVMPool([]vmPoolNode{nodeConfig("a", 55001, a), nodeConfig("b", 55002, b)})
	first, _ := pool.Acquire(context.Background(), powerSpec("first"))
	second, _ := pool.Acquire(context.Background(), powerSpec("second"))
	if pool.Release(context.Background(), first) == nil {
		t.Fatal("reset failure hidden")
	}
	if code, _, err := second.(*poolLease).Admin(context.Background(), "GET", "/v1/state", nil); err != nil || code != 200 {
		t.Fatal("other VM affected")
	}
	pool.Release(context.Background(), second)
	pool.Close()
	a, b = poolNode("a", 55001), poolNode("b", 55002)
	a.fail = true
	b.fail = true
	pool = newVMPool([]vmPoolNode{nodeConfig("a", 55001, a), nodeConfig("b", 55002, b)})
	l, err := New(DefaultConfig(), pool)
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	one, two := sessionToken(t, l), sessionToken(t, l)
	l.Ready(one)
	l.Ready(two)
	stateIs(t, l, one, "idle")
	stateIs(t, l, two, "idle")
}
