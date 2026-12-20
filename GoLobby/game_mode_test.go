package lobby

import (
	"context"
	"encoding/binary"
	"fmt"
	"testing"
	"time"
)

// TestTCPQueueStatus は従来形式の互換性と、先頭交代による補充期限の再配信を確認する。
func TestTCPQueueStatus(t *testing.T) {
	cfg := DefaultConfig()
	cfg.DemoBots = func(context.Context, Spec, int) error {
		t.Error("bots launched before the queue deadline")
		return nil
	}
	l, _ := setupConfig(t, cfg)
	address := StartTCPTest(t, l, DefaultTCPConfig())
	leader, follower, other := DialTCPTest(t, address), DialTCPTest(t, address), DialTCPTest(t, address)
	leader.Join(t, l, "leader")
	other.Join(t, l, "another-mode")
	follower.next = tcpJoinWithQueueStatus - 1
	follower.Join(t, l, "follower")
	if err := l.ready(leader.token, 5); err != nil {
		t.Fatal(err)
	}
	ageDemoWaiter(l, leader.token, 12*time.Second)
	if err := l.ready(other.token, 2); err != nil {
		t.Fatal(err)
	}
	if err := l.ready(follower.token, 5); err != nil {
		t.Fatal(err)
	}

	readStatus := func(frame tcpTestFrame) (counts [tcpMatchModeCount]uint32, remaining uint32, hasStatus bool) {
		t.Helper()
		reader := tcpReader{data: frame.payload}
		_ = reader.String() // 参加ID。
		_ = reader.String() // 表示名。
		reader.data = reader.data[8:]
		_ = reader.String() // 状態。
		_ = reader.String() // 説明。
		if len(reader.data) == 0 {
			return counts, 0, false
		}
		if len(reader.data) != (tcpMatchModeCount+1)*4 {
			t.Fatal("invalid queue status size")
		}
		for mode := range counts {
			counts[mode] = binary.BigEndian.Uint32(reader.data[mode*4:])
		}
		return counts, binary.BigEndian.Uint32(reader.data[tcpMatchModeCount*4:]), true
	}
	requestSnapshot := func(client *tcpTestClient, request uint32) tcpTestFrame {
		t.Helper()
		l.mu.Lock()
		l.snapshotTCPLocked(l.sessions[client.token], request, l.countsTCPLocked())
		l.mu.Unlock()
		return client.Until(t, TCP_SNAPSHOT, request)
	}
	counts, remaining, hasStatus := readStatus(requestSnapshot(follower, 801))
	if !hasStatus || counts != [tcpMatchModeCount]uint32{2: 1, 5: 2} || remaining < 6000 || remaining > 8000 {
		t.Fatalf("wrong queue status before cancellation: %v, %d ms", counts, remaining)
	}
	if _, _, hasStatus := readStatus(requestSnapshot(leader, 802)); hasStatus {
		t.Fatal("legacy JOIN received extra fields")
	}
	if !leader.Ready(t, 0) {
		t.Fatal("leader cancellation failed")
	}
	// followerは操作していない。人数の定期配信で、新しい先頭に対応した期限を受け取る。
	for attempt := 0; attempt < 6; attempt++ {
		frame := follower.Until(t, TCP_SNAPSHOT, 0)
		counts, remaining, hasStatus = readStatus(frame)
		if hasStatus && counts == [tcpMatchModeCount]uint32{2: 1, 5: 1} {
			if remaining < 17000 || remaining > 20000 {
				t.Fatalf("new leader still inherits the previous deadline: %d ms", remaining)
			}
			return
		}
	}
	t.Fatal("queue status did not change after cancellation")
}

// modeSession は通信内容と独立した待機列検証用にTCPセッションを作る。
func modeSession(t *testing.T, l *Lobby) string {
	t.Helper()
	token := sessionToken(t, l)
	l.mu.Lock()
	l.sessions[token].isTCP = true
	l.mu.Unlock()
	return token
}

// TestModeReservationCounts は小規模戦と100人戦で人数不足時の予約を防ぎ、条件を固定する。
func TestModeReservationCounts(t *testing.T) {
	for mode := byte(1); mode <= 5; mode++ {
		t.Run(fmt.Sprint(mode), func(t *testing.T) {
			l, p := setup(t, 6)
			count := capacityForMode(mode)
			for i := 0; i < count-1; i++ {
				if err := l.ready(modeSession(t, l), mode); err != nil {
					t.Fatal(err)
				}
			}
			l.mu.Lock()
			if len(l.matches) != 0 || len(l.tcpQueue) != count-1 {
				t.Fatal("reserved before the selected player count arrived")
			}
			l.mu.Unlock()
			if err := l.ready(modeSession(t, l), mode); err != nil {
				t.Fatal(err)
			}
			spec := receiveSpec(t, p)
			if spec.Mode != mode || spec.Capacity != count || spec.Initial != count || spec.MapID != mapForMode(mode) {
				t.Fatalf("wrong selected mode reservation: %+v", spec)
			}
			l.mu.Lock()
			for _, participant := range l.matches[spec.MatchID].members {
				if participant.session.mode != mode {
					t.Fatal("mixed match modes")
				}
			}
			l.mu.Unlock()
		})
	}
}

// TestModeTCPSelection は実TCPから選択、変更拒否、取消、別形式への再参加を確認する。
func TestModeTCPSelection(t *testing.T) {
	l, p := setup(t, 6)
	address := StartTCPTest(t, l, DefaultTCPConfig())
	a, b := DialTCPTest(t, address), DialTCPTest(t, address)
	a.Join(t, l, "first")
	b.Join(t, l, "second")
	request := a.Send(t, TCP_READY_MODE, []byte{5})
	if a.Until(t, TCP_READY_RESULT, request).payload[0] != 1 {
		t.Fatal("mode selection rejected")
	}
	request = b.Send(t, TCP_READY_MODE, []byte{2})
	if b.Until(t, TCP_READY_RESULT, request).payload[0] != 1 {
		t.Fatal("other mode selection rejected")
	}
	l.mu.Lock()
	l.snapshotTCPLocked(l.sessions[a.token], 700, l.countsTCPLocked())
	l.mu.Unlock()
	_, _, ready, _, _ := SnapshotValues(a.Until(t, TCP_SNAPSHOT, 700))
	if ready != 1 {
		t.Fatal("queued snapshot counted players from another mode")
	}
	request = a.Send(t, TCP_READY_MODE, []byte{1})
	if a.Until(t, TCP_READY_RESULT, request).payload[0] != 0 {
		t.Fatal("queued player changed mode without cancel")
	}
	if !a.Ready(t, 0) {
		t.Fatal("selected mode cancel rejected")
	}
	if !b.Ready(t, 0) {
		t.Fatal("other mode cancel rejected")
	}
	for _, client := range []*tcpTestClient{a, b} {
		request = client.Send(t, TCP_READY_MODE, []byte{1})
		if client.Until(t, TCP_READY_RESULT, request).payload[0] != 1 {
			t.Fatal("duel selection rejected")
		}
	}
	spec := receiveSpec(t, p)
	if spec.Mode != 1 || spec.Initial != 2 || spec.Capacity != 2 {
		t.Fatalf("wrong TCP mode: %+v", spec)
	}
	p.gate <- nil
	a.Until(t, TCP_MATCH_FOUND, 0)
	b.Until(t, TCP_MATCH_FOUND, 0)
}

// TestModeQueueProgressAndBackfill は未充足の100人待機列を越えて開始し、補充先を同じ形式に制限する。
func TestModeQueueProgressAndBackfill(t *testing.T) {
	l, p := setup(t, 6)
	br := modeSession(t, l)
	if err := l.ready(br, 5); err != nil {
		t.Fatal(err)
	}
	team := []string{modeSession(t, l), modeSession(t, l), modeSession(t, l), modeSession(t, l)}
	for _, token := range team {
		if err := l.ready(token, 2); err != nil {
			t.Fatal(err)
		}
	}
	first := receiveSpec(t, p)
	if first.Mode != 2 {
		t.Fatal("incomplete BR queue blocked ready team match")
	}
	if err := l.Leave(team[0]); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, br, "queued")
	replacement := modeSession(t, l)
	if err := l.ready(replacement, 2); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, replacement, "preparing")
	p.gate <- nil
	stateIs(t, l, replacement, "assigned")
	l.handle(Event{MatchID: first.MatchID, Kind: "START"})
	duel := []string{modeSession(t, l), modeSession(t, l)}
	for _, token := range duel {
		if err := l.ready(token, 1); err != nil {
			t.Fatal(err)
		}
		stateIs(t, l, token, "queued")
	}
	l.handle(Event{MatchID: first.MatchID, Kind: "RESULT"})
	second := receiveSpec(t, p)
	if second.Mode != 1 || second.Capacity != 2 {
		t.Fatal("released worker did not advance the next eligible mode")
	}
	stateIs(t, l, br, "queued")
}

// TestModeScopedReadyPriority は異なる形式の待機者が既存試合への明示参加を塞がないことを確認する。
func TestModeScopedReadyPriority(t *testing.T) {
	l, p, clients, matchID := scopedFixture(t)
	if err := l.ready(clients[3].token, 5); err != nil {
		t.Fatal(err)
	}
	if err := l.readyMatch(clients[2].token, matchID); err != nil {
		t.Fatal("different mode queue blocked scoped legacy match", err)
	}
	stateIs(t, l, clients[2].token, "assigned")
	stateIs(t, l, clients[3].token, "queued")
	select {
	case <-p.requests:
		t.Fatal("scoped Ready allocated a new match")
	default:
	}
}

// TestModeMalformedPayload は不正な形式と余剰バイトを、状態へ触れる前に拒否する。
func TestModeMalformedPayload(t *testing.T) {
	for _, payload := range [][]byte{nil, {0}, {6}, {255}, {1, 0}} {
		p := &tcpPeer{}
		if p.handleReadyMode(1, tcpReader{data: payload}) {
			t.Fatal("invalid mode accepted")
		}
	}
}

// TestModeWorkerPrepare は実パイプでマップ・モード・AOIの順序とワーカー再利用を確認する。
func TestModeWorkerPrepare(t *testing.T) {
	p := processProvider(t, "verify-mode")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	aoi := testInterestOptions()
	for _, mode := range []byte{1, 5} {
		spec := Spec{MatchID: fmt.Sprintf("mode%d", mode), MapID: mapForMode(mode), Initial: capacityForMode(mode), Capacity: capacityForMode(mode), Wait: time.Second, Mode: mode, AOI: &aoi}
		w, err := p.Acquire(ctx, spec)
		if err != nil {
			t.Fatal(err)
		}
		if err = p.Release(ctx, w); err != nil {
			t.Fatal(err)
		}
	}
	for _, spec := range []Spec{
		{MatchID: "invalid", Mode: 6},
		{MatchID: "invalid", Mode: 5, MapID: "copper-yard", Capacity: 100},
		{MatchID: "invalid", Mode: 5, MapID: "copper-basin-100", Capacity: 6},
	} {
		if _, err := p.Acquire(ctx, spec); err == nil {
			t.Fatal("inconsistent game mode accepted")
		}
	}
}
