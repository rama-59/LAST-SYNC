// TCP 接続の受付、クライアント処理とロビーへの接続を担当するファイル。

// 常時接続TCPロビーの受付・フレーム解析・状態通知と、UDP戦闘サーバーへの移行を担当する。
// ワイヤー形式は本文長u32 + 種別u8 + 要求ID u32 + ペイロード。複数バイト整数はビッグエンディアン。
package lobby

import (
	"context"
	"crypto/tls"
	"encoding/binary"
	"errors"
	"io"
	"log"
	"net"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

// TCP接続上限と試合人数は独立。Thresholdは戦闘サーバー準備を始める人数、
// Config.Capacityは既存の戦闘サーバーへ渡す参加上限として扱う。
const TCP_MAX_FRAME = 65536

// 大きな本文を必要とするのはサーバーが返す録画断片だけです。
const tcpMaxRequestFrame = 4096

// TCP_MAX_CHAT はチャット本文の最大長（byte）。
const TCP_MAX_CHAT = 512

// TCP_MAX_NAME は表示名の最大長（byte）。
const TCP_MAX_NAME = 48

const (
	// 旧ロビーもJOINの要求IDをそのまま返す。拡張を要求した接続にだけ形式別情報を付ける。
	tcpJoinWithQueueStatus uint32 = 0x484B5149
	tcpNoForceStart        uint32 = ^uint32(0)
)

const (
	TCP_JOIN                    byte = 1 + iota // C→S 入室要求。
	TCP_SNAPSHOT                                // S→C ロビー状態の通知。
	TCP_SET_READY                               // C→S 準備完了の設定・解除。
	TCP_PING                                    // S→C 往復時間計測の要求。
	TCP_PONG                                    // C→S 往復時間計測の応答。
	TCP_LATENCY                                 // S→C 計測した遅延の通知。
	TCP_READY_RESULT                            // S→C 準備完了要求の結果。
	TCP_CHAT_SEND                               // C→S チャット投稿。
	TCP_CHAT_MESSAGE                            // S→C チャットの配信。
	TCP_MATCH_FOUND                             // S→C マッチ成立（バトルサーバーの割り当て）。
	TCP_BATTLE_JOIN_FAILED                      // C→S バトルサーバーへの入場失敗の報告。
	TCP_ERROR                                   // S→C エラー通知。
	TCP_BATTLE_JOIN_SUCCEEDED                   // C→S バトルサーバーへの入場成功の報告。
	TCP_LEAVE                                   // C→S 退室。
	TCP_CHAT_ACK                                // S→C チャット投稿の受理。
	TCP_CHAT_REJECTED                           // S→C チャット投稿の拒否。
	TCP_MAP_MANIFEST_REQUEST                    // C→S マップ目録の要求。
	TCP_MAP_MANIFEST                            // S→C マップ目録。
	TCP_MAP_CHUNK_REQUEST                       // C→S マップ断片の要求。
	TCP_MAP_CHUNK                               // S→C マップ断片。
	TCP_MAP_ERROR                               // S→C マップ配布のエラー。
	TCP_READY_MATCH                             // optional scoped Ready: u16 UTF-8 length + existing match ID
	TCP_READY_MODE                              // optional selected mode: u8 1..4 team size, 5 solo battle royale
	TCP_REPLAY_MANIFEST_REQUEST                 // C→S 閲覧専用トークンでリプレイ目録を要求。
	TCP_REPLAY_MANIFEST                         // S→C リプレイのサイズとハッシュ。
	TCP_REPLAY_CHUNK_REQUEST                    // C→S リプレイ断片の要求。
	TCP_REPLAY_CHUNK                            // S→C リプレイ断片。
	TCP_REPLAY_ERROR                            // S→C リプレイ取得エラー。
)

// TCPConfigは通信期限と送信キュー上限、TLS、チャット保存先を指定する。試合人数の設定はLobby側が持つ。
type TCPConfig struct {
	ChatUringWorkers int // 試験用。0は従来のWrite、正数はLinuxの送信リング数。
	// nginxがTLSを終端する専用127.0.0.1待受け。ヘッダーなしへ自動降格しない。
	ProxyProtocol bool
	// TLS設定は生成後に変更しない。接続確立前の期限は通常の受信期限とは別に扱う。
	TLSConfig           *tls.Config
	TLSHandshakeTimeout time.Duration // TLS ハンドシェイクの期限。
	// 保存先は呼び出し元が所有し、TCPServer.Closeの後に閉じる。
	ChatStore *TCPChatStore
	// 切断理由だけを記録する。表示名・認証トークン・チャット本文はログへ渡さない。
	Logf                                       func(string, ...any)
	ReceiveTimeout, PingInterval, WriteTimeout time.Duration // ReceiveTimeout: 有効なパケットを受信しない接続を切る期限、PingInterval: Ping の送信間隔、WriteTimeout: 1回の送信の期限。
	SendQueue                                  int           // 接続ごとの送信待ちフレーム数の上限。
	MaxConnections, MaxConnectionsPerIP        int           // 全体の同時接続数の上限と、送信元IPごとの同時接続数の上限。
	JoinTimeout                                time.Duration // 接続してから JOIN を受け取るまでの期限。
}

// DefaultTCPConfigはTLS確立・有効パケット受信・送信をそれぞれ有限時間にし、接続ごとの送信待ち数を制限する。
func DefaultTCPConfig() TCPConfig {
	return TCPConfig{
		TLSHandshakeTimeout: 10 * time.Second,
		Logf:                log.Printf,
		ReceiveTimeout:      90 * time.Second,
		PingInterval:        30 * time.Second,
		WriteTimeout:        5 * time.Second,
		SendQueue:           64,
		MaxConnections:      65_536,
		MaxConnectionsPerIP: 32,
		JoinTimeout:         10 * time.Second,
	}
}

// TCPServerはリスナーと各接続の寿命を管理する。Ready判定や戦闘予約はLobbyへ委譲する。
type TCPServer struct {
	chatSender          chatSender
	lobby               *Lobby                   // 接続を委ねるロビー。
	config              TCPConfig                // TCP サーバーの設定。
	connectionMutex     sync.Mutex               // peers・ipConnections・ipChatWindows・chatWindowCleanup・isClosed を保護する。
	peers               map[*tcpPeer]struct{}    // 接続中のクライアント。
	ipConnections       map[string]int           // connectionMutexで保護。PROXY解析後の正規化IPを数える。
	ipChatWindows       map[string]tcpChatWindow // 送信元IP→チャット連投制限の窓。再接続しても引き継ぐ。
	chatWindowCleanup   time.Time                // ipChatWindows の期限切れを最後に掃除した時刻。
	listener            net.Listener             // 待ち受けソケット。
	isClosed            bool                     // Close 済みなら true。
	connectionWaitGroup sync.WaitGroup           // 接続処理の goroutine の終了待ち。
	chatMutex           sync.Mutex               // 保存確定と配信の順序をチャット間で揃える。
	connectionContext   context.Context          // 全接続の処理に共通の context。
	cancelConnections   context.CancelFunc       // connectionContext を取り消して全接続を終わらせる。
}

// NewTCPServerは必要な保存先と期限を検証して接続管理を初期化する。TLS設定は複製し、最低TLS 1.2を適用する。
func NewTCPServer(_lobby *Lobby, _config TCPConfig) (*TCPServer, error) {
	// 無効な期限やキュー長を起動前に拒否し、タイマーやチャネル生成の失敗を防ぐ。
	if _lobby == nil {
		// 状態管理の委譲先がなければ接続を受け付けられない。
		return nil, errors.New("invalid TCP lobby configuration")
	}
	if _config.ChatStore == nil {
		// 永続保存を省略したままチャットを成功扱いにしない。
		return nil, errors.New("TCP chat store is required")
	}
	_lobby.mu.Lock()
	_lobby.chatStore = _config.ChatStore
	_lobby.mu.Unlock()
	if _config.ProxyProtocol && _config.TLSConfig != nil {
		return nil, errors.New("PROXY mode requires TLS termination at trusted nginx")
	}
	if _config.ReceiveTimeout <= 0 {
		// 無効な受信期限で接続を維持し続けない。
		return nil, errors.New("invalid TCP lobby configuration")
	}
	if _config.PingInterval <= 0 {
		// time.NewTickerへ0以下の周期を渡さない。
		return nil, errors.New("invalid TCP lobby configuration")
	}
	if _config.WriteTimeout <= 0 {
		// 送信待ちを有限時間で打ち切れる設定を必須にする。
		return nil, errors.New("invalid TCP lobby configuration")
	}
	if _config.SendQueue < 1 {
		// 少なくとも1フレームを保持できるキューが必要。
		return nil, errors.New("invalid TCP lobby configuration")
	}
	if _config.MaxConnections < 1 {
		return nil, errors.New("TCP maximum connections must be positive")
	}
	if _config.MaxConnectionsPerIP < 1 {
		return nil, errors.New("TCP maximum connections per IP must be positive")
	}
	if _config.JoinTimeout <= 0 {
		return nil, errors.New("TCP JOIN timeout must be positive")
	}
	if _config.TLSConfig != nil {
		if _config.TLSHandshakeTimeout <= 0 {
			// TLS確立を無期限に待つ設定は受け付けない。
			return nil, errors.New("TCP TLS handshake timeout must be positive")
		}

		secureConfig := _config.TLSConfig.Clone()
		if len(secureConfig.Certificates) == 0 {
			if secureConfig.GetCertificate == nil {
				// TLSという設定名だけで、証明書なしの待受を開始しない。
				return nil, errors.New("TCP TLS requires a server certificate")
			}
		}

		if secureConfig.MinVersion < tls.VersionTLS12 {
			secureConfig.MinVersion = tls.VersionTLS12
		}
		if secureConfig.MaxVersion != 0 {
			if secureConfig.MaxVersion < secureConfig.MinVersion {
				// 互いに矛盾するTLS世代の設定を、別の設定へ緩めない。
				return nil, errors.New("invalid TCP TLS version range")
			}
		}
		_config.TLSConfig = secureConfig
	}

	var sender chatSender
	if n := _config.ChatUringWorkers; n != 0 {
		if n < 1 || n > 16 || _config.TLSConfig != nil {
			return nil, errors.New("chat io_uring requires 1..16 workers and plain TCP after TLS termination")
		}
		var err error
		sender, err = newChatSender(n, _config.Logf)
		if err != nil {
			return nil, err
		}
	}
	connectionContext, cancelConnections := context.WithCancel(context.Background())
	return &TCPServer{
		chatSender:        sender,
		lobby:             _lobby,
		config:            _config,
		peers:             map[*tcpPeer]struct{}{},
		ipConnections:     map[string]int{},
		ipChatWindows:     map[string]tcpChatWindow{},
		connectionContext: connectionContext,
		cancelConnections: cancelConnections,
	}, nil
}

// Serveは待受条件を確認して接続を受け付け、各接続のTLS確立と受信処理を専用goroutineへ渡す。
func (_server *TCPServer) Serve(_listener net.Listener) error {
	if _server.config.ProxyProtocol {
		host, _, err := net.SplitHostPort(_listener.Addr().String())
		if err != nil || host != "127.0.0.1" {
			return errors.New("PROXY listener requires literal 127.0.0.1")
		}
	}
	if listenError := ValidateTCPListen(_listener.Addr().String(), _server.config.TLSConfig != nil); listenError != nil {
		// CLI以外から使う場合も、平文の非ループバック待受を処理しない。
		return listenError
	}

	_server.connectionMutex.Lock()
	// 同じサーバーに複数リスナーを登録したり、終了後に再開したりする使い方は拒否する。
	if _server.isClosed {
		_server.connectionMutex.Unlock()
		// 終了したインスタンスを再起動しない。
		return errors.New("TCP server already started or closed")
	}
	if _server.listener != nil {
		_server.connectionMutex.Unlock()
		// 登録済みリスナーの所有権を上書きしない。
		return errors.New("TCP server already started or closed")
	}
	_server.listener = _listener
	_server.connectionMutex.Unlock()

	for {
		connection, operationError := _listener.Accept()
		if operationError != nil {
			_server.connectionMutex.Lock()
			isClosed := _server.isClosed
			_server.connectionMutex.Unlock()
			// CloseによるAccept解除は正常終了。それ以外は呼び出し元へ障害を返す。
			if isClosed {
				return nil
			}
			return operationError
		}
		if _server.config.TLSConfig != nil {
			connection = tls.Server(connection, _server.config.TLSConfig)
		}
		peer := &tcpPeer{
			server:       _server,
			connection:   connection,
			joinDeadline: time.Now().Add(_server.config.JoinTimeout),
			sendQueue:    make(chan []byte, _server.config.SendQueue),
			closedSignal: make(chan struct{}),
		}

		// Accept直後にCloseが競合した場合、接続を登録せずその場で解放する。
		_server.connectionMutex.Lock()
		if _server.isClosed {
			_server.connectionMutex.Unlock()
			connection.Close()
			return nil
		}
		// PROXY/TLSの確立待ちも全体枠に含め、goroutine・送信キューの総数を抑える。
		if len(_server.peers) >= _server.config.MaxConnections {
			_server.connectionMutex.Unlock()
			connection.Close()
			continue
		}
		_server.peers[peer] = struct{}{}
		_server.connectionWaitGroup.Add(1)
		_server.connectionMutex.Unlock()
		go func() {
			defer _server.connectionWaitGroup.Done()
			peer.Run()
			_server.connectionMutex.Lock()
			delete(_server.peers, peer)
			if peer.sourceIP != "" {
				_server.ipConnections[peer.sourceIP]--
				if _server.ipConnections[peer.sourceIP] == 0 {
					delete(_server.ipConnections, peer.sourceIP)
				}
			}
			_server.connectionMutex.Unlock()
		}()
	}
}

// Closeは新規受付と全接続を閉じ、TLS確立中を含む接続処理が終了するまで待つ。チャット保存先のCloseは呼び出し元が行う。
func (_server *TCPServer) Close() error {
	// TLSの確立待ちもキャンセルする。接続はすでにpeersへ登録してあり、下でFDも閉じる。
	_server.cancelConnections()
	_server.connectionMutex.Lock()
	_server.isClosed = true
	if _server.listener != nil {
		_server.listener.Close()
	}
	for peer := range _server.peers {
		peer.Close()
	}
	_server.connectionMutex.Unlock()
	// 接続処理も同じmutexを使って登録解除するため、ロックを解放してから待つ。
	_server.connectionWaitGroup.Wait()
	if _server.chatSender != nil {
		_server.chatSender.close()
	}
	return nil
}

// tcpPingはPing番号と送信時刻の組。対応するPongだけを受理し、往復時間を計算する。
type tcpPing struct {
	sequence uint32    // Ping の番号。
	sentAt   time.Time // Ping を送った時刻。
}

// tcpPeerは1接続分のI/Oを所有する。書き込みはWriteLoopだけが実行するため、
// 状態通知・チャット・Pingが同じTCPストリームへ混ざって書かれることはない。
type tcpPeer struct {
	mapWindow              time.Time     // 受信goroutineだけが扱う配信要求の制限。
	mapRequests            int           // mapWindow 内で受けたマップ配布要求の数。
	nextReplayRead         time.Time     // リプレイ配布の次回読み出し時刻。受信goroutineだけが扱う。
	address, addressSource string        // JOIN前だけに設定し、session登録時にコピーする。
	sourceIP               string        // IP枠確保後は変更しない。解放はServeの終了処理が所有する。
	joinDeadline           time.Time     // JOIN を受け取るまでの期限。
	server                 *TCPServer    // この接続を管理する TCP サーバー。
	connection             net.Conn      // クライアントとの接続。
	sendQueue              chan []byte   // 送信待ちフレーム（WriteLoop だけが取り出して書く）。
	closedSignal           chan struct{} // 接続を閉じたときに閉じるチャネル。
	closeOnce              sync.Once     // 接続を一度だけ閉じるためのもの。
	sessionToken           string        // 受信処理だけが設定する内部認証キー。画面に渡すplayerIDとは別物。
	receivesQueueStatus    bool          // JOINで拡張Snapshotを要求していればtrue。Lobby.muで保護する。
	lastSnapshot           lobbySnapshotIdentity
	nextCountUpdate        time.Time
	lastMatch, lastError   string     // Lobby.muで保護し、同じ状態の重複通知を避ける。
	pingMutex              sync.Mutex // pingSequence・pings・nextPingIndex を保護する。
	pingSequence           uint32     // 最後に送った Ping の番号。
	pings                  [3]tcpPing // 応答待ちの直近の Ping（リングバッファ）。
	nextPingIndex          int        // 次に pings へ書き込む位置。
	chatWindowStart        time.Time  // チャット連投制限の窓の開始時刻。受信処理だけが使う。
	chatCount              int        // 現在の窓で受けたチャット数。
}

// Closeは送受信処理へ終了を通知し、ソケットを一度だけ閉じる。ロビー内の参加権整理はRun終了時に行う。
func (_peer *tcpPeer) Close() {
	// 送受信のどちらから切断しても、終了通知とソケットの解放は一度だけ行う。
	_peer.closeOnce.Do(func() {
		close(_peer.closedSignal)
		_peer.connection.Close()
	})
}

type lobbySnapshotIdentity struct {
	players, ready uint32
	state, detail  string
	byMode         [tcpMatchModeCount]uint32
	forceStartAt   time.Time
}

// Dispatch runs on every membership change and on the lobby's periodic tick.
// Count-only updates can use the next tick. Match assignment, errors, and
// request-correlated responses must keep their original immediate ordering.
func (peer *tcpPeer) shouldSendSnapshot(now time.Time, snapshot lobbySnapshotIdentity) bool {
	previous := peer.lastSnapshot
	if previous == snapshot {
		return false
	}
	if previous.state == snapshot.state && previous.detail == snapshot.detail && now.Before(peer.nextCountUpdate) {
		return false
	}
	peer.lastSnapshot = snapshot
	peer.nextCountUpdate = now.Add(100 * time.Millisecond)
	return true
}

// Sendは完成済みフレームを送信キューへ渡す。キューが満杯なら待ち続けず、遅い接続を切断する。
func (_peer *tcpPeer) Send(_packet []byte) {
	select {
	case <-_peer.closedSignal:
		// 切断済みなら通知を追加せず終了する。
		return
	default:
	}
	select {
	case _peer.sendQueue <- _packet:
	default:
		// 遅い受信者でLobbyのロックを止めない。固定長キューが埋まれば切断する。
		_peer.Close()
	}
}

// RunはTLS確立後にフレーム単位で要求を処理し、有効受信ごとに期限を延長する。終了時は送信処理と参加状態を回収する。
func (_peer *tcpPeer) Run() {
	// 受信はこのgoroutine、送信は専用goroutineで行い、終了時は両方を回収する。
	disconnectReason := "protocol error"
	writerStopped := make(chan struct{})
	isWriterStarted := false
	defer func() {
		_peer.Close()
		if isWriterStarted {
			<-writerStopped
		}
		if _peer.server.config.Logf != nil {
			_peer.server.config.Logf("[TCP] disconnected: %s", disconnectReason)
		}
		isTransportLoss := false
		if disconnectReason == "peer EOF" {
			isTransportLoss = true
		} else if disconnectReason == "read failure" {
			isTransportLoss = true
		} else if disconnectReason == "connection closed" {
			isTransportLoss = true
		}
		_peer.server.lobby.disconnectTCP(_peer, isTransportLoss)
	}()
	// Accept時に定めたJOIN期限をPROXY/TLS確立中も共有する。
	_peer.address, _peer.addressSource = _peer.connection.RemoteAddr().String(), "tcp-peer"
	if _peer.server.config.ProxyProtocol {
		var proxyError error
		_peer.address, proxyError = readProxySourceBefore(_peer.connection, _peer.joinDeadline)
		if proxyError != nil {
			disconnectReason = "PROXY header rejected"
			return
		}
		_peer.addressSource = "trusted-proxy"
	}
	if !_peer.ReserveSourceIP() {
		disconnectReason = "source IP connection limit"
		return
	}
	if handshakeError := _peer.CompleteTLSHandshake(); handshakeError != nil {
		// 証明書や暗号化データの内容をログへ渡さず、確立失敗だけを記録する。
		disconnectReason = "TLS handshake failed"
		if errors.Is(handshakeError, context.DeadlineExceeded) {
			disconnectReason = "TLS handshake timeout"
		} else if errors.Is(handshakeError, context.Canceled) {
			disconnectReason = "TLS handshake canceled"
		} else if timeout, isNetworkError := handshakeError.(net.Error); isNetworkError {
			if timeout.Timeout() {
				disconnectReason = "TLS handshake timeout"
			}
		}
		// 暗号化と接続先認証が完了していない接続には、ロビー処理を開始しない。
		return
	}

	isWriterStarted = true
	go func() {
		defer close(writerStopped)
		_peer.WriteLoop()
	}()
	_peer.connection.SetReadDeadline(_peer.joinDeadline)
	for {
		// TCPの分割受信をReadFullで吸収する。結合受信された次フレームは次の周回で読む。
		var header [4]byte
		if _, operationError := io.ReadFull(_peer.connection, header[:]); operationError != nil {
			disconnectReason = TCPReadFailureReason(operationError)
			return
		}
		bodyByteCount := binary.BigEndian.Uint32(header[:])
		// 本文長を確保前に検査し、短いヘッダーや過大なメモリ要求を拒否する。
		if bodyByteCount < 5 {
			// opcodeとrequestIDの固定部分すら含まれない本文は解析しない。
			return
		}
		if bodyByteCount > tcpMaxRequestFrame {
			// 上限を超えた本文のためにメモリを確保しない。
			return
		}
		body := make([]byte, int(bodyByteCount))
		if _, operationError := io.ReadFull(_peer.connection, body); operationError != nil {
			disconnectReason = TCPReadFailureReason(operationError)
			return
		}
		if _peer.sessionToken == "" {
			// TLSの内部バッファから読めた場合も、期限後のJOINを登録しない。
			if !time.Now().Before(_peer.joinDeadline) {
				disconnectReason = "receive timeout"
				return
			}
		}
		if !_peer.Handle(body) {
			// 不正なパケット、許可されない順序、明示的LEAVEでは受信処理を終了する。
			return
		}
		// 完全で有効なパケットを処理できた場合だけ受信期限を延長する。
		// 分割途中のデータや不正なPongでは延長せず、無期限の接続維持を防ぐ。
		if _peer.sessionToken != "" {
			_peer.connection.SetReadDeadline(time.Now().Add(_peer.server.config.ReceiveTimeout))
		}
	}
}

// ReserveSourceIPはポート違い・IPv4の表記違いでIP単位の制限を迂回させない。
func (_peer *tcpPeer) ReserveSourceIP() bool {
	host, _, err := net.SplitHostPort(_peer.address)
	if err != nil {
		return false // 接続元アドレスを解釈できない。接続を受け付けない。
	}
	ip := net.ParseIP(host)
	if ip == nil {
		return false // 接続元が IP アドレスでない。接続を受け付けない。
	}
	sourceIP := ip.String()
	server := _peer.server
	server.connectionMutex.Lock()
	defer server.connectionMutex.Unlock()
	if server.isClosed {
		return false // サーバーが停止中。
	}
	if server.ipConnections[sourceIP] >= server.config.MaxConnectionsPerIP {
		return false // 同じ IP からの同時接続数が上限に達している。
	}
	server.ipConnections[sourceIP]++
	_peer.sourceIP = sourceIP
	return true
}

// 通常EOFと受信期限切れを区別する。エラー本文をそのままログへ流さない。
func TCPReadFailureReason(_readError error) string {
	if timeout, ok := _readError.(net.Error); ok {
		// 型アサーションに成功した場合だけTimeoutを呼び出す。
		if timeout.Timeout() {
			return "receive timeout"
		}
	}
	if errors.Is(_readError, io.EOF) {
		return "peer EOF"
	}
	if errors.Is(_readError, net.ErrClosed) {
		return "connection closed"
	}
	return "read failure"
}

// WriteLoopは通知フレームと定期Pingを同じ送信経路で書き込む。部分書き込みと遅い相手には期限付きで対処する。
func (_peer *tcpPeer) WriteLoop() {
	var chatWrite func([]byte) (int, error)
	if sender := _peer.server.chatSender; sender != nil {
		if conn, ok := _peer.connection.(*net.TCPConn); ok {
			chatWrite = sender.writer(conn)
		}
	}
	ticker := time.NewTicker(_peer.server.config.PingInterval)
	defer ticker.Stop()
	defer _peer.Close()
	for {
		var packet []byte
		select {
		case <-_peer.closedSignal:
			return
		case packet = <-_peer.sendQueue:
		case <-ticker.C:
			_peer.pingMutex.Lock()
			_peer.pingSequence++
			if _peer.pingSequence == 0 {
				// 0は未登録のprobeと区別できないため、カウンター周回時にも使わない。
				_peer.pingSequence++
			}
			// 未応答でも定期送信を続け、直近3件だけを保持する（既定周期では90秒分）。
			// 以前のPongが遅れて到着しても、保持中の送信時刻からRTTを計算できる。
			_peer.pings[_peer.nextPingIndex] = tcpPing{sequence: _peer.pingSequence, sentAt: time.Now()}
			_peer.nextPingIndex = (_peer.nextPingIndex + 1) % len(_peer.pings)
			packet = TCPPacket(TCP_PING, 0, TCPUint32(_peer.pingSequence))
			_peer.pingMutex.Unlock()
		}
		// 1回のWriteで全量を書けるとは限らないため、未送信部分だけを繰り返す。
		deadline := time.Now().Add(_peer.server.config.WriteTimeout)
		if chatWrite != nil && len(packet) >= 5 && packet[4] == TCP_CHAT_MESSAGE {
			// 完了を確認してから次のフレームへ進む。未送信部分だけを通常の期限付きWriteで処理する。
			n, err := chatWrite(packet)
			if err != nil || n < 0 || n > len(packet) {
				return
			}
			packet = packet[n:]
			if len(packet) == 0 {
				continue
			}
		}
		_peer.connection.SetWriteDeadline(deadline)
		for len(packet) > 0 {
			writtenByteCount, operationError := _peer.connection.Write(packet)
			if operationError != nil {
				// 書き込み不能なら再試行を続けず、deferで接続を閉じる。
				return
			}
			if writtenByteCount == 0 {
				// エラーがなくても進捗なしならループを続けない。
				return
			}
			packet = packet[writtenByteCount:]
		}
	}
}

// C++クライアントと共通のビッグエンディアン形式へ変換する。
// 文字列長は文字数ではなくUTF-8のバイト数であり、日本語も同じ規則で扱う。
func TCPPacket(_opcode byte, _requestID uint32, _payload ...[]byte) []byte {
	size := 9
	for _, part := range _payload {
		size += len(part)
	}
	packet := make([]byte, 9, size)
	binary.BigEndian.PutUint32(packet[:4], uint32(size-4))
	packet[4] = _opcode
	binary.BigEndian.PutUint32(packet[5:9], _requestID)
	for _, part := range _payload {
		packet = append(packet, part...)
	}
	return packet
}

// TCPUint32は符号なし32ビット整数を、C++側と共通のビッグエンディアン4バイトに変換する。
func TCPUint32(_value uint32) []byte {
	value := make([]byte, 4)
	binary.BigEndian.PutUint32(value, _value)
	return value
}

// TCPStringはUTF-8のバイト長をu16で前置した文字列を作る。送信する値は呼び出し元でプロトコル上限内に制限する。
func TCPString(_value string) []byte {
	value := make([]byte, 2+len(_value))
	binary.BigEndian.PutUint16(value, uint16(len(_value)))
	copy(value[2:], _value)
	return value
}

// tcpReaderは要求本文の未読部分と解析失敗を保持する。壊れた文字列を正常な空文字と区別する。
type tcpReader struct {
	data      []byte // 未読の残り。
	isInvalid bool   // 読み取りに失敗したなら true。
}

// Stringは長さ付き文字列を1つ取り出す。欠損や不正UTF-8はisInvalidへ記録し、IsDoneで要求全体を拒否できるようにする。
func (_reader *tcpReader) String() string {
	if len(_reader.data) < 2 {
		// 長さ欄自体が欠けている。空文字の正常値と区別するため不正フラグを残す。
		_reader.isInvalid = true
		return ""
	}
	stringByteCount := int(binary.BigEndian.Uint16(_reader.data))
	_reader.data = _reader.data[2:]
	if stringByteCount > len(_reader.data) {
		// 宣言された文字列長が本文の残量を超える場合は読み進めない。
		_reader.isInvalid = true
		return ""
	}
	value := string(_reader.data[:stringByteCount])
	_reader.data = _reader.data[stringByteCount:]
	if !utf8.ValidString(value) {
		_reader.isInvalid = true
	}
	return value
}

// IsDoneは解析エラーがなく、余分なバイトも残っていない場合だけ要求本文を正常とみなす。
func (_reader *tcpReader) IsDone() bool { return !_reader.isInvalid && len(_reader.data) == 0 }

// ValidTCPTextは名前・本文のUTF-8、バイト長、空白だけの値、制御文字を検査する。
func ValidTCPText(_value string, _maximumByteCount int) bool {
	// 空白だけの投稿と制御文字を拒否し、表示上の行や名前欄を壊さない。
	return strings.TrimSpace(_value) != "" &&
		len(_value) <= _maximumByteCount &&
		utf8.ValidString(_value) &&
		strings.IndexFunc(_value, func(_rune rune) bool { return unicode.IsControl(_rune) }) < 0
}

// Handleは受信した1フレームを種別ごとの処理へ振り分ける。
// Runで最小本文長を検証済み。falseは接続終了、trueは有効受信として期限更新を表す。
func (_peer *tcpPeer) Handle(_body []byte) bool {
	opcode, requestID := _body[0], binary.BigEndian.Uint32(_body[1:5])
	reader := tcpReader{data: _body[5:]}

	if opcode == TCP_PONG {
		return _peer.handlePong(requestID, reader)
	}
	if requestID == 0 {
		// 0はサーバーからの通知用。通常のクライアント要求には応答対応用IDが必要。
		return false
	}
	if opcode == TCP_JOIN {
		return _peer.handleJoin(requestID, &reader)
	}
	if _peer.sessionToken == "" {
		// JOIN完了前にReadyやチャットを実行することはできない。
		return false
	}

	switch opcode {
	case TCP_REPLAY_MANIFEST_REQUEST, TCP_REPLAY_CHUNK_REQUEST:
		return _peer.handleReplay(opcode, requestID, &reader)
	case TCP_MAP_MANIFEST_REQUEST, TCP_MAP_CHUNK_REQUEST:
		return _peer.handleMap(opcode, requestID, &reader)
	case TCP_SET_READY:
		return _peer.handleSetReady(requestID, reader)
	case TCP_READY_MATCH:
		return _peer.handleReadyMatch(requestID, &reader)
	case TCP_READY_MODE:
		return _peer.handleReadyMode(requestID, reader)

	case TCP_CHAT_SEND:
		return _peer.handleChatSend(requestID, &reader)

	case TCP_BATTLE_JOIN_FAILED, TCP_BATTLE_JOIN_SUCCEEDED:
		return _peer.handleBattleJoinResult(opcode, requestID, &reader)

	case TCP_LEAVE:
		// 切断後の予約解放はRunのdeferへ集約し、二重解放を避ける。
		return false

	default:
		// 未定義のopcodeは読み飛ばさず、異なるプロトコルとして切断する。
		return false
	}
}

// takePingSentAtは未応答のPing記録から連番が一致するものを取り出し、送信時刻を返す。
// 見つからない、または応答済みの場合はゼロ値を返す。
func (_peer *tcpPeer) takePingSentAt(_sequence uint32) time.Time {
	_peer.pingMutex.Lock()
	defer _peer.pingMutex.Unlock()

	// 最新のPingだけでなく、保持している遅延Pongも受け付ける。
	for index, probe := range _peer.pings {
		if probe.sequence != _sequence {
			continue
		}
		if probe.sentAt.IsZero() {
			// 応答済み・未使用の記録は照合対象にしない。
			continue
		}

		// 同じPongを二度受理しないよう、取り出した記録を消す。
		_peer.pings[index] = tcpPing{}
		return probe.sentAt
	}
	return time.Time{}
}

// handlePongは対応するPingの往復時間を計算してLATENCYで通知する。
func (_peer *tcpPeer) handlePong(_requestID uint32, _reader tcpReader) bool {
	if _requestID != 0 {
		// Pongは通常要求ではなく、requestID 0の制御応答として受け取る。
		return false
	}
	if len(_reader.data) != 4 {
		// シーケンス番号を読み出す前に4バイトちょうどであることを確認する。
		return false
	}

	sentAt := _peer.takePingSentAt(binary.BigEndian.Uint32(_reader.data))
	if sentAt.IsZero() {
		// 未送信・重複のPongで受信期限を延長させない。
		return false
	}
	if time.Since(sentAt) >= _peer.server.config.ReceiveTimeout {
		// 送信記録があっても、有効期限を過ぎたPongは受理しない。
		return false
	}

	// ワイヤー上のu32に収まる範囲へ制限してから通知する。
	roundTripMilliseconds := time.Since(sentAt).Milliseconds()
	if roundTripMilliseconds < 0 {
		roundTripMilliseconds = 0
	}
	if roundTripMilliseconds > int64(^uint32(0)) {
		roundTripMilliseconds = int64(^uint32(0))
	}
	_peer.Send(TCPPacket(TCP_LATENCY, 0, TCPUint32(uint32(roundTripMilliseconds))))
	return true
}

// handleJoinは表示名を検証して、この接続にセッションを1つだけ登録する。
func (_peer *tcpPeer) handleJoin(_requestID uint32, _reader *tcpReader) bool {
	name := strings.TrimSpace(_reader.String())
	if !_reader.IsDone() {
		// 余分な本文や壊れた文字列を含むJOINを拒否する。
		return false
	}
	if !ValidTCPText(name, TCP_MAX_NAME) {
		// 登録する表示名が文字種・長さの制約を満たすことを確認する。
		return false
	}
	if _peer.sessionToken != "" {
		// 同じ接続で再JOINして身元を変更することはできない。
		return false
	}

	operationError := _peer.server.lobby.joinTCP(_peer, name, _requestID)
	return operationError == nil
}

// handleSetReadyはReadyの登録または取消を行い、結果と現在の状態をREADY_RESULTで返す。
func (_peer *tcpPeer) handleSetReady(_requestID uint32, _reader tcpReader) bool {
	if len(_reader.data) != 1 {
		// 添字0を参照する前に、本文が1バイト存在することを確認する。
		return false
	}
	if _reader.data[0] > 1 {
		// Readyは0/1の明示指定とし、不明な値を暗黙のtrueへ変換しない。
		return false
	}

	// Readyの可否・予約との競合はLobbyのmutex内で判定する。
	lobby := _peer.server.lobby
	var operationError error
	if _reader.data[0] == 1 {
		operationError = lobby.Ready(_peer.sessionToken)
	} else {
		operationError = lobby.Cancel(_peer.sessionToken)
	}

	lobby.mu.Lock()
	defer lobby.mu.Unlock()
	session := lobby.sessions[_peer.sessionToken]
	if session == nil {
		return true
	}

	accepted, message := byte(1), ""
	if operationError != nil {
		accepted = 0
		message = operationError.Error()
	}
	_peer.Send(TCPPacket(
		TCP_READY_RESULT, _requestID, []byte{accepted},
		TCPString(lobby.stateTCPLocked(session)), TCPString(message),
	))
	return true
}

// handleChatSendはチャット本文を検証して、保存と配信を依頼する。
func (_peer *tcpPeer) handleChatSend(_requestID uint32, _reader *tcpReader) bool {
	messageID := _reader.String()
	message := _reader.String()
	if !_reader.IsDone() {
		// チャット本文が正しく読み終わっていなければ配信しない。
		return false
	}
	if !ValidTCPText(message, TCP_MAX_CHAT) {
		// 不正UTF-8・制御文字・空白のみ・長さ超過は他プレイヤーへ配信しない。
		return false
	}

	_peer.server.SaveAndBroadcastChat(_peer, _requestID, messageID, message)
	return true
}

// handleBattleJoinResultはUDP戦闘サーバーへの接続結果を受け取り、ロビー側の状態へ反映する。
func (_peer *tcpPeer) handleBattleJoinResult(_opcode byte, _requestID uint32, _reader *tcpReader) bool {
	matchID := _reader.String()
	if !_reader.IsDone() {
		return false // 本文の形式が不正なので接続を切る。
	}

	isSuccess := _opcode == TCP_BATTLE_JOIN_SUCCEEDED
	_peer.server.lobby.transferTCP(_peer, _requestID, matchID, isSuccess)
	return true
}

// joinTCPは接続ごとに新しいセッションと表示用IDを登録し、初回状態と人数変更を通知する。
func (_lobby *Lobby) joinTCP(_peer *tcpPeer, _name string, _requestID uint32) error {
	// 接続用の秘密トークンと、戦闘参加用のトークンを別々に発行する。
	sessionToken, operationError := secret(32)
	if operationError != nil {
		// 資格情報を生成できない場合、半端なセッションを登録しない。
		return operationError
	}
	joinToken, operationError := secret(16)
	if operationError != nil {
		// 資格情報を生成できない場合、半端なセッションを登録しない。
		return operationError
	}
	_lobby.mu.Lock()
	defer _lobby.mu.Unlock()
	if _lobby.closed {
		// 秘密値の生成中に終了が始まった場合も、新しいセッションは登録しない。
		return ErrState
	}
	_lobby.next++
	playerID := strconv.FormatUint(_lobby.next, 10)
	session := &session{
		token:         sessionToken,
		member:        playerID,
		playerID:      playerID,
		name:          _name,
		join:          joinToken,
		state:         "idle",
		seen:          time.Now(),
		isTCP:         true,
		peer:          _peer,
		address:       _peer.address,
		addressSource: _peer.addressSource,
	}
	_lobby.sessions[sessionToken] = session
	_peer.sessionToken = sessionToken
	_peer.receivesQueueStatus = _requestID == tcpJoinWithQueueStatus
	_lobby.recordLocked("connect", session, "", "", nil)

	_lobby.markTCPChangedLocked(session)
	counts := _lobby.countsTCPLocked()
	_lobby.snapshotTCPLocked(session, _requestID, counts)
	delete(_lobby.tcpDirty, session)
	return nil
}

// TCPでは状態と説明文を別フィールドにする。既存HTTPの状態文字列仕様は維持する。
func (_lobby *Lobby) stateTCPLocked(_session *session) string {
	if _session.state == "idle" {
		return _session.state
	}
	if _session.state == "queued" {
		return _session.state
	}
	if _session.state == "preparing" {
		return _session.state
	}
	return _lobby.stateLocked(_session)
}

// markTCPChangedLocked は人数集計と即時通知に影響するTCPセッションを記録する。
func (l *Lobby) markTCPChangedLocked(s *session) {
	if s.isTCP {
		l.tcpDirty[s] = struct{}{}
	}
}

// countsTCPLocked は変更された参加者の前回の寄与を外し、現在の状態を集計する。
// 転送済み・切断済みは除き、同じロック内で何度参照しても二重加算しない。
func (l *Lobby) countsTCPLocked() tcpLobbyStatus {
	for s := range l.tcpDirty {
		visible := s.peer != nil && !s.isTransferred
		queued := visible && s.state == "queued"
		if s.countedPlayer != visible {
			if visible {
				l.tcpPopulation.players++
			} else {
				l.tcpPopulation.players--
			}
		}
		if s.countedReady {
			l.tcpPopulation.ready--
			l.tcpPopulation.byMode[s.countedMode]--
		}
		if queued {
			l.tcpPopulation.ready++
			l.tcpPopulation.byMode[s.mode]++
		}
		s.countedPlayer, s.countedReady, s.countedMode = visible, queued, s.mode
	}
	// 先頭交代は、同じ形式の待機人数が変わらない場合も配信判定に含める。
	for mode := range l.tcpModes {
		l.tcpPopulation.forceStartAt[mode] = l.botFillDeadlineLocked(byte(mode))
	}
	return l.tcpPopulation
}

func (l *Lobby) snapshotIdentityLocked(s *session, counts tcpLobbyStatus) lobbySnapshotIdentity {
	snapshot := lobbySnapshotIdentity{
		players: counts.players, ready: counts.readyFor(s), state: l.stateTCPLocked(s), detail: s.detail,
	}
	if s.peer.receivesQueueStatus {
		snapshot.byMode = counts.byMode
		if s.state == "queued" {
			snapshot.forceStartAt = counts.forceStartAt[s.mode]
		}
	}
	return snapshot
}

// snapshotTCPLockedは対象プレイヤーの身元・人数・状態・説明を1フレームにまとめる。要求への返答では受信した要求IDを引き継ぐ。
func (_lobby *Lobby) snapshotTCPLocked(_session *session, _requestID uint32, counts tcpLobbyStatus) {
	if _session.peer == nil {
		// 戦闘参加権だけ残っているセッションには通知先がない。
		return
	}

	snapshot := _lobby.snapshotIdentityLocked(_session, counts)
	// 要求への個別応答も含め、最後に送った状態を定期配信の比較元にする。
	_session.peer.lastSnapshot = snapshot
	if counts != _lobby.tcpPublished {
		_lobby.tcpCountsPending = true
	}

	var queueStatus []byte
	if _session.peer.receivesQueueStatus {
		var payload [(tcpMatchModeCount + 1) * 4]byte
		for mode, ready := range snapshot.byMode {
			binary.BigEndian.PutUint32(payload[mode*4:], ready)
		}
		remaining := tcpNoForceStart
		if !snapshot.forceStartAt.IsZero() {
			// 期限が来た時の0と、自動補充の対象外を区別する。
			until := time.Until(snapshot.forceStartAt)
			remaining = uint32(max(0, (until+time.Millisecond-1)/time.Millisecond))
		}
		binary.BigEndian.PutUint32(payload[tcpMatchModeCount*4:], remaining)
		queueStatus = payload[:]
	}
	_session.peer.Send(TCPPacket(
		TCP_SNAPSHOT, _requestID,
		TCPString(_session.playerID), TCPString(_session.name),
		TCPUint32(snapshot.players), TCPUint32(snapshot.ready),
		TCPString(snapshot.state), TCPString(snapshot.detail), queueStatus,
	))
}

// notifyTCPLockedは変更のあった状態だけを各接続へ通知し、新規割り当てと失敗理由も重複を抑えて送る。
func (_lobby *Lobby) notifyTCPLocked() {
	counts := _lobby.countsTCPLocked()
	now := time.Now()
	for session := range _lobby.tcpDirty {
		delete(_lobby.tcpDirty, session)
		peer := session.peer
		if peer == nil {
			continue
		}
		snapshot := _lobby.snapshotIdentityLocked(session, counts)
		if peer.shouldSendSnapshot(now, snapshot) {
			_lobby.snapshotTCPLocked(session, 0, counts)
		}
		// 同じ予約の戦闘接続を重複開始させないよう、MATCH_FOUNDは試合ごとに1回送る。
		if session.state == "assigned" {
			if session.match != "" {
				if !session.isTransferred {
					if peer.lastMatch != session.match {
						peer.lastMatch = session.match
						peer.Send(TCPPacket(TCP_MATCH_FOUND, 0, TCPString(snapshot.state)))
					}
				}
			}
		}
		if session.match == "" {
			peer.lastMatch = ""
		}
		if peer.lastError != session.detail {
			peer.lastError = session.detail
			if session.detail != "" {
				if session.state == "idle" {
					peer.Send(TCPPacket(TCP_ERROR, 0, TCPString(session.detail)))
				}
			}
		}
	}
}

// broadcastTCPCountsLocked は人数と強制開始期限の変化をまとめ、最大10Hzで最新値を配る。
// 本人の状態変更と予約通知は notifyTCPLocked が操作中に送信する。
func (l *Lobby) broadcastTCPCountsLocked(now time.Time) {
	counts := l.tcpPopulation
	if (!l.tcpCountsPending && counts == l.tcpPublished) || now.Before(l.nextPopulationBroadcast) {
		return
	}
	// 大規模時は人数表示だけの更新を最長1秒間隔にし、入室・Ready応答へ時間を残す。
	interval := time.Duration(min(1000, max(100, len(l.sessions)/20))) * time.Millisecond
	l.nextPopulationBroadcast = now.Add(interval)
	l.tcpPublished = counts
	l.tcpCountsPending = false
	for _, s := range l.sessions {
		if s.peer == nil {
			continue
		}
		if s.peer.lastSnapshot == l.snapshotIdentityLocked(s, counts) {
			continue
		}
		l.snapshotTCPLocked(s, 0, counts)
	}
}

// removeTCPQueuedLocked は対象を定数時間で取り除き、同じ形式の残りの順序を維持する。
func (l *Lobby) removeTCPQueuedLocked(token string) {
	if element := l.tcpQueue[token]; element != nil {
		waiter := element.Value.(tcpWaiter)
		l.tcpModes[waiter.session.mode].Remove(element)
		delete(l.tcpQueue, token)
	}
}

// dispatchTCPLockedは開始前のTCP試合を補充し、必要人数と空きワーカーが揃えば新規試合を準備する。
func (_lobby *Lobby) dispatchTCPLocked() {
	if _lobby.closed {
		// 終了処理中に新しい戦闘予約や非同期allocationを増やさない。
		return
	}
	availableMatches := make([]*match, 0, len(_lobby.matches))
	for _, match := range _lobby.matches {
		if !match.isTCP {
			// HTTP参加者の予約とTCPのReady待機列を混在させない。
			continue
		}
		availableMatches = append(availableMatches, match)
	}
	// 複数ワーカー構成でもmapの走査順で補充先を変えず、古い予約から空席を埋める。
	sort.Slice(availableMatches, func(_left int, _right int) bool {
		return availableMatches[_left].reservationSequence < availableMatches[_right].reservationSequence
	})
	for _, match := range availableMatches {
		_lobby.FillTCPMatchLocked(match)
		if match.botFill != nil {
			_lobby.startMatchBotsLocked(match)
		}
	}
	// 呼び出し元がLobby.muを保持するため、人数確認から必要人数の取り出しまで不可分。
	for _lobby.matchPolicyReadyLocked() && _lobby.networkPolicyReadyLocked() {
		if len(_lobby.matches)+_lobby.replaySaving >= _lobby.cfg.MaxMatches {
			// 稼働中の試合を使えない待機者は、次のワーカー解放を待つ。
			return
		}
		mode, threshold, capacity, available := _lobby.nextTCPModeLocked()
		if !available {
			return
		}
		matchID, operationError := secret(16)
		if operationError != nil {
			// 試合IDを生成できなければキューを動かさず、次回のdispatchへ残す。
			return
		}
		allocationContext, cancelAllocation := context.WithTimeout(_lobby.ctx, _lobby.cfg.PrepareTimeout)
		match := &match{mode: mode, capacity: capacity, id: matchID, members: map[string]*participant{}, cancel: cancelAllocation, isTCP: true}
		match.networkPolicy = _lobby.reservedNetworkPolicyLocked()
		_lobby.nextMatchSequence++
		match.reservationSequence = _lobby.nextMatchSequence
		_lobby.matches[matchID] = match
		forceStartAt := _lobby.botFillDeadlineLocked(mode)
		if !forceStartAt.IsZero() {
			match.botFill = &botReservation{due: forceStartAt}
		}
		for len(match.initial) < threshold {
			session := _lobby.popTCPModeLocked(mode)
			session.match = matchID
			session.state = "preparing"
			member := &participant{session: session, active: true, initial: true}
			match.members[session.member] = member
			match.initial = append(match.initial, member)
		}
		matchSpec := Spec{MapID: _lobby.mapForModeLocked(mode), MatchID: matchID, Initial: len(match.initial), Capacity: capacity, Wait: _lobby.cfg.Wait, Extension: _lobby.cfg.Extension, Load: _lobby.cfg.Load, Mode: mode}
		if match.botFill != nil {
			match.botFill.spec = matchSpec
		}
		// ワーカー解放時に3人以上待っていた場合も、初期基準はThreshold人のまま補充する。
		_lobby.FillTCPMatchLocked(match)
		// 予約は確定済み。重い既存Providerの準備処理は別goroutineで実行する。
		_lobby.wg.Add(1)
		go _lobby.allocate(allocationContext, match, matchSpec)
	}
}

// transferTCPは現在の試合に対するクライアントの移行結果を反映する。成功申告だけではワーカーのJOIN確認や期限管理を省略しない。
func (_lobby *Lobby) transferTCP(_peer *tcpPeer, _requestID uint32, _matchID string, _isSuccess bool) {
	_lobby.mu.Lock()
	defer _lobby.mu.Unlock()
	defer _lobby.notifyTCPLocked()
	session := _lobby.sessions[_peer.sessionToken]
	if session == nil {
		// セッションがなければ、試合や状態にアクセスしない。
		_peer.Send(TCPPacket(TCP_ERROR, _requestID, TCPString(ErrState.Error())))
		return
	}
	if session.match != _matchID {
		// 遅れて届いた旧試合の結果を、現在の予約へ適用しない。
		_peer.Send(TCPPacket(TCP_ERROR, _requestID, TCPString(ErrState.Error())))
		return
	}
	if _matchID == "" {
		// 両方空文字でも、有効な戦闘予約が一致したことにはならない。
		_peer.Send(TCPPacket(TCP_ERROR, _requestID, TCPString(ErrState.Error())))
		return
	}
	if session.state != "assigned" {
		if session.state != "playing" {
			// 接続先を通知する前の成功申告や、IDLEからの申告は受理しない。
			_peer.Send(TCPPacket(TCP_ERROR, _requestID, TCPString(ErrState.Error())))
			return
		}
	}
	_lobby.markTCPChangedLocked(session)
	if _isSuccess {
		// UDPのHandshakeAckが、戦闘サーバーからのJOIN通知より先に届く場合がある。
		// 参加権を維持してロビー人数から外すが、既存の参加期限は延長しない。
		// クライアントの成功申告だけでは、JOIN未確認の参加権を永久保持できない。
		session.isTransferred = true
		session.state = "playing"
	} else {
		// 失敗時は参加権を取り消してIDLEへ戻し、同じTCP接続から再Readyできるようにする。
		_lobby.detachLocked(session)
		session.isTransferred = false
		session.state = "idle"
		session.detail = "battle connection failed"
		_lobby.recordLocked("join_failed", session, _matchID, "", nil)
		_lobby.dispatchLocked()
	}

	_lobby.snapshotTCPLocked(session, _requestID, _lobby.countsTCPLocked())
}

// disconnectTCPはTCP切断者をロビーから外す。戦闘参加済み、または参加権発行後の通信断なら戦闘への移行を保護する。
func (_lobby *Lobby) disconnectTCP(_peer *tcpPeer, _isTransportLoss bool) {
	_lobby.mu.Lock()
	defer _lobby.mu.Unlock()
	defer _lobby.notifyTCPLocked()
	session := _lobby.sessions[_peer.sessionToken]
	if session == nil {
		// JOIN前の切断、またはすでに除去済みならLobby側で解放するものはない。
		return
	}

	// 参加権を一時保持する場合も、通知先とReady待機列からは直ちに外す。
	_lobby.markTCPChangedLocked(session)
	session.peer = nil
	_lobby.removeTCPQueuedLocked(session.token)

	if match := _lobby.matches[session.match]; match != nil {
		if participant := match.members[session.member]; participant != nil {
			// HandshakeAckと戦闘サーバーのJOIN通知は別経路なので、間にTCP切断が入る。
			// すでに参加権を発行したassignedだけは、成功申告がなくても一時維持する。
			// JOINが届かなければ元のAssignmentTimeoutで失効させるため、
			// queued/preparingの切断まで予約として残ることはない。
			isPendingHandoff := false
			if _isTransportLoss {
				if session.state == "assigned" {
					if participant.active {
						if !participant.assigned.IsZero() {
							isPendingHandoff = true
						}
					}
				}
			}

			if participant.connected {
				session.isTransferred = true
			} else if isPendingHandoff {
				session.isTransferred = true
			}
		}
	}

	if session.isTransferred {
		// 対戦へ引き継ぐためのTCP終了を、通常のロビー切断と区別する。
		_lobby.recordLocked("handoff", session, session.match, "", nil)
	} else {
		_lobby.recordLocked("disconnect", session, session.match, "", nil)
		// 戦闘への移行を保護する必要がない接続は、参加権とセッションを両方解放する。
		_lobby.detachLocked(session)
		delete(_lobby.sessions, session.token)
	}
	_lobby.dispatchLocked()
}
