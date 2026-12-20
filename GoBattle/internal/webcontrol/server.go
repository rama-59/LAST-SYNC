package webcontrol

import (
	"bytes"
	"context"
	"crypto/subtle"
	"embed"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

//go:embed static/*
var assets embed.FS

type Server struct {
	cfg                     Config
	client                  *http.Client
	mu                      sync.Mutex
	sessions                map[string]session
	loginWindow, rateWindow time.Time
	loginCount, rateCount   int
	slots                   chan struct{}
	bots                    *botManager
	terminal                *terminalManager
}

func New(c Config) (*Server, error) {
	if err := c.validate(); err != nil {
		return nil, err
	}
	s := &Server{cfg: c, sessions: map[string]session{}, slots: make(chan struct{}, 8), client: &http.Client{
		Timeout: 5 * time.Second, Transport: &http.Transport{Proxy: nil, DialContext: (&net.Dialer{Timeout: 2 * time.Second}).DialContext, MaxConnsPerHost: 8, ResponseHeaderTimeout: 4 * time.Second},
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}}
	s.bots = newBotManager(c)
	s.terminal = &terminalManager{}
	return s, nil
}

// Close only stops runs owned by this instance. It never shuts down a server/VM.
func (s *Server) Close(ctx context.Context) error {
	terminalErr := s.terminal.close(ctx)
	botErr := s.bots.close(ctx)
	if terminalErr != nil {
		return terminalErr
	}
	return botErr
}
func writeJSON(w http.ResponseWriter, code int, value any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(value)
}
func fail(w http.ResponseWriter, code int, message string) {
	writeJSON(w, code, map[string]string{"error": message})
}

func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Referrer-Policy", "no-referrer")
	w.Header().Set("Content-Security-Policy", "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; connect-src 'self'; img-src 'self'; frame-ancestors 'none'; form-action 'self'; base-uri 'none'")
	w.Header().Set("Permissions-Policy", "camera=(), microphone=(), geolocation=()")
	origin, _ := url.Parse(s.cfg.Origin)
	peer, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil || peer != "127.0.0.1" || r.Host != origin.Host {
		fail(w, 403, "untrusted peer or Host")
		return
	}
	if r.URL.RawQuery != "" || r.URL.ForceQuery || r.URL.RawPath != "" {
		fail(w, 400, "query and encoded paths rejected")
		return
	}
	if len(r.Header.Values("Origin")) > 1 || (r.Header.Get("Origin") != "" && r.Header.Get("Origin") != s.cfg.Origin) || r.Header.Get("Sec-Fetch-Site") == "cross-site" {
		fail(w, 403, "cross-origin request rejected")
		return
	}
	if r.Method != "GET" && r.Method != "POST" {
		fail(w, 405, "GET or POST required")
		return
	}
	if r.Method == "POST" && r.Header.Get("Origin") != s.cfg.Origin {
		fail(w, 403, "exact Origin required")
		return
	}
	s.mu.Lock()
	now := time.Now()
	if now.Sub(s.rateWindow) >= time.Second {
		s.rateWindow, s.rateCount = now, 0
	}
	s.rateCount++
	limited := s.rateCount > 40
	s.mu.Unlock()
	if limited {
		fail(w, 429, "web request rate exceeded")
		return
	}
	select {
	case s.slots <- struct{}{}:
		defer func() { <-s.slots }()
	default:
		fail(w, 503, "web control busy")
		return
	}
	if r.Method == "GET" {
		file, kind := "", ""
		switch r.URL.Path {
		case "/":
			file, kind = "index.html", "text/html; charset=utf-8"
		case "/app.js":
			file, kind = "app.js", "text/javascript; charset=utf-8"
		case "/activity.js":
			file, kind = "activity.js", "text/javascript; charset=utf-8"
		case "/fleet.js":
			file, kind = "fleet.js", "text/javascript; charset=utf-8"
		case "/style.css":
			file, kind = "style.css", "text/css; charset=utf-8"
		case "/vendor/xterm.js":
			file, kind = "vendor/xterm.js", "text/javascript; charset=utf-8"
		case "/vendor/xterm.css":
			file, kind = "vendor/xterm.css", "text/css; charset=utf-8"
		case "/terminal.js":
			file, kind = "terminal.js", "text/javascript; charset=utf-8"
		case "/traffic.js":
			file, kind = "traffic.js", "text/javascript; charset=utf-8"
		case "/aoi.js":
			file, kind = "aoi.js", "text/javascript; charset=utf-8"
		}
		if file != "" {
			data, _ := assets.ReadFile("static/" + file)
			w.Header().Set("Content-Type", kind)
			_, _ = w.Write(data)
			return
		}
	}
	if r.URL.Path == "/auth/login" && r.Method == "POST" {
		s.login(w, r)
		return
	}
	sess, ok := s.authenticate(r)
	if !ok {
		fail(w, 401, "login required")
		return
	}
	if r.Method == "POST" && subtle.ConstantTimeCompare([]byte(r.Header.Get("X-CSRF-Token")), []byte(sess.csrf)) != 1 {
		fail(w, 403, "CSRF token required")
		return
	}
	if r.URL.Path == "/auth/logout" && r.Method == "POST" {
		c, _ := r.Cookie(cookieName)
		s.mu.Lock()
		delete(s.sessions, c.Value)
		s.mu.Unlock()
		s.terminal.stopOwner(c.Value)
		s.setCookie(w, "", -1)
		writeJSON(w, 200, map[string]bool{"ok": true})
		return
	}
	if r.URL.Path == "/api/session" && r.Method == "GET" {
		writeJSON(w, 200, map[string]any{"role": sess.role, "csrf": sess.csrf, "label": s.cfg.Label, "bot_lobby": s.cfg.LobbyURL, "bot_host": s.bots.host, "max_bots": s.cfg.MaxBots, "terminal_enabled": s.cfg.EnableTerminal, "terminal_directory": s.cfg.TerminalDirectory})
		return
	}
	if strings.HasPrefix(r.URL.Path, "/api/terminal") {
		s.handleTerminal(w, r, sess)
		return
	}
	if (r.Method == "POST" || strings.HasPrefix(r.URL.Path, "/api/activity/")) && sess.role != "operator" {
		fail(w, 403, "operator permission required")
		return
	}
	if strings.HasPrefix(r.URL.Path, "/api/bots") {
		s.handleBots(w, r)
		return
	}
	s.proxy(w, r)
}

func decodeBody(w http.ResponseWriter, r *http.Request, out any) bool {
	if r.Header.Get("Content-Type") != "application/json" {
		fail(w, 415, "application/json required")
		return false
	}
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 4096))
	if err != nil {
		fail(w, 413, "body too large")
		return false
	}
	// Reject duplicate members at every depth before typed decoding.
	d := json.NewDecoder(bytes.NewReader(data))
	if !uniqueJSON(d) || d.Decode(new(any)) != io.EOF {
		fail(w, 400, "invalid or duplicate JSON")
		return false
	}
	d = json.NewDecoder(bytes.NewReader(data))
	d.DisallowUnknownFields()
	if len(data) == 0 || bytes.Equal(bytes.TrimSpace(data), []byte("null")) || d.Decode(out) != nil {
		fail(w, 400, "invalid request fields")
		return false
	}
	return true
}
func uniqueJSON(d *json.Decoder) bool {
	t, err := d.Token()
	if err != nil {
		return false
	}
	delim, ok := t.(json.Delim)
	if !ok {
		return true
	}
	if delim != '{' && delim != '[' {
		return false
	}
	seen := map[string]bool{}
	for d.More() {
		if delim == '{' {
			key, e := d.Token()
			name, ok := key.(string)
			if e != nil || !ok || seen[name] {
				return false
			}
			seen[name] = true
		}
		if !uniqueJSON(d) {
			return false
		}
	}
	end, err := d.Token()
	return err == nil && (delim == '{' && end == json.Delim('}') || delim == '[' && end == json.Delim(']'))
}
