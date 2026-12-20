package lobby

import (
	"context"
	"testing"
	"time"
)

func TestBattleRoyaleBotFillOnlyReservesBattleRoyale(t *testing.T) {
	cfg := DefaultConfig()
	cfg.Capacity = 100
	launched := make(chan int, 2)
	stopped := make(chan struct{})
	cfg.BattleRoyaleBots = func(ctx context.Context, spec Spec, count int) error {
		if spec.Mode != battleRoyaleMode || spec.Capacity != 100 {
			t.Errorf("unexpected Bot reservation: %+v", spec)
		}
		launched <- count
		<-ctx.Done()
		close(stopped)
		return ctx.Err()
	}
	l, provider := setupConfig(t, cfg)

	address := StartTCPTest(t, l, DefaultTCPConfig())
	duel := DialTCPTest(t, address)
	duel.Join(t, l, "waiting-for-duel")
	if err := l.ready(duel.token, 1); err != nil {
		t.Fatal(err)
	}
	ageDemoWaiter(l, duel.token, botFillWait+time.Second)
	stateIs(t, l, duel.token, "queued")

	first, second := modeSession(t, l), modeSession(t, l)
	if err := l.ready(first, battleRoyaleMode); err != nil {
		t.Fatal(err)
	}
	if err := l.ready(second, battleRoyaleMode); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, first, "queued")
	ageDemoWaiter(l, first, botFillWait+time.Second)

	spec := receiveSpec(t, provider)
	if spec.Mode != battleRoyaleMode || spec.Capacity != 100 || spec.Initial != 2 {
		t.Fatalf("unexpected reservation: %+v", spec)
	}
	provider.gate <- nil
	select {
	case count := <-launched:
		if count != 98 {
			t.Fatalf("launched %d bots, want 98", count)
		}
	case <-time.After(time.Second):
		t.Fatal("no battle royale bots launched")
	}

	stateIs(t, l, duel.token, "queued")
	l.handle(Event{Kind: "RESULT", MatchID: spec.MatchID})
	select {
	case <-stopped:
	case <-time.After(time.Second):
		t.Fatal("battle royale bots survived their match")
	}
}
