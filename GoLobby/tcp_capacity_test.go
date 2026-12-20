package lobby

import (
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"os"
	"strconv"
	"sync"
	"testing"
	"time"
)

// TestTCPPopulationNetZero は入退室で全体人数が元に戻っても、新人が見た途中の人数を訂正する。
func TestTCPPopulationNetZero(t *testing.T) {
	l, _ := setup(t, 6)
	join := func(name string) *tcpPeer {
		t.Helper()
		peer := &tcpPeer{sendQueue: make(chan []byte, 8), closedSignal: make(chan struct{})}
		if err := l.joinTCP(peer, name, 1); err != nil {
			t.Fatal(err)
		}
		return peer
	}
	first := join("first")
	next := time.Now().Add(time.Hour)
	l.mu.Lock()
	l.broadcastTCPCountsLocked(next)
	l.nextPopulationBroadcast = next.Add(time.Second)
	l.mu.Unlock()
	second := join("second")
	l.disconnectTCP(first, false)

	l.mu.Lock()
	defer l.mu.Unlock()
	if second.lastSnapshot.players != 2 {
		t.Fatal("JOIN must report both current members")
	}
	l.broadcastTCPCountsLocked(next.Add(time.Second))
	if second.lastSnapshot.players != 1 || l.tcpPopulation.players != 1 {
		t.Fatal("leaving before the next broadcast left a stale population")
	}
}

// TestTCPLobbyPopulation は同じローカルロビーへ段階的に入室し、全接続で最終人数とReady通知を確認する。
func TestTCPLobbyPopulation(t *testing.T) {
	raw := os.Getenv("HK_TEST_LOBBY_POPULATION")
	if raw == "" {
		t.Skip("set HK_TEST_LOBBY_POPULATION to run the loopback capacity test")
	}
	count, err := strconv.Atoi(raw)
	cfg := DefaultTCPConfig()
	if err != nil || count < 2 || count > cfg.MaxConnections {
		t.Fatalf("population must be between 2 and %d", cfg.MaxConnections)
	}
	cfg.Logf = nil
	// 既存の試合がワーカーを使用中の状態で、全員をロビーの待機列に置く。
	l, provider := setup(t, 6)
	first, second := sessionToken(t, l), sessionToken(t, l)
	for _, token := range []string{first, second} {
		if err := l.Ready(token); err != nil {
			t.Fatal(err)
		}
	}
	spec := receiveSpec(t, provider)
	provider.gate <- nil
	stateIs(t, l, first, "assigned")
	for _, token := range []string{first, second} {
		l.handle(Event{Kind: "JOIN", MatchID: spec.MatchID, MemberID: member(l, token)})
	}
	l.handle(Event{Kind: "START", MatchID: spec.MatchID})
	address := StartTCPTest(t, l, cfg)
	conns := make([]net.Conn, count)
	var readers sync.WaitGroup
	t.Cleanup(func() {
		for _, conn := range conns {
			if conn != nil {
				conn.Close()
			}
		}
		readers.Wait()
	})
	joined := make(chan struct{}, count)
	oneReady := make(chan struct{}, count)
	allReady := make(chan struct{}, count)
	allIdle := make(chan struct{}, count)
	failures := make(chan error, count)
	start := time.Now()
	portBase := 10000 + start.Nanosecond()%20000
	for i := range conns {
		// 独立したループバック送信元に分け、IP上限を有効にしたまま単一IPのポート枯渇を避ける。
		group := i / cfg.MaxConnectionsPerIP
		local := &net.TCPAddr{IP: net.IPv4(127, 1, byte(group>>8), byte(group)), Port: portBase + i%cfg.MaxConnectionsPerIP}
		dialer := net.Dialer{LocalAddr: local, Timeout: 5 * time.Second}
		conn, err := dialer.Dial("tcp4", address)
		if err != nil {
			t.Fatalf("dial %d: %v", i, err)
		}
		conns[i] = conn
		if _, err = conn.Write(TCPPacket(TCP_JOIN, 1, TCPString("population"))); err != nil {
			t.Fatal(err)
		}
		readers.Add(1)
		go func() {
			defer readers.Done()
			var seenJoin, seenOne, seenAll bool
			for {
				body, err := readPopulationFrame(conn)
				if err != nil {
					failures <- err
					return
				}
				switch body[0] {
				case TCP_PING:
					if _, err := conn.Write(TCPPacket(TCP_PONG, 0, body[5:])); err != nil {
						failures <- err
						return
					}
				case TCP_READY_RESULT:
					if len(body) < 6 || body[5] != 1 {
						failures <- fmt.Errorf("Ready request rejected")
						return
					}
				case TCP_SNAPSHOT:
					if !seenJoin && binary.BigEndian.Uint32(body[1:5]) == 1 {
						seenJoin = true
						joined <- struct{}{}
					}
					_, players, queued, state, _ := SnapshotValues(tcpTestFrame{payload: body[5:]})
					if players != uint32(count) {
						continue
					}
					switch {
					case !seenOne && queued == 1:
						seenOne = true
						oneReady <- struct{}{}
					case !seenAll && queued == uint32(count) && state == "queued":
						seenAll = true
						allReady <- struct{}{}
					case seenAll && queued == 0 && state == "idle":
						allIdle <- struct{}{}
						return
					}
				}
			}
		}()
	}
	wait := func(results <-chan struct{}) {
		t.Helper()
		timeout := time.After(60 * time.Second)
		for i := 0; i < count; i++ {
			select {
			case <-results:
			case err := <-failures:
				t.Fatalf("%d/%d confirmed: %v", i, count, err)
			case <-timeout:
				t.Fatalf("only %d/%d confirmed", i, count)
			}
		}
	}
	wait(joined)
	joinTime := time.Since(start)
	start = time.Now()
	if _, err := conns[0].Write(TCPPacket(TCP_READY_MODE, 2, []byte{5})); err != nil {
		t.Fatal(err)
	}
	wait(oneReady)
	t.Logf("%d concurrent TCP clients, all JOIN replies in %s, Ready count delivered to all in %s", count, joinTime, time.Since(start))
	for _, phase := range []struct {
		name      string
		frame     []byte
		confirmed <-chan struct{}
	}{
		{"Ready", TCPPacket(TCP_READY_MODE, 3, []byte{5}), allReady},
		{"Cancel", TCPPacket(TCP_SET_READY, 4, []byte{0}), allIdle},
	} {
		start = time.Now()
		for _, conn := range conns {
			if _, err := conn.Write(phase.frame); err != nil {
				t.Fatal(err)
			}
		}
		wait(phase.confirmed)
		t.Logf("%s: all %d clients confirmed state and population in %s", phase.name, count, time.Since(start))
	}

}

// readPopulationFrame は負荷試験クライアントが受け取る1フレームを検証して読む。
func readPopulationFrame(conn net.Conn) ([]byte, error) {
	var header [4]byte
	if _, err := io.ReadFull(conn, header[:]); err != nil {
		return nil, err
	}
	size := binary.BigEndian.Uint32(header[:])
	if size < 5 || size > TCP_MAX_FRAME {
		return nil, fmt.Errorf("invalid frame length %d", size)
	}
	body := make([]byte, size)
	_, err := io.ReadFull(conn, body)
	return body, err
}
