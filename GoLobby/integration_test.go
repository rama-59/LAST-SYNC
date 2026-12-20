// 実際のワーカーと通信するロビーの統合動作を検証するテスト。

// HTTPロビーから実GoBattleワーカーのUDP参加・再利用までを通す任意実行の結合試験。
// HK_LOBBY_TEST_BINARYでビルド済みサーバーを指定した場合だけ実行する。
package lobby

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// TestRealWorkerHTTPAndUDPはHTTP → Goの割り当て → 実C++標準入力 → UDPの経路を通す。
// HK_LOBBY_TEST_BINARYにはローカルでビルド済みのGoBattleサーバーを指定する。
func TestRealWorkerHTTPAndUDP(t *testing.T) {
	executable := os.Getenv("HK_LOBBY_TEST_BINARY")
	if executable == "" {
		t.Skip("set HK_LOBBY_TEST_BINARY to a local GoBattle server")
	}
	executable, err := filepath.Abs(executable)
	if err != nil {
		t.Fatal(err)
	}
	directory, err := filepath.Abs("..")
	if err != nil {
		t.Fatal(err)
	}
	probe, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := probe.LocalAddr().(*net.UDPAddr).Port
	probe.Close()
	p, err := NewLocalProvider(ProcessConfig{Executable: executable, Args: []string{"--lobby-managed", "--port={port}"}, Directory: directory, Host: "127.0.0.1", BasePort: port, Count: 1})
	if err != nil {
		t.Fatal(err)
	}
	cfg := DefaultConfig()
	cfg.Capacity = 3
	cfg.Load = 10 * time.Millisecond
	l, err := New(cfg, p)
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	server := httptest.NewServer(l.Handler())
	defer server.Close()
	request := func(method, path, token string) string {
		t.Helper()
		req, _ := http.NewRequest(method, server.URL+path, nil)
		if token != "" {
			req.Header.Set("Authorization", "Bearer "+token)
		}
		res, err := http.DefaultClient.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer res.Body.Close()
		body, err := io.ReadAll(res.Body)
		if err != nil {
			t.Fatal(err)
		}
		if res.StatusCode != 200 {
			t.Fatalf("%s returned %d", path, res.StatusCode)
		}
		return strings.TrimSpace(string(body))
	}
	tokens := []string{request("POST", "/session", ""), request("POST", "/session", ""), request("POST", "/session", "")}
	request("POST", "/ready", tokens[0])
	if request("GET", "/state", tokens[0]) != "queued" {
		t.Fatal("allocated below threshold")
	}
	request("POST", "/ready", tokens[1])
	stateIs(t, l, tokens[0], "assigned")
	first := strings.Fields(request("GET", "/state", tokens[0]))
	p.mu.Lock()
	firstPID := p.slots[0].worker.cmd.Process.Pid
	p.mu.Unlock()
	clients := make([]*udpTestClient, 0, 3)
	defer func() {
		for _, c := range clients {
			c.conn.Close()
		}
	}()
	connect := func(token, name string) *udpTestClient {
		t.Helper()
		fields := strings.Fields(request("GET", "/state", token))
		if len(fields) != 5 {
			t.Fatal("missing assignment")
		}
		join, err := hex.DecodeString(fields[3])
		if err != nil {
			t.Fatal(err)
		}
		c := newUDPTestClient(t, net.JoinHostPort(fields[1], fields[2]), name, join)
		clients = append(clients, c)
		deadline := time.Now().Add(3 * time.Second)
		for c.id == 0 && time.Now().Before(deadline) {
			c.send(t, 1, c.handshake)
			for _, other := range clients {
				other.read(t)
			}
		}
		if c.id == 0 {
			t.Fatal("real worker rejected admitted UDP client")
		}
		return c
	}
	a := connect(tokens[0], "one")
	b := connect(tokens[1], "two")
	if a.id == b.id {
		t.Fatal("client IDs collided")
	}
	request("POST", "/ready", tokens[2])
	stateIs(t, l, tokens[2], "assigned")
	c := connect(tokens[2], "three")
	if c.id == a.id || c.id == b.id {
		t.Fatal("client IDs collided")
	}
	WaitForRealMatchStart(t, l, first[4], clients)
	stateIs(t, l, tokens[0], "playing")
	for _, token := range tokens {
		request("POST", "/leave", token)
		stateIs(t, l, token, "idle")
	}
	request("POST", "/ready", tokens[0])
	request("POST", "/ready", tokens[1])
	// The running C++ match owns a 60-second empty grace after the explicit
	// leaves above. New Ready sessions wait for its CANCEL/RESET before this
	// single worker slot can be reused; the usual two-second assertion is too
	// short for this existing production policy.
	reuseDeadline := time.Now().Add(65 * time.Second)
	for time.Now().Before(reuseDeadline) {
		state, stateErr := l.State(tokens[0])
		if stateErr == nil && strings.HasPrefix(state, "assigned ") {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	stateIs(t, l, tokens[0], "assigned")
	next := strings.Fields(request("GET", "/state", tokens[0]))
	if next[4] == first[4] {
		t.Fatal("match ID reused")
	}
	p.mu.Lock()
	secondPID := p.slots[0].worker.cmd.Process.Pid
	p.mu.Unlock()
	if secondPID != firstPID {
		t.Fatal("real worker process was not reused")
	}
	connect(tokens[0], "again")
	for _, token := range tokens[:2] {
		request("POST", "/leave", token)
	}
	t.Log("HTTP threshold, READY/ADMIT, 3 UDP clients, full start, explicit leave, RESET and same-process reuse passed")
}

type udpTestClient struct {
	conn      *net.UDPConn
	handshake []byte
	id        uint32
	ack       uint16
}

// newUDPTestClientは共有プロトコルの版とロビー発行の参加トークンで、実ワーカーへ接続する。
func newUDPTestClient(t *testing.T, address, name string, join []byte) *udpTestClient {
	t.Helper()
	source, err := os.ReadFile(filepath.Join("..", "Protocol", "BattleProtocol.json"))
	if err != nil {
		t.Fatal(err)
	}
	var contract struct {
		ProtocolVersion uint16
	}
	if err := json.Unmarshal(source, &contract); err != nil || contract.ProtocolVersion == 0 {
		t.Fatal("invalid battle protocol contract", err)
	}
	addr, err := net.ResolveUDPAddr("udp", address)
	if err != nil {
		t.Fatal(err)
	}
	conn, err := net.DialUDP("udp", nil, addr)
	if err != nil {
		t.Fatal(err)
	}
	b := bytes.NewBuffer(nil)
	binary.Write(b, binary.BigEndian, contract.ProtocolVersion)
	b.WriteByte(byte(len(name)))
	b.WriteString(name)
	b.Write(join)
	b.WriteByte(1)
	binary.Write(b, binary.BigEndian, uint64(123456))
	return &udpTestClient{conn: conn, handshake: b.Bytes()}
}

// sendは種別・本文長・受信確認番号を含むUDPヘッダーを付けて送信する。
func (c *udpTestClient) send(t *testing.T, kind byte, payload []byte) {
	t.Helper()
	b := make([]byte, 5+len(payload))
	b[0] = kind
	binary.BigEndian.PutUint16(b[1:3], uint16(len(payload)))
	binary.BigEndian.PutUint16(b[3:5], c.ack)
	copy(b[5:], payload)
	if _, err := c.conn.Write(b); err != nil {
		t.Fatal(err)
	}
}

// readはUDPパケットを検査し、信頼性付きパケットでは連番順に本文を渡して受信確認を返す。
func (c *udpTestClient) read(t *testing.T) {
	t.Helper()
	_ = c.conn.SetReadDeadline(time.Now().Add(20 * time.Millisecond))
	b := make([]byte, 65535)
	n, err := c.conn.Read(b)
	if err != nil {
		if e, ok := err.(net.Error); ok && e.Timeout() {
			return
		}
		t.Fatal(err)
	}
	if n < 5 || int(binary.BigEndian.Uint16(b[1:3])) != n-5 {
		t.Fatal("malformed UDP packet")
	}
	kind := b[0]
	payload := b[5:n]
	if kind == 30 {
		if len(payload) < 1 {
			t.Fatal("malformed reliable packet")
		}
		offset := 1
		for i := 0; i < int(payload[0]); i++ {
			if offset+5 > len(payload) {
				t.Fatal("truncated reliable header")
			}
			seq := binary.BigEndian.Uint16(payload[offset:])
			nested := payload[offset+2]
			size := int(binary.BigEndian.Uint16(payload[offset+3:]))
			offset += 5
			if offset+size > len(payload) {
				t.Fatal("truncated reliable payload")
			}
			if seq == c.ack+1 {
				c.ack = seq
				c.deliver(t, nested, payload[offset:offset+size])
			}
			offset += size
		}
		c.send(t, 33, nil)
	} else {
		c.deliver(t, kind, payload)
	}
}

// deliverはHandshakeAckからクライアントIDを取得し、応答内の値を含めたPingを送って通信を継続する。
func (c *udpTestClient) deliver(t *testing.T, kind byte, payload []byte) {
	if kind == 20 {
		if c.id != 0 {
			return
		}
		if len(payload) != 8 {
			t.Fatal("malformed admission probe")
		}
		c.send(t, 21, payload)
		return
	}
	if kind == 3 {
		t.Fatalf("battle admission rejected: %x", payload)
	}
	if kind == 2 {
		if len(payload) < 8 {
			t.Fatal("short handshake")
		}
		id := binary.BigEndian.Uint32(payload)
		if c.id != 0 && c.id != id {
			t.Fatal("identity changed")
		}
		c.id = id
		b := make([]byte, 8)
		binary.BigEndian.PutUint32(b, 1234)
		copy(b[4:], payload[4:8])
		c.send(t, 20, b)
	}
}

// WaitForRealMatchStart keeps every UDP participant alive during the server-owned countdown.
func WaitForRealMatchStart(_t *testing.T, _lobby *Lobby, _matchID string, _clients []*udpTestClient) {
	_t.Helper()
	deadline := time.Now().Add(13 * time.Second)
	for time.Now().Before(deadline) {
		_lobby.mu.Lock()
		current := _lobby.matches[_matchID]
		isStarted := false
		if current != nil {
			isStarted = current.started
		}
		_lobby.mu.Unlock()
		if isStarted {
			return
		}
		for _, client := range _clients {
			client.send(_t, 20, make([]byte, 8))
			client.read(_t)
		}
		time.Sleep(10 * time.Millisecond)
	}
	_t.Fatal("real worker did not start after its ten-second countdown")
}
