// マップ選択方針の検証、保存と管理 APIを担当するファイル。

package lobby

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
	"time"
)

// MatchPolicy applies only to reservations created after its durable commit.
type MatchPolicy struct {
	Capacity         int `json:"capacity"`          // 1試合の参加上限。
	Threshold        int `json:"threshold"`         // 試合準備を始める人数。
	WaitSeconds      int `json:"wait_seconds"`      // 最初の入場から開始までの待機時間（秒）。
	ExtensionSeconds int `json:"extension_seconds"` // 人数が減ったときの待機延長（秒）。
	LoadSeconds      int `json:"load_seconds"`      // 初期メンバーの読み込み猶予（秒）。
}

// policyFromConfig は Config からマッチング方針を取り出す。
func policyFromConfig(c Config) MatchPolicy {
	return MatchPolicy{c.Capacity, c.Threshold, int(c.Wait / time.Second), int(c.Extension / time.Second), int(c.Load / time.Second)}
}

// config はマッチング方針を Config に反映したものを返す。
func (p MatchPolicy) config(c Config) Config {
	c.Capacity = p.Capacity
	c.Threshold = p.Threshold
	c.Wait = time.Duration(p.WaitSeconds) * time.Second
	c.Extension = time.Duration(p.ExtensionSeconds) * time.Second
	c.Load = time.Duration(p.LoadSeconds) * time.Second
	return c
}

// matchPolicyState はマッチング方針の現在状態。
type matchPolicyState struct {
	Instance string      `json:"instance_id"` // ロビーのインスタンスID。
	Revision uint64      `json:"revision"`    // 方針の世代番号（楽観ロック用）。
	Policy   MatchPolicy `json:"policy"`      // 現在の方針。
}

// matchPolicyRequest はマッチング方針の変更要求。
type matchPolicyRequest struct {
	ID       string      `json:"request_id"`        // 要求ID（再送の重複適用を防ぐ）。
	Instance string      `json:"instance_id"`       // 宛先ロビーのインスタンスID。
	Revision uint64      `json:"expected_revision"` // 変更前に期待する世代番号。
	Policy   MatchPolicy `json:"policy"`            // 変更後の方針。
}

// matchPolicyResult はマッチング方針の変更結果。
type matchPolicyResult struct {
	ID     string           `json:"request_id"` // 対応する要求ID。
	Status string           `json:"status"`     // 結果の状態。
	State  matchPolicyState `json:"state"`      // 変更後の状態。
}

// matchPolicyRecord はジャーナルの1行（要求と結果の組）。
type matchPolicyRecord struct {
	Request matchPolicyRequest `json:"request"` // 要求。
	Result  matchPolicyResult  `json:"result"`  // 結果。
}

// An append-only, locked, bounded journal commits the policy and idempotency
// record together. Failed writes poison the store: never use an uncertain policy.
type MatchPolicyStore struct {
	mu      sync.Mutex                   // 以下を保護する。
	file    *os.File                     // 追記先のジャーナルファイル。
	state   matchPolicyState             // 現在の状態。
	records map[string]matchPolicyRecord // 要求ID→記録。
	failed  bool                         // 書き込み失敗で以後の変更を止めているなら true。
	bytes   int64                        // ジャーナルの現在のサイズ（byte）。
}

// OpenMatchPolicy はカタログを検証し、排他ロックしたジャーナルから確定済みの設定と要求結果を復元する。
func OpenMatchPolicy(journalPath string, initial Config) (*MatchPolicyStore, error) {
	if !isValidConfig(initial) || !validMatchPolicy(policyFromConfig(initial)) {
		return nil, errors.New("invalid initial match policy")
	}
	instance, err := secret(16)
	if err != nil {
		return nil, err
	}
	f, err := os.OpenFile(journalPath, os.O_CREATE|os.O_RDWR, 0600)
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
		return nil, errors.New("match policy journal full")
	}
	s := &MatchPolicyStore{file: f, records: map[string]matchPolicyRecord{}, bytes: info.Size(), state: matchPolicyState{Instance: instance, Revision: 1, Policy: policyFromConfig(initial)}}
	// 途中で切れた行やカタログとの不一致を拒否し、不確かな設定を起動後に使わない。
	reader := bufio.NewReaderSize(f, 32768)
	for {
		line, err := reader.ReadSlice('\n')
		if err == io.EOF && len(line) == 0 {
			break
		}
		if err != nil {
			return nil, errors.New("incomplete match policy journal; manual recovery required")
		}
		var rec matchPolicyRecord
		d := json.NewDecoder(bytes.NewReader(line))
		d.DisallowUnknownFields()
		if d.Decode(&rec) != nil || d.Decode(new(any)) != io.EOF || !hexToken(rec.Request.ID, 32) || !hexToken(rec.Request.Instance, 32) || rec.Result.ID != rec.Request.ID || rec.Result.State.Instance != rec.Request.Instance || rec.Request.Revision != s.state.Revision || !s.valid(rec.Request.Policy) || !reflect.DeepEqual(rec.Result.State.Policy, rec.Request.Policy) || len(s.records) >= 4096 {
			return nil, errors.New("invalid match policy journal or changed catalog")
		}
		if _, ok := s.records[rec.Request.ID]; ok {
			return nil, errors.New("duplicate match policy journal request")
		}
		changed := !reflect.DeepEqual(s.state.Policy, rec.Request.Policy)
		revision := s.state.Revision
		status := "unchanged"
		if changed {
			revision++
			status = "applied"
		}
		if rec.Result.State.Revision != revision || rec.Result.Status != status {
			return nil, errors.New("invalid match policy journal revision")
		}
		s.state.Policy = rec.Request.Policy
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
func (s *MatchPolicyStore) Close() { s.mu.Lock(); defer s.mu.Unlock(); s.failed = true; s.file.Close() }

// validMatchPolicy はマッチング方針の各値が許容範囲内かを返す。
func validMatchPolicy(p MatchPolicy) bool {
	return p.Capacity >= 1 && p.Capacity <= 100 && p.Threshold >= 1 && p.Threshold <= p.Capacity &&
		p.WaitSeconds >= 1 && p.WaitSeconds <= 3600 && p.ExtensionSeconds >= 0 && p.ExtensionSeconds <= 3600 &&
		p.LoadSeconds >= 0 && p.LoadSeconds <= p.WaitSeconds
}

// valid は validMatchPolicy と同じ。
func (s *MatchPolicyStore) valid(p MatchPolicy) bool { return validMatchPolicy(p) }

// SetMatchPolicy はロビーが使うマッチング方針の保存先を設定し、保存済みの方針を Config に反映する。
func (l *Lobby) SetMatchPolicy(s *MatchPolicyStore) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	c := s.state.Policy.config(l.cfg)
	if !isValidConfig(c) {
		return errors.New("match policy conflicts with lobby configuration")
	}
	l.matchPolicy = s
	l.applyMatchConfigLocked(c)
	return nil
}

// submit は要求IDで再送を判定し、世代とリビジョンが一致する更新だけを保存する。
func (s *MatchPolicyStore) submit(r matchPolicyRequest) (any, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	fail := func(msg string, code int) (any, int) { return map[string]string{"error": msg}, code }
	if s.failed {
		return fail("match policy storage unavailable; result unknown", 503)
	}
	// 同じ要求の再送には保存済みの結果を返し、同じIDで異なる操作を受け付けない。
	if old, ok := s.records[r.ID]; ok {
		if !reflect.DeepEqual(old.Request, r) {
			return fail("request_id conflict", 409)
		}
		return old.Result, 200
	}
	if r.Instance != s.state.Instance || r.Revision != s.state.Revision {
		return fail("match policy changed; refresh", 409)
	}
	if !s.valid(r.Policy) {
		return fail("invalid match policy", 400)
	}
	if len(s.records) >= 4096 {
		return fail("match policy journal full; maintenance required", 503)
	}
	state := s.state
	state.Policy = r.Policy
	status := "unchanged"
	if !reflect.DeepEqual(s.state.Policy, r.Policy) {
		state.Revision++
		status = "applied"
	}
	result := matchPolicyResult{r.ID, status, state}
	rec := matchPolicyRecord{r, result}
	data, err := json.Marshal(rec)
	if err != nil {
		return fail("cannot encode match policy", 500)
	}
	data = append(data, '\n')
	if s.bytes+int64(len(data)) > adminAuditLimit {
		return fail("match policy journal full; maintenance required", 503)
	}
	// 永続化を確認してからメモリ上の設定を切り替える。書き込み結果が不明なら以後の操作を止める。
	n, err := s.file.Write(data)
	s.bytes += int64(n)
	if err != nil || n != len(data) || s.file.Sync() != nil {
		s.failed = true
		return fail("match policy journal write uncertain; maintenance required", 503)
	}
	s.state = state
	s.records[r.ID] = rec
	return result, 200
}

// handleMatchPolicy はマッチング方針の管理 API を処理する。対象外のパスなら false を返す。
func (a *AdminEndpoint) handleMatchPolicy(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/v1/match-policy" && !strings.HasPrefix(r.URL.Path, "/v1/match-policy-requests/") {
		return false // マッチング方針のパスではないので、ほかの処理に任せる。
	}
	a.lobby.mu.Lock()
	s := a.lobby.matchPolicy
	a.lobby.mu.Unlock()
	if s == nil {
		adminFailure(w, 503, "match configuration not configured")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.URL.Path != "/v1/match-policy" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return true
		}
		id := strings.TrimPrefix(r.URL.Path, "/v1/match-policy-requests/")
		if !hexToken(id, 32) {
			adminFailure(w, 400, "invalid request ID")
			return true
		}
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.failed {
			adminFailure(w, 503, "match policy storage unavailable; result unknown")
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
			adminFailure(w, 503, "match policy storage unavailable")
		} else {
			json.NewEncoder(w).Encode(s.state)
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
	var req matchPolicyRequest
	d := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096))
	d.DisallowUnknownFields()
	if d.Decode(&req) != nil || d.Decode(new(any)) != io.EOF || !hexToken(req.ID, 32) || !hexToken(req.Instance, 32) || req.Revision == 0 {
		adminFailure(w, 400, "invalid match policy request")
		return true
	}
	a.lobby.mu.Lock()
	candidate := req.Policy.config(a.lobby.cfg)
	if !isValidConfig(candidate) {
		a.lobby.mu.Unlock()
		adminFailure(w, 400, "invalid match configuration")
		return true
	}
	result, code := s.submit(req)
	if code == 200 {
		s.mu.Lock()
		a.lobby.applyMatchConfigLocked(s.state.Policy.config(a.lobby.cfg))
		s.mu.Unlock()
	}
	a.lobby.mu.Unlock()
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(result)
	return true
}

// Only these fields are mutable. Other goroutines read static timeouts without
// the lobby mutex; do not overwrite the entire Config value here.
func (l *Lobby) applyMatchConfigLocked(c Config) {
	l.cfg.Capacity = c.Capacity
	l.cfg.Threshold = c.Threshold
	l.cfg.Wait = c.Wait
	l.cfg.Extension = c.Extension
	l.cfg.Load = c.Load
}

// matchPolicyReadyLocked はマッチング方針が使える状態か（未設定または書き込み失敗していない）を返す。l.mu を保持して呼ぶ。
func (l *Lobby) matchPolicyReadyLocked() bool {
	if l.matchPolicy == nil {
		return true
	}
	l.matchPolicy.mu.Lock()
	defer l.matchPolicy.mu.Unlock()
	return !l.matchPolicy.failed
}
