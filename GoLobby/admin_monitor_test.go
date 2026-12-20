// ロビーの接続状況を管理画面向けに集計する処理を検証するテスト。

package lobby

import (
	"encoding/base64"
	"encoding/json"
	"fmt"
	"strings"
	"testing"
)

// TestJoinClientAddressesは同名プレイヤーや別試合に依存せずplayer_idで照合し、workerのリレーIPを置換する。
func TestJoinClientAddresses(t *testing.T) {
	l := &Lobby{matches: map[string]*match{"match-1": {members: map[string]*participant{"7": {session: &session{address: "203.0.113.5:4567", addressSource: "trusted-proxy"}}}}}}
	body := []byte(`{"match_id":"match-1","clients":[{"player_id":"7","name":"Synthetic","address":"192.0.2.99:54000"}]}`)
	result, ok := l.joinClientAddresses("match-1", body)
	if !ok || !strings.Contains(string(result), "203.0.113.5:4567") || strings.Contains(string(result), "192.0.2.99") {
		t.Fatal("join or privacy failed")
	}
	for _, bad := range []string{strings.Replace(string(body), "match-1", "match-2", 1), strings.Replace(string(body), `"7"`, `"8"`, 1), `{"match_id":"match-1","clients":null}`} {
		if _, ok := l.joinClientAddresses("match-1", []byte(bad)); ok {
			t.Fatal("stale or unbound monitor accepted")
		}
	}
	var decoded map[string]json.RawMessage
	if json.Unmarshal(result, &decoded) != nil {
		t.Fatal("invalid joined JSON")
	}
}

// State-only boundary test; does not run a 100-player load session.
func TestHundredClientMonitorAndControlReply(t *testing.T) {
	l := &Lobby{matches: map[string]*match{"m": {members: map[string]*participant{}}}}
	clients := []map[string]any{}
	for i := 1; i <= 100; i++ {
		id := fmt.Sprint(i)
		l.matches["m"].members[id] = &participant{session: &session{address: "[2001:db8:ffff:ffff:ffff:ffff:ffff:ffff]:65535", addressSource: "trusted-proxy"}}
		clients = append(clients, map[string]any{"player_id": id, "name": strings.Repeat("<", 48), "padding": strings.Repeat("x", 300)})
	}
	body, _ := json.Marshal(map[string]any{"match_id": "m", "clients": clients})
	if len(body) <= 32768 {
		t.Fatal("boundary fixture too small")
	}
	joined, ok := l.joinClientAddresses("m", body)
	if !ok || len(joined) > adminMonitorMaxBytes {
		t.Fatal("100-player monitor rejected")
	}
	id := strings.Repeat("a", 32)
	replies := make(chan workerAdminReply, 1)
	w := &processWorker{adminReplies: map[string]chan workerAdminReply{id: replies}}
	w.readAdminLine("HKLOBBY ADMIN " + id + " 200 " + base64.RawStdEncoding.EncodeToString(joined))
	select {
	case reply := <-replies:
		if string(reply.body) != string(joined) {
			t.Fatal("reply changed")
		}
	default:
		t.Fatal("large control reply rejected")
	}
	clients = append(clients, clients[0])
	bad, _ := json.Marshal(map[string]any{"match_id": "m", "clients": clients})
	if _, ok := l.joinClientAddresses("m", bad); ok {
		t.Fatal("101 clients accepted")
	}
	if _, ok := l.joinClientAddresses("m", make([]byte, adminMonitorMaxBytes+1)); ok {
		t.Fatal("oversized body accepted")
	}
}
