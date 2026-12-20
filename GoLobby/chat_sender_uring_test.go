//go:build linux && cgo && liburing

package lobby

import (
	"bytes"
	"fmt"
	"io"
	"net"
	"path/filepath"
	"testing"
	"time"
)

// TestUringRejectsInvalidConfig はリング数の範囲外とTLSの暗号化を迂回する設定を拒否する。
func TestUringRejectsInvalidConfig(t *testing.T) {
	l, _ := setup(t, 2)
	store, err := OpenTCPChatStore(filepath.Join(t.TempDir(), "chat.jsonl"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	for _, n := range []int{-1, 17, 1} {
		cfg := DefaultTCPConfig()
		cfg.ChatStore = store
		cfg.ChatUringWorkers = n
		if n == 1 {
			cfg.TLSConfig = NewTCPTLSFixture(t, false).serverConfig
		}
		if server, err := NewTCPServer(l, cfg); err == nil {
			server.Close()
			t.Fatalf("invalid configuration accepted (rings=%d)", n)
		}
	}
}

// TestUringChatOrder はチャットと通常の応答が同じTCP接続で順序を保つことを確認する。
func TestUringChatOrder(t *testing.T) {
	cfg := DefaultTCPConfig()
	cfg.ChatUringWorkers = 2
	l, _ := setup(t, 2)
	addr := StartTCPTest(t, l, cfg)
	a, b := DialTCPTest(t, addr), DialTCPTest(t, addr)
	a.Join(t, l, "投稿者")
	b.Join(t, l, "受信者")
	for i := 1; i <= 5; i++ {
		id := fmt.Sprintf("%032x", i)
		text := fmt.Sprintf("確認 %d", i)
		r := a.Send(t, TCP_CHAT_SEND, TCPString(id), TCPString(text))
		left := a.Until(t, TCP_CHAT_MESSAGE, 0)
		ack := a.Until(t, TCP_CHAT_ACK, r)
		right := b.Until(t, TCP_CHAT_MESSAGE, 0)
		if !bytes.Equal(ack.payload, TCPString(id)) || !bytes.Equal(left.payload, right.payload) || !bytes.HasSuffix(right.payload, TCPString(text)) {
			t.Fatal("chat or ack mismatch", i)
		}
	}
}

// TestUringBackpressure は読まない相手でもリングを占有せず、未送信扱いを呼出側に返すことを確認する。
func TestUringBackpressure(t *testing.T) {
	sender, err := newChatSender(1, t.Logf)
	if err != nil {
		t.Fatal(err)
	}
	defer sender.close()
	listener, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	open := func() (*net.TCPConn, *net.TCPConn) {
		c, e := net.DialTCP("tcp4", nil, listener.Addr().(*net.TCPAddr))
		if e != nil {
			t.Fatal(e)
		}
		t.Cleanup(func() { c.Close() })
		p, e := listener.AcceptTCP()
		if e != nil {
			t.Fatal(e)
		}
		t.Cleanup(func() { p.Close() })
		return p, c
	}
	slow, reader := open()
	if err = slow.SetWriteBuffer(4096); err != nil {
		t.Fatal(err)
	}
	if err = reader.SetReadBuffer(4096); err != nil {
		t.Fatal(err)
	}
	write := sender.writer(slow)
	buf := bytes.Repeat([]byte{7}, 600)
	blocked := false
	for i := 0; i < 10000; i++ {
		n, e := write(buf)
		if e != nil {
			t.Fatal(e)
		}
		if n < len(buf) {
			blocked = true
			break
		}
	}
	if !blocked {
		t.Fatal("send buffer did not fill")
	}
	fast, receiver := open()
	receiver.SetReadDeadline(time.Now().Add(2 * time.Second))
	fastWrite := sender.writer(fast)
	if n, e := fastWrite(bytes.Repeat([]byte{8}, 641)); n != 0 || e != nil {
		t.Fatal("oversized frame must fall back", n, e)
	}
	n, err := fastWrite(buf)
	if err != nil || n != len(buf) {
		t.Fatal(n, err)
	}
	got := make([]byte, n)
	if _, err = io.ReadFull(receiver, got); err != nil || !bytes.Equal(got, buf) {
		t.Fatal("fast reader", err)
	}
	slow.Close()
	if _, err = write(buf); err == nil {
		t.Fatal("closed fd accepted")
	}
}
