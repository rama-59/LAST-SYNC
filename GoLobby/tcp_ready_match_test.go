package lobby

import (
	"strings"
	"testing"
	"time"
)

func TestScopedReadyRejectsMalformedPayload(t *testing.T) {
	for _, payload := range [][]byte{nil, {0}, {0, 2, 'x'}, TCPString(""), TCPString("bad/match"), TCPString(strings.Repeat("a", 65)), TCPString(string([]byte{255})), append(TCPString("m1"), 0)} {
		peer := &tcpPeer{}
		reader := tcpReader{data: payload}
		if peer.handleReadyMatch(1, &reader) {
			t.Fatal("malformed scoped Ready accepted")
		}
	}
}

func scopedFixture(t *testing.T) (*Lobby, *fakeProvider, []*tcpTestClient, string) {
	t.Helper()
	l, p := setup(t, 4)
	address := StartTCPTest(t, l, DefaultTCPConfig())
	clients := make([]*tcpTestClient, 4)
	for i := range clients {
		clients[i] = DialTCPTest(t, address)
		clients[i].Join(t, l, "scoped")
	}
	clients[0].Ready(t, 1)
	clients[1].Ready(t, 1)
	spec := receiveSpec(t, p)
	p.gate <- nil
	for _, client := range clients[:2] {
		client.Until(t, TCP_MATCH_FOUND, 0)
	}
	return l, p, clients, spec.MatchID
}
func TestScopedReadyOnlySelectedWaitingMatch(t *testing.T) {
	l, p, clients, match := scopedFixture(t)
	id := clients[2].Send(t, TCP_READY_MATCH, TCPString(match))
	reply := clients[2].Until(t, TCP_READY_RESULT, id)
	if reply.payload[0] != 1 {
		t.Fatal("scoped admission rejected")
	}
	stateIs(t, l, clients[2].token, "assigned")
	l.mu.Lock()
	if l.sessions[clients[2].token].match != match || len(l.tcpQueue) != 0 {
		t.Fatal("scoped Ready queued or changed target")
	}
	l.mu.Unlock()
	if err := l.readyMatch(clients[3].token, "missing"); err == nil {
		t.Fatal("unknown match accepted")
	}
	l.handle(Event{MatchID: match, Kind: "START"})
	if err := l.readyMatch(clients[3].token, match); err == nil {
		t.Fatal("new admission after START")
	}
	stateIs(t, l, clients[3].token, "idle")
	select {
	case <-p.requests:
		t.Fatal("scoped Ready allocated another worker")
	case <-time.After(20 * time.Millisecond):
	}
}
func TestScopedReadyCapacityAndAdmissionFailure(t *testing.T) {
	for _, kind := range []string{"full", "closed", "revoke-ok", "revoke-failed"} {
		t.Run(kind, func(t *testing.T) {
			l, p, clients, match := scopedFixture(t)
			l.mu.Lock()
			m := l.matches[match]
			switch kind {
			case "full":
				m.capacity = 2
			case "closed":
				m.isAdmissionClosed = true
			}
			l.mu.Unlock()
			if kind == "revoke-ok" || kind == "revoke-failed" {
				p.worker.mu.Lock()
				p.worker.fail = true
				p.worker.failRevoke = kind == "revoke-failed"
				p.worker.mu.Unlock()
			}
			if l.readyMatch(clients[2].token, match) == nil {
				t.Fatal("unsafe Ready accepted")
			}
			stateIs(t, l, clients[2].token, "idle")
			l.mu.Lock()
			defer l.mu.Unlock()
			if len(l.tcpQueue) != 0 {
				t.Fatal("scoped Ready entered next-match queue")
			}
			if kind == "revoke-failed" && l.matches[match] != nil {
				t.Fatal("uncertain admission retained")
			}
			if kind == "revoke-ok" && !l.matches[match].isAdmissionClosed {
				t.Fatal("admission did not close")
			}
		})
	}
}
