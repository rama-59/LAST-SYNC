package lobby

import (
	"encoding/json"
	"fmt"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestMatchPolicyPersistenceAndBounds(t *testing.T) {
	path := filepath.Join(t.TempDir(), "policy.jsonl")
	cfg := DefaultConfig()
	s, err := OpenMatchPolicy(path, cfg)
	if err != nil {
		t.Fatal(err)
	}
	request := matchPolicyRequest{fmt.Sprintf("%032x", 1), s.state.Instance, 1, MatchPolicy{100, 2, 60, 30, 10}}
	result, code := s.submit(request)
	if code != 200 || result.(matchPolicyResult).State.Revision != 2 {
		t.Fatal(result, code)
	}
	if _, code = s.submit(request); code != 200 {
		t.Fatal("retry")
	}
	stale := request
	stale.ID = fmt.Sprintf("%032x", 2)
	if _, code = s.submit(stale); code != 409 {
		t.Fatal("stale")
	}
	for _, p := range []MatchPolicy{{101, 2, 60, 30, 10}, {0, 1, 60, 30, 10}, {10, 11, 60, 30, 10}, {10, 1, 0, 0, 0}, {10, 1, 60, 3601, 0}, {10, 1, 60, 0, 61}} {
		r := matchPolicyRequest{fmt.Sprintf("%032x", 3), s.state.Instance, 2, p}
		if _, code = s.submit(r); code != 400 {
			t.Fatal(p, code)
		}
	}
	s.Close()
	s, err = OpenMatchPolicy(path, cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if s.state.Policy.Capacity != 100 || s.state.Revision != 2 {
		t.Fatal(s.state)
	}
	if _, code = s.submit(request); code != 200 {
		t.Fatal("restart retry")
	}
	s.file.Close()
	r := matchPolicyRequest{fmt.Sprintf("%032x", 4), s.state.Instance, 2, MatchPolicy{50, 2, 60, 30, 10}}
	if _, code = s.submit(r); code != 503 || !s.failed {
		t.Fatal("uncertain write")
	}
	if (&Lobby{matchPolicy: s}).matchPolicyReadyLocked() {
		t.Fatal("failed journal allows new reservation")
	}
}
func TestMatchPolicyAPIAndFrozenReservation(t *testing.T) {
	cfg := DefaultConfig()
	s, err := OpenMatchPolicy(filepath.Join(t.TempDir(), "policy.jsonl"), cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	l := &Lobby{cfg: cfg, matches: map[string]*match{"old": {capacity: 6}}}
	if err = l.SetMatchPolicy(s); err != nil {
		t.Fatal(err)
	}
	a := &AdminEndpoint{lobby: l}
	req := matchPolicyRequest{fmt.Sprintf("%032x", 1), s.state.Instance, 1, MatchPolicy{100, 2, 90, 30, 10}}
	body, _ := json.Marshal(req)
	r := httptest.NewRequest("POST", "/v1/match-policy", strings.NewReader(string(body)))
	r.Header.Set("Content-Type", "application/json")
	w := httptest.NewRecorder()
	a.handleMatchPolicy(w, r)
	if w.Code != 200 || l.cfg.Capacity != 100 || l.matches["old"].capacity != 6 {
		t.Fatal(w.Code, w.Body.String(), l.cfg)
	}
	for _, method := range []string{"PUT", "DELETE"} {
		w = httptest.NewRecorder()
		a.handleMatchPolicy(w, httptest.NewRequest(method, "/v1/match-policy", nil))
		if w.Code != 405 {
			t.Fatal(method, w.Code)
		}
	}
	w = httptest.NewRecorder()
	a.handleMatchPolicy(w, httptest.NewRequest("GET", "/v1/match-policy-requests/"+req.ID, nil))
	if w.Code != 200 {
		t.Fatal("lookup", w.Code)
	}
}
func TestMapCatalogAppendPreservesPolicy(t *testing.T) {
	s, cat, path := policyFixture(t)
	request := policyRequest(s, 1, MapPolicy{"fixed", []string{"yard"}})
	if _, code := s.submit(request); code != 200 {
		t.Fatal(code)
	}
	s.Close()
	os.WriteFile(cat, []byte(`[{"id":"production","label":"Production","path":"Map.hkmap"},{"id":"yard","label":"Yard","path":"yard.hkmap"},{"id":"basin","label":"Basin","path":"basin.hkmap"}]`), 0600)
	newer, err := OpenMapPolicy(cat, path)
	if err != nil {
		t.Fatal(err)
	}
	if newer.state.Policy.Maps[0] != "yard" || len(newer.state.Catalog) != 3 {
		t.Fatal(newer.state)
	}
	newer.Close()
	os.WriteFile(cat, []byte(`[{"id":"production","label":"Changed","path":"Map.hkmap"},{"id":"yard","label":"Yard","path":"yard.hkmap"}]`), 0600)
	if invalid, err := OpenMapPolicy(cat, path); err == nil {
		invalid.Close()
		t.Fatal("relabel accepted")
	}
}
