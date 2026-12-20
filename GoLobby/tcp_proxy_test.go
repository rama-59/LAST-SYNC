// PROXY ヘッダーからの接続元アドレスの取得を検証するテスト。

package lobby

import (
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

type proxyTestConnection struct {
	net.Conn
	remote string
}

// RemoteAddrは実際の外部接続なしに信頼境界をテストする。
func (c proxyTestConnection) RemoteAddr() net.Addr {
	address, _ := net.ResolveTCPAddr("tcp", c.remote)
	return address
}

// TestProxyHeaderBoundsは偽装元・不正ヘッダー・過長・フレーム先読みを検証する。
func TestProxyHeaderBounds(t *testing.T) {
	valid := "PROXY TCP4 203.0.113.5 192.0.2.1 54321 8081\r\n"
	for _, test := range []struct {
		header, remote string
		valid          bool
	}{
		{valid, "127.0.0.1:1234", true},
		{"PROXY TCP6 2001:db8::1 2001:db8::2 1234 8081\r\n", "127.0.0.1:1234", true},
		{valid, "203.0.113.1:1234", false},
		{"PROXY UNKNOWN\r\n", "127.0.0.1:1234", false},
		{strings.Replace(valid, "54321", "65536", 1), "127.0.0.1:1234", false},
		{strings.Replace(valid, "TCP4", "TCP6", 1), "127.0.0.1:1234", false},
		{strings.Replace(valid, "\r\n", "\n", 1), "127.0.0.1:1234", false},
		{strings.Repeat("x", 109) + "\r\n", "127.0.0.1:1234", false},
		{"\x00\x00\x00\x05hello", "127.0.0.1:1234", false},
	} {
		left, right := net.Pipe()
		done := make(chan struct{})
		go func() {
			defer close(done)
			defer right.Close()
			right.SetWriteDeadline(time.Now().Add(time.Second))
			io.WriteString(right, test.header)
			if test.valid {
				io.WriteString(right, "NEXT")
			}
		}()
		address, err := readProxySource(proxyTestConnection{left, test.remote})
		if (err == nil) != test.valid {
			t.Error("proxy validation result")
		}
		if test.valid {
			var next [4]byte
			_, readErr := io.ReadFull(left, next[:])
			if readErr != nil || string(next[:]) != "NEXT" || address == "" {
				t.Error("proxy consumed frame")
			}
		}
		left.Close()
		<-done
	}
}

// TestProxyJoinStoresSourceはPROXY行とJOINを同一書込みで送り、管理専用情報として保存する。
func TestProxyJoinStoresSource(t *testing.T) {
	l, _ := setupConfig(t, DefaultConfig())
	cfg := DefaultTCPConfig()
	cfg.ProxyProtocol = true
	cfg.Logf = nil
	client := DialTCPTest(t, StartTCPTest(t, l, cfg))
	packet := append([]byte("PROXY TCP4 203.0.113.5 192.0.2.1 54321 8081\r\n"), TCPPacket(TCP_JOIN, 1, TCPString("Synthetic"))...)
	if _, err := client.conn.Write(packet); err != nil {
		t.Fatal(err)
	}
	frame := client.Until(t, TCP_SNAPSHOT, 1)
	if strings.Contains(string(frame.payload), "203.0.113") {
		t.Fatal("player notification contains address")
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if len(l.sessions) != 1 {
		t.Fatal("join failed")
	}
	for _, session := range l.sessions {
		if session.address != "203.0.113.5:54321" || session.addressSource != "trusted-proxy" {
			t.Fatal("source not retained")
		}
	}
}
