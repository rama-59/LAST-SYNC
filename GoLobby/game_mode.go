// 対戦形式ごとの待機人数、マップとTCP参加要求を管理する。
package lobby

import "time"

const (
	tcpMatchModeCount = 6
	battleRoyaleMode  = 5
	botFillWait       = 20 * time.Second
)

// capacityForMode は選択した対戦形式の参加人数を返す。0は従来設定を使う。
func capacityForMode(mode byte) int {
	if mode == battleRoyaleMode {
		return 100
	}
	return int(mode) * 2
}

// mapForMode は管理画面でまだ指定していない形式の推奨マップを返す。
func mapForMode(mode byte) string {
	switch mode {
	case 2:
		return "ember-ravine"
	case 3:
		return "crosswind-terminal"
	case 4:
		return "tidal-terrace"
	case battleRoyaleMode:
		return "copper-basin-100"
	default:
		return "copper-yard"
	}
}

// mapForModeLocked は試合を予約した時点でその形式の候補から一度だけ選ぶ。
func (l *Lobby) mapForModeLocked(mode byte) string {
	if l.maps == nil && mode != 0 {
		return mapForMode(mode)
	}
	return l.selectMapForQueue(mode)
}

// handleReadyMode は対戦形式を検証して登録し、既存のREADY_RESULTで応答する。
func (p *tcpPeer) handleReadyMode(id uint32, reader tcpReader) bool {
	if len(reader.data) != 1 || reader.data[0] < 1 || reader.data[0] > 5 {
		return false
	}
	l := p.server.lobby
	err := l.ready(p.sessionToken, reader.data[0])
	l.mu.Lock()
	defer l.mu.Unlock()
	s := l.sessions[p.sessionToken]
	if s == nil {
		return true
	}
	accepted, message := byte(1), ""
	if err != nil {
		accepted, message = 0, err.Error()
	}
	p.Send(TCPPacket(TCP_READY_RESULT, id, []byte{accepted}, TCPString(l.stateTCPLocked(s)), TCPString(message)))
	return true
}

// tcpWaiter はReady受理順を形式間でも比較できるように保持する。
type tcpWaiter struct {
	session *session
	order   uint64
	readyAt time.Time // 再Readyや先頭交代で前の人の待機時間を引き継がない。
}

// botFillDeadlineLocked は同じ形式の先頭を基準に、表示と強制予約で共通の期限を返す。
func (l *Lobby) botFillDeadlineLocked(mode byte) time.Time {
	if l.matchBotRunner(mode) == nil {
		return time.Time{}
	}
	head := l.tcpModes[mode].Front()
	if head == nil {
		return time.Time{}
	}
	return head.Value.(tcpWaiter).readyAt.Add(botFillWait)
}

// nextTCPModeLocked は各形式の先頭だけを比較し、予約できる最古の待機者を選ぶ。
func (l *Lobby) nextTCPModeLocked() (mode byte, threshold, capacity int, available bool) {
	var oldest uint64
	now := time.Now()
	for index := range l.tcpModes {
		queue := &l.tcpModes[index]
		if queue.Len() == 0 {
			continue
		}
		candidate := byte(index)
		size := capacityForMode(candidate)
		minimum := size
		if candidate == 0 {
			minimum, size = l.cfg.Threshold, l.cfg.Capacity
		}
		head := queue.Front().Value.(tcpWaiter)
		// 補充が有効な形式は、先頭のReadyから20秒経過したら人の分を先に予約する。
		// 定員は変えず、ワーカー準備後に同じ試合の残りの枠をBotに渡す。
		if queue.Len() < minimum {
			forceStartAt := l.botFillDeadlineLocked(candidate)
			if !forceStartAt.IsZero() && !now.Before(forceStartAt) {
				minimum = queue.Len()
			}
		}
		if queue.Len() < minimum || (available && head.order >= oldest) || !l.canReserveModeLocked(candidate) {
			continue
		}
		mode, threshold, capacity, available, oldest = candidate, minimum, size, true, head.order
	}
	return
}

// popTCPModeLocked は形式別FIFOの先頭を取り出し、人数と通知対象を更新する。
func (l *Lobby) popTCPModeLocked(mode byte) *session {
	head := l.tcpModes[mode].Front()
	if head == nil {
		return nil
	}
	s := head.Value.(tcpWaiter).session
	l.removeTCPQueuedLocked(s.token)
	l.markTCPChangedLocked(s)
	return s
}

// tcpLobbyStatus は一回の通知で共有する人数集計と形式ごとの強制開始期限。
type tcpLobbyStatus struct {
	players, ready uint32
	byMode         [tcpMatchModeCount]uint32
	forceStartAt   [tcpMatchModeCount]time.Time
}

// readyFor は待機中の人には同一形式の人数、それ以外にはロビー全体の待機人数を返す。
func (c tcpLobbyStatus) readyFor(s *session) uint32 {
	if s.state == "queued" {
		return c.byMode[s.mode]
	}
	return c.ready
}
