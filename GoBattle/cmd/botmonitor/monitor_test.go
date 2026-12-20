package main

import (
	"context"
	"fmt"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"

	"hkframework/battle/internal/loadbot"
)

func TestMonitorAdmission(t *testing.T) {
	s := settings{Private: true, Count: 100, Mode: 5, WaitSeconds: 60, Seconds: 30, RampMS: 10}
	cfg, err := s.config()
	if err != nil || cfg.LobbyConcurrency != 100 || cfg.Bots != 100 || cfg.MatchMode != 5 {
		t.Fatal(cfg, err)
	}
	for _, count := range []int{0, 101} {
		s.Count = count
		if _, err = s.config(); err == nil {
			t.Fatal(count)
		}
	}
	s.Count = 1
	s.Private = false
	s.Lobby = "tcp://192.168.1.1:8081"
	if _, err = s.config(); err == nil {
		t.Fatal("remote plaintext")
	}
	s.Lobby = "tls://lobby.example:8081"
	s.LAN = "192.168.1.2"
	cfg, err = s.config()
	if err != nil || cfg.LobbyConnectAddress != "192.168.1.2:8081" || cfg.BattleHost != s.LAN || cfg.LobbyURL != s.Lobby {
		t.Fatal(cfg, err)
	}
}

func TestMonitorActions(t *testing.T) {
	m := new(monitor)
	m.current = report{Run: 1, Running: true, Manual: true, Rows: make([]row, 1)}
	m.gate = make(chan struct{})
	gate := m.gate
	h := handler(context.Background(), "127.0.0.1:28180", m)
	for _, test := range []struct {
		origin    string
		run, code int
	}{
		{"http://untrusted.example", 1, 403}, {"http://127.0.0.1:28180", 2, 409},
		{"http://127.0.0.1:28180", 1, 204}, {"http://127.0.0.1:28180", 1, 409},
	} {
		r := httptest.NewRequest("POST", "http://127.0.0.1:28180/ready", strings.NewReader(fmt.Sprintf("{\"Run\":%d}", test.run)))
		r.Header.Set("Origin", test.origin)
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		h.ServeHTTP(w, r)
		if w.Code != test.code {
			t.Fatal(w.Code, w.Body.String())
		}
	}
	select {
	case <-gate:
	default:
		t.Fatal("gate closed incorrectly")
	}
	m.lobby(0, "assigned", "match-1")
	m.update(loadbot.Progress{Result: loadbot.BotResult{Transferred: true, ClientID: 123, Snapshots: 21, LastSnapshotAgeMS: 14}, Started: true, HP: 92})
	snap := m.snapshot()
	r := snap.Rows[0]
	if r.Match != "match-1" || r.State != "playing" || r.ID != 123 || r.Snapshots != 21 || r.HP != 92 {
		t.Fatal(r)
	}
	m.update(loadbot.Progress{Result: loadbot.BotResult{Transferred: true, LastSnapshotAgeMS: 1000}, Started: true})
	if !m.snapshot().Rows[0].Stalled {
		t.Fatal("stale snapshot not detected")
	}
	m.update(loadbot.Progress{Result: loadbot.BotResult{Transferred: true, LastSnapshotAgeMS: 8}, Started: true})
	if m.snapshot().Rows[0].Stalled {
		t.Fatal("stale warning not cleared")
	}
	m.update(loadbot.Progress{Result: loadbot.BotResult{Error: "timeout"}, Done: true})
	if snap.Rows[0].State != "playing" || m.snapshot().Rows[0].State != "error" {
		t.Fatal("snapshot isolation")
	}
}

// 実行例はREADME参照。実際のGoLobbyとGoBattleを使い、外部回線には接続しない。
func TestPrivateLobby(t *testing.T) {
	if os.Getenv("HK_MONITOR_INTEGRATION") != "1" {
		t.Skip("local binaries and opt-in required")
	}
	m := new(monitor)
	defer m.shutdown()
	wait := func(state string, n int) {
		t.Helper()
		deadline := time.Now().Add(35 * time.Second)
		last := ""
		for {
			s := m.snapshot()
			counts := map[string]int{}
			matches := map[string]bool{}
			for _, r := range s.Rows {
				if r.Error != "" {
					t.Fatalf("bot %+v", r)
				}
				counts[r.State]++
				if r.Match != "" {
					matches[r.Match] = true
				}
				if state == "playing" && r.State == "playing" && (r.Snapshots == 0 || r.Ack == 0 || r.ID == 0) {
					counts["playing"]--
				}
			}
			if fmt.Sprint(counts) != last {
				last = fmt.Sprint(counts)
				t.Log(last)
			}
			if s.Error != "" || time.Now().After(deadline) {
				t.Fatalf("error=%s sample=%+v", s.Error, s.Rows[0])
			}
			if counts[state] == n {
				if state == "playing" && len(matches) != 1 {
					t.Fatal("not one match", matches)
				}
				return
			}
			time.Sleep(200 * time.Millisecond)
		}
	}
	for _, s := range []settings{
		{Count: 1, Mode: 1, Private: true, Seconds: 30, WaitSeconds: 60},
		{Count: 2, Mode: 1, Private: true, Seconds: 30, WaitSeconds: 60},
		{Count: 100, Mode: 5, Private: true, Manual: true, Seconds: 60, WaitSeconds: 90, RampMS: 10},
	} {
		if err := m.start(context.Background(), s); err != nil {
			t.Fatal(err)
		}
		if err := m.start(context.Background(), s); err == nil {
			t.Fatal("double start")
		}
		id := m.snapshot().Run
		if s.Manual {
			wait("idle", s.Count)
			if err := m.control(id, "ready"); err != nil {
				t.Fatal(err)
			}
		}
		if s.Count == 1 {
			wait("queued", s.Count)
		} else {
			wait("playing", s.Count)
		}
		if err := m.control(id, "stop"); err != nil {
			t.Fatal(err)
		}
		m.shutdown()
		wait("stopped", s.Count)
	}
}
