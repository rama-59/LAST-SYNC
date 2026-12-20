// マップ選択方針の検証、保存と管理 APIを検証するテスト。

package lobby

import (
	"encoding/json"
	"fmt"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

func policyFixture(t *testing.T) (*MapPolicyStore, string, string) {
	t.Helper()
	dir := t.TempDir()
	cat := filepath.Join(dir, "catalog.json")
	journal := filepath.Join(dir, "policy.jsonl")
	os.WriteFile(cat, []byte(`[{"id":"production","label":"Production","path":"Map.hkmap"},{"id":"yard","label":"Yard","path":"yard.hkmap"}]`), 0600)
	s, err := OpenMapPolicy(cat, journal)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(s.Close)
	return s, cat, journal
}
func policyRequest(s *MapPolicyStore, id int, p MapPolicy) mapRequest {
	return mapRequest{ID: fmt.Sprintf("%032x", id), Instance: s.state.Instance, Revision: s.state.Revision, Policy: p}
}

// 同一要求の再送、ID衝突、古いリビジョンと再起動後の照会を一連の履歴で確認する。
func TestMapPolicyPersistenceRetryConflict(t *testing.T) {
	s, cat, path := policyFixture(t)
	r := policyRequest(s, 1, MapPolicy{"random", []string{"production", "yard"}})
	res, code := s.submit(r)
	if code != 200 || res.(mapResult).State.Revision != 2 {
		t.Fatal(res, code)
	}
	if _, code = s.submit(r); code != 200 || s.state.Revision != 2 {
		t.Fatal("retry")
	}
	conflict := r
	conflict.Policy = MapPolicy{"fixed", []string{"yard"}}
	if _, code = s.submit(conflict); code != 409 {
		t.Fatal("ID reused")
	}
	stale := r
	stale.ID = fmt.Sprintf("%032x", 2)
	if _, code = s.submit(stale); code != 409 {
		t.Fatal("stale revision")
	}
	unchanged := policyRequest(s, 3, r.Policy)
	if result, code := s.submit(unchanged); code != 200 || result.(mapResult).Status != "unchanged" {
		t.Fatal("unchanged")
	}
	oldInstance := s.state.Instance
	s.Close()
	reopened, err := OpenMapPolicy(cat, path)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.Close()
	if reopened.state.Instance == oldInstance || reopened.state.Revision != 2 || reopened.state.Policy.Mode != "random" {
		t.Fatal("replay")
	}
	if _, code = reopened.submit(r); code != 200 {
		t.Fatal("restart retry")
	}
	stale.ID = fmt.Sprintf("%032x", 4)
	stale.Revision = 2
	if _, code = reopened.submit(stale); code != 409 {
		t.Fatal("old instance")
	}
}
func TestMapPolicyValidationAndWriteFailure(t *testing.T) {
	s, cat, path := policyFixture(t)
	for i, p := range []MapPolicy{{"fixed", nil}, {"fixed", []string{"production", "yard"}}, {"random", []string{"yard", "yard"}}, {"random", []string{"../Map"}}, {"other", []string{"yard"}}} {
		if _, code := s.submit(policyRequest(s, i+1, p)); code != 400 {
			t.Fatal(p, code)
		}
	}
	s.file.Close()
	if _, code := s.submit(policyRequest(s, 9, MapPolicy{"fixed", []string{"yard"}})); code != 503 {
		t.Fatal("write failure")
	}
	if s.state.Revision != 1 || (&Lobby{maps: s}).selectedMap() != "!unavailable" {
		t.Fatal("failed write used")
	}
	os.WriteFile(path, []byte(`{"incomplete":`), 0600)
	if bad, err := OpenMapPolicy(cat, path); err == nil {
		bad.Close()
		t.Fatal("partial journal accepted")
	}
}

// 同じリビジョンを基準とする同時更新は、一方だけが確定し他方が競合になる。
func TestMapPolicyConcurrentCompareAndSwap(t *testing.T) {
	s, _, _ := policyFixture(t)
	requests := []mapRequest{policyRequest(s, 1, MapPolicy{"fixed", []string{"yard"}}), policyRequest(s, 2, MapPolicy{"random", []string{"production", "yard"}})}
	var wg sync.WaitGroup
	codes := make(chan int, 2)
	for _, r := range requests {
		wg.Add(1)
		go func(r mapRequest) { defer wg.Done(); _, code := s.submit(r); codes <- code }(r)
	}
	wg.Wait()
	close(codes)
	ok, conflict := 0, 0
	for c := range codes {
		if c == 200 {
			ok++
		}
		if c == 409 {
			conflict++
		}
	}
	if ok != 1 || conflict != 1 {
		t.Fatal(ok, conflict)
	}
}
func TestMapPolicyHTTPAndSnapshot(t *testing.T) {
	s, _, _ := policyFixture(t)
	l := &Lobby{maps: s}
	a := &AdminEndpoint{lobby: l}
	call := func(method, path, body string) int {
		r := httptest.NewRequest(method, path, strings.NewReader(body))
		r.Header.Set("Content-Type", "application/json")
		w := httptest.NewRecorder()
		if !a.handleMaps(w, r) {
			t.Fatal("not routed")
		}
		return w.Code
	}
	if call("GET", "/v1/maps", "") != 200 {
		t.Fatal("get")
	}
	r := policyRequest(s, 1, MapPolicy{"fixed", []string{"yard"}})
	before := l.selectedMap()
	data, _ := json.Marshal(r)
	if call("POST", "/v1/maps", string(data)) != 200 {
		t.Fatal("post")
	}
	if before != "production" || l.selectedMap() != "yard" {
		t.Fatal("snapshot")
	}
	if call("GET", "/v1/map-requests/"+r.ID, "") != 200 || call("GET", "/v1/map-requests/"+strings.Repeat("f", 32), "") != 404 {
		t.Fatal("lookup")
	}
	if call("POST", "/v1/maps", string(data)+`{}`) != 400 {
		t.Fatal("trailing data")
	}
	r = policyRequest(s, 2, MapPolicy{"random", []string{"production", "yard"}})
	s.submit(r)
	for i := 0; i < 100; i++ {
		id := l.selectedMap()
		if id != "production" && id != "yard" {
			t.Fatal("outside pool")
		}
	}
}

// TestMapsByMode は旧設定を保ったまま、人数別の候補・予約・保存を検証する。
func TestMapsByMode(t *testing.T) {
	path := filepath.Join(t.TempDir(), "policy.jsonl")
	cat := "../Data/Maps/server-catalog.json"
	s, err := OpenMapPolicy(cat, path)
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		if s != nil {
			s.Close()
		}
	}()
	l, p := setup(t, 8)
	l.SetMapPolicy(s)
	for m, want := range []string{"copper-yard", "copper-yard", "ember-ravine", "crosswind-terminal", "tidal-terrace", "copper-basin-100"} {
		if got := l.mapForModeLocked(byte(m)); got != want {
			t.Fatalf("mode %d: %s", m, got)
		}
	}
	for _, tc := range []struct {
		mode byte
		id   string
	}{{4, "copper-yard"}, {4, "crosswind-terminal"}, {5, "tidal-terrace"}, {1, "copper-basin-100"}, {6, "ember-ravine"}} {
		r := policyRequest(s, 1, MapPolicy{"fixed", []string{tc.id}})
		r.GameMode = tc.mode
		if _, code := s.submit(r); code != 400 {
			t.Fatalf("accepted %+v", tc)
		}
	}
	fixed := policyRequest(s, 1, MapPolicy{"fixed", []string{"ember-ravine"}})
	fixed.GameMode = 4
	if _, code := s.submit(fixed); code != 200 {
		t.Fatal(code)
	}
	for i := 0; i < 8; i++ {
		if err = l.ready(modeSession(t, l), 4); err != nil {
			t.Fatal(err)
		}
	}
	reserved := receiveSpec(t, p)
	random := policyRequest(s, 2, MapPolicy{"random", []string{"ember-ravine", "tidal-terrace"}})
	random.GameMode = 4
	if _, code := s.submit(random); code != 200 {
		t.Fatal(code)
	}
	if reserved.MapID != "ember-ravine" || reserved.Capacity != 8 || reserved.Mode != 4 {
		t.Fatal(reserved)
	}
	if got, code := s.submit(fixed); code != 200 || got.(mapResult).State.ByMode[4].Mode != "fixed" {
		t.Fatal("old response mutated")
	}
	legacy := policyRequest(s, 3, MapPolicy{"fixed", []string{"solstice-court"}})
	if _, code := s.submit(legacy); code != 200 {
		t.Fatal(code)
	}
	s.Close()
	s, err = OpenMapPolicy(cat, path)
	if err != nil {
		t.Fatal(err)
	}
	l.SetMapPolicy(s)
	if s.state.Revision != 4 || l.selectedMap() != "solstice-court" || l.mapForModeLocked(1) != "copper-yard" || s.state.current().ByMode[4].Mode != "random" {
		t.Fatal(s.state)
	}
	for i := 0; i < 50; i++ {
		if got := l.mapForModeLocked(4); got != "ember-ravine" && got != "tidal-terrace" {
			t.Fatal(got)
		}
	}
}

// TestLegacyMapJournalWithModes は対応形式を追加したカタログで旧ジャーナルを読み込む。
func TestLegacyMapJournalWithModes(t *testing.T) {
	s, cat, path := policyFixture(t)
	r := policyRequest(s, 1, MapPolicy{"fixed", []string{"yard"}})
	if _, code := s.submit(r); code != 200 {
		t.Fatal(code)
	}
	s.Close()
	if err := os.WriteFile(cat, []byte(`[{"id":"production","label":"Production","path":"Map.hkmap","modes":[1]},{"id":"yard","label":"Yard","path":"yard.hkmap","modes":[2]}]`), 0600); err != nil {
		t.Fatal(err)
	}
	newer, err := OpenMapPolicy(cat, path)
	if err != nil {
		t.Fatal(err)
	}
	defer newer.Close()
	if newer.state.Policy.Maps[0] != "yard" || newer.state.current().ByMode[1].Maps[0] != "production" || newer.accepts(4) {
		t.Fatal(newer.state)
	}
}
