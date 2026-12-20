// クライアントへのマップデータの中継と範囲検証を検証するテスト。

package lobby

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"strings"
	"testing"
	"time"
)

type mapTestWorker struct {
	testAdminWorker
	calls int
}

// AdminForMatchは固定された試合の架空マップだけを返すSSH中継モック。
func (w *mapTestWorker) AdminForMatch(_ context.Context, match, method, path string, _ []byte) (int, []byte, error) {
	w.calls++
	if match != "match-1" || method != "GET" {
		return 409, nil, nil
	}
	if path == "/v1/map/manifest" {
		return 200, []byte(`{"match_id":"match-1","manifest":{"name":"../../not-a-path","size":3,"sha256":"` + strings.Repeat("a", 64) + `","fingerprint":"0000000000000001","models":[]}}`), nil
	}
	data, _ := json.Marshal(map[string]any{"match_id": "match-1", "offset": 0, "data": []byte("abc")})
	return 200, data, nil
}

// TestMapRelayScopesAndBoundsはJOIN・割当て・試合ID・offsetを検証し、上限内のbinaryフレームへ変換する。
func TestMapRelayScopesAndBounds(t *testing.T) {
	w := &mapTestWorker{}
	s := &session{member: "7", match: "match-1"}
	l := &Lobby{sessions: map[string]*session{"token": s}, matches: map[string]*match{"match-1": {worker: w, members: map[string]*participant{"7": {session: s}}}}}
	p := &tcpPeer{server: &TCPServer{lobby: l, connectionContext: context.Background()}, sessionToken: "token", sendQueue: make(chan []byte, 16), closedSignal: make(chan struct{})}
	request := TCPPacket(TCP_MAP_MANIFEST_REQUEST, 1, TCPString("match-1"))
	if !p.Handle(request[4:]) {
		t.Fatal("manifest request")
	}
	packet := <-p.sendQueue
	if packet[4] != TCP_MAP_MANIFEST || len(packet) > TCP_MAX_FRAME+4 {
		t.Fatal("manifest response")
	}
	header := make([]byte, 4)
	if !p.Handle(TCPPacket(TCP_MAP_CHUNK_REQUEST, 2, TCPString("match-1"), header)[4:]) {
		t.Fatal("chunk request")
	}
	packet = <-p.sendQueue
	if packet[4] != TCP_MAP_CHUNK || string(packet[len(packet)-3:]) != "abc" {
		t.Fatal("chunk response")
	}
	if !p.Handle(TCPPacket(TCP_MAP_MANIFEST_REQUEST, 3, TCPString("old-match"))[4:]) {
		t.Fatal("stale response")
	}
	if (<-p.sendQueue)[4] != TCP_MAP_ERROR || w.calls != 2 {
		t.Fatal("stale request reached worker")
	}
	for i := 0; i < 10; i++ {
		if !p.Handle(request[4:]) || (<-p.sendQueue)[4] != TCP_MAP_MANIFEST {
			t.Fatal("cached manifest")
		}
	}
	if w.calls != 2 {
		t.Fatal("duplicate reads reached worker")
	}
	binary.BigEndian.PutUint32(header, 256*1024)
	if p.Handle(TCPPacket(TCP_MAP_CHUNK_REQUEST, 4, TCPString("match-1"), header)[4:]) {
		t.Fatal("oversize offset")
	}
	p.sessionToken = ""
	if p.Handle(request[4:]) {
		t.Fatal("unjoined map request")
	}
}

// TestAdminLeaseCancellationはPREPARE待ちの期限切れ要求を実行せず、後続の正常要求を通す。
func TestAdminLeaseCancellation(t *testing.T) {
	var mutex contextMutex
	mutex.Lock()
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Millisecond)
	defer cancel()
	if mutex.LockContext(ctx) {
		t.Fatal("expired request acquired lease")
	}
	mutex.Unlock()
	if !mutex.LockContext(context.Background()) {
		t.Fatal("next lease")
	}
	mutex.Unlock()
}
