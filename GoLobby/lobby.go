// セッション、待機列、試合の割り当てと状態遷移を担当するファイル。

// Package lobby はロビーのセッション・待機列・試合予約を管理する。ゲーム進行と開始時刻はC++ワーカーが決める。
// 状態遷移の基本は idle → queued → preparing → assigned → playing → result。
// 末尾がLockedの関数は、呼び出し元がLobby.muを取得した状態で使用する。
package lobby

import (
	"container/list"
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"log"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Specはワーカーへ渡す1試合の準備条件。Initialは初期予約人数、Capacityは参加上限。
type Spec struct {
	MapID                 string           // 試合で使うマップID。
	MatchID               string           // 試合ID。
	Initial, Capacity     int              // Initial: 初期予約人数、Capacity: 参加上限。
	Wait, Extension, Load time.Duration    // Wait: 開始までの待機時間、Extension: 人数が減ったときの延長、Load: 初期メンバーの読み込み猶予。
	AOI                   *interestOptions // 予約時に固定し、READY の前に適用する AOI。
	Mode                  byte             // 0は従来の個人戦、1〜4は各チーム人数、5は100人バトルロワイヤル。
}

// EventはC++ワーカーからの通知。試合IDと参加者IDで過去の予約に対する遅延通知を区別する。
// Kind は JOIN・LEFT・START・CANCEL・DEAD・RESULT など。MemberID は対象参加者、Detail は付加情報（RESULT の戦績など）。
type Event struct{ MatchID, Kind, MemberID, Detail string }

// Workerは準備済み戦闘サーバーの操作窓口。Admit/Revokeは参加権の登録・取消をワーカーが確認するまで待つ。
type Worker interface {
	Endpoint() (string, int)
	Admit(context.Context, string, string, bool) error
	Revoke(context.Context, string) error
}

// Providerはワーカーの確保・返却とイベント受信を抽象化し、ローカル起動とVMで共用する。
// Acquireは対象試合のREADY確認後に返す。ReleaseはRESET確認後に再利用可能にする。
// Eventsの通知は、発生元の試合IDを保持する。
type Provider interface {
	Acquire(context.Context, Spec) (Worker, error)
	Release(context.Context, Worker) error
	Events() <-chan Event
	Close() error
}

// MatchBotRunner は試合の寿命に合わせて、予約済みの試合へ空席分のBotを参加させる。
type MatchBotRunner func(context.Context, Spec, int) error

// Configはマッチング人数、同時試合数、各待機期限をまとめる。MaxSessionsはHTTPセッション生成時の上限。
type Config struct {
	// DemoBots は発表用のローカル起動で全形式を補充する。
	DemoBots MatchBotRunner `json:"-"`
	// BattleRoyaleBots はバトルロワイヤルの予約だけを補充する。
	BattleRoyaleBots MatchBotRunner `json:"-"`

	ReplayDirectory                                       string        // 終了済み試合のリプレイ保存先。空なら保存しない。
	Threshold, Capacity, MaxMatches                       int           // Threshold: 試合準備を始める人数、Capacity: 1試合の参加上限、MaxMatches: 同時に進められる試合数。
	Wait, Extension, Load, PrepareTimeout, CommandTimeout time.Duration // Wait/Extension/Load: ワーカーへ渡す待機時間、PrepareTimeout: ワーカー準備の期限、CommandTimeout: ワーカー操作1回の期限。
	AssignmentTimeout, SessionTTL                         time.Duration // AssignmentTimeout: 割り当て後にバトルへ入場するまでの期限、SessionTTL: 未使用セッションの有効期間。
	MaxSessions                                           int           // 保持できるセッション数の上限。
}

// DefaultConfigは少人数でのマッチングと有限の準備・参加期限を持つ既定設定を返す。
func DefaultConfig() Config {
	return Config{Threshold: 2, Capacity: 6, MaxMatches: 1, Wait: 60 * time.Second, Extension: 30 * time.Second, Load: 10 * time.Second, PrepareTimeout: 15 * time.Second, CommandTimeout: 3 * time.Second, AssignmentTimeout: 30 * time.Second, SessionTTL: 24 * time.Hour, MaxSessions: 10000}
}

// sessionは利用者の認証・参加権・現在状態を保持する。tokenはロビー認証、joinはUDP戦闘参加に使う秘密値。
type session struct {
	mode                                      byte
	address, addressSource                    string    // 管理者用。プレイヤーへの通知・ログには含めない。
	token, member, join, state, detail, match string    // token: ロビー認証用の秘密値、member: 試合内の参加者ID、join: UDP 入場チケット、state: 状態（idle・queued・preparing・assigned・playing・result）、detail: 状態の補足、match: 所属試合ID。
	seen                                      time.Time // 最終利用時刻（SessionTTL の期限判定用）。
	// isTransferredはJOIN確定済みだけでなく、TCP切断後のJOIN到着待ちも含む。
	// 未確認ならparticipantの既存AssignmentTimeoutで参加権を失効させる。
	isTCP, isTransferred        bool
	countedPlayer, countedReady bool // 直前の人数集計に含めた状態。
	countedMode                 byte
	playerID, name              string   // 画面に表示するプレイヤーIDと表示名。
	peer                        *tcpPeer // TCP 接続（HTTP セッションや切断後は nil）。
}

// participantは試合内の参加記録。activeは枠の占有、joinedはJOIN履歴、connectedは現在の接続確認を表す。
type participant struct {
	session        *session  // 参加者のセッション。
	active, joined bool      // active: 試合の枠を占有している、joined: 一度でもバトルへ入場した。
	connected      bool      // 現在バトルへ接続中なら true。
	initial        bool      // 試合作成時の初期メンバーなら true。
	assigned       time.Time // バトルサーバーを割り当てた時刻（AssignmentTimeout の起点）。
}

// matchは予約から終了までの試合。initialは最初に確保した参加者の順序を保持し、membersは現在の所属を管理する。
type match struct {
	botFill       *botReservation // 最初の補充を始めたら解除する。
	replayTokens  map[string]bool // 実際にJOINした参加者の閲覧専用トークンのSHA-256。退出後も閲覧権を保持する。
	mode          byte
	networkPolicy *networkPolicyState     // frozen at reservation, applied before ADMIT
	capacity      int                     // Frozen when the reservation is created.
	mapCache      *mapRelayCache          // この試合だけの上限付き配信キャッシュ。muで初期化する。
	id            string                  // 試合ID。
	members       map[string]*participant // 参加者ID→参加記録。
	worker        Worker                  // 試合を担当するワーカー（準備前は nil）。
	started       bool                    // ワーカーから START を受けたなら true。
	isTCP         bool                    // TCP クライアント向けの試合なら true（HTTP 向けとは別管理）。
	cancel        context.CancelFunc      // ワーカー準備などの非同期処理を取り消す。
	initial       []*participant          // 最初に確保した参加者（予約順）。
	// 準備中に追加したTCP参加者をReady順で登録する。初期人数の基準には含めない。
	pendingAdmissions []*participant
	// ADMIT失敗後は開始通知との競合があり得るため、この試合への追加受付を閉じる。
	isAdmissionClosed   bool
	reservationSequence uint64 // 予約の通し番号（現在未使用）。
}

// Lobbyは共有状態をmuで保護する。ワーカー取得・解放のgoroutineはwgへ登録し、Closeで終了を待つ。
type Lobby struct {
	activity      activityLog
	traffic       *TrafficStore
	networkPolicy *NetworkPolicyStore
	matchPolicy   *MatchPolicyStore   // マッチング人数などの方針（管理画面から変更可能）。
	maps          *MapPolicyStore     // マップ選択の方針。
	chatStore     *TCPChatStore       // チャット保存先。
	mu            sync.Mutex          // 以下の共有状態を保護する。
	cfg           Config              // 起動時の設定。
	provider      Provider            // ワーカーの確保・返却を行う実装。
	ctx           context.Context     // ロビー全体の寿命を表す context。
	cancel        context.CancelFunc  // ctx を取り消す。
	sessions      map[string]*session // 認証トークン→セッション。
	matches       map[string]*match   // 試合ID→試合。
	queue         []string            // HTTP クライアントの待機列（認証トークンの到着順）。
	// HTTPとTCPの試合・参加通知を混在させず、それぞれの待機列から補充する。
	tcpQueue                map[string]*list.Element // トークンから形式別FIFOの位置を引く。
	tcpModes                [tcpMatchModeCount]list.List
	tcpDirty                map[*session]struct{} // 状態変更のあった接続だけを直ちに通知する。
	tcpPopulation           tcpLobbyStatus
	tcpPublished            tcpLobbyStatus
	tcpCountsPending        bool
	nextPopulationBroadcast time.Time
	next                    uint64         // 参加者IDの採番に使う通し番号。
	nextMatchSequence       uint64         // 試合の通し番号（現在未使用）。
	closed                  bool           // Close 済みなら true。
	replaySaving            int            // 記録の転送・返却中で、次試合へまだ使えないワーカー数。
	wg                      sync.WaitGroup // ワーカー確保・解放の goroutine の終了待ち。
}

// Newは人数・期限の整合性を検証し、ワーカーイベントと期限切れを処理するgoroutineを開始する。
func New(cfg Config, p Provider) (*Lobby, error) {
	if p == nil || !isValidConfig(cfg) {
		return nil, errors.New("invalid lobby configuration")
	}
	if err := prepareReplayDirectory(cfg.ReplayDirectory); err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(context.Background())
	l := &Lobby{
		cfg: cfg, provider: p, ctx: ctx, cancel: cancel,
		sessions: make(map[string]*session), matches: make(map[string]*match),
		tcpQueue: make(map[string]*list.Element), tcpDirty: make(map[*session]struct{}),
	}
	l.wg.Add(1)
	go l.events()
	return l, nil
}

// isValidConfigは人数と各期限が矛盾していないかを確認する。
func isValidConfig(cfg Config) bool {
	// 人数の関係: 開始人数 <= 参加上限、同時試合数は1以上
	if cfg.Threshold < 1 {
		return false // 開始人数が1人未満。
	}
	if cfg.Capacity < cfg.Threshold {
		return false // 参加上限が開始人数より少ない。
	}
	if cfg.MaxMatches < 1 {
		return false // 同時試合数が1未満。
	}
	if cfg.MaxSessions < cfg.Capacity {
		return false // セッション上限が1試合の参加上限より少ない。
	}

	// 準備・コマンド・待機の期限は正の値にする
	if cfg.PrepareTimeout <= 0 {
		return false // 準備の期限が0以下。
	}
	if cfg.CommandTimeout <= 0 {
		return false // ワーカー操作の期限が0以下。
	}
	if cfg.Wait <= 0 {
		return false // 待機時間が0以下。
	}
	if cfg.AssignmentTimeout <= 0 {
		return false // 入場期限が0以下。
	}
	if cfg.SessionTTL <= 0 {
		return false // セッションの有効期間が0以下。
	}

	// 延長と読み込み猶予は0以上。読み込み猶予は基本待機と参加期限を超えない
	if cfg.Extension < 0 {
		return false // 延長時間が負。
	}
	if cfg.Load < 0 {
		return false // 読み込み猶予が負。
	}
	if cfg.Load > cfg.Wait {
		return false // 読み込み猶予が待機時間より長い。
	}
	if cfg.AssignmentTimeout < cfg.Load {
		return false // 入場期限が読み込み猶予より短い。
	}
	return true
}

// secretは暗号学的乱数を小文字16進数に変換する。nは生成するバイト数で、文字列長はその2倍になる。
func secret(n int) (string, error) {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return hex.EncodeToString(b), nil
}

// NewSessionはHTTP用の認証トークンと戦闘参加トークンを別々に生成し、上限内ならidleで登録する。
func (l *Lobby) NewSession() (string, error) {
	token, err := secret(32)
	if err != nil {
		return "", err
	}
	join, err := secret(16)
	if err != nil {
		return "", err
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.closed {
		return "", errors.New("closed")
	}
	if len(l.sessions) >= l.cfg.MaxSessions {
		return "", errors.New("session limit reached")
	}
	l.next++
	l.sessions[token] = &session{token: token, member: strconv.FormatUint(l.next, 10), join: join, state: "idle", seen: time.Now()}
	return token, nil
}

// ErrSession は認証トークンに対応するセッションがないときに返す。
var ErrSession = errors.New("invalid session")

// ErrState は現在の状態ではその操作を受け付けられないときに返す。
var ErrState = errors.New("action unavailable in current state")

// Stateは最終利用時刻を更新し、現在の状態と必要な戦闘接続情報を返す。
func (l *Lobby) State(token string) (string, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	s := l.sessions[token]
	if s == nil {
		return "", ErrSession
	}
	s.seen = time.Now()
	return l.stateLocked(s), nil
}

// mutex取得済みの通知処理からも、既存HTTPと同じ戦闘接続情報を組み立てられるようにする。
func (l *Lobby) stateLocked(s *session) string {
	isEndpointState := false
	if s.state == "assigned" {
		isEndpointState = true
	} else if s.state == "playing" {
		isEndpointState = true
	} else if s.state == "idle" {
		if s.match != "" {
			// 既存HTTPの再参加用接続情報は、関連する試合が残っているときだけ付与する。
			isEndpointState = true
		}
	}

	if isEndpointState {
		m := l.matches[s.match]
		if m == nil {
			// 試合を解放済みならworkerへアクセスしない。
			return "idle"
		}
		if m.worker == nil {
			// 準備中で接続先がなければ、古い接続情報を組み立てない。
			return "idle"
		}
		h, p := m.worker.Endpoint()
		return fmt.Sprintf("%s %s %d %s %s", s.state, h, p, s.join, m.id)
	}
	if s.detail != "" {
		return s.state + " " + s.detail
	}
	return s.state
}

// Readyは新しい参加権を発行して待機列へ追加し、人数と空きワーカー枠が揃えば予約を開始する。
func (l *Lobby) Ready(token string) error {
	return l.ready(token, 0)
}

// ready は対戦形式と参加権を同じロック内で確定し、形式の異なる待機者を混在させない。
func (l *Lobby) ready(token string, mode byte) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.notifyTCPLocked()
	s := l.sessions[token]
	if s == nil {
		return ErrSession
	}
	if l.closed {
		return ErrState
	}
	if mode > 5 || (mode != 0 && !s.isTCP) || (l.maps != nil && !l.maps.accepts(mode)) {
		return ErrState
	}
	s.seen = time.Now()
	if s.isTCP {
		// 予約確定後はReadyの再指定を拒否し、同じ参加者を別試合の対象へ戻さない。
		if s.state == "preparing" {
			return ErrState
		}
		if s.state == "assigned" {
			return ErrState
		}
		if s.state == "playing" {
			return ErrState
		}
	}
	if s.state == "queued" || s.state == "preparing" || s.state == "assigned" || s.state == "playing" {
		if s.mode != mode {
			return ErrState
		}
		return nil
	}
	if s.match != "" {
		l.detachLocked(s)
	}
	join, err := secret(16)
	if err != nil {
		return errors.New("credential generation failed")
	}
	s.join = join
	// 同じ試合への補充でも、再Readyでは参加者IDを更新して参加権の世代を分ける。
	// 取消済みの参加権に対する遅延LEFT/JOINで、新しい参加状態を変更させない。
	l.next++
	s.member = strconv.FormatUint(l.next, 10)
	s.state = "queued"
	s.mode = mode
	if s.isTCP {
		l.recordLocked("ready", s, "", "", nil)
	}
	s.detail = ""
	if s.isTCP {
		// Readyを受理した順に追加する。以後の予約確定も同じmutexの下で行う。
		l.markTCPChangedLocked(s)
		l.tcpQueue[token] = l.tcpModes[mode].PushBack(tcpWaiter{session: s, order: l.next, readyAt: time.Now()})
	} else {
		l.queue = append(l.queue, token)
	}
	l.dispatchLocked()
	return nil
}

// Cancelは待機・参加準備を取り消す。戦闘中や、確定済みのTCP予約は取消対象にしない。
func (l *Lobby) Cancel(token string) error { return l.leave(token, false) }

// Leaveは明示的な退出として参加権を解除する。Cancelと異なり、戦闘中の退出も受け付ける。
func (l *Lobby) Leave(token string) error { return l.leave(token, true) }

// leaveは取消と退出の共通処理。待機列と試合から対象を外した後、空き枠への割り当てを再評価する。
func (l *Lobby) leave(token string, playing bool) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.notifyTCPLocked()
	s := l.sessions[token]
	if s == nil {
		return ErrSession
	}
	if !playing {
		// 通常のCancelから、進行中の戦闘への参加を解除することはできない。
		if s.state == "playing" {
			return ErrState
		}
		if s.isTCP {
			// TCPの取消と予約確定が競合した場合、先に確定した予約を取消で崩さない。
			if s.state == "preparing" {
				return ErrState
			}
			if s.state == "assigned" {
				return ErrState
			}
		}
	}
	s.seen = time.Now()
	if s.state == "queued" {
		if s.isTCP {
			l.recordLocked("cancel", s, "", "", nil)
			l.removeTCPQueuedLocked(token)
		}
	}
	if s.state == "queued" {
		filtered := l.queue[:0]
		for _, queued := range l.queue {
			if queued != token {
				filtered = append(filtered, queued)
			}
		}
		l.queue = filtered
	}
	l.markTCPChangedLocked(s)
	l.detachLocked(s)
	s.state = "idle"
	s.detail = ""
	l.dispatchLocked()
	return nil
}

// detachLockedはワーカーの参加権取消を確認して試合との関連を外す。取消を確認できなければ試合全体を終了する。
func (l *Lobby) detachLocked(s *session) {
	if m := l.matches[s.match]; m != nil {
		if m.worker != nil {
			ctx, cancel := context.WithTimeout(l.ctx, l.cfg.CommandTimeout)
			err := m.worker.Revoke(ctx, s.member)
			cancel()
			if err != nil {
				l.finishLocked(m, "idle", "")
				return
			}
		}
		delete(m.members, s.member)
		// 開始後に全員が明示退出しても、無人になった後の60秒猶予はC++ワーカーが管理する。
		// HTTP側から先にRESETせず、ワーカーの終了通知を待つ。
		if len(m.members) == 0 && !m.started {
			l.finishLocked(m, "idle", "")
		}
	}
	s.match = ""
	if s.isTCP {
		if s.peer == nil {
			delete(l.sessions, s.token)
		}
	}
}

// Rejoinは以前の試合との関連が残る参加者を再登録する。開始済み試合では過去にJOINした参加者だけを認める。
func (l *Lobby) Rejoin(token string) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.notifyTCPLocked()
	s := l.sessions[token]
	if s == nil {
		return ErrSession
	}
	s.seen = time.Now()
	m := l.matches[s.match]
	if m == nil {
		return ErrState
	}
	if m.worker == nil {
		return ErrState
	}
	p := m.members[s.member]
	if p == nil {
		return ErrState
	}
	if m.started && !p.joined {
		// 開始済みの試合には、過去にJOINした参加者だけが戻れる。
		return ErrState
	}
	if p.active {
		return nil
	}
	if active(m) >= m.capacity {
		return ErrState
	}
	if err := l.admitLocked(m, p); err != nil {
		return err
	}
	return nil
}

// activeは試合の参加枠を現在占有している人数を数える。まだUDP接続していない割り当て済み参加者も含む。
func active(m *match) int {
	n := 0
	for _, p := range m.members {
		if p.active {
			n++
		}
	}
	return n
}

// popLockedはHTTP待機列から先頭の有効なセッションを取り出す。削除済み・待機解除済みの項目は読み飛ばす。
func (l *Lobby) popLocked() *session {
	for len(l.queue) > 0 {
		token := l.queue[0]
		l.queue = l.queue[1:]
		s := l.sessions[token]
		if s != nil && s.state == "queued" {
			return s
		}
	}
	return nil
}

// pendingLockedはHTTP側でqueuedになっている人数を数える。別の予約方式を使うTCP参加者は含めない。
func (l *Lobby) pendingLocked() int {
	n := 0
	for _, token := range l.queue {
		if s := l.sessions[token]; s != nil && s.state == "queued" && !s.isTCP {
			n++
		}
	}
	return n
}

// dispatchLockedはHTTP試合の開始前の空き枠を補充し、必要人数が残れば新規試合を予約する。最後にTCPの予約も評価する。
func (l *Lobby) dispatchLocked() {
	// HTTPの既存補充処理を維持し、その後でTCPの開始前補充と新規予約を評価する。
	defer l.dispatchTCPLocked()
	if l.closed {
		return
	}
	for _, m := range l.matches {
		if m.started {
			// 開始済みの試合へ新しい待機者を補充しない。
			continue
		}
		if m.isTCP {
			// TCPの待機列・通知はdispatchTCPLockedが処理する。
			continue
		}
		for active(m) < m.capacity {
			s := l.popLocked()
			if s == nil {
				break
			}
			p := &participant{session: s, active: true}
			s.match = m.id
			s.state = "preparing"
			m.members[s.member] = p
			if m.worker != nil {
				if l.admitLocked(m, p) != nil {
					ctx, cancel := context.WithTimeout(l.ctx, l.cfg.CommandTimeout)
					err := m.worker.Revoke(ctx, s.member)
					cancel()
					if err != nil {
						l.finishLocked(m, "idle", "")
						break
					}
					delete(m.members, s.member)
					s.match = ""
					s.state = "idle"
					break
				}
			}
		}
	}
	for l.matchPolicyReadyLocked() && l.networkPolicyReadyLocked() && len(l.matches)+l.replaySaving < l.cfg.MaxMatches && l.pendingLocked() >= l.cfg.Threshold && l.canReserveModeLocked(0) {
		id, err := secret(16)
		if err != nil {
			return
		}
		ctx, cancel := context.WithTimeout(l.ctx, l.cfg.PrepareTimeout)
		m := &match{capacity: l.cfg.Capacity, id: id, members: map[string]*participant{}, cancel: cancel}
		m.networkPolicy = l.reservedNetworkPolicyLocked()
		l.matches[id] = m
		for active(m) < m.capacity {
			s := l.popLocked()
			if s == nil {
				break
			}
			s.match = id
			s.state = "preparing"
			p := &participant{session: s, active: true, initial: true}
			m.members[s.member] = p
			m.initial = append(m.initial, p)
		}
		spec := Spec{MapID: l.selectedMap(), MatchID: id, Initial: len(m.initial), Capacity: l.cfg.Capacity, Wait: l.cfg.Wait, Extension: l.cfg.Extension, Load: l.cfg.Load}
		l.wg.Add(1)
		go l.allocate(ctx, m, spec)
	}
}

// allocateはロビーロックの外でワーカーの準備完了を待ち、予約がまだ有効なら初期参加者から順に参加権を登録する。
func (l *Lobby) allocate(ctx context.Context, m *match, spec Spec) {
	defer l.wg.Done()
	if m.networkPolicy != nil && m.networkPolicy.AOI != nil {
		aoi := *m.networkPolicy.AOI
		spec.AOI = &aoi
	}
	// プロセス起動やSSH接続は時間がかかるため、Lobby.muを持たずに待つ。
	// 完了後にロックを取り直し、その間に予約が取り消されていないか確認する。
	w, err := l.provider.Acquire(ctx, spec)
	settingsFailed := false
	if err == nil && m.networkPolicy != nil {
		applyCtx, cancel := context.WithTimeout(ctx, l.cfg.CommandTimeout)
		err = applyReservedNetworkPolicy(applyCtx, w, m.id, m.networkPolicy)
		settingsFailed = err != nil
		cancel()
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.notifyTCPLocked()
	if l.closed || l.matches[m.id] != m {
		if w != nil {
			l.releaseLocked(w, m.id, nil)
		}
		return
	}
	if err != nil {
		if w != nil {
			l.releaseLocked(w, m.id, nil)
		}
		detail := ""
		if m.isTCP {
			// TCPは失敗理由をpushする。再Readyは本人の操作に委ね、自動再投入しない。
			detail = "battle server allocation failed"
			if settingsFailed {
				detail = "battle server network settings not confirmed; no players admitted"
			}
		}
		l.finishLocked(m, "idle", detail)
		l.dispatchLocked()
		return
	}
	m.worker = w
	// 初期参加者を先に登録し、TCPの追加参加者もReady順を保って登録する。
	ordered := append([]*participant(nil), m.initial...)
	if m.isTCP {
		ordered = append(ordered, m.pendingAdmissions...)
		m.pendingAdmissions = nil
	} else {
		for _, p := range m.members {
			isInitial := false
			for _, initial := range m.initial {
				if p == initial {
					isInitial = true
					break
				}
			}
			if !isInitial {
				ordered = append(ordered, p)
			}
		}
	}
	for _, p := range ordered {
		if m.members[p.session.member] != p {
			continue
		}
		if l.admitLocked(m, p) != nil {
			detail := ""
			if m.isTCP {
				detail = "battle server admission failed"
			}
			l.finishLocked(m, "idle", detail)
			break
		}
	}
	l.dispatchLocked()
}

// admitLockedはADMIT応答を確認してから参加枠を有効にし、UDP接続待ちの期限計測を開始する。
func (l *Lobby) admitLocked(m *match, p *participant) error {
	ctx, cancel := context.WithTimeout(l.ctx, l.cfg.CommandTimeout)
	defer cancel()
	if err := m.worker.Admit(ctx, p.session.member, p.session.join, p.initial); err != nil {
		return errors.New("worker admission failed")
	}
	l.markTCPChangedLocked(p.session)
	p.active = true
	p.assigned = time.Now()
	p.session.state = "assigned"
	if m.started {
		p.session.state = "playing"
	}
	return nil
}

// finishLockedは対象試合を一度だけ除去し、関連セッションの状態更新とワーカーの非同期解放を行う。
func (l *Lobby) finishLocked(m *match, state, detail string) {
	if l.matches[m.id] != m {
		return
	}
	kind := "stopped"
	if state == "result" {
		kind = "end"
	}
	l.recordLocked(kind, nil, m.id, "", nil)
	delete(l.matches, m.id)
	m.cancel()
	for _, p := range m.members {
		s := p.session
		if s.match == m.id {
			l.markTCPChangedLocked(s)
			s.match = ""
			s.state = state
			s.detail = detail
			// 戦闘への移行中だけ保護していたTCPセッションは、試合終了で所有先を失う。
			if s.isTCP {
				if s.peer == nil {
					delete(l.sessions, s.token)
				}
			}
		}
	}
	if m.worker != nil {
		l.releaseLocked(m.worker, m.id, m.replayTokens)
	}
}

// releaseLockedはRESET応答待ちでロビーを止めないよう、別goroutineでワーカーを返却する。終了時はwgで回収する。
func (l *Lobby) releaseLocked(w Worker, matchID string, replayTokens map[string]bool) {
	isSavingReplay := l.cfg.ReplayDirectory != "" && len(replayTokens) != 0
	if isSavingReplay {
		l.replaySaving++
	}
	l.wg.Add(1)
	go func() {
		defer l.wg.Done()
		if isSavingReplay {
			defer func() {
				l.mu.Lock()
				defer l.mu.Unlock()
				l.replaySaving--
				l.dispatchLocked()
				l.notifyTCPLocked()
			}()
		}
		l.archiveReplay(w, matchID, replayTokens)
		if l.traffic != nil {
			captureCtx, stop := context.WithTimeout(context.Background(), 7*time.Second)
			l.traffic.beforeRelease(captureCtx, matchID)
			stop()
		}
		ctx, cancel := context.WithTimeout(context.Background(), l.cfg.CommandTimeout)
		defer cancel()
		_ = l.provider.Release(ctx, w)
	}()
}

// eventsはワーカー通知と定期タイマーを受け取り、戦闘状態と参加・セッション期限を更新する。
func (l *Lobby) events() {
	defer l.wg.Done()
	interval := l.cfg.AssignmentTimeout / 4
	if interval > 100*time.Millisecond {
		interval = 100 * time.Millisecond
	}
	if interval < time.Millisecond {
		interval = time.Millisecond
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-l.ctx.Done():
			return
		case now := <-ticker.C:
			l.expire(now)
		case e, ok := <-l.provider.Events():
			if !ok {
				return
			}
			l.handle(e)
		}
	}
}

// handleは試合IDと参加者IDでイベントの対象を特定する。JOIN/LEFT/START/RESULTに従って状態を反映する。
func (l *Lobby) handle(e Event) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m := l.matches[e.MatchID]
	// 解放済みの試合から遅れて届いた通知は、新しい試合へ適用しない。
	if m == nil {
		return
	}
	switch e.Kind {
	case "KILL", "CHAT", "RESPAWN", "RING", "FORFEIT":
		l.recordBattleLocked(m, e)
		return
	}
	defer l.notifyTCPLocked()
	switch e.Kind {
	case "JOIN":
		if p := m.members[e.MemberID]; p != nil {
			l.markTCPChangedLocked(p.session)
			if !p.connected {
				l.recordLocked("join", p.session, m.id, "", nil)
			}
			if m.replayTokens == nil {
				m.replayTokens = make(map[string]bool)
			}
			m.replayTokens[replayTokenHash(replayViewToken(p.session.join))] = true
			p.active = true
			p.joined = true
			p.connected = true
			p.session.state = "assigned"
			if m.started {
				p.session.state = "playing"
			} else if p.session.isTransferred {
				// TCP切断／成功申告より遅れて届いたJOINでも、playingをassignedへ戻さない。
				p.session.state = "playing"
			}
		}
	case "LEFT":
		if p := m.members[e.MemberID]; p != nil {
			if p.connected {
				l.recordLocked("left", p.session, m.id, "", nil)
			}
			l.markTCPChangedLocked(p.session)
			p.active = false
			p.connected = false
			p.session.state = "idle"
		}
	case "START":
		if !m.started {
			l.recordLocked("start", nil, m.id, "", nil)
		}
		m.started = true
		if m.isTCP && l.matchBotRunner(m.mode) != nil {
			log.Printf("%s match started: mode=%d players=%d", l.botLogPrefix(m.mode), m.mode, active(m))
		}
		for _, p := range m.members {
			l.markTCPChangedLocked(p.session)
			if p.active && p.joined {
				p.session.state = "playing"
			} else {
				p.active = false
				p.session.state = "idle"
				if !p.joined {
					delete(m.members, p.session.member)
					p.session.match = ""
					if p.session.isTCP {
						if p.session.peer == nil {
							delete(l.sessions, p.session.token)
						}
					}
				}
			}
		}
	case "CANCEL", "DEAD":
		detail := ""
		if m.isTCP {
			if m.worker == nil {
				detail = "battle server allocation failed"
			}
		}
		l.finishLocked(m, "idle", detail)
	case "RESULT":
		l.finishLocked(m, "result", safeDetail(e.Detail))
	}
	l.dispatchLocked()
}

// isAssignmentExpiredは割当て済みの参加権が、期限内にUDP戦闘サーバーへ接続しなかったかを返す。
func (l *Lobby) isAssignmentExpired(_p *participant, _now time.Time) bool {
	if !_p.active {
		return false // 試合の枠を占有していないので期限の対象外。
	}
	if _p.connected {
		return false // バトルへ接続済みなので期限切れではない。
	}
	if _p.assigned.IsZero() {
		// 割当て前の参加者には期限がない。
		return false
	}
	return _now.Sub(_p.assigned) >= l.cfg.AssignmentTimeout
}

// expireAssignmentLockedは期限切れの参加権を失効させ、本人をidleへ戻す。
func (l *Lobby) expireAssignmentLocked(_p *participant) {
	l.markTCPChangedLocked(_p.session)
	if !_p.joined {
		l.detachLocked(_p.session)
	} else {
		_p.active = false
	}
	_p.session.state = "idle"
	_p.session.detail = ""

	if _p.session.isTCP {
		// 成功申告だけでJOIN未確認のまま残った参加権も、通常の参加期限で失効する。
		_p.session.detail = "battle connection timed out"
		_p.session.isTransferred = false
	}
}

// isSessionExpiredは試合にもTCP接続にも属さない、長く使われていないセッションかを返す。
func (l *Lobby) isSessionExpired(_s *session, _now time.Time) bool {
	if _s.peer != nil {
		// TCPで接続中のプレイヤーは、HTTPのポーリングをしなくてもTTL削除しない。
		return false
	}
	if _s.match != "" {
		// 関連する戦闘があるセッションは、未接続でもTTL削除しない。
		return false
	}
	if _s.isTCP {
		// 通知先も所属試合もないTCPセッションにはHTTP用TTLを適用しない。
		return true
	}

	isInactiveState := false
	if _s.state == "idle" {
		isInactiveState = true
	} else if _s.state == "result" {
		isInactiveState = true
	}
	if !isInactiveState {
		return false // 待機中・結果表示以外（試合中など）のセッションは期限切れにしない。
	}

	// 未使用でも有効期間内なら、そのまま保持する。
	return _now.Sub(_s.seen) >= l.cfg.SessionTTL
}

// expireは期限内に戦闘接続しなかった参加権と、試合にもTCP接続にも属さない古いセッションを整理する。
func (l *Lobby) expire(now time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	defer l.broadcastTCPCountsLocked(now)
	defer l.notifyTCPLocked()
	if l.closed {
		return
	}

	for _, m := range l.matches {
		for _, p := range m.members {
			if l.isAssignmentExpired(p, now) {
				l.expireAssignmentLocked(p)
			}
		}
	}

	for token, s := range l.sessions {
		if l.isSessionExpired(s, now) {
			delete(l.sessions, token)
		}
	}
	l.dispatchLocked()
}

// safeDetailは結果詳細の空白を1行に正規化し、HTTP状態応答へ含める長さを最大60KiBに制限する。
func safeDetail(s string) string {
	s = strings.Join(strings.Fields(s), " ")
	if len(s) > 60*1024 {
		s = s[:60*1024]
	}
	return s
}

// Closeは新規予約を止め、試合の解放と進行中の非同期処理を待ってからProviderを閉じる。
func (l *Lobby) Close() error {
	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return nil
	}
	l.closed = true
	for _, m := range l.matches {
		l.finishLocked(m, "idle", "")
	}
	l.cancel()
	l.mu.Unlock()
	l.wg.Wait()
	return l.provider.Close()
}

// validHostは通知先に使えるIPアドレスまたは限定した文字種のホスト名かを確認し、空白や改行の混入を拒否する。
func validHost(h string) bool {
	return h != "" && !strings.ContainsAny(h, " \t\r\n") && (net.ParseIP(h) != nil || strings.IndexFunc(h, func(r rune) bool {
		return !(r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' || r == '.' || r == '-')
	}) == -1)
}
