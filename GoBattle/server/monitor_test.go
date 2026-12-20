// 接続状況や配送状態の管理画面向け情報を検証するテスト。

package server

import (
	"encoding/json"
	"net"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"hkframework/battle/protocol"
)

// TestReliableTimingは累積ACK・未来ACK・再送・重複・折返しで計測履歴を検証する。
func TestReliableTiming(t *testing.T) {
	now := time.Now()
	var timing reliableTiming
	bundle, _ := protocol.EncodeReliable([]protocol.ReliableEntry{{Sequence: 65535, Type: protocol.Ping, Payload: protocol.EncodePong(1, 0)}, {Sequence: 0, Type: protocol.Ping, Payload: protocol.EncodePong(2, 0)}})
	timing.sentBundle(bundle, now)
	timing.acknowledge(10, now.Add(time.Millisecond))
	if len(timing.pending) != 2 || !timing.measured.IsZero() {
		t.Fatal("future ACK changed timing")
	}
	timing.acknowledge(0, now.Add(50*time.Millisecond))
	if len(timing.pending) != 0 || timing.rtt != 50 {
		t.Fatal("cumulative wrap timing")
	}
	timing.acknowledge(0, now.Add(90*time.Millisecond))
	if timing.rtt != 50 {
		t.Fatal("duplicate sampled")
	}
	timing.sentBundle(bundle, now.Add(time.Second))
	timing.sentBundle(bundle, now.Add(time.Second+100*time.Millisecond))
	timing.acknowledge(0, now.Add(2*time.Second))
	if timing.rtt != 50 || len(timing.pending) != 0 {
		t.Fatal("retransmit ambiguity sampled")
	}
}

// TestMonitorOwnershipAndPrivacyは管理スナップショットと既存stateを分離し、管理workerのリレーIPを返さない。
func TestMonitorOwnershipAndPrivacy(t *testing.T) {
	battle, _, _ := testServer(t)
	battle.admin = &AdminEndpoint{instance: strings.Repeat("a", 32), requests: make(chan adminCommand, 16)}
	now := time.Now()
	for id := uint32(2); id < 22; id++ {
		battle.sessions[id] = &session{id: id, name: "Synthetic", created: now.Add(-time.Second), lastReceive: now,
			addresses: map[string]*net.UDPAddr{"203.0.113.5:4567": {IP: net.ParseIP("203.0.113.5"), Port: 4567}}}
	}
	monitor := battle.monitorClients(now)
	if len(monitor.Clients) != 20 || monitor.Clients[0].RTT != nil || monitor.Clients[0].ConnectedMS != 1000 {
		t.Fatal("monitor count/time/unknown")
	}
	state, _ := json.Marshal(battle.adminState())
	if strings.Contains(string(state), "Synthetic") || strings.Contains(string(state), "203.0.113") {
		t.Fatal("state contains private client data")
	}
	battle.managed = true
	battle.admission.matchID = "match-1"
	battle.admission.members = map[string]*member{"ticket": {id: "player-1", clientID: 2}}
	monitor = battle.monitorClients(now)
	if monitor.Clients[0].PlayerID != "player-1" || monitor.Clients[0].Address != "" {
		t.Fatal("managed mapping/privacy")
	}
	battle.started, battle.ended, battle.tick = true, true, matchTicks+600
	if battle.monitorClients(now).Match.ElapsedMS != 300000 {
		t.Fatal("finished clock not frozen")
	}
	r := httptest.NewRequest("GET", "/v1/clients", nil)
	command, _, ok := parseAdminCommand(httptest.NewRecorder(), r)
	if !ok || command.operation != "clients" {
		t.Fatal("monitor route")
	}
	battle.admin.requests <- command
	battle.processAdmin()
	if (<-command.reply).monitor == nil {
		t.Fatal("owner did not snapshot")
	}
}

// TestClientsRejectUntrustedは新しい読み取り口にも既存の認証・Origin・loopback制約を適用する。
func TestClientsRejectUntrusted(t *testing.T) {
	battle, _, _ := testServer(t)
	a, err := battle.StartAdmin("127.0.0.1:0", strings.Repeat("a", 64))
	if err != nil {
		t.Fatal(err)
	}
	defer a.Close()
	for _, test := range []struct {
		remote, token, origin string
		code                  int
	}{
		{"127.0.0.1:1234", "", "", 401}, {"203.0.113.1:1234", a.token, "", 403}, {"127.0.0.1:1234", a.token, "https://example.invalid", 403},
	} {
		r := httptest.NewRequest("GET", "http://"+a.Address()+"/v1/clients", nil)
		r.Host = a.Address()
		r.RemoteAddr = test.remote
		r.Header.Set("Authorization", "Bearer "+test.token)
		r.Header.Set("Origin", test.origin)
		w := httptest.NewRecorder()
		a.handle(w, r)
		if w.Code != test.code {
			t.Fatal("monitor trust check")
		}
	}
}
