// 管理用 HTTP API の認証、起動、終了とリクエストの振り分けを担当するファイル。

package lobby

import (
	"context"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
)

// AdminEndpoint は管理者用 HTTP API（プレイヤー用とは別ポート・別認証）の受付。
type AdminEndpoint struct {
	fleet      *fleetMonitor
	operations *adminOperations // VM 操作などの監査付き管理操作。
	lobby      *Lobby           // 管理対象のロビー。
	token      string           // 管理要求の認証トークン。
	listener   net.Listener     // 待受けソケット。
	server     *http.Server     // HTTP サーバー。
	slots      chan struct{}    // 同時に処理中の要求数を制限するセマフォ。
	mu         sync.Mutex       // window・count を保護する。
	window     time.Time        // 要求回数制限の現在の1秒枠の開始時刻。
	count      int              // 現在の1秒枠で受けた要求数。
}

// adminWorker はワーカーの管理 API へ要求を中継できるワーカー。
type adminWorker interface {
	Admin(context.Context, string, string, []byte) (int, []byte, error)
}

// StartAdminはプレイヤー用APIとは別の認証・ポートで管理者を受け付ける。
func (l *Lobby) StartAdmin(address, token string, auditPath ...string) (*AdminEndpoint, error) {
	host, port, err := net.SplitHostPort(address)
	portNumber, portErr := strconv.Atoi(port)
	if err != nil || portErr != nil || portNumber == 8080 || host != "127.0.0.1" || !hexToken(token, 64) {
		return nil, errors.New("admin requires separate loopback port and 64 lowercase hex token")
	}
	listener, err := net.Listen("tcp4", address)
	if err != nil {
		return nil, err
	}
	endpoint := &AdminEndpoint{lobby: l, token: token, listener: listener, slots: make(chan struct{}, 8)}
	if len(auditPath) > 0 && auditPath[0] != "" {
		endpoint.operations, err = openAdminOperations(l, auditPath[0])
		if err != nil {
			listener.Close()
			return nil, err
		}
	}
	endpoint.server = &http.Server{Handler: http.HandlerFunc(endpoint.handle), ReadHeaderTimeout: 2 * time.Second, ReadTimeout: 3 * time.Second, WriteTimeout: 3 * time.Second, IdleTimeout: 5 * time.Second, MaxHeaderBytes: 4096, ErrorLog: log.New(io.Discard, "", 0)}
	if pool, ok := l.provider.(fleetPool); ok {
		endpoint.fleet = startFleetMonitor(l, pool)
	}
	go func() { _ = endpoint.server.Serve(listener) }()
	return endpoint, nil
}

// Close は管理 HTTP サーバーを停止し、監査ファイルを閉じる。
func (a *AdminEndpoint) Close() error {
	err := a.server.Close()
	if a.fleet != nil {
		a.fleet.stop()
		<-a.fleet.done
	}
	if a.operations != nil {
		a.operations.close()
	}
	return err
}

// Address は管理 HTTP の待受けアドレスを返す。
func (a *AdminEndpoint) Address() string { return a.listener.Addr().String() }

// adminFailure はエラー応答を JSON で返す。
func adminFailure(w http.ResponseWriter, code int, message string) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(map[string]string{"error": message})
}

// handle は管理 HTTP 要求を検証・回数制限し、パスに応じた処理へ振り分ける。
func (a *AdminEndpoint) handle(w http.ResponseWriter, r *http.Request) {
	// 操作を振り分ける前に接続元・Host・認証を検証し、管理APIへの入口を限定する。
	if r.Host != a.Address() {
		adminFailure(w, 403, "invalid Host")
		return
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil || host != "127.0.0.1" {
		adminFailure(w, 403, "loopback required")
		return
	}
	if len(r.Header.Values("Origin")) != 0 {
		adminFailure(w, 403, "Origin not allowed")
		return
	}
	if (r.URL.RawQuery != "" || r.URL.ForceQuery) && r.URL.Path != "/v1/chat" {
		adminFailure(w, 400, "query not allowed")
		return
	}
	if subtle.ConstantTimeCompare([]byte(r.Header.Get("Authorization")), []byte("Bearer "+a.token)) != 1 {
		adminFailure(w, 401, "authentication required")
		return
	}
	// 認証済み要求にも頻度と同時実行数の上限を設け、管理処理の過負荷を抑える。
	a.mu.Lock()
	now := time.Now()
	if now.Sub(a.window) >= time.Second {
		a.window = now
		a.count = 0
	}
	a.count++
	limited := a.count > 20
	a.mu.Unlock()
	if limited {
		adminFailure(w, 429, "admin rate exceeded")
		return
	}
	select {
	case a.slots <- struct{}{}:
		defer func() { <-a.slots }()
	default:
		adminFailure(w, 503, "admin busy")
		return
	}
	if a.handleActivity(w, r) || a.handleFleet(w, r) || a.handleNetworkPolicy(w, r) {
		return
	}
	if a.handleCaptures(w, r) {
		return
	}
	if a.handleMatchPolicy(w, r) {
		return
	}
	if a.handleMaps(w, r) {
		return
	}
	if a.handleChatPage(w, r) {
		return
	}
	if r.URL.Path == "/v1/servers" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return
		}
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		json.NewEncoder(w).Encode(map[string]any{"servers": a.lobby.monitorServers()})
		return
	}
	if a.handleControl(w, r) {
		return
	}
	if r.URL.Path == "/v1/overview" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return
		}
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		_ = json.NewEncoder(w).Encode(a.lobby.monitorOverview())
		return
	}
	if r.URL.Path != "/v1/state" && r.URL.Path != "/v1/clients" && r.URL.Path != "/v1/settings" && !strings.HasPrefix(r.URL.Path, "/v1/requests/") {
		adminFailure(w, 404, "unknown operation")
		return
	}
	if r.URL.Path == "/v1/settings" {
		if r.Method != "POST" {
			adminFailure(w, 405, "POST required")
			return
		}
		if r.Header.Get("Content-Type") != "application/json" {
			adminFailure(w, 415, "application/json required")
			return
		}
	} else if r.Method != "GET" {
		adminFailure(w, 405, "GET required")
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		adminFailure(w, 413, "body too large")
		return
	}
	requested := r.Header.Get("X-HK-Match")
	requestedVM := r.Header.Get("X-HK-VM")
	// 対象が複数ある場合は推測せず拒否し、管理操作を一つの試合に限定する。
	a.lobby.mu.Lock()
	var selected Worker
	selectedMatch := ""
	for id, match := range a.lobby.matches {
		if requested != "" && id != requested {
			continue
		}
		if match.worker == nil {
			continue
		}
		if requestedVM != "" && workerVMID(match.worker) != requestedVM {
			continue
		}
		if selected != nil {
			a.lobby.mu.Unlock()
			adminFailure(w, 409, "select X-HK-Match")
			return
		}
		selected = match.worker
		selectedMatch = id
	}
	a.lobby.mu.Unlock()
	worker, ok := selected.(adminWorker)
	if !ok {
		if requested != "" || requestedVM != "" {
			adminFailure(w, 409, "selected VM or match unavailable; refresh target")
			return
		}
		adminFailure(w, 503, "managed worker not available")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 2*time.Second)
	defer cancel()
	var code int
	var result []byte
	if scoped, ok := selected.(interface {
		AdminForMatch(context.Context, string, string, string, []byte) (int, []byte, error)
	}); ok {
		code, result, err = scoped.AdminForMatch(ctx, selectedMatch, r.Method, r.URL.Path, body)
	} else {
		code, result, err = worker.Admin(ctx, r.Method, r.URL.Path, body)
	}
	if err != nil {
		adminFailure(w, 504, "worker result unknown; query the same request_id")
		return
	}
	if code == 200 && r.URL.Path == "/v1/clients" {
		var valid bool
		result, valid = a.lobby.joinClientAddresses(selectedMatch, result)
		if !valid {
			adminFailure(w, 409, "client membership changed; refresh monitor")
			return
		}
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_, _ = w.Write(result)
}
