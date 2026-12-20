package lobby

import (
	"context"
	"testing"
	"time"
)

// ageDemoWaiter は実時間を待たず、指定した待機者のReady時刻だけを過去に移す。
func ageDemoWaiter(l *Lobby, token string, age time.Duration) {
	l.mu.Lock()
	defer l.mu.Unlock()
	element := l.tcpQueue[token]
	waiter := element.Value.(tcpWaiter)
	waiter.readyAt = time.Now().Add(-age)
	element.Value = waiter
	l.dispatchLocked()
}

// TestDemoBotReservation は取消、別形式、準備中の追加参加と試合終了時の回収を確認する。
func TestDemoBotReservation(t *testing.T) {
	cfg := DefaultConfig()
	type launch struct {
		spec  Spec
		count int
	}
	calls := make(chan launch, 4)
	stopped := make(chan struct{}, 4)
	cfg.DemoBots = func(ctx context.Context, spec Spec, count int) error {
		calls <- launch{spec, count}
		<-ctx.Done()
		stopped <- struct{}{}
		return ctx.Err()
	}
	l, p := setupConfig(t, cfg)
	// 待機を継続する別形式のプレイヤーには実TCP接続を持たせ、期限処理でも残ることを確認する。
	address := StartTCPTest(t, l, DefaultTCPConfig())
	otherClient := DialTCPTest(t, address)
	otherClient.Join(t, l, "other-mode")
	a, b, other := modeSession(t, l), modeSession(t, l), otherClient.token
	if l.ready(a, 5) != nil || l.ready(b, 5) != nil || l.ready(other, 1) != nil {
		t.Fatal("Ready failed")
	}
	ageDemoWaiter(l, a, 18*time.Second)
	if l.Cancel(a) != nil || l.ready(modeSession(t, l), 5) != nil {
		t.Fatal("cancel and replacement failed")
	}
	stateIs(t, l, b, "queued")
	ageDemoWaiter(l, b, 20*time.Second)
	spec := receiveSpec(t, p)
	if spec.Mode != 5 || spec.Capacity != 100 || spec.Initial != 2 {
		t.Fatalf("wrong reservation: %+v", spec)
	}
	if l.ready(modeSession(t, l), 5) != nil {
		t.Fatal("late Ready failed")
	}
	p.gate <- nil
	select {
	case got := <-calls:
		if got.spec.MatchID != spec.MatchID || got.count != 97 {
			t.Fatalf("wrong fill: %+v", got)
		}
	case <-time.After(time.Second):
		t.Fatal("missing fill")
	}
	stateIs(t, l, other, "queued")
	l.handle(Event{Kind: "RESULT", MatchID: spec.MatchID})
	select {
	case <-stopped:
	case <-time.After(time.Second):
		t.Fatal("bots survived their match")
	}
	if len(calls) != 0 {
		t.Fatal("duplicate fill")
	}
}

// TestDemoBotIsolation は通常起動時と人だけで満員になった試合にBotが入らないことを確認する。
func TestDemoBotIsolation(t *testing.T) {
	l, _ := setup(t, 4)
	token := modeSession(t, l)
	if l.ready(token, 4) != nil {
		t.Fatal("Ready failed")
	}
	ageDemoWaiter(l, token, time.Hour)
	stateIs(t, l, token, "queued")
	cfg := DefaultConfig()
	cfg.DemoBots = func(context.Context, Spec, int) error {
		t.Error("unexpected fill for a full match")
		return nil
	}
	l, p := setupConfig(t, cfg)
	first := modeSession(t, l)
	if l.ready(first, 1) != nil || l.ready(modeSession(t, l), 1) != nil {
		t.Fatal("duel Ready failed")
	}
	if spec := receiveSpec(t, p); spec.Initial != 2 || spec.Capacity != 2 {
		t.Fatal("duel did not reserve both players immediately")
	}
	p.gate <- nil
	stateIs(t, l, first, "assigned")
}

// TestDemoBotVacancyDuringAllocation は満員で予約した後の欠員を元の期限で一度だけ補充する。
func TestDemoBotVacancyDuringAllocation(t *testing.T) {
	cfg := DefaultConfig()
	calls := make(chan int, 2)
	cfg.DemoBots = func(ctx context.Context, _ Spec, count int) error {
		calls <- count
		<-ctx.Done()
		return ctx.Err()
	}
	l, p := setupConfig(t, cfg)
	first, second := modeSession(t, l), modeSession(t, l)
	if l.ready(first, 1) != nil || l.ready(second, 1) != nil {
		t.Fatal("duel Ready failed")
	}
	spec := receiveSpec(t, p)
	if l.Leave(second) != nil {
		t.Fatal("leave failed")
	}
	p.gate <- nil
	stateIs(t, l, first, "assigned")
	l.mu.Lock()
	m := l.matches[spec.MatchID]
	if m.botFill == nil || !m.botFill.due.After(time.Now()) {
		l.mu.Unlock()
		t.Fatal("vacancy caused an early fill")
	}
	m.botFill.due = time.Now()
	l.dispatchLocked()
	l.dispatchLocked()
	l.mu.Unlock()
	select {
	case n := <-calls:
		if n != 1 {
			t.Fatal("wrong replacement count", n)
		}
	case <-time.After(time.Second):
		t.Fatal("missing replacement")
	}
	if err := l.Close(); err != nil || len(calls) != 0 {
		t.Fatal("duplicate fill or shutdown error", err)
	}
}
