// TCP 接続の受付、クライアント処理とロビーへの接続を検証するテスト。

// ループバックの実TCP接続で、フレーム境界・Ready予約・切断・戦闘移行・生存確認を検証する。
// 通常は模擬ワーカーを使い、実GoBattleワーカーの試験だけ環境変数で有効化する。
package lobby

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type tcpTestClient struct {
	conn         net.Conn
	id, token    string
	next         uint32
	pendingMatch *tcpTestFrame
}
type tcpTestFrame struct {
	opcode  byte
	request uint32
	payload []byte
}

// StartTCPTestは一時保存先とループバックの空きポートでTCPサーバーを起動し、接続処理が終わってから保存先を閉じる。
func StartTCPTest(_t *testing.T, _lobby *Lobby, _cfg TCPConfig) string {
	_t.Helper()
	if _cfg.ChatStore == nil {
		// Each test owns a real journal so successful chat always proves persistence.
		store, err := OpenTCPChatStore(filepath.Join(_t.TempDir(), "chat.jsonl"))
		if err != nil {
			_t.Fatal(err)
		}
		_cfg.ChatStore = store
		_t.Cleanup(func() { store.Close() })
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		_t.Fatal(err)
	}
	server, err := NewTCPServer(_lobby, _cfg)
	if err != nil {
		_t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() { done <- server.Serve(listener) }()
	_t.Cleanup(func() {
		server.Close()
		if err := <-done; err != nil {
			_t.Error(err)
		}
	})
	return listener.Addr().String()
}

// DialTCPTestは期限付きで試験サーバーへ接続し、テスト終了時の接続解放を登録する。
func DialTCPTest(_t *testing.T, _address string) *tcpTestClient {
	_t.Helper()
	conn, err := net.DialTimeout("tcp", _address, time.Second)
	if err != nil {
		_t.Fatal(err)
	}
	_t.Cleanup(func() { conn.Close() })
	return &tcpTestClient{conn: conn}
}

// Sendは要求IDを進めてフレームを送り、後で対応する応答を照合できるようIDを返す。
func (_client *tcpTestClient) Send(_t *testing.T, _opcode byte, _payload ...[]byte) uint32 {
	_t.Helper()
	_client.next++
	_, err := _client.conn.Write(TCPPacket(_opcode, _client.next, _payload...))
	if err != nil {
		_t.Fatal(err)
	}
	return _client.next
}

// Readは長さヘッダーと本文をReadFullで取得し、通知種別・要求ID・ペイロードへ分解する。
func (_client *tcpTestClient) Read(_t *testing.T) tcpTestFrame {
	_t.Helper()
	_client.conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	var header [4]byte
	if _, err := io.ReadFull(_client.conn, header[:]); err != nil {
		_t.Fatal(err)
	}
	size := binary.BigEndian.Uint32(header[:])
	if size < 5 || size > TCP_MAX_FRAME {
		_t.Fatal("bad server frame")
	}
	body := make([]byte, size)
	if _, err := io.ReadFull(_client.conn, body); err != nil {
		_t.Fatal(err)
	}
	return tcpTestFrame{body[0], binary.BigEndian.Uint32(body[1:5]), body[5:]}
}

// Untilは非同期通知を読み進め、指定した種別と要求IDに一致するフレームを取り出す。
func (_client *tcpTestClient) Until(_t *testing.T, _opcode byte, _request uint32) tcpTestFrame {
	_t.Helper()
	if _opcode == TCP_MATCH_FOUND {
		if _client.pendingMatch != nil {
			// Readyの応答より先に届いた非同期割り当ても、実クライアントと同様に保持する。
			frame := *_client.pendingMatch
			_client.pendingMatch = nil
			return frame
		}
	}
	for count := 0; count < 200; count++ {
		frame := _client.Read(_t)
		if frame.opcode == _opcode && frame.request == _request {
			return frame
		}
		if frame.opcode == TCP_MATCH_FOUND {
			_client.pendingMatch = &frame
		}
	}
	_t.Fatal("response missing")
	return tcpTestFrame{}
}

// JoinはJOINの初回状態通知から表示用IDを取得し、テスト内部で状態を確認するためセッショントークンも特定する。
func (_client *tcpTestClient) Join(_t *testing.T, _lobby *Lobby, _name string) {
	_t.Helper()
	request := _client.Send(_t, TCP_JOIN, TCPString(_name))
	frame := _client.Until(_t, TCP_SNAPSHOT, request)
	reader := tcpReader{data: frame.payload}
	_client.id = reader.String()
	_lobby.mu.Lock()
	defer _lobby.mu.Unlock()
	for token, session := range _lobby.sessions {
		if session.playerID == _client.id {
			_client.token = token
			return
		}
	}
	_t.Fatal("joined session missing")
}

// ReadyはReadyの明示値を送信し、対応するREADY_RESULTの受理フラグを返す。
func (_client *tcpTestClient) Ready(_t *testing.T, _isReady byte) bool {
	_t.Helper()
	request := _client.Send(_t, TCP_SET_READY, []byte{_isReady})
	frame := _client.Until(_t, TCP_READY_RESULT, request)
	return frame.payload[0] == 1
}

// SnapshotValuesは状態通知からID・ロビー人数・Ready人数・状態・説明を取り出す。
func SnapshotValues(_frame tcpTestFrame) (string, uint32, uint32, string, string) {
	reader := tcpReader{data: _frame.payload}
	id := reader.String()
	_ = reader.String()
	count, ready := binary.BigEndian.Uint32(reader.data[:4]), binary.BigEndian.Uint32(reader.data[4:8])
	reader.data = reader.data[8:]
	return id, count, ready, reader.String(), reader.String()
}

// WaitTCPConditionは非同期の切断や登録解除などが反映されるまで、最大2秒の範囲で条件を確認する。
func WaitTCPCondition(_t *testing.T, _condition func() bool) {
	_t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if _condition() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	_t.Fatal("condition timed out")
}

// TestTCPFragmentsCombinedChatAndNoCapacityは分割・結合フレームとUTF-8のバイト上限を確認し、TCP参加者にHTTPセッション上限を適用しないことも確認する。
func TestTCPFragmentsCombinedChatAndNoCapacity(_t *testing.T) {
	cfg := DefaultConfig()
	cfg.MaxSessions = cfg.Capacity
	lobby, _ := setupConfig(_t, cfg)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	client := DialTCPTest(_t, address)
	packet := TCPPacket(TCP_JOIN, 1, TCPString("プレイヤー"))
	for _, value := range packet {
		if _, err := client.conn.Write([]byte{value}); err != nil {
			_t.Fatal(err)
		}
	}
	frame := client.Until(_t, TCP_SNAPSHOT, 1)
	_, count, ready, state, _ := SnapshotValues(frame)
	if count != 1 || ready != 0 || state != "idle" {
		_t.Fatal("wrong joined snapshot")
	}
	// Multiple logical frames must survive one socket write, including byte-limit UTF-8.
	chat := strings.Repeat("あ", 170) + "ab"
	combined := append(TCPPacket(TCP_CHAT_SEND, 2, TCPString(strings.Repeat("1", 32)), TCPString(chat)), TCPPacket(TCP_CHAT_SEND, 3, TCPString(strings.Repeat("2", 32)), TCPString("two"))...)
	client.conn.Write(combined)
	for _, expected := range []string{chat, "two"} {
		message := client.Until(_t, TCP_CHAT_MESSAGE, 0)
		if binary.BigEndian.Uint32(message.payload[:4]) == 0 {
			_t.Fatal("missing server time")
		}
		reader := tcpReader{data: message.payload[4:]}
		if reader.String() != "プレイヤー" || reader.String() != expected || !reader.IsDone() {
			_t.Fatal("chat attribution/body mismatch")
		}
	}
	for index := 0; index < cfg.MaxSessions+1; index++ {
		other := DialTCPTest(_t, address)
		other.Join(_t, lobby, "other")
	}
	lobby.mu.Lock()
	total := lobby.countsTCPLocked().players
	lobby.mu.Unlock()
	if total != uint32(cfg.MaxSessions+2) {
		_t.Fatal("TCP inherited HTTP session capacity")
	}
}

// TestTCPReadyFIFOBackfillAndCapacityは準備中・準備後の追加をReady順で受け入れ、7人目を待機させる。
func TestTCPReadyFIFOBackfillAndCapacity(_t *testing.T) {
	lobby, provider := setup(_t, 6)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	clients := make([]*tcpTestClient, 8)
	for index := range clients {
		clients[index] = DialTCPTest(_t, address)
		clients[index].Join(_t, lobby, "player")
	}
	// 名前や接続順ではなく、Readyを受理した順に予約されることを確認する。
	readyOrder := []int{1, 0, 3, 2, 5, 4}
	for _, index := range readyOrder[:2] {
		if !clients[index].Ready(_t, 1) {
			_t.Fatal("initial Ready rejected")
		}
	}
	spec := receiveSpec(_t, provider)
	if spec.Initial != 2 {
		_t.Fatal("additional participants changed the initial cohort")
	}
	if clients[1].Ready(_t, 0) {
		_t.Fatal("reserved Ready cancellation accepted")
	}
	for _, index := range readyOrder[2:4] {
		if !clients[index].Ready(_t, 1) {
			_t.Fatal("preparing backfill rejected")
		}
		stateIs(_t, lobby, clients[index].token, "preparing")
	}
	provider.gate <- nil
	for _, index := range readyOrder[:4] {
		clients[index].Until(_t, TCP_MATCH_FOUND, 0)
	}
	for _, index := range readyOrder[4:] {
		if !clients[index].Ready(_t, 1) {
			_t.Fatal("worker-ready backfill rejected")
		}
		clients[index].Until(_t, TCP_MATCH_FOUND, 0)
	}
	if !clients[6].Ready(_t, 1) {
		_t.Fatal("overflow Ready rejected instead of queued")
	}
	stateIs(_t, lobby, clients[6].token, "queued")
	stateIs(_t, lobby, clients[7].token, "idle")
	expectedMembers := make([]string, 0, 6)
	for _, index := range readyOrder {
		expectedMembers = append(expectedMembers, member(lobby, clients[index].token))
		lobby.mu.Lock()
		matchID := lobby.sessions[clients[index].token].match
		lobby.mu.Unlock()
		if matchID != spec.MatchID {
			_t.Fatal("backfill was assigned a different match")
		}
	}
	provider.worker.mu.Lock()
	defer provider.worker.mu.Unlock()
	if len(provider.worker.order) != 6 {
		_t.Fatalf("wanted six admissions, got %d", len(provider.worker.order))
	}
	for index, memberID := range expectedMembers {
		if provider.worker.order[index] != memberID {
			_t.Fatal("admissions did not preserve Ready FIFO")
		}
		if provider.worker.initial[memberID] != (index < 2) {
			_t.Fatal("backfill changed the worker initial-member baseline")
		}
	}
}

// TestTCPDisconnectQueueAndFreshReconnectは切断でReady待機が除去され、同じ名前で再接続しても新しいIDのidle状態になることを確認する。
func TestTCPDisconnectQueueAndFreshReconnect(_t *testing.T) {
	lobby, provider := setup(_t, 2)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	a := DialTCPTest(_t, address)
	a.Join(_t, lobby, "same")
	a.Ready(_t, 1)
	a.conn.Close()
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[a.token] == nil && len(lobby.tcpQueue) == 0
	})
	b := DialTCPTest(_t, address)
	b.Join(_t, lobby, "same")
	if a.id == b.id {
		_t.Fatal("reconnect reused identity")
	}
	stateIs(_t, lobby, b.token, "idle")
	select {
	case <-provider.requests:
		_t.Fatal("disconnected ready matched")
	default:
	}
}

// TestTCPAllocationFailurePushesIdleErrorはワーカー取得・参加登録の失敗時、idle状態と説明文を別フィールドで通知することを確認する。
func TestTCPAllocationFailurePushesIdleError(_t *testing.T) {
	for _, isAdmissionFailure := range []bool{false, true} {
		_t.Run(map[bool]string{false: "acquire", true: "admit"}[isAdmissionFailure], func(_t *testing.T) {
			lobby, provider := setup(_t, 2)
			address := StartTCPTest(_t, lobby, DefaultTCPConfig())
			a, b := DialTCPTest(_t, address), DialTCPTest(_t, address)
			a.Join(_t, lobby, "a")
			b.Join(_t, lobby, "b")
			a.Ready(_t, 1)
			b.Ready(_t, 1)
			receiveSpec(_t, provider)
			if isAdmissionFailure {
				provider.worker.mu.Lock()
				provider.worker.fail = true
				provider.worker.mu.Unlock()
				provider.gate <- nil
			} else {
				provider.gate <- errors.New("offline")
			}
			for {
				frame := a.Until(_t, TCP_SNAPSHOT, 0)
				_, _, _, state, message := SnapshotValues(frame)
				if strings.HasPrefix(state, "idle") {
					if state != "idle" || message == "" {
						_t.Fatal("failure must have bare idle and a separate error")
					}
					break
				}
			}
			stateIs(_t, lobby, b.token, "idle")
		})
	}
}

// TestTCPTransferSuccessRetainsAdmissionAndFailureRevokesは移行成功後のTCP切断では参加権を保持し、移行失敗なら参加権を取り消してidleへ戻すことを確認する。
func TestTCPTransferSuccessRetainsAdmissionAndFailureRevokes(_t *testing.T) {
	lobby, provider := setup(_t, 2)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	a, b := DialTCPTest(_t, address), DialTCPTest(_t, address)
	a.Join(_t, lobby, "a")
	b.Join(_t, lobby, "b")
	a.Ready(_t, 1)
	b.Ready(_t, 1)
	spec := receiveSpec(_t, provider)
	provider.gate <- nil
	a.Until(_t, TCP_MATCH_FOUND, 0)
	b.Until(_t, TCP_MATCH_FOUND, 0)
	am, bm := member(lobby, a.token), member(lobby, b.token)
	request := a.Send(_t, TCP_BATTLE_JOIN_SUCCEEDED, TCPString(spec.MatchID))
	_, count, _, state, _ := SnapshotValues(a.Until(_t, TCP_SNAPSHOT, request))
	if !strings.HasPrefix(state, "playing ") || count != 1 {
		_t.Fatal("transfer not detached from lobby")
	}
	a.conn.Close()
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[a.token].peer == nil
	})
	provider.worker.mu.Lock()
	_, isRetained := provider.worker.admitted[am]
	provider.worker.mu.Unlock()
	if !isRetained {
		_t.Fatal("TCP close revoked successful transfer")
	}
	lobby.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: am})
	stateIs(_t, lobby, a.token, "playing")
	request = b.Send(_t, TCP_BATTLE_JOIN_FAILED, TCPString(spec.MatchID))
	_, _, _, state, message := SnapshotValues(b.Until(_t, TCP_SNAPSHOT, request))
	if state != "idle" || message == "" {
		_t.Fatal("failed transfer not idle")
	}
	provider.worker.mu.Lock()
	_, isRetained = provider.worker.admitted[bm]
	provider.worker.mu.Unlock()
	if isRetained {
		_t.Fatal("failure retained admission")
	}
}

// TestTCPClaimedTransferStillRequiresWorkerJoinはクライアントが成功申告しても、ワーカーのJOINがなければ参加権が期限切れになることを確認する。
func TestTCPClaimedTransferStillRequiresWorkerJoin(_t *testing.T) {
	cfg := DefaultConfig()
	cfg.Load = 0
	cfg.AssignmentTimeout = time.Minute
	lobby, provider := setupConfig(_t, cfg)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	a, b := DialTCPTest(_t, address), DialTCPTest(_t, address)
	a.Join(_t, lobby, "a")
	b.Join(_t, lobby, "b")
	a.Ready(_t, 1)
	b.Ready(_t, 1)
	spec := receiveSpec(_t, provider)
	provider.gate <- nil
	a.Until(_t, TCP_MATCH_FOUND, 0)
	request := a.Send(_t, TCP_BATTLE_JOIN_SUCCEEDED, TCPString(spec.MatchID))
	a.Until(_t, TCP_SNAPSHOT, request)
	a.conn.Close()
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[a.token].peer == nil
	})
	lobby.expire(time.Now().Add(2 * time.Minute))
	if _, err := lobby.State(a.token); !errors.Is(err, ErrSession) {
		_t.Fatal("disconnected expired transfer session retained")
	}
	provider.worker.mu.Lock()
	remaining := len(provider.worker.admitted)
	provider.worker.mu.Unlock()
	if remaining != 0 {
		_t.Fatal("unproven transfer escaped expiry")
	}
}

// TestTCPReadyCancelRaceIsSerializedは人数到達と取消を同時実行し、取消成立か全員の予約確定のどちらか一方の整合した状態になることを確認する。
func TestTCPReadyCancelRaceIsSerialized(_t *testing.T) {
	lobby, provider := setup(_t, 2)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	a, b := DialTCPTest(_t, address), DialTCPTest(_t, address)
	a.Join(_t, lobby, "a")
	b.Join(_t, lobby, "b")
	a.Ready(_t, 1)
	var wait sync.WaitGroup
	wait.Add(2)
	go func() {
		defer wait.Done()
		lobby.Ready(b.token)
	}()
	go func() {
		defer wait.Done()
		lobby.Cancel(a.token)
	}()
	wait.Wait()
	lobby.mu.Lock()
	as, bs := lobby.sessions[a.token].state, lobby.sessions[b.token].state
	queue := len(lobby.tcpQueue)
	lobby.mu.Unlock()
	if !((as == "idle" && bs == "queued" && queue == 1) || (as == "preparing" && bs == "preparing" && queue == 0)) {
		_t.Fatalf("invalid race state %s %s %d", as, bs, queue)
	}
	if as == "preparing" {
		receiveSpec(_t, provider)
		provider.gate <- nil
	}
}

// TestTCPHeartbeatCorrelationAndTimeoutは対応するPongから遅延を通知し、不正Pongや未完了フレームで受信期限を延ばさないことを確認する。
func TestTCPHeartbeatCorrelationAndTimeout(_t *testing.T) {
	lobby, _ := setup(_t, 2)
	cfg := DefaultTCPConfig()
	cfg.PingInterval = 15 * time.Millisecond
	cfg.ReceiveTimeout = 80 * time.Millisecond
	address := StartTCPTest(_t, lobby, cfg)
	a := DialTCPTest(_t, address)
	a.Join(_t, lobby, "alive")
	ping := a.Until(_t, TCP_PING, 0)
	if len(ping.payload) != 4 {
		_t.Fatal("ping payload")
	}
	a.conn.Write(TCPPacket(TCP_PONG, 0, ping.payload))
	a.Until(_t, TCP_LATENCY, 0)
	ping = a.Until(_t, TCP_PING, 0)
	a.conn.Write(TCPPacket(TCP_PONG, 0, TCPUint32(binary.BigEndian.Uint32(ping.payload)+100)))
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[a.token] == nil
	})
	b := DialTCPTest(_t, address)
	b.Join(_t, lobby, "silent")
	// Header/partial body traffic does not refresh the valid packet deadline.
	b.conn.Write(append(TCPUint32(100), TCP_CHAT_SEND))
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[b.token] == nil
	})
}

// TestTCPRejectMalformedAndBoundSlowWritersは不正な長さ・名前を持つ接続を閉じ、送信キューが満杯の相手も待ち続けないことを確認する。
func TestTCPRejectMalformedAndBoundSlowWriters(_t *testing.T) {
	lobby, _ := setup(_t, 2)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	for _, payload := range [][]byte{TCPUint32(TCP_MAX_FRAME + 1), TCPPacket(TCP_JOIN, 1, TCPString("\x00bad")), TCPPacket(TCP_JOIN, 1, TCPString(string([]byte{0xff}))), TCPPacket(TCP_JOIN, 1, TCPString("\u3000")), TCPPacket(TCP_JOIN, 1, TCPString(strings.Repeat("n", 49)))} {
		client := DialTCPTest(_t, address)
		client.conn.Write(payload)
		client.conn.SetReadDeadline(time.Now().Add(time.Second))
		var one [1]byte
		if _, err := client.conn.Read(one[:]); err == nil {
			_t.Fatal("malformed frame accepted")
		} else if timeout, ok := err.(net.Error); ok && timeout.Timeout() {
			_t.Fatal("malformed frame not closed")
		}
	}
	a, b := net.Pipe()
	defer b.Close()
	peer := &tcpPeer{connection: a, sendQueue: make(chan []byte, 1), closedSignal: make(chan struct{})}
	peer.Send([]byte{1})
	peer.Send([]byte{2})
	select {
	case <-peer.closedSignal:
	default:
		_t.Fatal("slow client queue grew unbounded")
	}
}

// TestRealWorkerTCPAndUDPは実TCPロビーから実GoBattleワーカーのUDP参加までを通す任意実行試験。
// 戦闘参加後にTCPを閉じても、受理済みの参加権を取り消さないことを確認する。
func TestRealWorkerTCPAndUDP(_t *testing.T) {
	executable := os.Getenv("HK_LOBBY_TEST_BINARY")
	if executable == "" {
		_t.Skip("set HK_LOBBY_TEST_BINARY to a local GoBattle server")
	}
	executable, err := filepath.Abs(executable)
	if err != nil {
		_t.Fatal(err)
	}
	directory, err := filepath.Abs("..")
	if err != nil {
		_t.Fatal(err)
	}
	probe, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		_t.Fatal(err)
	}
	port := probe.LocalAddr().(*net.UDPAddr).Port
	probe.Close()
	provider, err := NewLocalProvider(ProcessConfig{Executable: executable, Args: []string{"--lobby-managed", "--port={port}"}, Directory: directory, Host: "127.0.0.1", BasePort: port, Count: 1})
	if err != nil {
		_t.Fatal(err)
	}
	cfg := DefaultConfig()
	cfg.Capacity = 6
	cfg.Load = 10 * time.Millisecond
	lobby, err := New(cfg, provider)
	if err != nil {
		provider.Close()
		_t.Fatal(err)
	}
	_t.Cleanup(func() { lobby.Close() })
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	observer := DialTCPTest(_t, address)
	observer.Join(_t, lobby, "idle-observer")
	clients := make([]*tcpTestClient, 6)
	for index := range clients {
		clients[index] = DialTCPTest(_t, address)
		clients[index].Join(_t, lobby, "tcp-player")
		if index < 2 {
			if !clients[index].Ready(_t, 1) {
				_t.Fatal("initial Ready rejected")
			}
		}
	}
	udpClients := make([]*udpTestClient, 0, 6)
	clientIDs := map[uint32]bool{}
	matchID := ""
	for index, client := range clients {
		if index >= 2 {
			// 最初の2人がUDPへ移った後でReadyにし、準備済みワーカーへの追加経路を通す。
			if !client.Ready(_t, 1) {
				_t.Fatal("additional Ready rejected")
			}
		}
		frame := client.Until(_t, TCP_MATCH_FOUND, 0)
		reader := tcpReader{data: frame.payload}
		fields := strings.Fields(reader.String())
		if len(fields) != 5 {
			_t.Fatal("assignment missing endpoint/token")
		}
		if index == 0 {
			matchID = fields[4]
		}
		if fields[4] != matchID {
			_t.Fatal("additional player assigned to another match")
		}
		if index == 0 {
			intruder := newUDPTestClient(_t, net.JoinHostPort(fields[1], fields[2]), "unadmitted", make([]byte, 16))
			until := time.Now().Add(200 * time.Millisecond)
			for time.Now().Before(until) {
				intruder.send(_t, 1, intruder.handshake)
				intruder.read(_t)
			}
			intruder.conn.Close()
			if intruder.id != 0 {
				_t.Fatal("worker accepted a token that TCP lobby never admitted")
			}
		}
		join, err := hex.DecodeString(fields[3])
		if err != nil {
			_t.Fatal(err)
		}
		udp := newUDPTestClient(_t, net.JoinHostPort(fields[1], fields[2]), "tcp-player", join)
		udpClients = append(udpClients, udp)
		_t.Cleanup(func() { udp.conn.Close() })
		deadline := time.Now().Add(3 * time.Second)
		for udp.id == 0 && time.Now().Before(deadline) {
			udp.send(_t, 1, udp.handshake)
			for _, other := range udpClients {
				other.read(_t)
			}
		}
		if udp.id == 0 {
			_t.Fatal("TCP-provided credential did not join real UDP worker")
		}
		request := client.Send(_t, TCP_BATTLE_JOIN_SUCCEEDED, TCPString(fields[4]))
		client.Until(_t, TCP_SNAPSHOT, request)
		client.conn.Close()
		stateIs(_t, lobby, client.token, "playing")
		if clientIDs[udp.id] {
			_t.Fatal("worker reused client identity")
		}
		clientIDs[udp.id] = true
	}
	WaitForRealMatchStart(_t, lobby, matchID, udpClients)
	// 実C++のSTART確認後にReadyを送っても、7人目へ既存試合の参加権を発行しない。
	overflow := DialTCPTest(_t, address)
	overflow.Join(_t, lobby, "next-match")
	if !overflow.Ready(_t, 1) {
		_t.Fatal("next-match Ready rejected")
	}
	stateIs(_t, lobby, overflow.token, "queued")
	// Repeating the admitted handshake after closing TCP must remain accepted.
	for _, udp := range udpClients {
		originalID := udp.id
		udp.id = 0
		deadline := time.Now().Add(time.Second)
		for udp.id == 0 && time.Now().Before(deadline) {
			udp.send(_t, 1, udp.handshake)
			udp.read(_t)
		}
		if udp.id != originalID {
			_t.Fatal("TCP handoff close revoked or replaced UDP admission")
		}
	}
	stateIs(_t, lobby, observer.token, "idle")
	lobby.mu.Lock()
	if len(lobby.matches) != 1 {
		lobby.mu.Unlock()
		_t.Fatal("unexpected number of matches")
	}
	for _, match := range lobby.matches {
		if len(match.members) != 6 {
			lobby.mu.Unlock()
			_t.Fatal("idle observer admitted into battle")
		}
	}
	lobby.mu.Unlock()
	reconnect := DialTCPTest(_t, address)
	reconnect.Join(_t, lobby, "tcp-player")
	if reconnect.id == clients[0].id {
		_t.Fatal("reconnect reused transferred identity")
	}
	stateIs(_t, lobby, reconnect.token, "idle")
	_t.Log("six real TCP Ready clients joined the same C++ UDP worker; four joined after the original two, idle observer excluded, invalid token rejected, TCP-close admission retained")
}

// TestTCPReceiveTimeoutDiagnosticは既定の生存確認間隔を確認し、無通信の期限切れと相手の正常EOFを異なる切断理由として記録することを確認する。
func TestTCPReceiveTimeoutDiagnostic(_t *testing.T) {
	cfg := DefaultTCPConfig()
	if cfg.ReceiveTimeout != 90*time.Second || cfg.PingInterval != 30*time.Second {
		_t.Fatal("default liveness contract changed")
	}
	reasons := make(chan string, 8)
	cfg.ReceiveTimeout = 40 * time.Millisecond
	cfg.Logf = func(_format string, _args ...any) { reasons <- fmt.Sprintf(_format, _args...) }
	lobby, _ := setup(_t, 2)
	address := StartTCPTest(_t, lobby, cfg)
	silent := DialTCPTest(_t, address)
	silent.Join(_t, lobby, "timeout")
	select {
	case reason := <-reasons:
		if reason != "[TCP] disconnected: receive timeout" {
			_t.Fatal(reason)
		}
	case <-time.After(time.Second):
		_t.Fatal("missing timeout diagnostic")
	}
	eof := DialTCPTest(_t, address)
	eof.Join(_t, lobby, "eof")
	eof.conn.(*net.TCPConn).CloseWrite()
	select {
	case reason := <-reasons:
		if reason != "[TCP] disconnected: peer EOF" {
			_t.Fatal(reason)
		}
	case <-time.After(time.Second):
		_t.Fatal("missing EOF diagnostic")
	}
}

// TestTCPRejectInvalidChatは長さ超過・空白のみ・制御文字・不正UTF-8の投稿を拒否して接続を閉じることを確認する。
func TestTCPRejectInvalidChat(_t *testing.T) {
	lobby, _ := setup(_t, 2)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	for _, message := range []string{strings.Repeat("x", 513), " \u3000 ", "line\nline", "\u0085", string([]byte{0xff})} {
		client := DialTCPTest(_t, address)
		client.Join(_t, lobby, "sender")
		client.Send(_t, TCP_CHAT_SEND, TCPString(strings.Repeat("3", 32)), TCPString(message))
		WaitTCPCondition(_t, func() bool {
			lobby.mu.Lock()
			defer lobby.mu.Unlock()
			return lobby.sessions[client.token] == nil
		})
	}
}

// TestTCPAssignedEOFAwaitsAuthoritativeJoinは割り当て直後のEOFでは参加権を一時保持し、遅延JOINの有無で期限後の保持と失効が分かれることを確認する。
func TestTCPAssignedEOFAwaitsAuthoritativeJoin(_t *testing.T) {
	for _, isJoined := range []bool{true, false} {
		_t.Run(fmt.Sprint(isJoined), func(_t *testing.T) {
			cfg := DefaultConfig()
			cfg.AssignmentTimeout = time.Minute
			lobby, provider := setupConfig(_t, cfg)
			address := StartTCPTest(_t, lobby, DefaultTCPConfig())
			a, b := DialTCPTest(_t, address), DialTCPTest(_t, address)
			a.Join(_t, lobby, "a")
			b.Join(_t, lobby, "b")
			a.Ready(_t, 1)
			b.Ready(_t, 1)
			spec := receiveSpec(_t, provider)
			provider.gate <- nil
			a.Until(_t, TCP_MATCH_FOUND, 0)
			am := member(lobby, a.token)
			// Models UDP HandshakeAck -> TCP EOF -> delayed worker JOIN; deliberately
			// do not send BATTLE_JOIN_SUCCEEDED before ending the TCP direction.
			a.conn.(*net.TCPConn).CloseWrite()
			WaitTCPCondition(_t, func() bool {
				lobby.mu.Lock()
				defer lobby.mu.Unlock()
				session := lobby.sessions[a.token]
				return session != nil && session.peer == nil
			})
			provider.worker.mu.Lock()
			_, isRetained := provider.worker.admitted[am]
			provider.worker.mu.Unlock()
			if !isRetained {
				_t.Fatal("EOF revoked admission before worker JOIN could arrive")
			}
			lobby.mu.Lock()
			count := lobby.countsTCPLocked().players
			lobby.mu.Unlock()
			if count != 1 {
				_t.Fatal("disconnected handoff remained in lobby count")
			}
			if isJoined {
				lobby.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: am})
			}
			lobby.expire(time.Now().Add(2 * time.Minute))
			provider.worker.mu.Lock()
			_, isRetained = provider.worker.admitted[am]
			provider.worker.mu.Unlock()
			if isRetained != isJoined {
				_t.Fatal("assignment expiry did not distinguish authoritative JOIN")
			}
			if isJoined {
				stateIs(_t, lobby, a.token, "playing")
			} else {
				if _, err := lobby.State(a.token); !errors.Is(err, ErrSession) {
					_t.Fatal("unjoined disconnected session retained after expiry")
				}
			}
		})
	}
}

// TestTCPPeriodicPingAcceptsDelayedPongは次のPing送信後に前のPongが届いても、元の送信時刻から往復時間を求められることを確認する。
func TestTCPPeriodicPingAcceptsDelayedPong(_t *testing.T) {
	lobby, _ := setup(_t, 2)
	cfg := DefaultTCPConfig()
	cfg.PingInterval = 20 * time.Millisecond
	cfg.ReceiveTimeout = time.Second
	address := StartTCPTest(_t, lobby, cfg)
	client := DialTCPTest(_t, address)
	client.Join(_t, lobby, "delayed")
	first := client.Until(_t, TCP_PING, 0)
	second := client.Until(_t, TCP_PING, 0)
	if binary.BigEndian.Uint32(first.payload) == binary.BigEndian.Uint32(second.payload) {
		_t.Fatal("ping sequence reused")
	}
	client.conn.Write(TCPPacket(TCP_PONG, 0, first.payload))
	latency := client.Until(_t, TCP_LATENCY, 0)
	if binary.BigEndian.Uint32(latency.payload) < 10 {
		_t.Fatal("delayed pong did not retain original send time")
	}
	client.conn.Write(TCPPacket(TCP_PONG, 0, second.payload))
	client.Until(_t, TCP_LATENCY, 0)
	client.Until(_t, TCP_PING, 0)
}

// TestTCPPreparingDisconnectAllowsBackfillは準備中の切断者を除去し、新しいReady参加者を初期人数へ含めず補充する。
func TestTCPPreparingDisconnectAllowsBackfill(_t *testing.T) {
	lobby, provider := setup(_t, 6)
	address := StartTCPTest(_t, lobby, DefaultTCPConfig())
	a, b, c := DialTCPTest(_t, address), DialTCPTest(_t, address), DialTCPTest(_t, address)
	for _, client := range []*tcpTestClient{a, b, c} {
		client.Join(_t, lobby, "player")
	}
	a.Ready(_t, 1)
	b.Ready(_t, 1)
	spec := receiveSpec(_t, provider)
	a.conn.(*net.TCPConn).CloseWrite()
	WaitTCPCondition(_t, func() bool {
		lobby.mu.Lock()
		defer lobby.mu.Unlock()
		return lobby.sessions[a.token] == nil
	})
	c.Ready(_t, 1)
	lobby.mu.Lock()
	remaining := len(lobby.matches[spec.MatchID].members)
	lobby.mu.Unlock()
	if remaining != 2 {
		_t.Fatal("preparing disconnect did not free and refill the participant slot")
	}
	provider.gate <- nil
	b.Until(_t, TCP_MATCH_FOUND, 0)
	c.Until(_t, TCP_MATCH_FOUND, 0)
	replacementMember := member(lobby, c.token)
	provider.worker.mu.Lock()
	defer provider.worker.mu.Unlock()
	if provider.worker.initial[replacementMember] {
		_t.Fatal("replacement became an initial participant")
	}
}
