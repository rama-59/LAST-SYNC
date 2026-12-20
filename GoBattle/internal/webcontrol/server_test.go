package webcontrol

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"hkframework/battle/internal/loadbot"
	"hkframework/battle/internal/lobbybot"
)

func fixture(t *testing.T, handler http.HandlerFunc) *Server {
	t.Helper()
	if handler == nil {
		handler = func(w http.ResponseWriter, r *http.Request) { writeJSON(w, 200, map[string]bool{"ok": true}) }
	}
	up := httptest.NewServer(handler)
	t.Cleanup(up.Close)
	c := Config{Listen: "127.0.0.1:42817", Origin: "http://127.0.0.1:42817", Upstream: strings.TrimPrefix(up.URL, "http://"), UpstreamHost: "127.0.0.1:42816", AdminToken: strings.Repeat("a", 64), OperatorToken: strings.Repeat("b", 64), ViewerToken: strings.Repeat("c", 64), Label: "isolated test", LobbyURL: "tcp://127.0.0.1:28081", MaxBots: 100}
	s, err := New(c)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		if err := s.Close(ctx); err != nil {
			t.Error(err)
		}
	})
	return s
}
func request(s *Server, method, path, body string, cookie *http.Cookie, csrf string) *http.Request {
	r := httptest.NewRequest(method, s.cfg.Origin+path, strings.NewReader(body))
	r.RemoteAddr = "127.0.0.1:12345"
	if method == "POST" {
		r.Header.Set("Origin", s.cfg.Origin)
		r.Header.Set("Content-Type", "application/json")
		r.Header.Set("X-CSRF-Token", csrf)
	}
	if cookie != nil {
		r.AddCookie(cookie)
	}
	return r
}
func serve(s *Server, r *http.Request) *httptest.ResponseRecorder {
	w := httptest.NewRecorder()
	s.ServeHTTP(w, r)
	return w
}
func login(t *testing.T, s *Server, token string) (*http.Cookie, string) {
	t.Helper()
	w := serve(s, request(s, "POST", "/auth/login", `{"token":"`+token+`"}`, nil, ""))
	if w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	var data map[string]string
	_ = json.Unmarshal(w.Body.Bytes(), &data)
	return w.Result().Cookies()[0], data["csrf"]
}
func TestConfigFailsClosed(t *testing.T) {
	s := fixture(t, nil)
	for _, alter := range []func(*Config){func(c *Config) { c.Listen = "0.0.0.0:42817" }, func(c *Config) { c.Upstream = "https://evil.example" }, func(c *Config) { c.UpstreamHost = "localhost:42816" }, func(c *Config) { c.Origin = "http://192.168.1.2:42817" }, func(c *Config) { c.OperatorToken = c.AdminToken }, func(c *Config) { c.ViewerToken = c.OperatorToken }, func(c *Config) { c.LobbyURL = "tcp://example.com:8081" }, func(c *Config) { c.LobbyURL = "tls://example.com:8081?" }, func(c *Config) { c.MaxBots = 101 }, func(c *Config) { c.EnableTerminal = true; c.TerminalToken = c.OperatorToken }} {
		c := s.cfg
		alter(&c)
		if _, err := New(c); err == nil {
			t.Fatal("unsafe config accepted", c.Listen, c.Origin)
		}
	}
}
func TestAuthenticationOriginRolesCSRFAndExpiry(t *testing.T) {
	var forwarded atomic.Int32
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		forwarded.Add(1)
		writeJSON(w, 200, map[string]bool{"ok": true})
	})
	operator, csrf := login(t, s, s.cfg.OperatorToken)
	viewer, viewerCSRF := login(t, s, s.cfg.ViewerToken)
	if !operator.HttpOnly || operator.SameSite != http.SameSiteStrictMode || operator.Secure {
		t.Fatal("local cookie flags", operator)
	}
	cases := []struct {
		name string
		req  *http.Request
		code int
	}{
		{"anonymous", request(s, "GET", "/api/overview", "", nil, ""), 401},
		{"viewer write", request(s, "POST", "/api/bots/start", `{}`, viewer, viewerCSRF), 403},
		{"csrf", request(s, "POST", "/api/maps", `{}`, operator, "wrong"), 403},
		{"unknown API", request(s, "GET", "/api/rooms", "", operator, csrf), 404},
		{"query", request(s, "GET", "/api/overview?token=bad", "", operator, csrf), 400},
		{"empty query", request(s, "GET", "/api/overview?", "", operator, csrf), 400},
		{"path escape", request(s, "GET", "/api/%6fverview", "", operator, csrf), 400},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := serve(s, tc.req).Code; got != tc.code {
				t.Fatal(got, tc.code)
			}
		})
	}
	for _, header := range []string{"Origin", "Host", "RemoteAddr", "Sec-Fetch-Site"} {
		r := request(s, "POST", "/auth/logout", `{}`, operator, csrf)
		switch header {
		case "Origin":
			r.Header.Set(header, "https://evil.example")
		case "Host":
			r.Host = "evil.example"
		case "RemoteAddr":
			r.RemoteAddr = "192.168.1.2:12345"
		case "Sec-Fetch-Site":
			r.Header.Set(header, "cross-site")
		}
		if serve(s, r).Code != 403 {
			t.Fatal(header, "accepted")
		}
	}
	r := request(s, "POST", "/auth/logout", `{}`, operator, csrf)
	r.Header.Del("Origin")
	if serve(s, r).Code != 403 {
		t.Fatal("missing Origin accepted")
	}
	if forwarded.Load() != 0 {
		t.Fatal("rejected request reached admin")
	}
	if serve(s, request(s, "GET", "/api/overview", "", viewer, viewerCSRF)).Code != 200 {
		t.Fatal("viewer cannot read")
	}
	s.mu.Lock()
	expired := s.sessions[operator.Value]
	expired.expires = time.Now().Add(-time.Second)
	s.sessions[operator.Value] = expired
	s.mu.Unlock()
	if serve(s, request(s, "GET", "/api/session", "", operator, csrf)).Code != 401 {
		t.Fatal("expired session accepted")
	}
}
func TestStrictMutationsAndFixedUpstream(t *testing.T) {
	var called atomic.Int32
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		called.Add(1)
		if r.Host != "127.0.0.1:42816" || r.Header.Get("Authorization") != "Bearer "+strings.Repeat("a", 64) || r.Header.Get("Origin") != "" || r.Header.Get("Cookie") != "" {
			t.Error("browser trust leaked upstream")
		}
		if r.URL.Path == "/v1/clients" {
			writeJSON(w, 200, map[string]any{"clients": []map[string]any{{"name": "x", "address": "private IP", "address_source": "proxy"}}})
			return
		}
		if r.Header.Get("X-HK-Match") != "m1" || r.Header.Get("X-HK-VM") != "v1" {
			t.Error("missing explicit scope")
		}
		writeJSON(w, 200, map[string]string{"status": "applied", "request_id": strings.Repeat("d", 32)})
	})
	cookie, csrf := login(t, s, s.cfg.OperatorToken)
	settings := `{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":100,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}`
	body := fmt.Sprintf(`{"request_id":"%s","instance_id":"%s","expected_revision":1,"settings":%s}`, strings.Repeat("d", 32), strings.Repeat("e", 32), settings)
	for _, bad := range []string{strings.Replace(body, `"expected_revision":1`, `"expected_revision":1,"expected_revision":2`, 1), strings.Replace(body, `"max_rewind_ms":250`, `"max_rewind_ms":250,"max_rewind_ms":251`, 1), strings.Replace(body, `"max_rewind_ms":250`, `"max_rewind_ms":null`, 1), strings.Replace(body, `"max_rewind_ms":250`, `"max_rewind_ms":501`, 1), strings.Replace(body, `"expected_revision":1`, `"expected_revision":9007199254740992`, 1), strings.Replace(body, `"settings":`, `"shell":"sh","settings":`, 1), "null", strings.Repeat("x", 4097)} {
		r := request(s, "POST", "/api/settings", bad, cookie, csrf)
		r.Header.Set("X-HK-Match", "m1")
		r.Header.Set("X-HK-VM", "v1")
		w := serve(s, r)
		if w.Code != 400 && w.Code != 413 {
			t.Fatal("invalid input accepted", w.Code, w.Body.String())
		}
	}
	if called.Load() != 0 {
		t.Fatal("invalid requests forwarded")
	}
	r := request(s, "POST", "/api/settings", body, cookie, csrf)
	if serve(s, r).Code != 400 {
		t.Fatal("implicit target accepted")
	}
	r = request(s, "POST", "/api/settings", body, cookie, csrf)
	r.Header.Set("X-HK-Match", "m1")
	r.Header.Set("X-HK-VM", "v1")
	r.Header.Set("Authorization", "Bearer browser-secret")
	if w := serve(s, r); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	r = request(s, "GET", "/api/clients", "", cookie, csrf)
	r.Header.Set("X-HK-Match", "m1")
	r.Header.Set("X-HK-VM", "v1")
	w := serve(s, r)
	if w.Code != 200 || strings.Contains(w.Body.String(), "private IP") || strings.Contains(w.Body.String(), "address") {
		t.Fatal("IP leak", w.Body.String())
	}
}

func TestNextNetworkSettingsNeedsNoMatchAndKeepsPermissions(t *testing.T) {
	var calls atomic.Int32
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		if r.URL.Path != "/v1/network-policy" || r.Header.Get("X-HK-Match") != "" || r.Header.Get("X-HK-VM") != "" {
			t.Error("next-match settings scoped to a live match")
		}
		writeJSON(w, 200, map[string]string{"status": "saved"})
	})
	c, csrf := login(t, s, s.cfg.OperatorToken)
	body := `{"request_id":"dddddddddddddddddddddddddddddddd","instance_id":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee","expected_revision":1,"settings":{"snapshot_interval_ticks":3,"remote_interpolation_delay_ms":90,"remote_correction_speed":2.5,"max_rewind_ms":250,"rewind_warning_tolerance_ms":100}}`
	if w := serve(s, request(s, "POST", "/api/network-policy", body, c, csrf)); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	if serve(s, request(s, "POST", "/api/network-policy", body, c, "bad")).Code != 403 {
		t.Fatal("CSRF bypass")
	}
	v, vcsrf := login(t, s, s.cfg.ViewerToken)
	if serve(s, request(s, "POST", "/api/network-policy", body, v, vcsrf)).Code != 403 {
		t.Fatal("viewer wrote policy")
	}
	if calls.Load() != 1 {
		t.Fatal("unauthorized mutation forwarded")
	}
}

// TestAOIThroughWebPolicy は8項目の部分更新と認証境界を通常の管理画面の経路で検証する。
func TestAOIThroughWebPolicy(t *testing.T) {
	var calls atomic.Int32
	const aoi = `{"nearEnter":50,"nearExit":80,"farEnter":110,"farExit":160,"coneEnterDeg":100,"coneExitDeg":120,"lingerTicks":120,"maxOthers":32}`
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		var req changeRequest
		if json.NewDecoder(r.Body).Decode(&req) != nil || r.URL.Path != "/v1/network-policy" || string(req.AOI) != aoi || r.Header.Get("X-HK-Match") != "" {
			t.Error("incorrect AOI upstream request")
		}
		writeJSON(w, 200, map[string]string{"status": "saved"})
	})
	operator, csrf := login(t, s, s.cfg.OperatorToken)
	viewer, viewerCSRF := login(t, s, s.cfg.ViewerToken)
	const prefix = `{"request_id":"dddddddddddddddddddddddddddddddd","instance_id":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee","expected_revision":1,"aoi":`
	body := prefix + aoi + "}"
	if w := serve(s, request(s, "POST", "/api/network-policy", body, operator, csrf)); w.Code != 200 {
		t.Fatal(w.Code, w.Body.String())
	}
	if w := serve(s, request(s, "POST", "/api/network-policy", body, viewer, viewerCSRF)); w.Code != 403 {
		t.Fatal(w.Code)
	}
	if w := serve(s, request(s, "POST", "/api/network-policy", body, operator, "")); w.Code != 403 {
		t.Fatal(w.Code)
	}
	for _, invalid := range []string{prefix + `null}`, strings.Replace(body, `"farExit":160`, `"farExit":60`, 1), strings.Replace(body, `"lingerTicks":120,`, "", 1)} {
		if w := serve(s, request(s, "POST", "/api/network-policy", invalid, operator, csrf)); w.Code != 400 {
			t.Fatal(w.Code, invalid)
		}
	}
	if w := serve(s, request(s, "POST", "/api/match-policy", body, operator, csrf)); w.Code != 400 || calls.Load() != 1 {
		t.Fatal(w.Code, calls.Load())
	}
}

func TestUpstreamRedirectAndOversizeRejected(t *testing.T) {
	for _, kind := range []string{"redirect", "oversize"} {
		t.Run(kind, func(t *testing.T) {
			s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
				if kind == "redirect" {
					w.Header().Set("Location", "https://example.invalid")
					w.WriteHeader(302)
					_, _ = w.Write([]byte(`{}`))
				} else {
					_, _ = w.Write([]byte(`{"large":"` + strings.Repeat("x", 256*1024) + `"}`))
				}
			})
			c, csrf := login(t, s, s.cfg.OperatorToken)
			if serve(s, request(s, "GET", "/api/overview", "", c, csrf)).Code != 504 {
				t.Fatal("unsafe upstream accepted")
			}
		})
	}
}
func TestBotBoundsIdempotencyStopAndCapacity(t *testing.T) {
	var phase = "waiting"
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, 200, map[string]any{"servers": []map[string]any{{"vm_id": "v1", "match_id": "m1", "match_phase": phase, "players": 2, "capacity": 4, "admission_open": true}}})
	})
	c, csrf := login(t, s, s.cfg.OperatorToken)
	var starts atomic.Int32
	s.bots.run = func(ctx context.Context, cfg lobbybot.Config) (loadbot.Result, error) {
		starts.Add(1)
		if cfg.MatchID != "m1" || cfg.Bots != 2 || cfg.Duration != time.Second {
			t.Error("bot config not fixed/scoped")
		}
		<-ctx.Done()
		return loadbot.Result{Requested: 2}, nil
	}
	start := func(count, seconds int, extra string) *httptest.ResponseRecorder {
		return serve(s, request(s, "POST", "/api/bots/start", fmt.Sprintf(`{"request_id":"%s","match_id":"m1","vm_id":"v1","count":%d,"seconds":%d%s}`, strings.Repeat("d", 32), count, seconds, extra), c, csrf))
	}
	for _, bound := range [][2]int{{0, 1}, {101, 1}, {1, 0}, {1, 1801}, {3, 1}} {
		w := start(bound[0], bound[1], "")
		if w.Code != 400 && w.Code != 409 {
			t.Fatal(w.Code, w.Body.String())
		}
	}
	if start(2, 1, `,"command":"rm"`).Code != 400 {
		t.Fatal("arbitrary bot command accepted")
	}
	phase = "running"
	if start(2, 1, "").Code != 409 {
		t.Fatal("started match accepted")
	}
	phase = "waiting"
	if w := start(2, 1, ""); w.Code != 202 {
		t.Fatal(w.Code, w.Body.String())
	}
	if start(2, 1, "").Code != 200 {
		t.Fatal("same ID not idempotent")
	}
	if start(1, 1, "").Code != 409 {
		t.Fatal("ID conflict accepted")
	}
	stop := serve(s, request(s, "POST", "/api/bots/stop", `{"request_id":"`+strings.Repeat("d", 32)+`"}`, c, csrf))
	if stop.Code != 200 {
		t.Fatal(stop.Code)
	}
	select {
	case <-s.bots.done:
	case <-time.After(time.Second):
		t.Fatal("owned run did not stop")
	}
	if starts.Load() != 1 || s.bots.statuses()[0].Phase != "stopped" {
		t.Fatal("duplicate run or wrong stop result")
	}
	if start(2, 1, "").Code != 200 || starts.Load() != 1 {
		t.Fatal("completed ID restarted")
	}
}

// モード待機列へBR99人を同時に進め、固定経路・AI・再送と停止を確認します。
func TestBotModeQueue(t *testing.T) {
	s := fixture(t, func(w http.ResponseWriter, r *http.Request) {
		t.Error("mode queue unexpectedly requires an existing match")
	})
	s.bots.cfg.BattleHost = "192.168.0.14"
	s.bots.cfg.MapDirectory = "Data/Maps"
	c, csrf := login(t, s, s.cfg.OperatorToken)
	received := make(chan lobbybot.Config, 1)
	s.bots.run = func(ctx context.Context, cfg lobbybot.Config) (loadbot.Result, error) {
		received <- cfg
		<-ctx.Done()
		return loadbot.Result{Requested: cfg.Bots}, nil
	}
	body := fmt.Sprintf(`{"request_id":"%s","mode":5,"count":99,"seconds":900}`, strings.Repeat("e", 32))
	post := func(body string) *httptest.ResponseRecorder {
		return serve(s, request(s, "POST", "/api/bots/start", body, c, csrf))
	}
	for _, bad := range []string{
		strings.Replace(body, `"mode":5`, `"mode":6`, 1),
		strings.Replace(body, `"mode":5`, `"mode":-1`, 1),
		strings.Replace(body, `"mode":5`, `"mode":1`, 1),
		strings.Replace(body, `"mode":5`, `"mode":4`, 1),
		strings.Replace(body, `"mode":5`, `"mode":5,"match_id":"m1"`, 1),
		strings.Replace(body, `"mode":5`, `"mode":5,"vm_id":"v1"`, 1),
		strings.Replace(body, `"mode":5`, `"mode":5,"battle_host":"evil"`, 1),
	} {
		if result := post(bad); result.Code != 400 {
			t.Fatal("invalid queue accepted", result.Code, result.Body.String())
		}
	}
	s.cfg.MaxBots = 20
	if result := post(body); result.Code != 400 {
		t.Fatal("configured bot limit ignored", result.Code)
	}
	s.cfg.MaxBots = 100
	if result := post(body); result.Code != 202 {
		t.Fatal(result.Code, result.Body.String())
	}
	select {
	case cfg := <-received:
		if cfg.MatchMode != 5 || cfg.MatchID != "" || cfg.Bots != 99 || cfg.LobbyConcurrency != 99 ||
			!cfg.PlayMatch || cfg.PreparationTimeout != 180*time.Second || cfg.Duration != 900*time.Second ||
			cfg.BattleHost != "192.168.0.14" || cfg.MapDirectory != "Data/Maps" {
			t.Fatal("wrong match bot configuration", cfg.MatchMode, cfg.Bots, cfg.LobbyConcurrency)
		}
	case <-time.After(time.Second):
		t.Fatal("queue bot did not start")
	}
	if result := post(body); result.Code != 200 {
		t.Fatal("queue retry is not idempotent", result.Code)
	}
	if result := post(strings.Replace(body, `"count":99`, `"count":98`, 1)); result.Code != 409 {
		t.Fatal("request ID conflict accepted", result.Code)
	}
	stop := serve(s, request(s, "POST", "/api/bots/stop", `{"request_id":"`+strings.Repeat("e", 32)+`"}`, c, csrf))
	if stop.Code != 200 {
		t.Fatal(stop.Code)
	}
	select {
	case <-s.bots.done:
	case <-time.After(time.Second):
		t.Fatal("queue run did not stop")
	}
	if result := post(body); result.Code != 200 || s.bots.statuses()[0].Phase != "stopped" {
		t.Fatal("stopped run restarted")
	}
}

// 起動設定だけがUDP経路を指定でき、ホストとポートの混同を拒否します。
func TestBotBattleRouteConfig(t *testing.T) {
	s := fixture(t, nil)
	for _, host := range []string{"192.168.0.14", "::1", "battle.example"} {
		cfg := s.cfg
		cfg.BattleHost = host
		if err := cfg.validate(); err != nil {
			t.Fatal("valid fixed host rejected", host, err)
		}
	}
	for _, host := range []string{"192.168.0.14:55001", "[::1]", "http://host", "host/path", "host\n"} {
		cfg := s.cfg
		cfg.BattleHost = host
		if cfg.validate() == nil {
			t.Fatal("invalid fixed host accepted", host)
		}
	}
	cfg := s.cfg
	cfg.LobbyURL, cfg.BattleHost = "", "192.168.0.14"
	if cfg.validate() == nil {
		t.Fatal("route without bot lobby accepted")
	}
}
