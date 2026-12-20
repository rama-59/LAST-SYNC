// マップ選択方針の検証、保存と管理 APIを担当するファイル。

package lobby

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"maps"
	"math/rand/v2"
	"net/http"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"sync"
	"unicode"
)

// mapEntry はマップカタログの1件。
type mapEntry struct {
	Modes []int  `json:"modes,omitempty"` // 1〜4は各チームの人数、5は100人BR。
	ID    string `json:"id"`              // マップID。
	Label string `json:"label"`           // 管理画面に表示する名前。
	Path  string `json:"path,omitempty"`  // マップファイルのパス。
}

// MapPolicy は試合で使うマップの選び方。
type MapPolicy struct {
	Mode string   `json:"mode"` // fixed: 常に Maps[0]、random: Maps から無作為に選ぶ。
	Maps []string `json:"maps"` // 候補のマップID（fixed なら1件、最大32件）。
}

// mapState はマップ方針の現在状態。
type mapState struct {
	ByMode   map[byte]MapPolicy `json:"by_mode,omitempty"` // 形式ごとに独立して保存した候補。
	Instance string             `json:"instance_id"`       // ロビーのインスタンスID。
	Revision uint64             `json:"revision"`          // 方針の世代番号（楽観ロック用）。
	Catalog  []mapEntry         `json:"catalog"`           // 選べるマップの一覧。
	Policy   MapPolicy          `json:"policy"`            // 現在の方針。
}

// mapRequest はマップ方針の変更要求。
type mapRequest struct {
	GameMode byte      `json:"game_mode,omitempty"` // 省略時は従来のReadyにだけ適用する。
	ID       string    `json:"request_id"`          // 要求ID（再送の重複適用を防ぐ）。
	Instance string    `json:"instance_id"`         // 宛先ロビーのインスタンスID。
	Revision uint64    `json:"expected_revision"`   // 変更前に期待する世代番号。
	Policy   MapPolicy `json:"policy"`              // 変更後の方針。
}

// mapResult はマップ方針の変更結果。
type mapResult struct {
	ID     string   `json:"request_id"` // 対応する要求ID。
	Status string   `json:"status"`     // 結果の状態。
	State  mapState `json:"state"`      // 変更後の状態。
}

// mapRecord はジャーナルの1行（要求と結果の組）。
type mapRecord struct {
	Request mapRequest `json:"request"` // 要求。
	Result  mapResult  `json:"result"`  // 結果。
}

// An append-only, locked, bounded journal commits the policy and idempotency
// record together. Failed writes poison the store: never use an uncertain policy.
type MapPolicyStore struct {
	mu      sync.Mutex           // 以下を保護する。
	file    *os.File             // 追記先のジャーナルファイル。
	state   mapState             // 現在の状態。
	records map[string]mapRecord // 要求ID→記録。
	failed  bool                 // 書き込み失敗で以後の変更を止めているなら true。
	bytes   int64                // ジャーナルの現在のサイズ（byte）。
}

// OpenMapPolicy はカタログを検証し、排他ロックしたジャーナルから確定済みの設定と要求結果を復元する。
func OpenMapPolicy(catalogPath, journalPath string) (*MapPolicyStore, error) {
	f, err := os.Open(catalogPath)
	if err != nil {
		return nil, err
	}
	var catalog []mapEntry
	d := json.NewDecoder(io.LimitReader(f, 32769))
	d.DisallowUnknownFields()
	err = d.Decode(&catalog)
	extra := d.Decode(new(any))
	f.Close()
	if err != nil || extra != io.EOF || len(catalog) == 0 || len(catalog) > 32 {
		return nil, errors.New("invalid map catalog")
	}
	seen := map[string]bool{}
	for i, e := range catalog {
		if !identifier(e.ID) || seen[e.ID] || len(e.Label) == 0 || len(e.Label) > 96 || strings.IndexFunc(e.Label, unicode.IsControl) >= 0 || e.Path == "" {
			return nil, errors.New("invalid map catalog entry")
		}
		// 旧形式のカタログでは確実に対応する既存の組だけを許可する。
		if e.Modes == nil {
			switch e.ID {
			case "copper-yard":
				catalog[i].Modes = []int{1, 2, 3}
			case "copper-basin-100":
				catalog[i].Modes = []int{5}
			}
		}
		for j, mode := range catalog[i].Modes {
			if mode < 1 || mode > 5 || slices.Contains(catalog[i].Modes[:j], mode) {
				return nil, errors.New("invalid catalog game modes")
			}
		}
		seen[e.ID] = true
		catalog[i].Path = ""
	}
	instance, err := secret(16)
	if err != nil {
		return nil, err
	}
	f, err = os.OpenFile(journalPath, os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, err
	}
	valid := false
	defer func() {
		if !valid {
			f.Close()
		}
	}()
	if err = lockTCPChatFile(f); err != nil {
		return nil, err
	}
	if err = f.Chmod(0600); err != nil {
		return nil, err
	}
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	if info.Size() > adminAuditLimit {
		return nil, errors.New("map journal full")
	}
	s := &MapPolicyStore{file: f, records: map[string]mapRecord{}, bytes: info.Size(), state: mapState{Instance: instance, Revision: 1, Catalog: catalog, Policy: MapPolicy{Mode: "fixed", Maps: []string{catalog[0].ID}}}}
	// 途中で切れた行やカタログとの不一致を拒否し、不確かな設定を起動後に使わない。
	reader := bufio.NewReaderSize(f, 32768)
	for {
		line, err := reader.ReadSlice('\n')
		if err == io.EOF && len(line) == 0 {
			break
		}
		if err != nil {
			return nil, errors.New("incomplete map journal; manual recovery required")
		}
		var rec mapRecord
		d := json.NewDecoder(bytes.NewReader(line))
		d.DisallowUnknownFields()
		if d.Decode(&rec) != nil || d.Decode(new(any)) != io.EOF || !hexToken(rec.Request.ID, 32) || !hexToken(rec.Request.Instance, 32) || rec.Result.ID != rec.Request.ID || rec.Result.State.Instance != rec.Request.Instance || rec.Request.Revision != s.state.Revision || !s.valid(rec.Request.GameMode, rec.Request.Policy) || !compatibleCatalog(rec.Result.State.Catalog, catalog) || len(s.records) >= 4096 {
			return nil, errors.New("invalid map journal or changed catalog")
		}
		if _, ok := s.records[rec.Request.ID]; ok {
			return nil, errors.New("duplicate map journal request")
		}
		next, changed := s.state.withPolicy(rec.Request)
		if !reflect.DeepEqual(next.Policy, rec.Result.State.Policy) || !reflect.DeepEqual(next.ByMode, rec.Result.State.ByMode) {
			return nil, errors.New("invalid map journal policy")
		}
		revision := s.state.Revision
		status := "unchanged"
		if changed {
			revision++
			status = "applied"
		}
		if rec.Result.State.Revision != revision || rec.Result.Status != status {
			return nil, errors.New("invalid map journal revision")
		}
		s.state = next
		s.state.Revision = revision
		s.records[rec.Request.ID] = rec
	}
	if _, err = f.Seek(0, io.SeekEnd); err != nil {
		return nil, err
	}
	if err = f.Sync(); err != nil {
		return nil, err
	}
	if err = syncTCPChatDirectory(filepath.Dir(journalPath)); err != nil {
		return nil, err
	}
	valid = true
	return s, nil
}

// Close はジャーナルを閉じ、以後の変更を受け付けない状態にする。
func (s *MapPolicyStore) Close() { s.mu.Lock(); defer s.mu.Unlock(); s.failed = true; s.file.Close() }

// valid はマップ方針のモード・件数・重複とカタログに存在するかを検査する。
func (s *MapPolicyStore) valid(mode byte, p MapPolicy) bool {
	if p.Mode != "fixed" && p.Mode != "random" || len(p.Maps) == 0 || len(p.Maps) > 32 || p.Mode == "fixed" && len(p.Maps) != 1 {
		return false // モードが未知、または候補数がモードに合わない（fixed は1件、最大32件）。
	}
	seen := map[string]bool{}
	for _, id := range p.Maps {
		found := false
		for _, e := range s.state.Catalog {
			if e.ID == id && (mode == 0 || slices.Contains(e.Modes, int(mode))) {
				found = true
			}
		}
		if !found || seen[id] {
			return false // カタログにないマップ、または重複したマップ。
		}
		seen[id] = true
	}
	return true
}

// SetMapPolicy はロビーが使うマップ方針の保存先を設定する。
func (l *Lobby) SetMapPolicy(s *MapPolicyStore) { l.mu.Lock(); defer l.mu.Unlock(); l.maps = s }

// withPolicy は過去の応答とマップ候補を共有しないよう、変更範囲だけ複製する。
func (state mapState) withPolicy(r mapRequest) (mapState, bool) {
	policy := MapPolicy{Mode: r.Policy.Mode, Maps: slices.Clone(r.Policy.Maps)}
	if r.GameMode == 0 {
		changed := !reflect.DeepEqual(state.Policy, policy)
		state.Policy = policy
		return state, changed
	}
	changed := !reflect.DeepEqual(state.ByMode[r.GameMode], policy)
	state.ByMode = maps.Clone(state.ByMode)
	if state.ByMode == nil {
		state.ByMode = make(map[byte]MapPolicy)
	}
	state.ByMode[r.GameMode] = policy
	return state, changed
}

// policyFor は保存済みの選択を優先し、未設定なら対応する推奨マップか先頭の候補を使う。
func (state mapState) policyFor(mode byte) MapPolicy {
	if mode == 0 {
		return state.Policy
	}
	if p, ok := state.ByMode[mode]; ok {
		return p
	}
	var id string
	for _, entry := range state.Catalog {
		if !slices.Contains(entry.Modes, int(mode)) {
			continue
		}
		if id == "" {
			id = entry.ID
		}
		if entry.ID == mapForMode(mode) {
			id = entry.ID
			break
		}
	}
	if id == "" {
		return MapPolicy{}
	}
	return MapPolicy{Mode: "fixed", Maps: []string{id}}
}

// current は保存していない形式も含め、管理画面と試合予約に同じ選択結果を示す。
func (state mapState) current() mapState {
	resolved := make(map[byte]MapPolicy)
	for mode := byte(1); mode <= 5; mode++ {
		if p := state.policyFor(mode); len(p.Maps) > 0 {
			resolved[mode] = p
		}
	}
	state.ByMode = resolved
	return state
}

// accepts は利用できるマップがない形式を待機列に入れる前に拒否する。
func (s *MapPolicyStore) accepts(mode byte) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return !s.failed && len(s.state.policyFor(mode).Maps) > 0
}

// selectedMap は従来のReadyで使う共通方針から選ぶ。
func (l *Lobby) selectedMap() string { return l.selectMapForQueue(0) }

// selectMapForQueue は固定なら唯一の候補、ランダムなら選択した候補の一つを返す。
func (l *Lobby) selectMapForQueue(mode byte) string {
	if l.maps == nil {
		return ""
	}
	s := l.maps
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.failed {
		return "!unavailable"
	}
	choices := s.state.policyFor(mode).Maps
	if len(choices) == 0 {
		return "!unavailable"
	}
	return choices[rand.IntN(len(choices))]
}

// submit は要求IDで再送を判定し、世代とリビジョンが一致する更新だけを保存する。
func (s *MapPolicyStore) submit(r mapRequest) (any, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	fail := func(msg string, code int) (any, int) { return map[string]string{"error": msg}, code }
	if s.failed {
		return fail("map policy storage unavailable; result unknown", 503)
	}
	// 同じ要求の再送には保存済みの結果を返し、同じIDで異なる操作を受け付けない。
	if old, ok := s.records[r.ID]; ok {
		if !reflect.DeepEqual(old.Request, r) {
			return fail("request_id conflict", 409)
		}
		return old.Result, 200
	}
	if r.Instance != s.state.Instance || r.Revision != s.state.Revision {
		return fail("map policy changed; refresh", 409)
	}
	if !s.valid(r.GameMode, r.Policy) {
		return fail("invalid map policy", 400)
	}
	if len(s.records) >= 4096 {
		return fail("map journal full; maintenance required", 503)
	}
	state, changed := s.state.withPolicy(r)
	status := "unchanged"
	if changed {
		state.Revision++
		status = "applied"
	}
	result := mapResult{r.ID, status, state}
	rec := mapRecord{r, result}
	data, err := json.Marshal(rec)
	if err != nil {
		return fail("cannot encode map policy", 500)
	}
	data = append(data, '\n')
	if len(data) > 32768 || s.bytes+int64(len(data)) > adminAuditLimit {
		return fail("map journal full; maintenance required", 503)
	}
	// 永続化を確認してからメモリ上の設定を切り替える。書き込み結果が不明なら以後の操作を止める。
	n, err := s.file.Write(data)
	s.bytes += int64(n)
	if err != nil || n != len(data) || s.file.Sync() != nil {
		s.failed = true
		return fail("map journal write uncertain; maintenance required", 503)
	}
	s.state = state
	s.records[r.ID] = rec
	return result, 200
}

// handleMaps はマップ方針の管理 API を処理する。対象外のパスなら false を返す。
func (a *AdminEndpoint) handleMaps(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/v1/maps" && !strings.HasPrefix(r.URL.Path, "/v1/map-requests/") {
		return false // マップ方針のパスではないので、ほかの処理に任せる。
	}
	a.lobby.mu.Lock()
	s := a.lobby.maps
	a.lobby.mu.Unlock()
	if s == nil {
		adminFailure(w, 503, "map selection not configured")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.URL.Path != "/v1/maps" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return true
		}
		id := strings.TrimPrefix(r.URL.Path, "/v1/map-requests/")
		if !hexToken(id, 32) {
			adminFailure(w, 400, "invalid request ID")
			return true
		}
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.failed {
			adminFailure(w, 503, "map policy storage unavailable; result unknown")
		} else if rec, ok := s.records[id]; ok {
			json.NewEncoder(w).Encode(rec.Result)
		} else {
			adminFailure(w, 404, "request not recorded")
		}
		return true
	}
	if r.Method == "GET" {
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.failed {
			adminFailure(w, 503, "map policy storage unavailable")
		} else {
			json.NewEncoder(w).Encode(s.state.current())
		}
		return true
	}
	if r.Method != "POST" {
		adminFailure(w, 405, "GET or POST required")
		return true
	}
	if r.Header.Get("Content-Type") != "application/json" {
		adminFailure(w, 415, "application/json required")
		return true
	}
	var req mapRequest
	d := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096))
	d.DisallowUnknownFields()
	if d.Decode(&req) != nil || d.Decode(new(any)) != io.EOF || !hexToken(req.ID, 32) || !hexToken(req.Instance, 32) || req.Revision == 0 {
		adminFailure(w, 400, "invalid map request")
		return true
	}
	result, code := s.submit(req)
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(result)
	return true
}

// Catalog extensions preserve previous policy records; removal, relabeling and
// reordering are rejected rather than silently changing saved choices.
func compatibleCatalog(old, current []mapEntry) bool {
	if len(old) == 0 || len(old) > len(current) {
		return false // 以前のカタログが空、または項目が減っている。
	}
	for i, entry := range old {
		// 旧ジャーナルには対戦形式が無い。IDと表示順を維持した能力情報の追加を許可する。
		if entry.ID != current[i].ID || entry.Label != current[i].Label || entry.Path != current[i].Path ||
			entry.Modes != nil && !slices.Equal(entry.Modes, current[i].Modes) {
			return false
		}
	}
	return true
}
