package lobby

import (
	"context"
	"log"
	"time"
)

// botReservation は満員で予約後に入場前の離脱があった場合も、元の補充時刻を維持する。
type botReservation struct {
	due  time.Time
	spec Spec
}

func (l *Lobby) matchBotRunner(mode byte) MatchBotRunner {
	if mode == battleRoyaleMode && l.cfg.BattleRoyaleBots != nil {
		return l.cfg.BattleRoyaleBots
	}
	return l.cfg.DemoBots
}

func (l *Lobby) botLogPrefix(mode byte) string {
	if mode == battleRoyaleMode && l.cfg.BattleRoyaleBots != nil {
		return "Battle royale"
	}
	return "Demo"
}

// startMatchBotsLocked は予約済みの試合だけを対象に空席を埋める。起動・終了待ちはロックの外で行う。
func (l *Lobby) startMatchBotsLocked(m *match) {
	if m.started || m.worker == nil || m.isAdmissionClosed || l.matches[m.id] != m || time.Now().Before(m.botFill.due) {
		return
	}
	count := m.capacity - active(m)
	if count <= 0 || count == m.capacity {
		return
	}
	spec := m.botFill.spec
	m.botFill = nil
	runBots := l.matchBotRunner(spec.Mode)
	logPrefix := l.botLogPrefix(spec.Mode)
	// 準備期限とは別に、試合終了・取消・ロビー終了のいずれでもBotを回収する。
	ctx, cancel := context.WithCancel(l.ctx)
	cancelAllocation := m.cancel
	m.cancel = func() {
		cancelAllocation()
		cancel()
	}
	l.wg.Add(1)
	go func() {
		defer l.wg.Done()
		defer cancel()
		log.Printf("%s bots: mode=%d players=%d bots=%d", logPrefix, spec.Mode, spec.Capacity-count, count)
		err := runBots(ctx, spec, count)
		if ctx.Err() != nil {
			return
		}
		l.mu.Lock()
		defer l.mu.Unlock()
		// 準備中に人が残りの枠を埋めた場合、余ったBotの参加拒否は正常。
		if l.matches[m.id] != m || m.started || active(m) >= m.capacity {
			return
		}
		log.Printf("%s bots stopped before filling the match: %v", logPrefix, err)
		l.finishLocked(m, "idle", "match bots unavailable; Ready again")
		l.dispatchLocked()
		l.notifyTCPLocked()
	}()
}
