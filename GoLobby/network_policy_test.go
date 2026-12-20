package lobby

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

func networkFixture(t *testing.T) (*NetworkPolicyStore, string) {
	t.Helper()
	path := filepath.Join(t.TempDir(), "network.jsonl")
	s, err := OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(s.Close)
	return s, path
}
func networkRequest(s *NetworkPolicyStore, id int, settings networkSettings) networkPolicyRequest {
	return networkPolicyRequest{ID: fmt.Sprintf("%032x", id), Instance: s.state.Instance, Revision: s.state.Revision, Settings: &settings}
}
func testNetworkSettings() networkSettings { return networkSettings{3, 90, 1.25, 125, 60} }
func TestNetworkPolicyStoppedPersistenceAndReplay(t *testing.T) {
	s, path := networkFixture(t)
	if s.state.Configured || s.state.Settings != nil {
		t.Fatal("unsaved settings replaced worker startup")
	}
	req := networkRequest(s, 1, testNetworkSettings())
	result, code := s.submit(req)
	if code != 200 || result.(networkPolicyResult).Status != "saved" || s.state.Revision != 2 {
		t.Fatal(result, code)
	}
	if _, code = s.submit(req); code != 200 {
		t.Fatal("retry rejected")
	}
	conflict := req.copy()
	conflict.Settings.Delay++
	if _, code = s.submit(conflict); code != 409 {
		t.Fatal("ID conflict accepted")
	}
	stale := req
	stale.ID = fmt.Sprintf("%032x", 2)
	if _, code = s.submit(stale); code != 409 {
		t.Fatal("stale revision accepted")
	}
	if _, err := OpenNetworkPolicy(path); err == nil {
		t.Fatal("second writer opened journal")
	}
	oldInstance := s.state.Instance
	s.Close()
	reopened, err := OpenNetworkPolicy(path)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.Close()
	if !reopened.state.Configured || *reopened.state.Settings != *req.Settings || reopened.state.Revision != 2 || reopened.state.Instance == oldInstance {
		t.Fatal("restart lost policy or reused process identity")
	}
	if _, code = reopened.submit(req); code != 200 {
		t.Fatal("committed request not idempotent after restart")
	}
	stale.Revision = 2
	if _, code = reopened.submit(stale); code != 409 {
		t.Fatal("previous process identity accepted")
	}
	unchanged := networkRequest(reopened, 3, *req.Settings)
	r, c := reopened.submit(unchanged)
	if c != 200 || r.(networkPolicyResult).Status != "unchanged" || reopened.state.Revision != 2 {
		t.Fatal("unchanged increased revision")
	}
	info, _ := os.Stat(path)
	if runtime.GOOS != "windows" && info.Mode().Perm() != 0600 {
		t.Fatal("policy journal permissions")
	}
}
func TestNetworkPolicyStrictAPIWithoutWorker(t *testing.T) {
	s, _ := networkFixture(t)
	l := &Lobby{}
	if err := l.SetNetworkPolicy(s); err != nil {
		t.Fatal(err)
	}
	a := &AdminEndpoint{lobby: l}
	call := func(method, path, body string) *httptest.ResponseRecorder {
		r := httptest.NewRequest(method, path, strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		if !a.handleNetworkPolicy(w, r) {
			t.Fatal("route not handled")
		}
		return w
	}
	if call("GET", "/v1/network-policy", "").Code != 200 {
		t.Fatal("stopped read unavailable")
	}
	data, _ := json.Marshal(networkRequest(s, 1, testNetworkSettings()))
	body := string(data)
	for _, bad := range []string{strings.Replace(body, `"expected_revision":1`, `"expected_revision":1,"expected_revision":2`, 1), strings.Replace(body, `"max_rewind_ms":125`, `"max_rewind_ms":125,"max_rewind_ms":100`, 1), strings.Replace(body, `"max_rewind_ms":125`, `"max_rewind_ms":null`, 1), strings.Replace(body, `"max_rewind_ms":125`, `"max_rewind_ms":501`, 1), strings.Replace(body, `"remote_correction_speed":1.25`, `"remote_correction_speed":-1`, 1), strings.Replace(body, `"snapshot_interval_ticks":3`, `"snapshot_interval_ticks":0`, 1), strings.Replace(body, `"max_rewind_ms":125,`, "", 1), strings.Replace(body, `"settings":`, `"command":"sh","settings":`, 1), "null"} {
		if w := call("POST", "/v1/network-policy", bad); w.Code != 400 {
			t.Fatal("invalid settings accepted", w.Code, w.Body.String())
		}
	}
	if w := call("POST", "/v1/network-policy", body); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	if call("GET", "/v1/network-policy-requests/"+strings.Repeat("0", 31)+"1", "").Code != 200 {
		t.Fatal("lookup unavailable")
	}
	if call("GET", "/v1/network-policy-requests/bad", "").Code != 400 || call("PUT", "/v1/network-policy", body).Code != 405 {
		t.Fatal("invalid operation accepted")
	}
	if len(l.matches) != 0 {
		t.Fatal("saving allocated a worker")
	}
}
func TestNetworkPolicyCorruptOrUncertainJournalFailsClosed(t *testing.T) {
	s, path := networkFixture(t)
	req := networkRequest(s, 1, testNetworkSettings())
	s.submit(req)
	saved := *s.state.Settings
	s.file.Close()
	changed := networkRequest(s, 2, networkSettings{6, 50, 2, 250, 100})
	if _, code := s.submit(changed); code != 503 || !s.failed || *s.state.Settings != saved {
		t.Fatal("uncertain write was applied")
	}
	if (&Lobby{networkPolicy: s}).networkPolicyReadyLocked() {
		t.Fatal("failed storage allows new reservations")
	}
	s.Close()
	f, _ := os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0600)
	f.WriteString(`{"request":`)
	f.Close()
	if recovered, err := OpenNetworkPolicy(path); err == nil {
		recovered.Close()
		t.Fatal("torn journal silently recovered")
	}
}

type policyWorker struct {
	*fakeWorker
	muPolicy         sync.Mutex
	settings         networkSettings
	revision         uint64
	reject           bool
	matchID          string
	admittedSettings []networkSettings
}

func (w *policyWorker) Admin(_ context.Context, method, path string, body []byte) (int, []byte, error) {
	w.muPolicy.Lock()
	defer w.muPolicy.Unlock()
	instance := strings.Repeat("a", 32)
	if method == "GET" {
		data, _ := json.Marshal(map[string]any{"instance_id": instance, "revision": w.revision, "settings": w.settings})
		return 200, data, nil
	}
	if w.reject {
		return 400, []byte(`{"error":"worker profile rejects settings"}`), nil
	}
	var req networkPolicyRequest
	if networkJSON(body, &req) != nil || req.Instance != instance || req.Revision != w.revision {
		return 409, []byte(`{}`), nil
	}
	status := "unchanged"
	if *req.Settings != w.settings {
		w.settings = *req.Settings
		w.revision++
		status = "applied"
	}
	data, _ := json.Marshal(map[string]any{"request_id": req.ID, "status": status, "state": map[string]any{"instance_id": instance, "revision": w.revision, "settings": w.settings}})
	return 200, data, nil
}
func (w *policyWorker) Admit(ctx context.Context, m, ticket string, initial bool) error {
	w.muPolicy.Lock()
	w.admittedSettings = append(w.admittedSettings, w.settings)
	w.muPolicy.Unlock()
	return w.fakeWorker.Admit(ctx, m, ticket, initial)
}

type policyProvider struct {
	*fakeProvider
	worker *policyWorker
}

func (w *policyWorker) AdminForMatch(ctx context.Context, matchID, method, path string, body []byte) (int, []byte, error) {
	w.muPolicy.Lock()
	current := w.matchID == matchID
	w.muPolicy.Unlock()
	if !current {
		return 409, []byte(`{}`), nil
	}
	return w.Admin(ctx, method, path, body)
}

func (p *policyProvider) Acquire(ctx context.Context, spec Spec) (Worker, error) {
	if _, err := p.fakeProvider.Acquire(ctx, spec); err != nil {
		return nil, err
	}
	p.worker.muPolicy.Lock()
	p.worker.matchID = spec.MatchID
	p.worker.muPolicy.Unlock()
	return p.worker, nil
}

func TestNetworkPolicyFrozenReservationAndFailureBeforeAdmission(t *testing.T) {
	for _, reject := range []bool{false, true} {
		t.Run(fmt.Sprint(reject), func(t *testing.T) {
			cfg := DefaultConfig()
			base := &fakeProvider{make(chan Event, 100), make(chan Spec, 100), make(chan error, 100), make(chan Worker, 100), &fakeWorker{admitted: map[string]string{}}}
			w := &policyWorker{fakeWorker: base.worker, settings: networkSettings{3, 100, 2.5, 250, 100}, revision: 1, reject: reject}
			provider := &policyProvider{base, w}
			l, err := New(cfg, provider)
			if err != nil {
				t.Fatal(err)
			}
			defer l.Close()
			s, _ := networkFixture(t)
			l.SetNetworkPolicy(s)
			first := testNetworkSettings()
			s.submit(networkRequest(s, 1, first))
			a, b := sessionToken(t, l), sessionToken(t, l)
			l.Ready(a)
			l.Ready(b)
			receiveSpec(t, base)
			// A later save cannot alter the already frozen allocation.
			second := networkSettings{6, 70, 2, 200, 80}
			l.mu.Lock()
			s.submit(networkRequest(s, 2, second))
			l.mu.Unlock()
			base.gate <- nil
			if reject {
				stateIs(t, l, a, "idle")
				select {
				case <-base.released:
				case <-time.After(time.Second):
					t.Fatal("failed worker not released")
				}
				if len(w.admittedSettings) != 0 {
					t.Fatal("ADMIT before settings confirmed")
				}
			} else {
				stateIs(t, l, a, "assigned")
				w.muPolicy.Lock()
				defer w.muPolicy.Unlock()
				if len(w.admittedSettings) != 2 || w.admittedSettings[0] != first || w.admittedSettings[1] != first {
					t.Fatal("new policy leaked into old reservation")
				}
			}
		})
	}
}
