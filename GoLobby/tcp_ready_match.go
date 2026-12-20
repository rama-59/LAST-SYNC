package lobby

import (
	"context"
	"strconv"
	"time"
)

// Scoped Ready never enters the global queue or allocates a worker. Old clients
// keep SET_READY unchanged. An old lobby rejects this optional opcode safely.
func (p *tcpPeer) handleReadyMatch(id uint32, reader *tcpReader) bool {
	matchID := reader.String()
	if !reader.IsDone() || !identifier(matchID) || len(matchID) > 64 {
		return false
	}
	l := p.server.lobby
	err := l.readyMatch(p.sessionToken, matchID)
	l.mu.Lock()
	defer l.mu.Unlock()
	s := l.sessions[p.sessionToken]
	if s == nil {
		return true
	}
	accepted, message := byte(1), ""
	if err != nil {
		accepted, message = 0, "selected waiting match is unavailable"
	}
	p.Send(TCPPacket(TCP_READY_RESULT, id, []byte{accepted}, TCPString(l.stateTCPLocked(s)), TCPString(message)))
	return true
}

func (l *Lobby) readyMatch(token, matchID string) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.notifyTCPLocked()
	s, m := l.sessions[token], l.matches[matchID]
	if l.closed || s == nil || !s.isTCP || s.state != "idle" || s.match != "" || m == nil || !m.isTCP || m.worker == nil || m.started || m.isAdmissionClosed || active(m) >= m.capacity {
		return ErrState
	}
	// Preserve priority for humans already queued for normal matchmaking.
	if l.tcpModes[m.mode].Len() != 0 {
		return ErrState
	}
	join, err := secret(16)
	if err != nil {
		return err
	}
	l.markTCPChangedLocked(s)
	l.next++
	s.member, s.join, s.match, s.state = strconv.FormatUint(l.next, 10), join, m.id, "preparing"
	s.mode = m.mode
	s.seen = time.Now()
	p := &participant{session: s, active: true}
	m.members[s.member] = p
	if err = l.admitLocked(m, p); err == nil {
		l.recordLocked("ready", s, m.id, "", nil)
		return nil
	}
	// Same fail-closed cleanup as normal TCP backfill when ADMIT races START.
	m.isAdmissionClosed = true
	ctx, cancel := context.WithTimeout(l.ctx, l.cfg.CommandTimeout)
	err = m.worker.Revoke(ctx, s.member)
	cancel()
	if err != nil {
		l.finishLocked(m, "idle", "battle server admission cleanup failed")
	} else {
		delete(m.members, s.member)
		s.match, s.state, s.detail = "", "idle", "selected match admission closed"
	}
	return ErrState
}
