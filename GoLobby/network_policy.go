package lobby

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"math"
	"net/http"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
)

// This is the host-side adapter for GoBattle's five Settings fields. The worker
// remains authoritative and validates again before any admission is published.
type networkSettings struct {
	Snapshot  uint32  `json:"snapshot_interval_ticks"`
	Delay     uint32  `json:"remote_interpolation_delay_ms"`
	Speed     float32 `json:"remote_correction_speed"`
	Rewind    uint32  `json:"max_rewind_ms"`
	Tolerance uint32  `json:"rewind_warning_tolerance_ms"`
}

func (s networkSettings) valid() bool {
	return s.Snapshot >= 1 && s.Snapshot <= 60 && s.Delay <= 1000 && !math.IsNaN(float64(s.Speed)) && !math.IsInf(float64(s.Speed), 0) && s.Speed >= 0 && s.Speed <= 10 && s.Rewind <= 500 && s.Tolerance <= 1000
}
func (s *networkSettings) UnmarshalJSON(data []byte) error {
	var v struct {
		Snapshot  *uint32  `json:"snapshot_interval_ticks"`
		Delay     *uint32  `json:"remote_interpolation_delay_ms"`
		Speed     *float32 `json:"remote_correction_speed"`
		Rewind    *uint32  `json:"max_rewind_ms"`
		Tolerance *uint32  `json:"rewind_warning_tolerance_ms"`
	}
	if networkJSON(data, &v) != nil || v.Snapshot == nil || v.Delay == nil || v.Speed == nil || v.Rewind == nil || v.Tolerance == nil {
		return errors.New("all five numeric settings required")
	}
	*s = networkSettings{*v.Snapshot, *v.Delay, *v.Speed, *v.Rewind, *v.Tolerance}
	if !s.valid() {
		return errors.New("network settings out of range")
	}
	return nil
}

// Reject duplicate fields at every level, not just the request envelope.
func networkJSON(data []byte, out any) error {
	d := json.NewDecoder(bytes.NewReader(data))
	var unique func(int) bool
	unique = func(depth int) bool {
		if depth > 8 {
			return false
		}
		token, err := d.Token()
		if err != nil {
			return false
		}
		delim, ok := token.(json.Delim)
		if !ok {
			return true
		}
		if delim != '{' && delim != '[' {
			return false
		}
		seen := map[string]bool{}
		for d.More() {
			if delim == '{' {
				k, e := d.Token()
				name, ok := k.(string)
				if e != nil || !ok || seen[name] {
					return false
				}
				seen[name] = true
			}
			if !unique(depth + 1) {
				return false
			}
		}
		end, e := d.Token()
		return e == nil && (delim == '{' && end == json.Delim('}') || delim == '[' && end == json.Delim(']'))
	}
	if !unique(0) || d.Decode(new(any)) != io.EOF || bytes.Equal(bytes.TrimSpace(data), []byte("null")) {
		return errors.New("invalid or duplicate JSON")
	}
	d = json.NewDecoder(bytes.NewReader(data))
	d.DisallowUnknownFields()
	if err := d.Decode(out); err != nil {
		return err
	}
	return nil
}

type networkPolicyState struct {
	Instance   string           `json:"instance_id"`
	Revision   uint64           `json:"revision"`
	Configured bool             `json:"configured"`
	Settings   *networkSettings `json:"settings"`
	AOI        *interestOptions `json:"aoi,omitempty"`
}
type networkPolicyRequest struct {
	ID       string           `json:"request_id"`
	Instance string           `json:"instance_id"`
	Revision uint64           `json:"expected_revision"`
	Settings *networkSettings `json:"settings,omitempty"`
	AOI      *interestOptions `json:"aoi,omitempty"`
}
type networkPolicyResult struct {
	ID     string             `json:"request_id"`
	Status string             `json:"status"`
	State  networkPolicyState `json:"state"`
}
type networkPolicyRecord struct {
	Request networkPolicyRequest `json:"request"`
	Result  networkPolicyResult  `json:"result"`
}

// NetworkPolicyStore belongs to GoLobby. Web users never receive filesystem,
// sudo or VM rights. An empty journal is explicitly unconfigured, preserving
// the existing worker startup configuration until the first deliberate save.
type NetworkPolicyStore struct {
	mu      sync.Mutex
	file    *os.File
	state   networkPolicyState
	records map[string]networkPolicyRecord
	bytes   int64
	failed  bool
}

func OpenNetworkPolicy(path string) (*NetworkPolicyStore, error) {
	if info, err := os.Lstat(path); err == nil && !info.Mode().IsRegular() {
		return nil, errors.New("network policy must be a regular file")
	}
	instance, err := secret(16)
	if err != nil {
		return nil, err
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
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
	if err != nil || !info.Mode().IsRegular() {
		return nil, errors.New("invalid network policy file")
	}
	if info.Size() > adminAuditLimit {
		return nil, errors.New("network policy journal full")
	}
	s := &NetworkPolicyStore{file: f, state: networkPolicyState{Instance: instance, Revision: 1}, records: map[string]networkPolicyRecord{}, bytes: info.Size()}
	r := bufio.NewReaderSize(f, 32768)
	for {
		line, e := r.ReadSlice('\n')
		if e == io.EOF && len(line) == 0 {
			break
		}
		if e != nil {
			return nil, errors.New("incomplete network policy journal; manual recovery required")
		}
		var rec networkPolicyRecord
		if networkJSON(line, &rec) != nil || !hexToken(rec.Request.ID, 32) || !hexToken(rec.Request.Instance, 32) || rec.Request.Revision != s.state.Revision || !rec.Request.valid() || rec.Result.ID != rec.Request.ID || rec.Result.State.Instance != rec.Request.Instance || len(s.records) >= 4096 {
			return nil, errors.New("invalid network policy journal")
		}
		if _, ok := s.records[rec.Request.ID]; ok {
			return nil, errors.New("duplicate network policy request")
		}
		expected, status := s.state.updated(rec.Request)
		expected.Instance = rec.Request.Instance
		if !reflect.DeepEqual(rec.Result.State, expected) || rec.Result.Status != status {
			return nil, errors.New("invalid network policy revision")
		}
		s.state.Settings = rec.Result.State.Settings
		s.state.AOI = rec.Result.State.AOI
		s.state.Configured = true
		s.state.Revision = expected.Revision
		s.records[rec.Request.ID] = rec
	}
	if _, err = f.Seek(0, io.SeekEnd); err != nil {
		return nil, err
	}
	if err = f.Sync(); err != nil {
		return nil, err
	}
	if err = syncTCPChatDirectory(filepath.Dir(path)); err != nil {
		return nil, err
	}
	valid = true
	return s, nil
}
func (s *NetworkPolicyStore) Close() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.failed = true
	_ = s.file.Close()
}
func (s *NetworkPolicyStore) submit(req networkPolicyRequest) (any, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	fail := func(message string, code int) (any, int) { return map[string]string{"error": message}, code }
	if s.failed {
		return fail("network policy storage unavailable; result unknown", 503)
	}
	if old, ok := s.records[req.ID]; ok {
		if !reflect.DeepEqual(old.Request, req) {
			return fail("request_id conflict", 409)
		}
		return old.Result, 200
	}
	if !hexToken(req.ID, 32) || !hexToken(req.Instance, 32) || !req.valid() {
		return fail("invalid network policy request", 400)
	}
	if req.Instance != s.state.Instance || req.Revision != s.state.Revision {
		return fail("network policy changed; refresh", 409)
	}
	if len(s.records) >= 4096 || s.state.Revision >= 1<<53-1 {
		return fail("network policy history full; maintenance required", 503)
	}
	req = req.copy()
	state, status := s.state.updated(req)
	result := networkPolicyResult{req.ID, status, state}
	rec := networkPolicyRecord{req, result}
	data, _ := json.Marshal(rec)
	data = append(data, '\n')
	if s.bytes+int64(len(data)) > adminAuditLimit {
		return fail("network policy journal full", 503)
	}
	n, err := s.file.Write(data)
	s.bytes += int64(n)
	if err != nil || n != len(data) || s.file.Sync() != nil {
		s.failed = true
		return fail("network policy write uncertain; inspect before retrying", 503)
	}
	s.state = state
	s.records[req.ID] = rec
	return result, 200
}
func (l *Lobby) SetNetworkPolicy(s *NetworkPolicyStore) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.closed || len(l.matches) != 0 {
		return errors.New("network policy must be attached before reservations")
	}
	l.networkPolicy = s
	return nil
}

// The caller holds Lobby.mu; commits and reservations share this lock order.
func (l *Lobby) networkPolicyReadyLocked() bool {
	if l.networkPolicy == nil {
		return true
	}
	s := l.networkPolicy
	s.mu.Lock()
	defer s.mu.Unlock()
	return !s.failed
}
func (l *Lobby) reservedNetworkPolicyLocked() *networkPolicyState {
	if l.networkPolicy == nil {
		return nil
	}
	s := l.networkPolicy
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.state.Configured {
		return nil
	}
	snapshot := s.state.copy()
	return &snapshot
}
func (a *AdminEndpoint) handleNetworkPolicy(w http.ResponseWriter, r *http.Request) bool {
	if r.URL.Path != "/v1/network-policy" && !strings.HasPrefix(r.URL.Path, "/v1/network-policy-requests/") {
		return false
	}
	a.lobby.mu.Lock()
	s := a.lobby.networkPolicy
	a.lobby.mu.Unlock()
	if s == nil {
		adminFailure(w, 503, "next-match network settings not configured on this lobby")
		return true
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	if r.URL.Path != "/v1/network-policy" {
		if r.Method != "GET" {
			adminFailure(w, 405, "GET required")
			return true
		}
		id := strings.TrimPrefix(r.URL.Path, "/v1/network-policy-requests/")
		if !hexToken(id, 32) {
			adminFailure(w, 400, "invalid request ID")
			return true
		}
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.failed {
			adminFailure(w, 503, "network policy storage unavailable; result unknown")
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
			adminFailure(w, 503, "network policy storage unavailable")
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
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		adminFailure(w, 413, "body too large")
		return true
	}
	var req networkPolicyRequest
	if networkJSON(data, &req) != nil || req.Revision == 0 || !hexToken(req.ID, 32) || !hexToken(req.Instance, 32) || !req.valid() {
		adminFailure(w, 400, "invalid network policy request")
		return true
	}
	a.lobby.mu.Lock()
	result, code := s.submit(req)
	a.lobby.mu.Unlock()
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(result)
	return true
}
