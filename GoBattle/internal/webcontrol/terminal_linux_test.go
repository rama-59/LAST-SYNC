//go:build linux

package webcontrol

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"

	"golang.org/x/net/websocket"
)

func terminalFixture(t *testing.T) (*Server, *httptest.Server) {
	t.Helper()
	if os.Geteuid() == 0 {
		t.Skip("real PTY intentionally refuses root")
	}
	s := fixture(t, nil)
	s.cfg.EnableTerminal = true
	s.cfg.TerminalToken = strings.Repeat("f", 64)
	s.cfg.TerminalDirectory = t.TempDir()
	if err := s.cfg.validate(); err != nil {
		t.Fatal(err)
	}
	host := httptest.NewServer(s)
	s.cfg.Origin = host.URL
	t.Cleanup(host.Close)
	return s, host
}
func dialTerminal(s *Server, cookie *http.Cookie, csrf, origin string) (*websocket.Conn, error) {
	cfg, _ := websocket.NewConfig(strings.Replace(s.cfg.Origin, "http://", "ws://", 1)+"/api/terminal", origin)
	cfg.Protocol = []string{"hk-terminal-v1", csrf}
	cfg.Header.Set("Cookie", cookie.String())
	cfg.Dialer = nil
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	return cfg.DialContext(ctx)
}
func TestTerminalRoleOriginNonceAndAdminSeparation(t *testing.T) {
	s, _ := terminalFixture(t)
	operator, opCSRF := login(t, s, s.cfg.OperatorToken)
	terminal, csrf := login(t, s, s.cfg.TerminalToken)
	for _, tc := range []struct {
		cookie       *http.Cookie
		csrf, origin string
	}{{operator, opCSRF, s.cfg.Origin}, {terminal, "wrong", s.cfg.Origin}, {terminal, csrf, "http://evil.example"}} {
		conn, err := dialTerminal(s, tc.cookie, tc.csrf, tc.origin)
		if err == nil {
			conn.Close()
			t.Fatal("terminal boundary bypass")
		}
	}
	for _, path := range []string{"/api/maps", "/api/bots/start", "/api/bots/stop"} {
		if serve(s, request(s, "POST", path, `{}`, terminal, csrf)).Code != 403 {
			t.Fatal("terminal key granted app mutation", path)
		}
	}
}
func TestRealTerminalPTYInputResizeAndDisconnect(t *testing.T) {
	s, _ := terminalFixture(t)
	t.Setenv("HK_LOBBY_ADMIN_TOKEN", "synthetic-parent-secret")
	cookie, csrf := login(t, s, s.cfg.TerminalToken)
	ws, err := dialTerminal(s, cookie, csrf, s.cfg.Origin)
	if err != nil {
		t.Fatal(err)
	}
	defer ws.Close()
	_ = ws.SetDeadline(time.Now().Add(3 * time.Second))
	var ready struct {
		Type string `json:"type"`
	}
	if websocket.JSON.Receive(ws, &ready) != nil || ready.Type != "ready" {
		t.Fatal("PTY not opened")
	}
	if err := websocket.JSON.Send(ws, map[string]any{"type": "resize", "cols": 70, "rows": 20}); err != nil {
		t.Fatal(err)
	}
	command := "printf '\\nPTY:%s:%s\\n' \"$(id -u)\" \"${HK_LOBBY_ADMIN_TOKEN-absent}\"; stty size\r"
	if err := websocket.JSON.Send(ws, map[string]string{"type": "input", "data": command}); err != nil {
		t.Fatal(err)
	}
	var output strings.Builder
	want := fmt.Sprintf("PTY:%d:absent", os.Geteuid())
	for !strings.Contains(output.String(), want) || !strings.Contains(output.String(), "20 70") {
		var message struct {
			Type string `json:"type"`
			Data []byte `json:"data"`
		}
		if err := websocket.JSON.Receive(ws, &message); err != nil {
			t.Fatal("real shell did not execute", err, output.String())
		}
		if message.Type == "output" {
			output.Write(message.Data)
		}
	}
	s.terminal.mu.Lock()
	done := s.terminal.done
	s.terminal.mu.Unlock()
	ws.Close()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("shell not collected on WS disconnect")
	}
}
func TestTerminalLogoutExpiryAndServiceCleanup(t *testing.T) {
	for _, kind := range []string{"logout", "expiry", "shutdown"} {
		t.Run(kind, func(t *testing.T) {
			s, _ := terminalFixture(t)
			cookie, csrf := login(t, s, s.cfg.TerminalToken)
			if kind == "expiry" {
				s.mu.Lock()
				sess := s.sessions[cookie.Value]
				sess.expires = time.Now().Add(300 * time.Millisecond)
				s.sessions[cookie.Value] = sess
				s.mu.Unlock()
			}
			ws, err := dialTerminal(s, cookie, csrf, s.cfg.Origin)
			if err != nil {
				t.Fatal(err)
			}
			defer ws.Close()
			var ready map[string]any
			_ = ws.SetDeadline(time.Now().Add(2 * time.Second))
			if websocket.JSON.Receive(ws, &ready) != nil || ready["type"] != "ready" {
				t.Fatal("missing ready")
			}
			s.terminal.mu.Lock()
			done := s.terminal.done
			s.terminal.mu.Unlock()
			switch kind {
			case "logout":
				if serve(s, request(s, "POST", "/auth/logout", `{}`, cookie, csrf)).Code != 200 {
					t.Fatal("logout failed")
				}
			case "shutdown":
				ctx, cancel := context.WithTimeout(context.Background(), time.Second)
				defer cancel()
				if s.Close(ctx) != nil {
					t.Fatal("shutdown cleanup failed")
				}
			}
			select {
			case <-done:
			case <-time.After(time.Second):
				t.Fatal("terminal outlived", kind)
			}
		})
	}
}
