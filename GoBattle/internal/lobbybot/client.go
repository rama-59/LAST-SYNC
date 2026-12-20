package lobbybot

import (
	"context"
	"crypto/tls"
	"encoding/json"
	"errors"
	"net"
	"net/url"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"

	"hkframework/battle/internal/loadbot"
)

// Config adds transport setup to the existing UDP workload. There is deliberately
// no default lobby URL, credential argument, or TLS-verification bypass.
type Config struct {
	// 手動開始の場合は全BOTで同じチャネルを待つ。未指定時は従来通り入室後すぐにReadyを送る。
	ReadyGate <-chan struct{}                      `json:"-"`
	OnLobby   func(index int, state, match string) `json:"-"`

	loadbot.Config             // UDP 負荷試験の設定。
	LobbyURL            string // ロビーの接続先 URL（tcp:// または tls://）。
	LobbyConnectAddress string // 実際に接続する host:port（任意）。TLS の証明書検証は LobbyURL のホスト名で行う。
	BattleHost          string // ロビーが返したバトルサーバーのホストを置き換える接続先（任意、ポートとチケットはそのまま）。
	NamePrefix          string // ボットの表示名の接頭辞。
	LobbyConcurrency    int    // 同時にロビーへ接続するボット数の上限。
	// MatchID opts into scoped Ready. No global queue or next-match fallback.
	MatchID      string
	MapID        string
	MatchMode    int
	MapDirectory string
}

// endpoint はロビー接続先の解析結果。
type endpoint struct {
	address, identity string // address: 接続するアドレス、identity: TLS で検証するサーバー名。
	secure            bool   // TLS で接続するなら true。
}

// parseEndpoint はロビーの URL（tls:// または tcp://）を検証し、接続先と TLS 検証名に分解する。
func parseEndpoint(raw, override string) (endpoint, error) {
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" || u.User != nil || u.Path != "" || u.RawQuery != "" || u.Fragment != "" || (u.Scheme != "tls" && u.Scheme != "tcp") {
		return endpoint{}, errors.New("lobby-url must be an explicit tls://host:port (tcp://literal-loopback:port for local tests only)")
	}
	host, port, err := net.SplitHostPort(u.Host)
	if err != nil || !validPort(port) || host == "" {
		return endpoint{}, errors.New("invalid lobby host or port")
	}
	if u.Scheme == "tcp" && !literalLoopback(host) {
		return endpoint{}, errors.New("plaintext TCP requires a literal loopback address")
	}
	address := u.Host
	if override != "" {
		h, p, err := net.SplitHostPort(override)
		if err != nil || h == "" || !validPort(p) {
			return endpoint{}, errors.New("invalid lobby-connect-address")
		}
		if u.Scheme == "tcp" && !literalLoopback(h) {
			return endpoint{}, errors.New("plaintext TCP override requires literal loopback")
		}
		address = override
	}
	return endpoint{address: address, identity: host, secure: u.Scheme == "tls"}, nil
}

// validPort はポート番号の文字列が 1〜65535 の数値かを返す。
func validPort(port string) bool {
	v, err := strconv.Atoi(port)
	return err == nil && v >= 1 && v <= 65535
}

// literalLoopback は host がループバックの IP アドレスそのものかを返す（ホスト名は不可）。
func literalLoopback(host string) bool { ip := net.ParseIP(host); return ip != nil && ip.IsLoopback() }

// Run joins each bot through the normal lobby. Preparation has a separate budget
// and an in-flight cap; duration/warmup start per bot after confirmed transfer.
func Run(ctx context.Context, cfg Config) (loadbot.Result, error) {
	if cfg.MatchMode < 0 || cfg.MatchMode > 5 || (cfg.MatchMode != 0 && cfg.MatchID != "" && !cfg.PlayMatch) {
		return loadbot.Result{}, errors.New("match-mode must be 0..5; scoped mode selection requires play-match")
	}
	if cfg.MatchID != "" && !validMatchID(cfg.MatchID) {
		return loadbot.Result{}, errors.New("invalid target match ID")
	}
	if cfg.MapID != "" && (cfg.MatchID == "" || !cfg.PlayMatch) {
		return loadbot.Result{}, errors.New("map-id requires match-id and play-match")
	}
	if cfg.PlayMatch {
		if cfg.MatchMode == 0 && cfg.MapID == "" {
			return loadbot.Result{}, errors.New("free-for-all play requires the reserved match and map")
		}
		cfg.FreeForAll = cfg.MatchMode == 0
		if cfg.MapDirectory == "" {
			cfg.MapDirectory = filepath.Join("Data", "Maps")
		}
		terrains, err := loadTerrains(cfg.MapDirectory, cfg.MatchMode, cfg.MapID)
		if err != nil {
			return loadbot.Result{}, err
		}
		cfg.Terrains = terrains
	}
	ep, err := parseEndpoint(cfg.LobbyURL, cfg.LobbyConnectAddress)
	if err != nil {
		return loadbot.Result{}, err
	}
	if cfg.LobbyConcurrency < 1 || cfg.LobbyConcurrency > loadbot.MaxBots {
		return loadbot.Result{}, errors.New("lobby-concurrency must be within the supported bot limit")
	}
	if cfg.PreparationTimeout <= 0 {
		return loadbot.Result{}, errors.New("preparation-timeout must be positive")
	}
	if cfg.NamePrefix == "" {
		cfg.NamePrefix = "lobbybot"
	}
	if !validText(cfg.NamePrefix, 43) || !validText(cfg.NamePrefix+"-0000", 48) {
		return loadbot.Result{}, errors.New("name-prefix must be 1..43 UTF-8 bytes without control characters")
	}
	if cfg.BattleHost != "" && (strings.ContainsAny(cfg.BattleHost, "\x00/\\@?#[] \t\r\n") || (strings.Contains(cfg.BattleHost, ":") && net.ParseIP(cfg.BattleHost) == nil)) {
		return loadbot.Result{}, errors.New("battle-host must be a host without a port")
	}
	slots := make(chan struct{}, cfg.LobbyConcurrency)
	cfg.Config.Acquire = func(ctx context.Context, index int) (*loadbot.Admission, error) {
		select {
		case slots <- struct{}{}:
		case <-ctx.Done():
			return nil, errors.New("lobby preparation timed out or cancelled (check threshold, in-flight cap, and worker availability)")
		}
		var releaseOnce sync.Once
		release := func() { releaseOnce.Do(func() { <-slots }) }
		name := cfg.NamePrefix + "-" + leftPad(index)
		if cfg.OnLobby != nil {
			cfg.OnLobby(index, "connecting", "")
		}
		conn, err := dial(ctx, ep)
		if err != nil {
			release()
			return nil, err
		}
		p := newPeer(conn)
		session := &session{peer: p, name: name, release: release, targetMatch: cfg.MatchID, matchMode: byte(cfg.MatchMode)}
		session.readyGate = cfg.ReadyGate
		if cfg.OnLobby != nil {
			session.notify = func(state, match string) { cfg.OnLobby(index, state, match) }
		}
		if err = session.prepare(ctx); err != nil {
			session.close()
			return nil, err
		}
		a := session.assigned
		address := a.address
		if cfg.BattleHost != "" {
			_, port, _ := net.SplitHostPort(address)
			address = net.JoinHostPort(cfg.BattleHost, port)
		}
		return &loadbot.Admission{Address: address, Name: name, Ticket: a.ticket, Joined: session.joined, Close: session.close}, nil
	}
	return loadbot.Run(ctx, cfg.Config)
}

// leftPad は番号を4桁になるまで先頭を0で埋めた文字列にする。
func leftPad(index int) string {
	s := strconv.Itoa(index)
	for len(s) < 4 {
		s = "0" + s
	}
	return s
}

// dial はロビーへ TCP（TLS 指定時は TLS 1.2 以上）で接続する。
func dial(ctx context.Context, ep endpoint) (net.Conn, error) {
	d := &net.Dialer{}
	var conn net.Conn
	var err error
	if ep.secure {
		td := tls.Dialer{NetDialer: d, Config: &tls.Config{ServerName: ep.identity, MinVersion: tls.VersionTLS12}}
		conn, err = td.DialContext(ctx, "tcp", ep.address)
	} else {
		conn, err = d.DialContext(ctx, "tcp", ep.address)
	}
	if err != nil {
		if ep.secure {
			return nil, errors.New("TLS lobby connection failed (check reachability and trusted endpoint certificate)")
		}
		return nil, errors.New("local TCP lobby connection failed")
	}
	return conn, nil
}

// peer はロビーとの TCP 接続1本。受信は専用 goroutine が events へ流す。
type peer struct {
	conn         net.Conn        // ロビーとの接続。
	events       chan event      // 受信したイベント。
	done         chan struct{}   // 受信 goroutine の終了時に閉じる。
	closeOnce    sync.Once       // 接続を一度だけ閉じるためのもの。
	writes       sync.Mutex      // 送信を直列化する。
	pendingMutex sync.Mutex      // pending を保護する。
	pending      map[uint32]byte // 応答待ちの要求ID→期待する応答の opcode。
	failure      error           // Written before done closes, read only after done.
	next         uint32          // Request IDs are issued only by the session owner.
}

// newPeer は接続を包み、受信 goroutine を開始する。
func newPeer(conn net.Conn) *peer {
	p := &peer{conn: conn, events: make(chan event, 64), done: make(chan struct{}), pending: map[uint32]byte{}}
	go p.readLoop()
	return p
}

// close は接続を一度だけ閉じる。
func (p *peer) close() { p.closeOnce.Do(func() { _ = p.conn.Close() }) }

// send はフレームを1つ送る。書き込み期限は最大5秒（ctx の期限が早ければそれに従う）。
func (p *peer) send(ctx context.Context, f frame) error {
	p.writes.Lock()
	defer p.writes.Unlock()
	if err := ctx.Err(); err != nil {
		return errors.New("lobby operation timed out or cancelled")
	}
	deadline := time.Now().Add(5 * time.Second)
	if limit, ok := ctx.Deadline(); ok && limit.Before(deadline) {
		deadline = limit
	}
	if err := p.conn.SetWriteDeadline(deadline); err != nil {
		return errors.New("lobby connection unavailable")
	}
	return writeFrame(p.conn, f)
}

// request は新しい要求IDで要求を送り、期待する応答の種類を記録して要求IDを返す。
func (p *peer) request(ctx context.Context, opcode, response byte, payload []byte) (uint32, error) {
	p.next++
	id := p.next
	p.pendingMutex.Lock()
	p.pending[id] = response
	p.pendingMutex.Unlock()
	if err := p.send(ctx, frame{opcode, id, payload}); err != nil {
		return 0, err
	}
	return id, nil
}

// readLoop は接続が切れるまでフレームを受信し、応答を照合して events へ流す。
func (p *peer) readLoop() {
	defer close(p.done)
	defer p.close()
	fail := func(err error) { p.failure = err }
	for {
		f, err := readFrame(p.conn)
		if err != nil {
			fail(err)
			return
		}
		if f.request != 0 {
			p.pendingMutex.Lock()
			expected, ok := p.pending[f.request]
			delete(p.pending, f.request)
			p.pendingMutex.Unlock()
			if !ok || (f.opcode != expected && f.opcode != opError) {
				fail(errors.New("unexpected or duplicate lobby request ID"))
				return
			}
		} else {
			switch f.opcode {
			case opSnapshot, opMatch, opPing, opLatency, opChat, opError:
			default:
				fail(errProtocol)
				return
			}
		}
		e, err := parseEvent(f)
		if err != nil {
			fail(err)
			return
		}
		if f.opcode == opPing {
			if f.request != 0 {
				fail(errProtocol)
				return
			}
			if err := p.send(context.Background(), frame{opPong, 0, f.payload}); err != nil {
				fail(err)
				return
			}
			continue
		}
		if f.opcode == opLatency || f.opcode == opChat {
			continue
		}
		select {
		case p.events <- e:
		default:
			fail(errors.New("lobby response queue overflow"))
			return
		}
	}
}

// session はボット1体のロビー上の状態。
type session struct {
	readyGate    <-chan struct{}
	notify       func(state, match string)
	targetMatch  string
	matchMode    byte
	peer         *peer       // ロビーとの接続。
	name, player string      // ロビーが確定した表示名とプレイヤーID。
	assigned     *assignment // 割り当てられたバトルサーバー（未割り当てなら nil）。
	transferred  bool        // バトルサーバーへ移ったなら true。
	release      func()      // 同時接続数の枠を返す処理。
	closeOnce    sync.Once   // 一度だけ閉じるためのもの。
}

// observe は受信イベントから表示名・プレイヤーID・割り当てを記録し、途中で変わったらエラーにする。
func (s *session) observe(e event) error {
	if e.opcode == opSnapshot {
		if e.name != s.name || (s.player != "" && e.player != s.player) {
			return errors.New("lobby identity changed")
		}
		s.player = e.player
	}
	if e.assignment != nil {
		if s.targetMatch != "" && e.assignment.match != s.targetMatch {
			return errors.New("unexpected target match; refusing UDP transfer")
		}
		if s.assigned != nil && *s.assigned != *e.assignment {
			return errors.New("lobby assignment changed")
		}
		s.assigned = e.assignment
	}
	return nil
}

// await は predicate を満たすイベントが届くまで待つ。期限切れや切断ならエラーを返す。
func (s *session) await(ctx context.Context, predicate func(event) bool) error {
	for {
		select {
		case <-ctx.Done():
			return errors.New("lobby preparation timed out or cancelled (check threshold, in-flight cap, and worker availability)")
		case <-s.peer.done:
			return s.peer.failure
		case e := <-s.peer.events:
			if err := s.observe(e); err != nil {
				return err
			}
			if predicate(e) {
				return nil
			}
		}
	}
}

// prepare はロビーへ入室して準備完了を送り、マッチ成立で割り当てを受けるまで待つ。
func (s *session) prepare(ctx context.Context) error {
	id, err := s.peer.request(ctx, opJoin, opSnapshot, wireString(s.name))
	if err != nil {
		return err
	}
	if err = s.await(ctx, func(e event) bool { return e.request == id && e.opcode == opSnapshot && e.state == "idle" }); err != nil {
		return err
	}
	if s.notify != nil {
		s.notify("idle", "")
	}
	if s.readyGate != nil {
		if err = s.waitForReady(ctx); err != nil {
			return err
		}
	}
	opcode, payload := opReady, []byte{1}
	// 試合指定時の形式は地形の読込専用。満員でも通常の待機列には参加しない。
	if s.targetMatch != "" {
		opcode, payload = opReadyMatch, wireString(s.targetMatch)
	} else if s.matchMode != 0 {
		opcode, payload = opReadyMode, []byte{s.matchMode}
	}
	id, err = s.peer.request(ctx, opcode, opReadyResult, payload)
	if err != nil {
		return err
	}
	ready := false
	err = s.await(ctx, func(e event) bool {
		if e.request == id && e.opcode == opReadyResult {
			ready = true
			if s.notify != nil {
				s.notify("queued", "")
			}
		}
		if e.state == "preparing" {
			if s.notify != nil {
				s.notify("preparing", "")
			}
		}
		return ready && s.assigned != nil
	})
	if err == nil {
		if s.notify != nil {
			s.notify("assigned", s.assigned.match)
		}
	}
	return err
}

// 手動開始を待つ間にも他の参加者によるロビー更新を消費し、切断を検出する。
func (s *session) waitForReady(ctx context.Context) error {
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-s.peer.done:
			return s.peer.failure
		case <-s.readyGate:
			return nil
		case e := <-s.peer.events:
			if err := s.observe(e); err != nil {
				return err
			}
		}
	}
}

func validMatchID(id string) bool {
	if len(id) == 0 || len(id) > 64 {
		return false
	}
	for _, c := range id {
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-' || c == '_') {
			return false
		}
	}
	return true
}
func (s *session) joined(ctx context.Context) error {
	id, err := s.peer.request(ctx, opSucceeded, opSnapshot, wireString(s.assigned.match))
	if err != nil {
		return err
	}
	err = s.await(ctx, func(e event) bool {
		return e.request == id && e.opcode == opSnapshot && e.state == "playing" && e.assignment != nil
	})
	if err != nil {
		return err
	}
	s.transferred = true
	s.peer.close() // Do NOT send LEAVE after transfer; it would revoke admission.
	s.release()
	return nil
}

// close はロビー接続を一度だけ閉じる。未入場なら入場失敗を報告してから閉じる。
func (s *session) close() {
	s.closeOnce.Do(func() {
		defer s.release()
		defer s.peer.close()
		if s.transferred {
			return
		}
		// Cleanup is bounded and independent of the cancelled run context. A failed
		// report is best effort; the server's assignment deadline is the final guard.
		ctx, cancel := context.WithTimeout(context.Background(), 500*time.Millisecond)
		defer cancel()
		if s.assigned != nil {
			id, err := s.peer.request(ctx, opFailed, opSnapshot, wireString(s.assigned.match))
			if err == nil {
				_ = s.await(ctx, func(e event) bool { return e.request == id && e.opcode == opSnapshot && e.state == "idle" })
			}
		}
		_, _ = s.peer.request(ctx, opLeave, 0, nil)
	})
}

// loadTerrains は参加形式に対応した地形を指紋で索引化する。個々のBotは参加応答を受けてから地形を確定する。
func loadTerrains(dir string, mode int, mapID string) (map[uint64]*loadbot.PlayMap, error) {
	var entries []struct {
		ID    string
		Path  string
		Modes []int
	}
	data, err := os.ReadFile(filepath.Join(dir, "server-catalog.json"))
	if errors.Is(err, os.ErrNotExist) && mapID == "" {
		// 旧配布物には初期2枚とプレイヤー設定だけが含まれる。
		name := "CopperYard.hkmap"
		if mode == 5 {
			name = "CopperBasin100.hkmap"
		}
		terrain, err := loadbot.LoadPlayMap(filepath.Join(dir, name))
		if err != nil {
			return nil, err
		}
		return map[uint64]*loadbot.PlayMap{terrain.Fingerprint: terrain}, nil
	}
	if err != nil {
		return nil, err
	}
	if len(data) > 32768 || json.Unmarshal(data, &entries) != nil || len(entries) > 32 {
		return nil, errors.New("invalid bot map catalog")
	}
	terrains := make(map[uint64]*loadbot.PlayMap)
	for _, e := range entries {
		if mapID != "" && e.ID != mapID {
			continue
		}
		if mode != 0 && e.Modes != nil && !slices.Contains(e.Modes, mode) {
			continue
		}
		if !filepath.IsLocal(e.Path) || filepath.Base(e.Path) != e.Path || filepath.Ext(e.Path) != ".hkmap" {
			return nil, errors.New("invalid bot map path")
		}
		t, err := loadbot.LoadPlayMap(filepath.Join(dir, e.Path))
		if err != nil {
			return nil, err
		}
		terrains[t.Fingerprint] = t
	}
	if len(terrains) == 0 {
		return nil, errors.New("no bot map for selected mode")
	}
	return terrains, nil
}
