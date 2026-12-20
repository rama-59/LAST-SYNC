package lobby

import (
	"encoding/base64"
	"encoding/json"
	"strings"
	"testing"
)

// TestActivityBounds は保持件数、分割取得、追跡中の欠落、機密情報の除外を確認する。
func TestActivityBounds(t *testing.T) {
	l := &Lobby{}
	s := &session{name: "太郎", playerID: "1", token: "SECRET", address: "private-address", join: "secret-ticket"}
	for i := 0; i < activityCapacity+3; i++ {
		l.recordLocked("connect", s, "", "", nil)
	}
	page := l.activitySince(1)
	if !page.Gap || len(page.Events) != 128 || page.Events[0].Seq != 4 || !page.More {
		t.Fatal("gap/page")
	}
	b, _ := json.Marshal(page)
	for _, value := range []string{s.token, s.address, s.join} {
		if strings.Contains(string(b), value) {
			t.Fatal("private field")
		}
	}
	last := l.activitySince(activityCapacity + 2)
	if len(last.Events) != 1 || last.More || last.Epoch != page.Epoch || len(l.activitySince(last.Events[0].Seq).Events) != 0 {
		t.Fatal("cursor")
	}
}

// TestActivityBattle は同名の選手、試合をまたいだ遅延、偽の制御行と参加権の世代を検証する。
func TestActivityBattle(t *testing.T) {
	p := &LocalProvider{events: make(chan Event, 10), done: make(chan struct{})}
	w := &processWorker{owner: p}
	m := &match{id: "game", members: map[string]*participant{}}
	for _, id := range []string{"1", "2"} {
		m.members[id] = &participant{connected: true, session: &session{playerID: "player" + id, name: "同名", member: id}}
	}
	l := &Lobby{matches: map[string]*match{"game": m}}
	for _, line := range []string{"KILL 1 2", "RESPAWN 2", "RING 1", "CHAT 1 " + base64.RawStdEncoding.EncodeToString([]byte("<b>こんにちは</b>")), "FORFEIT 2", "CHAT 1 Cg", "CHAT 1 invalid!", "KILL 1 2 extra", "UNKNOWN 2"} {
		w.readLine("HKLOBBY ACTIVITY game " + line)
	}
	if len(p.events) != 5 {
		t.Fatal("unexpected control line", len(p.events))
	}
	for len(p.events) > 0 {
		l.handle(<-p.events)
	}
	l.handle(Event{"stale", "KILL", "1", "2"})
	m.members["2"].session.member = "3"
	l.handle(Event{"game", "KILL", "1", "2"})
	logs := l.activitySince(0).Events
	if len(logs) != 6 || logs[0].Kind != "kill" || logs[0].Player != "player1" || logs[0].Other != "player2" || logs[1].Kind != "death" || logs[1].Player != "player2" || logs[2].Kind != "respawn" || logs[3].Kind != "ring_death" || logs[4].Text != "<b>こんにちは</b>" || logs[5].Kind != "forfeit" {
		t.Fatal(logs)
	}
}

// TestOfflineRoyaleActivity は入場済みの切断者だけを死亡記録の対象にし、切断中の発言は無視する。
func TestOfflineRoyaleActivity(t *testing.T) {
	l := &Lobby{}
	m := &match{id: "game", mode: 5, started: true, members: map[string]*participant{
		"a": {connected: true, joined: true, session: &session{playerID: "a", member: "a"}},
		"b": {joined: true, session: &session{playerID: "b", member: "b"}},
		"c": {session: &session{playerID: "c", member: "c"}},
	}}
	for _, e := range []Event{{"game", "KILL", "a", "b"}, {"game", "RING", "b", ""}, {"game", "CHAT", "b", "no"}, {"game", "RING", "c", ""}} {
		l.recordBattleLocked(m, e)
	}
	events := l.activitySince(0).Events
	if len(events) != 3 || events[0].Kind != "kill" || events[1].Kind != "death" || events[2].Kind != "ring_death" {
		t.Fatal(events)
	}
}
