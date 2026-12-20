package webcontrol

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"strconv"
	"strings"
	"unicode"

	"hkframework/battle/server"
)

func (s *Server) upstream(ctx context.Context, method, path, match, vm string, body []byte) (int, []byte, error) {
	r, err := http.NewRequestWithContext(ctx, method, "http://"+s.cfg.Upstream+path, bytes.NewReader(body))
	if err != nil {
		return 0, nil, err
	}
	r.Host = s.cfg.UpstreamHost
	r.Header.Set("Authorization", "Bearer "+s.cfg.AdminToken)
	r.Header.Set("Content-Type", "application/json")
	if match != "" {
		r.Header.Set("X-HK-Match", match)
	}
	if vm != "" {
		r.Header.Set("X-HK-VM", vm)
	}
	response, err := s.client.Do(r)
	if err != nil {
		return 0, nil, errors.New("upstream unavailable; mutation outcome may be unknown")
	}
	defer response.Body.Close()
	data, err := io.ReadAll(io.LimitReader(response.Body, 256*1024+1))
	if err != nil || len(data) > 256*1024 || !json.Valid(data) || response.StatusCode >= 300 && response.StatusCode < 400 {
		return 0, nil, errors.New("invalid upstream response; mutation outcome may be unknown")
	}
	return response.StatusCode, data, nil
}

func route(path, method string) (string, bool) {
	path = strings.TrimPrefix(path, "/api")
	if method == "GET" {
		if cursor, ok := strings.CutPrefix(path, "/activity/"); ok {
			_, err := strconv.ParseUint(cursor, 10, 53)
			return "/v1" + path, err == nil && len(cursor) <= 16
		}
		if vm, ok := strings.CutPrefix(path, "/fleet/history/"); ok && identifier(vm) {
			return "/v1" + path, true
		}
		switch path {
		case "/fleet", "/overview", "/servers", "/roster", "/state", "/clients", "/maps", "/match-policy", "/network-policy", "/captures":
			return "/v1" + path, true
		}
		for _, prefix := range []string{"/requests/", "/operations/", "/map-requests/", "/match-policy-requests/", "/network-policy-requests/", "/captures/"} {
			if strings.HasPrefix(path, prefix) && hexID(strings.TrimPrefix(path, prefix), 32) {
				return "/v1" + path, true
			}
		}
	}
	if method == "POST" {
		switch path {
		case "/fleet/limit", "/settings", "/maps", "/match-policy", "/network-policy", "/kick", "/match/cancel", "/captures/start", "/captures/stop":
			return "/v1" + path, true
		}
	}
	return "", false
}
func (s *Server) proxy(w http.ResponseWriter, r *http.Request) {
	if r.Method == "GET" && strings.HasPrefix(r.URL.Path, "/api/captures/") && strings.Contains(r.URL.Path, "/download/") {
		s.downloadCapture(w, r)
		return
	}
	if !strings.HasPrefix(r.URL.Path, "/api/") {
		fail(w, 404, "unknown operation")
		return
	}
	path, ok := route(r.URL.Path, r.Method)
	if !ok {
		fail(w, 404, "operation not allowed")
		return
	}
	match, vm := r.Header.Get("X-HK-Match"), r.Header.Get("X-HK-VM")
	if match != "" && !identifier(match) || vm != "" && !identifier(vm) {
		fail(w, 400, "invalid target")
		return
	}
	scoped := path == "/v1/state" || path == "/v1/clients" || path == "/v1/settings" || strings.HasPrefix(path, "/v1/requests/")
	if scoped && (match == "" || vm == "") {
		fail(w, 400, "explicit VM and match required")
		return
	}
	if !scoped {
		match, vm = "", ""
	}
	var body []byte
	if r.Method == "POST" {
		body, ok = validatedMutation(w, r, path)
		if !ok {
			return
		}
	}
	code, data, err := s.upstream(r.Context(), r.Method, path, match, vm, body)
	if err != nil {
		fail(w, 504, err.Error())
		return
	}
	if code == 200 && path == "/v1/clients" {
		var monitor map[string]json.RawMessage
		var clients []map[string]json.RawMessage
		if json.Unmarshal(data, &monitor) != nil || json.Unmarshal(monitor["clients"], &clients) != nil {
			fail(w, 502, "invalid client monitor")
			return
		}
		for _, c := range clients {
			delete(c, "address")
			delete(c, "address_source")
		}
		monitor["clients"], _ = json.Marshal(clients)
		data, _ = json.Marshal(monitor)
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(code)
	_, _ = w.Write(data)
}

type changeRequest struct {
	GameMode *int            `json:"game_mode,omitempty"` // マップ変更の対象形式。省略時は従来のReady。
	ID       string          `json:"request_id"`
	Instance string          `json:"instance_id"`
	Revision uint64          `json:"expected_revision"`
	Settings json.RawMessage `json:"settings,omitempty"`
	Policy   json.RawMessage `json:"policy,omitempty"`
	AOI      json.RawMessage `json:"aoi,omitempty"`
}

func exactObject(data []byte, fields ...string) bool {
	var object map[string]json.RawMessage
	if json.Unmarshal(data, &object) != nil || len(object) != len(fields) {
		return false
	}
	for _, f := range fields {
		if v, ok := object[f]; !ok || bytes.Equal(bytes.TrimSpace(v), []byte("null")) {
			return false
		}
	}
	return true
}

// validNetworkSettings は AOI 単独の更新と従来の通信設定の更新を独立に検証する。
func validNetworkSettings(data json.RawMessage) bool {
	var s server.Settings
	return exactObject(data, "snapshot_interval_ticks", "remote_interpolation_delay_ms", "remote_correction_speed", "max_rewind_ms", "rewind_warning_tolerance_ms") && json.Unmarshal(data, &s) == nil && s.Validate() == nil
}
func validatedMutation(w http.ResponseWriter, r *http.Request, path string) ([]byte, bool) {
	if path == "/v1/fleet/limit" {
		var update struct {
			VM       string `json:"vm"`
			Limit    *int   `json:"limit"`
			Expected *int   `json:"expected_limit"`
		}
		if !decodeBody(w, r, &update) {
			return nil, false
		}
		if !identifier(update.VM) || update.Limit == nil || update.Expected == nil || *update.Limit < 0 || *update.Expected < 0 {
			fail(w, 400, "invalid VM limit request")
			return nil, false
		}
		body, _ := json.Marshal(update)
		return body, true
	}
	if path == "/v1/captures/start" || path == "/v1/captures/stop" {
		return validatedCapture(w, r, path)
	}
	if path == "/v1/kick" || path == "/v1/match/cancel" {
		var req struct {
			ID       string `json:"request_id"`
			Instance string `json:"lobby_instance_id"`
			VM       string `json:"vm_id"`
			Match    string `json:"match_id"`
			Player   string `json:"player_id"`
			Reason   string `json:"reason"`
		}
		if !decodeBody(w, r, &req) {
			return nil, false
		}
		if !hexID(req.ID, 32) || !hexID(req.Instance, 32) || !identifier(req.VM) || !identifier(req.Match) || len(req.Reason) > 256 || strings.IndexFunc(req.Reason, unicode.IsControl) >= 0 || path == "/v1/kick" && !identifier(req.Player) || path == "/v1/match/cancel" && req.Player != "" {
			fail(w, 400, "invalid operation fields")
			return nil, false
		}
		body, _ := json.Marshal(req)
		return body, true
	}
	var req changeRequest
	if !decodeBody(w, r, &req) {
		return nil, false
	}
	valid := hexID(req.ID, 32) && hexID(req.Instance, 32) && req.Revision > 0 && req.Revision <= 1<<53-1
	if req.GameMode != nil && (path != "/v1/maps" || *req.GameMode < 0 || *req.GameMode > 5) {
		fail(w, 400, "invalid map game mode")
		return nil, false
	}
	if len(req.AOI) != 0 {
		if _, err := server.DecodeInterestOptions(req.AOI); err != nil || !valid || path != "/v1/network-policy" || len(req.Policy) != 0 || (len(req.Settings) != 0 && !validNetworkSettings(req.Settings)) {
			fail(w, 400, "invalid next-match AOI")
			return nil, false
		}
		body, _ := json.Marshal(req)
		return body, true
	}
	switch path {
	case "/v1/settings", "/v1/network-policy":
		valid = valid && len(req.Policy) == 0 && validNetworkSettings(req.Settings)
	case "/v1/maps":
		var policy struct {
			Mode string   `json:"mode"`
			Maps []string `json:"maps"`
		}
		valid = valid && len(req.Settings) == 0 && exactObject(req.Policy, "mode", "maps") && json.Unmarshal(req.Policy, &policy) == nil && len(policy.Maps) > 0 && len(policy.Maps) <= 32 && (policy.Mode == "random" || policy.Mode == "fixed" && len(policy.Maps) == 1)
		seen := map[string]bool{}
		for _, id := range policy.Maps {
			if !identifier(id) || seen[id] {
				valid = false
			}
			seen[id] = true
		}
	case "/v1/match-policy":
		var p struct {
			Capacity  int `json:"capacity"`
			Threshold int `json:"threshold"`
			Wait      int `json:"wait_seconds"`
			Extension int `json:"extension_seconds"`
			Load      int `json:"load_seconds"`
		}
		valid = valid && len(req.Settings) == 0 && exactObject(req.Policy, "capacity", "threshold", "wait_seconds", "extension_seconds", "load_seconds") && json.Unmarshal(req.Policy, &p) == nil && p.Capacity >= 1 && p.Capacity <= 100 && p.Threshold >= 1 && p.Threshold <= p.Capacity && p.Wait >= 1 && p.Wait <= 3600 && p.Extension >= 0 && p.Extension <= 3600 && p.Load >= 0 && p.Load <= p.Wait
	default:
		valid = false
	}
	if !valid {
		fail(w, 400, "invalid settings, revision or request identity")
		return nil, false
	}
	body, _ := json.Marshal(req)
	return body, true
}
