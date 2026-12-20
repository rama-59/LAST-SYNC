// セッション、待機列、試合の割り当てと状態遷移を検証するテスト。

// ワーカーをテスト用実装に置き換え、待機列・参加権・期限切れ・HTTP窓口の状態遷移を検証する。
// 準備完了やイベント到着の時点を制御して、取消や再参加との競合も再現する。
package lobby

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"
)

type fakeWorker struct {
	mu            sync.Mutex
	admitted      map[string]string
	fail          bool
	order         []string
	initial       map[string]bool
	failRevoke    bool
	revokeWait    <-chan struct{}
	revokeStarted chan struct{}
}

func (w *fakeWorker) Endpoint() (string, int) { return "127.0.0.1", 27015 }

// Admitは参加許可の内容と順番を記録し、設定に応じて登録失敗を再現する。
func (w *fakeWorker) Admit(_ context.Context, m, t string, initial bool) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.fail {
		return errors.New("failed")
	}
	w.admitted[m] = t
	w.order = append(w.order, m)
	if w.initial == nil {
		w.initial = map[string]bool{}
	}
	w.initial[m] = initial
	return nil
}

// TestAssignmentTimeoutAndSessionBoundsは参加未確認の割り当てが期限切れで解除され、セッション数上限と未使用期限も適用されることを確認する。
func TestAssignmentTimeoutAndSessionBounds(t *testing.T) {
	cfg := DefaultConfig()
	cfg.Capacity = 2
	cfg.Load = 0
	cfg.AssignmentTimeout = 20 * time.Millisecond
	cfg.SessionTTL = time.Hour
	cfg.MaxSessions = 2
	l, p := setupConfig(t, cfg)
	a, b := sessionToken(t, l), sessionToken(t, l)
	if _, err := l.NewSession(); err == nil {
		t.Fatal("session limit ignored")
	}
	_ = l.Ready(a)
	_ = l.Ready(b)
	receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	l.expire(time.Now().Add(time.Second))
	stateIs(t, l, a, "idle")
	stateIs(t, l, b, "idle")
	if l.Rejoin(a) == nil {
		t.Fatal("expired admission can rejoin")
	}
	select {
	case <-p.released:
	case <-time.After(time.Second):
		t.Fatal("unjoined match not reset")
	}
	l.expire(time.Now().Add(2 * time.Hour))
	if _, err := l.State(a); !errors.Is(err, ErrSession) {
		t.Fatal("idle session did not expire")
	}
	sessionToken(t, l)
}

// TestInitialCohortOrderAndCancellationは準備中の取消・補充があっても、初期参加者の登録順と初期参加フラグが保たれることを確認する。
func TestInitialCohortOrderAndCancellation(t *testing.T) {
	l, p := setup(t, 4)
	a, b, c := sessionToken(t, l), sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	spec := receiveSpec(t, p)
	if spec.Initial != 2 {
		t.Fatal("wrong initial reservation count")
	}
	_ = l.Ready(c)
	_ = l.Cancel(a)
	p.gate <- nil
	stateIs(t, l, b, "assigned")
	stateIs(t, l, c, "assigned")
	bm, cm := member(l, b), member(l, c)
	p.worker.mu.Lock()
	defer p.worker.mu.Unlock()
	if len(p.worker.order) != 2 || p.worker.order[0] != bm || p.worker.order[1] != cm || !p.worker.initial[bm] || p.worker.initial[cm] {
		t.Fatal("initial cohort order/flag incorrect after cancel")
	}
}

// TestInitialCohortIncludesWholeWaitingBatchはHTTP側では空き枠の発生時、Thresholdを超える待機者もCapacity内なら初期参加者へ含めることを確認する。
func TestInitialCohortIncludesWholeWaitingBatch(t *testing.T) {
	l, p := setup(t, 4)
	a, b := sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	first := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	l.handle(Event{MatchID: first.MatchID, Kind: "JOIN", MemberID: member(l, a)})
	l.handle(Event{MatchID: first.MatchID, Kind: "START"})
	waiting := []string{sessionToken(t, l), sessionToken(t, l), sessionToken(t, l)}
	for _, s := range waiting {
		_ = l.Ready(s)
		stateIs(t, l, s, "queued")
	}
	l.handle(Event{MatchID: first.MatchID, Kind: "RESULT"})
	second := receiveSpec(t, p)
	if second.Initial != 3 {
		t.Fatalf("initial cohort %d, expected whole batch of3", second.Initial)
	}
	p.gate <- nil
	for _, s := range waiting {
		stateIs(t, l, s, "assigned")
	}
}

// TestStaleMemberEventAfterCancelAndReadyは再Readyで参加者IDと秘密値が更新され、旧参加者へのLEFT通知が現在の予約を壊さないことを確認する。
func TestStaleMemberEventAfterCancelAndReady(t *testing.T) {
	l, p := setup(t, 2)
	a, b := sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	spec := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	oldMember := member(l, a)
	oldState, _ := l.State(a)
	_ = l.Cancel(a)
	_ = l.Ready(a)
	stateIs(t, l, a, "assigned")
	newState, _ := l.State(a)
	if member(l, a) == oldMember || strings.Fields(oldState)[3] == strings.Fields(newState)[3] {
		t.Fatal("new Ready reused admission credentials")
	}
	l.handle(Event{MatchID: spec.MatchID, Kind: "LEFT", MemberID: oldMember})
	stateIs(t, l, a, "assigned")
}

// Revokeは取消完了をチャネルで遅延させ、ACK待ちと失敗時の処理を再現する。
func (w *fakeWorker) Revoke(ctx context.Context, m string) error {
	w.mu.Lock()
	gate, started, fail := w.revokeWait, w.revokeStarted, w.failRevoke
	w.mu.Unlock()
	if started != nil {
		started <- struct{}{}
	}
	if fail {
		return errors.New("revoke acknowledgement missing")
	}
	if gate != nil {
		select {
		case <-gate:
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	delete(w.admitted, m)
	return nil
}

// TestCancelBackfillWaitsForRevokeAndFailureResetsは取消完了のACK前に補充せず、取消失敗なら試合を解放して待機者を残すことを確認する。
func TestCancelBackfillWaitsForRevokeAndFailureResets(t *testing.T) {
	for _, fail := range []bool{false, true} {
		t.Run(fmt.Sprint(fail), func(t *testing.T) {
			l, p := setup(t, 2)
			a, b, c := sessionToken(t, l), sessionToken(t, l), sessionToken(t, l)
			_ = l.Ready(a)
			_ = l.Ready(b)
			receiveSpec(t, p)
			p.gate <- nil
			stateIs(t, l, a, "assigned")
			_ = l.Ready(c)
			cm := member(l, c)
			gate := make(chan struct{})
			started := make(chan struct{}, 1)
			p.worker.mu.Lock()
			p.worker.revokeWait = gate
			p.worker.revokeStarted = started
			p.worker.failRevoke = fail
			p.worker.mu.Unlock()
			done := make(chan error, 1)
			go func() { done <- l.Cancel(a) }()
			select {
			case <-started:
			case <-time.After(time.Second):
				t.Fatal("revoke not requested")
			}
			if !fail {
				select {
				case <-done:
					t.Fatal("cancel returned before cleanup acknowledgement")
				default:
				}
				p.worker.mu.Lock()
				_, admitted := p.worker.admitted[cm]
				p.worker.mu.Unlock()
				if admitted {
					t.Fatal("backfilled before cleanup acknowledgement")
				}
				close(gate)
			}
			select {
			case err := <-done:
				if err != nil {
					t.Fatal(err)
				}
			case <-time.After(time.Second):
				t.Fatal("cancel did not finish")
			}
			if fail {
				stateIs(t, l, b, "idle")
				stateIs(t, l, c, "queued")
				select {
				case <-p.released:
				case <-time.After(time.Second):
					t.Fatal("failed revoke did not reset worker")
				}
			} else {
				stateIs(t, l, c, "assigned")
			}
		})
	}
}

type fakeProvider struct {
	events   chan Event
	requests chan Spec
	gate     chan error
	released chan Worker
	worker   *fakeWorker
}

// Acquireは要求条件をテスト側へ渡し、gateで準備完了または失敗のタイミングを制御する。
func (p *fakeProvider) Acquire(ctx context.Context, s Spec) (Worker, error) {
	select {
	case p.requests <- s:
	case <-ctx.Done():
		return nil, ctx.Err()
	}
	select {
	case err := <-p.gate:
		if err != nil {
			return nil, err
		}
		return p.worker, nil
	case <-ctx.Done():
		return nil, ctx.Err()
	}
}
func (p *fakeProvider) Release(_ context.Context, w Worker) error {
	p.released <- w
	return nil
}
func (p *fakeProvider) Events() <-chan Event { return p.events }
func (p *fakeProvider) Close() error         { return nil }
func setup(t *testing.T, capacity int) (*Lobby, *fakeProvider) {
	cfg := DefaultConfig()
	cfg.Capacity = capacity
	return setupConfig(t, cfg)
}

// setupConfigは指定条件のロビーと模擬Providerを作り、テスト終了時のCloseを登録する。
func setupConfig(t *testing.T, cfg Config) (*Lobby, *fakeProvider) {
	t.Helper()
	p := &fakeProvider{make(chan Event, 100), make(chan Spec, 100), make(chan error, 100), make(chan Worker, 100), &fakeWorker{admitted: map[string]string{}}}
	l, err := New(cfg, p)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })
	return l, p
}
func sessionToken(t *testing.T, l *Lobby) string {
	t.Helper()
	s, err := l.NewSession()
	if err != nil {
		t.Fatal(err)
	}
	return s
}

// stateIsは非同期状態更新を最大2秒待ち、接続情報を除いた状態名を照合する。
func stateIs(t *testing.T, l *Lobby, s, prefix string) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		v, e := l.State(s)
		if e == nil && (v == prefix || strings.HasPrefix(v, prefix+" ")) {
			return
		}
		time.Sleep(time.Millisecond)
	}
	v, _ := l.State(s)
	t.Fatalf("wanted %q state, got %q", prefix, strings.Fields(v)[0])
}

// receiveSpecはワーカー取得要求を期限付きで待ち、予約人数などを検査するためのSpecを返す。
func receiveSpec(t *testing.T, p *fakeProvider) Spec {
	t.Helper()
	select {
	case s := <-p.requests:
		return s
	case <-time.After(time.Second):
		t.Fatal("no allocation")
		return Spec{}
	}
}
func member(l *Lobby, s string) string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.sessions[s].member
}

// TestQueueReadinessAdmissionAndResultは人数到達から準備・割り当て・開始・結果通知までを通し、未参加者を戦闘開始時に除外することを確認する。
func TestQueueReadinessAdmissionAndResult(t *testing.T) {
	l, p := setup(t, 3)
	a, b := sessionToken(t, l), sessionToken(t, l)
	if !hexToken(a, 64) || a == b {
		t.Fatal("invalid session secrets")
	}
	_ = l.Ready(a)
	stateIs(t, l, a, "queued")
	select {
	case <-p.requests:
		t.Fatal("premature allocation")
	default:
	}
	_ = l.Ready(b)
	spec := receiveSpec(t, p)
	stateIs(t, l, a, "preparing")
	stateIs(t, l, b, "preparing")
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	state, _ := l.State(a)
	parts := strings.Fields(state)
	if len(parts) != 5 || !hexToken(parts[3], 32) || parts[4] != spec.MatchID {
		t.Fatal("invalid assignment")
	}
	p.events <- Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: member(l, a)}
	p.events <- Event{MatchID: spec.MatchID, Kind: "START"}
	stateIs(t, l, a, "playing")
	stateIs(t, l, b, "idle")
	if err := l.Rejoin(b); !errors.Is(err, ErrState) {
		t.Fatal("never-connected admission rejoined started match")
	}
	p.events <- Event{MatchID: spec.MatchID, Kind: "RESULT", Detail: "1:2:3:1\n 2:0:4:0"}
	stateIs(t, l, a, "result")
	stateIs(t, l, b, "idle")
	result, _ := l.State(a)
	if result != "result 1:2:3:1 2:0:4:0" {
		t.Fatal("result mismatch")
	}
	select {
	case <-p.released:
	case <-time.After(time.Second):
		t.Fatal("not released")
	}
	if err := l.Leave(a); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, a, "idle")
}

// TestAllExplicitLeavesWaitForWorkerResultは開始後に全員が退出しても、ワーカーから結果が届く前に試合を解放しないことを確認する。
func TestAllExplicitLeavesWaitForWorkerResult(t *testing.T) {
	l, p := setup(t, 2)
	a, b := sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	spec := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	l.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: member(l, a)})
	l.handle(Event{MatchID: spec.MatchID, Kind: "JOIN", MemberID: member(l, b)})
	l.handle(Event{MatchID: spec.MatchID, Kind: "START"})
	if err := l.Leave(a); err != nil {
		t.Fatal(err)
	}
	if err := l.Leave(b); err != nil {
		t.Fatal(err)
	}
	l.mu.Lock()
	retained := l.matches[spec.MatchID] != nil
	l.mu.Unlock()
	if !retained {
		t.Fatal("explicit Leave bypassed C++ empty grace")
	}
	select {
	case <-p.released:
		t.Fatal("worker released before RESULT")
	default:
	}
	l.handle(Event{MatchID: spec.MatchID, Kind: "RESULT"})
	select {
	case <-p.released:
	case <-time.After(time.Second):
		t.Fatal("worker not released after RESULT")
	}
}

// TestFailureReturnsIdleWithoutRequeueは準備または参加許可に失敗した利用者をidleへ戻し、本人の操作なしで再予約しないことを確認する。
func TestFailureReturnsIdleWithoutRequeue(t *testing.T) {
	for _, admitFailure := range []bool{false, true} {
		t.Run(fmt.Sprint(admitFailure), func(t *testing.T) {
			l, p := setup(t, 2)
			a, b := sessionToken(t, l), sessionToken(t, l)
			_ = l.Ready(a)
			_ = l.Ready(b)
			receiveSpec(t, p)
			p.worker.fail = admitFailure
			if admitFailure {
				p.gate <- nil
			} else {
				p.gate <- errors.New("launch failed")
			}
			stateIs(t, l, a, "idle")
			stateIs(t, l, b, "idle")
			select {
			case <-p.requests:
				t.Fatal("automatically requeued")
			default:
			}
		})
	}
}

// TestPrestartVacancyAndExplicitCancelはHTTP試合の開始前の補充・再参加・取消を確認し、明示取消後の参加権では再参加できないことを確認する。
func TestPrestartVacancyAndExplicitCancel(t *testing.T) {
	l, p := setup(t, 2)
	a, b, c := sessionToken(t, l), sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	spec := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	_ = l.Ready(c)
	stateIs(t, l, c, "queued")
	p.events <- Event{MatchID: spec.MatchID, Kind: "LEFT", MemberID: member(l, a)}
	stateIs(t, l, a, "idle")
	stateIs(t, l, c, "assigned")
	if l.Rejoin(a) == nil {
		t.Fatal("rejoined full match")
	}
	if err := l.Cancel(c); err != nil {
		t.Fatal(err)
	}
	if err := l.Rejoin(a); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, a, "assigned")
	if err := l.Cancel(a); err != nil {
		t.Fatal(err)
	}
	if l.Rejoin(a) == nil {
		t.Fatal("cancelled credential rejoined")
	}
	_ = l.Cancel(b)
	stateIs(t, l, b, "idle")
	select {
	case <-p.released:
	case <-time.After(time.Second):
		t.Fatal("empty match not reset")
	}
}

// TestPlayingRejoinAndStaleEventsは参加済みプレイヤーの再参加でトークンを維持し、旧試合の遅延RESULTが新しい試合へ影響しないことを確認する。
func TestPlayingRejoinAndStaleEvents(t *testing.T) {
	l, p := setup(t, 2)
	a, b := sessionToken(t, l), sessionToken(t, l)
	_ = l.Ready(a)
	_ = l.Ready(b)
	first := receiveSpec(t, p)
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	old, _ := l.State(a)
	p.events <- Event{MatchID: first.MatchID, Kind: "JOIN", MemberID: member(l, a)}
	p.events <- Event{MatchID: first.MatchID, Kind: "START"}
	stateIs(t, l, a, "playing")
	p.events <- Event{MatchID: first.MatchID, Kind: "LEFT", MemberID: member(l, a)}
	stateIs(t, l, a, "idle")
	if err := l.Rejoin(a); err != nil {
		t.Fatal(err)
	}
	stateIs(t, l, a, "playing")
	now, _ := l.State(a)
	if strings.Fields(old)[3] != strings.Fields(now)[3] {
		t.Fatal("rejoin token changed")
	}
	p.events <- Event{MatchID: first.MatchID, Kind: "CANCEL"}
	stateIs(t, l, a, "idle")
	_ = l.Ready(a)
	_ = l.Ready(b)
	second := receiveSpec(t, p)
	if second.MatchID == first.MatchID {
		t.Fatal("match id reused")
	}
	p.gate <- nil
	stateIs(t, l, a, "assigned")
	l.handle(Event{MatchID: first.MatchID, Kind: "RESULT", Detail: "stale"})
	stateIs(t, l, a, "assigned")
}

// TestCancelDuringPreparationAndConcurrentReadyは同時Readyが重複割り当てを作らず、HTTPの準備中取消でidleへ戻せることを確認する。
func TestCancelDuringPreparationAndConcurrentReady(t *testing.T) {
	l, p := setup(t, 2)
	a, b := sessionToken(t, l), sessionToken(t, l)
	var wg sync.WaitGroup
	for i := 0; i < 40; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			_ = l.Ready(a)
			_ = l.Ready(b)
			_, _ = l.State(a)
		}()
	}
	wg.Wait()
	receiveSpec(t, p)
	_ = l.Cancel(a)
	_ = l.Cancel(b)
	stateIs(t, l, a, "idle")
	stateIs(t, l, b, "idle")
	select {
	case <-p.requests:
		t.Fatal("duplicate allocation")
	default:
	}
}

// TestHTTPAuthorizationMethodsAndTLSはHTTPの認証・メソッド・キャッシュ禁止・Origin拒否と、公開待受にTLSを要求する条件を確認する。
func TestHTTPAuthorizationMethodsAndTLS(t *testing.T) {
	l, _ := setup(t, 2)
	token := sessionToken(t, l)
	cases := []struct {
		method, path, auth string
		code               int
	}{{"GET", "/session", "", 405}, {"POST", "/session", "", 200}, {"GET", "/state", "", 401}, {"GET", "/state", "Bearer " + token, 200}, {"POST", "/ready", "Bearer " + token, 200}, {"POST", "/cancel", "Bearer " + token, 200}, {"GET", "/state?token=x", "Bearer " + token, 400}, {"POST", "/rejoin", "Bearer " + token, 409}}
	for _, c := range cases {
		r := httptest.NewRequest(c.method, c.path, nil)
		r.Header.Set("Authorization", c.auth)
		w := httptest.NewRecorder()
		l.Handler().ServeHTTP(w, r)
		if w.Code != c.code {
			t.Fatalf("%s %s code %d", c.method, c.path, w.Code)
		}
		if w.Header().Get("Cache-Control") != "no-store" {
			t.Fatal("missing no-store")
		}
	}
	r := httptest.NewRequest(http.MethodPost, "/session", nil)
	r.Header.Set("Origin", "https://untrusted.example")
	w := httptest.NewRecorder()
	l.Handler().ServeHTTP(w, r)
	if w.Code != 403 {
		t.Fatal("browser origin accepted")
	}
	for _, address := range []string{"0.0.0.0:8080", ":8080", "example.com:8080", "192.0.2.1:8080"} {
		if ValidateListen(address, "", "") == nil {
			t.Fatal("insecure remote accepted")
		}
	}
	for _, address := range []string{"127.0.0.1:8080", "[::1]:8080"} {
		if err := ValidateListen(address, "", ""); err != nil {
			t.Fatal(err)
		}
	}
	if err := ValidateListen("0.0.0.0:8080", "cert", "key"); err != nil {
		t.Fatal(err)
	}
}

// 実験人数は固定20人で拒否せず、運用設定のセッション予算と整合するかを確認する。
func TestExperimentalCapacity(t *testing.T) {
	for _, capacity := range []int{21, 100, 1000} {
		cfg := DefaultConfig()
		cfg.Capacity = capacity
		cfg.MaxSessions = capacity
		lobby, _ := setupConfig(t, cfg)
		if lobby.cfg.Capacity != capacity {
			t.Fatalf("capacity %d changed to %d", capacity, lobby.cfg.Capacity)
		}
	}
}

func TestLargeResultDetail(t *testing.T) {
	detail := ""
	for i := 0; i < 1000; i++ {
		detail += "1000:1:2:0 "
	}
	restored := safeDetail(detail)
	if len(restored) != len(detail)-1 {
		t.Fatalf("large result truncated: got %d want %d", len(restored), len(detail)-1)
	}
}
