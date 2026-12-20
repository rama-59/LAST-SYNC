// バトルサーバーの管理 HTTP API と操作受付を担当するファイル。

package server

import (
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"hkframework/battle/protocol"
)

// AdminEndpoint はHTTP受付を所有する。ゲームの値はrequests経由でのみ読み書きする。
// tokenは起動時の環境変数から受け取り、ファイルやログへ保存しない。
type AdminEndpoint struct {
	listener  net.Listener      // 管理用 HTTP の待受けソケット。
	http      *http.Server      // 管理用 HTTP サーバー。
	instance  string            // このワーカーのインスタンスID。要求の宛先確認に使う。
	token     string            // 管理要求の認証トークン。
	requests  chan adminCommand // HTTP ハンドラーからゲームループへ渡す管理要求のキュー。
	slots     chan struct{}     // 同時に処理中の HTTP 要求数を制限するセマフォ。
	rateMu    sync.Mutex        // rateStart・rateCount を保護する。
	rateStart time.Time         // 要求回数制限の現在の1秒枠の開始時刻。
	rateCount int               // 現在の1秒枠で受けた要求数。
	// 以下はfixedUpdateのgoroutineだけが所有する。
	revision    uint64
	appliedTick uint32                 // 最後に設定変更を適用したTick。
	results     map[string]adminRecord // 要求ID→処理結果。同じIDの再送に同じ結果を返す（最大128件）。
	order       []string               // results に入れた要求IDの古い順。上限超過時に先頭から捨てる。
}

// adminState は管理 API が返すワーカーの現在状態。
type adminState struct {
	ProcessLoad      *processLoad    `json:"process_load,omitempty"`
	AOI              InterestOptions `json:"aoi"`               // この試合でワーカーが採用した選択条件。
	InstanceID       string          `json:"instance_id"`       // ワーカーのインスタンスID。
	Revision         uint64          `json:"revision"`          // 設定変更の世代番号（楽観ロック用）。
	NetworkRevision  uint32          `json:"network_revision"`  // クライアントへ通知したネットワーク設定の世代番号。
	AppliedTick      uint32          `json:"applied_tick"`      // 最後に設定変更を適用したTick。
	Settings         Settings        `json:"settings"`          // 現在の設定。
	ConnectedClients int             `json:"connected_clients"` // 接続中のクライアント数。
	Mode             string          `json:"mode"`              // 動作モード（standalone または lobby-managed）。
	UDP              string          `json:"udp"`               // UDP の待受けアドレス。
	MapFingerprint   string          `json:"map_fingerprint"`   // マップの指紋（16進）。
}

// adminChange は管理 API の設定変更要求。
type adminChange struct {
	RequestID        string          `json:"request_id"`        // 要求ID（再送の重複適用を防ぐ）。
	InstanceID       string          `json:"instance_id"`       // 宛先ワーカーのインスタンスID。
	ExpectedRevision uint64          `json:"expected_revision"` // 変更前に期待する設定の世代番号。一致しなければ拒否する。
	Settings         json.RawMessage `json:"settings"`          // 変更後の設定（JSON のまま受け取り、適用時に検証する）。
}

// adminReply は管理 API の応答本文。
type adminReply struct {
	Status    string         `json:"status,omitempty"`     // 処理結果。
	RequestID string         `json:"request_id,omitempty"` // 対応する要求ID。
	Error     string         `json:"error,omitempty"`      // 失敗時のエラーメッセージ。
	State     *adminState    `json:"state,omitempty"`      // 現在の状態（返す場合のみ）。
	Traffic   *trafficRecord `json:"traffic,omitempty"`
}

// adminResult はゲームループが HTTP ハンドラーへ返す処理結果。
type adminResult struct {
	code     int                  // HTTP ステータスコード。
	reply    adminReply           // 応答本文。
	monitor  *clientMonitor       // clients 操作の応答（接続中クライアントの一覧）。
	transfer *mapTransferReply    // map-manifest / map-chunk 操作の応答。
	replay   *replayTransferReply // 終了済み試合の録画配布応答。
}

// adminRecord は処理済み要求の記録。
type adminRecord struct {
	digest [32]byte    // 要求本文の SHA-256。同じIDで内容が違う要求を検出する。
	result adminResult // そのときの処理結果。
}

// adminCommand は HTTP ハンドラーからゲームループへ渡す1件の管理要求。
type adminCommand struct {
	traffic   trafficConfig
	offset    int              // map-chunk 操作で読む位置（byte）。
	operation string           // 操作名（apply・state・clients・result・map-manifest・map-chunk）。
	id        string           // 要求ID。
	change    adminChange      // apply 操作の設定変更内容。
	digest    [32]byte         // 要求本文の SHA-256。
	reply     chan adminResult // 処理結果を返すチャネル。
}

// StartAdmin は明示指定時だけ127.0.0.1で待ち受ける。外部IP・DNS名・空hostは拒否する。
func (server *Server) StartAdmin(address, token string) (*AdminEndpoint, error) {
	if server.admin != nil {
		return nil, fmt.Errorf("admin already started")
	}
	host, _, err := net.SplitHostPort(address)
	if err != nil {
		return nil, fmt.Errorf("admin address must be 127.0.0.1:port")
	}
	if host != "127.0.0.1" {
		return nil, fmt.Errorf("admin must bind literal 127.0.0.1")
	}
	if !adminHex(token, 64) {
		return nil, fmt.Errorf("HK_BATTLE_ADMIN_TOKEN must contain 64 lowercase hex characters")
	}
	identity := make([]byte, 16)
	if _, err = rand.Read(identity); err != nil {
		return nil, err
	}
	listener, err := net.Listen("tcp4", address)
	if err != nil {
		return nil, err
	}
	endpoint := &AdminEndpoint{listener: listener, instance: hex.EncodeToString(identity), token: token,
		requests: make(chan adminCommand, 16), slots: make(chan struct{}, 8), revision: 1, results: make(map[string]adminRecord)}
	endpoint.http = &http.Server{Handler: http.HandlerFunc(endpoint.handle), ReadHeaderTimeout: 2 * time.Second,
		ReadTimeout: 3 * time.Second, WriteTimeout: 3 * time.Second, IdleTimeout: 5 * time.Second, MaxHeaderBytes: 4096}
	server.admin = endpoint
	go func() {
		// 管理HTTPの終了はゲーム終了ではない。ゲーム状態は一切操作しない。
		_ = endpoint.http.Serve(listener)
	}()
	return endpoint, nil
}

// Address は管理 HTTP の待受けアドレスを返す。
func (endpoint *AdminEndpoint) Address() string { return endpoint.listener.Addr().String() }

// InstanceID はこのワーカーのインスタンスIDを返す。
func (endpoint *AdminEndpoint) InstanceID() string { return endpoint.instance }

// Close は管理 HTTP サーバーを停止する。
func (endpoint *AdminEndpoint) Close() error { return endpoint.http.Close() }

// adminHex は value がちょうど length 文字の小文字16進文字列かを返す。
func adminHex(value string, length int) bool {
	if len(value) != length {
		return false // 長さが違う。
	}
	for _, c := range value {
		if c >= '0' {
			if c <= '9' {
				continue
			}
		}
		if c >= 'a' {
			if c <= 'f' {
				continue
			}
		}
		return false // 小文字16進（0-9, a-f）以外の文字が含まれている。
	}
	return true
}

// adminError はエラー応答を作る。
func adminError(code int, message string) adminResult {
	return adminResult{code: code, reply: adminReply{Error: message}}
}

// writeAdmin は処理結果を JSON で返す（キャッシュ禁止・MIME 推測禁止のヘッダー付き）。
func writeAdmin(w http.ResponseWriter, result adminResult) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.WriteHeader(result.code)
	_ = json.NewEncoder(w).Encode(result.reply)
}

// rejectUntrustedRequest は接続元・ヘッダー・認証を検査し、拒否する場合はその結果を返す。
// 通す場合は ok が true になる。
func (endpoint *AdminEndpoint) rejectUntrustedRequest(r *http.Request) (adminResult, bool) {
	// DNS再束縛やブラウザーからの書込みを受けない。参加用ticketは認証に使わない。
	if r.Host != endpoint.Address() {
		return adminError(403, "invalid Host"), false // Host ヘッダーが待受けアドレスと違う（DNS 再束縛対策）。
	}
	if r.Header.Get("Origin") != "" {
		return adminError(403, "browser Origin rejected"), false // ブラウザーからの要求は受け付けない。
	}
	if r.URL.RawQuery != "" {
		return adminError(400, "query rejected"), false // クエリ文字列は使わない。
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return adminError(403, "invalid peer"), false // 接続元アドレスを解釈できない。
	}
	if host != "127.0.0.1" {
		return adminError(403, "loopback required"), false // ローカル（127.0.0.1）以外からの要求は受け付けない。
	}

	supplied := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
	if subtle.ConstantTimeCompare([]byte(supplied), []byte(endpoint.token)) != 1 {
		return adminError(401, "admin authentication required"), false // トークンが一致しない。
	}
	if !strings.HasPrefix(r.Header.Get("Authorization"), "Bearer ") {
		return adminError(401, "admin authentication required"), false // Bearer 形式でない。
	}
	return adminResult{}, true
}

// isRateLimited は 1 秒あたり 20 件を超えた要求かを返す。呼ぶたびに 1 件として数える。
func (endpoint *AdminEndpoint) isRateLimited() bool {
	endpoint.rateMu.Lock()
	defer endpoint.rateMu.Unlock()

	now := time.Now()
	if now.Sub(endpoint.rateStart) >= time.Second {
		endpoint.rateStart = now
		endpoint.rateCount = 0
	}
	endpoint.rateCount++
	return endpoint.rateCount > 20
}

// parseSettingsRequest は設定変更の本文を検査して command に詰める。拒否する場合はその結果を返す。
func parseSettingsRequest(w http.ResponseWriter, r *http.Request, command *adminCommand) (adminResult, bool) {
	if r.Method != http.MethodPost {
		return adminError(405, "POST required"), false // 設定変更は POST のみ。
	}
	if r.Header.Get("Content-Type") != "application/json" {
		return adminError(415, "application/json required"), false
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		return adminError(413, "request body exceeds limit"), false // 本文が上限（4096B）を超えている。
	}
	fields, err := readJSONObject(body)
	if err != nil {
		return adminError(400, "invalid request JSON"), false // 本文が JSON オブジェクトでない。
	}
	if len(fields) != 4 {
		return adminError(400, "exactly four request fields required"), false // 項目数が違う。
	}
	for _, key := range []string{"request_id", "instance_id", "expected_revision", "settings"} {
		if _, ok := fields[key]; !ok {
			return adminError(400, "unknown or missing request field"), false // 必須項目がない（未知の項目がある）。
		}
	}
	if err = json.Unmarshal(body, &command.change); err != nil {
		return adminError(400, "invalid request types"), false // 項目の型が違う。
	}
	if !adminHex(command.change.RequestID, 32) {
		return adminError(400, "invalid request_id"), false // request_id が32桁の16進でない。
	}
	if !adminHex(command.change.InstanceID, 32) {
		return adminError(400, "invalid instance_id"), false // instance_id が32桁の16進でない。
	}

	command.operation = "apply"
	command.id = command.change.RequestID
	command.digest = sha256.Sum256(body)
	return adminResult{}, true
}

// parseAdminCommand は URL とメソッドから操作を決め、必要な本文を検査する。拒否する場合はその結果を返す。
func parseAdminCommand(w http.ResponseWriter, r *http.Request) (adminCommand, adminResult, bool) {
	command := adminCommand{reply: make(chan adminResult, 1)}
	if strings.HasPrefix(r.URL.Path, "/v1/replay/") {
		rejection, ok := parseReplayCommand(r, &command)
		return command, rejection, ok
	}
	if strings.HasPrefix(r.URL.Path, "/v1/traffic/") {
		rejection, ok := parseTrafficCommand(w, r, &command)
		return command, rejection, ok
	}
	if r.URL.Path == "/v1/map/manifest" || strings.HasPrefix(r.URL.Path, "/v1/map/chunk/") {
		if r.Method != "GET" || r.URL.RawQuery != "" || r.URL.ForceQuery {
			return command, adminError(400, "invalid map request"), false // マップ配布は GET のみで、クエリは使わない。
		}
		command.operation = "map-manifest"
		if strings.HasPrefix(r.URL.Path, "/v1/map/chunk/") {
			value := strings.TrimPrefix(r.URL.Path, "/v1/map/chunk/")
			offset, err := strconv.Atoi(value)
			if err != nil || offset < 0 || offset >= maxMapBytes || strconv.Itoa(offset) != value {
				return command, adminError(400, "invalid map offset"), false // 読み出し位置が数値でない・範囲外・非正規の表記。
			}
			command.operation = "map-chunk"
			command.offset = offset
		}
		return command, adminResult{}, true
	}

	if r.URL.Path == "/v1/state" || r.URL.Path == "/v1/clients" {
		if r.Method != http.MethodGet {
			return command, adminError(405, "GET required"), false // 状態取得は GET のみ。
		}
		command.operation = "state"
		if r.URL.Path == "/v1/clients" {
			command.operation = "clients"
		}
		return command, adminResult{}, true
	}

	if strings.HasPrefix(r.URL.Path, "/v1/requests/") {
		if r.Method != http.MethodGet {
			return command, adminError(405, "GET required"), false // 結果取得は GET のみ。
		}
		command.operation = "result"
		command.id = strings.TrimPrefix(r.URL.Path, "/v1/requests/")
		if !adminHex(command.id, 32) {
			return command, adminError(400, "invalid request_id"), false // request_id が32桁の16進でない。
		}
		return command, adminResult{}, true
	}

	if r.URL.Path == "/v1/settings" {
		rejection, ok := parseSettingsRequest(w, r, &command)
		return command, rejection, ok
	}

	return command, adminError(404, "unknown admin operation"), false // どの操作にも当てはまらないパス。
}

// handle は管理 HTTP 要求を検証・回数制限し、ゲームループへ渡して結果を待って返す。
func (endpoint *AdminEndpoint) handle(w http.ResponseWriter, r *http.Request) {
	if rejection, ok := endpoint.rejectUntrustedRequest(r); !ok {
		writeAdmin(w, rejection)
		return
	}

	// 無制限にgoroutineを待機させず、認証後も受付量を制限する。
	if endpoint.isRateLimited() {
		writeAdmin(w, adminError(429, "admin request rate exceeded"))
		return
	}
	select {
	case endpoint.slots <- struct{}{}:
		defer func() { <-endpoint.slots }()
	default:
		writeAdmin(w, adminError(503, "admin busy"))
		return
	}

	command, rejection, ok := parseAdminCommand(w, r)
	if !ok {
		writeAdmin(w, rejection)
		return
	}

	select {
	case endpoint.requests <- command:
	default:
		writeAdmin(w, adminError(503, "admin queue full"))
		return
	}
	timer := time.NewTimer(2 * time.Second)
	defer timer.Stop()
	select {
	case result := <-command.reply:
		if result.replay != nil {
			w.Header().Set("Content-Type", "application/json")
			w.Header().Set("Cache-Control", "no-store")
			_ = json.NewEncoder(w).Encode(result.replay)
			return
		}
		if result.transfer != nil {
			w.Header().Set("Content-Type", "application/json")
			w.Header().Set("Cache-Control", "no-store")
			_ = json.NewEncoder(w).Encode(result.transfer)
			return
		}
		if command.operation == "clients" {
			w.Header().Set("Content-Type", "application/json")
			w.Header().Set("Cache-Control", "no-store")
			_ = json.NewEncoder(w).Encode(result.monitor)
			return
		}
		// state取得はGUI契約に合わせてラッパーなしで返す。
		if command.operation == "state" {
			w.Header().Set("Content-Type", "application/json")
			w.Header().Set("Cache-Control", "no-store")
			_ = json.NewEncoder(w).Encode(result.reply.State)
			return
		}
		writeAdmin(w, result)
	case <-timer.C:
		// キュー受付後は適用済みかもしれない。同じrequest_idで照会し、新しい要求を自動送信しない。
		writeAdmin(w, adminError(504, "outcome unknown; query the same request_id"))
	case <-r.Context().Done():
		return
	}
}

// networkSettings は現在の設定と世代番号からクライアントへ通知するネットワーク設定を作る。
func (server *Server) networkSettings() protocol.NetworkSettings {
	settings := server.settings.networkSettings()
	settings.Revision = server.networkRevision
	return settings
}

// adminState は管理 API で返す現在の状態をまとめる。
func (server *Server) adminState() adminState {
	endpoint := server.admin
	state := adminState{AOI: server.activeInterest, InstanceID: endpoint.instance, Revision: endpoint.revision, NetworkRevision: server.networkRevision,
		AppliedTick: endpoint.appliedTick, Settings: server.settings, ConnectedClients: len(server.sessions), Mode: "standalone",
		MapFingerprint: fmt.Sprintf("%016x", server.fingerprint)}
	if server.managed {
		state.Mode = "lobby-managed"
	}
	if server.connection != nil {
		state.UDP = server.connection.LocalAddr().String()
	}
	state.ProcessLoad = server.processLoad.Load()
	return state
}

// processAdmin はゲームループから呼ばれ、届いた管理要求を1Tickにつき最大4件処理する。
func (server *Server) processAdmin() {
	if server.admin == nil {
		return
	}
	// 受信が続いても移動と射撃を遅延させない。残りは次Tickで扱う。
	for count := 0; count < 4; count++ {
		select {
		case command := <-server.admin.requests:
			state := server.adminState()
			result := adminResult{code: 200, reply: adminReply{State: &state}}
			switch command.operation {
			case "replay-manifest", "replay-chunk":
				result = server.replayTransfer(command)
			case "traffic-get", "traffic-start", "traffic-stop":
				result = server.trafficAdmin(command, time.Now())
			case "map-manifest", "map-chunk":
				result = server.mapTransfer(command)
			case "clients":
				monitor := server.monitorClients(time.Now())
				result = adminResult{code: 200, monitor: &monitor}
			case "apply":
				result = server.applyAdmin(command)
			case "result":
				record, ok := server.admin.results[command.id]
				if !ok {
					result = adminError(404, "request result not retained; fetch current state")
				} else {
					result = record.result
				}
			}
			command.reply <- result
		default:
			return
		}
	}
}

// applyAdmin は設定変更要求を処理する。同じ要求IDの再送には前回の結果を返す。
func (server *Server) applyAdmin(command adminCommand) adminResult {
	endpoint := server.admin
	if record, exists := endpoint.results[command.id]; exists {
		if record.digest != command.digest {
			return adminError(409, "request_id reused with different body")
		}
		return record.result
	}
	result := server.validateAndApplyAdmin(command)
	// 再送は同じ結果を返す。保持数を制限し、古い要求はrevisionで二重適用を防ぐ。
	if len(endpoint.order) == 128 {
		delete(endpoint.results, endpoint.order[0])
		endpoint.order = endpoint.order[1:]
	}
	endpoint.order = append(endpoint.order, command.id)
	endpoint.results[command.id] = adminRecord{digest: command.digest, result: result}
	return result
}

// validateAndApplyAdmin は宛先・世代番号・設定値を検証し、問題なければ設定を適用して全員へ通知する。
func (server *Server) validateAndApplyAdmin(command adminCommand) adminResult {
	state := server.adminState()
	reject := func(code int, message string) adminResult {
		return adminResult{code: code, reply: adminReply{Error: message, RequestID: command.id, State: &state}}
	}
	if command.change.InstanceID != server.admin.instance {
		return reject(409, "stale instance or revision; fetch current state")
	}
	if command.change.ExpectedRevision != server.admin.revision {
		return reject(409, "stale instance or revision; fetch current state")
	}
	fields, err := readJSONObject(command.change.Settings)
	if err != nil {
		return reject(400, "invalid settings object")
	}
	if len(fields) != 5 {
		return reject(400, "all five settings required")
	}
	candidate, err := decodeSettings(command.change.Settings)
	if err != nil {
		return reject(400, err.Error())
	}
	// 位相分散・同梱は20Hzの契約。稼働中の設定変更でも契約を崩さない。
	if (server.delivery.Stagger || server.delivery.Events) && candidate.SnapshotIntervalTicks != deliveryPhaseCount {
		return reject(400, "stagger/event bundling requires snapshot interval 3")
	}
	if candidate == server.settings {
		return adminResult{code: 200, reply: adminReply{Status: "unchanged", RequestID: command.id, State: &state}}
	}
	// GUIのJSON数値表現で整数を正確に扱える範囲。巻き戻して古いrevisionを再利用しない。
	if server.admin.revision >= 1<<53-1 {
		return reject(409, "revision exhausted; restart required")
	}
	networkChanged := candidate.SnapshotIntervalTicks != server.settings.SnapshotIntervalTicks
	if candidate.RemoteInterpolationDelayMS != server.settings.RemoteInterpolationDelayMS {
		networkChanged = true
	}
	if candidate.RemoteCorrectionSpeed != server.settings.RemoteCorrectionSpeed {
		networkChanged = true
	}
	nextNetworkRevision := server.networkRevision
	var payload []byte
	if networkChanged {
		if nextNetworkRevision == math.MaxUint32 {
			return reject(409, "network revision exhausted; restart required")
		}
		nextNetworkRevision++
		network := candidate.networkSettings()
		network.Revision = nextNetworkRevision
		payload, err = protocol.EncodeSettings(network)
		if err != nil {
			return reject(400, "cannot encode settings")
		}
		for _, peer := range server.sessions {
			// 全員へ積めることを先に確認し、部分適用とキューあふれによる切断を防ぐ。
			if peer.deliveryFailed {
				return reject(503, "client delivery unavailable")
			}
			if peer.reliable.PendingCount() >= protocol.MaxReliableBacklog {
				return reject(503, "client notification queue full")
			}
		}
	}
	server.settings = candidate
	server.networkRevision = nextNetworkRevision
	server.admin.revision++
	server.admin.appliedTick = server.tick
	if networkChanged {
		for _, peer := range server.sessions {
			if err = peer.reliable.Queue(protocol.RuntimeSettings, payload); err != nil {
				// 事前検証後の想定外の配送失敗も隠さず、既存の接続失敗処理へ渡す。
				peer.deliveryFailed = true
			}
		}
	}
	state = server.adminState()
	return adminResult{code: 200, reply: adminReply{Status: "applied", RequestID: command.id, State: &state}}
}
