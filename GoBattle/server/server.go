// UDP サーバーの初期化、受信ループと接続処理を担当するファイル。

// Package server は受信・入力・固定更新・状態送信を一つのループで所有する。
package server

import (
	"context"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"sort"
	"strings"
	"sync/atomic"
	"time"

	"hkframework/battle/protocol"
	"hkframework/battle/simulation"
)

// tickInterval は固定更新1Tickの長さ。
const tickInterval = time.Second / protocol.TicksPerSecond

// retransmitInterval は信頼配送の再送間隔。
const retransmitInterval = 100 * time.Millisecond

// connectionTimeout は受信が途絶えた接続を切断するまでの時間。
const connectionTimeout = 5 * time.Second

// session は接続中（確定前を含む）のクライアント1人分の状態。
type session struct {
	team                 byte
	damageDealt          uint32
	killerID             uint32
	spectatorTargetID    uint32
	deathTick            uint32
	quantized            *quantizedPeer           // 量子化スナップショット配信の接続別状態。
	combatEvents         *combatEventQueue        // 送信待ちの戦闘イベント。
	timing               reliableTiming           // 信頼配送の往復時間計測。
	id                   uint32                   // クライアントID。
	join                 protocol.Join            // 接続時に受け取った Join。
	name                 string                   // 割り当てた表示名（重複時は連番付き）。
	addresses            map[string]*net.UDPAddr  // 送信先候補のアドレス（文字列表現→アドレス）。接続確定前は複数あり得る。
	confirmed            bool                     // クライアントから応答があり送信先が確定したなら true。
	created              time.Time                // セッションを作成した時刻。
	lastReceive          time.Time                // 最後にパケットを受信した時刻（タイムアウト判定用）。
	lastReliableSend     time.Time                // 最後に信頼配送を送った時刻（再送間隔の判定用）。
	reliable             protocol.ReliableChannel // 信頼配送チャネル。
	state                protocol.PlayerState     // プレイヤー状態。
	motion               simulation.Motion        // 移動状態。
	pending              pendingInput             // 次の固定更新で適用する入力。
	lastReceivedSequence uint32                   // 受理した最大の入力連番。これ以下の入力は重複・遅延として捨てる。
	lastApplied          protocol.Command         // 最後に適用した入力。入力が欠けたTickの補完に使う。
	lastAppliedTick      uint32                   // 最後に新規入力を適用したTick。
	hasApplied           bool                     // 一度でも入力を適用したなら true。
	spawnEpoch           uint32                   // 復活するたびに増える番号（ラグ補償の履歴で復活前後を区別する）。
	nextFire             uint32                   // 次に射撃できるTick。
	reloadAt             uint32                   // リロードが完了するTick。
	respawnAt            uint32                   // 復活するTick。
	deliveryFailed       bool                     // 信頼配送の溢れなどで配送不能になったなら true。
	rewindWarnings       uint64                   // 巻き戻し量の警告を出した回数（ログの間引き用）。
	chatWindowStart      time.Time                // チャット回数制限の現在の時間枠の開始時刻。
	chatCount            int                      // 現在の時間枠内に送ったチャット数。
}

// Server は一つのバトル（試合）の状態をすべて所有する。受信・入力・固定更新・送信は Run の goroutine だけが行う。
type Server struct {
	processLoad atomic.Pointer[processLoad]
	activeMap
	preModeMap         activeMap
	batchWriter        func([]outboundDatagram) (int, error) // まとめて送信する関数（バッチ送信有効時のみ設定）。
	batchPending       []outboundDatagram                    // このTickで送信待ちのデータグラム。
	inDeliveryTick     bool                                  // 配信Tickの処理中なら true（この間だけバッチ送信へ回す）。
	delivery           DeliveryOptions                       // スナップショット配信方式の選択。
	interestGrid       interestGrid
	interest           interestLimits // 現在の試合の選択閾値。
	hasStartupInterest bool
	startupInterest    InterestOptions                 // 割当てに指定がない場合の起動値。
	activeInterest     InterestOptions                 // 管理画面に返す実際の選択条件。
	wireSlots          [protocol.MaxWireSlots]wireSlot // 通信上のスロットごとの定義と状態。
	slotByClient       map[uint32]byte                 // クライアントID→スロット番号。
	loadTestFirst20    bool                            // 負荷試験モード（スナップショットを一部だけに制限して100人を模擬する）なら true。
	metrics            *performanceMetrics             // 性能計測（無効時は nil）。
	traffic            *trafficRecorder
	replay             *replayRecording
	trafficSeen        map[string]trafficConfig
	mapCatalog         map[string]*Server      // ロビーから選べるマップID→そのマップで構築したサーバー（マップ・衝突情報の読み込み済みデータ）。
	rejectCleanupAt    time.Time               // rejectWindows の期限切れを次に掃除する時刻。
	rejectWindows      map[string]rejectWindow // 送信元ごとの拒否応答の回数制限枠。
	settings           Settings                // 起動時に確定した設定。
	networkRevision    uint32                  // ネットワーク設定の世代番号。設定変更ごとに増える。
	admin              *AdminEndpoint          // 管理用 HTTP エンドポイント（無効時は nil）。
	diagnostics        *log.Logger             // 診断ログの出力先。
	maxPlayers         int                     // 同時接続数の上限。
	autoStart          int                     // この人数が揃ったら自動で試合を開始する（0 なら無効）。
	sessions           map[uint32]*session     // 全セッション（接続確定前を含む）。クライアントID→セッション。
	players            map[uint32]*session     // 試合に参加中のプレイヤー。クライアントID→セッション。
	endpoints          map[string]uint32       // 送信元アドレス（文字列）→クライアントID。
	nextClientID       uint32                  // 次に割り当てるクライアントID。
	nextObjectID       uint32                  // 次に割り当てるオブジェクトID。
	nextSpawn          int                     // 次の入場者に使う出現地点の番号。
	nameOrdinals       map[string]uint32       // 要求された表示名→次に試す連番（同名参加者の「名前 1」付番用）。
	nextRespawn        int                     // 次の復活で最初に試す出現地点の番号。
	history            simulation.History      // ラグ補償用のプレイヤー位置履歴。
	nextShotID         uint32                  // 次に割り当てる射撃ID。
	ended              bool                    // 試合が終了したなら true。
	finalSent          bool                    // 最終スナップショットを信頼配送に積んだなら true。
	publicMaxRTT       time.Duration
	managed            bool          // ロビー管理下で動作しているなら true。
	admission          admission     // ロビー管理時の入場許可と試合進行の状態。
	control            <-chan string // ロビーからの制御コマンドを受け取るチャネル。
	controlOutput      io.Writer     // ロビーへの応答の書き込み先。
	controlError       error         // ロビーへの応答書き込みで起きたエラー。
	clockOrigin        time.Time     // 経過ミリ秒の起点時刻。
	resultAt           time.Time     // 試合結果の送信待ちを始めた時刻。
	tick               uint32        // 現在の固定更新Tick。
	started            bool          // 試合が開始済みなら true。
	startTick          uint32        // 試合を開始したTick。
	epoch              byte          // 試合の世代番号。試合開始やリセットで進み、古い入力・差分を拒否するのに使う。
	connection         *net.UDPConn  // 待ち受け中の UDP ソケット。Run 前は nil。
}

// New は起動時設定とマップから試合の所有データを作る。ここではまだ受信を始めない。
func New(world simulation.MapData, body simulation.PlayerBody, maxPlayers, autoStart int, settings Settings) (*Server, error) {
	return newServer(world, body, maxPlayers, autoStart, settings, false)
}

// NewLoadTest はシミュレーション計測専用。Snapshotを旧版は先頭20人、28は一パケットの予算で制限する。
// 通常のNewの上限・通信契約は変えず、呼出側が試験モードを明示した場合だけ使用する。
func NewLoadTest(world simulation.MapData, body simulation.PlayerBody, maxPlayers, autoStart int, settings Settings) (*Server, error) {
	return newServer(world, body, maxPlayers, autoStart, settings, true)
}

// MaxConnectedPlayers is independent of the per-packet snapshot limit.
const MaxConnectedPlayers = 100

// maxLoadTestPlayers は負荷試験モードで模擬できるプレイヤー数の上限。
const maxLoadTestPlayers = MaxConnectedPlayers

// newServer は New と NewLoadTest の共通処理。設定・体寸法・人数・マップを検証してサーバーを作る。
func newServer(world simulation.MapData, body simulation.PlayerBody, maxPlayers, autoStart int, settings Settings, loadTest bool) (*Server, error) {
	if err := settings.Validate(); err != nil {
		return nil, err
	}
	if !body.Valid() {
		return nil, fmt.Errorf("invalid player body")
	}
	if maxPlayers < 1 {
		return nil, fmt.Errorf("max players must be at least one")
	}
	// Connection capacity is separate from the bounded AOI snapshot packet size.
	if maxPlayers > MaxConnectedPlayers {
		return nil, fmt.Errorf("max players exceeds %d", MaxConnectedPlayers)
	}

	if autoStart < 0 {
		return nil, fmt.Errorf("auto-start cannot be negative")
	}
	// 到達できない開始人数を受け付けると試合が待機から進まなくなる。
	if autoStart > maxPlayers {
		return nil, fmt.Errorf("auto-start exceeds max players")
	}
	var spawns []simulation.MapObject
	for _, object := range world.Objects {
		if object.Type == simulation.PlayerSpawnObject {
			spawns = append(spawns, object)
		}
	}
	// 初回入場・復活で使う配置先がないので、接続を受ける前に止める。
	if len(spawns) == 0 {
		return nil, fmt.Errorf("map has no player spawn")
	}
	return &Server{publicMaxRTT: DefaultPublicMaxRTT, delivery: DeliveryOptions{AOI: true, Delta: true}, loadTestFirst20: loadTest, settings: settings, networkRevision: 1, diagnostics: log.New(os.Stderr, "GoBattle ", log.LstdFlags),
		interest: DefaultInterestOptions().limits(), startupInterest: DefaultInterestOptions(), activeInterest: DefaultInterestOptions(),
		activeMap:  activeMap{field: simulation.BuildField(world, body), mapData: world, fingerprint: world.Fingerprint(body), spawns: spawns},
		maxPlayers: maxPlayers, autoStart: autoStart, sessions: make(map[uint32]*session), players: make(map[uint32]*session), endpoints: make(map[string]uint32), nameOrdinals: make(map[string]uint32), clockOrigin: time.Now(),
		nextClientID: 2, nextObjectID: uint32(len(world.Objects)) + 1, nextShotID: 0x80000000}, nil
}

// 受信とゲーム状態を同じ goroutine が所有する。終了要求だけ context で受ける。
func (server *Server) Run(ctx context.Context, connection *net.UDPConn) (runErr error) {
	if server.loadTestFirst20 {
		if server.managed {
			return fmt.Errorf("load test cannot use lobby-managed mode")
		}
	}
	server.connection = connection
	if server.managed {
		loadCtx, stopLoad := context.WithCancel(ctx)
		defer stopLoad()
		go server.sampleProcessLoad(loadCtx)
	}
	defer func() { server.finishTraffic("worker_shutdown", time.Now()) }()
	if server.delivery.Batch {
		server.batchWriter = newBatchWriter(connection)
	}
	// 最初の警告がtick内でWindowsのLocal情報を解決しないよう、同じ日時書式を先に通す。
	prepareStarted := metricNow()
	_ = time.Now().Format("2006/01/02 15:04:05")
	prepareMS := milliseconds(metricSince(prepareStarted))
	firstLogStarted := metricNow()
	server.diagnostics.Printf("log time initialized")
	firstLogMS := milliseconds(metricSince(firstLogStarted))
	if server.metrics != nil {
		server.metrics.logPreparationMS = prepareMS
		server.metrics.firstLogMS = firstLogMS
		server.metrics.start(metricNow())
		defer func() {
			reportErr := server.metrics.finish(metricNow(), len(server.sessions))
			if runErr == nil {
				runErr = reportErr
			}
		}()
	}
	nextTick := time.Now().Add(tickInterval)
	// Standard UDP datagrams fit in this fixed buffer, including oversized game
	// packets. Account their full socket payload before DecodePacket rejects them.
	// The game protocol limit remains unchanged; IPv6 jumbograms are not supported.
	buffer := make([]byte, 65536)
	for {
		// ロビーへ結果を返せないまま試合を進めず、所有者へ失敗を返す。
		if server.controlError != nil {
			return server.controlError
		}
		if server.managed {
			// 管理コマンドが続いても UDP と固定更新を飢餓状態にしないよう、一巡の処理数を区切る。
			for count := 0; count < 16; count++ {
				select {
				// 標準入力から来た管理要求を、このゲーム状態の所有 goroutine で適用する。
				case line, open := <-server.control:
					// ロビー側の入力が閉じたら管理者不在で動き続けず終了する。
					if !open {
						return nil
					}
					// 所有者からの通常終了要求。失敗として再起動を促すエラーにはしない。
					if line == "quit" {
						return nil
					}
					server.handleControl(line)
				// 今キューにある要求だけを処理する。ここで次の管理入力を待つと Tick が止まる。
				default:
					count = 16
				}
			}
		}
		// Ctrl+C や試験期限は正常な終了として扱い、次の受信へ入らない。
		if ctx.Err() != nil {
			return nil
		}
		// 受信がなくても次の Tick で必ず起きる。受信量に固定更新の進行を依存させない。
		if err := connection.SetReadDeadline(nextTick); err != nil {
			return err
		}
		size, address, err := connection.ReadFromUDP(buffer)
		now := time.Now()
		if err == nil {
			server.recordTraffic(buffer[:size], address, false, size, nil, now)
			var receiveStarted time.Time
			if server.metrics != nil {
				receiveStarted = metricNow()
			}
			packet, decodeError := protocol.DecodePacket(buffer[:size])
			// 壊れた UDP 一つで試合を止めない。形式が正しいものだけ receive へ渡す。
			if decodeError == nil {
				if err = server.receive(address, packet, now); err != nil {
					return err
				}
			}
			if server.metrics != nil {
				server.metrics.detail.received(receiveStarted)
			}
		} else {
			failure, ok := err.(net.Error)
			if !ok {
				return err
			}
			// 期限切れだけは Tick 更新の合図。それ以外のソケット異常は処理を続けられない。
			if !failure.Timeout() {
				return err
			}
		}
		// 遅れた分も固定幅で進める。dt を一度に大きくして移動・射撃間隔を変えない。
		for !now.Before(nextTick) {
			if ctx.Err() != nil {
				return nil
			}
			if server.metrics != nil {
				server.metrics.detail.lateness = metricSince(nextTick)
			}
			if err = server.fixedUpdate(now); err != nil {
				return err
			}
			if server.metrics != nil {
				// GC・ヒープの採取は fixedUpdate の計時外で行う。採取自体の負荷は試験条件に含む。
				server.metrics.sampleRuntime(metricNow(), len(server.sessions), false)
			}
			nextTick = nextTick.Add(tickInterval)
		}
	}
}

// send は接続ごとの ACK を付け、確認前なら候補アドレス全てへ同じ本文を送る。
func (server *Server) send(peer *session, kind protocol.PacketType, payload []byte) error {
	data, err := protocol.EncodePacket(protocol.Packet{Type: kind, Ack: peer.reliable.Ack(), Payload: payload})
	if err != nil {
		return err
	}
	for _, address := range peer.addresses {
		packet := outboundDatagram{id: peer.id, kind: kind, data: data, address: address}
		if server.canBatch(kind) {
			server.batchPending = append(server.batchPending, packet)
			if len(server.batchPending) == maxBatchDatagrams {
				if err = server.flushDatagrams(); err != nil {
					return err
				}
			}
			continue
		}
		if err = server.writeDatagram(packet); err != nil {
			return err
		}
	}
	return nil
}

// flush は ACK 待ちの通知をひとまとめに送る。送信成功は受領確認ではないため履歴は残す。
func (server *Server) flush(peer *session, now time.Time) error {
	if server.metrics != nil {
		if peer.reliable.PendingCount() > server.metrics.reliablePendingPeak {
			server.metrics.reliablePendingPeak = peer.reliable.PendingCount()
		}
	}
	data, err := peer.reliable.BundleLimit(protocol.MaxEventDatagram - protocol.HeaderSize)

	if err != nil {
		return err
	}
	// 送るべき ACK 待ち通知がない。空の Reliable 本文は形式上不正なので送らない。
	if len(data) == 0 {
		return nil
	}
	if err = server.send(peer, protocol.Reliable, data); err != nil {
		return err
	}
	peer.lastReliableSend = now
	peer.timing.sentBundle(data, now)
	return nil
}

// decodeJoinRequest は入場要求の本文を検査し、使える Join を返す。
// 長さ・版・名前の不正は外部からの要求なので、エラーにせず false で無視させる。
func decodeJoinRequest(payload []byte, version uint16) (protocol.Join, bool) {
	join, err := protocol.DecodeJoin(payload)
	if err != nil {
		return protocol.Join{}, false // Handshake 本文の形式が不正。
	}
	// 同じ番号でも本文の解釈が異なる版を、ゲーム処理へ混ぜない。
	if join.Version != version {
		return protocol.Join{}, false
	}
	join.Name = strings.Trim(join.Name, " \t\r\n\v\f")
	if join.Name == "" {
		return protocol.Join{}, false // 名前が空白だけ。
	}
	return join, true
}

// canReuseSession は同じ送信元からの再 Handshake を既存接続として扱ってよいかを返す。
func canReuseSession(peer *session, join protocol.Join) bool {
	// 同じ送信元から別の身元を名乗って既存接続を乗っ取る要求は捨てる。
	if peer.join.UserID != join.UserID {
		return false
	}
	// 既存接続のゲスト区分を再 Handshake で変更しない。
	if peer.join.Guest != join.Guest {
		return false
	}
	// 再送が破綻した接続へ送ると flush が失敗し、試合全体が止まる。切り離しを待つ。
	if peer.deliveryFailed {
		return false
	}
	return true
}

// findPendingSession は同じ接続試行の再送を探し、送信先候補を束ねる相手を返す。
// 戻り値の bool が false なら要求を拒否する。true で session が nil なら該当なしで、新規作成へ進む。
func (server *Server) findPendingSession(join protocol.Join, now time.Time) (*session, bool) {
	for _, candidate := range server.sessions {
		if candidate.join.UserID != join.UserID {
			continue
		}
		if candidate.join.Nonce != join.Nonce {
			continue
		}
		// 通信相手が確定した接続には別アドレスを追加しない。再送による候補統合は確定前だけ。
		if candidate.confirmed {
			return nil, false
		}
		// 一つの接続試行で送信先候補を無制限に増やさない。
		if len(candidate.addresses) >= 8 {
			return nil, false
		}
		// 期限切れの試行を再送で延命せず、新しい接続手続きに任せる。
		if now.Sub(candidate.created) >= connectionTimeout {
			return nil, false
		}
		// 再送が破綻した候補へ送ると flush が失敗する。切り離しを待つ。
		if candidate.deliveryFailed {
			return nil, false
		}
		return candidate, true
	}
	return nil, true
}

// initializePlayerState は新しい接続のプレイヤー状態を作る。
// 再入場なら位置・HP・戦績・待ち時間を引き継ぎ、初めてなら配置点から始める。
func (server *Server) initializePlayerState(peer *session) {
	retained := server.players[peer.id]
	if retained != nil {
		// 再入場は接続状態だけ新しくし、位置・HP・戦績・待ち時間を保持する。
		peer.state = retained.state
		peer.team = retained.team
		peer.deathTick = retained.deathTick
		peer.damageDealt = retained.damageDealt
		peer.killerID = retained.killerID
		peer.spectatorTargetID = retained.spectatorTargetID
		peer.state.LastProcessedSequence = 0
		peer.motion = retained.motion
		peer.lastApplied = protocol.Command{ClientID: peer.id, Yaw: peer.state.Yaw, Pitch: peer.state.Pitch}
		peer.spawnEpoch = retained.spawnEpoch
		peer.nextFire = retained.nextFire
		peer.reloadAt = retained.reloadAt
		peer.respawnAt = retained.respawnAt
		return
	}

	peer.state = protocol.PlayerState{ClientID: peer.id, ObjectID: server.nextObjectID, HP: 100, Ammo: 30}
	server.nextObjectID++
	spawn := server.spawns[server.nextSpawn%len(server.spawns)]
	server.nextSpawn++
	peer.motion.Position = spawn.Position
	peer.state.Position = spawn.Position
	peer.state.Yaw = spawn.RotationDegrees[1]
	peer.lastApplied = protocol.Command{ClientID: peer.id, Yaw: peer.state.Yaw}
}

// createSession は新しい接続を登録する。拒否する場合は (nil, nil)、サーバー自身の失敗だけ error を返す。
func (server *Server) createSession(join protocol.Join, admitted *member, now time.Time) (*session, error) {
	if len(server.sessions) >= server.maxPlayers {
		return nil, nil
	}

	id := server.nextClientID
	if admitted != nil {
		if admitted.clientID != 0 {
			id = admitted.clientID
		}
	}
	// 保持中の clientID に別の接続がある。二重所有で入力や状態が混ざるのを防ぐ。
	if server.sessions[id] != nil {
		return nil, nil
	}
	// Standalone は既存 C++ と同じ自己申告 ID。Lobby 認証との混同を避ける。
	name, ok := server.assignName(join.Name)
	if !ok {
		return nil, nil
	}

	peer := &session{id: id, join: join, name: name, addresses: make(map[string]*net.UDPAddr), created: now, spawnEpoch: 1}
	if id == server.nextClientID {
		server.nextClientID++
	}
	server.initializePlayerState(peer)
	server.sessions[peer.id] = peer
	server.players[peer.id] = peer
	server.metricEvent("join_created", peer.id)

	if admitted != nil {
		server.admission.joined(admitted, peer.id, server.milliseconds(now))
		server.emit("JOIN", server.admission.matchID, admitted.id, peer.id)
	}

	// New で検証済みの設定を Reliable に積む。ACK が来るまで再送し、クライアントにも反映させる。
	settings, _ := protocol.EncodeSettings(server.networkSettings())
	if err := peer.reliable.Queue(protocol.RuntimeSettings, settings); err != nil {
		return nil, err
	}
	return peer, nil
}

// handshake は入場要求を検査し、未確定接続を作るか再利用する。
// 不正な外部要求は nil で無視し、サーバー自身の送信・生成エラーだけを呼出元へ返す。
func (server *Server) handshake(address *net.UDPAddr, payload []byte, now time.Time) error {
	if len(payload) >= 2 {
		if binary.BigEndian.Uint16(payload) != server.protocolVersion() {
			return server.rejectVersion(address, payload, now)
		}
	}
	join, isValid := decodeJoinRequest(payload, server.protocolVersion())
	if !isValid {
		return nil
	}

	var admitted *member
	if server.managed {
		admitted = server.admission.authorize(hex.EncodeToString(join.UserID[:]))
		// 管理モードでは自己申告 ID では入場できない。ロビーが登録したチケットとの一致が必要。
		if admitted == nil {
			return nil
		}
	}

	// 初参加者の品質を確定してから、席・入力・ロビーへのJOIN通知を一緒に公開する。
	if admitted != nil && !admitted.joined && server.publicMaxRTT > 0 {
		return server.probeAdmission(address, join, now)
	}
	return server.completeHandshake(address, join, admitted, now)
}

func (server *Server) completeHandshake(address *net.UDPAddr, join protocol.Join, admitted *member, now time.Time) error {
	key := address.String()
	peer := server.sessions[server.endpoints[key]]
	if peer != nil {
		if !canReuseSession(peer, join) {
			return nil
		}
	} else {
		var isAllowed bool
		peer, isAllowed = server.findPendingSession(join, now)
		if !isAllowed {
			return nil
		}
		if peer == nil {
			var err error
			peer, err = server.createSession(join, admitted, now)
			if err != nil {
				return err
			}
			if peer == nil {
				return nil
			}
		}
		peer.addresses[key] = address
		server.endpoints[key] = peer.id
	}

	peer.lastReceive = now
	if err := server.ensureDeltaPeer(peer); err != nil {
		return err
	}
	ack, err := protocol.EncodeJoinAck(protocol.JoinAck{ClientID: peer.id, ServerTick: server.tick, Name: peer.name, MapFingerprint: server.fingerprint})
	if err != nil {
		return err
	}

	ack, err = protocol.AppendDeltaJoinAck(ack, peer.quantized.delta.StreamID)
	if err != nil {
		return err
	}

	if err = server.send(peer, protocol.HandshakeAck, ack); err != nil {
		return err
	}
	return server.flush(peer, now)
}

// receive は UDP の接続元を引いてから本文を配送する。本文の ClientID だけで接続相手を選ばない。
func (server *Server) receive(address *net.UDPAddr, packet protocol.Packet, now time.Time) error {
	if packet.Type == protocol.Pong {
		return server.receiveAdmissionPong(address, packet.Payload, now)
	}
	if packet.Type == protocol.Handshake {
		return server.handshake(address, packet.Payload, now)
	}
	peer := server.sessions[server.endpoints[address.String()]]
	// Handshake で登録していない送信元からは ACK もゲーム入力も採用しない。
	if peer == nil {
		return nil
	}
	// 再送が破綻した接続は次の固定更新で切り離す。それまでの受信は処理しない。
	if peer.deliveryFailed {
		return nil
	}
	if peer.timing.acknowledge(packet.Ack, now) {
		peer.reliable.OnAck(packet.Ack)
	}
	// ACK の処理は直前に済んでいる。本文のない確認パケットへ確認を返し続けない。
	if packet.Type == protocol.ReliableAck {
		return nil
	}
	if packet.Type == protocol.Reliable {
		entries, err := peer.reliable.Receive(packet.Payload)
		// 不正な束を部分適用しない。受信済み番号も進めず、正しい再送を待つ。
		if err != nil {
			return nil
		}
		for _, entry := range entries {
			if err = server.message(peer, address, entry.Type, entry.Payload, now); err != nil {
				return err
			}
		}
		return server.send(peer, protocol.ReliableAck, nil)
	}
	return server.message(peer, address, packet.Type, packet.Payload, now)
}

// confirm は最初の有効な本文で使用アドレスを確定し、他の接続候補への送信を止める。
func (server *Server) confirm(peer *session, address *net.UDPAddr, now time.Time) {
	peer.lastReceive = now
	// 確認済みなら lastReceive の更新だけでよい。候補アドレスの削除を繰り返さない。
	if peer.confirmed {
		return
	}
	peer.confirmed = true
	server.metricEvent("confirmed", peer.id)
	for key := range peer.addresses {
		if key != address.String() {
			delete(server.endpoints, key)
			delete(peer.addresses, key)
		}
	}
}

// message はクライアントから許可する種類だけを処理する。サーバー通知の逆送などは末尾で無視する。
func (server *Server) message(peer *session, address *net.UDPAddr, kind protocol.PacketType, payload []byte, now time.Time) error {
	switch kind {
	// チャットは本文だけを検査し、発言者 ID は接続から付け直してなりすましを防ぐ。
	case protocol.Chat:
		data, err := protocol.AuthoritativeChat(payload, peer.id)
		if err != nil {
			return nil
		}
		server.confirm(peer, address, now)
		// 連投は配信しない。他の参加者の再送キューを溢れさせて切断させないため。
		if !peer.allowChat(now) {
			return nil
		}
		server.emitActivity("CHAT", peer.id, 0, data[6:])
		return server.broadcast(protocol.Chat, data, true)
	// 相手の計測用時刻をそのまま返す。別 PC の時計同士を直接引き算しない。
	case protocol.Ping:
		timestamp, err := protocol.DecodePing(payload)
		if err != nil {
			return nil
		}
		server.confirm(peer, address, now)
		return server.send(peer, protocol.Pong, protocol.EncodePong(timestamp, server.tick))
	// 入力はここでキューへ集約し、移動・攻撃の確定は次の固定更新に任せる。
	case protocol.PlayerCommand:
		var commands []protocol.Command
		var err error
		var snapshotAck protocol.SnapshotAck
		if server.delivery.Delta {
			commands, snapshotAck, err = protocol.DecodeDeltaCommands(payload, peer.id)
		} else {
			commands, err = protocol.DecodeCommands(payload, peer.id)
		}
		if err != nil {
			return nil
		}
		server.confirm(peer, address, now)
		if server.delivery.Delta {
			server.acknowledgeSnapshots(peer, snapshotAck)
		}
		var aggregationStarted time.Time
		if server.metrics != nil {
			aggregationStarted = metricNow()
		}
		for _, command := range commands {
			// UDP の重複・古い再送を捨て、同じ押下を再度実行しない。
			if command.Sequence <= peer.lastReceivedSequence {
				continue
			}
			// 待機中・前の試合に送られた入力を新しい試合へ持ち越さない。
			if command.InputEpoch != server.epoch {
				continue
			}
			peer.lastReceivedSequence = command.Sequence
			peer.pending.accumulate(command)
		}
		if server.metrics != nil {
			server.metrics.detail.receiveAggregationMS += milliseconds(metricSince(aggregationStarted))
		}
	case protocol.EntityDefinitions:
		// 新形式を要求した接続にだけ返す。旧クライアントや別ストリームには従来形式を保つ。
		if len(payload) == 9 && payload[0] == protocol.CurrentAnchorFormat && peer.quantized != nil && !peer.quantized.currentAnchorEnabled && peer.quantized.delta != nil &&
			binary.BigEndian.Uint64(payload[1:]) == peer.quantized.delta.StreamID {
			peer.quantized.currentAnchorEnabled = true
			peer.quantized.upgradeAnchors = true
		}
	case protocol.PlayerIdentity:
		// 対応クライアントの明示要求と現接続のstreamが一致したときだけ追加配信します。
		if len(payload) == 9 && payload[0] == 1 && peer.quantized != nil && peer.quantized.delta != nil &&
			binary.BigEndian.Uint64(payload[1:]) == peer.quantized.delta.StreamID {
			peer.quantized.identitiesEnabled = true
		}
	case protocol.SnapshotBaselineRequest:
		if len(payload) != 1 || payload[0] != 1 {
			return nil
		}
		if peer.quantized == nil {
			return nil
		}
		if server.metrics != nil {
			server.metrics.baselineRequests++
		}
		if now.Sub(peer.quantized.lastRequest) < time.Second {
			return nil
		}
		peer.quantized.lastRequest = now
		// 既に定義ページが飛行中なら重複追加しない。全基準を失った場合も一回で復旧する。
		for index, generation := range peer.quantized.sent {
			if generation != 0 {
				if peer.reliable.HasPending(peer.quantized.pending[index]) {
					if server.metrics != nil {
						server.metrics.baselineDeferred++
					}
					return nil
				}
			}
		}
		peer.quantized.sent = [protocol.MaxWireSlots]uint32{}
		peer.quantized.ready = [protocol.MaxWireSlots]uint32{}
		peer.quantized.hasMeta = [protocol.MaxWireSlots]bool{}
		peer.quantized.identities = [protocol.MaxWireSlots]protocol.PlayerIdentityRecord{}
	// 理由コードまで正しい切断通知だけを採用し、壊れた本文で接続を消さない。
	case protocol.Disconnect:
		if len(payload) != 1 {
			return nil
		}
		if payload[0] < 1 {
			return nil
		}
		if payload[0] > 5 {
			return nil
		}
		// CLIENT_SHUTDOWN は通常の退出操作。無応答や配送失敗からは本人の退出意思を推定しない。
		if payload[0] == 1 {
			server.forfeitRoyale(peer)
		}
		server.remove(peer)
	}
	return nil
}

// remove は接続を外す。管理中の進行中試合だけは再入場に備えてプレイヤー状態と履歴を残す。
func (server *Server) remove(peer *session) {
	// 管理モードで状態を保持する場合も、切断接続の未送信イベントは持ち越さない。
	peer.combatEvents = nil
	if peer.quantized != nil {
		if peer.quantized.delta != nil {
			peer.quantized.delta = nil
			if server.metrics != nil {
				server.metrics.delta.CurrentConnections--
			}
		}
	}
	if server.metrics != nil {
		// 接続単位の観測値を解放し、再接続でClientIDが増えても計測用Mapを増やし続けない。
		delete(server.metrics.interestUnique, peer.id)
	}
	server.metricEvent("remove", peer.id)
	for key := range peer.addresses {
		delete(server.endpoints, key)
	}
	delete(server.sessions, peer.id)
	if server.managed {
		if m := server.admission.findClient(peer.id); m != nil {
			if m.connected {
				server.admission.left(m)
				server.emit("LEFT", server.admission.matchID, m.id)
			}
		}
	}
	preserve := false
	if server.managed {
		if server.admission.started {
			if !server.admission.finished {
				preserve = true
			}
		}
	}
	// 再入場を認める進行中試合以外では、古いプレイヤーや命中履歴を次の参加に残さない。
	if !preserve {
		delete(server.players, peer.id)
		server.history.Forget(peer.id)
	}
	for _, remaining := range server.sessions {
		// 同名参加者が残る間は採番を維持する。早く戻すと表示名を再利用して紛らわしくなる。
		if remaining.join.Name == peer.join.Name {
			return
		}
	}
	delete(server.nameOrdinals, peer.join.Name)
}

// removeStaleSessions は切り離すべき接続を外し、残った接続の再送を行って ID 順の一覧を返す。
func (server *Server) removeStaleSessions(now time.Time) ([]uint32, error) {
	ids := make([]uint32, 0, len(server.sessions))
	for id, peer := range server.sessions {
		// 重要通知の再送キューが破綻した相手は切り離し、この Tick の移動対象に含めない。
		if peer.deliveryFailed {
			server.metricEvent("delivery_failed", peer.id)
			server.remove(peer)
			continue
		}
		if now.Sub(peer.lastReceive) >= connectionTimeout {
			server.metricEvent("timeout", peer.id)
			server.remove(peer)
			continue
		}
		if now.Sub(peer.lastReliableSend) >= retransmitInterval {
			if err := server.flush(peer, now); err != nil {
				return nil, err
			}
		}
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids, nil
}

// applyInputs は接続中の入力を確定し、通信断中のBR生存者には入力なしで重力と衝突だけを適用する。
func (server *Server) applyInputs(ids []uint32) map[uint32]protocol.Command {
	commands := make(map[uint32]protocol.Command, len(server.sessions))
	for _, id := range ids {
		peer := server.sessions[id]
		if peer == nil {
			body := server.players[id]
			if server.liveRoyaleBody(body) {
				body.motion.Apply(protocol.Command{Yaw: body.state.Yaw, Pitch: body.state.Pitch}, float32(1)/60, server.field)
				body.state.Position = body.motion.Position
				body.state.VerticalVelocity = body.motion.VerticalVelocity
				body.state.Grounded = body.motion.Grounded
				body.state.CrouchStep = body.motion.CrouchStep
				body.state.Crouching, body.state.Sprinting = body.motion.Crouching, body.motion.Sprinting
				body.state.Aiming = false
			}
			continue
		}
		// 死亡中の入力と補完元を消す。復活直後に以前の移動・押下を再生しない。
		if peer.state.LifeState != 0 {
			peer.pending = pendingInput{}
			peer.lastApplied = protocol.Command{}
			peer.hasApplied = false
			continue
		}
		hasNewCommand := peer.pending.hasCommand
		var inputStarted time.Time
		if server.metrics != nil {
			inputStarted = metricNow()
		}
		command := peer.command(server.tick)
		if hasNewCommand {
			server.validateViewDelay(peer, command)
		}
		commands[id] = command
		if server.metrics != nil {
			server.metrics.detail.current.InputMS += milliseconds(metricSince(inputStarted))
		}
		// 入力の保持元は変更せず、表示と移動に使う今回のADSだけを抑止する。
		manualReload := command.Buttons&protocol.ButtonReload != 0 && peer.state.Ammo < magazineSize
		autoReload := command.Buttons&protocol.ButtonFire != 0 && peer.state.Ammo == 0
		if peer.state.Reloading || (server.started && !server.ended && (manualReload || autoReload)) {
			command.Buttons &^= protocol.ButtonAim
		}
		peer.motion.Apply(command, float32(1)/60, server.field)
		peer.state.Position = peer.motion.Position
		peer.state.VerticalVelocity = peer.motion.VerticalVelocity
		peer.state.Grounded = peer.motion.Grounded
		peer.state.CrouchStep = peer.motion.CrouchStep
		peer.state.Crouching, peer.state.Sprinting = peer.motion.Crouching, peer.motion.Sprinting
		peer.state.Yaw = command.Yaw
		peer.state.Pitch = command.Pitch
		peer.state.Aiming = !peer.motion.Sprinting && command.Buttons&protocol.ButtonAim != 0
		server.metricSimulation(peer, hasNewCommand)
	}
	return commands
}

// sortedPlayerIDs は再入場用に保持中の人も含めた、全プレイヤーの ID を昇順で返す。
func (server *Server) sortedPlayerIDs() []uint32 {
	allIDs := make([]uint32, 0, len(server.players))
	for id := range server.players {
		allIDs = append(allIDs, id)
	}
	sort.Slice(allIDs, func(i, j int) bool { return allIDs[i] < allIDs[j] })
	return allIDs
}

// shouldBroadcastSnapshot はこの Tick で Snapshot を配信するかを返す。
func (server *Server) shouldBroadcastSnapshot() bool {
	// 最終状態は一度 Reliable に積めば再送層が保持する。同じ結果を毎 Tick 積み直さない。
	if server.finalSent {
		return false
	}
	// 終了時は間引きの待ちを飛ばす。
	if server.ended {
		return true
	}
	// 移動・判定は毎 Tick 済ませたうえで配信だけ間引く。
	if server.delivery.Stagger {
		return true
	}
	return server.tick%server.settings.SnapshotIntervalTicks == 0
}

// fixedUpdate は 1/60 秒分の正式状態を進める唯一の入口。
// 入力集約→全員の移動→判定用履歴→射撃→試合規則→配信用履歴の順序を維持する。
func (server *Server) fixedUpdate(now time.Time) (updateErr error) {
	if server.metrics != nil {
		started := metricNow()
		server.metrics.detail.beginTick(started, server.tick, len(server.sessions))
		defer func() { server.metrics.detail.endTick(metricNow(), server.metrics) }()
	}
	// 送信はこの更新内で完了させる。計測のendTickより先にdeferを実行する。
	if server.batchWriter != nil {
		server.inDeliveryTick = true
		defer func() {
			err := server.flushDatagrams()
			server.inDeliveryTick = false
			if updateErr == nil {
				updateErr = err
			}
		}()
	}
	// 管理スレッドは要求を渡すだけ。状態の読取りも変更も、この更新境界で直列化する。
	server.expireTraffic(now)
	server.processAdmin()
	ids, err := server.removeStaleSessions(now)
	if err != nil {
		return err
	}
	server.updateLobby(now)
	if !server.started {
		if server.autoStart > 0 {
			if len(ids) >= server.autoStart {
				server.startMatch()
			}
		}
	}

	server.metricStage("input_and_movement")
	allIDs := server.sortedPlayerIDs()
	commands := server.applyInputs(allIDs)
	server.metricStage("update")
	// 射撃は全員の移動後の同じ Tick を参照する。ループ順で相手だけ前 Tick にならない。
	server.recordHistory(allIDs)
	if err = server.ensureWireSlots(); err != nil {
		return err
	}
	if err = server.updateShooting(allIDs, commands); err != nil {
		return err
	}
	// 死亡・復活を反映した履歴で同じ Tick を上書きし、次 Tick の判定へ古い生存状態を残さない。
	server.updateRules(allIDs)
	server.recordHistory(allIDs)

	if err = server.ensureWireSlots(); err != nil {
		return err
	}
	server.tick++
	server.captureReplay(server.ended)
	if server.ended {
		server.finishReplay()
	}
	if server.admission.mode != 0 && server.started && !server.finalSent && (server.tick%30 == 0 || server.tick-server.startTick == 1 || server.ended) {
		if err := server.sendModeStatus(ids, allIDs); err != nil {
			return err
		}
	}
	if !server.shouldBroadcastSnapshot() {
		if server.ended {
			if err = server.flushFinalSnapshots(ids, now); err != nil {
				return err
			}
		}
		return server.flushCombatEvents()
	}
	return server.sendQuantizedSnapshots(ids, now)

	// Snapshot の Tick は今確定した状態。以降の時計は次 Tick へ進む既存 C++ の順序に合わせる。

}
