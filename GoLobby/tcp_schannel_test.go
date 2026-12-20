// Windows の Schannel クライアントと TLS サーバーの接続を検証するテスト。

// WindowsのSchannelクライアントとの相互接続試験用サーバー。標準入力で監査値の取得と停止を制御する。
// 本番TLS経路と分割送受信を計測する経路を切り替え、未計測の値を成功の根拠にしない。
package lobby

import (
	"bufio"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"net"
	"os"
	"sync"
	"testing"
	"time"
)

// このファイルはgo test -cで作る専用サーバーだけで使用する。
// 鍵・証明書はメモリ内に限定し、出力する証明書情報も公開ルートのDERだけとする。
type schannelAudit struct {
	mutex                                              sync.Mutex
	entry                                              string
	Accepted, TLSFirstBytes, PlaintextFirstBytes       int
	OpenConnections                                    int
	Handshakes, FailedHandshakes                       int
	Versions                                           []uint16
	ApplicationBytes, ApplicationReads, FragmentWrites int
	Joins, ReadyRequests, ChatRequests, InvalidFrames  int
}

// Publishは接続・ロビー・保存件数をJSONで試験クライアントへ報告する。本番経路で未計測の項目はnullにする。
func (_audit *schannelAudit) Publish(_event string, _lobby *Lobby, _store *TCPChatStore) {
	_audit.mutex.Lock()
	defer _audit.mutex.Unlock()
	_lobby.mu.Lock()
	defer _lobby.mu.Unlock()
	counts := _lobby.countsTCPLocked()
	players, ready := counts.players, counts.ready
	_store.mutex.Lock()
	chatRecords := len(_store.recordDigests)
	_store.mutex.Unlock()
	values := map[string]any{
		"event": _event, "accepted": _audit.Accepted, "tls_first_bytes": _audit.TLSFirstBytes,
		"entry": _audit.entry, "observes_application_bytes": _audit.entry == "audited",
		"lobby_member_sequence": _lobby.next, "chat_records": chatRecords,
		"open_connections":      _audit.OpenConnections,
		"plaintext_first_bytes": _audit.PlaintextFirstBytes, "handshakes": _audit.Handshakes,
		"failed_handshakes": _audit.FailedHandshakes, "versions": _audit.Versions,
		"application_bytes": _audit.ApplicationBytes, "application_reads": _audit.ApplicationReads,
		"fragment_writes": _audit.FragmentWrites, "joins": _audit.Joins,
		"ready_requests": _audit.ReadyRequests, "chat_requests": _audit.ChatRequests,
		"invalid_frames": _audit.InvalidFrames, "players": players, "ready": ready,
	}
	if _audit.entry == "production" {
		// 本番のTLS処理には復号後の監査ラッパーを挿入しない。未計測値を0として報告しない。
		for _, field := range []string{"handshakes", "failed_handshakes", "versions", "application_bytes", "application_reads", "fragment_writes", "joins", "ready_requests", "chat_requests", "invalid_frames"} {
			values[field] = nil
		}
	}
	_ = json.NewEncoder(os.Stdout).Encode(values)
}

type schannelRawListener struct {
	net.Listener
	audit *schannelAudit
}

// Acceptは実接続を受け付け、復号前の受信と接続寿命を監査するラッパーを付ける。
func (_listener schannelRawListener) Accept() (net.Conn, error) {
	connection, err := _listener.Listener.Accept()
	if err != nil {
		// 終了済みリスナーから新しい接続を生成しない。
		return nil, err
	}
	_listener.audit.mutex.Lock()
	_listener.audit.Accepted++
	_listener.audit.OpenConnections++
	_listener.audit.mutex.Unlock()
	return &schannelRawConnection{Conn: connection, audit: _listener.audit}, nil
}

type schannelRawConnection struct {
	net.Conn
	audit       *schannelAudit
	isFirstRead bool
	closeOnce   sync.Once
}

// Closeは接続を一度だけ閉じ、開いている接続数を重複して減らさないようにする。
func (_connection *schannelRawConnection) Close() error {
	var closeError error
	_connection.closeOnce.Do(func() {
		closeError = _connection.Conn.Close()
		_connection.audit.mutex.Lock()
		_connection.audit.OpenConnections--
		_connection.audit.mutex.Unlock()
	})
	return closeError
}

// WaitSchannelConnectionsDrainedはソケットとTCP処理の両方が自然に終了するまで待ち、監査値を確定させる。
func WaitSchannelConnectionsDrained(_t *testing.T, _server *TCPServer, _audit *schannelAudit) {
	_t.Helper()
	WaitTCPCondition(_t, func() bool {
		_audit.mutex.Lock()
		openCount := _audit.OpenConnections
		_audit.mutex.Unlock()
		if openCount != 0 {
			// 相手の自然な終了を待つ。監査前に接続を強制切断して受信データを捨てない。
			return false
		}
		_server.connectionMutex.Lock()
		defer _server.connectionMutex.Unlock()
		return len(_server.peers) == 0
	})
}

// Readは最初の受信バイトがTLSハンドシェイクの種別かを数える。TLS確立の成否そのものは別に計測する。
func (_connection *schannelRawConnection) Read(_bytes []byte) (int, error) {
	count, err := _connection.Conn.Read(_bytes)
	if count > 0 {
		if !_connection.isFirstRead {
			_connection.isFirstRead = true
			_connection.audit.mutex.Lock()
			if _bytes[0] == 0x16 {
				_connection.audit.TLSFirstBytes++
			} else {
				_connection.audit.PlaintextFirstBytes++
			}
			_connection.audit.mutex.Unlock()
		}
	}
	return count, err
}

// 実TLSの確立後にだけ既存TCPServerへ渡す。監査ラッパーで復号後の全受信量を測る。
// ロビーのReady・チャット・フレーム処理は置き換えない。
type schannelTLSListener struct {
	net.Listener
	audit    *schannelAudit
	context  context.Context
	cancel   context.CancelFunc
	mutex    sync.Mutex
	active   map[*tls.Conn]struct{}
	isClosed bool
}

// Acceptは期限付きの実TLS確立を行い、成功した接続だけを復号後データの監査ラッパーで返す。
func (_listener *schannelTLSListener) Accept() (net.Conn, error) {
	for {
		connection, err := _listener.Listener.Accept()
		if err != nil {
			return nil, err
		}
		secure := connection.(*tls.Conn)
		_listener.mutex.Lock()
		if _listener.isClosed {
			_listener.mutex.Unlock()
			secure.Close()
			// 受付と停止の競合では、未登録のTLS接続を残さない。
			return nil, net.ErrClosed
		}
		_listener.active[secure] = struct{}{}
		_listener.mutex.Unlock()

		secure.SetDeadline(time.Now().Add(5 * time.Second))
		handshakeError := secure.HandshakeContext(_listener.context)
		_listener.mutex.Lock()
		delete(_listener.active, secure)
		_listener.mutex.Unlock()
		_listener.audit.mutex.Lock()
		if handshakeError != nil {
			_listener.audit.FailedHandshakes++
		} else {
			_listener.audit.Handshakes++
			_listener.audit.Versions = append(_listener.audit.Versions, secure.ConnectionState().Version)
		}
		_listener.audit.mutex.Unlock()
		if handshakeError != nil {
			secure.Close()
			// 検証失敗による切断を、ロビー参加として登録しない。
			continue
		}
		secure.SetDeadline(time.Time{})
		return &schannelApplicationConnection{Conn: secure, audit: _listener.audit}, nil
	}
}

// Closeは受付と確立中のTLS接続を閉じ、ハンドシェイク待ちも解除する。
func (_listener *schannelTLSListener) Close() error {
	_listener.cancel()
	_listener.mutex.Lock()
	_listener.isClosed = true
	for connection := range _listener.active {
		connection.Close()
	}
	_listener.mutex.Unlock()
	return _listener.Listener.Close()
}

type schannelApplicationConnection struct {
	net.Conn
	audit      *schannelAudit
	frameBytes []byte
}

// Readは復号済みデータを最大2バイトずつ読み、実フレームを復元して要求種別ごとの受信数を集計する。
func (_connection *schannelApplicationConnection) Read(_bytes []byte) (int, error) {
	// 実際の復号後ストリームも2 bytesずつ読み、既存ReadFullの分割復元を通す。
	if len(_bytes) > 2 {
		_bytes = _bytes[:2]
	}
	count, err := _connection.Conn.Read(_bytes)
	if count == 0 {
		return count, err
	}
	_connection.audit.mutex.Lock()
	defer _connection.audit.mutex.Unlock()
	_connection.audit.ApplicationBytes += count
	_connection.audit.ApplicationReads++
	_connection.frameBytes = append(_connection.frameBytes, _bytes[:count]...)
	for len(_connection.frameBytes) >= 4 {
		bodySize := int(binary.BigEndian.Uint32(_connection.frameBytes[:4]))
		if bodySize < 5 {
			_connection.audit.InvalidFrames++
			_connection.frameBytes = nil
			break
		}
		if bodySize > TCP_MAX_FRAME {
			_connection.audit.InvalidFrames++
			_connection.frameBytes = nil
			break
		}
		if len(_connection.frameBytes) < 4+bodySize {
			// フレームの残りは次の実TLS受信で補う。
			break
		}
		switch _connection.frameBytes[4] {
		case TCP_JOIN:
			_connection.audit.Joins++
		case TCP_SET_READY:
			_connection.audit.ReadyRequests++
		case TCP_CHAT_SEND:
			_connection.audit.ChatRequests++
		}
		_connection.frameBytes = _connection.frameBytes[4+bodySize:]
	}
	return count, err
}

// Writeは最大3バイトずつ送信し、C++クライアントがTLSレコードをまたぐフレームを復元できるか検証する。
func (_connection *schannelApplicationConnection) Write(_bytes []byte) (int, error) {
	if len(_bytes) > 3 {
		// 1ロビーフレームを複数の実TLSレコードへ分割してクライアントへ返す。
		_bytes = _bytes[:3]
	}
	count, err := _connection.Conn.Write(_bytes)
	if count > 0 {
		_connection.audit.mutex.Lock()
		_connection.audit.FragmentWrites++
		_connection.audit.mutex.Unlock()
	}
	return count, err
}

// TestSchannelInteropServerは環境変数で指定された証明書条件とTLS経路を起動する。通常のGoテストでは専用サーバーの起動をスキップする。
func TestSchannelInteropServer(_t *testing.T) {
	scenario := os.Getenv("HK_SCHANNEL_INTEROP_SCENARIO")
	if scenario == "" {
		// 通常のGo回帰では、専用の制御パイプを持たない補助プロセスを起動しない。
		_t.Skip("dedicated Schannel interoperability helper process")
	}
	entry := os.Getenv("HK_SCHANNEL_INTEROP_ENTRY")
	if entry == "" {
		entry = "audited"
	}
	if entry != "audited" {
		if entry != "production" {
			_t.Fatal("unknown Schannel server entry")
		}
	}
	version := uint16(tls.VersionTLS12)
	if os.Getenv("HK_SCHANNEL_INTEROP_TLS") == "13" {
		version = tls.VersionTLS13
	}
	dnsNames := []string{"localhost"}
	addresses := []net.IP{net.ParseIP("127.0.0.1"), net.ParseIP("::1")}
	if scenario == "wrong-name" {
		dnsNames = []string{"other.invalid"}
		addresses = nil
	}
	usage := x509.ExtKeyUsageServerAuth
	if scenario == "wrong-usage" {
		usage = x509.ExtKeyUsageClientAuth
	}
	fixture := NewTCPTLSNamedFixture(_t, scenario == "expired", dnsNames, addresses, usage)
	rootDER := fixture.rootDER
	if scenario == "untrusted" {
		// 実際の発行CAも提示する。別鍵の同名CAによる署名エラーではなく、未信頼ルートを検証する。
		fixture.serverConfig.Certificates[0].Certificate = append(fixture.serverConfig.Certificates[0].Certificate, rootDER)
		// サーバー証明書を発行したCAと異なるルートだけを、試験クライアントに渡す。
		rootDER = NewTCPTLSFixture(_t, false).rootDER
	}
	fixture.serverConfig.MinVersion = version
	fixture.serverConfig.MaxVersion = version
	lobby, _ := setup(_t, 2)
	config := DefaultTCPConfig()
	config.PingInterval = 200 * time.Millisecond
	if entry == "production" {
		// 本番と同じServe内のtls.ServerとCompleteTLSHandshakeを、実Schannelで通す。
		config.TLSConfig = fixture.serverConfig
	}
	store := OpenTCPChatTestStore(_t, _t.TempDir()+"/chat.jsonl")
	config.ChatStore = store
	server, err := NewTCPServer(lobby, config)
	if err != nil {
		_t.Fatal(err)
	}
	raw, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		_t.Fatal(err)
	}
	address := raw.Addr().(*net.TCPAddr)
	if !address.IP.IsLoopback() {
		raw.Close()
		_t.Fatal("actual Schannel test socket is not loopback")
	}
	audit := &schannelAudit{entry: entry}
	var listener net.Listener = schannelRawListener{Listener: raw, audit: audit}
	if entry == "audited" {
		// 拒否前後の受信量を計測する経路だけ、実TLSの後にアプリケーション監査を置く。
		handshakeContext, cancel := context.WithCancel(context.Background())
		listener = &schannelTLSListener{
			Listener: tls.NewListener(listener, fixture.serverConfig),
			audit:    audit, context: handshakeContext, cancel: cancel, active: map[*tls.Conn]struct{}{},
		}
	}
	done := make(chan error, 1)
	go func() { done <- server.Serve(listener) }()
	_t.Cleanup(func() {
		server.Close()
		if err := <-done; err != nil {
			_t.Error(err)
		}
	})
	// 公開ルートは標準入出力パイプでC++へ渡し、証明書ファイルを生成しない。
	_ = json.NewEncoder(os.Stdout).Encode(map[string]any{
		"event": "ready", "address": raw.Addr().String(), "tls_version": version, "entry": entry,
		"root_der": base64.StdEncoding.EncodeToString(rootDER),
	})
	scanner := bufio.NewScanner(os.Stdin)
	for scanner.Scan() {
		command := scanner.Text()
		if command == "stats" {
			// クライアント終了後も、別goroutineが残りのアプリケーションデータを読む場合がある。
			// 全接続と受信処理が自然に終了してから、確定した監査値を公開する。
			WaitSchannelConnectionsDrained(_t, server, audit)
			audit.Publish("stats", lobby, store)
		}
		if command == "stop" {
			server.Close()
			audit.Publish("stopped", lobby, store)
			return
		}
	}
	if scanner.Err() != nil {
		_t.Fatal(scanner.Err())
	}
}
