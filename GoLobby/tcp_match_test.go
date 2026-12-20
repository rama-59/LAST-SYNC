// 試合開始前の空き枠への待機参加者の追加を検証するテスト。

package lobby

import (
	"context"
	"fmt"
	"testing"
	"time"
)

// TestTCPBackfillStopsAtStartは空席があってもSTART後のReadyを次の試合へ残す。
func TestTCPBackfillStopsAtStart(_t *testing.T) {
	lobby, provider := setup(_t, 6)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	clients := make([]*tcpTestClient, 3)
	for index := range clients {
		clients[index] = DialTCPTest(_t, address)
		clients[index].Join(_t, lobby, "player")
	}
	clients[0].Ready(_t, 1)
	clients[1].Ready(_t, 1)
	spec := receiveSpec(_t, provider)
	provider.gate <- nil
	for _, client := range clients[:2] {
		client.Until(_t, TCP_MATCH_FOUND, 0)
		lobby.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: member(lobby, client.token)})
	}
	lobby.handle(Event{MatchID: spec.MatchID, Kind: "START"})
	if !clients[2].Ready(_t, 1) {
		_t.Fatal("Ready for next match rejected")
	}
	stateIs(_t, lobby, clients[2].token, "queued")
	provider.worker.mu.Lock()
	defer provider.worker.mu.Unlock()
	if len(provider.worker.order) != 2 {
		_t.Fatal("new player admitted after START")
	}
}

// TestTCPBackfillWaitingBatchは次の試合の準備開始時、既に待っている6人を一度に予約する。
func TestTCPBackfillWaitingBatch(_t *testing.T) {
	lobby, provider := setup(_t, 6)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	clients := make([]*tcpTestClient, 9)
	for index := range clients {
		clients[index] = DialTCPTest(_t, address)
		clients[index].Join(_t, lobby, "player")
	}
	clients[0].Ready(_t, 1)
	clients[1].Ready(_t, 1)
	first := receiveSpec(_t, provider)
	provider.gate <- nil
	for _, client := range clients[:2] {
		client.Until(_t, TCP_MATCH_FOUND, 0)
		lobby.handle(Event{MatchID: first.MatchID, Kind: "JOIN", MemberID: member(lobby, client.token)})
	}
	lobby.handle(Event{MatchID: first.MatchID, Kind: "START"})
	for _, client := range clients[2:] {
		client.Ready(_t, 1)
	}
	lobby.handle(Event{MatchID: first.MatchID, Kind: "RESULT"})
	second := receiveSpec(_t, provider)
	if second.Initial != 2 {
		_t.Fatal("waiting batch changed initial threshold")
	}
	for _, client := range clients[2:8] {
		stateIs(_t, lobby, client.token, "preparing")
	}
	stateIs(_t, lobby, clients[8].token, "queued")
	provider.gate <- nil
	for _, client := range clients[2:8] {
		client.Until(_t, TCP_MATCH_FOUND, 0)
	}
}

type DelayedAdmissionWorker struct {
	*fakeWorker
	started chan struct{}
	release chan struct{}
}

func (_worker *DelayedAdmissionWorker) Admit(_context context.Context, _member string, _token string, _isInitial bool) error {
	close(_worker.started)
	select {
	case <-_worker.release:
		return _worker.fakeWorker.Admit(_context, _member, _token, _isInitial)
	case <-_context.Done():
		return _context.Err()
	}
}

// TestTCPBackfillStartRaceCleanupはADMIT中のSTARTを再現し、取消確認の成否に応じた復旧を確認する。
func TestTCPBackfillStartRaceCleanup(_t *testing.T) {
	for _, isRevokeFailed := range []bool{false, true} {
		_t.Run(fmt.Sprint(isRevokeFailed), func(_t *testing.T) {
			lobby, provider := setup(_t, 6)
			address := StartTCPTest(_t, lobby, DefaultTCPConfig())
			clients := make([]*tcpTestClient, 3)
			for index := range clients {
				clients[index] = DialTCPTest(_t, address)
				clients[index].Join(_t, lobby, "player")
			}
			clients[0].Ready(_t, 1)
			clients[1].Ready(_t, 1)
			spec := receiveSpec(_t, provider)
			provider.gate <- nil
			for _, client := range clients[:2] {
				client.Until(_t, TCP_MATCH_FOUND, 0)
				lobby.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: member(lobby, client.token)})
			}

			delayed := &DelayedAdmissionWorker{provider.worker, make(chan struct{}), make(chan struct{})}
			lobby.mu.Lock()
			lobby.matches[spec.MatchID].worker = delayed
			lobby.mu.Unlock()
			provider.worker.mu.Lock()
			provider.worker.fail = true
			provider.worker.failRevoke = isRevokeFailed
			provider.worker.mu.Unlock()
			request := clients[2].Send(_t, TCP_SET_READY, []byte{1})
			select {
			case <-delayed.started:
			case <-time.After(time.Second):
				_t.Fatal("additional ADMIT was not attempted")
			}
			// C++のSTART通知はLobby.muを待つ。先に進んだADMIT失敗だけで既存2人を失わない。
			provider.events <- Event{MatchID: spec.MatchID, Kind: "START"}
			close(delayed.release)
			clients[2].Until(_t, TCP_READY_RESULT, request)
			stateIs(_t, lobby, clients[2].token, "idle")
			lobby.mu.Lock()
			detail := lobby.sessions[clients[2].token].detail
			lobby.mu.Unlock()
			if detail == "" {
				_t.Fatal("failed additional admission had no diagnostic")
			}
			if isRevokeFailed {
				for _, client := range clients[:2] {
					stateIs(_t, lobby, client.token, "idle")
				}
				select {
				case <-provider.released:
				case <-time.After(time.Second):
					_t.Fatal("uncertain admission did not release the worker")
				}
			} else {
				for _, client := range clients[:2] {
					stateIs(_t, lobby, client.token, "playing")
				}
			}
		})
	}
}
