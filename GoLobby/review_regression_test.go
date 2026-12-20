// 管理 API や TCP 通信で発生した問題の回帰確認を検証するテスト。

package lobby

import (
	"context"
	"encoding/base64"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"testing"
	"time"
)

type adminCapture struct {
	mu     sync.Mutex
	lines  []string
	worker *processWorker
}

func (c *adminCapture) Close() error { return nil }
func (c *adminCapture) Write(data []byte) (int, error) {
	c.mu.Lock()
	c.lines = append(c.lines, string(data))
	c.mu.Unlock()
	parts := strings.Fields(string(data))
	c.worker.readAdminLine("HKLOBBY ADMIN " + parts[1] + " 200 " + base64.RawStdEncoding.EncodeToString([]byte(`{}`)))
	return len(data), nil
}

func TestAdminEncodedLineLimit(t *testing.T) {
	capture := &adminCapture{}
	w := &processWorker{match: "match-1", stdin: capture, done: make(chan struct{}), waits: make(map[string]chan struct{})}
	capture.worker = w
	for _, test := range []struct {
		path  string
		body  []byte
		valid bool
	}{
		{"/v1/state", []byte(strings.Repeat("x", 4096)), true},
		{"/v1/requests/" + strings.Repeat("x", 5000), nil, true},
		{"/v1/requests/" + strings.Repeat("x", 7000), nil, false},
		{"/v1/requests/" + strings.Repeat("x", 2500), []byte(strings.Repeat("x", 4096)), false},
	} {
		before := len(capture.lines)
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		_, _, err := w.AdminForMatch(ctx, "match-1", "POST", test.path, test.body)
		cancel()
		if (err == nil) != test.valid {
			t.Errorf("valid=%v: %v", test.valid, err)
		}
		if !test.valid {
			if len(capture.lines) != before {
				t.Error("oversize line sent to worker")
			}
		}
	}
}

type rejectingMapWorker struct{ mapTestWorker }

func (w *rejectingMapWorker) AdminForMatch(ctx context.Context, match, method, path string, body []byte) (int, []byte, error) {
	if path == "/v1/map/chunk/3072" {
		w.calls++
		return 400, nil, nil
	}
	return w.mapTestWorker.AdminForMatch(ctx, match, method, path, body)
}

func TestMapInvalidOffsetDoesNotPoisonMatch(t *testing.T) {
	w := &rejectingMapWorker{}
	s := &session{member: "7", match: "match-1"}
	l := &Lobby{sessions: map[string]*session{"token": s}, matches: map[string]*match{"match-1": {worker: w, members: map[string]*participant{"7": {session: s}}}}}
	p := &tcpPeer{server: &TCPServer{lobby: l, connectionContext: context.Background()}, sessionToken: "token", sendQueue: make(chan []byte, 16), closedSignal: make(chan struct{})}
	p.Handle(TCPPacket(TCP_MAP_MANIFEST_REQUEST, 1, TCPString("match-1"))[4:])
	<-p.sendQueue
	p.Handle(TCPPacket(TCP_MAP_CHUNK_REQUEST, 2, TCPString("match-1"), TCPUint32(3072))[4:])
	if (<-p.sendQueue)[4] != TCP_MAP_ERROR {
		t.Fatal("invalid offset accepted")
	}
	if w.calls != 1 {
		t.Error("out of range offset reached worker")
	}
	p.Handle(TCPPacket(TCP_MAP_CHUNK_REQUEST, 3, TCPString("match-1"), TCPUint32(0))[4:])
	if (<-p.sendQueue)[4] != TCP_MAP_CHUNK {
		t.Error("one client poisoned shared cache")
	}
}

func TestMapClientErrorsDoNotBackoff(t *testing.T) {
	w := &rejectingMapWorker{}
	cache := &mapRelayCache{}
	code, _, _ := cache.fetch(context.Background(), w, "match-1", "/v1/map/chunk/3072")
	if code != 400 {
		t.Fatal(code)
	}
	code, _, _ = cache.fetch(context.Background(), w, "match-1", "/v1/map/chunk/0")
	if code != 200 {
		t.Fatal("4xx poisoned another request:", code)
	}
}

// JOIN前は正しいPONGを送り続けても専用期限で閉じる。
func TestTCPJoinDeadlineIgnoresPong(t *testing.T) {
	l, _ := setup(t, 2)
	cfg := DefaultTCPConfig()
	cfg.JoinTimeout = 60 * time.Millisecond
	cfg.ReceiveTimeout = time.Second
	cfg.PingInterval = 10 * time.Millisecond
	cfg.Logf = nil
	client := DialTCPTest(t, StartTCPTest(t, l, cfg))
	client.conn.SetReadDeadline(time.Now().Add(300 * time.Millisecond))
	for {
		var header [4]byte
		if _, err := io.ReadFull(client.conn, header[:]); err != nil {
			if timeout, ok := err.(net.Error); ok {
				if timeout.Timeout() {
					t.Fatal("PONG extended JOIN deadline")
				}
			}
			break
		}
		size := binary.BigEndian.Uint32(header[:])
		if size < 5 {
			t.Fatal("short frame")
		}
		if size > TCP_MAX_FRAME {
			t.Fatal("oversize frame")
		}
		body := make([]byte, size)
		if _, err := io.ReadFull(client.conn, body); err != nil {
			t.Fatal(err)
		}
		if body[0] == TCP_PING {
			client.conn.Write(TCPPacket(TCP_PONG, 0, body[5:9]))
		}
	}
}

// JOIN期限はPROXY/TLS待ちでも進む。各ハンドシェイクの専用期限より短い設定を検証する。
func TestTCPJoinDeadlineIncludesHandshake(t *testing.T) {
	for _, mode := range []string{"proxy", "tls"} {
		t.Run(mode, func(t *testing.T) {
			cfg := DefaultTCPConfig()
			cfg.JoinTimeout = 60 * time.Millisecond
			cfg.Logf = nil
			if mode == "proxy" {
				cfg.ProxyProtocol = true
			} else {
				cfg.TLSConfig = NewTCPTLSFixture(t, false).serverConfig
			}
			_, server, address := StartTCPTLSTest(t, cfg)
			client := DialTCPTest(t, address)
			WaitTCPTLSPeers(t, server, 1)
			client.conn.SetReadDeadline(time.Now().Add(300 * time.Millisecond))
			_, err := client.conn.Read(make([]byte, 64))
			if err == nil {
				t.Fatal("unexpected pre-handshake response")
			}
			if timeout, ok := err.(net.Error); ok {
				if timeout.Timeout() {
					t.Fatal("handshake outlived JOIN deadline")
				}
			}
		})
	}
}

func TestTCPConnectionLimits(t *testing.T) {
	for _, proxy := range []bool{false, true} {
		t.Run(fmt.Sprint(proxy), func(t *testing.T) {
			l, _ := setup(t, 2)
			cfg := DefaultTCPConfig()
			cfg.MaxConnections = 2
			cfg.MaxConnectionsPerIP = 1
			cfg.ProxyProtocol = proxy
			cfg.Logf = nil
			address := StartTCPTest(t, l, cfg)
			open := func(ip string) *tcpTestClient {
				c := DialTCPTest(t, address)
				if proxy {
					io.WriteString(c.conn, "PROXY TCP4 "+ip+" 192.0.2.1 1234 8081\r\n")
				}
				return c
			}
			first := open("203.0.113.1")
			first.Join(t, l, "first")
			rejected := open("203.0.113.1")
			rejected.conn.Write(TCPPacket(TCP_JOIN, 1, TCPString("excess")))
			assertTCPRejected(t, rejected)
			if proxy {
				second := open("203.0.113.2")
				second.Join(t, l, "second")
				third := open("203.0.113.3")
				third.conn.Write(TCPPacket(TCP_JOIN, 1, TCPString("excess")))
				assertTCPRejected(t, third)
			}
		})
	}
}

func assertTCPRejected(t *testing.T, client *tcpTestClient) {
	t.Helper()
	client.conn.SetReadDeadline(time.Now().Add(300 * time.Millisecond))
	_, err := client.conn.Read(make([]byte, 64))
	if err == nil {
		t.Fatal("excess connection received a frame")
	}
	if timeout, ok := err.(net.Error); ok {
		if timeout.Timeout() {
			t.Fatal("excess connection remained open")
		}
	}
}

// ヘッダー未送信の接続にも全体枠を適用し、切断後に同じ枠・IPを再利用できる。
func TestTCPPendingConnectionLimitAndRelease(t *testing.T) {
	for _, proxy := range []bool{false, true} {
		t.Run(fmt.Sprint(proxy), func(t *testing.T) {
			cfg := DefaultTCPConfig()
			cfg.ProxyProtocol = proxy
			cfg.MaxConnections = 1
			cfg.MaxConnectionsPerIP = 1
			l, server, address := StartTCPTLSTest(t, cfg)
			pending := DialTCPTest(t, address)
			WaitTCPTLSPeers(t, server, 1)
			assertTCPRejected(t, DialTCPTest(t, address))
			pending.conn.Close()
			WaitTCPTLSPeers(t, server, 0)
			next := DialTCPTest(t, address)
			if proxy {
				io.WriteString(next.conn, "PROXY TCP4 203.0.113.1 192.0.2.1 1234 8081\r\n")
			}
			next.Join(t, l, "next")
			next.conn.Close()
			WaitTCPTLSPeers(t, server, 0)
			server.connectionMutex.Lock()
			defer server.connectionMutex.Unlock()
			if len(server.ipConnections) != 0 {
				t.Fatal("source IP reservation leaked")
			}
		})
	}
}

func TestTCPIPChatBudgetConcurrentAndExpiry(t *testing.T) {
	server := &TCPServer{config: DefaultTCPConfig(), ipChatWindows: make(map[string]tcpChatWindow)}
	server.config.MaxConnections = 2
	now := time.Now()
	allowed := make(chan bool, 40)
	var writers sync.WaitGroup
	for index := 0; index < cap(allowed); index++ {
		writers.Add(1)
		go func() { defer writers.Done(); allowed <- server.AllowIPChat("203.0.113.1", now) }()
	}
	writers.Wait()
	close(allowed)
	count := 0
	for accepted := range allowed {
		if accepted {
			count++
		}
	}
	if count != TCP_CHAT_LIMIT_PER_WINDOW {
		t.Fatalf("shared IP accepted %d posts", count)
	}
	if !server.AllowIPChat("203.0.113.2", now) {
		t.Fatal("other IP lost its budget")
	}
	if server.AllowIPChat("203.0.113.3", now) {
		t.Fatal("IP history exceeded memory bound")
	}
	if !server.AllowIPChat("203.0.113.1", now.Add(TCP_CHAT_WINDOW)) {
		t.Fatal("expired budget did not recover")
	}
	if !server.AllowIPChat("203.0.113.3", now.Add(TCP_CHAT_WINDOW)) {
		t.Fatal("expired IP history was not collected")
	}
}

func TestTCPChatSharedIPBudget(t *testing.T) {
	l, _ := setup(t, 2)
	cfg := DefaultTCPConfig()
	cfg.ProxyProtocol = true
	address := StartTCPTest(t, l, cfg)
	for index := 0; index < TCP_CHAT_LIMIT_PER_WINDOW+2; index++ {
		client := DialTCPTest(t, address)
		ip := "203.0.113.1"
		if index == TCP_CHAT_LIMIT_PER_WINDOW+1 {
			ip = "203.0.113.2"
		}
		io.WriteString(client.conn, "PROXY TCP4 "+ip+" 192.0.2.1 1234 8081\r\n")
		client.Join(t, l, fmt.Sprint(index))
		request := client.Send(t, TCP_CHAT_SEND, TCPString(fmt.Sprintf("%032x", index+1)), TCPString("hello"))
		for {
			frame := client.Read(t)
			if frame.request != request {
				continue
			}
			want := byte(TCP_CHAT_ACK)
			if index == TCP_CHAT_LIMIT_PER_WINDOW {
				want = TCP_CHAT_REJECTED
			}
			if frame.opcode != want {
				t.Fatalf("post %d: got %d want %d", index, frame.opcode, want)
			}
			break
		}
		client.conn.Close()
	}
}

func TestTCPDetachedSessionsRemovedAtMatchEnd(t *testing.T) {
	for _, kind := range []string{"RESULT", "DEAD", "CANCEL", "START"} {
		t.Run(kind, func(t *testing.T) {
			l, _ := setup(t, 2)
			s := &session{token: "gone", member: "7", match: "match-1", isTCP: true, isTransferred: true, seen: time.Now()}
			l.mu.Lock()
			l.sessions[s.token] = s
			l.matches[s.match] = &match{id: s.match, isTCP: true, cancel: func() {}, members: map[string]*participant{"7": {session: s}}}
			l.mu.Unlock()
			l.handle(Event{MatchID: "match-1", Kind: kind})
			l.mu.Lock()
			defer l.mu.Unlock()
			if l.sessions[s.token] != nil {
				t.Fatal("disconnected TCP session retained after match")
			}
		})
	}
}

func TestTCPAllocationEventIncludesFailureDetail(t *testing.T) {
	for _, kind := range []string{"DEAD", "CANCEL"} {
		t.Run(kind, func(t *testing.T) {
			l, p := setup(t, 2)
			address := StartTCPTest(t, l, DefaultTCPConfig())
			a, b := DialTCPTest(t, address), DialTCPTest(t, address)
			a.Join(t, l, "a")
			b.Join(t, l, "b")
			a.Ready(t, 1)
			b.Ready(t, 1)
			spec := receiveSpec(t, p)
			l.handle(Event{MatchID: spec.MatchID, Kind: kind})
			frame := a.Until(t, TCP_ERROR, 0)
			reader := tcpReader{data: frame.payload}
			if reader.String() != "battle server allocation failed" {
				t.Fatal("allocation failure detail missing")
			}
		})
	}
}

// 停止待ちを起動期限から外し、呼出元期限による枠待ち失敗でもVMを除外しない。
func TestVMPoolAcquireDuringIdleShutdown(t *testing.T) {
	for _, expires := range []bool{false, true} {
		t.Run(fmt.Sprint(expires), func(t *testing.T) {
			provider, power := powerFixture(t, time.Hour)
			pool := newVMPool([]vmPoolNode{nodeConfig("one", 55001, provider)})
			defer pool.Close()
			worker, err := pool.Acquire(context.Background(), powerSpec("first"))
			if err != nil {
				t.Fatal(err)
			}
			if err = pool.Release(context.Background(), worker); err != nil {
				t.Fatal(err)
			}
			power.stopping = make(chan struct{}, 1)
			power.proceed = make(chan struct{})
			defer close(power.proceed)
			provider.power.mu.Lock()
			generation := provider.power.idleGeneration
			provider.power.mu.Unlock()
			stopped := make(chan struct{})
			go func() { provider.power.shutdownIdle(generation); close(stopped) }()
			<-power.stopping
			pool.bootTimeout = time.Second
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			if expires {
				cancel()
				ctx, cancel = context.WithTimeout(context.Background(), 40*time.Millisecond)
			}
			defer cancel()
			type outcome struct {
				worker Worker
				err    error
			}
			result := make(chan outcome, 1)
			go func() { w, err := pool.Acquire(ctx, powerSpec("next")); result <- outcome{w, err} }()
			// 起動期限より長く停止処理を保持する。
			time.Sleep(1200 * time.Millisecond)
			power.proceed <- struct{}{}
			<-stopped
			got := <-result
			if expires {
				if got.err == nil {
					t.Fatal("caller deadline ignored")
				}
				pool.mu.Lock()
				cooldown := pool.nodes[0].cooldown
				pool.mu.Unlock()
				if !cooldown.IsZero() {
					t.Fatal("slot wait caused VM cooldown")
				}
			} else {
				if got.err != nil {
					t.Fatal("shutdown consumed boot timeout:", got.err)
				}
				pool.Release(context.Background(), got.worker)
			}
		})
	}
}
