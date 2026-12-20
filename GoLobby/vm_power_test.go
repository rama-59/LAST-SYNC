// VM の起動・停止と管理操作の連携を検証するテスト。

// 模擬電源操作で、利用権の更新・起動失敗・古い停止タイマー・停止中の割り当てを検証する。
package lobby

import (
	"context"
	"errors"
	"net/http"
	"sync"
	"testing"
	"time"
)

type fakePower struct {
	mu                sync.Mutex
	starts, stops     int
	fail              bool
	stopping, proceed chan struct{}
}

func (f *fakePower) start(context.Context) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.starts++
	if f.fail {
		return errors.New("boot failed")
	}
	return nil
}
func (f *fakePower) stop(ctx context.Context) error {
	f.mu.Lock()
	f.stops++
	f.mu.Unlock()
	if f.stopping != nil {
		select {
		case f.stopping <- struct{}{}:
		default:
		}
		select {
		case <-f.proceed:
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	return nil
}
func (f *fakePower) counts() (int, int) {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.starts, f.stops
}

// powerFixtureは管理API・ワーカー・電源操作を試験用に揃え、実VMを操作せず利用枠と停止猶予を検証可能にする。
func powerFixture(t *testing.T, grace time.Duration) (*VMProvider, *fakePower) {
	p, _ := VMFixture(t, func(w http.ResponseWriter, r *http.Request) { w.Write([]byte(READY_VM_ROOM)) })
	p.process.Close()
	p.process = processProvider(t, "normal")
	f := &fakePower{}
	p.power = newVMPowerManager(p, grace, f)
	return p, f
}
func powerSpec(id string) Spec { return Spec{"", id, 2, 6, time.Minute, 30 * time.Second, 0, nil, 0} }

// TestVMPowerReuseAndStaleReleaseは同じワーカーを使っても利用権は試合ごとに変わり、旧利用権の解放で現在の試合を止めないことを確認する。
func TestVMPowerReuseAndStaleRelease(t *testing.T) {
	p, f := powerFixture(t, time.Hour)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	first, err := p.Acquire(ctx, powerSpec("first"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, first); err != nil {
		t.Fatal(err)
	}
	second, err := p.Acquire(ctx, powerSpec("second"))
	if err != nil {
		t.Fatal(err)
	}
	if first == second || first.(*vmLease).Worker != second.(*vmLease).Worker {
		t.Fatal("lease identity or process reuse incorrect")
	}
	if err = p.Release(ctx, first); err == nil {
		t.Fatal("stale release accepted")
	}
	_, stops := f.counts()
	if stops != 0 {
		t.Fatal("powered off an active match")
	}
	if err = p.Release(ctx, second); err != nil {
		t.Fatal(err)
	}
}

// TestVMPowerFailedBootReturnsSlotはVM起動失敗後も利用枠が返され、後続の取得を実行できることを確認する。
func TestVMPowerFailedBootReturnsSlot(t *testing.T) {
	p, f := powerFixture(t, time.Hour)
	f.fail = true
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	if _, err := p.Acquire(ctx, powerSpec("bad")); err == nil {
		t.Fatal("boot failure accepted")
	}
	f.mu.Lock()
	f.fail = false
	f.mu.Unlock()
	w, err := p.Acquire(ctx, powerSpec("retry"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, w); err != nil {
		t.Fatal(err)
	}
}

// TestVMPowerStaleTimerPreservesNewGraceは停止済みタイマーのコールバックが既に始まっており、
// 次の試合の解放後にようやく利用枠を取る状況を再現し、新しい停止猶予を守ることを確認する。
func TestVMPowerStaleTimerPreservesNewGrace(t *testing.T) {
	p, f := powerFixture(t, time.Hour)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	first, err := p.Acquire(ctx, powerSpec("first"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, first); err != nil {
		t.Fatal(err)
	}
	p.power.mu.Lock()
	oldGeneration := p.power.idleGeneration
	p.power.mu.Unlock()
	second, err := p.Acquire(ctx, powerSpec("second"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, second); err != nil {
		t.Fatal(err)
	}
	p.power.shutdownIdle(oldGeneration)
	if _, stops := f.counts(); stops != 0 {
		t.Fatal("old timer bypassed new idle grace")
	}
	p.power.mu.Lock()
	currentGeneration := p.power.idleGeneration
	p.power.mu.Unlock()
	p.power.shutdownIdle(currentGeneration)
	if _, stops := f.counts(); stops != 1 {
		t.Fatal("current timer did not stop idle VM")
	}
}

// TestVMPowerShutdownSerializesNextAllocationは停止処理中の取得を待機させ、停止完了後に次の試合を準備できることを確認する。
func TestVMPowerShutdownSerializesNextAllocation(t *testing.T) {
	p, f := powerFixture(t, 20*time.Millisecond)
	f.stopping = make(chan struct{}, 2)
	f.proceed = make(chan struct{})
	defer close(f.proceed)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	w, err := p.Acquire(ctx, powerSpec("one"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, w); err != nil {
		t.Fatal(err)
	}
	select {
	case <-f.stopping:
	case <-ctx.Done():
		t.Fatal("idle VM did not shut down")
	}
	blocked, stop := context.WithTimeout(ctx, 40*time.Millisecond)
	defer stop()
	if _, err = p.Acquire(blocked, powerSpec("blocked")); err == nil {
		t.Fatal("allocation raced shutdown")
	}
	f.proceed <- struct{}{}
	next, err := p.Acquire(ctx, powerSpec("two"))
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Release(ctx, next); err != nil {
		t.Fatal(err)
	}
}
